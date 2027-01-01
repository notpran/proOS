#include "shell.h"

#include "compositor.h"
#include "editor.h"
#include "pit.h"
#include "terminal.h"
#include "theme.h"
#include "ui.h"
#include "input.h"
#include "../kernel/cli.h"
#include "../kernel/io.h"
#include "../kernel/klog.h"
#include "../kernel/memory.h"
#include "../kernel/pmd_package.h"
#include "../kernel/power.h"
#include "../kernel/shell.h"
#include "../kernel/vfs.h"

#include <stddef.h>
#include <stdint.h>

/* Colours come from the shared theme (gui/theme.h). */
#define SHELL_MENU_COLOR THEME_BAR
#define SHELL_MENU_EDGE THEME_EDGE
#define SHELL_MENU_TEXT THEME_TEXT
#define SHELL_MENU_MUTED THEME_TEXT_BAR_MUTED
#define SHELL_MENU_PANEL THEME_MENU_PANEL
#define SHELL_WALLPAPER_TOP THEME_WALLPAPER_TOP
#define SHELL_WALLPAPER_BOTTOM THEME_WALLPAPER_BOTTOM
#define SHELL_WALLPAPER_LINE THEME_WALLPAPER_LINE
#define SHELL_DOCK_COLOR THEME_DOCK
#define SHELL_DOCK_EDGE THEME_EDGE_STRONG
#define SHELL_DOCK_ICON THEME_ICON
#define SHELL_DOCK_HOVER THEME_WARN
#define SHELL_DOCK_SELECTED THEME_ACCENT
/* The dock is a plain app launcher: the 4 built-in apps below, then one
 * tile per installed .PMD package -- nothing else, and no empty slots.
 * Tiles are sized to the 36px icon (44px slot, 6px gap) so there is no
 * dead space around or between icons. */
#define SHELL_DOCK_BUILTIN_ITEMS 4
#define SHELL_DOCK_ITEM_WIDTH 44
#define SHELL_DOCK_GAP 6
#define SHELL_DOCK_PANEL_HEIGHT 52
#define SHELL_DOCK_ICON_SIZE 36
#define SHELL_DOCK_MAX_APPS 8
#define SHELL_DOCK_RESCAN_TICKS 200u

typedef struct
{
    char id[9];
    char name[33];
    char entry_path[PMD_PACKAGE_APP_PATH_MAX];
    uint32_t color;
    int has_icon;
    uint32_t icon_pixels[SHELL_DOCK_ICON_SIZE * SHELL_DOCK_ICON_SIZE];
} dock_app_t;

static int shell_ready;
static int menu_open;
static int menu_hover;
static int dock_hover = -1;
static int dock_selected = -1;
static dock_app_t dock_apps[SHELL_DOCK_MAX_APPS];
static size_t dock_app_count;
static uint64_t dock_last_scan;
static int dock_scanned;

static const uint32_t dock_app_palette[] = {
    0x005FB8AEu, 0x00E8B25Fu, 0x0087B7E8u, 0x00D68FB8u,
    0x009CCB7Au, 0x00A99BE0u, 0x00E0A075u, 0x00DD8E8Eu
};

static uint32_t shell_blend_pixel(uint32_t foreground, uint32_t background, int coverage)
{
    uint32_t inverse = (uint32_t)(15 - coverage);
    uint32_t red = (((foreground >> 16) & 0xFFu) * (uint32_t)coverage +
                    ((background >> 16) & 0xFFu) * inverse + 7u) / 15u;
    uint32_t green = (((foreground >> 8) & 0xFFu) * (uint32_t)coverage +
                      ((background >> 8) & 0xFFu) * inverse + 7u) / 15u;
    uint32_t blue = ((foreground & 0xFFu) * (uint32_t)coverage +
                     (background & 0xFFu) * inverse + 7u) / 15u;
    return (red << 16) | (green << 8) | blue;
}

static void draw_text(gfx_surface_t *surface, int x, int y, const char *text, uint32_t color)
{
    if (!surface || !surface->pixels || !text)
        return;
    while (*text)
    {
        const uint8_t *glyph = gui_theme_glyph((unsigned char)*text++);
        for (int row = 0; row < THEME_FONT_HEIGHT; ++row)
        {
            int py = y + row;
            const uint8_t *glyph_row;
            if (py < 0 || (uint32_t)py >= surface->height)
                continue;
            glyph_row = glyph + (size_t)row * ((THEME_FONT_WIDTH + 1) / 2);
            for (int col = 0; col < THEME_FONT_WIDTH; ++col)
            {
                int px = x + col;
                uint8_t packed;
                int coverage;
                uint32_t background;
                if (px < 0 || (uint32_t)px >= surface->width)
                    continue;
                packed = glyph_row[col >> 1];
                coverage = (col & 1) ? (int)(packed & 0x0Fu) : (int)(packed >> 4);
                if (coverage == 0)
                    continue;
                background = surface->pixels[(size_t)py * surface->stride + (size_t)px];
                gfx_put_pixel(surface, px, py,
                              coverage >= 15 ? color : shell_blend_pixel(color, background, coverage));
            }
        }
        x += THEME_FONT_WIDTH;
    }
}

