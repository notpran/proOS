#include "ui.h"

#include "compositor.h"
#include "font18.h"
#include "theme.h"

#include <limits.h>
#include <stddef.h>

#define GUI_UI_GLYPH_WIDTH THEME_FONT_WIDTH
#define GUI_UI_GLYPH_HEIGHT THEME_FONT_HEIGHT
#define GUI_UI_GLYPH_ROW_BYTES GUI_FONT18_ROW_BYTES

static size_t str_len(const char *text);

static int clamp_int64(int64_t value)
{
    if (value < INT_MIN)
        return INT_MIN;
    if (value > INT_MAX)
        return INT_MAX;
    return (int)value;
}

void gui_ui_init(gui_ui_t *ui, gfx_surface_t *surface)
{
    if (!ui)
        return;
    ui->surface = surface;
    ui->foreground = THEME_WHITE;
    ui->background = THEME_BLACK;
    ui->character_spacing = 0;
    ui->line_spacing = 0;
    ui->clip_x = 0;
    ui->clip_y = 0;
    ui->clip_width = surface ? clamp_int64(surface->width) : 0;
    ui->clip_height = surface ? clamp_int64(surface->height) : 0;
}

void gui_ui_set_colors(gui_ui_t *ui, uint32_t foreground, uint32_t background)
{
    if (!ui)
        return;
    ui->foreground = foreground;
    ui->background = background;
}

void gui_ui_set_spacing(gui_ui_t *ui, int character_spacing, int line_spacing)
{
    if (!ui)
        return;
    ui->character_spacing = character_spacing < 0 ? 0 : character_spacing;
    ui->line_spacing = line_spacing < 0 ? 0 : line_spacing;
}

void gui_ui_set_clip(gui_ui_t *ui, int x, int y, int width, int height)
{
    int64_t left = x;
    int64_t top = y;
    int64_t right = left + width;
    int64_t bottom = top + height;
    if (!ui || !ui->surface || width <= 0 || height <= 0)
    {
        if (ui)
        {
            ui->clip_x = 0;
            ui->clip_y = 0;
            ui->clip_width = 0;
            ui->clip_height = 0;
        }
        return;
    }
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > (int64_t)ui->surface->width)
        right = ui->surface->width;
    if (bottom > (int64_t)ui->surface->height)
        bottom = ui->surface->height;
    if (right <= left || bottom <= top)
    {
        ui->clip_x = 0;
        ui->clip_y = 0;
        ui->clip_width = 0;
        ui->clip_height = 0;
        return;
    }
    ui->clip_x = (int)left;
    ui->clip_y = (int)top;
    ui->clip_width = (int)(right - left);
    ui->clip_height = (int)(bottom - top);
}

void gui_ui_fill_rect(gui_ui_t *ui, int x, int y, int width, int height, uint32_t color)
{
    int64_t left = x;
    int64_t top = y;
    int64_t right = left + width;
    int64_t bottom = top + height;
    int64_t clip_right;
    int64_t clip_bottom;
    if (!ui || !ui->surface || width <= 0 || height <= 0 ||
        ui->clip_width <= 0 || ui->clip_height <= 0)
        return;
    clip_right = (int64_t)ui->clip_x + ui->clip_width;
    clip_bottom = (int64_t)ui->clip_y + ui->clip_height;
    if (left < ui->clip_x)
        left = ui->clip_x;
    if (top < ui->clip_y)
        top = ui->clip_y;
    if (right > clip_right)
        right = clip_right;
    if (bottom > clip_bottom)
        bottom = clip_bottom;
    if (right <= left || bottom <= top)
        return;
    gfx_fill_rect(ui->surface, (int)left, (int)top,
                  (int)(right - left), (int)(bottom - top), color);
}

void gui_ui_draw_rect(gui_ui_t *ui, int x, int y, int width, int height, uint32_t color)
{
    if (width <= 0 || height <= 0)
        return;
    gui_ui_fill_rect(ui, x, y, width, 1, color);
    gui_ui_fill_rect(ui, x, clamp_int64((int64_t)y + height - 1), width, 1, color);
    gui_ui_fill_rect(ui, x, y, 1, height, color);
    gui_ui_fill_rect(ui, clamp_int64((int64_t)x + width - 1), y, 1, height, color);
}

