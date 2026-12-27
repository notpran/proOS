#include "compositor.h"

#include "graphics.h"
#include "pit.h"
#include "shell.h"
#include "ui.h"
#include "input.h"
#include "terminal.h"

#define DESKTOP_COLOR 0x0018202Cu
#define WINDOW_COLOR 0x00E5E7EBu
#define WINDOW_BORDER 0x0038BDF8u
#define TITLE_COLOR 0x001F2937u
#define CURSOR_COLOR 0x00FFFFFFu
#define MINIMIZE_COLOR 0x00F2B84Bu

/* Cursor save-under bounding box relative to (cursor_x, cursor_y).
 * draw_cursor() writes x in [-1, +7] and y in [0, +15]. */
#define CURSOR_BOX_OFF_X (-1)
#define CURSOR_BOX_OFF_Y 0
#define CURSOR_BOX_W 12
#define CURSOR_BOX_H 18

static int cursor_x;
static int cursor_y;
static int saved_cursor_x;
static int saved_cursor_y;
static int cursor_saved;
static uint32_t cursor_under[CURSOR_BOX_W * CURSOR_BOX_H];

static uint32_t frame_count;
static uint32_t frames_since_tick;
static uint32_t frames_per_second;
static uint32_t dropped_frames;
static uint32_t last_frame_ticks;
static uint64_t fps_tick;
static gui_window_t *drag_window;
static gui_window_t *resize_window;
static int resize_width;
static int resize_height;
static int redraw_requested = 1;
static int cursor_dirty;
static uint64_t last_render_tick;

static int clamp_coordinate(int64_t value)
{
    if (value < (int64_t)-2147483648LL)
        return (int)-2147483648LL;
    if (value > (int64_t)2147483647LL)
        return (int)2147483647LL;
    return (int)value;
}

static int add_coordinate(int value, int delta)
{
    return clamp_coordinate((int64_t)value + delta);
}

static void save_cursor_under(const gfx_surface_t *surface, int cx, int cy)
{
    if (!surface || !surface->pixels)
    {
        cursor_saved = 0;
        return;
    }
    int base_x = cx + CURSOR_BOX_OFF_X;
    int base_y = cy + CURSOR_BOX_OFF_Y;
    for (int row = 0; row < CURSOR_BOX_H; ++row)
    {
        int sy = base_y + row;
        for (int col = 0; col < CURSOR_BOX_W; ++col)
        {
            int sx = base_x + col;
            uint32_t px = 0;
            if (sx >= 0 && sy >= 0 &&
                (uint32_t)sx < surface->width && (uint32_t)sy < surface->height)
                px = surface->pixels[(size_t)sy * surface->stride + (size_t)sx];
            cursor_under[row * CURSOR_BOX_W + col] = px;
        }
    }
    saved_cursor_x = cx;
    saved_cursor_y = cy;
    cursor_saved = 1;
}

static void restore_cursor_under(gfx_surface_t *surface)
{
    if (!cursor_saved || !surface || !surface->pixels)
        return;
    int base_x = saved_cursor_x + CURSOR_BOX_OFF_X;
    int base_y = saved_cursor_y + CURSOR_BOX_OFF_Y;
    for (int row = 0; row < CURSOR_BOX_H; ++row)
    {
        int dy = base_y + row;
        if (dy < 0 || (uint32_t)dy >= surface->height)
            continue;
        for (int col = 0; col < CURSOR_BOX_W; ++col)
        {
            int dx = base_x + col;
            if (dx < 0 || (uint32_t)dx >= surface->width)
                continue;
            surface->pixels[(size_t)dy * surface->stride + (size_t)dx] =
                cursor_under[row * CURSOR_BOX_W + col];
        }
    }
}

static void draw_cursor(gfx_surface_t *surface, int x, int y)
{
    if (!surface)
        return;
    for (int row = 0; row < 16; ++row)
    {
        int width = row < 11 ? row / 2 + 1 : 5;
        gfx_fill_rect(surface, x - 1, y + row, 1, 1, 0x00000000u);
        gfx_fill_rect(surface, x + width, y + row, 1, 1, 0x00000000u);
        gfx_fill_rect(surface, x, y + row, width, 1, CURSOR_COLOR);
    }
    for (int row = 10; row < 16; ++row)
        gfx_fill_rect(surface, x + 3, y + row, 4, 1, 0x00000000u);
    gfx_fill_rect(surface, x + 4, y + 11, 3, 5, CURSOR_COLOR);
}

