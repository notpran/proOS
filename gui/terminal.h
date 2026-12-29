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

/* The interactive shell terminal window (session 0). */
int gui_terminal_open(void);
/* Run one shell command in the interactive shell terminal and show its
 * output there (used by menu actions such as "About proOS"). */
int gui_terminal_execute(const char *command);
void gui_terminal_refresh(void);

/* Write text to the calling process's terminal: a PMD app writes to its
 * own window, everything else to the shell terminal. */
int terminal_write(const char *text, size_t length);

/* PMD app sessions: each PMD app gets its own terminal window (stacked
 * with the shell terminal and other apps), reserved before its thread
 * is created and attached once its pid is known. */
int terminal_pmd_session_reserve(const char *title);
int terminal_pmd_session_attach(int session_index, pid_t pid);
void terminal_pmd_session_cancel(int session_index);
void terminal_input_release(pid_t pid);
int terminal_input_active(void);
int terminal_input_read(pid_t pid, struct terminal_key_event *event);

/* Read pending line input from the built-in shell terminal. */
size_t terminal_read(char *buffer, size_t length);

/* Clear the calling process's terminal screen and output buffer. */
void terminal_clear(void);

#endif
