#include "sdk/proos.h"

#define EDITOR_CAPACITY 8191u
#define EDITOR_PATH_CAPACITY 128u
#define EDITOR_COMMAND_CAPACITY 128u
#define EDITOR_RENDER_CAPACITY 4096u
#define EDITOR_VISIBLE_ROWS 24u
#define EDITOR_VISIBLE_COLUMNS 64u

enum editor_mode
{
    EDITOR_NORMAL,
    EDITOR_INSERT,
    EDITOR_COMMAND,
    EDITOR_SEARCH
};

static char text[EDITOR_CAPACITY];
static char replacement[EDITOR_CAPACITY];
static char path[EDITOR_PATH_CAPACITY];
static char command[EDITOR_COMMAND_CAPACITY];
static char search_pattern[64];
static char render_buffer[EDITOR_RENDER_CAPACITY];
static uint32_t text_length;
static uint32_t cursor;
static uint32_t command_length;
static uint32_t search_length;
static enum editor_mode mode = EDITOR_INSERT;
static int dirty;
static int pending_delete;
static int pending_g;
static const char *status_message = "Ready";

static uint32_t string_length(const char *value)
{
    uint32_t length = 0;
    while (value[length])
        ++length;
    return length;
}

static int string_equals(const char *left, const char *right)
{
    uint32_t index = 0;
    while (left[index] && right[index] && left[index] == right[index])
        ++index;
    return left[index] == '\0' && right[index] == '\0';
}

