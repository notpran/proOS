#include "window.h"

#include "compositor.h"
#include "shell.h" /* GUI_SHELL_MENU_HEIGHT / GUI_SHELL_DOCK_HEIGHT */
#include "memory.h"

static gui_window_t windows[GUI_MAX_WINDOWS];
static uint32_t next_window_id = 1;
static uint32_t next_z_order;

#define WINDOW_MIN_VISIBLE_WIDTH 32
#define WINDOW_MIN_VISIBLE_HEIGHT 24

static void focus_top_window(void)
{
    gui_window_t *top = NULL;
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
    {
        windows[i].focused = 0;
        if (windows[i].id == 0 || !windows[i].visible || windows[i].minimized)
            continue;
        if (!top || windows[i].z_order > top->z_order)
            top = &windows[i];
    }
    if (top)
        top->focused = 1;
}

static void constrain_position(gui_window_t *window, int *x, int *y)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    int64_t min_x;
    int64_t max_x;
    int64_t min_y;
    int64_t max_y;
    if (!window || !x || !y || !framebuffer || framebuffer->width == 0 || framebuffer->height == 0)
        return;

    min_x = -(int64_t)window->width + WINDOW_MIN_VISIBLE_WIDTH;
    max_x = (int64_t)framebuffer->width - WINDOW_MIN_VISIBLE_WIDTH;
    min_y = -(int64_t)window->height + WINDOW_MIN_VISIBLE_HEIGHT;
    max_y = (int64_t)framebuffer->height - WINDOW_MIN_VISIBLE_HEIGHT;
    if (*x < min_x)
        *x = (int)min_x;
    else if (*x > max_x)
        *x = (int)max_x;
    if (*y < min_y)
        *y = (int)min_y;
    else if (*y > max_y)
        *y = (int)max_y;
}

static void constrain_size(uint32_t *width, uint32_t *height, uint32_t min_width, uint32_t min_height)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    if (!width || !height)
        return;
    if (*width < min_width)
        *width = min_width;
    if (*height < min_height)
        *height = min_height;
    if (!framebuffer)
        return;
    if (framebuffer->width >= min_width && *width > framebuffer->width)
        *width = framebuffer->width;
    if (framebuffer->height >= min_height && *height > framebuffer->height)
        *height = framebuffer->height;
}

void gui_window_system_init(void)
{
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
    {
        if (windows[i].id != 0)
            gfx_surface_destroy(windows[i].surface);
        windows[i].id = 0;
        windows[i].surface = NULL;
        windows[i].title = NULL;
        windows[i].focused = 0;
    }
    next_window_id = 1;
    next_z_order = 0;
}

gui_window_t *gui_window_create(pid_t owner_pid, int x, int y, uint32_t width, uint32_t height, gui_event_handler_t handler)
{
    if (width == 0 || height == 0 || width > 0x3FFFFFFFu || height > 0x3FFFFFFFu)
        return NULL;
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
    {
        if (windows[i].id != 0)
            continue;
        gfx_surface_t *surface = gfx_surface_create(width, height);
        if (!surface)
            return NULL;
        windows[i].id = next_window_id++;
        windows[i].owner_pid = owner_pid;
        windows[i].x = x;
        windows[i].y = y;
        windows[i].width = width;
        windows[i].height = height;
        windows[i].min_width = 64;
        windows[i].min_height = 48;
        windows[i].z_order = ++next_z_order;
        windows[i].visible = 0;
        windows[i].focused = 0;
        windows[i].minimized = 0;
        windows[i].maximized = 0;
        windows[i].prev_x = x;
        windows[i].prev_y = y;
        windows[i].prev_width = width;
        windows[i].prev_height = height;
        windows[i].opacity = 255;
        windows[i].title = "Window";
        windows[i].surface = surface;
        windows[i].handler = handler;
        constrain_position(&windows[i], &windows[i].x, &windows[i].y);
        return &windows[i];
    }
    return NULL;
}

void gui_window_destroy(gui_window_t *window)
{
    if (!window || window->id == 0)
        return;
    gfx_surface_destroy(window->surface);
    window->surface = NULL;
    if (window->focused)
        window->focused = 0;
    window->visible = 0;
    window->minimized = 0;
    window->maximized = 0;
    window->handler = NULL;
    window->title = NULL;
    window->focused = 0;
    window->id = 0;
    focus_top_window();
    gui_compositor_request_redraw();
}

