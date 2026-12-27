#define KLOG_TAG "tcp"
#include "tcp.h"

#include "arp.h"
#include "ipv4.h"
#include "klog.h"
#include "paging.h"
#include "pit.h"
#include "string.h"

#define TCP_FLAG_FIN 0x01u
#define TCP_FLAG_SYN 0x02u
#define TCP_FLAG_RST 0x04u
#define TCP_FLAG_PSH 0x08u
#define TCP_FLAG_ACK 0x10u

#define TCP_STATE_CLOSED     0
#define TCP_STATE_SYN_SENT   1
#define TCP_STATE_ESTABLISHED 2
#define TCP_STATE_CLOSE_WAIT 3
#define TCP_STATE_FIN_WAIT   4

struct tcp_header
{
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t data_offset;
    uint8_t flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed));

struct tcp_conn
{
    struct net_device *dev;
    int state;
    int rst_seen;
    int fin_seen;
    uint8_t remote_ip[4];
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    uint8_t *rx; /* drained into caller buffer by tcp_read_until_close */
    size_t rx_len;
    uint8_t *tx;
    size_t tx_len;
    uint64_t last_rx_tick;
};

static struct tcp_conn g_conn;
static uint8_t g_tx_packet[20 + TCP_MSS];

static uint16_t read_be16(const uint8_t *data)
{
    return (uint16_t)((data[0] << 8) | data[1]);
}

static void write_be16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)((value >> 8) & 0xFFu);
    data[1] = (uint8_t)(value & 0xFFu);
}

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

static uint16_t checksum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t tcp_checksum(const uint8_t src[4], const uint8_t dst[4],
                             const uint8_t *packet, size_t length)
{
    uint8_t tail[4];
    write_be16(tail, (uint16_t)length);
    tail[2] = 0;
    tail[3] = (uint8_t)IPV4_PROTO_TCP;

    uint32_t sum = 0;
    sum = checksum_step(sum, src, 4);
    sum = checksum_step(sum, dst, 4);
    sum = checksum_step(sum, tail, 4);
    sum = checksum_step(sum, packet, length);
    uint16_t result = checksum_finish(sum);
    return result == 0 ? 0xFFFFu : result;
}

int tcp_init(void)
{
    memset(&g_conn, 0, sizeof(g_conn));
    g_conn.state = TCP_STATE_CLOSED;
    return 0;
}

static void tcp_release_buffers(void)
{
    if (g_conn.rx)
    {
        paging_free_pages(g_conn.rx, TCP_RX_CAPACITY / PAGING_PAGE_SIZE);
        g_conn.rx = NULL;
    }
    if (g_conn.tx)
    {
        paging_free_pages(g_conn.tx, TCP_TX_CAPACITY / PAGING_PAGE_SIZE);
        g_conn.tx = NULL;
    }
    g_conn.rx_len = 0;
    g_conn.tx_len = 0;
}

static int tcp_send_segment(struct net_device *dev, uint8_t flags, uint32_t seq,
                            uint32_t ack, const uint8_t *payload, size_t length)
{
    if (!dev || length > TCP_MSS || (length > 0 && !payload))
        return -1;

    struct tcp_header *hdr = (struct tcp_header *)g_tx_packet;
    uint8_t local_ip[4];
    ipv4_get_address(local_ip);

    write_be16((uint8_t *)&hdr->src_port, g_conn.local_port);
    write_be16((uint8_t *)&hdr->dst_port, g_conn.remote_port);
    write_be32((uint8_t *)&hdr->seq, seq);
    write_be32((uint8_t *)&hdr->ack, (flags & TCP_FLAG_ACK) ? ack : 0);
    hdr->data_offset = 0x50u;
    hdr->flags = flags;
    write_be16((uint8_t *)&hdr->window, 8192u);
    hdr->checksum = 0;
    write_be16((uint8_t *)&hdr->urgent, 0);
    if (length > 0)
        memcpy(g_tx_packet + sizeof(struct tcp_header), payload, length);

    size_t total = sizeof(struct tcp_header) + length;
    uint16_t csum = tcp_checksum(local_ip, g_conn.remote_ip, g_tx_packet, total);
    write_be16((uint8_t *)&hdr->checksum, csum);

    int rc;
    do
    {
        rc = ipv4_send(dev, g_conn.remote_ip, (uint8_t)IPV4_PROTO_TCP, g_tx_packet, total);
        if (rc == 1)
        {
            /* ARP pending: poll until the reply lands in the cache. */
            uint64_t deadline = get_ticks() + 250u;
            uint8_t mac[6];
            while (get_ticks() < deadline && !arp_cache_lookup(dev, g_conn.remote_ip, mac) &&
                   !arp_cache_lookup(dev, g_conn.remote_ip, mac))
            {
                /* Off-link: cache is keyed by gateway, ipv4_send retries
                 * resolve itself; just poll a bounded while. */
                if (!arp_cache_lookup(dev, g_conn.remote_ip, mac))
                {
                    uint8_t gw[4];
                    ipv4_get_gateway(gw);
                    if (arp_cache_lookup(dev, gw, mac))
                        break;
                }
                net_poll_devices();
                net_wait_tick();
            }
        }
    } while (rc == 1);

    return rc;
}