static int clamp_resize_dimension(int value, uint32_t minimum)
{
    if (value < (int)minimum)
        return (int)minimum;
    if (value > 0x3FFFFFFF)
        return 0x3FFFFFFF;
    return value;
}

static uint32_t divide_u32(uint32_t dividend, uint32_t divisor)
{
    uint32_t quotient = 0;
    uint32_t remainder = 0;

    if (divisor == 0)
        return 0;

    for (int bit = 31; bit >= 0; --bit)
    {
        remainder = (remainder << 1) | ((dividend >> bit) & 1u);
        if (remainder >= divisor)
        {
            remainder -= divisor;
            quotient |= 1u << bit;
        }
    }
    return quotient;
}

static void account_frame(uint64_t frame_start, uint64_t frame_end)
{
    uint32_t pit_hz = pit_get_frequency();
    last_frame_ticks = (uint32_t)(frame_end - frame_start);
    ++frame_count;
    ++frames_since_tick;
    uint64_t elapsed_ticks = frame_end - fps_tick;
    if (elapsed_ticks >= pit_hz)
    {
        uint32_t elapsed = (uint32_t)elapsed_ticks;
        uint32_t scaled_frames = frames_since_tick;
        if (scaled_frames > 0x00FFFFFFu)
            scaled_frames = 0x00FFFFFFu;
        scaled_frames *= pit_hz;
        frames_per_second = divide_u32(scaled_frames, elapsed);
        frames_since_tick = 0;
        fps_tick = frame_end;
    }
    gfx_update_frame_stats(frames_per_second, dropped_frames, last_frame_ticks);
}

void gui_compositor_init(void)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    cursor_x = framebuffer ? (int)framebuffer->width / 2 : 0;
    cursor_y = framebuffer ? (int)framebuffer->height / 2 : 0;
    cursor_saved = 0;
    frame_count = 0;
    frames_since_tick = 0;
    frames_per_second = 0;
    dropped_frames = 0;
    last_frame_ticks = 0;
    fps_tick = get_ticks();
    drag_window = NULL;
    resize_window = NULL;
    redraw_requested = 1;
    cursor_dirty = 0;
    last_render_tick = fps_tick;
    gui_shell_init();
}

void gui_compositor_request_redraw(void)
{
    redraw_requested = 1;
}

void gui_compositor_note_dropped_frame(void)
{
    ++dropped_frames;
}

int gui_compositor_needs_redraw(void)
{
    uint64_t now = get_ticks();
    uint32_t pit_hz = pit_get_frequency();
    /* Refresh once per second for the uptime clock; otherwise repaint
     * immediately when content or the mouse cursor changed. */
    return redraw_requested || cursor_dirty || (now - last_render_tick >= pit_hz);
}

void gui_compositor_set_cursor(int x, int y)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    if (!framebuffer)
        return;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (x >= (int)framebuffer->width)
        x = (int)framebuffer->width - 1;
    if (y >= (int)framebuffer->height)
        y = (int)framebuffer->height - 1;
    if (x != cursor_x || y != cursor_y)
    {
        cursor_x = x;
        cursor_y = y;
        cursor_dirty = 1;
    }
}

void gui_compositor_get_cursor(int *x, int *y)
{
    if (x)
        *x = cursor_x;
    if (y)
        *y = cursor_y;
}

/* Compositor layers, drawn back to front into the backbuffer:
 *
 *   1. wallpaper layer - desktop background
 *   2. window layer    - visible windows in z-order (chrome + app surface)
 *   3. overlay layer   - desktop menu bar, dock and menus
 *   4. cursor layer    - software pointer with save-under fast path */

static void render_wallpaper_layer(gfx_surface_t *backbuffer)
{
    gui_shell_render_background(backbuffer);
}