void gui_window_show(gui_window_t *window)
{
    if (window && window->id != 0)
    {
        window->visible = 1;
        gui_compositor_request_redraw();
    }
}

void gui_window_hide(gui_window_t *window)
{
    if (window && window->id != 0)
    {
        window->visible = 0;
        if (window->focused)
            focus_top_window();
        gui_compositor_request_redraw();
    }
}

void gui_window_move(gui_window_t *window, int x, int y)
{
    if (window && window->id != 0)
    {
        constrain_position(window, &x, &y);
        window->x = x;
        window->y = y;
        gui_compositor_request_redraw();
    }
}

void gui_window_resize(gui_window_t *window, uint32_t width, uint32_t height)
{
    if (!window || window->id == 0 || width > 0x3FFFFFFFu || height > 0x3FFFFFFFu)
        return;
    constrain_size(&width, &height, window->min_width, window->min_height);
    if (width == window->width && height == window->height)
        return;
    gfx_surface_t *surface = gfx_surface_create(width, height);
    if (!surface)
        return;
    gfx_blit(surface, window->surface, 0, 0);
    gfx_surface_destroy(window->surface);
    window->surface = surface;
    window->width = width;
    window->height = height;
    gui_compositor_request_redraw();
    gui_window_dispatch(window, &(gui_event_t){ GUI_EVENT_RESIZE, 0, 0, 0, 0, 0, 0 });
}

void gui_window_set_title(gui_window_t *window, const char *title)
{
    if (!window || window->id == 0)
        return;
    window->title = title ? title : "Window";
    gui_compositor_request_redraw();
}

void gui_window_set_opacity(gui_window_t *window, uint8_t opacity)
{
    if (!window || window->id == 0)
        return;
    window->opacity = opacity;
    gui_compositor_request_redraw();
}

void gui_window_focus(gui_window_t *window)
{
    if (!window || window->id == 0 || !window->visible || window->minimized)
        return;
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
        windows[i].focused = 0;
    window->focused = 1;
    window->z_order = ++next_z_order;
    gui_compositor_request_redraw();
}

void gui_window_minimize(gui_window_t *window)
{
    if (window && window->id != 0)
    {
        window->minimized = 1;
        if (window->focused)
            focus_top_window();
        gui_compositor_request_redraw();
    }
}

void gui_window_restore(gui_window_t *window)
{
    if (window && window->id != 0)
    {
        window->minimized = 0;
        if (window->visible)
            gui_window_focus(window);
        gui_compositor_request_redraw();
    }
}

/* ---- window management ---------------------------------------------------
 * Work area = screen below the menu bar and above the dock strip:
 * windows arranged or maximized by the functions below stay inside it,
 * so the dock and clock always remain visible/reachable. */

static void work_area(int *x, int *y, uint32_t *width, uint32_t *height)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    *x = 0;
    *y = GUI_SHELL_MENU_HEIGHT;
    *width = framebuffer ? framebuffer->width : 800u;
    *height = framebuffer ? framebuffer->height : 600u;
    if (*height > (uint32_t)(GUI_SHELL_MENU_HEIGHT + GUI_SHELL_DOCK_HEIGHT))
        *height -= (uint32_t)(GUI_SHELL_MENU_HEIGHT + GUI_SHELL_DOCK_HEIGHT);
    else if (*height > (uint32_t)GUI_SHELL_MENU_HEIGHT)
        *height -= (uint32_t)GUI_SHELL_MENU_HEIGHT;
    else
        *height = 1u;
}

/* All live windows sorted back-to-front (lowest z first). Returns count. */
static size_t collect_by_z(gui_window_t **out, size_t max_windows, int visible_only)
{
    size_t count = 0;
    for (size_t i = 0; i < GUI_MAX_WINDOWS && count < max_windows; ++i)
    {
        if (windows[i].id == 0)
            continue;
        if (visible_only && (!windows[i].visible || windows[i].minimized))
            continue;
        size_t pos = count++;
        while (pos > 0 && out[pos - 1u]->z_order > windows[i].z_order)
        {
            out[pos] = out[pos - 1u];
            --pos;
        }
        out[pos] = &windows[i];
    }
    return count;
}

/* Rewrite z_orders 1..n in the given back-to-front order. */
static void apply_z_order(gui_window_t **ordered, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        ordered[i]->z_order = (uint32_t)i + 1u;
    next_z_order = (uint32_t)count;
    gui_compositor_request_redraw();
}

