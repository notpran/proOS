#include "terminal.h"

#include "compositor.h"
#include "desktop.h"
#include "graphics.h"
#include "input.h"
#include "ui.h"
#include "window.h"
#include "shell.h"

#include "proc.h"
#include "../kernel/shell.h"
#include "../kernel/vga.h"

#define TERMINAL_OUTPUT_CAPACITY 8192
#define TERMINAL_INPUT_CAPACITY 256
#define TERMINAL_HISTORY_CAPACITY 8
#define TERMINAL_CELL_WIDTH 8
#define TERMINAL_LINE_HEIGHT 10
#define TERMINAL_INK 0x00D6E4EEu
#define TERMINAL_PROMPT 0x0076E3B2u
#define TERMINAL_BACKGROUND 0x00101820u
#define TERMINAL_CURSOR 0x00F2B84Bu
#define TERMINAL_KEY_QUEUE_CAPACITY 128u
#define TERMINAL_ASYNC_OUTPUT_CAPACITY 256u

struct terminal_async_output
{
    char value;
    uint8_t clear;
};

static gui_window_t *terminal_window;
static char output[TERMINAL_OUTPUT_CAPACITY];
static char render_line[TERMINAL_OUTPUT_CAPACITY + 1];
static size_t output_length;
static uint16_t line_starts[TERMINAL_OUTPUT_CAPACITY + 1];
static size_t line_count;
static char input[TERMINAL_INPUT_CAPACITY];
static size_t input_length;
static char history[TERMINAL_HISTORY_CAPACITY][TERMINAL_INPUT_CAPACITY];
static size_t history_count;
static int history_position = -1;
static size_t scroll_lines;
static struct terminal_key_event key_queue[TERMINAL_KEY_QUEUE_CAPACITY];
static size_t key_queue_head;
static size_t key_queue_count;
static pid_t key_queue_owner;
static struct terminal_async_output async_output[TERMINAL_ASYNC_OUTPUT_CAPACITY];
static volatile uint32_t async_output_head;
static volatile uint32_t async_output_tail;
static volatile int package_command_running;
static char package_command[TERMINAL_INPUT_CAPACITY];

static void terminal_render(gui_window_t *window);
static void terminal_output_char(char value);
static void terminal_output_clear(void);
static void terminal_package_command_task(void);

static void terminal_async_output_push(char value, int clear)
{
    for (;;)
    {
        uint32_t head = async_output_head;
        uint32_t next = (head + 1u) % TERMINAL_ASYNC_OUTPUT_CAPACITY;
        if (next != async_output_tail)
        {
            async_output[head].value = value;
            async_output[head].clear = (uint8_t)(clear != 0);
            __asm__ __volatile__("" ::: "memory");
            async_output_head = next;
            return;
        }
        process_yield();
    }
}

static void terminal_async_sink_char(char value)
{
    terminal_async_output_push(value, 0);
}

static void terminal_async_sink_clear(void)
{
    terminal_async_output_push(0, 1);
}

void gui_terminal_refresh(void)
{
    int changed = 0;
    while (async_output_tail != async_output_head)
    {
        uint32_t tail = async_output_tail;
        struct terminal_async_output event = async_output[tail];
        __asm__ __volatile__("" ::: "memory");
        async_output_tail = (tail + 1u) % TERMINAL_ASYNC_OUTPUT_CAPACITY;
        if (event.clear)
            terminal_output_clear();
        else
            terminal_output_char(event.value);
        changed = 1;
    }
    if (changed && terminal_window && terminal_window->id != 0)
    {
        terminal_render(terminal_window);
        gui_compositor_request_redraw();
    }
}

static int terminal_starts_with(const char *text, const char *prefix)
{
    while (*prefix)
    {
        if (*text++ != *prefix++)
            return 0;
    }
    return 1;
}

static int terminal_is_package_operation(const char *command)
{
    while (*command == ' ')
        ++command;
    if (!terminal_starts_with(command, "pkg") || command[3] != ' ')
        return 0;
    command += 3;
    while (*command == ' ')
        ++command;
    if (terminal_starts_with(command, "install"))
        command += 7;
    else if (terminal_starts_with(command, "update"))
        command += 6;
    else
        return 0;
    return *command == ' ' || *command == '\0';
}