static void render_window_layers(gfx_surface_t *backbuffer)
{
    gui_window_t *windows[GUI_MAX_WINDOWS];
    uint8_t rendered[GUI_MAX_WINDOWS] = { 0 };
    size_t count = gui_window_snapshot(windows, GUI_MAX_WINDOWS);

    for (size_t order = 0; order < count; ++order)
    {
        gui_window_t *selected = NULL;
        size_t selected_index = 0;
        for (size_t i = 0; i < count; ++i)
        {
            if (rendered[i] || !windows[i]->visible || windows[i]->minimized)
                continue;
            if (!selected || windows[i]->z_order < selected->z_order)
            {
                selected = windows[i];
                selected_index = i;
            }
        }
        if (!selected)
            break;
        rendered[selected_index] = 1;
        gfx_fill_rect(backbuffer, add_coordinate(selected->x, -1), add_coordinate(selected->y, -20),
                     (int)selected->width + 2, 20, TITLE_COLOR);
        gfx_fill_rect(backbuffer, add_coordinate(selected->x, (int)selected->width - 16),
                     add_coordinate(selected->y, -16), 12, 12, 0x00DC2626u);
        gfx_fill_rect(backbuffer, add_coordinate(selected->x, (int)selected->width - 32),
                 add_coordinate(selected->y, -16), 12, 12, MINIMIZE_COLOR);
        gfx_blit_alpha(backbuffer, selected->surface, selected->x, selected->y,
                       selected->opacity);
        if (selected->title)
        {
            gui_ui_t ui;
            gui_ui_init(&ui, backbuffer);
            gui_ui_set_colors(&ui, 0x00E8F0F7u, TITLE_COLOR);
            gui_ui_draw_text(&ui, add_coordinate(selected->x, 8),
                         add_coordinate(selected->y, -14), selected->title,
                         (int)selected->width - 56, 8, 0);
        }
        gfx_draw_rect(backbuffer, add_coordinate(selected->x, -1), add_coordinate(selected->y, -20),
                      (int)selected->width + 2, (int)selected->height + 21, WINDOW_BORDER);
    }
}

static void render_overlay_layer(gfx_surface_t *backbuffer)
{
    gui_shell_render_overlay(backbuffer);
}

static void render_cursor_only(gfx_surface_t *backbuffer)
{
    int old_x = saved_cursor_x + CURSOR_BOX_OFF_X;
    int old_y = saved_cursor_y + CURSOR_BOX_OFF_Y;
    int new_x = cursor_x + CURSOR_BOX_OFF_X;
    int new_y = cursor_y + CURSOR_BOX_OFF_Y;

    restore_cursor_under(backbuffer);
    save_cursor_under(backbuffer, cursor_x, cursor_y);
    draw_cursor(backbuffer, cursor_x, cursor_y);

    int left = old_x < new_x ? old_x : new_x;
    int top = old_y < new_y ? old_y : new_y;
    int right = (old_x + CURSOR_BOX_W) > (new_x + CURSOR_BOX_W)
                    ? (old_x + CURSOR_BOX_W)
                    : (new_x + CURSOR_BOX_W);
    int bottom = (old_y + CURSOR_BOX_H) > (new_y + CURSOR_BOX_H)
                     ? (old_y + CURSOR_BOX_H)
                     : (new_y + CURSOR_BOX_H);

    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > (int)backbuffer->width)
        right = (int)backbuffer->width;
    if (bottom > (int)backbuffer->height)
        bottom = (int)backbuffer->height;

    if (right > left && bottom > top)
        gfx_present_rect(left, top, right - left, bottom - top);
}

void gui_compositor_render(void)
{
    gfx_surface_t *backbuffer = gfx_backbuffer();
    uint64_t frame_start;
    uint64_t now;
    uint32_t pit_hz;

    if (!backbuffer)
        return;

    frame_start = get_ticks();
    pit_hz = pit_get_frequency();
    gui_terminal_refresh();

    /* If nothing changed at all (e.g. direct call), avoid useless work. */
    if (!redraw_requested && !cursor_dirty && (frame_start - last_render_tick < pit_hz))
        return;

    /* Fast path: when only the mouse moved, update just the union of the
     * old and new cursor patches without repainting the whole desktop. */
    if (!redraw_requested && cursor_dirty && cursor_saved &&
        (frame_start - last_render_tick < pit_hz))
    {
        render_cursor_only(backbuffer);
        cursor_dirty = 0;
        now = get_ticks();
        account_frame(frame_start, now);
        return;
    }

    render_wallpaper_layer(backbuffer);
    render_window_layers(backbuffer);
    render_overlay_layer(backbuffer);
    save_cursor_under(backbuffer, cursor_x, cursor_y);
    draw_cursor(backbuffer, cursor_x, cursor_y);
    gfx_present();

    redraw_requested = 0;
    cursor_dirty = 0;
    now = get_ticks();
    last_render_tick = now;
    account_frame(frame_start, now);
}

