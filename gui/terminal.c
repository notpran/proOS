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
/* One interactive shell terminal (session 0) plus up to this many PMD
 * app terminals (Files, Browser, ...) open at the same time. Each PMD
 * app used to borrow the shell terminal's window, so opening Files
 * replaced the Terminal and a second app could not start at all. Now
 * every PMD app gets its own window and key queue and they stack. */
#define TERMINAL_MAX_PMD_SESSIONS 3u
#define TERMINAL_SESSION_COUNT (TERMINAL_MAX_PMD_SESSIONS + 1u)

struct terminal_async_output
{
    char value;
    uint8_t clear;
};

struct terminal_session
{
    int used;
    int is_shell;
    pid_t owner_pid; /* PMD app pid; 0 for the shell session */
    gui_window_t *window;
    char title[40];
    char output[TERMINAL_OUTPUT_CAPACITY];
    size_t output_length;
    size_t scroll_lines;
    struct terminal_key_event key_queue[TERMINAL_KEY_QUEUE_CAPACITY];
    size_t key_queue_head;
    size_t key_queue_count;
    /* Shell session only: the editable command line. */
    char input[TERMINAL_INPUT_CAPACITY];
    size_t input_length;
    int history_position;
};

static struct terminal_session sessions[TERMINAL_SESSION_COUNT];
/* Layout scratch shared by all sessions: recomputed during every render
 * and consumed immediately, and rendering happens on the GUI thread. */
static char render_line[TERMINAL_OUTPUT_CAPACITY + 1];
static uint16_t line_starts[TERMINAL_OUTPUT_CAPACITY + 1];
static size_t line_count;
static char history[TERMINAL_HISTORY_CAPACITY][TERMINAL_INPUT_CAPACITY];
static size_t history_count;
static struct terminal_async_output async_output[TERMINAL_ASYNC_OUTPUT_CAPACITY];
static volatile uint32_t async_output_head;
static volatile uint32_t async_output_tail;
static volatile int package_command_running;
static char package_command[TERMINAL_INPUT_CAPACITY];

static struct terminal_session *shell_session(void)
{
    return &sessions[0];
}

static struct terminal_session *session_by_window(gui_window_t *window)
{
    if (!window)
        return NULL;
    for (size_t i = 0; i < TERMINAL_SESSION_COUNT; ++i)
        if (sessions[i].used && sessions[i].window == window)
            return &sessions[i];
    return NULL;
}

static struct terminal_session *session_by_pid(pid_t pid)
{
    if (pid <= 0)
        return NULL;
    for (size_t i = 1; i < TERMINAL_SESSION_COUNT; ++i)
        if (sessions[i].used && sessions[i].owner_pid == pid)
            return &sessions[i];
    return NULL;
}

/* The session text written by the current process belongs to: a PMD app
 * writes to its own window; anything else (kernel shell, devices) goes
 * to the interactive shell terminal. */
static struct terminal_session *session_for_current(void)
{
    struct process *current = process_current();
    struct terminal_session *session =
        current ? session_by_pid(current->pid) : NULL;
    return session ? session : shell_session();
}

static void session_output_clear(struct terminal_session *session)
{
    session->output_length = 0;
    session->output[0] = '\0';
    session->scroll_lines = 0;
}

static void session_output_char(struct terminal_session *session, char value)
{
    if (value == '\r')
    {
        while (session->output_length > 0 &&
               session->output[session->output_length - 1] != '\n')
            --session->output_length;
        session->output[session->output_length] = '\0';
        return;
    }
    if (value == '\b' || value == 0x7F)
    {
        if (session->output_length > 0 &&
            session->output[session->output_length - 1] != '\n')
            --session->output_length;
        session->output[session->output_length] = '\0';
        return;
    }
    if (value != '\n' && ((unsigned char)value < 0x20u || (unsigned char)value > 0x7Eu))
        return;

    if (session->output_length == TERMINAL_OUTPUT_CAPACITY - 1u)
    {
        size_t discard = TERMINAL_OUTPUT_CAPACITY / 8u;
        size_t index = discard;
        while (index < session->output_length &&
               session->output[index] != '\n')
            ++index;
        if (index < session->output_length)
            discard = index + 1u;
        for (size_t i = discard; i < session->output_length; ++i)
            session->output[i - discard] = session->output[i];
        session->output_length -= discard;
    }
    session->output[session->output_length++] = value;
    session->output[session->output_length] = '\0';
    session->scroll_lines = 0;
}

