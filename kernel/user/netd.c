#define KLOG_TAG "netd"
#include "syslib.h"
#include "../service_types.h"
#include "../ipc_types.h"
#include "../dhcp.h"
#include "../klog.h"
#include "../net.h"

/* Network daemon: install a DHCP lease at boot so the e1000 interface has
 * an IPv4 address before the browser or shell uses it. */
void user_netd(void)
{
    struct net_device *dev = net_get_device(0);
    for (int i = 0; i < 50 && !dev; ++i)
    {
        sys_sleep(2);
        dev = net_get_device(0);
    }

    if (dev && !dhcp_is_configured())
    {
        if (dhcp_discover(dev, 3u * 250u * 3u) == 0)
            klog_info("netd: DHCP lease configured");
        else
            klog_warn("netd: DHCP failed (no IPv4 address yet)");
    }

    for (;;)
        sys_sleep(100);
}