static void tcp_send_ack(struct net_device *dev)
{
    (void)tcp_send_segment(dev, (uint8_t)TCP_FLAG_ACK, g_conn.snd_nxt, g_conn.rcv_nxt, NULL, 0);
}

int tcp_receive(struct net_device *dev, const uint8_t *packet, size_t length,
                const uint8_t src_ipv4[4], const uint8_t dst_ipv4[4])
{
    (void)dst_ipv4;
    if (!packet || length < sizeof(struct tcp_header))
        return -1;

    const struct tcp_header *hdr = (const struct tcp_header *)packet;
    uint16_t src_port = read_be16((const uint8_t *)&hdr->src_port);
    uint16_t dst_port = read_be16((const uint8_t *)&hdr->dst_port);
    size_t header_len = (size_t)(hdr->data_offset >> 4) * 4u;
    if (header_len < sizeof(struct tcp_header) || header_len > length)
        return -1;

    if (g_conn.state == TCP_STATE_CLOSED || !g_conn.dev || g_conn.dev != dev)
    {
        /* No listener/client state: answer RST like a real stack. */
        if (src_ipv4 && g_conn.state == TCP_STATE_CLOSED && !g_conn.rx)
            klog_debug("tcp: segment for closed socket, dropping");
        return 0;
    }

    if (dst_port != g_conn.local_port || src_port != g_conn.remote_port)
        return 0;
    if (src_ipv4)
    {
        for (size_t i = 0; i < 4; ++i)
        {
            if (src_ipv4[i] != g_conn.remote_ip[i])
                return 0;
        }
    }

    uint32_t seq = read_be32((const uint8_t *)&hdr->seq);
    uint32_t ack = read_be32((const uint8_t *)&hdr->ack);
    uint8_t flags = hdr->flags;
    const uint8_t *payload = packet + header_len;
    size_t payload_len = length - header_len;

    g_conn.last_rx_tick = get_ticks();

    if (flags & TCP_FLAG_RST)
    {
        g_conn.rst_seen = 1;
        g_conn.state = TCP_STATE_CLOSED;
        klog_warn("tcp: connection reset by peer");
        return 0;
    }

    if (g_conn.state == TCP_STATE_SYN_SENT)
    {
        if ((flags & (TCP_FLAG_SYN | TCP_FLAG_ACK)) != (TCP_FLAG_SYN | TCP_FLAG_ACK))
            return 0;
        if (ack != g_conn.snd_nxt)
            return 0;
        g_conn.rcv_nxt = seq + 1u;
        g_conn.snd_una = ack;
        g_conn.state = TCP_STATE_ESTABLISHED;
        tcp_send_ack(dev);
        return 0;
    }

    if ((flags & TCP_FLAG_ACK) && (int32_t)(ack - g_conn.snd_una) > 0 &&
        (int32_t)(ack - g_conn.snd_nxt) <= 0)
        g_conn.snd_una = ack;

    if (g_conn.state == TCP_STATE_ESTABLISHED || g_conn.state == TCP_STATE_FIN_WAIT ||
        g_conn.state == TCP_STATE_CLOSE_WAIT)
    {
        /* Trim already-received prefix, drop out-of-order (peer retransmits). */
        size_t skip = 0;
        if ((int32_t)(seq - g_conn.rcv_nxt) < 0)
            skip = (size_t)(g_conn.rcv_nxt - seq);
        if (seq == g_conn.rcv_nxt || skip > 0)
        {
            size_t copy_len = payload_len > skip ? payload_len - skip : 0;
            if (copy_len > 0 && g_conn.rx)
            {
                size_t room = g_conn.rx_len < TCP_RX_CAPACITY ? TCP_RX_CAPACITY - g_conn.rx_len : 0;
                if (copy_len > room)
                    copy_len = room;
                memcpy(g_conn.rx + g_conn.rx_len, payload + skip, copy_len);
                g_conn.rx_len += copy_len;
                g_conn.rcv_nxt += (uint32_t)copy_len;
            }
            else if (copy_len > 0)
            {
                g_conn.rcv_nxt += (uint32_t)copy_len;
            }
        }

        if (flags & TCP_FLAG_FIN)
        {
            /* FIN occupies one sequence number after any payload. */
            uint32_t fin_seq = seq + (uint32_t)payload_len;
            if ((int32_t)(fin_seq - g_conn.rcv_nxt) <= 0)
            {
                g_conn.rcv_nxt = fin_seq + 1u;
                g_conn.fin_seen = 1;
                if (g_conn.state == TCP_STATE_ESTABLISHED)
                    g_conn.state = TCP_STATE_CLOSE_WAIT;
                tcp_send_ack(dev);
                return 0;
            }
        }

        if (payload_len > 0 || (flags & TCP_FLAG_PSH))
            tcp_send_ack(dev);
    }

    return 0;
}