static void terminal_render_session(struct terminal_session *session);

static void session_line_layout(struct terminal_session *session, size_t columns)
{
    size_t column = 0;
    if (columns == 0)
        columns = 1;
    line_count = 1;
    line_starts[0] = 0;
    for (size_t i = 0; i < session->output_length; ++i)
    {
        if (session->output[i] == '\r')
            continue;
        if (session->output[i] == '\n')
        {
            if (line_count < TERMINAL_OUTPUT_CAPACITY)
                line_starts[line_count++] = (uint16_t)(i + 1u);
            column = 0;
            continue;
        }
        ++column;
        if (column >= columns && i + 1u < session->output_length &&
            session->output[i + 1u] != '\n')
        {
            if (line_count < TERMINAL_OUTPUT_CAPACITY)
                line_starts[line_count++] = (uint16_t)(i + 1u);
            column = 0;
        }
    }
}

static void session_draw_output(struct terminal_session *session, gui_ui_t *ui,
                                int width, size_t columns, size_t visible_rows)
{
    size_t first_line;
    size_t end_line;
    size_t max_scroll;
    if (visible_rows == 0)
        return;
    session_line_layout(session, columns);
    max_scroll = line_count > visible_rows ? line_count - visible_rows : 0;
    if (session->scroll_lines > max_scroll)
        session->scroll_lines = max_scroll;
    end_line = line_count - session->scroll_lines;
    first_line = end_line > visible_rows ? end_line - visible_rows : 0;
    gui_ui_set_colors(ui, TERMINAL_INK, TERMINAL_BACKGROUND);
    for (size_t row = 0; row < visible_rows && first_line + row < end_line; ++row)
    {
        size_t line = first_line + row;
        size_t start = line_starts[line];
        size_t end = line + 1u < line_count ? line_starts[line + 1u]
                                            : session->output_length;
        size_t length = end > start ? end - start : 0;
        if (length > columns)
            length = columns;
        if (length > sizeof(render_line) - 1u)
            length = sizeof(render_line) - 1u;
        if (length > 0 && session->output[start + length - 1u] == '\n')
            --length;
        for (size_t i = 0; i < length; ++i)
            render_line[i] = session->output[start + i];
        render_line[length] = '\0';
        gui_ui_draw_text(ui, 8, 8 + (int)(row * TERMINAL_LINE_HEIGHT),
                         render_line, width - 16, TERMINAL_LINE_HEIGHT, 0);
    }
}

static void terminal_render_session(struct terminal_session *session)
{
    gui_ui_t ui;
    gui_window_t *window;
    int width;
    int height;
    size_t columns;
    size_t rows;
    if (!session || !session->window || !session->window->surface)
        return;
    window = session->window;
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

    if (!session->is_shell)
    {
        /* PMD app terminal: output fills the window, no prompt line. */
        session_draw_output(session, &ui, width, columns, rows);
        gui_ui_set_clip(&ui, 0, 0, width, height);
        gui_ui_request_redraw(window);
        return;
    }

    size_t input_rows;
    size_t output_rows;
    size_t input_cells;
    int input_y;
    input_cells = columns > 2u ? columns - 2u : 1u;
    input_rows = session->input_length == 0
                     ? 1u
                     : (session->input_length + input_cells - 1u) / input_cells;
    if (input_rows == 0)
        input_rows = 1;
    if (input_rows >= rows)
        input_rows = rows - 1u;
    output_rows = rows - input_rows;
    session_draw_output(session, &ui, width, columns, output_rows);

    input_y = 8 + (int)(output_rows * TERMINAL_LINE_HEIGHT);
    gui_ui_set_clip(&ui, 8, input_y, width - 16,
                    (int)(input_rows * TERMINAL_LINE_HEIGHT));
    gui_ui_set_colors(&ui, TERMINAL_PROMPT, TERMINAL_BACKGROUND);
    gui_ui_draw_text(&ui, 8, input_y, "> ", width - 16,
                     (int)(input_rows * TERMINAL_LINE_HEIGHT), 0);
    gui_ui_draw_text(&ui, 8 + 2 * TERMINAL_CELL_WIDTH, input_y, session->input,
                     width - 16 - 2 * TERMINAL_CELL_WIDTH,
                     (int)(input_rows * TERMINAL_LINE_HEIGHT), 1);
    size_t cursor_row = 0;
    size_t cursor_column = 2;
    if (session->input_length > 0)
    {
        cursor_row = (session->input_length - 1u) / input_cells;
        cursor_column += (session->input_length - 1u) % input_cells + 1u;
    }
    int cursor_x = 8 + (int)(cursor_column * TERMINAL_CELL_WIDTH);
    int cursor_y = input_y + (int)(cursor_row * TERMINAL_LINE_HEIGHT);
    gui_ui_fill_rect(&ui, cursor_x, cursor_y + 7, TERMINAL_CELL_WIDTH - 1, 2,
                     TERMINAL_CURSOR);
    gui_ui_set_clip(&ui, 0, 0, width, height);
    gui_ui_request_redraw(window);
}