gui_window_t *gui_window_focused(void)
{
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
        if (windows[i].id != 0 && windows[i].focused)
            return &windows[i];
    return NULL;
}

/* Move a window above all others (without taking keyboard focus). */
void gui_window_raise(gui_window_t *window)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count;
    size_t pos = 0;
    if (!window || window->id == 0)
        return;
    count = collect_by_z(ordered, GUI_MAX_WINDOWS, 0);
    for (size_t i = 0; i < count; ++i)
        if (ordered[i] == window)
        {
            pos = i;
            break;
        }
    for (size_t i = pos; i + 1u < count; ++i)
        ordered[i] = ordered[i + 1u];
    ordered[count - 1u] = window;
    apply_z_order(ordered, count);
}

/* Move a window below all others (it keeps keyboard focus if it had it). */
void gui_window_lower(gui_window_t *window)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count;
    size_t pos = 0;
    if (!window || window->id == 0)
        return;
    count = collect_by_z(ordered, GUI_MAX_WINDOWS, 0);
    for (size_t i = 0; i < count; ++i)
        if (ordered[i] == window)
        {
            pos = i;
            break;
        }
    for (size_t i = pos; i > 0; --i)
        ordered[i] = ordered[i - 1u];
    ordered[0] = window;
    apply_z_order(ordered, count);
}

/* Maximize fills the work area; toggling again restores the exact rect
 * the window had before (saved below on the way in). */
void gui_window_toggle_maximize(gui_window_t *window)
{
    int wx;
    int wy;
    uint32_t ww;
    uint32_t wh;
    if (!window || window->id == 0)
        return;
    work_area(&wx, &wy, &ww, &wh);
    if (!window->maximized)
    {
        window->prev_x = window->x;
        window->prev_y = window->y;
        window->prev_width = window->width;
        window->prev_height = window->height;
        window->maximized = 1;
        gui_window_resize(window, ww, wh);
        gui_window_move(window, wx, wy);
    }
    else
    {
        window->maximized = 0;
        gui_window_resize(window, window->prev_width, window->prev_height);
        gui_window_move(window, window->prev_x, window->prev_y);
    }
    gui_compositor_request_redraw();
}

/* Un-maximize a window in place (stays at its current size) so arrange
 * operations can move/size it freely from its restored rect. */
static void unmaximize(gui_window_t *window)
{
    if (!window->maximized)
        return;
    window->maximized = 0;
    gui_window_resize(window, window->prev_width, window->prev_height);
    gui_window_move(window, window->prev_x, window->prev_y);
}

/* Snap a window to the left half, right half, or full work area
 * (maximize). Dragging a window to a screen edge triggers this. */
void gui_window_snap(gui_window_t *window, int snap)
{
    int wx;
    int wy;
    uint32_t ww;
    uint32_t wh;
    if (!window || window->id == 0)
        return;
    if (snap == GUI_WINDOW_SNAP_MAXIMIZE)
    {
        if (!window->maximized)
            gui_window_toggle_maximize(window);
        return;
    }
    if (snap != GUI_WINDOW_SNAP_LEFT && snap != GUI_WINDOW_SNAP_RIGHT)
        return;
    work_area(&wx, &wy, &ww, &wh);
    unmaximize(window);
    if (snap == GUI_WINDOW_SNAP_LEFT)
    {
        gui_window_resize(window, ww / 2u, wh);
        gui_window_move(window, wx, wy);
    }
    else
    {
        uint32_t half = ww / 2u;
        gui_window_resize(window, ww - half, wh);
        gui_window_move(window, wx + (int)half, wy);
    }
    gui_window_raise(window);
    gui_compositor_request_redraw();
}

/* Cascade: keep sizes, step each window down-right so every title bar
 * stays clickable, wrapping before a window would leave the work area. */
void gui_window_arrange_cascade(void)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count = collect_by_z(ordered, GUI_MAX_WINDOWS, 1);
    int wx;
    int wy;
    uint32_t ww;
    uint32_t wh;
    int step = 0;
    work_area(&wx, &wy, &ww, &wh);
    for (size_t i = 0; i < count; ++i)
    {
        gui_window_t *window = ordered[i];
        int x = wx + 8 + step * 24;
        int y = wy + 8 + step * 24;
        unmaximize(window);
        if (x + (int)window->min_width > wx + (int)ww ||
            y + (int)window->min_height > wy + (int)wh)
        {
            step = 0;
            x = wx + 8;
            y = wy + 8;
        }
        if ((uint32_t)(x - wx) + window->width > ww)
            gui_window_resize(window, ww - (uint32_t)(x - wx), window->height);
        if ((uint32_t)(y - wy) + window->height > wh)
            gui_window_resize(window, window->width, wh - (uint32_t)(y - wy));
        gui_window_move(window, x, y);
        gui_window_raise(window);
        ++step;
    }
    gui_compositor_request_redraw();
}

