#include "compositor.h"

#include "graphics.h"
#include "pit.h"
#include "shell.h"
#include "theme.h"
#include "ui.h"
#include "input.h"
#include "terminal.h"

/* Palette roles come from the shared theme (gui/theme.h). */
#define DESKTOP_COLOR 0x0018202Cu
#define WINDOW_COLOR 0x00E5E7EBu
#define WINDOW_BORDER THEME_WINDOW_BORDER
#define TITLE_COLOR THEME_TITLE
#define CURSOR_COLOR THEME_WHITE
#define MINIMIZE_COLOR THEME_WARN
#define MAXIMIZE_COLOR 0x00A3E635u
#define RESIZE_PREVIEW_COLOR THEME_WARN
/* How close to the right/bottom edge a press must be to start resizing,
 * and the double-click window for title-bar maximize (in PIT ticks). */
#define WINDOW_RESIZE_EDGE 10
#define WINDOW_DOUBLE_CLICK_TICKS (PIT_DEFAULT_HZ / 2u)

/* Cursor save-under bounding box relative to (cursor_x, cursor_y).
 * draw_cursor() writes x in [-1, +7] and y in [0, +15]. */
#define CURSOR_BOX_OFF_X (-1)
#define CURSOR_BOX_OFF_Y 0
#define CURSOR_BOX_W 12

#define WINDOW_TITLE_BUTTON_SIZE 16
#define WINDOW_TITLE_BUTTON_GAP 4
#define WINDOW_TITLE_BUTTON_MARGIN 6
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
/* Which axes the current resize drag changes: 1 = width (right edge),
 * 2 = height (bottom edge), 3 = both (bottom-right corner). */
