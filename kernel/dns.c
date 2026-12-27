#define KLOG_TAG "dns"
#include "dns.h"

#include "arp.h"
#include "ipv4.h"
#include "klog.h"
#include "pit.h"
#include "string.h"
#include "udp.h"

#define DNS_CACHE_CAPACITY   8u
#define DNS_PACKET_MAX       512u
#define DNS_TYPE_A           1u
#define DNS_CLASS_IN         1u
#define DNS_TTL_MIN_TICKS    (60u * 250u)
#define DNS_TTL_MAX_TICKS    (3600u * 250u)

struct dns_cache_entry
{
    int valid;
    char name[64];
    uint8_t ip[4];
    uint64_t expires;
};

static struct dns_cache_entry g_dns_cache[DNS_CACHE_CAPACITY];
static uint8_t g_dns_server[4] = { 10u, 2u, 2u, 3u }; /* QEMU slirp default */
static uint16_t g_dns_next_id = 0x1234u;

void dns_set_server(const uint8_t addr[4])
{
    if (!addr)
        return;
    for (size_t i = 0; i < 4; ++i)
        g_dns_server[i] = addr[i];
}

void dns_get_server(uint8_t out[4])
{
    if (!out)
        return;
    for (size_t i = 0; i < 4; ++i)
        out[i] = g_dns_server[i];
}

void dns_cache_clear(void)
{
    for (size_t i = 0; i < DNS_CACHE_CAPACITY; ++i)
        g_dns_cache[i].valid = 0;
}

size_t dns_cache_count(void)
{
    size_t count = 0;
    uint64_t now = get_ticks();
    for (size_t i = 0; i < DNS_CACHE_CAPACITY; ++i)
    {
        if (g_dns_cache[i].valid && now < g_dns_cache[i].expires)
            ++count;
    }
    return count;
}

int dns_parse_ipv4_literal(const char *text, uint8_t out[4])
{
    if (!text || !out)
        return 0;
    uint32_t value = 0;
    int segment = 0;
    int digits = 0;
    const char *p = text;
    while (*p)
    {
        char c = *p++;
        if (c == '.')
        {
            if (segment >= 3 || digits == 0 || value > 255u)
                return 0;
            out[segment++] = (uint8_t)value;
            value = 0;
            digits = 0;
            continue;
        }
        if (c < '0' || c > '9')
            return 0;
        value = value * 10u + (uint32_t)(c - '0');
        if (value > 255u)
            return 0;
        ++digits;
    }
    if (segment != 3 || digits == 0)
        return 0;
    out[segment] = (uint8_t)value;
    return 1;
}

static int dns_cache_lookup(const char *name, uint8_t out[4])
{
    uint64_t now = get_ticks();
    for (size_t i = 0; i < DNS_CACHE_CAPACITY; ++i)
    {
        struct dns_cache_entry *e = &g_dns_cache[i];
        if (!e->valid)
            continue;
        if (now >= e->expires)
        {
            e->valid = 0;
            continue;
        }
        if (strcmp(e->name, name) == 0)
        {
            memcpy(out, e->ip, 4);
            return 1;
        }
    }
    return 0;
}

static void dns_cache_store(const char *name, const uint8_t ip[4], uint32_t ttl_ticks)
{
    size_t target = DNS_CACHE_CAPACITY;
    uint64_t oldest = (uint64_t)-1;
    size_t oldest_idx = 0;
    for (size_t i = 0; i < DNS_CACHE_CAPACITY; ++i)
    {
        struct dns_cache_entry *e = &g_dns_cache[i];
        if (e->valid && strcmp(e->name, name) == 0)
        {
            target = i;
            break;
        }
        if (!e->valid && target == DNS_CACHE_CAPACITY)
            target = i;
        if (e->valid && e->expires < oldest)
        {
            oldest = e->expires;
            oldest_idx = i;
        }
    }
    if (target == DNS_CACHE_CAPACITY)
        target = oldest_idx;

    struct dns_cache_entry *e = &g_dns_cache[target];
    e->valid = 1;
    size_t pos = 0;
    while (name[pos] && pos + 1 < sizeof(e->name))
    {
        e->name[pos] = name[pos];
        ++pos;
    }
    e->name[pos] = '\0';
    memcpy(e->ip, ip, 4);
    e->expires = get_ticks() + ttl_ticks;
}

static uint16_t read_be16(const uint8_t *data)
{
    return (uint16_t)((data[0] << 8) | data[1]);
}

static void write_be16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)((value >> 8) & 0xFFu);
    data[1] = (uint8_t)(value & 0xFFu);
}

static size_t dns_skip_name(const uint8_t *pkt, size_t len, size_t offset)
{
    /* Returns the offset just past the name in the original stream.
     * Compression pointers are followed for validation but the returned
     * offset stays right after the pointer's first occurrence. */
    size_t next = offset;
    int jumped = 0;
    size_t guard = 0;
    while (offset < len && guard++ < 128u)
    {
        uint8_t label_len = pkt[offset];
        if (label_len == 0)
            return jumped ? next : offset + 1u;
        if ((label_len & 0xC0u) == 0xC0u)
        {
            if (offset + 1u >= len)
                return len;
            if (!jumped)
            {
                next = offset + 2u;
                jumped = 1;
            }
            offset = ((size_t)(label_len & 0x3Fu) << 8) | pkt[offset + 1u];
            continue;
        }
        offset += 1u + label_len;
    }
    return len;
}