static void terminal_output_text(const char *text)
{
    while (*text)
        terminal_output_char(*text++);
}

static int terminal_start_package_command(const char *command)
{
    if (!terminal_is_package_operation(command))
        return 0;
    if (package_command_running)
    {
        terminal_output_text("A package operation is already running.\n");
        return 1;
    }

    size_t i = 0;
    while (command[i] && i + 1u < sizeof(package_command))
    {
        package_command[i] = command[i];
        ++i;
    }
    package_command[i] = '\0';
    terminal_output_text("Starting package operation in the background.\n");
    package_command_running = 1;
    if (process_create_kernel(terminal_package_command_task, PROC_STACK_SIZE) < 0)
    {
        package_command_running = 0;
        terminal_output_text("Unable to start package operation.\n");
    }
    return 1;
}

static void terminal_package_command_task(void)
{
    vga_set_text_sink(terminal_async_sink_char, terminal_async_sink_clear);
    (void)shell_execute_line(package_command);
    vga_set_text_sink(NULL, NULL);
    gui_shell_invalidate_apps();
    package_command_running = 0;
}

static void terminal_output_clear(void)
{
    output_length = 0;
    output[0] = '\0';
    scroll_lines = 0;
}

void terminal_clear(void)
{
    terminal_output_clear();
    if (terminal_window && terminal_window->id != 0)
        terminal_render(terminal_window);
}

int terminal_write(const char *text, size_t length)
{
    if (!text || length == 0)
        return 0;
    for (size_t i = 0; i < length; ++i)
        terminal_output_char(text[i]);
    if (terminal_window && terminal_window->id != 0)
        terminal_render(terminal_window);
    return (int)length;
}

size_t terminal_read(char *buffer, size_t length)
{
    if (!buffer || length == 0 || input_length == 0)
        return 0;
    size_t to_copy = input_length < length ? input_length : length;
    for (size_t i = 0; i < to_copy; ++i)
        buffer[i] = input[i];
    input_length -= to_copy;
    if (input_length > 0)
    {
        for (size_t i = 0; i < input_length; ++i)
            input[i] = input[i + to_copy];
    }
    input[input_length] = '\0';
    history_position = -1;
    return to_copy;
}

int terminal_input_claim(pid_t pid)
{
    if (pid <= 0 || (key_queue_owner != 0 && key_queue_owner != pid))
        return -1;
    key_queue_owner = pid;
    key_queue_head = 0;
    key_queue_count = 0;
    input_length = 0;
    input[0] = '\0';
    history_position = -1;
    return 0;
}

void terminal_input_release(pid_t pid)
{
    if (pid != key_queue_owner)
        return;
    key_queue_owner = 0;
    key_queue_head = 0;
    key_queue_count = 0;
    input_length = 0;
    input[0] = '\0';
    history_position = -1;
}

int terminal_input_active(void)
{
    return key_queue_owner > 0;
}

int terminal_input_read(pid_t pid, struct terminal_key_event *event)
{
    if (!event || pid <= 0 || pid != key_queue_owner)
        return -1;
    if (key_queue_count == 0)
        return 0;
    *event = key_queue[key_queue_head];
    key_queue_head = (key_queue_head + 1u) % TERMINAL_KEY_QUEUE_CAPACITY;
    --key_queue_count;
    return 1;
}

static void terminal_input_push(const gui_event_t *event)
{
    if (!event || key_queue_owner <= 0)
        return;
    if (key_queue_count == TERMINAL_KEY_QUEUE_CAPACITY)
    {
        key_queue_head = (key_queue_head + 1u) % TERMINAL_KEY_QUEUE_CAPACITY;
        --key_queue_count;
    }
    size_t index = (key_queue_head + key_queue_count) % TERMINAL_KEY_QUEUE_CAPACITY;
    key_queue[index].code = event->code;
    key_queue[index].ch = event->ch;
    ++key_queue_count;
}