/* ---- async (package command) output: always the shell terminal -------- */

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
    struct terminal_session *shell = shell_session();
    while (async_output_tail != async_output_head)
    {
        uint32_t tail = async_output_tail;
        struct terminal_async_output event = async_output[tail];
        __asm__ __volatile__("" ::: "memory");
        async_output_tail = (tail + 1u) % TERMINAL_ASYNC_OUTPUT_CAPACITY;
        if (event.clear)
            session_output_clear(shell);
        else
            session_output_char(shell, event.value);
        changed = 1;
    }
    if (changed && shell->window && shell->window->id != 0)
    {
        terminal_render_session(shell);
        gui_compositor_request_redraw();
    }
}

/* ---- shell commands through the terminal window ------------------------ */

static void terminal_output_text_session(struct terminal_session *session,
                                         const char *text)
{
    while (*text)
        session_output_char(session, *text++);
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

static void terminal_package_command_task(void)
{
    vga_set_text_sink(terminal_async_sink_char, terminal_async_sink_clear);
    (void)shell_execute_line(package_command);
    vga_set_text_sink(NULL, NULL);
    gui_shell_invalidate_apps();
    package_command_running = 0;
}

static int terminal_start_package_command(const char *command)
{
    struct terminal_session *shell = shell_session();
    if (!terminal_is_package_operation(command))
        return 0;
    if (package_command_running)
    {
        terminal_output_text_session(shell, "A package operation is already running.\n");
        return 1;
    }

    size_t i = 0;
    while (command[i] && i + 1u < sizeof(package_command))
    {
        package_command[i] = command[i];
        ++i;
    }
    package_command[i] = '\0';
    terminal_output_text_session(shell, "Starting package operation in the background.\n");
    package_command_running = 1;
    if (process_create_kernel(terminal_package_command_task, PROC_STACK_SIZE) < 0)
    {
        package_command_running = 0;
        terminal_output_text_session(shell, "Unable to start package operation.\n");
    }
    return 1;
}

static void terminal_sink_char(char value)
{
    session_output_char(shell_session(), value);
}

static void terminal_sink_clear(void)
{
    session_output_clear(shell_session());
}

static void terminal_save_history(void)
{
    struct terminal_session *shell = shell_session();
    if (shell->input_length == 0)
        return;
    if (history_count > 0)
    {
        size_t last = history_count - 1u;
        size_t i = 0;
        while (shell->input[i] && history[last][i] && shell->input[i] == history[last][i])
            ++i;
        if (shell->input[i] == '\0' && history[last][i] == '\0')
            return;
    }
    if (history_count == TERMINAL_HISTORY_CAPACITY)
    {
        for (size_t i = 1; i < TERMINAL_HISTORY_CAPACITY; ++i)
            for (size_t j = 0; j < TERMINAL_INPUT_CAPACITY; ++j)
                history[i - 1u][j] = history[i][j];
        --history_count;
    }
    for (size_t i = 0; i <= shell->input_length; ++i)
        history[history_count][i] = shell->input[i];
    ++history_count;
}

static void terminal_submit(void)
{
    struct terminal_session *shell = shell_session();
    char command[TERMINAL_INPUT_CAPACITY];
    size_t length = shell->input_length;
    if (length >= sizeof(command))
        length = sizeof(command) - 1u;
    for (size_t i = 0; i < length; ++i)
        command[i] = shell->input[i];
    command[length] = '\0';
    terminal_save_history();
    session_output_char(shell, '>');
    session_output_char(shell, ' ');
    for (size_t i = 0; i < length; ++i)
        session_output_char(shell, command[i]);
    session_output_char(shell, '\n');
    shell->input_length = 0;
    shell->input[0] = '\0';
    shell->history_position = -1;
    if (shell->window)
        gui_ui_request_redraw(shell->window);

    if (package_command_running)
    {
        terminal_output_text_session(shell, "A package operation is already running.\n");
        terminal_render_session(shell);
        return;
    }
    if (terminal_start_package_command(command))
    {
        terminal_render_session(shell);
        return;
    }

    /* Built-in "clear" command: wipe the terminal screen. */
    if (length == 5 && command[0] == 'c' && command[1] == 'l' &&
        command[2] == 'e' && command[3] == 'a' && command[4] == 'r')
    {
        session_output_clear(shell);
        return;
    }

    vga_set_text_sink(terminal_sink_char, terminal_sink_clear);
    shell_execute_line(command);
    vga_set_text_sink(NULL, NULL);
    if (shell->window && shell->window->id != 0)
        terminal_render_session(shell);
}

static void terminal_history_move(int direction)
{
    struct terminal_session *shell = shell_session();
    if (direction < 0)
    {
        if (history_count == 0 || shell->history_position + 1 >= (int)history_count)
            return;
        ++shell->history_position;
        const char *entry = history[history_count - 1u - (size_t)shell->history_position];
        size_t i = 0;
        while (entry[i] && i + 1u < sizeof(shell->input))
        {
            shell->input[i] = entry[i];
            ++i;
        }
        shell->input[i] = '\0';
        shell->input_length = i;
    }
    else
    {
        if (shell->history_position < 0)
            return;
        --shell->history_position;
        if (shell->history_position < 0)
        {
            shell->input_length = 0;
            shell->input[0] = '\0';
            return;
        }
        const char *entry = history[history_count - 1u - (size_t)shell->history_position];
        size_t i = 0;
        while (entry[i] && i + 1u < sizeof(shell->input))
        {
            shell->input[i] = entry[i];
            ++i;
        }
        shell->input[i] = '\0';
        shell->input_length = i;
    }
}

/* ---- window creation (shared by shell and PMD sessions) ---------------- */

static gui_window_t *terminal_create_window(pid_t owner_pid, const char *title,
                                            int cascade_steps)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    int width;
    int height;
    gui_window_t *window;
    if (!framebuffer)
        return NULL;
    width = framebuffer->width > 640u ? 640 : (int)framebuffer->width;
    height = framebuffer->height > 420u ? 420 : (int)framebuffer->height;
    if (width < 260 || height < 140)
        return NULL;
    window = gui_window_create(owner_pid,
                               ((int)framebuffer->width - width) / 2 + cascade_steps * 28,
                               ((int)framebuffer->height - height) / 2 + cascade_steps * 24,
                               (uint32_t)width, (uint32_t)height, NULL);
    if (!window)
        return NULL;
    window->min_width = 260;
    window->min_height = 140;
    gui_window_set_title(window, title);
    return window;
}