static int resize_axes;
/* Stamp of the last title-bar press, for double-click-to-maximize. */
static gui_window_t *last_title_window;
static uint64_t last_title_tick;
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
        gfx_fill_rect(surface, x - 1, y + row, 1, 1, THEME_BLACK);
        gfx_fill_rect(surface, x + width, y + row, 1, 1, THEME_BLACK);
        gfx_fill_rect(surface, x, y + row, width, 1, CURSOR_COLOR);
    }
    for (int row = 10; row < 16; ++row)
        gfx_fill_rect(surface, x + 3, y + row, 4, 1, THEME_BLACK);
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
        {
            int width = (int)selected->width;
            int title_top = add_coordinate(selected->y, -GUI_WINDOW_TITLE_HEIGHT);
            int button_y = add_coordinate(selected->y, -GUI_WINDOW_TITLE_HEIGHT +
                                                     (GUI_WINDOW_TITLE_HEIGHT - WINDOW_TITLE_BUTTON_SIZE) / 2);
            int close_x = add_coordinate(selected->x, width - WINDOW_TITLE_BUTTON_MARGIN - WINDOW_TITLE_BUTTON_SIZE);
            int max_x = add_coordinate(selected->x, width - WINDOW_TITLE_BUTTON_MARGIN -
                                                     2 * WINDOW_TITLE_BUTTON_SIZE - WINDOW_TITLE_BUTTON_GAP);
            int min_x = add_coordinate(selected->x, width - WINDOW_TITLE_BUTTON_MARGIN -
                                                     3 * WINDOW_TITLE_BUTTON_SIZE - 2 * WINDOW_TITLE_BUTTON_GAP);
            int title_max = width - (WINDOW_TITLE_BUTTON_MARGIN +
                                     3 * WINDOW_TITLE_BUTTON_SIZE + 2 * WINDOW_TITLE_BUTTON_GAP + 14);
            gfx_fill_rect(backbuffer, add_coordinate(selected->x, -1), title_top,
                          width + 2, GUI_WINDOW_TITLE_HEIGHT, TITLE_COLOR);
            gfx_fill_rect(backbuffer, close_x, button_y, WINDOW_TITLE_BUTTON_SIZE,
                          WINDOW_TITLE_BUTTON_SIZE, THEME_WINDOW_CLOSE);
            gfx_fill_rect(backbuffer, max_x, button_y, WINDOW_TITLE_BUTTON_SIZE,
                          WINDOW_TITLE_BUTTON_SIZE, MAXIMIZE_COLOR);
            gfx_fill_rect(backbuffer, min_x, button_y, WINDOW_TITLE_BUTTON_SIZE,
                          WINDOW_TITLE_BUTTON_SIZE, MINIMIZE_COLOR);
            /* Maximize glyph: one square; overlapping pair when maximized
             * (click again to restore). Drawn in the title-bar colour. */
            if (selected->maximized)
            {
                gfx_draw_rect(backbuffer, max_x + 6, button_y + 3, 7, 7, TITLE_COLOR);
                gfx_draw_rect(backbuffer, max_x + 3, button_y + 6, 7, 7, TITLE_COLOR);
            }
            else
            {
                gfx_draw_rect(backbuffer, max_x + 4, button_y + 4, 8, 8, TITLE_COLOR);
            }
            gfx_blit_alpha(backbuffer, selected->surface, selected->x, selected->y,
                           selected->opacity);
            if (selected->title && title_max > 0)
            {
                gui_ui_t ui;
                gui_ui_init(&ui, backbuffer);
                gui_ui_set_colors(&ui, THEME_TEXT, TITLE_COLOR);
                gui_ui_draw_text(&ui, add_coordinate(selected->x, 12),
                                 add_coordinate(selected->y, -GUI_WINDOW_TITLE_HEIGHT +
                                                                 (GUI_WINDOW_TITLE_HEIGHT - THEME_FONT_HEIGHT) / 2),
                                 selected->title, title_max, THEME_FONT_HEIGHT, 0);
            }
            gfx_draw_rect(backbuffer, add_coordinate(selected->x, -2),
                          add_coordinate(selected->y, -GUI_WINDOW_TITLE_HEIGHT - 1),
                          width + 4, (int)selected->height + GUI_WINDOW_TITLE_HEIGHT + 3,
                          THEME_EDGE_STRONG);
            gfx_draw_rect(backbuffer, add_coordinate(selected->x, -1), title_top,
                          width + 2, (int)selected->height + GUI_WINDOW_TITLE_HEIGHT + 1,
                          WINDOW_BORDER);
        }
        /* Live resize outline: the real surface is only recreated on
         * mouse-up, so while dragging an edge/corner show where the
         * window will end up. */
        if (resize_window == selected)
            gfx_draw_rect(backbuffer, add_coordinate(selected->x, -4),
                          add_coordinate(selected->y, -GUI_WINDOW_TITLE_HEIGHT - 2),
                          resize_width + 8, resize_height + GUI_WINDOW_TITLE_HEIGHT + 4,
                          RESIZE_PREVIEW_COLOR);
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
        if (drag_window && !drag_window->maximized && (event->buttons & 1u))
            gui_window_move(drag_window, add_coordinate(drag_window->x, event->x),
                            add_coordinate(drag_window->y, event->y));
        if (resize_window && (event->buttons & 1u))
        {
            if (resize_axes & 1)
                resize_width = clamp_resize_dimension(add_coordinate(resize_width, event->x),
                                                      resize_window->min_width);
            if (resize_axes & 2)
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
            if ((int64_t)cursor_y < (int64_t)candidate->y - GUI_WINDOW_TITLE_HEIGHT ||
                (int64_t)cursor_y > (int64_t)candidate->y + candidate->height)
                continue;
            if (!hit || candidate->z_order > hit->z_order)
                hit = candidate;
        }
        drag_window = NULL;
        resize_window = NULL;
        if (hit)
        {
            int64_t rel_x = (int64_t)cursor_x - hit->x;
            int64_t rel_y = (int64_t)cursor_y - hit->y;
            gui_window_focus(hit);
            if (cursor_y < hit->y)
            {
                /* Title bar buttons, left to right: minimize, maximize,
                 * close. Each is 16px wide with a 4px gap. */
                int64_t min_x = (int64_t)hit->width - WINDOW_TITLE_BUTTON_MARGIN -
                                3 * WINDOW_TITLE_BUTTON_SIZE - 2 * WINDOW_TITLE_BUTTON_GAP;
                int64_t max_x = min_x + WINDOW_TITLE_BUTTON_SIZE + WINDOW_TITLE_BUTTON_GAP;
                int64_t close_x = max_x + WINDOW_TITLE_BUTTON_SIZE + WINDOW_TITLE_BUTTON_GAP;
                if (rel_x >= min_x && rel_x < min_x + WINDOW_TITLE_BUTTON_SIZE)
                {
                    gui_window_minimize(hit);
                    return;
                }
                if (rel_x >= max_x && rel_x < max_x + WINDOW_TITLE_BUTTON_SIZE)
                {
                    gui_window_toggle_maximize(hit);
                    last_title_window = NULL;
                    return;
                }
                if (rel_x >= close_x && rel_x < close_x + WINDOW_TITLE_BUTTON_SIZE)
                {
                    gui_event_t close_event = { GUI_EVENT_CLOSE, 0, 0, 0, 0, 0, 0 };
                    gui_window_dispatch(hit, &close_event);
                    return;
                }
                /* Double-click anywhere else on the title bar toggles
                 * maximize, like the button. */
                uint64_t now = get_ticks();
                if (last_title_window == hit && last_title_window->id != 0 &&
                    now - last_title_tick <= WINDOW_DOUBLE_CLICK_TICKS)
                {
                    last_title_window = NULL;
                    gui_window_toggle_maximize(hit);
                    return;
                }
                last_title_window = hit;
                last_title_tick = now;
                if (!hit->maximized)
                    drag_window = hit;
            }
            else if (!hit->maximized)
            {
                /* Resize from the right edge (width), bottom edge
                 * (height) or bottom-right corner (both). The new size
                 * is applied on mouse-up; the outline shows it live. */
                int near_right = rel_x >= (int64_t)hit->width - WINDOW_RESIZE_EDGE;
                int near_bottom = rel_y >= (int64_t)hit->height - WINDOW_RESIZE_EDGE;
                if (near_right || near_bottom)
                {
                    resize_window = hit;
                    resize_axes = (near_right ? 1 : 0) | (near_bottom ? 2 : 0);
                    resize_width = (int)hit->width;
                    resize_height = (int)hit->height;
                }
            }
        }
    }
    if (event && event->type == GUI_EVENT_MOUSE_MOVE)
        (void)gui_shell_dispatch(event, cursor_x, cursor_y);
    if (event && event->type == GUI_EVENT_MOUSE_BUTTON_UP &&
        event->code == GUI_MOUSE_BUTTON_CODE_LEFT)
    {
        if (drag_window && drag_window->id != 0)
        {
            gui_window_move(drag_window, add_coordinate(drag_window->x, event->x),
                            add_coordinate(drag_window->y, event->y));
            /* Drag-to-snap: top edge maximizes, left/right edges snap the
             * window to half of the work area. */
            const framebuffer_t *framebuffer = gfx_framebuffer();
            if (framebuffer)
            {
                if (cursor_y <= GUI_SHELL_MENU_HEIGHT + 6)
                {
                    gui_window_snap(drag_window, GUI_WINDOW_SNAP_MAXIMIZE);
                    drag_window = NULL;
                }
                else if (cursor_x <= 6)
                {
                    gui_window_snap(drag_window, GUI_WINDOW_SNAP_LEFT);
                    drag_window = NULL;
                }
                else if (cursor_x >= (int)framebuffer->width - 7)
                {
                    gui_window_snap(drag_window, GUI_WINDOW_SNAP_RIGHT);
                    drag_window = NULL;
                }
            }
        }
        if (resize_window && resize_window->id != 0)
        {
            if (resize_axes & 1)
                resize_width = clamp_resize_dimension(add_coordinate(resize_width, event->x),
                                                      resize_window->min_width);
            if (resize_axes & 2)
                resize_height = clamp_resize_dimension(add_coordinate(resize_height, event->y),
                                                       resize_window->min_height);
        }
        if (resize_window && resize_window->id != 0 && !resize_window->maximized)
            gui_window_resize(resize_window, (uint32_t)resize_width, (uint32_t)resize_height);
        drag_window = NULL;
        resize_window = NULL;
        resize_axes = 0;
    }
    /* Global keyboard shortcuts (work no matter which window is focused):
     * F11  tile side by side   - stack Terminal + Files / Browser
     * F12  tile top to bottom  - stack Terminal above/below Files
     * F10  cascade windows     - restores overlapping cascade layout */
    if (event && event->type == GUI_EVENT_KEY_DOWN)
    {
        if (event->code == GUI_KEY_F11)
        {
            gui_window_arrange_tile_side_by_side();
            return;
        }
        if (event->code == GUI_KEY_F12)
        {
            gui_window_arrange_tile_top_bottom();
            return;
        }
        if (event->code == GUI_KEY_F10)
        {
            gui_window_arrange_cascade();
            return;
        }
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