void gui_shell_draw_text(gfx_surface_t *surface, int x, int y, const char *text, uint32_t color)
{
    draw_text(surface, x, y, text, color);
}

/* Built-in dock, left to right: Files, Browser, Terminal, Editor.
 * Files/Browser launch their bundled PMD apps (or the installed copy).
 * The Wiki used to be a 5th dock tile; it now lives in the top-left menu
 * ("Wiki (help)"), so the dock only holds things that launch apps. */
static const char *dock_builtin_names[SHELL_DOCK_BUILTIN_ITEMS] = {
    "Files", "Browser", "Terminal", "Editor"
};

/* Installed .PMD copies of the 4 built-ins must not get a second tile:
 * the built-in tile already launches the installed copy when present
 * (dock_launch_app). These ids are the manifest ids of those packages. */
static const char *dock_builtin_ids[SHELL_DOCK_BUILTIN_ITEMS] = {
    "files", "browser", "terminal", "editor"
};

/* Entry path of the installed copy of each built-in (empty if not
 * installed), filled by dock_scan_apps(). Built-in tiles launch these
 * when present, even though they get no tile of their own. */
static char dock_builtin_entry[SHELL_DOCK_BUILTIN_ITEMS][PMD_PACKAGE_APP_PATH_MAX];

static int dock_builtin_index(const char *id)
{
    for (size_t b = 0; b < SHELL_DOCK_BUILTIN_ITEMS; ++b)
    {
        const char *want = dock_builtin_ids[b];
        size_t i = 0;
        while (id[i] && want[i])
        {
            char a = id[i];
            char c = want[i];
            if (a >= 'A' && a <= 'Z')
                a = (char)(a - 'A' + 'a');
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
            if (a != c)
                break;
            ++i;
        }
        if (id[i] == '\0' && want[i] == '\0')
            return (int)b;
    }
    return -1;
}

static int dock_str_equal(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b)
        return 0;
    while (a[i] && a[i] == b[i])
        ++i;
    return a[i] == b[i];
}

static int dock_launch_app(const char *id, const char *bundled_entry)
{
    int builtin = dock_builtin_index(id);
    if (builtin >= 0 && dock_builtin_entry[builtin][0])
        return pmd_package_launch(dock_builtin_entry[builtin]);
    for (size_t i = 0; i < dock_app_count; ++i)
    {
        if (dock_str_equal(dock_apps[i].id, id))
            return pmd_package_launch(dock_apps[i].entry_path);
    }
    if (bundled_entry)
        return pmd_package_launch(bundled_entry);
    return -1;
}

static const char dock_wiki_text[] =
    "proOS Developer Wiki\n"
    "====================\n\n"
    "DOCK (app launcher: the 4 built-ins, then installed .PMD apps)\n"
    "  Files    browse Disk0, /Users and /Temp\n"
    "  Browser  lightweight text browser (local file:// pages)\n"
    "  Terminal shell: help, ls, cat, pkg, net, run\n"
    "  Editor   open .md/.txt files from any folder (Disk0, /Users, /Temp);\n"
    "           folders tree on the left, up to 4 files open as tabs\n"
    "This wiki is in the top-left menu now. Installed copies of the 4\n"
    "built-ins launch from their built-in tile (no duplicate tiles).\n\n"
    "YOUR DATA\n"
    "  /Volumes/Disk0  boot FAT volume (bundles incl. CUSTOM.PMD)\n"
    "  /Users/         your documents (Editor/Open, survives in RAMFS)\n"
    "  /Temp/          scratch files (this wiki lives here)\n"
    "  pkg install /Volumes/Disk0/FILES.PMD  installs an app to the dock\n\n"
    "NETWORK (kernel TCP stack)\n"
    "  net dhcp                  lease IP/gateway/DNS (QEMU user-net)\n"
    "  net dns example.com       resolve via DNS cache\n"
    "  net http http://host/x    HTTP/1.0 GET over TCP (cached)\n"
    "  net cache                 ARP/DNS/HTTP cache sizes + pages\n"
    "  net ping 10.0.2.2 4       ICMP check\n"
    "  Local pages: net http http://10.0.2.2:18080/hello.txt\n\n"
    "RUNNING APPS\n"
    "  run /Volumes/Disk0/HELLO.PMD/BIN/HELLO.ELF\n"
    "  pmdcheck <file.pmd>       validate a raw ELF32 app image first\n\n"
    "BUILDING CUSTOM APPS (on the host, then `make` to embed)\n"
    "  C:    make app APP_SRC=apps/hello.c\n"
    "  C++:  make app APP_SRC=myapp.cpp   (freestanding, no exceptions/RTTI)\n"
    "  ASM:  make app APP_SRC=myapp.asm   (NASM elf32; export a `main:` label)\n"
    "  Rust: nightly rustc, target i686-unknown-none, panic=abort,\n"
    "        no_std + core only; emit an elf32 object and link it the\n"
    "        same way (not wired into the Makefile yet).\n"
    "  Apps include sdk/proos.h, define int main(void), use pmd_write()\n"
    "  etc. Link: apps/start.S + apps/runtime.c + your object with\n"
    "  apps/linker.ld == build/custom.pmd (see docs/native-applications.md).\n"
    "  Then: make        embeds CUSTOM.PMD/BIN/CUSTOM.ELF in the image\n"
    "        run /Volumes/Disk0/CUSTOM.PMD/BIN/CUSTOM.ELF\n"
    "  Keep custom images under 8192 bytes (VFS read limit).\n\n"
    "PACKAGES\n"
    "  pkg install /Volumes/Disk0/MYAPP.PMD   bundle = MANIFEST.INI +\n"
    "  BIN/<app>.ELF (+ optional ASSETS/ICON.BMP) -> dock tile.\n";