/* terminal_event is defined below terminal_create_window's user; the
 * handler pointer is patched in when a window is created. */
static void terminal_event(gui_window_t *window, const gui_event_t *event);

static gui_window_t *terminal_make_window(struct terminal_session *session,
                                          pid_t owner_pid, int cascade_steps)
{
    gui_window_t *window =
        terminal_create_window(owner_pid, session->title, cascade_steps);
    if (!window)
        return NULL;
    window->handler = terminal_event;
    session->window = window;
    session_output_clear(session);
    gui_window_show(window);
    gui_window_focus(window);
    return window;
}

int gui_terminal_open(void)
{
    struct terminal_session *shell = shell_session();
    if (shell->used && shell->window && shell->window->id != 0)
    {
        gui_window_restore(shell->window);
        gui_window_show(shell->window);
        gui_window_focus(shell->window);
        gui_ui_request_redraw(shell->window);
        return 0;
    }
    shell->used = 1;
    shell->is_shell = 1;
    shell->owner_pid = 0;
    shell->title[0] = '\0';
    {
        const char *title = "Terminal";
        size_t i = 0;
        while (title[i] && i + 1u < sizeof(shell->title))
        {
            shell->title[i] = title[i];
            ++i;
        }
        shell->title[i] = '\0';
    }
    shell->input_length = 0;
    shell->input[0] = '\0';
    shell->history_position = -1;
    shell->key_queue_head = 0;
    shell->key_queue_count = 0;
    if (!terminal_make_window(shell, process_current() ? process_current()->pid : 0, 0))
    {
        shell->used = 0;
        return -1;
    }
    terminal_render_session(shell);
    return 0;
}