static void terminal_output_char(char value)
{
    if (value == '\r')
    {
        while (output_length > 0 && output[output_length - 1] != '\n')
            --output_length;
        output[output_length] = '\0';
        return;
    }
    if (value == '\b' || value == 0x7F)
    {
        if (output_length > 0 && output[output_length - 1] != '\n')
            --output_length;
        output[output_length] = '\0';
        return;
    }
    if (value != '\n' && ((unsigned char)value < 0x20u || (unsigned char)value > 0x7Eu))
        return;

    if (output_length == TERMINAL_OUTPUT_CAPACITY - 1u)
    {
        size_t discard = TERMINAL_OUTPUT_CAPACITY / 8u;
        size_t index = discard;
        while (index < output_length && output[index] != '\n')
            ++index;
        if (index < output_length)
            discard = index + 1u;
        for (size_t i = discard; i < output_length; ++i)
            output[i - discard] = output[i];
        output_length -= discard;
    }
    output[output_length++] = value;
    output[output_length] = '\0';
    scroll_lines = 0;
}

static void terminal_sink_char(char value)
{
    terminal_output_char(value);
}

static void terminal_sink_clear(void)
{
    terminal_output_clear();
}

static void terminal_line_layout(size_t columns)
{
    size_t column = 0;
    if (columns == 0)
        columns = 1;
    line_count = 1;
    line_starts[0] = 0;
    for (size_t i = 0; i < output_length; ++i)
    {
        if (output[i] == '\r')
            continue;
        if (output[i] == '\n')
        {
            if (line_count < TERMINAL_OUTPUT_CAPACITY)
                line_starts[line_count++] = (uint16_t)(i + 1u);
            column = 0;
            continue;
        }
        ++column;
        if (column >= columns && i + 1u < output_length && output[i + 1u] != '\n')
        {
            if (line_count < TERMINAL_OUTPUT_CAPACITY)
                line_starts[line_count++] = (uint16_t)(i + 1u);
            column = 0;
        }
    }
}

static void terminal_draw_output(gui_ui_t *ui, int width, int height,
                                 size_t columns, size_t visible_rows)
{
    size_t first_line;
    size_t end_line;
    size_t max_scroll;
    if (visible_rows == 0)
        return;
    terminal_line_layout(columns);
    max_scroll = line_count > visible_rows ? line_count - visible_rows : 0;
    if (scroll_lines > max_scroll)
        scroll_lines = max_scroll;
    end_line = line_count - scroll_lines;
    first_line = end_line > visible_rows ? end_line - visible_rows : 0;
    gui_ui_set_colors(ui, TERMINAL_INK, TERMINAL_BACKGROUND);
    for (size_t row = 0; row < visible_rows && first_line + row < end_line; ++row)
    {
        size_t line = first_line + row;
        size_t start = line_starts[line];
        size_t end = line + 1u < line_count ? line_starts[line + 1u] : output_length;
        size_t length = end > start ? end - start : 0;
        if (length > columns)
            length = columns;
        if (length > sizeof(render_line) - 1u)
            length = sizeof(render_line) - 1u;
        if (length > 0 && output[start + length - 1u] == '\n')
            --length;
        for (size_t i = 0; i < length; ++i)
            render_line[i] = output[start + i];
        render_line[length] = '\0';
        gui_ui_draw_text(ui, 8, 8 + (int)(row * TERMINAL_LINE_HEIGHT),
                         render_line, width - 16, TERMINAL_LINE_HEIGHT, 0);
    }
    (void)height;
}