int tcp_connect(struct net_device *dev, const uint8_t dst_ipv4[4], uint16_t dst_port,
                uint16_t local_port, uint32_t timeout_ticks)
{
    if (!dev || !dst_ipv4 || dst_port == 0 || local_port == 0)
        return -1;
    if (g_conn.state != TCP_STATE_CLOSED)
        tcp_close(dev);

    tcp_release_buffers();
    g_conn.rx = (uint8_t *)paging_alloc_pages(TCP_RX_CAPACITY / PAGING_PAGE_SIZE);
    g_conn.tx = (uint8_t *)paging_alloc_pages(TCP_TX_CAPACITY / PAGING_PAGE_SIZE);
    if (!g_conn.rx || !g_conn.tx)
    {
        tcp_release_buffers();
        return -1;
    }

    memset(&g_conn.remote_ip, 0, sizeof(g_conn.remote_ip));
    memcpy(g_conn.remote_ip, dst_ipv4, sizeof(g_conn.remote_ip));
    g_conn.dev = dev;
    g_conn.local_port = local_port;
    g_conn.remote_port = dst_port;
    g_conn.rst_seen = 0;
    g_conn.fin_seen = 0;

    uint32_t tick = (uint32_t)get_ticks();
    if (tick == 0)
        tick = 1;
    uint32_t isn = (tick * 2654435761u) ^ ((uint32_t)local_port << 16) ^ (uint32_t)dst_port;
    g_conn.snd_una = isn;
    g_conn.snd_nxt = isn + 1u;
    g_conn.rcv_nxt = 0;
    g_conn.state = TCP_STATE_SYN_SENT;
    g_conn.last_rx_tick = get_ticks();

    uint64_t deadline = get_ticks() + timeout_ticks;
    uint64_t next_syn = 0;
    while (get_ticks() < deadline)
    {
        if (g_conn.rst_seen)
            return -1;
        if (g_conn.state == TCP_STATE_ESTABLISHED)
            return 0;
        if (get_ticks() >= next_syn)
        {
            if (tcp_send_segment(dev, (uint8_t)TCP_FLAG_SYN, isn, 0, NULL, 0) < 0)
                return -1;
            next_syn = get_ticks() + 250u;
        }
        net_poll_devices();
        if (g_conn.state == TCP_STATE_ESTABLISHED)
            return 0;
        net_wait_tick();
    }
    return -1;
}