static int64_t multiply_divide(int64_t value, int64_t multiplier, int64_t divisor);

void gui_ui_draw_line(gui_ui_t *ui, int x0, int y0, int x1, int y1, uint32_t color)
{
    int64_t left;
    int64_t right;
    int64_t top;
    int64_t bottom;
    int64_t ax = x0;
    int64_t ay = y0;
    int64_t bx = x1;
    int64_t by = y1;
    if (!ui || !ui->surface || ui->clip_width <= 0 || ui->clip_height <= 0)
        return;
    for (;;)
    {
        uint32_t code_a = 0;
        uint32_t code_b = 0;
        uint32_t outside;
        int64_t dx;
        int64_t dy;
        left = ui->clip_x;
        top = ui->clip_y;
        right = left + ui->clip_width - 1;
        bottom = top + ui->clip_height - 1;
        if (ax < left)
            code_a |= 1u;
        else if (ax > right)
            code_a |= 2u;
        if (ay < top)
            code_a |= 4u;
        else if (ay > bottom)
            code_a |= 8u;
        if (bx < left)
            code_b |= 1u;
        else if (bx > right)
            code_b |= 2u;
        if (by < top)
            code_b |= 4u;
        else if (by > bottom)
            code_b |= 8u;
        if ((code_a | code_b) == 0)
        {
            gfx_draw_line(ui->surface, (int)ax, (int)ay, (int)bx, (int)by, color);
            return;
        }
        if (code_a & code_b)
            return;
        outside = code_a ? code_a : code_b;
        dx = bx - ax;
        dy = by - ay;
        if (outside & 4u)
        {
            int64_t offset = top - ay;
            ax = ax + multiply_divide(dx, offset, dy);
            ay = top;
        }
        else if (outside & 8u)
        {
            int64_t offset = bottom - ay;
            ax = ax + multiply_divide(dx, offset, dy);
            ay = bottom;
        }
        else if (outside & 2u)
        {
            int64_t offset = right - ax;
            ay = ay + multiply_divide(dy, offset, dx);
            ax = right;
        }
        else
        {
            int64_t offset = left - ax;
            ay = ay + multiply_divide(dy, offset, dx);
            ax = left;
        }
        if (outside == code_a)
        {
            x0 = clamp_int64(ax);
            y0 = clamp_int64(ay);
            ax = x0;
            ay = y0;
        }
        else
        {
            x1 = clamp_int64(ax);
            y1 = clamp_int64(ay);
            bx = x1;
            by = y1;
        }
    }
}

const uint8_t *gui_theme_glyph(unsigned char value)
{
    if (value < 32u || value > 127u)
        value = '?';
    return font18x11[value - 32u];
}

static const uint8_t *glyph_for(unsigned char value)
{
    return gui_theme_glyph(value);
}

static int64_t multiply_divide(int64_t value, int64_t multiplier, int64_t divisor)
{
    uint64_t first = (uint64_t)(value < 0 ? -value : value);
    uint64_t second = (uint64_t)(multiplier < 0 ? -multiplier : multiplier);
    uint64_t denominator = (uint64_t)(divisor < 0 ? -divisor : divisor);
    uint64_t product;
    uint64_t remainder = 0;
    uint64_t quotient = 0;
    if (denominator == 0)
        return 0;
    product = first * second;
    for (int bit = 63; bit >= 0; --bit)
    {
        remainder = (remainder << 1) | ((product >> bit) & 1u);
        if (remainder >= denominator)
        {
            remainder -= denominator;
            quotient |= (uint64_t)1 << bit;
        }
    }
    int64_t result = (int64_t)quotient;
    return (((value < 0) != (multiplier < 0)) != (divisor < 0)) ? -result : result;
}

