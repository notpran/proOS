#ifndef GUI_TERMINAL_H
#define GUI_TERMINAL_H

#include <stddef.h>
#include <stdint.h>
#include "../kernel/proc.h"

struct terminal_key_event
{
    uint32_t code;
    uint32_t ch;
};

int gui_terminal_open(void);
void gui_terminal_refresh(void);

/* Write text to the terminal display (TTY output). Returns bytes written. */
int terminal_write(const char *text, size_t length);

int terminal_input_claim(pid_t pid);
void terminal_input_release(pid_t pid);
int terminal_input_active(void);
int terminal_input_read(pid_t pid, struct terminal_key_event *event);

/* Read pending line input from the built-in shell terminal. */
size_t terminal_read(char *buffer, size_t length);

/* Clear the terminal screen and output buffer. */
void terminal_clear(void);

#endif
