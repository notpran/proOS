#ifndef GUI_TERMINAL_H
#define GUI_TERMINAL_H

#include <stddef.h>

int gui_terminal_open(void);

/* Write text to the terminal display (TTY output). Returns bytes written. */
int terminal_write(const char *text, size_t length);

/* Read pending input from the terminal (TTY input). Returns bytes read. */
size_t terminal_read(char *buffer, size_t length);

/* Clear the terminal screen and output buffer. */
void terminal_clear(void);

#endif
