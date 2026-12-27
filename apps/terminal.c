#include "sdk/proos.h"

#define TERMINAL_LINE_CAPACITY 128u

static char command_line[TERMINAL_LINE_CAPACITY];

static uint32_t text_length(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

static int text_equals(const char *left, const char *right)
{
    uint32_t index = 0;
    while (left[index] && right[index] && left[index] == right[index])
        ++index;
    return left[index] == '\0' && right[index] == '\0';
}

static int text_starts_with(const char *text, const char *prefix)
{
    uint32_t index = 0;
    while (prefix[index])
    {
        if (text[index] != prefix[index])
            return 0;
        ++index;
    }
    return 1;
}

static void write_text(const char *text)
{
    (void)pmd_write(text, text_length(text));
}

static void print_header(void)
{
    write_text("proOS Terminal 0.1\n");
    write_text("Type 'help' for commands.\n");
}

static void execute_command(char *line)
{
    if (text_equals(line, ""))
        return;
    if (text_equals(line, "help"))
    {
        write_text("help, clear, exit\n");
        write_text("pkg list | pkg install <bundle> | pkg update <bundle>\n");
        write_text("Bundles: HELLO.PMD, EDITOR.PMD, TERMINAL.PMD, FILES.PMD, BROWSER.PMD\n");
        return;
    }
    if (text_equals(line, "clear"))
    {
        pmd_tty_clear();
        print_header();
        return;
    }
    if (text_equals(line, "exit"))
    {
        write_text("Terminal closed.\n");
        pmd_exit(0);
    }
    if (text_equals(line, "pkg list"))
    {
        (void)pmd_package_list(0);
        return;
    }
    if (text_starts_with(line, "pkg install "))
    {
        const char *path = line + 12;
        if (*path)
            (void)pmd_package_install(path);
        else
            write_text("Usage: pkg install <bundle-path>\n");
        return;
    }
    if (text_starts_with(line, "pkg update "))
    {
        const char *path = line + 11;
        if (*path)
            (void)pmd_package_update(path);
        else
            write_text("Usage: pkg update <bundle-path>\n");
        return;
    }
    write_text("Unknown command. Type 'help'.\n");
}

int main(void)
{
    uint32_t length = 0;
    struct pmd_key_event event;

    pmd_tty_clear();
    print_header();
    write_text("> ");
    for (;;)
    {
        if (pmd_tty_read_wait(&event) < 0)
        {
            write_text("\nTerminal input is unavailable.\n");
            pmd_exit(1);
        }

        char ch = (char)event.ch;
        if (ch == '\r' || ch == '\n')
        {
            command_line[length] = '\0';
            write_text("\n");
            execute_command(command_line);
            length = 0;
            command_line[0] = '\0';
            write_text("> ");
        }
        else if (ch == '\b' || ch == 0x7F)
        {
            if (length > 0)
            {
                --length;
                command_line[length] = '\0';
                write_text("\b");
            }
        }
        else if (ch >= 0x20 && ch <= 0x7E &&
                 length + 1u < TERMINAL_LINE_CAPACITY)
        {
            command_line[length++] = ch;
            command_line[length] = '\0';
            (void)pmd_write(&ch, 1);
        }
    }
}