int tcp_send_all(struct net_device *dev, const uint8_t *data, size_t length,
                 uint32_t timeout_ticks)
{
    if (!dev || !data || length == 0 || length > TCP_TX_CAPACITY)
        return -1;
    if (g_conn.state != TCP_STATE_ESTABLISHED || !g_conn.tx)
        return -1;

    memcpy(g_conn.tx, data, length);
    g_conn.tx_len = length;
    uint32_t base = g_conn.snd_nxt;
    uint32_t end = base + (uint32_t)length;

    size_t offset = 0;
    while (offset < length)
    {
        size_t chunk = length - offset;
        if (chunk > TCP_MSS)
            chunk = TCP_MSS;
        uint32_t seq = base + (uint32_t)offset;
        if (tcp_send_segment(dev, (uint8_t)(TCP_FLAG_PSH | TCP_FLAG_ACK), seq,
                             g_conn.rcv_nxt, data + offset, chunk) < 0)
            return -1;
        offset += chunk;
    }
    g_conn.snd_nxt = end;

    uint64_t deadline = get_ticks() + timeout_ticks;
    uint64_t next_rexmit = get_ticks() + 250u;
    while ((int32_t)(g_conn.snd_una - end) < 0)
    {
        if (g_conn.rst_seen || g_conn.state == TCP_STATE_CLOSED)
            return -1;
        if (get_ticks() >= deadline)
            return -1;
        if (get_ticks() >= next_rexmit)
        {
            size_t start_offset = (size_t)(g_conn.snd_una - base);
            uint32_t sent = g_conn.snd_una;
            while (sent < end)
            {
                size_t chunk = length - start_offset;
                if (chunk > TCP_MSS)
                    chunk = TCP_MSS;
                if (tcp_send_segment(dev, (uint8_t)(TCP_FLAG_PSH | TCP_FLAG_ACK), sent,
                                     g_conn.rcv_nxt, g_conn.tx + start_offset, chunk) < 0)
                    return -1;
                sent += (uint32_t)chunk;
                start_offset += chunk;
            }
            next_rexmit = get_ticks() + 250u;
        }
        net_poll_devices();
        net_wait_tick();
    }
    return 0;
}

int tcp_read_until_close(struct net_device *dev, uint8_t *buf, size_t cap,
                         size_t *out_len, uint32_t idle_timeout_ticks,
                         uint32_t total_timeout_ticks)
{
    if (!dev || !buf || cap == 0)
        return -1;

    uint64_t start = get_ticks();
    uint64_t total_deadline = start + total_timeout_ticks;
    size_t produced = 0;

    for (;;)
    {
        net_poll_devices();

        while (g_conn.rx_len > 0 && produced < cap - 1u)
        {
            size_t chunk = g_conn.rx_len;
            if (chunk > cap - 1u - produced)
                chunk = cap - 1u - produced;
            memcpy(buf + produced, g_conn.rx, chunk);
            produced += chunk;
            g_conn.rx_len -= chunk;
            if (g_conn.rx_len > 0)
                memmove(g_conn.rx, g_conn.rx + chunk, g_conn.rx_len);
        }
        buf[produced] = '\0';
        if (out_len)
            *out_len = produced;

        if (g_conn.rst_seen)
            return produced > 0 ? 1 : -1;
        if (g_conn.fin_seen || g_conn.state == TCP_STATE_CLOSE_WAIT)
            return 0;

        uint64_t now = get_ticks();
        if (now >= total_deadline)
            return 1;
        if (now - g_conn.last_rx_tick >= idle_timeout_ticks && produced > 0)
            return 1;
        if (now - g_conn.last_rx_tick >= idle_timeout_ticks && produced == 0 &&
            g_conn.state == TCP_STATE_ESTABLISHED && now - start >= idle_timeout_ticks)
            return 1;

        net_wait_tick();
    }
}

void tcp_close(struct net_device *dev)
{
    if (dev && g_conn.state == TCP_STATE_ESTABLISHED)
    {
        uint32_t seq = g_conn.snd_nxt;
        g_conn.state = TCP_STATE_FIN_WAIT;
        (void)tcp_send_segment(dev, (uint8_t)(TCP_FLAG_FIN | TCP_FLAG_ACK), seq,
                               g_conn.rcv_nxt, NULL, 0);
        g_conn.snd_nxt = seq + 1u;
        uint64_t deadline = get_ticks() + 500u;
        while (get_ticks() < deadline && !g_conn.fin_seen && !g_conn.rst_seen)
        {
            net_poll_devices();
            net_wait_tick();
            if ((int32_t)(g_conn.rcv_nxt - 1u - (seq + 1u)) >= 0 && g_conn.fin_seen)
                break;
        }
        if (g_conn.fin_seen)
            tcp_send_ack(dev);
    }
    else if (dev && (g_conn.state == TCP_STATE_CLOSE_WAIT || g_conn.state == TCP_STATE_FIN_WAIT))
    {
        tcp_send_ack(dev);
    }

    g_conn.state = TCP_STATE_CLOSED;
    g_conn.dev = NULL;
    tcp_release_buffers();
}

int tcp_is_established(void)
{
    return g_conn.state == TCP_STATE_ESTABLISHED || g_conn.state == TCP_STATE_CLOSE_WAIT;
}