static void terminal_render(gui_window_t *window)
{
    gui_ui_t ui;
    int width;
    int height;
    size_t columns;
    size_t rows;
    size_t input_rows;
    size_t output_rows;
    size_t input_cells;
    int input_y;
    if (!window || !window->surface)
        return;
    width = (int)window->width;
    height = (int)window->height;
    gui_ui_init(&ui, window->surface);
    gui_ui_set_spacing(&ui, 0, TERMINAL_LINE_HEIGHT - 8);
    gui_ui_set_colors(&ui, TERMINAL_INK, TERMINAL_BACKGROUND);
    gui_ui_fill_rect(&ui, 0, 0, width, height, TERMINAL_BACKGROUND);
    gui_ui_draw_rect(&ui, 0, 0, width, height, 0x00304763u);

    columns = width > 16 ? (size_t)(width - 16) / TERMINAL_CELL_WIDTH : 1;
    rows = height > 16 ? (size_t)(height - 16) / TERMINAL_LINE_HEIGHT : 1;
    if (columns == 0)
        columns = 1;
    if (rows < 2)
        rows = 2;
    input_cells = columns > 2u ? columns - 2u : 1u;
    input_rows = input_length == 0 ? 1u : (input_length + input_cells - 1u) / input_cells;
    if (input_rows == 0)
        input_rows = 1;
    if (input_rows >= rows)
        input_rows = rows - 1u;
    output_rows = rows - input_rows;
    terminal_draw_output(&ui, width, height, columns, output_rows);

    input_y = 8 + (int)(output_rows * TERMINAL_LINE_HEIGHT);
    gui_ui_set_clip(&ui, 8, input_y, width - 16,
                    (int)(input_rows * TERMINAL_LINE_HEIGHT));
    gui_ui_set_colors(&ui, TERMINAL_PROMPT, TERMINAL_BACKGROUND);
    gui_ui_draw_text(&ui, 8, input_y, "> ", width - 16,
                     (int)(input_rows * TERMINAL_LINE_HEIGHT), 0);
    gui_ui_set_colors(&ui, TERMINAL_INK, TERMINAL_BACKGROUND);
    gui_ui_draw_text(&ui, 8 + 2 * TERMINAL_CELL_WIDTH, input_y, input,
                     width - 16 - 2 * TERMINAL_CELL_WIDTH,
                     (int)(input_rows * TERMINAL_LINE_HEIGHT), 1);
    size_t cursor_row = 0;
    size_t cursor_column = 2;
    if (input_length > 0)
    {
        cursor_row = (input_length - 1u) / input_cells;
        cursor_column += (input_length - 1u) % input_cells + 1u;
    }
    int cursor_x = 8 + (int)(cursor_column * TERMINAL_CELL_WIDTH);
    int cursor_y = input_y + (int)(cursor_row * TERMINAL_LINE_HEIGHT);
    gui_ui_fill_rect(&ui, cursor_x, cursor_y + 7, TERMINAL_CELL_WIDTH - 1, 2, TERMINAL_CURSOR);
    gui_ui_set_clip(&ui, 0, 0, width, height);
    gui_ui_request_redraw(window);
}

static void terminal_save_history(void)
{
    if (input_length == 0)
        return;
    if (history_count > 0)
    {
        size_t last = history_count - 1u;
        size_t i = 0;
        while (input[i] && history[last][i] && input[i] == history[last][i])
            ++i;
        if (input[i] == '\0' && history[last][i] == '\0')
            return;
    }
    if (history_count == TERMINAL_HISTORY_CAPACITY)
    {
        for (size_t i = 1; i < TERMINAL_HISTORY_CAPACITY; ++i)
            for (size_t j = 0; j < TERMINAL_INPUT_CAPACITY; ++j)
                history[i - 1u][j] = history[i][j];
        --history_count;
    }
    for (size_t i = 0; i <= input_length; ++i)
        history[history_count][i] = input[i];
    ++history_count;
}

static void terminal_submit(void)
{
    char command[TERMINAL_INPUT_CAPACITY];
    size_t length = input_length;
    if (length >= sizeof(command))
        length = sizeof(command) - 1u;
    for (size_t i = 0; i < length; ++i)
        command[i] = input[i];
    command[length] = '\0';
    terminal_save_history();
    terminal_output_char('>');
    terminal_output_char(' ');
    for (size_t i = 0; i < length; ++i)
        terminal_output_char(command[i]);
    terminal_output_char('\n');
    input_length = 0;
    input[0] = '\0';
    history_position = -1;
    gui_ui_request_redraw(terminal_window);

    if (package_command_running)
    {
        terminal_output_text("A package operation is already running.\n");
        terminal_render(terminal_window);
        return;
    }
    if (terminal_start_package_command(command))
    {
        terminal_render(terminal_window);
        return;
    }

    /* Built-in "clear" command: wipe the terminal screen. */
    if (length == 5 && command[0] == 'c' && command[1] == 'l' &&
        command[2] == 'e' && command[3] == 'a' && command[4] == 'r')
    {
        terminal_clear();
        return;
    }

    vga_set_text_sink(terminal_sink_char, terminal_sink_clear);
    shell_execute_line(command);
    vga_set_text_sink(NULL, NULL);
    if (terminal_window && terminal_window->id != 0)
        terminal_render(terminal_window);
}

