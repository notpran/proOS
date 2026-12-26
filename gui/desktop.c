#include "desktop.h"

#include "compositor.h"
#include "graphics.h"
#include "shell.h"
#include "window.h"
#include "terminal.h"
#include "proc.h"
#include "input.h"
#include "../kernel/cli.h"
#include "../kernel/klog.h"

static int desktop_ready;

#define DESKTOP_TEXT_SLOTS 3
#define DESKTOP_TEXT_CAPACITY 64
#define DESKTOP_TEXT_INK 0x001F2937u

static char window_text[DESKTOP_TEXT_SLOTS][DESKTOP_TEXT_CAPACITY];
static size_t window_text_len[DESKTOP_TEXT_SLOTS];
static uint32_t window_text_fill[DESKTOP_TEXT_SLOTS];

static void launch_dock_app(uint32_t index)
{
    if (index == 2u && gui_terminal_open() < 0)
        klog_error("gui: unable to open terminal");
}

static void paint_demo_surface(gui_window_t *window, uint32_t fill, uint32_t border, uint32_t line)
{
    if (!window || !window->surface)
        return;
    gfx_fill_rect(window->surface, 0, 0, (int)window->width, (int)window->height, fill);
    gfx_draw_rect(window->surface, 0, 0, (int)window->width, (int)window->height, border);
    gfx_draw_line(window->surface, 16, 24, (int)window->width - 24, 24, line);
}

static void test_app_event(struct gui_window *window, const gui_event_t *event)
{
    if (!window || !event)
        return;
    if (event->type == GUI_EVENT_CLOSE)
        gui_window_destroy(window);
    else if (event->type == GUI_EVENT_KEY_DOWN && event->code == GUI_KEY_ARROW_LEFT)
        gui_window_move(window, window->x - 8, window->y);
    else if (event->type == GUI_EVENT_KEY_DOWN && event->code == GUI_KEY_ARROW_RIGHT)
        gui_window_move(window, window->x + 8, window->y);
    else if (event->type == GUI_EVENT_KEY_DOWN && event->code == GUI_KEY_ARROW_UP)
        gui_window_move(window, window->x, window->y - 8);
    else if (event->type == GUI_EVENT_KEY_DOWN && event->code == GUI_KEY_ARROW_DOWN)
        gui_window_move(window, window->x, window->y + 8);
    else if (event->type == GUI_EVENT_KEY_DOWN)
    {
        size_t slot = (size_t)window->id % DESKTOP_TEXT_SLOTS;
        uint32_t ch = event->ch;

        if (ch == 0x08u || ch == 0x7Fu)
        {
            if (window_text_len[slot] > 0)
                --window_text_len[slot];
        }
        else if (ch >= 0x20u && ch < 0x7Fu &&
                 window_text_len[slot] + 1u < DESKTOP_TEXT_CAPACITY)
        {
            window_text[slot][window_text_len[slot]++] = (char)ch;
        }
        else
        {
            return;
        }

        window_text[slot][window_text_len[slot]] = '\0';
        gfx_fill_rect(window->surface, 12, 30, (int)window->width - 24, 10,
                      window_text_fill[slot]);
        gui_shell_draw_text(window->surface, 12, 30, window_text[slot], DESKTOP_TEXT_INK);
    }
}

int gui_desktop_init(void)
{
    const framebuffer_t *framebuffer;
    gui_window_t *back_window;
    gui_window_t *front_window;
    gui_window_t *edge_window;
    int screen_width;
    int screen_height;
    if (desktop_ready)
        return 0;
    if (gfx_init() < 0)
        return -1;
    framebuffer = gfx_framebuffer();
    if (!framebuffer)
        return -1;
    screen_width = (int)framebuffer->width;
    screen_height = (int)framebuffer->height;
    gui_window_system_init();
    gui_compositor_init();
    gui_shell_set_launch_handler(launch_dock_app);
    back_window = gui_window_create(process_current() ? process_current()->pid : 0,
                                    screen_width / 4, screen_height / 5, 280, 160, test_app_event);
    front_window = gui_window_create(process_current() ? process_current()->pid : 0,
                                     screen_width / 3, screen_height / 4, 240, 140, test_app_event);
    edge_window = gui_window_create(process_current() ? process_current()->pid : 0,
                                    screen_width - 72, screen_height - 128, 176, 112, test_app_event);
    if (!back_window || !front_window || !edge_window)
    {
        gui_window_destroy(back_window);
        gui_window_destroy(front_window);
        gui_window_destroy(edge_window);
        return -1;
    }
    paint_demo_surface(back_window, 0x00F8FAFCu, 0x0038BDF8u, 0x002563EBu);
    paint_demo_surface(front_window, 0x00FDE68Au, 0x00D97706u, 0x00924C0Eu);
    paint_demo_surface(edge_window, 0x00A7F3D0u, 0x00047857u, 0x00065F46u);
    window_text_fill[(size_t)back_window->id % DESKTOP_TEXT_SLOTS] = 0x00F8FAFCu;
    window_text_fill[(size_t)front_window->id % DESKTOP_TEXT_SLOTS] = 0x00FDE68Au;
    window_text_fill[(size_t)edge_window->id % DESKTOP_TEXT_SLOTS] = 0x00A7F3D0u;
    gui_window_show(back_window);
    gui_window_show(front_window);
    gui_window_show(edge_window);
    gui_window_focus(front_window);
    if (gui_terminal_open() < 0)
        return -1;
    desktop_ready = 1;
    return 0;
}

int gui_desktop_show(void)
{
    if (gui_desktop_init() < 0)
        return -1;
    /* Always redraw so the mouse cursor moves on screen every frame. */
    gui_compositor_render();
    return 0;
}

int gui_desktop_ready(void)
{
    return desktop_ready;
}

int gui_desktop_run_input_event(const gui_input_event_t *input)
{
    gui_event_t event;
    if (!input)
        return -1;
    if (input->type <= GUI_INPUT_NONE || input->type > GUI_INPUT_KEY_UP)
        return -1;
    if ((input->type == GUI_INPUT_MOUSE_BUTTON_DOWN ||
         input->type == GUI_INPUT_MOUSE_BUTTON_UP) &&
        (input->code == 0 || input->code > 4u))
        return -1;
    if (input->type == GUI_INPUT_KEY_DOWN && input->code == GUI_KEY_ESCAPE)
    {
        cli_request_recovery();
        return 0;
    }
    event.type = (gui_event_type_t)input->type;
    event.x = input->x;
    event.y = input->y;
    event.code = input->code;
    event.buttons = input->buttons;
    event.flags = input->flags;
    event.ch = input->ch;
    gui_compositor_dispatch(&event);
    return 0;
}

int gui_desktop_smoke_status(void)
{
    return desktop_ready && gui_window_count() > 0 && gui_compositor_frame_count() > 0;
}
