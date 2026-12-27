#include "editor.h"

#include "compositor.h"
#include "input.h"
#include "ui.h"
#include "window.h"
#include "../kernel/proc.h"
#include "../kernel/vfs.h"

#include <stddef.h>
#include <stdint.h>

#define EDITOR_TEXT_CAPACITY VFS_INLINE_CAP
#define EDITOR_PATH_CAPACITY VFS_MAX_PATH
#define EDITOR_TOOLBAR_HEIGHT 40
#define EDITOR_STATUS_HEIGHT 24
#define EDITOR_GUTTER_WIDTH 48
#define EDITOR_LINE_HEIGHT 16
#define EDITOR_CHAR_WIDTH 8

#define EDITOR_BACKGROUND 0x00131D2Au
#define EDITOR_TOOLBAR 0x00202E3Eu
#define EDITOR_GUTTER 0x001A2735u
#define EDITOR_CURRENT_LINE 0x001B2C3Bu
#define EDITOR_TEXT 0x00DCE7F0u
#define EDITOR_MUTED 0x008FA4B7u
#define EDITOR_ACCENT 0x0058C4B6u
#define EDITOR_CURSOR 0x00F2B84Bu
#define EDITOR_PANEL 0x00212F40u
#define EDITOR_EDGE 0x005B7890u

enum editor_dialog_mode
{
    EDITOR_DIALOG_NONE,
    EDITOR_DIALOG_OPEN,
    EDITOR_DIALOG_SAVE_AS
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
};

static struct gui_editor_state editor;
static char editor_read_buffer[EDITOR_TEXT_CAPACITY];

