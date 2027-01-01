#include "net.h"

#include "ethernet.h"
#include "dhcp.h"
#include "dns.h"
#include "e1000.h"
#include "ipv4.h"
#include "klog.h"
#include "string.h"
#include "net_socket.h"
#include "proc.h"
#include "tcp.h"
#include "udp.h"

#define MAX_NET_DEVICES 4

static struct net_device *g_devices[MAX_NET_DEVICES];
static size_t g_device_count;

int net_init(void)
{
    g_device_count = 0;
    for (size_t i = 0; i < MAX_NET_DEVICES; ++i)
        g_devices[i] = NULL;
    net_socket_system_init();
    udp_init();
    tcp_init();
    klog_info("net: stack initialized");
    return 0;
}

int net_register_device(struct net_device *dev)
{
    if (!dev)
        return -1;
    if (!dev->ops || !dev->ops->transmit)
    {
        klog_warn("net: device missing ops");
        return -1;
    }
    if (g_device_count >= MAX_NET_DEVICES)
    {
        klog_warn("net: device limit reached");
        return -1;
    }

    g_devices[g_device_count++] = dev;
    klog_info("net: device registered");
    return 0;
}

int net_receive_frame(struct net_device *dev, uint8_t *frame, size_t length)
{
    if (!dev || !frame || length == 0)
        return -1;
    net_socket_notify_frame(dev, frame, length);
    return ethernet_process_frame(dev, frame, length);
}

int net_poll_devices(void)
{
    int polled = 0;
    for (size_t i = 0; i < g_device_count; ++i)
    {
        struct net_device *dev = g_devices[i];
        if (!dev || !dev->ops || !dev->ops->poll)
            continue;
        int rc = dev->ops->poll(dev);
        if (rc > 0)
            polled += rc;
    }
    return polled;
}

size_t net_device_count(void)
{
    return g_device_count;
}

void net_wait_tick(void)
{
    __asm__ __volatile__("sti" ::: "memory");
    process_sleep(1);
}

struct net_device *net_get_device(size_t index)
{
    if (index >= g_device_count)
        return NULL;
    return g_devices[index];
}

static void net_status_text(char *buf, size_t cap, size_t *pos, const char *text)
{
    if (!text)
        return;
    while (*text && *pos + 1u < cap)
        buf[(*pos)++] = *text++;
}

static void net_status_ipv4(char *buf, size_t cap, size_t *pos, const uint8_t addr[4])
{
    char number[4];
    for (size_t i = 0; i < 4; ++i)
    {
        uint8_t value = addr[i];
        size_t digits = 0;
        if (value == 0)
        {
            number[digits++] = '0';
        }
        else
        {
            char rev[4];
            size_t ri = 0;
            while (value > 0 && ri < sizeof(rev))
            {
                rev[ri++] = (char)('0' + (value % 10u));
                value = (uint8_t)(value / 10u);
            }
            while (ri > 0 && digits < sizeof(number))
                number[digits++] = rev[--ri];
        }
        for (size_t d = 0; d < digits && *pos + 1u < cap; ++d)
            buf[(*pos)++] = number[d];
        if (i < 3 && *pos + 1u < cap)
            buf[(*pos)++] = '.';
    }
}

static void net_status_hex_byte(char *buf, size_t cap, size_t *pos, uint8_t value)
{
    static const char hex[] = "0123456789ABCDEF";
    if (*pos + 1u < cap)
        buf[(*pos)++] = hex[(value >> 4) & 0xFu];
    if (*pos + 1u < cap)
        buf[(*pos)++] = hex[value & 0xFu];
}

size_t net_format_status(char *buf, size_t cap)
{
    if (!buf || cap == 0)
        return 0;
    size_t pos = 0;
    struct net_device *dev = net_get_device(0);
    if (!dev)
    {
        net_status_text(buf, cap, &pos, "Interface : none\n");
        buf[pos] = '\0';
        return pos;
    }

    net_status_text(buf, cap, &pos, "Interface : ");
    net_status_text(buf, cap, &pos, dev->name);
    net_status_text(buf, cap, &pos, "\nMAC       : ");
    for (size_t i = 0; i < 6; ++i)
    {
        net_status_hex_byte(buf, cap, &pos, dev->mac[i]);
        if (i < 5 && pos + 1u < cap)
            buf[pos++] = ':';
    }
    net_status_text(buf, cap, &pos, "\nLink      : ");
    net_status_text(buf, cap, &pos, e1000_link_up() ? "up" : "down");
    net_status_text(buf, cap, &pos, "\nDriver    : ");
    net_status_text(buf, cap, &pos, e1000_present() ? "e1000 (PCI net0)" : "none");

    uint8_t ip[4];
    uint8_t mask[4];
    uint8_t gateway[4];
    uint8_t dns[4];
    ipv4_get_address(ip);
    ipv4_get_netmask(mask);
    ipv4_get_gateway(gateway);
    dns_get_server(dns);

    net_status_text(buf, cap, &pos, "\nIPv4      : ");
    net_status_ipv4(buf, cap, &pos, ip);
    net_status_text(buf, cap, &pos, "\nNetmask   : ");
    net_status_ipv4(buf, cap, &pos, mask);
    net_status_text(buf, cap, &pos, "\nGateway   : ");
    net_status_ipv4(buf, cap, &pos, gateway);
    net_status_text(buf, cap, &pos, "\nDNS       : ");
    net_status_ipv4(buf, cap, &pos, dns);
    net_status_text(buf, cap, &pos, "\nDHCP      : ");
    net_status_text(buf, cap, &pos, dhcp_is_configured() ? "configured" : "not configured");
    if (pos + 1u < cap)
        buf[pos++] = '\n';
    buf[pos] = '\0';
    return pos;
}