static void terminal_history_move(int direction)
{
    if (direction < 0)
    {
        if (history_count == 0 || history_position + 1 >= (int)history_count)
            return;
        ++history_position;
        const char *entry = history[history_count - 1u - (size_t)history_position];
        size_t i = 0;
        while (entry[i] && i + 1u < sizeof(input))
        {
            input[i] = entry[i];
            ++i;
        }
        input[i] = '\0';
        input_length = i;
    }
    else
    {
        if (history_position < 0)
            return;
        --history_position;
        if (history_position < 0)
        {
            input_length = 0;
            input[0] = '\0';
            return;
        }
        const char *entry = history[history_count - 1u - (size_t)history_position];
        size_t i = 0;
        while (entry[i] && i + 1u < sizeof(input))
        {
            input[i] = entry[i];
            ++i;
        }
        input[i] = '\0';
        input_length = i;
    }
}

static void terminal_event(gui_window_t *window, const gui_event_t *event)
{
    if (!window || !event)
        return;
    if (event->type == GUI_EVENT_CLOSE)
    {
        terminal_window = NULL;
        gui_window_destroy(window);
        return;
    }
    if (event->type == GUI_EVENT_RESIZE)
    {
        terminal_render(window);
        return;
    }
    if (event->type == GUI_EVENT_MOUSE_SCROLL)
    {
        if (event->y > 0)
            scroll_lines += (size_t)event->y;
        else if (event->y < 0)
        {
            size_t amount = (size_t)(-(int64_t)event->y);
            scroll_lines = amount > scroll_lines ? 0 : scroll_lines - amount;
        }
        terminal_render(window);
        return;
    }
    if (event->type != GUI_EVENT_KEY_DOWN)
        return;
    if (key_queue_owner > 0)
    {
        terminal_input_push(event);
        return;
    }
    if (event->code == GUI_KEY_PAGE_UP)
    {
        size_t page = window->height / TERMINAL_LINE_HEIGHT;
        if (page == 0)
            page = 1;
        scroll_lines += page;
    }
    else if (event->code == GUI_KEY_PAGE_DOWN)
    {
        size_t page = window->height / TERMINAL_LINE_HEIGHT;
        if (page == 0)
            page = 1;
        scroll_lines = page > scroll_lines ? 0 : scroll_lines - page;
    }
    else if (event->code == GUI_KEY_ARROW_UP)
        terminal_history_move(-1);
    else if (event->code == GUI_KEY_ARROW_DOWN)
        terminal_history_move(1);
    else if (event->ch == '\n' || event->ch == '\r')
    {
        terminal_submit();
        return;
    }
    else if (event->ch == '\b' || event->ch == 0x7Fu)
    {
        if (input_length > 0)
            input[--input_length] = '\0';
        history_position = -1;
    }
    else if (event->ch >= 0x20u && event->ch <= 0x7Eu &&
             input_length + 1u < sizeof(input))
    {
        input[input_length++] = (char)event->ch;
        input[input_length] = '\0';
        history_position = -1;
    }
    else
    {
        return;
    }
    terminal_render(window);
}

int gui_terminal_open(void)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    int width;
    int height;
    if (!framebuffer)
        return -1;
    if (terminal_window && terminal_window->id != 0)
    {
        gui_window_restore(terminal_window);
        gui_window_show(terminal_window);
        gui_window_focus(terminal_window);
        gui_ui_request_redraw(terminal_window);
        return 0;
    }

    width = framebuffer->width > 640u ? 640 : (int)framebuffer->width;
    height = framebuffer->height > 420u ? 420 : (int)framebuffer->height;
    if (width < 260 || height < 140)
        return -1;
    terminal_window = gui_window_create(process_current() ? process_current()->pid : 0,
                                        ((int)framebuffer->width - width) / 2,
                                        ((int)framebuffer->height - height) / 2,
                                        (uint32_t)width, (uint32_t)height, terminal_event);
    if (!terminal_window)
        return -1;
    terminal_window->min_width = 260;
    terminal_window->min_height = 140;
    gui_window_set_title(terminal_window, "Terminal");
    terminal_output_clear();
    input_length = 0;
    input[0] = '\0';
    history_position = -1;
    scroll_lines = 0;
    gui_window_show(terminal_window);
    gui_window_focus(terminal_window);
    terminal_render(terminal_window);
    return 0;
}