/* Tile side by side: one full-height column per window. */
void gui_window_arrange_tile_side_by_side(void)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count = collect_by_z(ordered, GUI_MAX_WINDOWS, 1);
    int wx;
    int wy;
    uint32_t ww;
    uint32_t wh;
    if (count == 0)
        return;
    work_area(&wx, &wy, &ww, &wh);
    for (size_t i = 0; i < count; ++i)
    {
        gui_window_t *window = ordered[i];
        uint32_t col_w = ww / (uint32_t)count;
        uint32_t this_w = (i + 1u == count) ? ww - col_w * (uint32_t)i : col_w;
        unmaximize(window);
        gui_window_resize(window, this_w, wh);
        gui_window_move(window, wx + (int)(col_w * (uint32_t)i), wy);
    }
    if (count > 0 && ordered[count - 1u])
        gui_window_focus(ordered[count - 1u]);
    gui_compositor_request_redraw();
}

/* Tile top to bottom: one full-width row per window. */
void gui_window_arrange_tile_top_bottom(void)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count = collect_by_z(ordered, GUI_MAX_WINDOWS, 1);
    int wx;
    int wy;
    uint32_t ww;
    uint32_t wh;
    if (count == 0)
        return;
    work_area(&wx, &wy, &ww, &wh);
    for (size_t i = 0; i < count; ++i)
    {
        gui_window_t *window = ordered[i];
        uint32_t row_h = wh / (uint32_t)count;
        uint32_t this_h = (i + 1u == count) ? wh - row_h * (uint32_t)i : row_h;
        unmaximize(window);
        gui_window_resize(window, ww, this_h);
        gui_window_move(window, wx, wy + (int)(row_h * (uint32_t)i));
    }
    if (count > 0 && ordered[count - 1u])
        gui_window_focus(ordered[count - 1u]);
    gui_compositor_request_redraw();
}

/* Cycle focus to the next visible, non-minimized window (Alt-Tab style). */
int gui_window_focus_next(void)
{
    gui_window_t *ordered[GUI_MAX_WINDOWS];
    size_t count = collect_by_z(ordered, GUI_MAX_WINDOWS, 1);
    if (count == 0)
        return 0;
    /* Find the currently focused window in z-order. */
    size_t focused_index = (size_t)-1;
    for (size_t i = 0; i < count; ++i)
    {
        if (ordered[i]->focused)
        {
            focused_index = i;
            break;
        }
    }
    /* Move to the next window, wrapping around. Skip minimized ones. */
    size_t start = (focused_index == (size_t)-1) ? 0 : focused_index + 1u;
    for (size_t offset = 0; offset < count; ++offset)
    {
        size_t idx = (start + offset) % count;
        gui_window_t *candidate = ordered[idx];
        if (candidate->visible && !candidate->minimized)
        {
            gui_window_focus(candidate);
            gui_window_raise(candidate);
            gui_compositor_request_redraw();
            return 1;
        }
    }
    return 0;
}

void gui_window_dispatch(gui_window_t *window, const gui_event_t *event)
{
    if (window && window->id != 0 && window->visible && !window->minimized && window->handler)
        window->handler(window, event);
}

void gui_window_destroy_owner(pid_t owner_pid)
{
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
    {
        if (windows[i].id != 0 && windows[i].owner_pid == owner_pid)
            gui_window_destroy(&windows[i]);
    }
}

size_t gui_window_snapshot(gui_window_t **out, size_t max_windows)
{
    size_t count = 0;
    if (!out)
        return 0;
    for (size_t i = 0; i < GUI_MAX_WINDOWS && count < max_windows; ++i)
    {
        if (windows[i].id != 0)
            out[count++] = &windows[i];
    }
    return count;
}

size_t gui_window_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < GUI_MAX_WINDOWS; ++i)
        if (windows[i].id != 0)
            ++count;
    return count;
}
