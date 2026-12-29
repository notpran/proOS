#include "editor.h"

#include "compositor.h"
#include "input.h"
#include "ui.h"
#include "theme.h"
#include "window.h"
#include "../kernel/proc.h"
#include "../kernel/vfs.h"

#include <stddef.h>
#include <stdint.h>

#define EDITOR_TEXT_CAPACITY VFS_INLINE_CAP
#define EDITOR_PATH_CAPACITY VFS_MAX_PATH
#define EDITOR_TOOLBAR_HEIGHT 86
#define EDITOR_STATUS_HEIGHT 34
#define EDITOR_GUTTER_WIDTH 68
#define EDITOR_LINE_HEIGHT (THEME_FONT_HEIGHT + 2)
#define EDITOR_CHAR_WIDTH THEME_FONT_WIDTH
#define EDITOR_MAX_BUFFERS 4
#define EDITOR_TREE_WIDTH 260
#define EDITOR_TREE_ENTRY_MAX 40
#define EDITOR_TAB_WIDTH 200
#define EDITOR_TAB_HEIGHT 30
#define EDITOR_TAB_Y 50
#define EDITOR_BUTTON_Y 8
#define EDITOR_BUTTON_HEIGHT 34
#define EDITOR_DIALOG_HEIGHT 220
#define EDITOR_DIALOG_FIELD_TOP 84
#define EDITOR_DIALOG_FIELD_HEIGHT 34
#define EDITOR_DIALOG_BUTTON_TOP 158
#define EDITOR_DIALOG_BUTTON_WIDTH 110
#define EDITOR_DIALOG_BUTTON_HEIGHT 38

struct editor_toolbar_button
{
    const char *label;
    int x;
    int width;
};

static const struct editor_toolbar_button editor_toolbar_buttons[] = {
    { "New", 10, 53 },
    { "Open", 71, 64 },
    { "Save", 143, 64 },
    { "Save As", 215, 97 },
    { "Revert", 320, 86 },
    { "Folders", 414, 97 }
};
#define EDITOR_TOOLBAR_BUTTON_COUNT \
    (sizeof(editor_toolbar_buttons) / sizeof(editor_toolbar_buttons[0]))

/* Colours come from the shared theme (gui/theme.h). */
#define EDITOR_BACKGROUND THEME_BACKGROUND
#define EDITOR_TOOLBAR THEME_TOOLBAR
#define EDITOR_GUTTER THEME_SURFACE
#define EDITOR_CURRENT_LINE THEME_SURFACE_ALT
#define EDITOR_TEXT THEME_TEXT_SOFT
#define EDITOR_MUTED THEME_TEXT_MUTED
#define EDITOR_ACCENT THEME_ACCENT
#define EDITOR_CURSOR THEME_WARN
#define EDITOR_PANEL THEME_PANEL
#define EDITOR_EDGE THEME_EDGE_STRONG

enum editor_dialog_mode
{
    EDITOR_DIALOG_NONE,
    EDITOR_DIALOG_OPEN,
    EDITOR_DIALOG_SAVE_AS
};

struct editor_buffer_slot
{
    int used;
    char path[EDITOR_PATH_CAPACITY];
    char text[EDITOR_TEXT_CAPACITY];
    uint32_t length;
    uint32_t cursor;
    uint32_t scroll_line;
    uint32_t scroll_column;
    uint32_t preferred_column;
    int dirty;
};

/* One row in the folder tree on the left. is_dir = 1 means a folder. */
struct editor_tree_entry
{
    char name[32];
    int is_dir;
};

struct gui_editor_state
{
    gui_window_t *window;
    char text[EDITOR_TEXT_CAPACITY];
    char path[EDITOR_PATH_CAPACITY];
    char title[EDITOR_PATH_CAPACITY + 12u];
    char dialog_path[EDITOR_PATH_CAPACITY];
    uint32_t length;
    uint32_t cursor;
    uint32_t scroll_line;
    uint32_t scroll_column;
    uint32_t preferred_column;
    uint32_t dialog_length;
    uint32_t dialog_cursor;
    enum editor_dialog_mode dialog;
    int dirty;
    const char *status;
    char status_text[EDITOR_PATH_CAPACITY];
    /* Up to EDITOR_MAX_BUFFERS files open at once, shown as tabs.
     * editor.text/path/cursor above are the *active* tab's copy;
     * switching tabs saves them into the tab's slot and loads the new one. */
    struct editor_buffer_slot buffers[EDITOR_MAX_BUFFERS];
    uint32_t active_buffer;
    int buffers_ready;
    int tree_visible;
    char tree_dir[EDITOR_PATH_CAPACITY];
    struct editor_tree_entry tree_entries[EDITOR_TREE_ENTRY_MAX];
    uint32_t tree_count;
    uint32_t tree_scroll;
};

static struct gui_editor_state editor;
static char editor_read_buffer[EDITOR_TEXT_CAPACITY];
static char editor_list_buffer[2048];

static void editor_status(const char *message);

static uint32_t text_length(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

/*
 * Plain rule, no hidden roots: a usable path is absolute (starts with '/'),
 * names a file (does not end with '/'), and has no '.' or '..' parts.
 * This used to only allow /Users/ and /Temp/, so every .md/.txt file on
 * /Volumes/Disk0 (where the boot disk and its documents live) was refused
 * with "Use a path under /Users/ or /Temp/" even though it exists.
 */
static int path_allowed(const char *path)
{
    uint32_t length;
    const char *segment;
    const char *cursor;
    if (!path || path[0] != '/')
        return 0;
    length = text_length(path);
    if (length < 2u || path[length - 1u] == '/')
        return 0;
    segment = path;
    for (cursor = path; ; ++cursor)
    {
        if (*cursor == '/' || *cursor == '\0')
        {
            size_t segment_length = (size_t)(cursor - segment);
            if ((segment_length == 1u && segment[0] == '.') ||
                (segment_length == 2u && segment[0] == '.' && segment[1] == '.'))
                return 0;
            if (*cursor == '\0')
                return 1;
            segment = cursor + 1;
        }
    }
}

static void copy_text(char *destination, size_t capacity, const char *source)
{
    size_t i = 0;
    if (capacity == 0)
        return;
    while (source[i] && i + 1u < capacity)
    {
        destination[i] = source[i];
        ++i;
    }
    destination[i] = '\0';
}

static void append_text(char *destination, size_t capacity, size_t *length,
                        const char *source)
{
    while (*source && *length + 1u < capacity)
        destination[(*length)++] = *source++;
    destination[*length] = '\0';
}

static void append_number(char *destination, size_t capacity, size_t *length,
                          uint32_t value)
{
    char digits[10];
    uint32_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && count < sizeof(digits));
    while (count > 0 && *length + 1u < capacity)
        destination[(*length)++] = digits[--count];
    destination[*length] = '\0';
}

static int path_equal(const char *left, const char *right)
{
    uint32_t i = 0;
    while (left[i] && right[i] && left[i] == right[i])
        ++i;
    return left[i] == '\0' && right[i] == '\0';
}

/* File name at the end of a path: "/Volumes/Disk0/README.MD" -> "README.MD". */
static const char *base_name(const char *path)
{
    const char *name = path;
    for (const char *cursor = path; *cursor; ++cursor)
        if (*cursor == '/')
            name = cursor + 1;
    return *name ? name : path;
}