static int dock_open_wiki(void)
{
    size_t len = 0;
    while (dock_wiki_text[len])
        ++len;
    if (vfs_write_file("/Temp/WIKI.TXT", dock_wiki_text, len) < 0)
        return -1;
    return gui_editor_open_path("/Temp/WIKI.TXT");
}

static void draw_icon(gfx_surface_t *surface, int x, int y, int item, uint32_t color)
{
    gfx_fill_rect(surface, x, y, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_ICON_SIZE, color);
    gfx_draw_rect(surface, x, y, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_EDGE);
    if (item == 0)
    {
        /* Files: folder */
        gfx_fill_rect(surface, x + 6, y + 12, 24, 17, SHELL_MENU_COLOR);
        gfx_fill_rect(surface, x + 6, y + 8, 11, 5, SHELL_MENU_COLOR);
        gfx_fill_rect(surface, x + 9, y + 16, 18, 2, color);
    }
    else if (item == 1)
    {
        /* Browser: globe */
        gfx_draw_rect(surface, x + 8, y + 8, 20, 20, SHELL_MENU_COLOR);
        gfx_draw_line(surface, x + 8, y + 18, x + 27, y + 18, SHELL_MENU_COLOR);
        gfx_draw_line(surface, x + 18, y + 8, x + 18, y + 27, SHELL_MENU_COLOR);
    }
    else if (item == 2)
    {
        /* Terminal: prompt + lines */
        gfx_fill_rect(surface, x + 8, y + 8, 20, 6, SHELL_MENU_COLOR);
        gfx_fill_rect(surface, x + 8, y + 20, 20, 8, SHELL_MENU_COLOR);
    }
    else
    {
        /* Editor (4th built-in): pencil on page */
        gfx_fill_rect(surface, x + 8, y + 8, 20, 20, SHELL_MENU_COLOR);
        gfx_draw_line(surface, x + 10, y + 25, x + 25, y + 10, color);
        gfx_draw_line(surface, x + 22, y + 9, x + 27, y + 14, color);
    }
}

static uint32_t dock_color_for(const char *id)
{
    uint32_t hash = 5381u;
    for (const char *p = id; *p; ++p)
        hash = hash * 33u + (uint8_t)*p;
    return dock_app_palette[hash % (sizeof(dock_app_palette) / sizeof(dock_app_palette[0]))];
}

static uint16_t bmp_u16(const uint8_t *p, size_t off)
{
    return (uint16_t)(p[off] | ((uint16_t)p[off + 1u] << 8));
}

static uint32_t bmp_u32(const uint8_t *p, size_t off)
{
    return (uint32_t)p[off] | ((uint32_t)p[off + 1u] << 8) |
           ((uint32_t)p[off + 2u] << 16) | ((uint32_t)p[off + 3u] << 24);
}

/* Decode an uncompressed 24-bpp BMP asset into a 28x28 tile (nearest
 * neighbour). Returns 1 on success. */
static int dock_decode_bmp(const char *path, uint32_t *pixels)
{
    uint8_t *data = (uint8_t *)kalloc(VFS_INLINE_CAP);
    int length;
    int ok = 0;
    if (!data)
        return 0;
    length = vfs_read_path(path, (char *)data, VFS_INLINE_CAP);
    if (length >= 54 && data[0] == 'B' && data[1] == 'M')
    {
        uint32_t data_off = bmp_u32(data, 10);
        int32_t width = (int32_t)bmp_u32(data, 18);
        int32_t height = (int32_t)bmp_u32(data, 22);
        int top_down = height < 0;
        uint32_t rows = top_down ? (uint32_t)-height : (uint32_t)height;
        uint32_t stride = (((uint32_t)width * 3u + 3u) / 4u) * 4u;
        if (bmp_u32(data, 14) >= 40u && bmp_u16(data, 26) == 1u &&
            bmp_u16(data, 28) == 24u && bmp_u32(data, 30) == 0u &&
            width > 0 && rows > 0 &&
            (uint64_t)data_off + (uint64_t)stride * rows <= (uint32_t)length)
        {
            ok = 1;
            for (int ty = 0; ty < SHELL_DOCK_ICON_SIZE; ++ty)
            {
                uint32_t sy = (uint32_t)ty * rows / SHELL_DOCK_ICON_SIZE;
                uint32_t row = top_down ? sy : (rows - 1u - sy);
                const uint8_t *src_row = data + data_off + (size_t)row * stride;
                for (int tx = 0; tx < SHELL_DOCK_ICON_SIZE; ++tx)
                {
                    uint32_t sx = (uint32_t)tx * (uint32_t)width / SHELL_DOCK_ICON_SIZE;
                    const uint8_t *px = src_row + (size_t)sx * 3u;
                    pixels[(size_t)ty * SHELL_DOCK_ICON_SIZE + (size_t)tx] =
                        ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | (uint32_t)px[0];
                }
            }
        }
    }
    kfree(data);
    return ok;
}