/* ---- PMD app sessions ----------------------------------------------------
 * One window per PMD app: its tty output and key input are independent
 * of the shell terminal and of each other. */

int terminal_pmd_session_reserve(const char *title)
{
    for (size_t i = 1; i < TERMINAL_SESSION_COUNT; ++i)
    {
        struct terminal_session *session = &sessions[i];
        if (session->used)
            continue;
        session->used = 1;
        session->is_shell = 0;
        session->owner_pid = 0;
        session->window = NULL;
        session->input_length = 0;
        session->input[0] = '\0';
        session->history_position = -1;
        session->key_queue_head = 0;
        session->key_queue_count = 0;
        session_output_clear(session);
        {
            const char *name = title && title[0] ? title : "PMD app";
            size_t n = 0;
            while (name[n] && n + 1u < sizeof(session->title))
            {
                session->title[n] = name[n];
                ++n;
            }
            session->title[n] = '\0';
        }
        return (int)i;
    }
    return -1;
}

int terminal_pmd_session_attach(int index, pid_t pid)
{
    struct terminal_session *session;
    if (index < 1 || (size_t)index >= TERMINAL_SESSION_COUNT || pid <= 0)
        return -1;
    session = &sessions[index];
    if (!session->used || session->owner_pid != 0)
        return -1;
    session->owner_pid = pid;
    if (!terminal_make_window(session, pid, (int)index))
    {
        session->owner_pid = 0;
        session->used = 0;
        return -1;
    }
    terminal_render_session(session);
    return 0;
}

void terminal_pmd_session_cancel(int index)
{
    struct terminal_session *session;
    if (index < 1 || (size_t)index >= TERMINAL_SESSION_COUNT)
        return;
    session = &sessions[index];
    if (session->window && session->window->id != 0)
        gui_window_destroy(session->window);
    session->used = 0;
    session->owner_pid = 0;
    session->window = NULL;
}

int terminal_input_active(void)
{
    for (size_t i = 1; i < TERMINAL_SESSION_COUNT; ++i)
        if (sessions[i].used)
            return 1;
    return 0;
}

void terminal_input_release(pid_t pid)
{
    struct terminal_session *session = session_by_pid(pid);
    if (!session)
        return;
    /* The window itself is destroyed by gui_window_destroy_owner() in
     * process_exit right after this; just free the session slot. */
    session->used = 0;
    session->owner_pid = 0;
    session->window = NULL;
    session->key_queue_head = 0;
    session->key_queue_count = 0;
}

int terminal_input_read(pid_t pid, struct terminal_key_event *event)
{
    struct terminal_session *session = session_by_pid(pid);
    if (!session || !event)
        return -1;
    if (session->key_queue_count == 0)
        return 0;
    *event = session->key_queue[session->key_queue_head];
    session->key_queue_head =
        (session->key_queue_head + 1u) % TERMINAL_KEY_QUEUE_CAPACITY;
    --session->key_queue_count;
    return 1;
}

