#define KLOG_TAG "dhcp"
#include "dhcp.h"

#include "dns.h"
#include "ipv4.h"
#include "klog.h"
#include "pit.h"
#include "string.h"
#include "udp.h"

#define DHCP_CLIENT_PORT 68u
#define DHCP_SERVER_PORT 67u
#define DHCP_PACKET_SIZE 300u
#define DHCP_OPTION_END  255u
#define DHCP_XID_SEED    0x706F726Fu /* "proo" */

static int g_dhcp_configured;

static uint32_t read_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static void write_be32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)((value >> 24) & 0xFFu);
    data[1] = (uint8_t)((value >> 16) & 0xFFu);
    data[2] = (uint8_t)((value >> 8) & 0xFFu);
    data[3] = (uint8_t)(value & 0xFFu);
}

static size_t dhcp_build(uint8_t *pkt, size_t cap, const struct net_device *dev,
                         uint32_t xid, uint8_t msg_type,
                         const uint8_t requested_ip[4], const uint8_t server_ip[4])
{
    if (cap < 240 + 16)
        return 0;
    memset(pkt, 0, cap);
    pkt[0] = 1; /* BOOTREQUEST */
    pkt[1] = 1; /* Ethernet */
    pkt[2] = 6; /* MAC len */
    write_be32(pkt + 4, xid);
    pkt[10] = 0x80u; /* broadcast reply hoped for */
    memcpy(pkt + 28, dev->mac, 6);
    write_be32(pkt + 236, 0x63825363u); /* magic cookie */

    size_t pos = 240;
    pkt[pos++] = 53u;
    pkt[pos++] = 1u;
    pkt[pos++] = msg_type;
    if (requested_ip)
    {
        pkt[pos++] = 50u;
        pkt[pos++] = 4u;
        memcpy(pkt + pos, requested_ip, 4);
        pos += 4;
    }
    if (server_ip)
    {
        pkt[pos++] = 54u;
        pkt[pos++] = 4u;
        memcpy(pkt + pos, server_ip, 4);
        pos += 4;
    }
    pkt[pos++] = 55u;
    pkt[pos++] = 3u;
    pkt[pos++] = 1u;
    pkt[pos++] = 3u;
    pkt[pos++] = 6u;
    pkt[pos++] = (uint8_t)DHCP_OPTION_END;
    return pos;
}

struct dhcp_offer
{
    uint8_t type;
    uint8_t yiaddr[4];
    uint8_t server[4];
    uint8_t netmask[4];
    uint8_t gateway[4];
    uint8_t dns[4];
    int have_mask;
    int have_gateway;
    int have_dns;
    int have_server;
};

static int dhcp_parse(const uint8_t *pkt, size_t len, uint32_t expect_xid,
                      struct dhcp_offer *out)
{
    if (len < 240 || pkt[0] != 2)
        return -1;
    if (read_be32(pkt + 4) != expect_xid)
        return -1;
    if (read_be32(pkt + 236) != 0x63825363u)
        return -1;

    memset(out, 0, sizeof(*out));
    memcpy(out->yiaddr, pkt + 16, 4);

    size_t pos = 240;
    while (pos + 1 < len)
    {
        uint8_t opt = pkt[pos++];
        if (opt == 0)
            continue;
        if (opt == DHCP_OPTION_END)
            break;
        if (pos >= len)
            return -1;
        uint8_t olen = pkt[pos++];
        if (pos + olen > len)
            return -1;
        const uint8_t *val = pkt + pos;
        switch (opt)
        {
            case 53u:
                if (olen >= 1)
                    out->type = val[0];
                break;
            case 54u:
                if (olen >= 4)
                {
                    memcpy(out->server, val, 4);
                    out->have_server = 1;
                }
                break;
            case 1u:
                if (olen >= 4)
                {
                    memcpy(out->netmask, val, 4);
                    out->have_mask = 1;
                }
                break;
            case 3u:
                if (olen >= 4)
                {
                    memcpy(out->gateway, val, 4);
                    out->have_gateway = 1;
                }
                break;
            case 6u:
                if (olen >= 4)
                {
                    memcpy(out->dns, val, 4);
                    out->have_dns = 1;
                }
                break;
            default:
                break;
        }
        pos += olen;
    }
    return out->type == 2 || out->type == 5 ? 0 : -1;
}

static int dhcp_wait_for(struct net_device *dev, uint32_t xid, uint8_t want_type,
                         struct dhcp_offer *out, uint64_t deadline)
{
    static uint8_t pkt[1024];
    while (get_ticks() < deadline)
    {
        net_poll_devices();
        uint16_t sport = 0;
        uint16_t dport = 0;
        uint8_t src[4];
        size_t len = 0;
        if (udp_take_datagram(&sport, &dport, src, pkt, sizeof(pkt), &len))
        {
            (void)sport;
            (void)src;
            if (dport != DHCP_CLIENT_PORT)
                continue;
            if (dhcp_parse(pkt, len, xid, out) == 0 && out->type == want_type)
                return 0;
        }
        net_wait_tick();
    }
    (void)dev;
    return -1;
}

int dhcp_is_configured(void)
{
    return g_dhcp_configured;
}

int dhcp_discover(struct net_device *dev, uint32_t timeout_ticks)
{
    if (!dev)
        return -1;

    static const uint8_t broadcast[4] = { 255u, 255u, 255u, 255u };
    uint8_t pkt[DHCP_PACKET_SIZE];
    uint32_t xid = (DHCP_XID_SEED ^ (uint32_t)get_ticks() ^
                    ((uint32_t)dev->mac[3] << 8)) | (uint32_t)dev->mac[5];
    uint64_t overall_deadline = get_ticks() + timeout_ticks;

    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if (get_ticks() >= overall_deadline)
            break;

        udp_clear_pending();
        size_t len = dhcp_build(pkt, sizeof(pkt), dev, xid, 1u, NULL, NULL);
        if (len == 0)
            return -1;
        if (udp_send(dev, broadcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, pkt, len) < 0)
            return -1;

        struct dhcp_offer offer;
        uint64_t offer_deadline = get_ticks() + timeout_ticks / 3u + 1u;
        if (offer_deadline > overall_deadline)
            offer_deadline = overall_deadline;
        if (dhcp_wait_for(dev, xid, 2u, &offer, offer_deadline) < 0)
            continue;

        /* REQUEST the offered address. */
        udp_clear_pending();
        len = dhcp_build(pkt, sizeof(pkt), dev, xid, 3u, offer.yiaddr,
                         offer.have_server ? offer.server : NULL);
        if (udp_send(dev, broadcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, pkt, len) < 0)
            return -1;

        struct dhcp_offer ack;
        uint64_t ack_deadline = get_ticks() + timeout_ticks / 3u + 1u;
        if (ack_deadline > overall_deadline)
            ack_deadline = overall_deadline;
        if (dhcp_wait_for(dev, xid, 5u, &ack, ack_deadline) < 0)
            continue;

        ipv4_set_address(ack.yiaddr);
        if (ack.have_mask)
            ipv4_set_netmask(ack.netmask);
        if (ack.have_gateway)
            ipv4_set_gateway(ack.gateway);
        if (ack.have_dns)
            dns_set_server(ack.dns);
        g_dhcp_configured = 1;
        klog_info("dhcp: lease acquired (local IPv4 installed)");
        return 0;
    }

    klog_warn("dhcp: no lease (timeout)");
    return -1;
}