/* Folder holding a path: "/Volumes/Disk0/A.MD" -> "/Volumes/Disk0". */
static void parent_dir(const char *path, char *out, size_t capacity)
{
    size_t length = 0;
    size_t keep;
    while (path[length])
        ++length;
    keep = length;
    while (keep > 1u && path[keep - 1u] != '/')
        --keep;
    if (keep > 1u)
        --keep; /* drop the trailing '/' itself */
    if (keep == 0u)
        keep = 1u;
    if (keep >= capacity)
        keep = capacity - 1u;
    for (size_t i = 0; i < keep; ++i)
        out[i] = path[i];
    out[keep] = '\0';
}

static void join_path(const char *dir, const char *name, char *out, size_t capacity)
{
    size_t length = 0;
    if (capacity == 0)
        return;
    while (dir[length] && length + 1u < capacity)
    {
        out[length] = dir[length];
        ++length;
    }
    if (length > 0 && out[length - 1u] != '/' && length + 1u < capacity)
        out[length++] = '/';
    while (*name && length + 1u < capacity)
        out[length++] = *name++;
    out[length] = '\0';
}

static uint32_t line_start(uint32_t position)
{
    if (position > editor.length)
        position = editor.length;
    while (position > 0 && editor.text[position - 1u] != '\n')
        --position;
    return position;
}

static uint32_t line_end(uint32_t position)
{
    if (position > editor.length)
        position = editor.length;
    while (position < editor.length && editor.text[position] != '\n')
        ++position;
    return position;
}

static uint32_t line_number_at(uint32_t position)
{
    uint32_t line = 0;
    if (position > editor.length)
        position = editor.length;
    for (uint32_t i = 0; i < position; ++i)
        if (editor.text[i] == '\n')
            ++line;
    return line;
}

static uint32_t position_for_line(uint32_t target_line)
{
    uint32_t line = 0;
    uint32_t position = 0;
    while (position < editor.length && line < target_line)
        if (editor.text[position++] == '\n')
            ++line;
    return position;
}

static uint32_t total_lines(void)
{
    uint32_t lines = 1;
    for (uint32_t i = 0; i < editor.length; ++i)
        if (editor.text[i] == '\n')
            ++lines;
    return lines;
}

static uint32_t cursor_column(void)
{
    return editor.cursor - line_start(editor.cursor);
}

static uint32_t visible_rows(const gui_window_t *window)
{
    int height = (int)window->height - EDITOR_TOOLBAR_HEIGHT - EDITOR_STATUS_HEIGHT;
    return height > 0 ? (uint32_t)(height / EDITOR_LINE_HEIGHT) : 1u;
}

static int text_origin_x(void)
{
    return EDITOR_GUTTER_WIDTH + (editor.tree_visible ? EDITOR_TREE_WIDTH : 0);
}

static uint32_t visible_columns(const gui_window_t *window)
{
    int width = (int)window->width - text_origin_x() - 20;
    return width > 0 ? (uint32_t)(width / EDITOR_CHAR_WIDTH) : 1u;
}

static void ensure_cursor_visible(void)
{
    if (!editor.window)
        return;
    uint32_t line = line_number_at(editor.cursor);
    uint32_t column = cursor_column();
    uint32_t rows = visible_rows(editor.window);
    uint32_t columns = visible_columns(editor.window);
    if (line < editor.scroll_line)
        editor.scroll_line = line;
    else if (line >= editor.scroll_line + rows)
        editor.scroll_line = line - rows + 1u;
    if (column < editor.scroll_column)
        editor.scroll_column = column;
    else if (column >= editor.scroll_column + columns)
        editor.scroll_column = column - columns + 1u;
}

static void update_title(void)
{
    size_t length = 0;
    editor.title[0] = '\0';
    append_text(editor.title, sizeof(editor.title), &length, "Editor - ");
    append_text(editor.title, sizeof(editor.title), &length,
                editor.path[0] ? editor.path : "Untitled");
    if (editor.dirty && length + 1u < sizeof(editor.title))
    {
        editor.title[length++] = '*';
        editor.title[length] = '\0';
    }
    gui_window_set_title(editor.window, editor.title);
}

/* ---- file tabs (buffers) -------------------------------------------------
 * Each open file owns one slot. editor.text/path/... hold the active tab;
 * switching tabs copies them in/out of the slot so every file keeps its
 * own text, cursor and unsaved-changes flag. */

static void copy_buffer_text(char *dst, const char *src)
{
    uint32_t i = 0;
    while (i + 1u < EDITOR_TEXT_CAPACITY)
    {
        dst[i] = src[i];
        if (src[i] == '\0')
            return;
        ++i;
    }
    dst[EDITOR_TEXT_CAPACITY - 1u] = '\0';
}

static void slot_save_active(void)
{
    struct editor_buffer_slot *slot = &editor.buffers[editor.active_buffer];
    if (!editor.buffers_ready)
        return;
    copy_text(slot->path, sizeof(slot->path), editor.path);
    copy_buffer_text(slot->text, editor.text);
    slot->length = editor.length;
    slot->cursor = editor.cursor;
    slot->scroll_line = editor.scroll_line;
    slot->scroll_column = editor.scroll_column;
    slot->preferred_column = editor.preferred_column;
    slot->dirty = editor.dirty;
}

static void slot_load_active(void)
{
    struct editor_buffer_slot *slot = &editor.buffers[editor.active_buffer];
    copy_text(editor.path, sizeof(editor.path), slot->path);
    copy_buffer_text(editor.text, slot->text);
    editor.length = slot->length;
    editor.cursor = slot->cursor;
    editor.scroll_line = slot->scroll_line;
    editor.scroll_column = slot->scroll_column;
    editor.preferred_column = slot->preferred_column;
    editor.dirty = slot->dirty;
    editor.text[editor.length] = '\0';
}

static int find_buffer(const char *path)
{
    for (uint32_t i = 0; i < EDITOR_MAX_BUFFERS; ++i)
        if (editor.buffers[i].used && editor.buffers[i].path[0] &&
            path_equal(editor.buffers[i].path, path))
            return (int)i;
    return -1;
}

static int free_buffer(void)
{
    for (uint32_t i = 0; i < EDITOR_MAX_BUFFERS; ++i)
        if (!editor.buffers[i].used)
            return (int)i;
    return -1;
}

static int any_buffer_dirty(void)
{
    for (uint32_t i = 0; i < EDITOR_MAX_BUFFERS; ++i)
    {
        int dirty = editor.buffers[i].used && editor.buffers[i].dirty;
        if ((uint32_t)i == editor.active_buffer)
            dirty = editor.dirty;
        if (dirty)
            return 1;
    }
    return 0;
}

static void activate_buffer(uint32_t index)
{
    if (index >= EDITOR_MAX_BUFFERS || !editor.buffers[index].used)
        return;
    /* Save the outgoing tab -- unless it IS the incoming one (reusing the
     * blank tab), where saving would overwrite the file just loaded. */
    if (index != editor.active_buffer)
        slot_save_active();
    editor.active_buffer = index;
    slot_load_active();
    update_title();
}

