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

static int cursor_x;
static int cursor_y;
static uint32_t frame_count;
static uint32_t frames_since_tick;
static uint32_t frames_per_second;
static uint64_t fps_tick;
static gui_window_t *drag_window;
static gui_window_t *resize_window;
static int resize_width;
static int resize_height;
static int redraw_requested = 1;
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

void gui_compositor_init(void)
{
    const framebuffer_t *framebuffer = gfx_framebuffer();
    cursor_x = framebuffer ? (int)framebuffer->width / 2 : 0;
    cursor_y = framebuffer ? (int)framebuffer->height / 2 : 0;
    frame_count = 0;
    frames_since_tick = 0;
    frames_per_second = 0;
    fps_tick = get_ticks();
    drag_window = NULL;
    resize_window = NULL;
    redraw_requested = 1;
    last_render_tick = fps_tick;
    gui_shell_init();
}

void gui_compositor_request_redraw(void)
{
    redraw_requested = 1;
}

int gui_compositor_needs_redraw(void)
{
    uint64_t now = get_ticks();
    return redraw_requested || now - last_render_tick >= 25u;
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
    cursor_x = x;
    cursor_y = y;
}

void gui_compositor_get_cursor(int *x, int *y)
{
    if (x)
        *x = cursor_x;
    if (y)
        *y = cursor_y;
}

void gui_compositor_render(void)
{
    gfx_surface_t *backbuffer = gfx_backbuffer();
    gui_window_t *windows[GUI_MAX_WINDOWS];
    uint8_t rendered[GUI_MAX_WINDOWS] = { 0 };
    size_t count;
    if (!backbuffer)
        return;
    gui_terminal_refresh();
    gui_shell_render_background(backbuffer);
    count = gui_window_snapshot(windows, GUI_MAX_WINDOWS);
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
        gfx_blit(backbuffer, selected->surface, selected->x, selected->y);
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
    gui_shell_render_overlay(backbuffer);
    draw_cursor(backbuffer, cursor_x, cursor_y);
    gfx_present();
    redraw_requested = 0;
    last_render_tick = get_ticks();
    ++frame_count;
    ++frames_since_tick;
    uint64_t now = get_ticks();
    uint64_t elapsed_ticks = now - fps_tick;
    if (elapsed_ticks >= 250u)
    {
        uint32_t elapsed = (uint32_t)elapsed_ticks;
        uint32_t scaled_frames = frames_since_tick;
        if (scaled_frames > 0x00FFFFFFu)
            scaled_frames = 0x00FFFFFFu;
        scaled_frames *= 250u;
        frames_per_second = divide_u32(scaled_frames, elapsed);
        frames_since_tick = 0;
        fps_tick = now;
    }
}

void gui_compositor_dispatch(const gui_event_t *event)
{
    gui_window_t *windows[GUI_MAX_WINDOWS];
    size_t count = gui_window_snapshot(windows, GUI_MAX_WINDOWS);
    if (event)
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
        /* The release packet's own delta arrives on this event (inputd sends
         * MOVE first, and a MOVE with buttons==0 does not drag), so apply the
         * final delta before committing the drag/resize. */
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