static void dock_scan_apps(void)
{
    /* Static: the GUI thread stack is only CONFIG_PROC_STACK_SIZE (4 KiB)
     * and this array alone is ~2.5 KiB. */
    /* +BUILTIN: the 4 installed built-ins occupy found[] slots too. */
    static struct pmd_package_app found[SHELL_DOCK_MAX_APPS + SHELL_DOCK_BUILTIN_ITEMS];
    size_t count = 0;
    dock_app_count = 0;
    for (size_t b = 0; b < SHELL_DOCK_BUILTIN_ITEMS; ++b)
        dock_builtin_entry[b][0] = '\0';
    if (pmd_package_enumerate(NULL, found, sizeof(found) / sizeof(found[0]), &count) != 0)
        return;
    size_t kept = 0;
    for (size_t i = 0; i < count && kept < SHELL_DOCK_MAX_APPS; ++i)
    {
        size_t j;
        dock_app_t *app;
        /* Installed copies of the 4 built-ins get no tile (the built-in
         * tile launches them), but remember their entry path for it. */
        {
            int builtin = dock_builtin_index(found[i].id);
            if (builtin >= 0)
            {
                size_t p = 0;
                while (found[i].entry_path[p] &&
                       p + 1u < sizeof(dock_builtin_entry[builtin]))
                {
                    dock_builtin_entry[builtin][p] = found[i].entry_path[p];
                    ++p;
                }
                dock_builtin_entry[builtin][p] = '\0';
                continue;
            }
        }
        app = &dock_apps[kept++];
        for (j = 0; found[i].id[j] && j + 1u < sizeof(app->id); ++j)
            app->id[j] = found[i].id[j];
        app->id[j] = '\0';
        for (j = 0; found[i].name[j] && j + 1u < sizeof(app->name); ++j)
            app->name[j] = found[i].name[j];
        app->name[j] = '\0';
        for (j = 0; found[i].entry_path[j] && j + 1u < sizeof(app->entry_path); ++j)
            app->entry_path[j] = found[i].entry_path[j];
        app->entry_path[j] = '\0';
        app->color = dock_color_for(app->id);
        app->has_icon = found[i].icon_path[0] != '\0' &&
                        dock_decode_bmp(found[i].icon_path, app->icon_pixels);
    }
    dock_app_count = kept;
}

static int dock_item_count(int surface_width)
{
    int total = SHELL_DOCK_BUILTIN_ITEMS + (int)dock_app_count;
    int fit = (surface_width - 16 + SHELL_DOCK_GAP) /
              (SHELL_DOCK_ITEM_WIDTH + SHELL_DOCK_GAP);
    if (fit < SHELL_DOCK_BUILTIN_ITEMS)
        fit = SHELL_DOCK_BUILTIN_ITEMS;
    return total < fit ? total : fit;
}

static void dock_geometry(const gfx_surface_t *surface, int *x, int *y, int *width, int *count)
{
    *count = dock_item_count((int)surface->width);
    *width = *count * SHELL_DOCK_ITEM_WIDTH + (*count - 1) * SHELL_DOCK_GAP;
    *x = ((int)surface->width - *width) / 2;
    *y = (int)surface->height - GUI_SHELL_DOCK_HEIGHT;
}

static int dock_hit_item(int cursor_x, int cursor_y, int dock_x, int dock_y, int count)
{
    if (cursor_y < dock_y || cursor_y >= dock_y + SHELL_DOCK_PANEL_HEIGHT)
        return -1;
    for (int item = 0; item < count; ++item)
    {
        /* Whole slot (icon plus its 4px margins) is the click target. */
        int item_x = dock_x + item * (SHELL_DOCK_ITEM_WIDTH + SHELL_DOCK_GAP);
        if (cursor_x >= item_x && cursor_x < item_x + SHELL_DOCK_ITEM_WIDTH)
            return item;
    }
    return -1;
}