static int editor_path_allowed(void)
{
    static const char *const roots[] = { "/Users/", "/Temp/" };
    for (uint32_t root = 0; root < sizeof(roots) / sizeof(roots[0]); ++root)
    {
        uint32_t length = string_length(roots[root]);
        uint32_t index = 0;
        while (index < length && path[index] == roots[root][index])
            ++index;
        if (index != length || path[index] == '\0')
            continue;

        const char *segment = path;
        for (const char *cursor = path; ; ++cursor)
        {
            if (*cursor == '/' || *cursor == '\0')
            {
                uint32_t segment_length = (uint32_t)(cursor - segment);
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

static void write_text(const char *value)
{
    (void)pmd_write(value, string_length(value));
}

static void buffer_insert(uint32_t position, char value)
{
    if (text_length + 1u >= EDITOR_CAPACITY)
    {
        status_message = "File limit reached";
        return;
    }
    if (position > text_length)
        return;
    for (uint32_t i = text_length; i > position; --i)
        text[i] = text[i - 1u];
    text[position] = value;
    ++text_length;
    ++cursor;
    dirty = 1;
    status_message = "Modified";
}

static uint32_t line_start(uint32_t position)
{
    if (position > text_length)
        position = text_length;
    while (position > 0 && text[position - 1u] != '\n')
        --position;
    return position;
}

static uint32_t line_end(uint32_t position)
{
    if (position > text_length)
        position = text_length;
    while (position < text_length && text[position] != '\n')
        ++position;
    return position;
}

static void move_vertical(int direction)
{
    uint32_t start = line_start(cursor);
    uint32_t column = cursor - start;
    uint32_t target_start;
    if (direction < 0)
    {
        if (start == 0)
            return;
        uint32_t previous_end = start - 1u;
        target_start = line_start(previous_end);
        uint32_t target_end = previous_end;
        uint32_t target_column = target_end - target_start;
        cursor = target_start + (column < target_column ? column : target_column);
    }
    else
    {
        uint32_t current_end = line_end(cursor);
        if (current_end >= text_length)
            return;
        target_start = current_end + 1u;
        uint32_t target_end = line_end(target_start);
        uint32_t target_column = target_end - target_start;
        cursor = target_start + (column < target_column ? column : target_column);
    }
}

static void move_word_forward(void)
{
    while (cursor < text_length && text[cursor] != ' ' && text[cursor] != '\n' &&
           text[cursor] != '\t')
        ++cursor;
    while (cursor < text_length &&
           (text[cursor] == ' ' || text[cursor] == '\n' || text[cursor] == '\t'))
        ++cursor;
}

static void move_word_backward(void)
{
    while (cursor > 0 &&
           (text[cursor - 1u] == ' ' || text[cursor - 1u] == '\n' ||
            text[cursor - 1u] == '\t'))
        --cursor;
    while (cursor > 0 && text[cursor - 1u] != ' ' && text[cursor - 1u] != '\n' &&
           text[cursor - 1u] != '\t')
        --cursor;
}

static void erase_current_line(void)
{
    uint32_t start = line_start(cursor);
    uint32_t end = line_end(cursor);
    if (end < text_length)
        ++end;
    if (end == start && text_length == 0)
        return;
    uint32_t removed = end - start;
    for (uint32_t i = start; i + removed < text_length; ++i)
        text[i] = text[i + removed];
    text_length -= removed;
    cursor = start < text_length ? start : text_length;
    dirty = 1;
    status_message = "Modified";
}

static void erase_character(void)
{
    if (cursor >= text_length)
        return;
    for (uint32_t i = cursor; i + 1u < text_length; ++i)
        text[i] = text[i + 1u];
    --text_length;
    dirty = 1;
    status_message = "Modified";
}

static void erase_before_cursor(void)
{
    if (cursor == 0)
        return;
    --cursor;
    erase_character();
}

static void append_render(char value, uint32_t *length)
{
    if (*length + 1u < EDITOR_RENDER_CAPACITY)
        render_buffer[(*length)++] = value;
}

static void append_unsigned(uint32_t value, uint32_t *length)
{
    char digits[10];
    uint32_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && count < sizeof(digits));
    while (count > 0)
        append_render(digits[--count], length);
}

static uint32_t current_line_start(void)
{
    uint32_t start = line_start(cursor);
    for (uint32_t rows = EDITOR_VISIBLE_ROWS / 2u; rows > 0 && start > 0; --rows)
        start = line_start(start - 1u);
    return start;
}

static void redraw(void)
{
    uint32_t out = 0;
    uint32_t row_start = current_line_start();
    uint32_t row = 0;
    uint32_t line_number = 1;
    for (uint32_t i = 0; i < row_start; ++i)
        if (text[i] == '\n')
            ++line_number;

    const char *mode_name = mode == EDITOR_INSERT ? "INSERT" :
                            mode == EDITOR_COMMAND ? "COMMAND" :
                            mode == EDITOR_SEARCH ? "SEARCH" : "NORMAL";
    const char *header = "proOS Editor | ";
    for (uint32_t i = 0; header[i]; ++i)
        append_render(header[i], &out);
    for (uint32_t i = 0; mode_name[i]; ++i)
        append_render(mode_name[i], &out);
    append_render('\n', &out);

    while (row_start <= text_length && row < EDITOR_VISIBLE_ROWS)
    {
        uint32_t row_end = line_end(row_start);
        int cursor_on_row = cursor >= row_start && cursor <= row_end;
        append_render(cursor_on_row ? '>' : ' ', &out);
        append_unsigned(line_number, &out);
        append_render(' ', &out);

        uint32_t column_start = 0;
        if (cursor_on_row && cursor - row_start > EDITOR_VISIBLE_COLUMNS - 2u)
            column_start = cursor - row_start - (EDITOR_VISIBLE_COLUMNS - 2u);
        uint32_t column_end = row_end - row_start;
        if (column_end > column_start + EDITOR_VISIBLE_COLUMNS)
            column_end = column_start + EDITOR_VISIBLE_COLUMNS;
        for (uint32_t column = column_start; column <= column_end; ++column)
        {
            if (cursor_on_row && cursor - row_start == column)
                append_render('|', &out);
            if (column < column_end)
                append_render(text[row_start + column], &out);
        }
        append_render('\n', &out);
        ++row;
        if (row_end >= text_length)
            break;
        row_start = row_end + 1u;
        ++line_number;
    }

    append_render('\n', &out);
    for (uint32_t i = 0; path[i]; ++i)
        append_render(path[i], &out);
    append_render(dirty ? '*' : ' ', &out);
    append_render(' ', &out);
    for (uint32_t i = 0; status_message[i]; ++i)
        append_render(status_message[i], &out);
    append_render('\n', &out);
    for (const char *help = "F1 Mode  F2 Save  F10 Quit  i Insert"; *help; ++help)
        append_render(*help, &out);
    append_render('\n', &out);
    if (mode == EDITOR_COMMAND || mode == EDITOR_SEARCH)
    {
        append_render(mode == EDITOR_COMMAND ? ':' : '/', &out);
        for (uint32_t i = 0; i < command_length; ++i)
            append_render(command[i], &out);
        append_render('\n', &out);
    }
    render_buffer[out] = '\0';
    pmd_tty_clear();
    (void)pmd_write(render_buffer, out);
}

static void save_file(void)
{
    int32_t result = pmd_file_write(path, text, text_length);
    if (result < 0 || (uint32_t)result != text_length)
        status_message = "Write failed";
    else
    {
        dirty = 0;
        status_message = "Written";
    }
}

static void find_next(void)
{
    if (search_length == 0 || search_length > text_length)
    {
        status_message = "Pattern not found";
        return;
    }
    uint32_t start = cursor < text_length ? cursor + 1u : 0u;
    for (uint32_t pass = 0; pass < 2; ++pass)
    {
        uint32_t end = pass == 0 ? text_length : start;
        uint32_t begin = pass == 0 ? start : 0u;
        for (uint32_t i = begin; i + search_length <= end; ++i)
        {
            uint32_t j = 0;
            while (j < search_length && text[i + j] == search_pattern[j])
                ++j;
            if (j == search_length)
            {
                cursor = i;
                status_message = "Match";
                return;
            }
        }
    }
    status_message = "Pattern not found";
}

static int replace_all(const char *old_text, uint32_t old_length,
                       const char *new_text, uint32_t new_length)
{
    if (old_length == 0)
        return -1;
    uint32_t source = 0;
    uint32_t output = 0;
    uint32_t replacements = 0;
    while (source < text_length)
    {
        uint32_t matched = 0;
        if (source + old_length <= text_length)
        {
            while (matched < old_length &&
                   text[source + matched] == old_text[matched])
                ++matched;
        }
        if (matched == old_length)
        {
            if (output + new_length >= EDITOR_CAPACITY)
                return -1;
            for (uint32_t i = 0; i < new_length; ++i)
                replacement[output++] = new_text[i];
            source += old_length;
            ++replacements;
        }
        else
        {
            if (output + 1u >= EDITOR_CAPACITY)
                return -1;
            replacement[output++] = text[source++];
        }
    }
    if (replacements == 0)
        return 0;
    for (uint32_t i = 0; i < output; ++i)
        text[i] = replacement[i];
    text_length = output;
    if (cursor > text_length)
        cursor = text_length;
    dirty = 1;
    return (int)replacements;
}

static void execute_command(void)
{
    if (string_equals(command, "w"))
        save_file();
    else if (string_equals(command, "q"))
    {
        if (dirty)
            status_message = "Unsaved changes; use :q!";
        else
            pmd_exit(0);
    }
    else if (string_equals(command, "q!"))
        pmd_exit(0);
    else if (string_equals(command, "wq"))
    {
        save_file();
        if (!dirty)
            pmd_exit(0);
    }
    else if (string_equals(command, "help"))
        status_message = "F1 mode | F2 save | F10 quit | :q! discard";
    else if (command[0] == 's' && command[1] == '/')
    {
        char old_text[48];
        char new_text[48];
        uint32_t old_length = 0;
        uint32_t new_length = 0;
        uint32_t index = 2;
        while (command[index] && command[index] != '/' &&
               old_length + 1u < sizeof(old_text))
            old_text[old_length++] = command[index++];
        if (command[index++] != '/')
        {
            status_message = "Use :s/old/new/g";
            return;
        }
        while (command[index] && command[index] != '/' &&
               new_length + 1u < sizeof(new_text))
            new_text[new_length++] = command[index++];
        if (command[index] != '/' || old_length == 0)
        {
            status_message = "Use :s/old/new/g";
            return;
        }
        int result = replace_all(old_text, old_length, new_text, new_length);
        status_message = result < 0 ? "Replacement exceeds file limit" :
                         result == 0 ? "Pattern not found" : "Replaced";
    }
    else
        status_message = "Unknown command";
    mode = EDITOR_NORMAL;
    command_length = 0;
    command[0] = '\0';
}

static void submit_search(void)
{
    search_length = command_length;
    if (search_length >= sizeof(search_pattern))
        search_length = sizeof(search_pattern) - 1u;
    for (uint32_t i = 0; i < search_length; ++i)
        search_pattern[i] = command[i];
    search_pattern[search_length] = '\0';
    command_length = 0;
    command[0] = '\0';
    mode = EDITOR_NORMAL;
    find_next();
}

static void handle_normal_key(const struct pmd_key_event *event)
{
    char ch = (char)event->ch;
    if (pending_delete)
    {
        pending_delete = 0;
        if (ch == 'd')
        {
            erase_current_line();
            status_message = "Line deleted";
            return;
        }
    }
    if (pending_g)
    {
        pending_g = 0;
        if (ch == 'g')
        {
            cursor = 0;
            return;
        }
    }
    if (event->code == PMD_KEY_ESCAPE || ch == 27)
        return;
    if (event->code == PMD_KEY_ARROW_LEFT || ch == 'h')
    {
        if (cursor > 0)
            --cursor;
    }
    else if (event->code == PMD_KEY_ARROW_RIGHT || ch == 'l')
    {
        if (cursor < text_length)
            ++cursor;
    }
    else if (event->code == PMD_KEY_ARROW_UP || ch == 'k')
        move_vertical(-1);
    else if (event->code == PMD_KEY_ARROW_DOWN || ch == 'j')
        move_vertical(1);
    else if (event->code == PMD_KEY_HOME)
        cursor = line_start(cursor);
    else if (event->code == PMD_KEY_END)
        cursor = line_end(cursor);
    else if (event->code == PMD_KEY_PAGE_UP)
    {
        for (uint32_t row = 0; row < EDITOR_VISIBLE_ROWS - 1u; ++row)
            move_vertical(-1);
    }
    else if (event->code == PMD_KEY_PAGE_DOWN)
    {
        for (uint32_t row = 0; row < EDITOR_VISIBLE_ROWS - 1u; ++row)
            move_vertical(1);
    }
    else if (ch == 'i')
        mode = EDITOR_INSERT;
    else if (ch == 'a')
    {
        if (cursor < text_length)
            ++cursor;
        mode = EDITOR_INSERT;
    }
    else if (ch == 'o' || ch == 'O')
    {
        uint32_t position = ch == 'o' ? line_end(cursor) : line_start(cursor);
        if (ch == 'o' && position < text_length)
            ++position;
        cursor = position;
        buffer_insert(position, '\n');
        mode = EDITOR_INSERT;
    }
    else if (ch == 'x')
        erase_character();
    else if (ch == 'd')
        pending_delete = 1;
    else if (ch == 'g')
        pending_g = 1;
    else if (ch == 'G')
        cursor = text_length;
    else if (ch == '0')
        cursor = line_start(cursor);
    else if (ch == '$')
        cursor = line_end(cursor);
    else if (ch == 'w')
        move_word_forward();
    else if (ch == 'b')
        move_word_backward();
    else if (ch == 'n')
        find_next();
    else if (ch == ':')
    {
        mode = EDITOR_COMMAND;
        command_length = 0;
        command[0] = '\0';
    }
    else if (ch == '/')
    {
        mode = EDITOR_SEARCH;
        command_length = 0;
        command[0] = '\0';
    }
}

static void handle_key(const struct pmd_key_event *event)
{
    char ch = (char)event->ch;
    if (event->code == PMD_KEY_F1)
    {
        pending_delete = 0;
        pending_g = 0;
        if (mode == EDITOR_INSERT)
        {
            mode = EDITOR_NORMAL;
            status_message = "NORMAL";
        }
        else
        {
            mode = EDITOR_INSERT;
            command_length = 0;
            command[0] = '\0';
            status_message = "INSERT";
        }
        return;
    }
    if (event->code == PMD_KEY_F2)
    {
        pending_delete = 0;
        pending_g = 0;
        if (mode == EDITOR_COMMAND || mode == EDITOR_SEARCH)
        {
            mode = EDITOR_NORMAL;
            command_length = 0;
            command[0] = '\0';
        }
        save_file();
        return;
    }
    if (event->code == PMD_KEY_F10)
    {
        if (dirty)
            status_message = "Unsaved; F2 save or F1 then :q!";
        else
            pmd_exit(0);
        return;
    }
    if (mode == EDITOR_NORMAL)
    {
        handle_normal_key(event);
        return;
    }
    if (mode == EDITOR_INSERT)
    {
        if (event->code == PMD_KEY_ESCAPE || ch == 27)
        {
            mode = EDITOR_NORMAL;
            status_message = "NORMAL";
        }
        else if (event->code == PMD_KEY_ARROW_LEFT)
        {
            if (cursor > 0)
                --cursor;
        }
        else if (event->code == PMD_KEY_ARROW_RIGHT)
        {
            if (cursor < text_length)
                ++cursor;
        }
        else if (event->code == PMD_KEY_ARROW_UP)
            move_vertical(-1);
        else if (event->code == PMD_KEY_ARROW_DOWN)
            move_vertical(1);
        else if (event->code == PMD_KEY_HOME)
            cursor = line_start(cursor);
        else if (event->code == PMD_KEY_END)
            cursor = line_end(cursor);
        else if (event->code == PMD_KEY_PAGE_UP)
        {
            for (uint32_t row = 0; row < EDITOR_VISIBLE_ROWS - 1u; ++row)
                move_vertical(-1);
        }
        else if (event->code == PMD_KEY_PAGE_DOWN)
        {
            for (uint32_t row = 0; row < EDITOR_VISIBLE_ROWS - 1u; ++row)
                move_vertical(1);
        }
        else if (event->code == PMD_KEY_DELETE)
            erase_character();
        else if (ch == '\b' || ch == 0x7F)
            erase_before_cursor();
        else if (ch == '\r' || ch == '\n')
            buffer_insert(cursor, '\n');
        else if (ch == '\t')
        {
            for (uint32_t spaces = 0; spaces < 4u; ++spaces)
                buffer_insert(cursor, ' ');
        }
        else if (ch >= 0x20 && ch <= 0x7E)
            buffer_insert(cursor, ch);
        return;
    }
    if (event->code == PMD_KEY_ESCAPE || ch == 27)
    {
        mode = EDITOR_NORMAL;
        command_length = 0;
        command[0] = '\0';
    }
    else if (ch == '\r' || ch == '\n')
    {
        if (mode == EDITOR_COMMAND)
            execute_command();
        else
            submit_search();
    }
    else if (ch == '\b' || ch == 0x7F)
    {
        if (command_length > 0)
            command[--command_length] = '\0';
    }
    else if (ch >= 0x20 && ch <= 0x7E &&
             command_length + 1u < EDITOR_COMMAND_CAPACITY)
    {
        command[command_length++] = ch;
        command[command_length] = '\0';
    }
}

static int read_path(void)
{
    uint32_t length = 0;
    struct pmd_key_event event;
    write_text("proOS Editor\n");
    write_text("Open or create a file under /Users or /Temp: ");
    for (;;)
    {
        if (pmd_tty_read_wait(&event) < 0)
            return -1;
        char ch = (char)event.ch;
        if (ch == '\r' || ch == '\n')
        {
            path[length] = '\0';
            write_text("\n");
            if (length == 0)
            {
                write_text("A file path is required.\nFile path: ");
                continue;
            }
            if (!editor_path_allowed())
            {
                write_text("Use a path under /Users/ or /Temp/.\nFile path: ");
                length = 0;
                path[0] = '\0';
                continue;
            }
            return 0;
        }
        if (ch == '\b' || ch == 0x7F)
        {
            if (length > 0)
            {
                path[--length] = '\0';
                write_text("\b");
            }
        }
        else if (ch >= 0x20 && ch <= 0x7E &&
                 length + 1u < EDITOR_PATH_CAPACITY)
        {
            path[length++] = ch;
            path[length] = '\0';
            (void)pmd_write(&ch, 1);
        }
    }
}

int main(void)
{
    struct pmd_key_event event;
    if (read_path() < 0)
    {
        write_text("Editor requires a file path.\n");
        pmd_exit(1);
    }

    int32_t length = pmd_file_read(path, text, EDITOR_CAPACITY);
    if (length == -2)
    {
        write_text("File exceeds the editor's 8191-byte limit.\n");
        pmd_exit(1);
    }
    if (length >= 0)
        text_length = (uint32_t)length;
    else
    {
        text_length = 0;
        status_message = "New file";
    }
    cursor = 0;
    redraw();

    for (;;)
    {
        if (pmd_tty_read_wait(&event) < 0)
        {
            write_text("Editor input is unavailable.\n");
            pmd_exit(1);
        }
        handle_key(&event);
        redraw();
    }
}