static void clear_buffer(uint32_t index)
{
    struct editor_buffer_slot *slot = &editor.buffers[index];
    slot->used = 0;
    slot->path[0] = '\0';
    slot->text[0] = '\0';
    slot->length = 0;
    slot->cursor = 0;
    slot->scroll_line = 0;
    slot->scroll_column = 0;
    slot->preferred_column = UINT32_MAX;
    slot->dirty = 0;
}

/* Close one tab. Unsaved text in it is thrown away -- the status line says so. */
static void close_buffer(uint32_t index)
{
    int was_active = index == editor.active_buffer;
    int was_dirty =
        was_active ? editor.dirty : editor.buffers[index].dirty;
    char closed_name[EDITOR_PATH_CAPACITY];
    char message[EDITOR_PATH_CAPACITY + 48];
    copy_text(closed_name, sizeof(closed_name),
              base_name(editor.buffers[index].path));
    if (closed_name[0] == '\0')
        copy_text(closed_name, sizeof(closed_name), "Untitled");
    clear_buffer(index);
    if (was_active)
    {
        int next = -1;
        for (uint32_t i = 0; i < EDITOR_MAX_BUFFERS; ++i)
            if (editor.buffers[i].used)
            {
                next = (int)i;
                break;
            }
        if (next >= 0)
            editor.active_buffer = (uint32_t)next;
        else
        {
            /* No tab left: start one fresh empty tab so the window has a
             * document to show instead of closing on the user. */
            editor.buffers[0].used = 1;
            editor.active_buffer = 0;
        }
        /* editor.* still holds the closed tab, so load the new tab
         * straight over it (no slot_save_active here). */
        slot_load_active();
        update_title();
    }
    copy_text(message, sizeof(message), "Closed ");
    {
        size_t length = text_length(message);
        append_text(message, sizeof(message), &length, closed_name);
        if (was_dirty)
            append_text(message, sizeof(message), &length,
                        " (unsaved text thrown away)");
    }
    editor_status(message);
}

/* ---- folder tree ---------------------------------------------------------
 * Lists editor.tree_dir with vfs_list(). The listing format is one entry
 * per line; folders end with '/' (same format apps/files.c parses). */

static void reload_tree(void)
{
    char raw_name[VFS_NODE_NAME_MAX + 8];
    uint32_t i = 0;
    editor.tree_count = 0;
    /* ".." is always row 0: click it to go to the parent folder. */
    copy_text(editor.tree_entries[0].name,
              sizeof(editor.tree_entries[0].name), "..");
    editor.tree_entries[0].is_dir = 1;
    editor.tree_count = 1;
    if (editor.tree_scroll > 0)
        editor.tree_scroll = 0;
    editor_list_buffer[0] = '\0';
    if (vfs_list(editor.tree_dir, editor_list_buffer,
                 sizeof(editor_list_buffer)) < 0)
        return;
    while (editor_list_buffer[i] && editor.tree_count < EDITOR_TREE_ENTRY_MAX)
    {
        uint32_t n = 0;
        while (editor_list_buffer[i] == '\n' || editor_list_buffer[i] == '\r' ||
               editor_list_buffer[i] == ' ' || editor_list_buffer[i] == '\t')
            ++i;
        if (!editor_list_buffer[i])
            break;
        while (editor_list_buffer[i] && editor_list_buffer[i] != '\n' &&
               editor_list_buffer[i] != '\r')
        {
            if (n + 1u < sizeof(raw_name))
                raw_name[n++] = editor_list_buffer[i];
            ++i;
        }
        while (n > 0 && (raw_name[n - 1u] == ' ' || raw_name[n - 1u] == '\t'))
            --n;
        raw_name[n] = '\0';
        if (n == 0 || path_equal(raw_name, ".") || path_equal(raw_name, ".."))
            continue;
        int is_dir = 0;
        if (n > 0 && raw_name[n - 1u] == '/')
        {
            is_dir = 1;
            raw_name[--n] = '\0';
        }
        else if (n > 6u && raw_name[0] == '[' && raw_name[1] == 'D' &&
                 raw_name[2] == 'I' && raw_name[3] == 'R' && raw_name[4] == ']' &&
                 raw_name[5] == ' ')
        {
            is_dir = 1;
            for (uint32_t j = 6u; j <= n; ++j)
                raw_name[j - 6u] = raw_name[j];
        }
        copy_text(editor.tree_entries[editor.tree_count].name,
                  sizeof(editor.tree_entries[editor.tree_count].name), raw_name);
        editor.tree_entries[editor.tree_count].is_dir = is_dir;
        ++editor.tree_count;
    }
}

static void draw_line_number(gui_ui_t *ui, int x, int y, uint32_t line)
{
    char number[12];
    size_t length = 0;
    number[0] = '\0';
    append_number(number, sizeof(number), &length, line + 1u);
    gui_ui_set_colors(ui, EDITOR_MUTED, EDITOR_GUTTER);
    gui_ui_draw_text(ui, x + 10, y + 1, number, EDITOR_GUTTER_WIDTH - 16,
                     THEME_FONT_HEIGHT, 0);
}