static uint32_t text_length(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

static int path_allowed(const char *path)
{
    static const char *const roots[] = { "/Users/", "/Temp/" };
    for (size_t root = 0; root < sizeof(roots) / sizeof(roots[0]); ++root)
    {
        size_t length = text_length(roots[root]);
        size_t i = 0;
        while (i < length && path[i] == roots[root][i])
            ++i;
        if (i != length || path[i] == '\0' || path[text_length(path) - 1u] == '/')
            continue;

        const char *segment = path;
        for (const char *cursor = path; ; ++cursor)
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
    return 0;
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

static uint32_t visible_columns(const gui_window_t *window)
{
    int width = (int)window->width - EDITOR_GUTTER_WIDTH - 20;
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

static void draw_button(gui_ui_t *ui, int x, const char *label, int width)
{
    gui_ui_draw_button(ui, x, 8, width, 24, label, 0);
}

static void draw_line_number(gui_ui_t *ui, int y, uint32_t line)
{
    char number[12];
    size_t length = 0;
    number[0] = '\0';
    append_number(number, sizeof(number), &length, line + 1u);
    gui_ui_set_colors(ui, EDITOR_MUTED, EDITOR_GUTTER);
    gui_ui_draw_text(ui, 8, y + 4, number, EDITOR_GUTTER_WIDTH - 14,
                     EDITOR_LINE_HEIGHT, 0);
}

static void render_editor(gui_window_t *window)
{
    gui_ui_t ui;
    int width;
    int height;
    int body_top = EDITOR_TOOLBAR_HEIGHT;
    int footer_top;
    int text_x = EDITOR_GUTTER_WIDTH;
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
    draw_button(&ui, 10, "New", 48);
    draw_button(&ui, 64, "Open", 54);
    draw_button(&ui, 124, "Save", 52);
    draw_button(&ui, 182, "Save As", 68);
    draw_button(&ui, 254, "Revert", 60);
    gui_ui_set_colors(&ui, EDITOR_MUTED, EDITOR_TOOLBAR);
    gui_ui_draw_text(&ui, 328, 16, editor.path[0] ? editor.path : "Untitled",
                     width - 338, 12, 0);

    gui_ui_fill_rect(&ui, 0, body_top, EDITOR_GUTTER_WIDTH,
                     footer_top - body_top, EDITOR_GUTTER);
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
            gui_ui_fill_rect(&ui, EDITOR_GUTTER_WIDTH, y,
                             width - EDITOR_GUTTER_WIDTH, EDITOR_LINE_HEIGHT,
                             EDITOR_CURRENT_LINE);
        draw_line_number(&ui, y, line);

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
        gui_ui_draw_text(&ui, text_x, y + 4, line_buffer,
                         width - text_x - 8, EDITOR_LINE_HEIGHT, 0);
        if (line == cursor_line && cursor_col >= editor.scroll_column &&
            cursor_col < editor.scroll_column + columns)
        {
            int cursor_x = text_x +
                           (int)(cursor_col - editor.scroll_column) * EDITOR_CHAR_WIDTH;
            gui_ui_fill_rect(&ui, cursor_x, y + 2, 2, EDITOR_LINE_HEIGHT - 4,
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
    gui_ui_draw_text(&ui, 10, footer_top + 8, status, width - 20, 12, 0);

    if (editor.dialog != EDITOR_DIALOG_NONE)
    {
        int panel_width = width - 32;
        int panel_height = 156;
        int panel_x = 16;
        int panel_y = (height - panel_height) / 2;
        int field_y = panel_y + 52;
        int visible_chars;
        uint32_t first_char;
        char visible_path[EDITOR_PATH_CAPACITY];
        size_t visible_length = 0;
        const char *heading = editor.dialog == EDITOR_DIALOG_OPEN
                                  ? "Open a document"
                                  : "Save document as";
        gui_ui_fill_rect(&ui, panel_x, panel_y, panel_width, panel_height,
                         EDITOR_PANEL);
        gui_ui_draw_rect(&ui, panel_x, panel_y, panel_width, panel_height,
                         EDITOR_ACCENT);
        gui_ui_set_colors(&ui, EDITOR_TEXT, EDITOR_PANEL);
        gui_ui_draw_text(&ui, panel_x + 16, panel_y + 14, heading,
                         panel_width - 32, 12, 0);
        gui_ui_set_colors(&ui, EDITOR_MUTED, EDITOR_PANEL);
        gui_ui_draw_text(&ui, panel_x + 16, panel_y + 34,
                         "Enter a path under /Users/ or /Temp/",
                         panel_width - 32, 12, 0);
        gui_ui_fill_rect(&ui, panel_x + 12, field_y, panel_width - 24, 24,
                         EDITOR_BACKGROUND);
        gui_ui_draw_rect(&ui, panel_x + 12, field_y, panel_width - 24, 24,
                         EDITOR_EDGE);
        visible_chars = (panel_width - 44) / EDITOR_CHAR_WIDTH;
        if (visible_chars < 1)
            visible_chars = 1;
        first_char = editor.dialog_cursor > (uint32_t)visible_chars
                         ? editor.dialog_cursor - (uint32_t)visible_chars
                         : 0u;
        while (first_char + visible_length < editor.dialog_length &&
               visible_length < sizeof(visible_path) - 1u)
        {
            visible_path[visible_length] =
                editor.dialog_path[first_char + visible_length];
            ++visible_length;
        }
        visible_path[visible_length] = '\0';
        gui_ui_set_clip(&ui, panel_x + 16, field_y + 4,
                        panel_width - 32, 16);
        gui_ui_set_colors(&ui, EDITOR_TEXT, EDITOR_BACKGROUND);
        gui_ui_draw_text(&ui, panel_x + 18, field_y + 8, visible_path,
                         panel_width - 40, 8, 0);
        if (editor.dialog_cursor >= first_char &&
            editor.dialog_cursor - first_char <= (uint32_t)visible_chars)
        {
            int cursor_x = panel_x + 18 +
                           (int)(editor.dialog_cursor - first_char) * EDITOR_CHAR_WIDTH;
            gui_ui_fill_rect(&ui, cursor_x, field_y + 6, 1, 12, EDITOR_CURSOR);
        }
        gui_ui_set_clip(&ui, 0, 0, width, height);
        gui_ui_draw_button(&ui, panel_x + 12, panel_y + 112, 72, 28,
                           editor.dialog == EDITOR_DIALOG_OPEN ? "Open" : "Save", 0);
        gui_ui_draw_button(&ui, panel_x + 92, panel_y + 112, 72, 28,
                           "Cancel", 0);
    }

    gui_ui_request_redraw(window);
}

static void editor_status(const char *message)
{
    editor.status = message;
}

static void editor_mark_changed(void)
{
    editor.dirty = 1;
    editor_status("Unsaved changes");
    update_title();
}

static int editor_load_file(const char *path)
{
    int length;
    uint32_t output = 0;
    if (!path_allowed(path))
    {
        editor_status("Use a path under /Users/ or /Temp/");
        return -1;
    }
    length = vfs_read_path(path, editor_read_buffer, sizeof(editor_read_buffer));
    if (length < 0)
    {
        editor_status("Could not open file");
        return -1;
    }
    if ((size_t)length >= sizeof(editor_read_buffer))
    {
        editor_status("File exceeds the 8191-byte limit");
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
        if (output + 1u >= sizeof(editor.text))
        {
            editor_status("File exceeds the 8191-byte limit");
            return -1;
        }
        editor.text[output++] = value;
    }
    editor.length = output;
    editor.cursor = 0;
    editor.scroll_line = 0;
    editor.scroll_column = 0;
    editor.preferred_column = UINT32_MAX;
    editor.dirty = 0;
    copy_text(editor.path, sizeof(editor.path), path);
    editor_status("Document opened");
    update_title();
    return 0;
}

static int editor_save_file(const char *path)
{
    if (!path_allowed(path))
    {
        editor_status("Use a path under /Users/ or /Temp/");
        return -1;
    }
    if (vfs_write_file(path, editor.text, editor.length) < 0)
    {
        editor_status("Could not save file");
        return -1;
    }
    copy_text(editor.path, sizeof(editor.path), path);
    editor.dirty = 0;
    editor_status("Saved");
    update_title();
    return 0;
}

static void editor_begin_dialog(enum editor_dialog_mode mode)
{
    editor.dialog = mode;
    if (mode == EDITOR_DIALOG_SAVE_AS && editor.path[0])
        copy_text(editor.dialog_path, sizeof(editor.dialog_path), editor.path);
    else
        copy_text(editor.dialog_path, sizeof(editor.dialog_path), "/Users/");
    editor.dialog_length = text_length(editor.dialog_path);
    editor.dialog_cursor = editor.dialog_length;
    editor_status(mode == EDITOR_DIALOG_OPEN ? "Choose a document" : "Choose a save path");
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
        if (editor.dirty)
        {
            editor_status("Save or revert before opening another file");
            return;
        }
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
    if (editor.dirty)
    {
        editor_status("Save or revert before creating a new document");
        return;
    }
    editor.length = 0;
    editor.cursor = 0;
    editor.scroll_line = 0;
    editor.scroll_column = 0;
    editor.preferred_column = UINT32_MAX;
    editor.path[0] = '\0';
    editor.dirty = 0;
    editor_status("New document");
    update_title();
}

static void editor_revert(void)
{
    if (editor.path[0] == '\0')
    {
        editor.length = 0;
        editor.cursor = 0;
        editor.scroll_line = 0;
        editor.scroll_column = 0;
        editor.preferred_column = UINT32_MAX;
        editor.dirty = 0;
        editor_status("Changes discarded");
        update_title();
        return;
    }
    (void)editor_load_file(editor.path);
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
    int panel_y = (height - 156) / 2;
    int field_x = panel_x + 12;
    int field_y = panel_y + 52;
    if (point_in_rect(x, y, field_x, field_y, panel_width - 24, 24))
    {
        int visible_chars = (panel_width - 44) / EDITOR_CHAR_WIDTH;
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
    if (point_in_rect(x, y, panel_x + 12, panel_y + 112, 72, 28))
        editor_confirm_dialog();
    else if (point_in_rect(x, y, panel_x + 92, panel_y + 112, 72, 28))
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
    if (y >= 8 && y < 32)
    {
        if (point_in_rect(x, y, 10, 8, 48, 24))
            editor_new_document();
        else if (point_in_rect(x, y, 64, 8, 54, 24))
        {
            if (editor.dirty)
                editor_status("Save or revert before opening another file");
            else
                editor_begin_dialog(EDITOR_DIALOG_OPEN);
        }
        else if (point_in_rect(x, y, 124, 8, 52, 24))
        {
            if (editor.path[0])
                (void)editor_save_file(editor.path);
            else
                editor_begin_dialog(EDITOR_DIALOG_SAVE_AS);
        }
        else if (point_in_rect(x, y, 182, 8, 68, 24))
            editor_begin_dialog(EDITOR_DIALOG_SAVE_AS);
        else if (point_in_rect(x, y, 254, 8, 60, 24))
            editor_revert();
        return;
    }
    if (y < EDITOR_TOOLBAR_HEIGHT ||
        y >= (int)window->height - EDITOR_STATUS_HEIGHT)
        return;

    uint32_t row = (uint32_t)(y - EDITOR_TOOLBAR_HEIGHT) / EDITOR_LINE_HEIGHT;
    uint32_t line = editor.scroll_line + row;
    if (line >= total_lines())
        line = total_lines() - 1u;
    uint32_t start = position_for_line(line);
    uint32_t end = line_end(start);
    uint32_t column = editor.scroll_column;
    if (x > EDITOR_GUTTER_WIDTH)
        column += (uint32_t)(x - EDITOR_GUTTER_WIDTH) / EDITOR_CHAR_WIDTH;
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
        if (editor.dirty)
            editor_status("Save or revert before closing");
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
        if (editor.dirty)
            editor_status("Save or revert before closing");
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

    width = framebuffer->width > 840u ? 800u : framebuffer->width - 32u;
    height = framebuffer->height > 640u ? 560u : framebuffer->height - 64u;
    if (width < 240u)
        width = framebuffer->width;
    if (height < 180u)
        height = framebuffer->height;
    x = ((int)framebuffer->width - (int)width) / 2;
    y = ((int)framebuffer->height - (int)height) / 2;
    editor.window = gui_window_create(process_current() ? process_current()->pid : 0,
                                      x, y, width, height, editor_window_event);
    if (!editor.window)
        return -1;
    editor.window->min_width = width < 420u ? width : 420u;
    editor.window->min_height = height < 280u ? height : 280u;
    editor.length = 0;
    editor.cursor = 0;
    editor.scroll_line = 0;
    editor.scroll_column = 0;
    editor.preferred_column = UINT32_MAX;
    editor.path[0] = '\0';
    editor.dialog = EDITOR_DIALOG_NONE;
    editor.dirty = 0;
    editor_status("New document");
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
