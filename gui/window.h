#ifndef GUI_WINDOW_H
#define GUI_WINDOW_H

#include "graphics.h"
#include "proc.h"

#define GUI_MAX_WINDOWS 16
#define GUI_WINDOW_TITLE_HEIGHT 30

typedef enum
{
    GUI_EVENT_NONE = 0,
    GUI_EVENT_MOUSE_MOVE,
    GUI_EVENT_MOUSE_BUTTON_DOWN,
    GUI_EVENT_MOUSE_BUTTON_UP,
    GUI_EVENT_MOUSE_SCROLL,
    GUI_EVENT_KEY_DOWN,
    GUI_EVENT_KEY_UP,
    GUI_EVENT_CLOSE,
    GUI_EVENT_RESIZE
} gui_event_type_t;

typedef struct
{
    gui_event_type_t type;
    int32_t x;
    int32_t y;
    uint32_t code;
    uint32_t buttons;
    uint32_t flags;
    uint32_t ch;
} gui_event_t;

struct gui_window;
typedef void (*gui_event_handler_t)(struct gui_window *window, const gui_event_t *event);

typedef struct gui_window
{
    uint32_t id;
    pid_t owner_pid;
    int x;
    int y;
    uint32_t width;
    uint32_t height;
    uint32_t min_width;
    uint32_t min_height;
    uint32_t z_order;
    uint8_t visible;
    uint8_t focused;
    uint8_t minimized;
    /* Maximized windows fill the work area (below the menu bar, above the
     * dock strip) and cannot be dragged or resized until restored. The
     * prev_* rect is where the window was before maximizing. */
    uint8_t maximized;
    int prev_x;
    int prev_y;
    uint32_t prev_width;
    uint32_t prev_height;
    uint8_t opacity;
    const char *title;
    gfx_surface_t *surface;
    gui_event_handler_t handler;
} gui_window_t;

void gui_window_system_init(void);
gui_window_t *gui_window_create(pid_t owner_pid, int x, int y, uint32_t width, uint32_t height, gui_event_handler_t handler);
void gui_window_destroy(gui_window_t *window);
void gui_window_show(gui_window_t *window);
void gui_window_hide(gui_window_t *window);
void gui_window_move(gui_window_t *window, int x, int y);
void gui_window_resize(gui_window_t *window, uint32_t width, uint32_t height);
void gui_window_set_title(gui_window_t *window, const char *title);
void gui_window_set_opacity(gui_window_t *window, uint8_t opacity);
void gui_window_focus(gui_window_t *window);
/* Window snap targets for gui_window_snap(). */
#define GUI_WINDOW_SNAP_NONE 0
#define GUI_WINDOW_SNAP_LEFT 1
#define GUI_WINDOW_SNAP_RIGHT 2
#define GUI_WINDOW_SNAP_MAXIMIZE 3

/* Window management: maximize/restore, snapping, z-order, arranging. */
void gui_window_toggle_maximize(gui_window_t *window);
void gui_window_snap(gui_window_t *window, int snap);
void gui_window_raise(gui_window_t *window);
void gui_window_lower(gui_window_t *window);
void gui_window_arrange_cascade(void);
void gui_window_arrange_tile_side_by_side(void);
void gui_window_arrange_tile_top_bottom(void);
gui_window_t *gui_window_focused(void);
void gui_window_minimize(gui_window_t *window);
void gui_window_restore(gui_window_t *window);
void gui_window_dispatch(gui_window_t *window, const gui_event_t *event);
void gui_window_destroy_owner(pid_t owner_pid);
size_t gui_window_snapshot(gui_window_t **out, size_t max_windows);
size_t gui_window_count(void);
/* Cycle focus to the next visible window (Alt-Tab style). Returns 1 if a
 * window was focused. */
int gui_window_focus_next(void);

#endif