static void render_editor(gui_window_t *window)
{
    gui_ui_t ui;
    int width;
    int height;
    int body_top = EDITOR_TOOLBAR_HEIGHT;
    int footer_top;
    int text_x = text_origin_x();
    uint32_t rows;
    uint32_t columns;
    uint32_t first_position;
    uint32_t cursor_line;
    uint32_t cursor_col;
    if (!window || !window->surface)
        return;

    width = (int)window->width;
    height = (int)window->height;
    footer_top = height - EDITOR_STATUS_HEIGHT;
    gui_ui_init(&ui, window->surface);
    gui_ui_fill_rect(&ui, 0, 0, width, height, EDITOR_BACKGROUND);
    gui_ui_fill_rect(&ui, 0, 0, width, EDITOR_TOOLBAR_HEIGHT, EDITOR_TOOLBAR);
    gui_ui_draw_rect(&ui, 0, EDITOR_TOOLBAR_HEIGHT - 1, width, 1, EDITOR_EDGE);
    for (size_t b = 0; b < EDITOR_TOOLBAR_BUTTON_COUNT; ++b)
        gui_ui_draw_button(&ui, editor_toolbar_buttons[b].x, EDITOR_BUTTON_Y,
                           editor_toolbar_buttons[b].width, EDITOR_BUTTON_HEIGHT,
                           editor_toolbar_buttons[b].label, 0);
    gui_ui_set_colors(&ui, EDITOR_MUTED, EDITOR_TOOLBAR);
    gui_ui_draw_text(&ui, 521,
                     EDITOR_BUTTON_Y + (EDITOR_BUTTON_HEIGHT - THEME_FONT_HEIGHT) / 2,
                     editor.path[0] ? editor.path : "Untitled",
                     width - 531, THEME_FONT_HEIGHT, 0);

    /* File tabs: one per open file, in the second toolbar row (y 50..79).
     * Click a tab to switch to it; click its 'x' to close it. */
    for (uint32_t slot = 0; slot < EDITOR_MAX_BUFFERS; ++slot)
    {
        int tab_x = (int)slot * EDITOR_TAB_WIDTH;
        int active = slot == editor.active_buffer && editor.buffers[slot].used;
        char label[48];
        size_t label_len = 0;
        uint32_t fill;
        if (!editor.buffers[slot].used || tab_x >= width)
            continue;
        fill = active ? EDITOR_PANEL : EDITOR_BACKGROUND;
        gui_ui_fill_rect(&ui, tab_x, EDITOR_TAB_Y, EDITOR_TAB_WIDTH - 2,
                         EDITOR_TAB_HEIGHT, fill);
        gui_ui_draw_rect(&ui, tab_x, EDITOR_TAB_Y, EDITOR_TAB_WIDTH - 2,
                         EDITOR_TAB_HEIGHT, active ? EDITOR_ACCENT : EDITOR_EDGE);
        label[0] = '\0';
        append_text(label, sizeof(label), &label_len,
                    editor.buffers[slot].path[0]
                        ? base_name(editor.buffers[slot].path)
                        : "Untitled");
        if (((active && editor.dirty) ||
             (!active && editor.buffers[slot].dirty)) &&
            label_len + 1u < sizeof(label))
            label[label_len++] = '*';
        label[label_len] = '\0';
        gui_ui_set_colors(&ui, active ? EDITOR_TEXT : EDITOR_MUTED, fill);
        gui_ui_draw_text(&ui, tab_x + 8,
                         EDITOR_TAB_Y + (EDITOR_TAB_HEIGHT - THEME_FONT_HEIGHT) / 2,
                         label, EDITOR_TAB_WIDTH - 40, THEME_FONT_HEIGHT, 0);
        gui_ui_set_colors(&ui, EDITOR_MUTED, fill);
        gui_ui_draw_text(&ui, tab_x + EDITOR_TAB_WIDTH - 28,
                         EDITOR_TAB_Y + (EDITOR_TAB_HEIGHT - THEME_FONT_HEIGHT) / 2,
                         "x", 20, THEME_FONT_HEIGHT, 0);
    }

    gui_ui_fill_rect(&ui, 0, body_top, text_x,
                     footer_top - body_top, EDITOR_GUTTER);

    /* Folder tree panel: current folder's entries. A folder row ends in
     * '/', click it to step into it; click a file row to open it in a tab. */
    if (editor.tree_visible)
    {
        int tree_rows;
        gui_ui_fill_rect(&ui, 0, body_top, EDITOR_TREE_WIDTH,
                         footer_top - body_top, EDITOR_PANEL);
        gui_ui_draw_rect(&ui, EDITOR_TREE_WIDTH - 1, body_top, 1,
                         footer_top - body_top, EDITOR_EDGE);
        gui_ui_set_colors(&ui, EDITOR_ACCENT, EDITOR_PANEL);
        gui_ui_draw_text(&ui, 8, body_top + 1, editor.tree_dir,
                         EDITOR_TREE_WIDTH - 16, THEME_FONT_HEIGHT, 0);
        tree_rows = (footer_top - body_top - EDITOR_LINE_HEIGHT) / EDITOR_LINE_HEIGHT;
        gui_ui_set_clip(&ui, 0, body_top + EDITOR_LINE_HEIGHT, EDITOR_TREE_WIDTH,
                        footer_top - body_top - EDITOR_LINE_HEIGHT);
        for (uint32_t row = 0; row < (uint32_t)(tree_rows > 0 ? tree_rows : 0); ++row)
        {
            uint32_t index = editor.tree_scroll + row;
            char row_text[40];
            size_t row_len = 0;
            int shown = index < editor.tree_count;
            if (!shown)
                break;
            row_text[0] = '\0';
            append_text(row_text, sizeof(row_text), &row_len,
                        editor.tree_entries[index].name);
            if (editor.tree_entries[index].is_dir &&
                row_len + 1u < sizeof(row_text))
                row_text[row_len++] = '/';
            row_text[row_len] = '\0';
            /* Highlight the row if it is the folder/file on screen. */
            gui_ui_set_colors(&ui,
                              editor.tree_entries[index].is_dir ? EDITOR_ACCENT
                                                                : EDITOR_TEXT,
                              EDITOR_PANEL);
            gui_ui_draw_text(&ui, 10,
                             body_top + EDITOR_LINE_HEIGHT +
                                 (int)(row * EDITOR_LINE_HEIGHT) + 1,
                             row_text, EDITOR_TREE_WIDTH - 20, THEME_FONT_HEIGHT, 0);
        }
        gui_ui_set_clip(&ui, 0, body_top, width, footer_top - body_top);
    }
    gui_ui_fill_rect(&ui, 0, footer_top, width, EDITOR_STATUS_HEIGHT,
                     EDITOR_TOOLBAR);
    gui_ui_draw_rect(&ui, 0, footer_top, width, 1, EDITOR_EDGE);
    gui_ui_set_clip(&ui, 0, body_top, width, footer_top - body_top);

    rows = visible_rows(window);
    columns = visible_columns(window);
    first_position = position_for_line(editor.scroll_line);
    cursor_line = line_number_at(editor.cursor);
    cursor_col = cursor_column();

    for (uint32_t row = 0; row < rows; ++row)
    {
        uint32_t line = editor.scroll_line + row;
        uint32_t start = first_position;
        uint32_t end = line_end(start);
        int y = body_top + (int)(row * EDITOR_LINE_HEIGHT);
        if (line >= total_lines())
            continue;
        if (line == cursor_line)
            gui_ui_fill_rect(&ui, text_x, y,
                             width - text_x, EDITOR_LINE_HEIGHT,
                             EDITOR_CURRENT_LINE);
        draw_line_number(&ui, text_x - EDITOR_GUTTER_WIDTH, y, line);

        char line_buffer[128];
        uint32_t output = 0;
        for (uint32_t column = editor.scroll_column;
             column < end - start && output + 1u < sizeof(line_buffer) &&
             column < editor.scroll_column + columns; ++column)
        {
            char value = editor.text[start + column];
            line_buffer[output++] =
                (value >= 0x20 && value <= 0x7E) ? value :
                (value == '\t' ? ' ' : '?');
        }
        line_buffer[output] = '\0';
        gui_ui_set_colors(&ui, EDITOR_TEXT,
                          line == cursor_line ? EDITOR_CURRENT_LINE : EDITOR_BACKGROUND);
        gui_ui_draw_text(&ui, text_x, y + 1, line_buffer,
                         width - text_x - 8, THEME_FONT_HEIGHT, 0);
        if (line == cursor_line && cursor_col >= editor.scroll_column &&
            cursor_col < editor.scroll_column + columns)
        {
            int cursor_x = text_x +
                           (int)(cursor_col - editor.scroll_column) * EDITOR_CHAR_WIDTH;
            gui_ui_fill_rect(&ui, cursor_x, y + 3, 2, EDITOR_LINE_HEIGHT - 6,
                             EDITOR_CURSOR);
        }

        if (end >= editor.length)
            first_position = editor.length + 1u;
        else
            first_position = end + 1u;
    }
    gui_ui_set_clip(&ui, 0, 0, width, height);

    char status[128];
    size_t status_length = 0;
    status[0] = '\0';
    append_text(status, sizeof(status), &status_length,
                editor.status ? editor.status : "Ready");
    append_text(status, sizeof(status), &status_length, "    Line ");
    append_number(status, sizeof(status), &status_length, cursor_line + 1u);
    append_text(status, sizeof(status), &status_length, " of ");
    append_number(status, sizeof(status), &status_length, total_lines());
    append_text(status, sizeof(status), &status_length, "    Column ");
    append_number(status, sizeof(status), &status_length, cursor_col + 1u);
    gui_ui_set_colors(&ui, editor.dirty ? EDITOR_CURSOR : EDITOR_MUTED,
                      EDITOR_TOOLBAR);
    gui_ui_draw_text(&ui, 10,
                     footer_top + (EDITOR_STATUS_HEIGHT - THEME_FONT_HEIGHT) / 2,
                     status, width - 20, THEME_FONT_HEIGHT, 0);

    if (editor.dialog != EDITOR_DIALOG_NONE)
    {
        int panel_width = width - 32;
        int panel_height = EDITOR_DIALOG_HEIGHT;
        int panel_x = 16;
        int panel_y = (height - panel_height) / 2;
        int field_y = panel_y + EDITOR_DIALOG_FIELD_TOP;
        const char *heading = editor.dialog == EDITOR_DIALOG_OPEN
                                  ? "Open a document"
                                  : "Save document as";
        gui_ui_draw_panel(&ui, panel_x, panel_y, panel_width, panel_height,
                          EDITOR_PANEL, EDITOR_ACCENT);
        gui_ui_set_colors(&ui, EDITOR_TEXT, EDITOR_PANEL);
        gui_ui_draw_text(&ui, panel_x + 16, panel_y + 14, heading,
                         panel_width - 32, THEME_FONT_HEIGHT, 0);
        gui_ui_set_colors(&ui, EDITOR_MUTED, EDITOR_PANEL);
        gui_ui_draw_text(&ui, panel_x + 16, panel_y + 48,
                         "Full path, e.g. /Volumes/Disk0/README.MD",
                         panel_width - 32, THEME_FONT_HEIGHT, 0);
        gui_ui_draw_text_field(&ui, panel_x + 12, field_y, panel_width - 24,
                               EDITOR_DIALOG_FIELD_HEIGHT, editor.dialog_path,
                               (int)editor.dialog_cursor, 1);
        gui_ui_set_clip(&ui, 0, 0, width, height);
        gui_ui_draw_button(&ui, panel_x + 12, panel_y + EDITOR_DIALOG_BUTTON_TOP,
                           EDITOR_DIALOG_BUTTON_WIDTH, EDITOR_DIALOG_BUTTON_HEIGHT,
                           editor.dialog == EDITOR_DIALOG_OPEN ? "Open" : "Save", 0);
        gui_ui_draw_button(&ui, panel_x + 12 + EDITOR_DIALOG_BUTTON_WIDTH + 12,
                           panel_y + EDITOR_DIALOG_BUTTON_TOP,
                           EDITOR_DIALOG_BUTTON_WIDTH, EDITOR_DIALOG_BUTTON_HEIGHT,
                           "Cancel", 0);
    }

    gui_ui_request_redraw(window);
}

