#ifndef GUI_UI_H
#define GUI_UI_H

#include "graphics.h"
#include "window.h"

typedef struct
{
    gfx_surface_t *surface;
    int clip_x;
    int clip_y;
    int clip_width;
    int clip_height;
    uint32_t foreground;
    uint32_t background;
    int character_spacing;
    int line_spacing;
} gui_ui_t;

void gui_ui_init(gui_ui_t *ui, gfx_surface_t *surface);
void gui_ui_set_colors(gui_ui_t *ui, uint32_t foreground, uint32_t background);
void gui_ui_set_spacing(gui_ui_t *ui, int character_spacing, int line_spacing);
void gui_ui_set_clip(gui_ui_t *ui, int x, int y, int width, int height);
void gui_ui_fill_rect(gui_ui_t *ui, int x, int y, int width, int height, uint32_t color);
void gui_ui_draw_rect(gui_ui_t *ui, int x, int y, int width, int height, uint32_t color);
void gui_ui_draw_line(gui_ui_t *ui, int x0, int y0, int x1, int y1, uint32_t color);
void gui_ui_draw_text(gui_ui_t *ui, int x, int y, const char *text,
                      int max_width, int max_height, int wrap);
void gui_ui_draw_bitmap_1bpp(gui_ui_t *ui, int x, int y, uint32_t width, uint32_t height,
                            const uint8_t *bitmap, uint32_t foreground, uint32_t background,
                            int transparent_background);
void gui_ui_draw_button(gui_ui_t *ui, int x, int y, int width, int height,
                        const char *label, int pressed);
void gui_ui_request_redraw(gui_window_t *window);

#endif