static uint32_t blend_rgb(uint32_t foreground, uint32_t background, int coverage)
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

static void draw_glyph(gui_ui_t *ui, int x, int y, unsigned char value)
{
    /* Write one 11x22 cell directly into the surface. Each pixel has a
     * 4-bit coverage value so the 18px font blends with the background. */
    const uint8_t *glyph = glyph_for(value);
    gfx_surface_t *surface = ui->surface;
    uint32_t foreground = ui->foreground;
    uint32_t background = ui->background;
    int clip_left = ui->clip_x;
    int clip_top = ui->clip_y;
    int clip_right = clip_left + ui->clip_width;
    int clip_bottom = clip_top + ui->clip_height;
    if (!surface || !surface->pixels || ui->clip_width <= 0 || ui->clip_height <= 0)
        return;
    for (int row = 0; row < GUI_UI_GLYPH_HEIGHT; ++row)
    {
        int py = y + row;
        uint32_t *line;
        const uint8_t *glyph_row;
        if (py < clip_top || py >= clip_bottom ||
            py < 0 || (uint32_t)py >= surface->height)
            continue;
        line = surface->pixels + (size_t)py * surface->stride;
        glyph_row = glyph + (size_t)row * GUI_UI_GLYPH_ROW_BYTES;
        for (int col = 0; col < GUI_UI_GLYPH_WIDTH; ++col)
        {
            int px = x + col;
            uint8_t packed;
            int coverage;
            if (px < clip_left || px >= clip_right ||
                px < 0 || (uint32_t)px >= surface->width)
                continue;
            packed = glyph_row[col >> 1];
            coverage = (col & 1) ? (int)(packed & 0x0Fu) : (int)(packed >> 4);
            if (coverage == 0)
                line[px] = background;
            else if (coverage >= 15)
                line[px] = foreground;
            else
                line[px] = blend_rgb(foreground, background, coverage);
        }
    }
}

void gui_ui_draw_text(gui_ui_t *ui, int x, int y, const char *text,
                      int max_width, int max_height, int wrap)
{
    int64_t cursor_x = x;
    int64_t cursor_y = y;
    int64_t start_x = x;
    int64_t cell_width;
    int64_t line_height;
    if (!ui || !text || !ui->surface)
        return;
    cell_width = GUI_UI_GLYPH_WIDTH + ui->character_spacing;
    line_height = GUI_UI_GLYPH_HEIGHT + ui->line_spacing;
    while (*text)
    {
        unsigned char value = (unsigned char)*text++;
        if (value == '\r')
        {
            cursor_x = start_x;
            continue;
        }
        if (value == '\n')
        {
            cursor_x = start_x;
            cursor_y += line_height;
            continue;
        }
        if (wrap && max_width > 0 && cursor_x != start_x &&
            cursor_x + GUI_UI_GLYPH_WIDTH > start_x + max_width)
        {
            cursor_x = start_x;
            cursor_y += line_height;
        }
        if (max_height > 0 && cursor_y + GUI_UI_GLYPH_HEIGHT > (int64_t)y + max_height)
            break;
        if (cursor_x >= INT_MIN && cursor_x <= INT_MAX &&
            cursor_y >= INT_MIN && cursor_y <= INT_MAX)
            draw_glyph(ui, (int)cursor_x, (int)cursor_y, value);
        cursor_x += cell_width;
        if (max_width > 0 && cursor_x > start_x + max_width)
        {
            if (!wrap)
                break;
            cursor_x = start_x;
            cursor_y += line_height;
        }
    }
}

