#ifndef VGA_H
#define VGA_H

#include <stdint.h>
#include <stddef.h>

typedef void (*vga_text_write_callback_t)(char value);
typedef void (*vga_text_clear_callback_t)(void);

void vga_init(void);
void vga_clear(void);
void vga_set_color(uint8_t fg, uint8_t bg);
void vga_set_text_sink(vga_text_write_callback_t write_callback,
                       vga_text_clear_callback_t clear_callback);
void vga_write_char(char c);
void vga_write(const char *str);
void vga_write_line(const char *str);
void vga_backspace(void);

#endif