static void session_input_push(struct terminal_session *session,
                               const gui_event_t *event)
{
    size_t index;
    if (!session || !event)
        return;
    if (session->key_queue_count == TERMINAL_KEY_QUEUE_CAPACITY)
    {
        session->key_queue_head =
            (session->key_queue_head + 1u) % TERMINAL_KEY_QUEUE_CAPACITY;
        --session->key_queue_count;
    }
    index = (session->key_queue_head + session->key_queue_count) %
            TERMINAL_KEY_QUEUE_CAPACITY;
    session->key_queue[index].code = event->code;
    session->key_queue[index].ch = event->ch;
    ++session->key_queue_count;
}

/* ---- public tty output --------------------------------------------------- */

int terminal_write(const char *text, size_t length)
{
    struct terminal_session *session = session_for_current();
    if (!text || length == 0)
        return 0;
    for (size_t i = 0; i < length; ++i)
        session_output_char(session, text[i]);
    if (session->window && session->window->id != 0)
        terminal_render_session(session);
    return (int)length;
}

void terminal_clear(void)
{
    struct terminal_session *session = session_for_current();
    session_output_clear(session);
    if (session->window && session->window->id != 0)
        terminal_render_session(session);
}

size_t terminal_read(char *buffer, size_t length)
{
    struct terminal_session *shell = shell_session();
    size_t to_copy;
    if (!buffer || length == 0 || shell->input_length == 0)
        return 0;
    to_copy = shell->input_length < length ? shell->input_length : length;
    for (size_t i = 0; i < to_copy; ++i)
        buffer[i] = shell->input[i];
    shell->input_length -= to_copy;
    if (shell->input_length > 0)
    {
        for (size_t i = 0; i < shell->input_length; ++i)
            shell->input[i] = shell->input[i + to_copy];
    }
    shell->input[shell->input_length] = '\0';
    shell->history_position = -1;
    return to_copy;
}

/* ---- per-window events ----------------------------------------------------- */

static void terminal_event(gui_window_t *window, const gui_event_t *event)
{
    struct terminal_session *session = session_by_window(window);
    if (!window || !event || !session)
        return;
    if (event->type == GUI_EVENT_CLOSE)
    {
        /* Closing a PMD app's window only closes the window; the app
         * keeps running headless until it exits (same as before, when
         * apps shared the shell terminal window). The shell session
         * slot is freed so reopening Terminal starts fresh. */
        session->window = NULL;
        if (session->is_shell)
            session->used = 0;
        gui_window_destroy(window);
        return;
    }
    if (event->type == GUI_EVENT_RESIZE)
    {
        terminal_render_session(session);
        return;
    }
    if (event->type == GUI_EVENT_MOUSE_SCROLL)
    {
        if (event->y > 0)
            session->scroll_lines += (size_t)event->y;
        else if (event->y < 0)
        {
            size_t amount = (size_t)(-(int64_t)event->y);
            session->scroll_lines =
                amount > session->scroll_lines ? 0 : session->scroll_lines - amount;
        }
        terminal_render_session(session);
        return;
    }
    if (event->type != GUI_EVENT_KEY_DOWN)
        return;
    if (!session->is_shell)
    {
        session_input_push(session, event);
        return;
    }
    /* Interactive shell terminal below here. */
    if (event->code == GUI_KEY_PAGE_UP)
    {
        size_t page = window->height / TERMINAL_LINE_HEIGHT;
        if (page == 0)
            page = 1;
        session->scroll_lines += page;
    }
    else if (event->code == GUI_KEY_PAGE_DOWN)
    {
        size_t page = window->height / TERMINAL_LINE_HEIGHT;
        if (page == 0)
            page = 1;
        session->scroll_lines = page > session->scroll_lines
                                     ? 0
                                     : session->scroll_lines - page;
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
        if (session->input_length > 0)
            session->input[--session->input_length] = '\0';
        session->history_position = -1;
    }
    else if (event->ch >= 0x20u && event->ch <= 0x7Eu &&
             session->input_length + 1u < sizeof(session->input))
    {
        session->input[session->input_length++] = (char)event->ch;
        session->input[session->input_length] = '\0';
        session->history_position = -1;
    }
    else
    {
        return;
    }
    terminal_render_session(session);
}