static void draw_app_icon(gfx_surface_t *surface, int x, int y, const dock_app_t *app)
{
    if (app->has_icon)
    {
        for (int row = 0; row < SHELL_DOCK_ICON_SIZE; ++row)
            for (int col = 0; col < SHELL_DOCK_ICON_SIZE; ++col)
                gfx_put_pixel(surface, x + col, y + row,
                              app->icon_pixels[(size_t)row * SHELL_DOCK_ICON_SIZE + (size_t)col]);
        gfx_draw_rect(surface, x, y, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_EDGE);
        return;
    }
    gfx_fill_rect(surface, x, y, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_ICON_SIZE, app->color);
    gfx_draw_rect(surface, x, y, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_ICON_SIZE, SHELL_DOCK_EDGE);
    /* Initial letter, centred in the tile with the shared 18px glyph. */
    {
        gui_ui_t ui;
        char initial[2];
        initial[0] = app->name[0] ? app->name[0] : '?';
        initial[1] = '\0';
        gui_ui_init(&ui, surface);
        gui_ui_set_colors(&ui, SHELL_MENU_COLOR, app->color);
        gui_ui_set_clip(&ui, x + 1, y + 1, SHELL_DOCK_ICON_SIZE - 2, SHELL_DOCK_ICON_SIZE - 2);
        gui_ui_draw_text(&ui, x + (SHELL_DOCK_ICON_SIZE - THEME_FONT_WIDTH) / 2,
                         y + (SHELL_DOCK_ICON_SIZE - THEME_FONT_HEIGHT) / 2,
                         initial, THEME_FONT_WIDTH, THEME_FONT_HEIGHT, 0);
    }
}

void gui_shell_init(void)
{
    shell_ready = 1;
    menu_open = 0;
    menu_hover = 0;
    dock_hover = -1;
    dock_selected = -1;
    dock_app_count = 0;
    dock_last_scan = 0;
    dock_scanned = 0;
}

void gui_shell_invalidate_apps(void)
{
    dock_scanned = 0;
}

/* Cycle focus to the next visible window (menu: "Window list"). */
void gui_window_list_and_focus(void)
{
    (void)gui_window_focus_next();
}

void gui_shell_render_background(gfx_surface_t *surface)
{
    uint32_t top_r, top_g, top_b;
    uint32_t bottom_r, bottom_g, bottom_b;
    uint32_t height;
    if (!surface || !surface->pixels || surface->height == 0)
        return;
    /* Smooth vertical gradient: interpolate every scanline between the two
     * theme colours instead of drawing eight hard bands. */
    top_r = (SHELL_WALLPAPER_TOP >> 16) & 0xFFu;
    top_g = (SHELL_WALLPAPER_TOP >> 8) & 0xFFu;
    top_b = SHELL_WALLPAPER_TOP & 0xFFu;
    bottom_r = (SHELL_WALLPAPER_BOTTOM >> 16) & 0xFFu;
    bottom_g = (SHELL_WALLPAPER_BOTTOM >> 8) & 0xFFu;
    bottom_b = SHELL_WALLPAPER_BOTTOM & 0xFFu;
    height = surface->height;
    for (uint32_t y = 0; y < height; ++y)
    {
        uint32_t t = height > 1u ? (y * 255u) / (height - 1u) : 0u;
        uint32_t inv = 255u - t;
        uint32_t r = (top_r * inv + bottom_r * t) / 255u;
        uint32_t g = (top_g * inv + bottom_g * t) / 255u;
        uint32_t b = (top_b * inv + bottom_b * t) / 255u;
        uint32_t color = (r << 16) | (g << 8) | b;
        uint32_t *line = surface->pixels + (size_t)y * surface->stride;
        for (uint32_t x = 0; x < surface->width; ++x)
            line[x] = color;
    }
    for (int i = 0; i < 5; ++i)
    {
        int y = (int)surface->height / 3 + i * 22;
        gfx_draw_line(surface, 0, y, (int)surface->width, y - 34, SHELL_WALLPAPER_LINE);
    }
}

static void append_str(char *dst, size_t *pos, size_t cap, const char *src)
{
    while (src && *src && *pos + 1 < cap)
        dst[(*pos)++] = *src++;
    dst[*pos] = '\0';
}