void gui_ui_draw_bitmap_1bpp(gui_ui_t *ui, int x, int y, uint32_t width, uint32_t height,
                            const uint8_t *bitmap, uint32_t foreground, uint32_t background,
                            int transparent_background)
{
    uint32_t bytes_per_row;
    if (width > UINT32_MAX - 7u)
        return;
    bytes_per_row = (width + 7u) / 8u;
    if (!ui || !ui->surface || !bitmap || width == 0 || height == 0)
        return;
    if ((size_t)bytes_per_row > (size_t)-1 / height)
        return;
    for (uint32_t row = 0; row < height; ++row)
    {
        for (uint32_t col = 0; col < width; ++col)
        {
            int64_t px = (int64_t)x + col;
            int64_t py = (int64_t)y + row;
            uint8_t bits = bitmap[(size_t)row * bytes_per_row + col / 8u];
            int set = (bits & (uint8_t)(0x80u >> (col & 7u))) != 0;
            if (px < INT_MIN || px > INT_MAX || py < INT_MIN || py > INT_MAX ||
                px < ui->clip_x || py < ui->clip_y ||
                px >= (int64_t)ui->clip_x + ui->clip_width ||
                py >= (int64_t)ui->clip_y + ui->clip_height)
                continue;
            if (set)
                gfx_put_pixel(ui->surface, (int)px, (int)py, foreground);
            else if (!transparent_background)
                gfx_put_pixel(ui->surface, (int)px, (int)py, background);
        }
    }
}

void gui_ui_draw_button(gui_ui_t *ui, int x, int y, int width, int height,
                        const char *label, int pressed)
{
    uint32_t fill = pressed ? THEME_BUTTON_PRESSED : THEME_BUTTON;
    uint32_t edge = pressed ? THEME_BUTTON_EDGE_DOWN : THEME_BUTTON_EDGE;
    uint32_t old_foreground;
    uint32_t old_background;
    int old_clip_x;
    int old_clip_y;
    int old_clip_width;
    int old_clip_height;
    size_t label_length = label ? str_len(label) : 0;
    int label_width = label_length > (size_t)INT_MAX / GUI_UI_GLYPH_WIDTH
                          ? INT_MAX
                          : (int)label_length * GUI_UI_GLYPH_WIDTH;
    if (!ui || width <= 0 || height <= 0)
        return;
    old_foreground = ui->foreground;
    old_background = ui->background;
    old_clip_x = ui->clip_x;
    old_clip_y = ui->clip_y;
    old_clip_width = ui->clip_width;
    old_clip_height = ui->clip_height;
    gui_ui_fill_rect(ui, x, y, width, height, fill);
    gui_ui_draw_rect(ui, x, y, width, height, edge);
    if (label)
    {
        int label_x = clamp_int64((int64_t)x + ((int64_t)width - label_width) / 2);
        int label_y = clamp_int64((int64_t)y + ((int64_t)height - GUI_UI_GLYPH_HEIGHT) / 2);
        gui_ui_set_clip(ui, clamp_int64((int64_t)x + 2), clamp_int64((int64_t)y + 2),
                        width - 4, height - 4);
        gui_ui_set_colors(ui, THEME_WHITE, fill);
        gui_ui_draw_text(ui, label_x, label_y, label, width - 4, height, 0);
    }
    gui_ui_set_colors(ui, old_foreground, old_background);
    ui->clip_x = old_clip_x;
    ui->clip_y = old_clip_y;
    ui->clip_width = old_clip_width;
    ui->clip_height = old_clip_height;
}

/* ---- widget layer ------------------------------------------------------ */

void gui_ui_draw_panel(gui_ui_t *ui, int x, int y, int width, int height,
                       uint32_t background, uint32_t edge)
{
    if (!ui || width <= 0 || height <= 0)
        return;
    gui_ui_fill_rect(ui, x, y, width, height, background);
    gui_ui_draw_rect(ui, x, y, width, height, edge);
}

