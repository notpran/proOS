#include "udp.h"

#include "ipv4.h"
#include "klog.h"
#include "paging.h"
#include "string.h"

struct udp_header
{
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed));

static uint8_t *g_pending_buf;
static size_t g_pending_len;
static uint16_t g_pending_src_port;
static uint16_t g_pending_dst_port;
static uint8_t g_pending_src[4];
static int g_pending_valid;

static uint16_t read_be16(const uint8_t *data)
{
    return (uint16_t)((data[0] << 8) | data[1]);
}

static void write_be16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)((value >> 8) & 0xFFu);
    data[1] = (uint8_t)(value & 0xFFu);
}

static uint32_t checksum_step(uint32_t sum, const uint8_t *data, size_t length)
{
    while (length > 1)
    {
        sum += (uint32_t)((data[0] << 8) | data[1]);
        data += 2;
        length -= 2;
    }
    if (length)
        sum += (uint32_t)(data[0] << 8);
    return sum;
}

static uint32_t checksum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint32_t)(uint16_t)~sum;
}

static uint16_t udp_checksum(const uint8_t src[4], const uint8_t dst[4],
                             const uint8_t *packet, size_t length)
{
    uint8_t pseudo_tail[4];
    write_be16(pseudo_tail, (uint16_t)length);
    pseudo_tail[2] = 0;
    pseudo_tail[3] = (uint8_t)IPV4_PROTO_UDP;

    uint32_t sum = 0;
    sum = checksum_step(sum, src, 4);
    sum = checksum_step(sum, dst, 4);
    sum = checksum_step(sum, pseudo_tail, 4);
    sum = checksum_step(sum, packet, length);
    uint16_t result = (uint16_t)checksum_finish(sum);
    return result == 0 ? 0xFFFFu : result;
}

int udp_init(void)
{
    g_pending_buf = NULL;
    g_pending_len = 0;
    g_pending_valid = 0;
    return 0;
}

void udp_clear_pending(void)
{
    g_pending_valid = 0;
    g_pending_len = 0;
}

int udp_receive(struct net_device *dev, const uint8_t *packet, size_t length,
                const uint8_t src_ipv4[4], const uint8_t dst_ipv4[4])
{
    (void)dev;
    if (!packet || length < sizeof(struct udp_header))
        return -1;

    const struct udp_header *hdr = (const struct udp_header *)packet;
    uint16_t udp_len = read_be16((const uint8_t *)&hdr->length);
    if (udp_len < sizeof(struct udp_header) || udp_len > length)
        return -1;

    if (g_pending_valid)
    {
        klog_warn("udp: pending datagram dropped (slot busy)");
        return 0;
    }

    size_t payload_len = (size_t)udp_len - sizeof(struct udp_header);
    if (payload_len > UDP_MAX_PAYLOAD)
        payload_len = UDP_MAX_PAYLOAD;

    if (!g_pending_buf)
    {
        /* One page, allocated through the paging allocator. */
        g_pending_buf = (uint8_t *)paging_alloc_pages(1);
        if (!g_pending_buf)
            return -1;
    }

    if (payload_len > 0)
        memcpy(g_pending_buf, packet + sizeof(struct udp_header), payload_len);
    g_pending_len = payload_len;
    g_pending_src_port = read_be16((const uint8_t *)&hdr->src_port);
    g_pending_dst_port = read_be16((const uint8_t *)&hdr->dst_port);
    if (src_ipv4)
        memcpy(g_pending_src, src_ipv4, sizeof(g_pending_src));
    else
        memset(g_pending_src, 0, sizeof(g_pending_src));
    (void)dst_ipv4;
    g_pending_valid = 1;
    return 0;
}

int udp_send(struct net_device *dev, const uint8_t dst_ipv4[4], uint16_t src_port,
             uint16_t dst_port, const uint8_t *payload, size_t length)
{
    if (!dev || !dst_ipv4 || (length > 0 && !payload) || length > UDP_MAX_PAYLOAD)
        return -1;

    static uint8_t packet[sizeof(struct udp_header) + UDP_MAX_PAYLOAD];
    struct udp_header *hdr = (struct udp_header *)packet;
    write_be16((uint8_t *)&hdr->src_port, src_port);
    write_be16((uint8_t *)&hdr->dst_port, dst_port);
    write_be16((uint8_t *)&hdr->length, (uint16_t)(sizeof(struct udp_header) + length));
    hdr->checksum = 0;
    if (length > 0)
        memcpy(packet + sizeof(struct udp_header), payload, length);

    uint8_t local[4];
    ipv4_get_address(local);
    uint16_t csum = udp_checksum(local, dst_ipv4, packet, sizeof(struct udp_header) + length);
    write_be16((uint8_t *)&hdr->checksum, csum);

    return ipv4_send(dev, dst_ipv4, (uint8_t)IPV4_PROTO_UDP, packet,
                     sizeof(struct udp_header) + length);
}

int udp_take_datagram(uint16_t *src_port, uint16_t *dst_port, uint8_t src_ipv4[4],
                      uint8_t *buf, size_t cap, size_t *out_len)
{
    if (!g_pending_valid || !g_pending_buf)
        return 0;
    if (!buf || cap == 0)
        return 0;

    /* Truncate oversized datagrams to the caller's buffer (and still
     * consume the slot) instead of wedging it forever. */
    size_t copy_len = g_pending_len < cap ? g_pending_len : cap;
    if (copy_len > 0)
        memcpy(buf, g_pending_buf, copy_len);
    if (out_len)
        *out_len = copy_len;
    if (src_port)
        *src_port = g_pending_src_port;
    if (dst_port)
        *dst_port = g_pending_dst_port;
    if (src_ipv4)
        memcpy(src_ipv4, g_pending_src, sizeof(g_pending_src));

    g_pending_valid = 0;
    g_pending_len = 0;
    return 1;
}