static void editor_status(const char *message)
{
    /* Copy, so callers may pass a built string (e.g. with a file name). */
    copy_text(editor.status_text, sizeof(editor.status_text),
              message ? message : "Ready");
    editor.status = editor.status_text;
}

static void editor_mark_changed(void)
{
    editor.dirty = 1;
    editor_status("Unsaved changes");
    update_title();
}

/* Read a text file from disk into out_text. CRLF becomes LF. A file with
 * lots of control bytes (a .PMD/.ELF app image, a picture) is refused with
 * a plain reason instead of being shown as garbage. Returns 0 on success. */
static int read_file_into(char *out_text, uint32_t *out_length, const char *path)
{
    int length;
    uint32_t output = 0;
    uint32_t control_bytes = 0;
    if (!path_allowed(path))
    {
        editor_status("Type a full path starting with /, e.g. /Volumes/Disk0/README.MD");
        return -1;
    }
    length = vfs_read_path(path, editor_read_buffer, sizeof(editor_read_buffer));
    if (length < 0)
    {
        /* A folder also fails to read; say that instead of a vague error. */
        char probe[16];
        if (vfs_list(path, probe, sizeof(probe)) >= 0)
            editor_status("That is a folder. Pick a file inside it in the tree.");
        else
            editor_status("No such file. Check the spelling in the tree.");
        return -1;
    }
    if ((size_t)length >= sizeof(editor_read_buffer))
    {
        editor_status("That file is bigger than 8191 bytes; editor cannot open it");
        return -1;
    }
    for (int i = 0; i < length; ++i)
    {
        unsigned char value = (unsigned char)editor_read_buffer[i];
        if (value < 0x20 && value != '\n' && value != '\r' && value != '\t')
            ++control_bytes;
    }
    if (control_bytes > 16u && control_bytes * 8u > (uint32_t)length)
    {
        editor_status("That file is binary (app data), not text. Open a .md/.txt file.");
        return -1;
    }
    for (int i = 0; i < length; ++i)
    {
        char value = editor_read_buffer[i];
        if (value == '\r')
        {
            if (i + 1 < length && editor_read_buffer[i + 1] == '\n')
                ++i;
            value = '\n';
        }
        if (output + 1u >= EDITOR_TEXT_CAPACITY)
        {
            editor_status("That file is bigger than 8191 bytes; editor cannot open it");
            return -1;
        }
        out_text[output++] = value;
    }
    out_text[output] = '\0';
    *out_length = output;
    return 0;
}

static void goto_file_folder(const char *path)
{
    parent_dir(path, editor.tree_dir, sizeof(editor.tree_dir));
    editor.tree_scroll = 0;
    reload_tree();
}

/* Open a file in a tab. If it is already open, switch to its tab. Unsaved
 * tabs are kept -- opening a file never throws work away any more. */
static int editor_load_file(const char *path)
{
    int index = find_buffer(path);
    struct editor_buffer_slot *slot;
    if (index >= 0)
    {
        activate_buffer((uint32_t)index);
        editor_status("Already open - switched to its tab");
        return 0;
    }
    /* Reuse a clean Untitled tab instead of burning one of the slots. */
    if (editor.path[0] == '\0' && !editor.dirty && editor.length == 0)
        index = (int)editor.active_buffer;
    else
    {
        index = free_buffer();
        if (index < 0)
        {
            editor_status("All 4 file tabs are open. Click x on a tab to close one.");
            return -1;
        }
    }
    slot = &editor.buffers[index];
    if (read_file_into(slot->text, &slot->length, path) < 0)
        return -1;
    slot->used = 1;
    copy_text(slot->path, sizeof(slot->path), path);
    slot->cursor = 0;
    slot->scroll_line = 0;
    slot->scroll_column = 0;
    slot->preferred_column = UINT32_MAX;
    slot->dirty = 0;
    activate_buffer((uint32_t)index);
    goto_file_folder(path);
    editor_status("Opened file in a new tab");
    return 0;
}