void gui_ui_draw_text_field(gui_ui_t *ui, int x, int y, int width, int height,
                            const char *text, int caret, int focused)
{
    int old_clip_x;
    int old_clip_y;
    int old_clip_width;
    int old_clip_height;
    uint32_t old_foreground;
    uint32_t old_background;
    const char *value = text ? text : "";
    int length = (int)str_len(value);
    int pad = 6;
    int cells;
    int first = 0;
    int text_y;
    if (!ui || width <= 2 * pad || height <= 0)
        return;
    if (caret < 0)
        caret = 0;
    if (caret > length)
        caret = length;
    cells = (width - 2 * pad) / THEME_FONT_WIDTH;
    if (cells < 1)
        cells = 1;
    if (caret >= cells)
        first = caret - cells + 1;
    if (first > length)
        first = length;
    old_clip_x = ui->clip_x;
    old_clip_y = ui->clip_y;
    old_clip_width = ui->clip_width;
    old_clip_height = ui->clip_height;
    old_foreground = ui->foreground;
    old_background = ui->background;
    gui_ui_fill_rect(ui, x, y, width, height, THEME_PANEL_ALT);
    gui_ui_draw_rect(ui, x, y, width, height,
                     focused ? THEME_ACCENT : THEME_EDGE);
    text_y = y + (height - THEME_FONT_HEIGHT) / 2;
    gui_ui_set_clip(ui, x + pad, y + 2, width - 2 * pad, height - 4);
    gui_ui_set_colors(ui, THEME_TEXT, THEME_PANEL_ALT);
    gui_ui_draw_text(ui, x + pad - first * THEME_FONT_WIDTH, text_y, value,
                     width - pad, height, 0);
    if (focused)
    {
        int caret_x = x + pad + (caret - first) * THEME_FONT_WIDTH;
        gui_ui_fill_rect(ui, caret_x, y + 4, 2, height - 8, THEME_WARN);
    }
    gui_ui_set_colors(ui, old_foreground, old_background);
    ui->clip_x = old_clip_x;
    ui->clip_y = old_clip_y;
    ui->clip_width = old_clip_width;
    ui->clip_height = old_clip_height;
}

void gui_ui_draw_list_item(gui_ui_t *ui, int x, int y, int width, int height,
                           const char *label, const char *detail, int selected,
                           uint32_t background)
{
    uint32_t row_bg = selected ? THEME_SELECTION : background;
    int label_width = 14 * THEME_FONT_WIDTH;
    int text_y = y + (height - THEME_FONT_HEIGHT) / 2;
    if (!ui || width <= 0 || height <= 0)
        return;
    if (selected)
        gui_ui_fill_rect(ui, x, y, width, height, row_bg);
    gui_ui_set_colors(ui, selected ? THEME_WARN : THEME_ACCENT_GREEN, row_bg);
    gui_ui_draw_text(ui, x + 6, text_y, label ? label : "",
                     label_width - 8, height, 0);
    if (detail && detail[0] && width > label_width + 14)
    {
        gui_ui_set_colors(ui, THEME_TEXT_DIM, row_bg);
        gui_ui_draw_text(ui, x + 6 + label_width, text_y, detail,
                         width - label_width - 12, height, 0);
    }
}

void gui_ui_draw_list(gui_ui_t *ui, int x, int y, int width, int row_height,
                      const char *const *labels, const char *const *details,
                      int count, int selected, int visible_rows)
{
    int first = 0;
    if (!ui || !labels || count <= 0 || row_height <= 0 || width <= 4)
        return;
    if (visible_rows <= 0 || visible_rows > count)
        visible_rows = count;
    if (selected >= visible_rows)
        first = selected - visible_rows + 1;
    if (first > count - visible_rows)
        first = count - visible_rows;
    if (first < 0)
        first = 0;
    gui_ui_draw_panel(ui, x, y, width, visible_rows * row_height + 8,
                      THEME_PANEL_ALT, THEME_EDGE);
    for (int row = 0; row < visible_rows && first + row < count; ++row)
    {
        int index = first + row;
        gui_ui_draw_list_item(ui, x + 2, y + 4 + row * row_height, width - 4,
                              row_height, labels[index],
                              details ? details[index] : NULL,
                              index == selected, THEME_PANEL_ALT);
    }
}

static size_t str_len(const char *text)
{
    size_t length = 0;
    if (text)
        while (text[length])
            ++length;
    return length;
}

void gui_ui_request_redraw(gui_window_t *window)
{
    if (window && window->id != 0)
        gui_compositor_request_redraw();
}