static int dns_parse_answer(const uint8_t *pkt, size_t len, uint16_t expect_id, uint8_t out[4],
                            uint32_t *ttl_out)
{
    if (len < 12)
        return -1;
    if (read_be16(pkt) != expect_id)
        return -1;
    if ((pkt[2] & 0x80u) == 0)
        return -1; /* QR=0: not a response */
    uint16_t qd = read_be16(pkt + 4);
    uint16_t an = read_be16(pkt + 6);
    if (an == 0)
        return -1;

    size_t offset = 12;
    for (uint16_t i = 0; i < qd; ++i)
    {
        offset = dns_skip_name(pkt, len, offset);
        if (offset + 4u > len)
            return -1;
        offset += 4;
    }
    for (uint16_t i = 0; i < an; ++i)
    {
        offset = dns_skip_name(pkt, len, offset);
        if (offset + 10u > len)
            return -1;
        uint16_t type = read_be16(pkt + offset);
        uint16_t cls = read_be16(pkt + offset + 2);
        uint32_t ttl = ((uint32_t)read_be16(pkt + offset + 4) << 16) | read_be16(pkt + offset + 6);
        uint16_t rdlen = read_be16(pkt + offset + 8);
        offset += 10;
        if (offset + rdlen > len)
            return -1;
        if (type == DNS_TYPE_A && cls == DNS_CLASS_IN && rdlen == 4)
        {
            memcpy(out, pkt + offset, 4);
            if (ttl_out)
                *ttl_out = ttl;
            return 0;
        }
        offset += rdlen;
    }
    return -1;
}

static int dns_build_query(uint8_t *pkt, size_t cap, const char *name, uint16_t id)
{
    if (cap < 12 + 2)
        return -1;
    memset(pkt, 0, 12);
    write_be16(pkt, id);
    write_be16(pkt + 2, 0x0100u); /* RD */
    write_be16(pkt + 4, 1u);      /* QDCOUNT */

    size_t pos = 12;
    const char *p = name;
    while (*p)
    {
        const char *dot = p;
        size_t label_len = 0;
        while (dot[label_len] && dot[label_len] != '.')
            ++label_len;
        if (label_len == 0 || label_len > 63 || pos + 1u + label_len + 5u > cap)
            return -1;
        pkt[pos++] = (uint8_t)label_len;
        for (size_t i = 0; i < label_len; ++i)
            pkt[pos++] = (uint8_t)p[i];
        p += label_len;
        if (*p == '.')
            ++p;
    }
    pkt[pos++] = 0;
    write_be16(pkt + pos, (uint16_t)DNS_TYPE_A);
    write_be16(pkt + pos + 2, (uint16_t)DNS_CLASS_IN);
    pos += 4;
    return (int)pos;
}

int dns_resolve_ex(struct net_device *dev, const char *name, uint8_t out_ip[4],
                   uint32_t timeout_ticks, int *from_cache)
{
    if (from_cache)
        *from_cache = 0;
    if (!dev || !name || !out_ip || name[0] == '\0')
        return -1;

    if (dns_parse_ipv4_literal(name, out_ip))
        return 0;

    if (dns_cache_lookup(name, out_ip))
    {
        if (from_cache)
            *from_cache = 1;
        klog_info("dns: cache hit");
        return 0;
    }

    uint8_t query[DNS_PACKET_MAX];
    uint8_t response[DNS_PACKET_MAX];
    uint16_t id = (uint16_t)((uint32_t)get_ticks() ^ (g_dns_next_id += 0x9E37u));
    int qlen = dns_build_query(query, sizeof(query), name, id);
    if (qlen < 0)
        return -1;

    for (int attempt = 0; attempt < 3; ++attempt)
    {
        udp_clear_pending();
        int rc = udp_send(dev, g_dns_server, DNS_SRC_PORT, DNS_DEFAULT_PORT, query, (size_t)qlen);
        uint64_t deadline = get_ticks() + (timeout_ticks / 3u + 1u);
        while (rc == 1 || get_ticks() < deadline)
        {
            if (rc == 1)
            {
                /* ARP pending: retry the send once the gateway resolves. */
                uint8_t mac[6];
                uint8_t gw[4];
                ipv4_get_gateway(gw);
                if (arp_cache_lookup(dev, g_dns_server, mac) || arp_cache_lookup(dev, gw, mac))
                    rc = udp_send(dev, g_dns_server, DNS_SRC_PORT, DNS_DEFAULT_PORT, query, (size_t)qlen);
            }
            net_poll_devices();
            uint16_t sport = 0;
            uint16_t dport = 0;
            uint8_t src[4];
            size_t rlen = 0;
            if (udp_take_datagram(&sport, &dport, src, response, sizeof(response), &rlen))
            {
                if (dport != DNS_SRC_PORT)
                    continue;
                uint32_t ttl = 60;
                if (dns_parse_answer(response, rlen, id, out_ip, &ttl) == 0)
                {
                    uint64_t ttl_ticks = (uint64_t)ttl * 250u;
                    if (ttl_ticks < DNS_TTL_MIN_TICKS)
                        ttl_ticks = DNS_TTL_MIN_TICKS;
                    if (ttl_ticks > DNS_TTL_MAX_TICKS)
                        ttl_ticks = DNS_TTL_MAX_TICKS;
                    dns_cache_store(name, out_ip, (uint32_t)ttl_ticks);
                    return 0;
                }
            }
            if (rc < 0)
                break;
            net_wait_tick();
        }
        if (rc < 0 && attempt == 2)
            return -1;
    }
    return -1;
}

int dns_resolve(struct net_device *dev, const char *name, uint8_t out_ip[4],
                uint32_t timeout_ticks)
{
    return dns_resolve_ex(dev, name, out_ip, timeout_ticks, NULL);
}
