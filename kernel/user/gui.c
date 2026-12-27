#include "syslib.h"
#include "../../gui/compositor.h"
#include "../../gui/desktop.h"
#include "../../gui/graphics.h"
#include "../../gui/input.h"
#include "../klog.h"
#include "../cli.h"
#include "../pit.h"

static void gui_process_input(void)
{
    gui_input_event_t input;
    uint8_t buffer[sizeof(gui_input_event_t)];
    int received;
    /* Drain pending input without blocking, then return so the caller can
     * composite the updated surfaces. A blocking recv here would park the
     * loop forever after the queue empties and the desktop would never
     * repaint. */
    while ((received = sys_ipc_recv_ex(IPC_ANY_PROCESS, buffer, sizeof(buffer), IPC_RECV_NONBLOCK)) > 0)
    {
        if ((size_t)received != sizeof(input))
            continue;
        for (size_t i = 0; i < sizeof(input); ++i)
            ((uint8_t *)&input)[i] = buffer[i];
        gui_desktop_run_input_event(&input);
    }
}

void user_gui(void)
{
    if (gui_desktop_init() < 0)
    {
        klog_error("gui: desktop initialization failed");
        cli_request_recovery();
        sys_exit(1);
        return;
    }
    if (gui_desktop_show() < 0)
    {
        klog_error("gui: desktop render failed");
        cli_request_recovery();
        sys_exit(1);
        return;
    }

    uint32_t pit_hz = pit_get_frequency();
    uint32_t target_fps = gfx_target_fps();
    if (target_fps == 0)
        target_fps = 60u;
    uint32_t frame_interval = pit_hz / target_fps;
    if (frame_interval == 0)
        frame_interval = 1u;
    uint64_t next_frame_tick = get_ticks();

    for (;;)
    {
        gui_process_input();
        /* ESC (or a render failure) hands the display to the CLI. Stop
         * compositing so the text console is not overwritten each frame. */
        if (cli_recovery_active())
            break;
        if (gui_desktop_show() < 0)
        {
            klog_error("gui: desktop render failed");
            cli_request_recovery();
            sys_exit(1);
            return;
        }
        /* Deadline-based frame pacing: compensates for render time so
         * frame spacing stays steady at the target refresh rate. */
        target_fps = gfx_target_fps();
        if (target_fps == 0)
            target_fps = 60u;
        pit_hz = pit_get_frequency();
        frame_interval = pit_hz / target_fps;
        if (frame_interval == 0)
            frame_interval = 1u;

        next_frame_tick += frame_interval;
        uint64_t now = get_ticks();
        if (now < next_frame_tick)
        {
            sys_sleep((uint32_t)(next_frame_tick - now));
        }
        else
        {
            gui_compositor_note_dropped_frame();
            next_frame_tick = now;
            sys_sleep(1);
        }
    }
    sys_exit(0);
}