static int editor_save_file(const char *path)
{
    int other = find_buffer(path);
    if (!path_allowed(path))
    {
        editor_status("Type a full path starting with /, e.g. /Volumes/Disk0/NOTES.MD");
        return -1;
    }
    if (other >= 0 && (uint32_t)other != editor.active_buffer)
    {
        editor_status("That file is already open in another tab");
        return -1;
    }
    if (vfs_write_file(path, editor.text, editor.length) < 0)
    {
        editor_status("Could not save. Disk0 is read-only for some files; try /Users/name");
        return -1;
    }
    copy_text(editor.path, sizeof(editor.path), path);
    editor.dirty = 0;
    slot_save_active();
    goto_file_folder(path);
    editor_status("Saved");
    update_title();
    return 0;
}

static void editor_begin_dialog(enum editor_dialog_mode mode)
{
    editor.dialog = mode;
    if (mode == EDITOR_DIALOG_SAVE_AS && editor.path[0])
        copy_text(editor.dialog_path, sizeof(editor.dialog_path), editor.path);
    else if (editor.tree_dir[0])
        join_path(editor.tree_dir, "", editor.dialog_path,
                  sizeof(editor.dialog_path));
    else
        copy_text(editor.dialog_path, sizeof(editor.dialog_path), "/Volumes/Disk0/");
    editor.dialog_length = text_length(editor.dialog_path);
    editor.dialog_cursor = editor.dialog_length;
    editor_status(mode == EDITOR_DIALOG_OPEN ? "Type the file path, press Enter"
                                             : "Type where to save, press Enter");
}

static void editor_confirm_dialog(void)
{
    if (editor.dialog_path[0] == '\0')
    {
        editor_status("Enter a file path");
        return;
    }
    if (editor.dialog == EDITOR_DIALOG_OPEN)
    {
        if (editor_load_file(editor.dialog_path) == 0)
            editor.dialog = EDITOR_DIALOG_NONE;
    }
    else if (editor.dialog == EDITOR_DIALOG_SAVE_AS)
    {
        if (editor_save_file(editor.dialog_path) == 0)
            editor.dialog = EDITOR_DIALOG_NONE;
    }
}

static void editor_new_document(void)
{
    int index;
    struct editor_buffer_slot *slot;
    /* A clean empty Untitled tab is reused; a dirty one is kept and a new
     * tab is opened instead of refusing. */
    if (editor.path[0] == '\0' && !editor.dirty && editor.length == 0)
    {
        editor_status("New empty document (already on a blank tab)");
        return;
    }
    index = free_buffer();
    if (index < 0)
    {
        editor_status("All 4 file tabs are open. Click x on a tab to close one.");
        return;
    }
    slot = &editor.buffers[index];
    clear_buffer((uint32_t)index);
    slot->used = 1;
    activate_buffer((uint32_t)index);
    editor_status("New empty document in a new tab");
}

static void editor_revert(void)
{
    struct editor_buffer_slot *slot = &editor.buffers[editor.active_buffer];
    if (editor.path[0] == '\0')
    {
        editor.length = 0;
        editor.cursor = 0;
        editor.scroll_line = 0;
        editor.scroll_column = 0;
        editor.preferred_column = UINT32_MAX;
        editor.dirty = 0;
        editor.text[0] = '\0';
        slot_save_active();
        editor_status("Changes discarded");
        update_title();
        return;
    }
    if (read_file_into(slot->text, &slot->length, editor.path) < 0)
        return;
    slot->cursor = 0;
    slot->scroll_line = 0;
    slot->scroll_column = 0;
    slot->preferred_column = UINT32_MAX;
    slot->dirty = 0;
    slot_load_active();
    editor_status("Back to the saved copy on disk");
    update_title();
}

static void editor_insert(char value)
{
    if (editor.length + 1u >= sizeof(editor.text))
    {
        editor_status("Document is at its 8191-byte limit");
        return;
    }
    if (editor.cursor > editor.length)
        editor.cursor = editor.length;
    for (uint32_t i = editor.length; i > editor.cursor; --i)
        editor.text[i] = editor.text[i - 1u];
    editor.text[editor.cursor++] = value;
    ++editor.length;
    editor.preferred_column = UINT32_MAX;
    editor_mark_changed();
}

static void editor_delete_at_cursor(void)
{
    if (editor.cursor >= editor.length)
        return;
    for (uint32_t i = editor.cursor; i + 1u < editor.length; ++i)
        editor.text[i] = editor.text[i + 1u];
    --editor.length;
    editor.preferred_column = UINT32_MAX;
    editor_mark_changed();
}

static void editor_backspace(void)
{
    if (editor.cursor == 0)
        return;
    --editor.cursor;
    editor_delete_at_cursor();
}

static void editor_move_vertical(int direction)
{
    uint32_t line = line_number_at(editor.cursor);
    uint32_t start = line_start(editor.cursor);
    uint32_t column = editor.cursor - start;
    uint32_t count = total_lines();
    if (editor.preferred_column == UINT32_MAX)
        editor.preferred_column = column;
    if (direction < 0)
    {
        if (line == 0)
            return;
        --line;
    }
    else
    {
        if (line + 1u >= count)
            return;
        ++line;
    }
    start = position_for_line(line);
    uint32_t end = line_end(start);
    uint32_t target_column = end - start;
    if (editor.preferred_column < target_column)
        target_column = editor.preferred_column;
    editor.cursor = start + target_column;
}

static void editor_move_page(int direction)
{
    uint32_t amount = visible_rows(editor.window);
    for (uint32_t i = 0; i < amount; ++i)
        editor_move_vertical(direction);
}

static void editor_handle_dialog_key(const gui_event_t *event)
{
    char value = (char)event->ch;
    if (event->code == GUI_KEY_ARROW_LEFT)
    {
        if (editor.dialog_cursor > 0)
            --editor.dialog_cursor;
    }
    else if (event->code == GUI_KEY_ARROW_RIGHT)
    {
        if (editor.dialog_cursor < editor.dialog_length)
            ++editor.dialog_cursor;
    }
    else if (event->code == GUI_KEY_HOME)
        editor.dialog_cursor = 0;
    else if (event->code == GUI_KEY_END)
        editor.dialog_cursor = editor.dialog_length;
    else if (event->code == GUI_KEY_DELETE)
    {
        if (editor.dialog_cursor < editor.dialog_length)
        {
            for (uint32_t i = editor.dialog_cursor; i + 1u < editor.dialog_length; ++i)
                editor.dialog_path[i] = editor.dialog_path[i + 1u];
            --editor.dialog_length;
        }
    }
    else if (event->code == GUI_KEY_F2)
        editor_confirm_dialog();
    else if (value == '\r' || value == '\n')
        editor_confirm_dialog();
    else if (value == '\b' || value == 0x7F)
    {
        if (editor.dialog_cursor > 0)
        {
            --editor.dialog_cursor;
            for (uint32_t i = editor.dialog_cursor; i < editor.dialog_length; ++i)
                editor.dialog_path[i] = editor.dialog_path[i + 1u];
            --editor.dialog_length;
        }
    }
    else if (value >= 0x20 && value <= 0x7E &&
             editor.dialog_length + 1u < sizeof(editor.dialog_path))
    {
        for (uint32_t i = editor.dialog_length; i > editor.dialog_cursor; --i)
            editor.dialog_path[i] = editor.dialog_path[i - 1u];
        editor.dialog_path[editor.dialog_cursor++] = value;
        ++editor.dialog_length;
        editor.dialog_path[editor.dialog_length] = '\0';
    }
}

