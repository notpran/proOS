#include "syslib.h"
#include "../../gui/desktop.h"
#include "../../gui/input.h"
#include "../klog.h"
#include "../cli.h"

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
        sys_sleep(4);
    }
    sys_exit(0);
}