static void append_u32_simple(char *dst, size_t *pos, size_t cap, uint32_t value)
{
    char tmp[12];
    size_t n = 0;
    if (value == 0)
        tmp[n++] = '0';
    while (value > 0 && n < sizeof(tmp))
    {
        tmp[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n > 0 && *pos + 1 < cap)
        dst[(*pos)++] = tmp[--n];
    dst[*pos] = '\0';
}

static void ui_bar_text(gfx_surface_t *surface, int x, int y, const char *text,
                        uint32_t fg, uint32_t bg)
{
    gui_ui_t ui;
    gui_ui_init(&ui, surface);
    gui_ui_set_colors(&ui, fg, bg);
    gui_ui_draw_text(&ui, x, y, text, (int)surface->width - x, THEME_FONT_HEIGHT, 0);
}

#define SHELL_MENU_ITEM_HEIGHT 32
#define SHELL_MENU_ITEM_COUNT  11
#define SHELL_MENU_WIDTH       236
#define SHELL_MENU_HEIGHT      (SHELL_MENU_ITEM_COUNT * SHELL_MENU_ITEM_HEIGHT + 8)
#define SHELL_MENU_PANEL_X 10
#define SHELL_MENU_BUTTON_X 88
#define SHELL_MENU_BUTTON_Y 4
#define SHELL_MENU_BUTTON_WIDTH 60
#define SHELL_MENU_BUTTON_HEIGHT (GUI_SHELL_MENU_HEIGHT - 8)

static int menu_item_at(int cursor_x, int cursor_y)
{
    if (!menu_open || cursor_x < SHELL_MENU_PANEL_X ||
        cursor_x >= SHELL_MENU_PANEL_X + SHELL_MENU_WIDTH)
        return -1;
    if (cursor_y < GUI_SHELL_MENU_HEIGHT + 4 ||
        cursor_y >= GUI_SHELL_MENU_HEIGHT + 4 + SHELL_MENU_ITEM_COUNT * SHELL_MENU_ITEM_HEIGHT)
        return -1;
    return (cursor_y - (GUI_SHELL_MENU_HEIGHT + 4)) / SHELL_MENU_ITEM_HEIGHT;
}

void gui_shell_render_overlay(gfx_surface_t *surface)
{
    int dock_x;
    int dock_y;
    int dock_width;
    uint64_t ticks;
    char status_text[64];
    char clock_text[16];
    if (!surface || !surface->pixels)
        return;

    /* Clean top status bar: brand label, one bordered Menu button, and
     * read-only RAM/clock text. No hidden click targets. */
    gfx_fill_rect(surface, 0, 0, (int)surface->width, GUI_SHELL_MENU_HEIGHT, SHELL_MENU_COLOR);
    gfx_fill_rect(surface, 0, GUI_SHELL_MENU_HEIGHT - 1, (int)surface->width, 1, SHELL_MENU_EDGE);

    ui_bar_text(surface, 14, (GUI_SHELL_MENU_HEIGHT - THEME_FONT_HEIGHT) / 2,
                "proOS", SHELL_MENU_TEXT, SHELL_MENU_COLOR);
    gfx_fill_rect(surface, 80, 8, 1, GUI_SHELL_MENU_HEIGHT - 16, SHELL_MENU_EDGE);
    gfx_fill_rect(surface, SHELL_MENU_BUTTON_X, SHELL_MENU_BUTTON_Y,
                  SHELL_MENU_BUTTON_WIDTH, SHELL_MENU_BUTTON_HEIGHT,
                  menu_open ? SHELL_MENU_PANEL : SHELL_MENU_COLOR);
    gfx_draw_rect(surface, SHELL_MENU_BUTTON_X, SHELL_MENU_BUTTON_Y,
                  SHELL_MENU_BUTTON_WIDTH, SHELL_MENU_BUTTON_HEIGHT,
                  menu_open ? SHELL_MENU_TEXT : SHELL_MENU_EDGE);
    ui_bar_text(surface, SHELL_MENU_BUTTON_X + 8,
                SHELL_MENU_BUTTON_Y + (SHELL_MENU_BUTTON_HEIGHT - THEME_FONT_HEIGHT) / 2,
                "Menu", menu_open ? SHELL_MENU_TEXT : SHELL_MENU_MUTED,
                menu_open ? SHELL_MENU_PANEL : SHELL_MENU_COLOR);

    ticks = get_ticks();
    uint32_t pit_hz = pit_get_frequency();
    uint32_t seconds = pit_hz ? ((uint32_t)ticks / pit_hz) : (uint32_t)ticks;
    uint32_t mins = (seconds / 60u) % 100u;
    uint32_t secs = seconds % 60u;

    clock_text[0] = (char)('0' + (mins / 10u));
    clock_text[1] = (char)('0' + (mins % 10u));
    clock_text[2] = ':';
    clock_text[3] = (char)('0' + (secs / 10u));
    clock_text[4] = (char)('0' + (secs % 10u));
    clock_text[5] = '\0';

    uint32_t ram_mb_used = (uint32_t)(memory_used_bytes() / (1024u * 1024u));
    uint32_t ram_mb_total = (uint32_t)(memory_total_bytes() / (1024u * 1024u));
    size_t sp = 0;
    status_text[0] = '\0';
    /* Clean status bar: free memory only. */
    append_str(status_text, &sp, sizeof(status_text), "RAM ");
    append_u32_simple(status_text, &sp, sizeof(status_text), ram_mb_used);
    append_str(status_text, &sp, sizeof(status_text), " / ");
    append_u32_simple(status_text, &sp, sizeof(status_text), ram_mb_total);
    append_str(status_text, &sp, sizeof(status_text), " MB");

    int bar_text_y = (GUI_SHELL_MENU_HEIGHT - THEME_FONT_HEIGHT) / 2;
    int right_edge = (int)surface->width - 14;
    int clock_w = 5 * THEME_FONT_WIDTH;
    int clock_x = right_edge - clock_w;
    int pill_x = clock_x - 14;
    int status_w = (int)sp * THEME_FONT_WIDTH;
    int status_x = pill_x - 14 - status_w;

    if (status_x > 230)
    {
        ui_bar_text(surface, status_x, bar_text_y, status_text, SHELL_MENU_MUTED, SHELL_MENU_COLOR);
        gfx_fill_rect(surface, pill_x, 8, 1, GUI_SHELL_MENU_HEIGHT - 16, SHELL_MENU_EDGE);
    }
    ui_bar_text(surface, clock_x, bar_text_y, clock_text, SHELL_MENU_TEXT, SHELL_MENU_COLOR);

    if (!dock_scanned || ticks - dock_last_scan >= SHELL_DOCK_RESCAN_TICKS)
    {
        dock_scan_apps();
        dock_scanned = 1;
        dock_last_scan = ticks;
    }
    {
        int dock_count;
        dock_geometry(surface, &dock_x, &dock_y, &dock_width, &dock_count);
        gfx_fill_rect(surface, dock_x - 8, dock_y, dock_width + 16,
                      SHELL_DOCK_PANEL_HEIGHT, SHELL_DOCK_COLOR);
        gfx_draw_rect(surface, dock_x - 8, dock_y, dock_width + 16,
                      SHELL_DOCK_PANEL_HEIGHT, SHELL_DOCK_EDGE);
        for (int item = 0; item < dock_count; ++item)
        {
            /* Icon centred in its slot: (44-36)/2 = 4px each side. */
            int item_x = dock_x + item * (SHELL_DOCK_ITEM_WIDTH + SHELL_DOCK_GAP) + 4;
            int icon_y = dock_y + (SHELL_DOCK_PANEL_HEIGHT - SHELL_DOCK_ICON_SIZE) / 2;
            if (item < SHELL_DOCK_BUILTIN_ITEMS)
            {
                uint32_t color = item == dock_selected ? SHELL_DOCK_SELECTED : SHELL_DOCK_ICON;
                if (item == dock_hover)
                    color = SHELL_DOCK_HOVER;
                draw_icon(surface, item_x, icon_y, item, color);
            }
            else
            {
                const dock_app_t *app = &dock_apps[(size_t)(item - SHELL_DOCK_BUILTIN_ITEMS)];
                draw_app_icon(surface, item_x, icon_y, app);
                if (item == dock_hover)
                    gfx_draw_rect(surface, item_x - 2, icon_y - 2,
                                  SHELL_DOCK_ICON_SIZE + 4, SHELL_DOCK_ICON_SIZE + 4,
                                  SHELL_DOCK_HOVER);
            }
        }
        if (dock_hover >= 0 && dock_hover < dock_count)
        {
            const char *name = (dock_hover < SHELL_DOCK_BUILTIN_ITEMS)
                                   ? dock_builtin_names[dock_hover]
                                   : dock_apps[(size_t)(dock_hover - SHELL_DOCK_BUILTIN_ITEMS)].name;
            size_t name_len = 0;
            int label_x;
            while (name[name_len])
                ++name_len;
            label_x = dock_x - 8 +
                      (dock_width + 16 - (int)name_len * THEME_FONT_WIDTH) / 2;
            if (label_x < 8)
                label_x = 8;
            ui_bar_text(surface, label_x, dock_y - (THEME_FONT_HEIGHT + 4), name,
                        SHELL_MENU_TEXT, SHELL_WALLPAPER_BOTTOM);
        }
    }

    if (menu_open)
    {
        static const char *const items[SHELL_MENU_ITEM_COUNT] = {
            "About proOS",
            "Wiki (help)",
            "Cascade windows",
            "Tile side by side",
            "Tile top to bottom",
            "Maximize window",
            "Send window to back",
            "Window list",
            "Log Out (CLI)",
            "Reboot",
            "Shut Down"
        };
        gfx_fill_rect(surface, SHELL_MENU_PANEL_X, GUI_SHELL_MENU_HEIGHT, SHELL_MENU_WIDTH,
                      SHELL_MENU_HEIGHT, SHELL_MENU_PANEL);
        gfx_draw_rect(surface, SHELL_MENU_PANEL_X, GUI_SHELL_MENU_HEIGHT, SHELL_MENU_WIDTH,
                      SHELL_MENU_HEIGHT, SHELL_MENU_EDGE);
        for (int i = 0; i < SHELL_MENU_ITEM_COUNT; ++i)
        {
            int iy = GUI_SHELL_MENU_HEIGHT + 4 + i * SHELL_MENU_ITEM_HEIGHT;
            int active = (menu_hover == i);
            uint32_t row_bg = active ? THEME_MENU_BUTTON_HOVER : SHELL_MENU_PANEL;
            uint32_t row_fg = (i == SHELL_MENU_ITEM_COUNT - 1) ? THEME_DANGER
                                                               : SHELL_MENU_TEXT;
            if (active)
                gfx_fill_rect(surface, SHELL_MENU_PANEL_X + 2, iy, SHELL_MENU_WIDTH - 4,
                              SHELL_MENU_ITEM_HEIGHT, row_bg);
            ui_bar_text(surface, SHELL_MENU_PANEL_X + 10,
                        iy + (SHELL_MENU_ITEM_HEIGHT - THEME_FONT_HEIGHT) / 2,
                        items[i], row_fg, row_bg);
        }
    }
}

int gui_shell_dispatch(const gui_event_t *event, int cursor_x, int cursor_y)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    int dock_x;
    int dock_y;
    int dock_width;
    int dock_count;
    int dock_item;
    if (!shell_ready || !event || !framebuffer)
        return 0;
    {
        gfx_surface_t probe;
        probe.pixels = (uint32_t *)1;
        probe.width = framebuffer->width;
        probe.height = framebuffer->height;
        probe.stride = framebuffer->width;
        dock_geometry(&probe, &dock_x, &dock_y, &dock_width, &dock_count);
    }
    dock_item = dock_hit_item(cursor_x, cursor_y, dock_x, dock_y, dock_count);
    if (event->type == GUI_EVENT_MOUSE_MOVE)
    {
        int prev_dock = dock_hover;
        int prev_menu = menu_hover;
        dock_hover = dock_item;
        menu_hover = menu_item_at(cursor_x, cursor_y);
        if (dock_hover != prev_dock || menu_hover != prev_menu)
            gui_compositor_request_redraw();
        return 0;
    }
    if (event->type != GUI_EVENT_MOUSE_BUTTON_DOWN ||
        event->code != GUI_MOUSE_BUTTON_CODE_LEFT)
        return 0;
    if (menu_open)
    {
        int choice = menu_item_at(cursor_x, cursor_y);
        menu_open = 0;
        menu_hover = -1;
        gui_compositor_request_redraw();
        if (choice == 0)
        {
            if (gui_terminal_open() == 0)
            {
                if (gui_terminal_execute("about") < 0)
                    klog_error("gui: failed to run about in terminal");
            }
            return 1;
        }
        if (choice == 1)
        {
            /* Wiki moved here from the dock: dock holds apps only. */
            if (dock_open_wiki() < 0)
                klog_error("gui: failed to open Wiki");
            return 1;
        }
        /* Window management. Arrange/reorder act on all visible windows;
         * maximize/send-to-back act on the focused one. */
        if (choice == 2)
        {
            gui_window_arrange_cascade();
            return 1;
        }
        if (choice == 3)
        {
            gui_window_arrange_tile_side_by_side();
            return 1;
        }
        if (choice == 4)
        {
            gui_window_arrange_tile_top_bottom();
            return 1;
        }
        if (choice == 5)
        {
            gui_window_t *focused = gui_window_focused();
            if (focused)
                gui_window_toggle_maximize(focused);
            return 1;
        }
        if (choice == 6)
        {
            gui_window_t *focused = gui_window_focused();
            if (focused)
                gui_window_lower(focused);
            return 1;
        }
        if (choice == 7)
        {
            gui_window_list_and_focus();
            return 1;
        }
        if (choice == 8)
        {
            cli_request_recovery();
            return 1;
        }
        if (choice == 9)
        {
            klog_info("gui: reboot requested from menu");
            outb(0x64, 0xFE);
            return 1;
        }
        if (choice == 10)
        {
            klog_info("gui: shutdown requested from menu");
            power_shutdown();
            return 1;
        }
        return choice >= 0 ? 1 : 0;
    }
    if (cursor_x >= SHELL_MENU_BUTTON_X &&
        cursor_x < SHELL_MENU_BUTTON_X + SHELL_MENU_BUTTON_WIDTH &&
        cursor_y >= SHELL_MENU_BUTTON_Y &&
        cursor_y < SHELL_MENU_BUTTON_Y + SHELL_MENU_BUTTON_HEIGHT)
    {
        menu_open = 1;
        menu_hover = -1;
        gui_compositor_request_redraw();
        return 1;
    }
    if (dock_item >= 0)
    {
        dock_selected = dock_item;
        if (dock_item == 0)
        {
            if (dock_launch_app("files", "/Volumes/Disk0/FILES.PMD/BIN/FILES.ELF") < 0)
                klog_error("gui: failed to launch Files");
        }
        else if (dock_item == 1)
        {
            if (dock_launch_app("browser", "/Volumes/Disk0/BROWSER.PMD/BIN/BROWSER.ELF") < 0)
                klog_error("gui: failed to launch Browser");
        }
        else if (dock_item == 2 && gui_terminal_open() < 0)
            klog_error("gui: failed to open dock terminal");
        else if (dock_item == 3 && gui_editor_open() < 0)
            klog_error("gui: failed to open Editor");
        else if (dock_item >= SHELL_DOCK_BUILTIN_ITEMS &&
                 dock_item < SHELL_DOCK_BUILTIN_ITEMS + (int)dock_app_count)
        {
            dock_app_t *app = &dock_apps[(size_t)(dock_item - SHELL_DOCK_BUILTIN_ITEMS)];
            if (app->id[0] == 'E' && app->id[1] == 'D' && app->id[2] == 'I' &&
                app->id[3] == 'T' && app->id[4] == 'O' && app->id[5] == 'R' &&
                app->id[6] == '\0')
            {
                if (gui_editor_open() < 0)
                    klog_error("gui: failed to open editor");
            }
            else if (pmd_package_launch(app->entry_path) < 0)
                klog_error("gui: failed to launch dock app");
        }
        return 1;
    }
    return 0;
}