static int point_in_rect(int x, int y, int left, int top, int width, int height)
{
    return x >= left && x < left + width && y >= top && y < top + height;
}

static void editor_handle_dialog_click(int x, int y, int width, int height)
{
    int panel_width = width - 32;
    int panel_x = 16;
    int panel_y = (height - EDITOR_DIALOG_HEIGHT) / 2;
    int field_x = panel_x + 12;
    int field_y = panel_y + EDITOR_DIALOG_FIELD_TOP;
    if (point_in_rect(x, y, field_x, field_y, panel_width - 24,
                      EDITOR_DIALOG_FIELD_HEIGHT))
    {
        int visible_chars = (panel_width - 36) / EDITOR_CHAR_WIDTH;
        uint32_t first_char;
        uint32_t column;
        if (visible_chars < 1)
            visible_chars = 1;
        first_char = editor.dialog_cursor > (uint32_t)visible_chars
                         ? editor.dialog_cursor - (uint32_t)visible_chars
                         : 0u;
        column = x > field_x + 6
                     ? (uint32_t)(x - field_x - 6) / EDITOR_CHAR_WIDTH
                     : 0u;
        editor.dialog_cursor = first_char + column;
        if (editor.dialog_cursor > editor.dialog_length)
            editor.dialog_cursor = editor.dialog_length;
        return;
    }
    if (point_in_rect(x, y, panel_x + 12, panel_y + EDITOR_DIALOG_BUTTON_TOP,
                      EDITOR_DIALOG_BUTTON_WIDTH, EDITOR_DIALOG_BUTTON_HEIGHT))
        editor_confirm_dialog();
    else if (point_in_rect(x, y, panel_x + 12 + EDITOR_DIALOG_BUTTON_WIDTH + 12,
                           panel_y + EDITOR_DIALOG_BUTTON_TOP,
                           EDITOR_DIALOG_BUTTON_WIDTH, EDITOR_DIALOG_BUTTON_HEIGHT))
        editor.dialog = EDITOR_DIALOG_NONE;
}

static void editor_handle_click(gui_window_t *window)
{
    int cursor_x;
    int cursor_y;
    int x;
    int y;
    gui_compositor_get_cursor(&cursor_x, &cursor_y);
    x = cursor_x - window->x;
    y = cursor_y - window->y;

    if (editor.dialog != EDITOR_DIALOG_NONE)
    {
        editor_handle_dialog_click(x, y, (int)window->width, (int)window->height);
        return;
    }
    if (y >= EDITOR_BUTTON_Y && y < EDITOR_BUTTON_Y + EDITOR_BUTTON_HEIGHT)
    {
        for (size_t b = 0; b < EDITOR_TOOLBAR_BUTTON_COUNT; ++b)
        {
            const struct editor_toolbar_button *button = &editor_toolbar_buttons[b];
            if (!point_in_rect(x, y, button->x, EDITOR_BUTTON_Y, button->width,
                               EDITOR_BUTTON_HEIGHT))
                continue;
            if (b == 0)
                editor_new_document();
            else if (b == 1)
                editor_begin_dialog(EDITOR_DIALOG_OPEN);
            else if (b == 2)
            {
                if (editor.path[0])
                    (void)editor_save_file(editor.path);
                else
                    editor_begin_dialog(EDITOR_DIALOG_SAVE_AS);
            }
            else if (b == 3)
                editor_begin_dialog(EDITOR_DIALOG_SAVE_AS);
            else if (b == 4)
                editor_revert();
            else if (b == 5)
            {
                editor.tree_visible = !editor.tree_visible;
                if (editor.tree_visible)
                    reload_tree();
                editor_status(editor.tree_visible ? "Folder tree shown"
                                                  : "Folder tree hidden");
            }
            break;
        }
        return;
    }
    /* File tabs row. */
    if (y >= EDITOR_TAB_Y && y < EDITOR_TAB_Y + EDITOR_TAB_HEIGHT)
    {
        uint32_t slot = (uint32_t)x / EDITOR_TAB_WIDTH;
        uint32_t tab_local_x =
            slot < EDITOR_MAX_BUFFERS ? (uint32_t)x - slot * EDITOR_TAB_WIDTH : 0;
        if (slot < EDITOR_MAX_BUFFERS && editor.buffers[slot].used)
        {
            if (tab_local_x >= EDITOR_TAB_WIDTH - 36u)
                close_buffer(slot);
            else
                activate_buffer(slot);
        }
        return;
    }
    if (y < EDITOR_TOOLBAR_HEIGHT ||
        y >= (int)window->height - EDITOR_STATUS_HEIGHT)
        return;

    /* Folder tree rows (below its one-line header). */
    if (editor.tree_visible && x < EDITOR_TREE_WIDTH)
    {
        uint32_t row;
        uint32_t index;
        if (y < EDITOR_TOOLBAR_HEIGHT + EDITOR_LINE_HEIGHT)
            return;
        row = (uint32_t)(y - EDITOR_TOOLBAR_HEIGHT - EDITOR_LINE_HEIGHT) /
              EDITOR_LINE_HEIGHT;
        index = editor.tree_scroll + row;
        if (index >= editor.tree_count)
            return;
        if (path_equal(editor.tree_entries[index].name, ".."))
        {
            char parent[EDITOR_PATH_CAPACITY];
            parent_dir(editor.tree_dir, parent, sizeof(parent));
            copy_text(editor.tree_dir, sizeof(editor.tree_dir), parent);
            editor.tree_scroll = 0;
            reload_tree();
            editor_status("Folder tree: parent folder");
        }
        else if (editor.tree_entries[index].is_dir)
        {
            char next[EDITOR_PATH_CAPACITY];
            join_path(editor.tree_dir, editor.tree_entries[index].name, next,
                      sizeof(next));
            copy_text(editor.tree_dir, sizeof(editor.tree_dir), next);
            editor.tree_scroll = 0;
            reload_tree();
            editor_status("Folder tree: entered folder");
        }
        else
        {
            char full[EDITOR_PATH_CAPACITY];
            join_path(editor.tree_dir, editor.tree_entries[index].name, full,
                      sizeof(full));
            (void)editor_load_file(full);
        }
        return;
    }

    uint32_t row = (uint32_t)(y - EDITOR_TOOLBAR_HEIGHT) / EDITOR_LINE_HEIGHT;
    uint32_t line = editor.scroll_line + row;
    if (line >= total_lines())
        line = total_lines() - 1u;
    uint32_t start = position_for_line(line);
    uint32_t end = line_end(start);
    uint32_t column = editor.scroll_column;
    if (x > text_origin_x())
        column += (uint32_t)(x - text_origin_x()) / EDITOR_CHAR_WIDTH;
    if (start + column > end)
        column = end - start;
    editor.cursor = start + column;
    editor.preferred_column = UINT32_MAX;
}

