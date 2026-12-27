#include "desktop.h"

#include "compositor.h"
#include "graphics.h"
#include "window.h"
#include "input.h"
#include "../kernel/cli.h"

static int desktop_ready;

int gui_desktop_init(void)
{
    const framebuffer_t *framebuffer;
    if (desktop_ready)
        return 0;
    if (gfx_init() < 0)
        return -1;
    framebuffer = gfx_framebuffer();
    if (!framebuffer)
        return -1;
    if (framebuffer->width == 0 || framebuffer->height == 0)
        return -1;
    gui_window_system_init();
    gui_compositor_init();
    desktop_ready = 1;
    return 0;
}

int gui_desktop_show(void)
{
    if (gui_desktop_init() < 0)
        return -1;
    /* Redraw only when content changed, the cursor moved, or the clock
     * ticked. Saves massive Virtio-GPU/VBE bandwidth and removes flicker. */
    if (gui_compositor_needs_redraw())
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
        (input->code == 0 || input->code > GUI_MOUSE_BUTTON_COUNT))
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
    return desktop_ready && gui_compositor_frame_count() > 0;
}