void gui_compositor_dispatch(const gui_event_t *event)
{
    gui_window_t *windows[GUI_MAX_WINDOWS];
    size_t count = gui_window_snapshot(windows, GUI_MAX_WINDOWS);
    /* Cursor-only mouse moves use the fast path; everything else forces a
     * full scene redraw so windows, hover states, and menus update. */
    if (event && event->type != GUI_EVENT_MOUSE_MOVE)
        gui_compositor_request_redraw();
    if (drag_window && drag_window->id == 0)
        drag_window = NULL;
    if (resize_window && resize_window->id == 0)
        resize_window = NULL;
    if (event && event->type == GUI_EVENT_MOUSE_MOVE)
    {
        gui_compositor_set_cursor(add_coordinate(cursor_x, event->x),
                                  add_coordinate(cursor_y, event->y));
        if (drag_window && (event->buttons & 1u))
            gui_window_move(drag_window, add_coordinate(drag_window->x, event->x),
                            add_coordinate(drag_window->y, event->y));
        if (resize_window && (event->buttons & 1u))
        {
            resize_width = clamp_resize_dimension(add_coordinate(resize_width, event->x),
                                                  resize_window->min_width);
            resize_height = clamp_resize_dimension(add_coordinate(resize_height, event->y),
                                                   resize_window->min_height);
            gui_compositor_request_redraw();
        }
    }
    if (event && event->type == GUI_EVENT_MOUSE_BUTTON_DOWN &&
        event->code == GUI_MOUSE_BUTTON_CODE_LEFT)
    {
        if (gui_shell_dispatch(event, cursor_x, cursor_y))
        {
            drag_window = NULL;
            resize_window = NULL;
            return;
        }
        gui_window_t *hit = NULL;
        for (size_t i = 0; i < count; ++i)
        {
            gui_window_t *candidate = windows[i];
            if (!candidate->visible || candidate->minimized)
                continue;
            if ((int64_t)cursor_x < (int64_t)candidate->x - 1 ||
                (int64_t)cursor_x > (int64_t)candidate->x + candidate->width + 1)
                continue;
            if ((int64_t)cursor_y < (int64_t)candidate->y - 20 ||
                (int64_t)cursor_y > (int64_t)candidate->y + candidate->height)
                continue;
            if (!hit || candidate->z_order > hit->z_order)
                hit = candidate;
        }
        drag_window = NULL;
        resize_window = NULL;
        if (hit)
        {
            gui_window_focus(hit);
            if (cursor_y < hit->y &&
                (int64_t)cursor_x >= (int64_t)hit->x + hit->width - 36 &&
                (int64_t)cursor_x < (int64_t)hit->x + hit->width - 22)
            {
                gui_window_minimize(hit);
                return;
            }
            if (cursor_y < hit->y &&
                (int64_t)cursor_x >= (int64_t)hit->x + hit->width - 20)
            {
                gui_event_t close_event = { GUI_EVENT_CLOSE, 0, 0, 0, 0, 0, 0 };
                gui_window_dispatch(hit, &close_event);
                return;
            }
            if (cursor_y < hit->y)
                drag_window = hit;
            else if ((int64_t)cursor_x >= (int64_t)hit->x + hit->width - 18 &&
                     (int64_t)cursor_y >= (int64_t)hit->y + hit->height - 18)
            {
                resize_window = hit;
                resize_width = (int)hit->width;
                resize_height = (int)hit->height;
            }
        }
    }
    if (event && event->type == GUI_EVENT_MOUSE_MOVE)
        (void)gui_shell_dispatch(event, cursor_x, cursor_y);
    if (event && event->type == GUI_EVENT_MOUSE_BUTTON_UP &&
        event->code == GUI_MOUSE_BUTTON_CODE_LEFT)
    {
        if (drag_window && drag_window->id != 0)
            gui_window_move(drag_window, add_coordinate(drag_window->x, event->x),
                            add_coordinate(drag_window->y, event->y));
        if (resize_window && resize_window->id != 0)
        {
            resize_width = clamp_resize_dimension(add_coordinate(resize_width, event->x),
                                                  resize_window->min_width);
            resize_height = clamp_resize_dimension(add_coordinate(resize_height, event->y),
                                                   resize_window->min_height);
        }
        if (resize_window && resize_window->id != 0)
            gui_window_resize(resize_window, (uint32_t)resize_width, (uint32_t)resize_height);
        drag_window = NULL;
        resize_window = NULL;
    }
    for (size_t i = 0; i < count; ++i)
    {
        if (windows[i]->focused)
        {
            gui_window_dispatch(windows[i], event);
            return;
        }
    }
}

uint32_t gui_compositor_frame_count(void)
{
    return frame_count;
}

uint32_t gui_compositor_fps(void)
{
    return frames_per_second;
}