static void editor_handle_key(const gui_event_t *event)
{
    char value = (char)event->ch;
    if (editor.dialog != EDITOR_DIALOG_NONE)
    {
        editor_handle_dialog_key(event);
        return;
    }
    if (event->code == GUI_KEY_F2)
    {
        if (editor.path[0])
            (void)editor_save_file(editor.path);
        else
            editor_begin_dialog(EDITOR_DIALOG_SAVE_AS);
        return;
    }
    if (event->code == GUI_KEY_F10)
    {
        if (any_buffer_dirty())
            editor_status("A tab has unsaved text. F2 saves it; x on a tab discards it.");
        else
        {
            gui_window_t *window = editor.window;
            editor.window = NULL;
            gui_window_destroy(window);
        }
        return;
    }
    if (event->code == GUI_KEY_ARROW_LEFT)
    {
        if (editor.cursor > 0)
            --editor.cursor;
        editor.preferred_column = UINT32_MAX;
    }
    else if (event->code == GUI_KEY_ARROW_RIGHT)
    {
        if (editor.cursor < editor.length)
            ++editor.cursor;
        editor.preferred_column = UINT32_MAX;
    }
    else if (event->code == GUI_KEY_ARROW_UP)
        editor_move_vertical(-1);
    else if (event->code == GUI_KEY_ARROW_DOWN)
        editor_move_vertical(1);
    else if (event->code == GUI_KEY_PAGE_UP)
        editor_move_page(-1);
    else if (event->code == GUI_KEY_PAGE_DOWN)
        editor_move_page(1);
    else if (event->code == GUI_KEY_HOME)
    {
        editor.cursor = line_start(editor.cursor);
        editor.preferred_column = UINT32_MAX;
    }
    else if (event->code == GUI_KEY_END)
    {
        editor.cursor = line_end(editor.cursor);
        editor.preferred_column = UINT32_MAX;
    }
    else if (event->code == GUI_KEY_DELETE)
        editor_delete_at_cursor();
    else if (value == '\b' || value == 0x7F)
        editor_backspace();
    else if (value == '\r' || value == '\n')
        editor_insert('\n');
    else if (value == '\t')
    {
        for (uint32_t i = 0; i < 4u; ++i)
            editor_insert(' ');
    }
    else if (value >= 0x20 && value <= 0x7E)
        editor_insert(value);
}

static void editor_window_event(gui_window_t *window, const gui_event_t *event)
{
    if (!window || !event)
        return;
    if (event->type == GUI_EVENT_CLOSE)
    {
        if (any_buffer_dirty())
            editor_status("A tab has unsaved text. F2 saves it; x on a tab discards it.");
        else
        {
            editor.window = NULL;
            gui_window_destroy(window);
            return;
        }
    }
    else if (event->type == GUI_EVENT_RESIZE)
        render_editor(window);
    else if (event->type == GUI_EVENT_MOUSE_BUTTON_DOWN &&
             event->code == GUI_MOUSE_BUTTON_CODE_LEFT)
        editor_handle_click(window);
    else if (event->type == GUI_EVENT_MOUSE_SCROLL)
    {
        int cursor_x;
        int cursor_y;
        gui_compositor_get_cursor(&cursor_x, &cursor_y);
        if (editor.tree_visible &&
            cursor_x - window->x < EDITOR_TREE_WIDTH &&
            cursor_y - window->y >= EDITOR_TOOLBAR_HEIGHT)
        {
            if (event->y > 0)
                editor.tree_scroll =
                    event->y > (int32_t)editor.tree_scroll
                        ? 0u
                        : editor.tree_scroll - (uint32_t)event->y;
            else if (event->y < 0)
                editor.tree_scroll += (uint32_t)(-(int64_t)event->y);
            if (editor.tree_count > 0 &&
                editor.tree_scroll >= editor.tree_count)
                editor.tree_scroll = editor.tree_count - 1u;
            render_editor(window);
            return;
        }
        if (event->y > 0)
            editor.scroll_line = event->y > (int32_t)editor.scroll_line
                                     ? 0u
                                     : editor.scroll_line - (uint32_t)event->y;
        else if (event->y < 0)
            editor.scroll_line += (uint32_t)(-(int64_t)event->y);
        uint32_t rows = visible_rows(window);
        uint32_t line_count = total_lines();
        uint32_t max_scroll = line_count > rows ? line_count - rows : 0u;
        if (editor.scroll_line > max_scroll)
            editor.scroll_line = max_scroll;
        render_editor(window);
        return;
    }
    else if (event->type == GUI_EVENT_KEY_DOWN)
    {
        editor_handle_key(event);
        if (editor.window != window || window->id == 0)
            return;
    }
    ensure_cursor_visible();
    render_editor(window);
}

static int gui_editor_open_internal(const char *path)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    uint32_t width;
    uint32_t height;
    int x;
    int y;
    if (!framebuffer || framebuffer->width < 240u || framebuffer->height < 180u)
        return -1;
    if (editor.window && editor.window->id != 0)
    {
        gui_window_restore(editor.window);
        gui_window_show(editor.window);
        gui_window_focus(editor.window);
        if (path)
        {
            if (editor_load_file(path) == 0)
                render_editor(editor.window);
        }
        return 0;
    }

    width = framebuffer->width > 1080u ? 1000u : framebuffer->width - 32u;
    height = framebuffer->height > 760u ? 660u : framebuffer->height - 64u;
    if (width < 560u)
        width = framebuffer->width;
    if (height < 360u)
        height = framebuffer->height;
    x = ((int)framebuffer->width - (int)width) / 2;
    y = ((int)framebuffer->height - (int)height) / 2;
    editor.window = gui_window_create(process_current() ? process_current()->pid : 0,
                                      x, y, width, height, editor_window_event);
    if (!editor.window)
        return -1;
    editor.window->min_width = width < 560u ? width : 560u;
    editor.window->min_height = height < 360u ? height : 360u;
    for (uint32_t i = 0; i < EDITOR_MAX_BUFFERS; ++i)
        clear_buffer(i);
    editor.buffers[0].used = 1; /* tab 0: the starting Untitled document */
    editor.active_buffer = 0;
    editor.buffers_ready = 1;
    editor.tree_visible = 1;
    /* Start the tree where the files actually are. Listing "/" showed an
     * empty RAMFS root, which is why the editor looked empty. */
    copy_text(editor.tree_dir, sizeof(editor.tree_dir), "/Volumes/Disk0");
    editor.length = 0;
    editor.cursor = 0;
    editor.scroll_line = 0;
    editor.scroll_column = 0;
    editor.preferred_column = UINT32_MAX;
    editor.path[0] = '\0';
    editor.text[0] = '\0';
    editor.dialog = EDITOR_DIALOG_NONE;
    editor.dirty = 0;
    reload_tree();
    if (editor.tree_count <= 1u)
    {
        /* No boot disk in this boot: show /Users instead of an empty tree. */
        copy_text(editor.tree_dir, sizeof(editor.tree_dir), "/Users");
        reload_tree();
    }
    editor_status("New document. Click a file in the folder tree on the left.");
    update_title();
    gui_window_show(editor.window);
    gui_window_focus(editor.window);
    if (path)
        (void)editor_load_file(path);
    render_editor(editor.window);
    return 0;
}

int gui_editor_open(void)
{
    return gui_editor_open_internal(NULL);
}

int gui_editor_open_path(const char *path)
{
    if (!path || !path[0])
        return -1;
    return gui_editor_open_internal(path);
}
