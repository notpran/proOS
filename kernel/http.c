#define KLOG_TAG "http"
#include "http.h"

#include "dhcp.h"
#include "dns.h"
#include "ipv4.h"
#include "klog.h"
#include "paging.h"
#include "pit.h"
#include "string.h"
#include "tcp.h"

#define HTTP_URL_MAX        128u
#define HTTP_HOST_MAX       64u
#define HTTP_PATH_MAX       96u
#define HTTP_LOCAL_PORT     49152u
#define HTTP_CONNECT_TICKS  (10u * 250u)
#define HTTP_READ_IDLE_TICKS (5u * 250u)
#define HTTP_READ_TOTAL_TICKS (30u * 250u)
#define HTTP_CACHE_DEFAULT_TTL_TICKS (60u * 250u)

struct http_cache_entry
{
    int valid;
    char url[HTTP_URL_MAX];
    int status;
    size_t len;
    uint64_t expires;
    uint8_t *body; /* paging_alloc_pages(), HTTP_CACHE_BODY_MAX bytes */
};

static struct http_cache_entry g_http_cache[HTTP_CACHE_CAPACITY];
static size_t g_http_hits;

void http_cache_clear(void)
{
    for (size_t i = 0; i < HTTP_CACHE_CAPACITY; ++i)
    {
        struct http_cache_entry *e = &g_http_cache[i];
        if (e->body)
        {
            paging_free_pages(e->body, HTTP_CACHE_BODY_MAX / PAGING_PAGE_SIZE);
            e->body = NULL;
        }
        e->valid = 0;
        e->len = 0;
        e->status = 0;
    }
    g_http_hits = 0;
}

size_t http_cache_count(void)
{
    size_t count = 0;
    uint64_t now = get_ticks();
    for (size_t i = 0; i < HTTP_CACHE_CAPACITY; ++i)
    {
        if (g_http_cache[i].valid && now < g_http_cache[i].expires)
            ++count;
    }
    return count;
}

size_t http_cache_hits(void)
{
    return g_http_hits;
}

static int str_case_equal_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
    }
    return 1;
}

static int http_cache_lookup(const char *url, uint8_t *body, size_t cap,
                             size_t *len_out, int *status_out)
{
    uint64_t now = get_ticks();
    for (size_t i = 0; i < HTTP_CACHE_CAPACITY; ++i)
    {
        struct http_cache_entry *e = &g_http_cache[i];
        if (!e->valid || !e->body)
            continue;
        if (now >= e->expires)
        {
            e->valid = 0;
            continue;
        }
        if (strcmp(e->url, url) == 0)
        {
            size_t copy = e->len < cap - 1u ? e->len : cap - 1u;
            memcpy(body, e->body, copy);
            body[copy] = '\0';
            if (len_out)
                *len_out = copy;
            if (status_out)
                *status_out = e->status;
            ++g_http_hits;
            return 1;
        }
    }
    return 0;
}

static void http_cache_store(const char *url, int status, const uint8_t *body,
                             size_t len, uint32_t ttl_ticks)
{
    if (status != 200 || len > HTTP_CACHE_BODY_MAX || ttl_ticks == 0)
        return;

    size_t target = HTTP_CACHE_CAPACITY;
    size_t oldest_idx = 0;
    uint64_t oldest = (uint64_t)-1;
    for (size_t i = 0; i < HTTP_CACHE_CAPACITY; ++i)
    {
        struct http_cache_entry *e = &g_http_cache[i];
        if (e->valid && strcmp(e->url, url) == 0)
        {
            target = i;
            break;
        }
        if (!e->valid && target == HTTP_CACHE_CAPACITY)
            target = i;
        if (e->valid && e->expires < oldest)
        {
            oldest = e->expires;
            oldest_idx = i;
        }
    }
    if (target == HTTP_CACHE_CAPACITY)
        target = oldest_idx;

    struct http_cache_entry *e = &g_http_cache[target];
    if (!e->body)
    {
        e->body = (uint8_t *)paging_alloc_pages(HTTP_CACHE_BODY_MAX / PAGING_PAGE_SIZE);
        if (!e->body)
            return;
    }
    size_t pos = 0;
    while (url[pos] && pos + 1 < sizeof(e->url))
    {
        e->url[pos] = url[pos];
        ++pos;
    }
    e->url[pos] = '\0';
    e->status = status;
    e->len = len;
    e->expires = get_ticks() + ttl_ticks;
    e->valid = 1;
    if (len > 0)
        memcpy(e->body, body, len);
}

struct parsed_url
{
    char host[HTTP_HOST_MAX];
    char path[HTTP_PATH_MAX];
    uint16_t port;
    int port_explicit;
};

static int http_parse_url(const char *url, struct parsed_url *out)
{
    if (!url || !out)
        return -1;
    const char *p = url;
    if (strncmp(p, "http://", 7) == 0)
        p += 7;
    else if (strncmp(p, "https://", 8) == 0)
        return -2;
    else if (strncmp(p, "http:", 5) == 0)
        return -1;

    out->port = 80;
    out->port_explicit = 0;
    out->path[0] = '/';
    out->path[1] = '\0';

    size_t hi = 0;
    while (*p && *p != '/' && *p != ':')
    {
        if (hi + 1 >= sizeof(out->host))
            return -1;
        out->host[hi++] = *p++;
    }
    out->host[hi] = '\0';
    if (hi == 0)
        return -1;

    if (*p == ':')
    {
        ++p;
        uint32_t port = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9')
        {
            port = port * 10u + (uint32_t)(*p - '0');
            if (port > 65535u)
                return -1;
            ++p;
            ++digits;
        }
        if (digits == 0 || port == 0)
            return -1;
        out->port = (uint16_t)port;
        out->port_explicit = 1;
    }

    if (*p == '/')
    {
        size_t pi = 0;
        while (*p && pi + 1 < sizeof(out->path))
            out->path[pi++] = *p++;
        out->path[pi] = '\0';
        if (*p)
            return -1;
    }
    else if (*p)
    {
        return -1;
    }
    return 0;
}

static int parse_status(const uint8_t *buf, size_t len)
{
    /* "HTTP/1.x NNN ..." */
    if (len < 12 || strncmp((const char *)buf, "HTTP/", 5) != 0)
        return -1;
    size_t i = 5;
    while (i < len && buf[i] != ' ')
        ++i;
    if (i >= len)
        return -1;
    ++i;
    int value = 0;
    int digits = 0;
    while (i < len && buf[i] >= '0' && buf[i] <= '9')
    {
        value = value * 10 + (buf[i] - '0');
        ++i;
        ++digits;
    }
    return digits == 3 ? value : -1;
}

static const uint8_t *find_header_end(const uint8_t *buf, size_t len, size_t *body_off)
{
    for (size_t i = 0; i + 3 < len; ++i)
    {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n')
        {
            *body_off = i + 4;
            return buf + i;
        }
    }
    for (size_t i = 0; i + 1 < len; ++i)
    {
        if (buf[i] == '\n' && buf[i + 1] == '\n')
        {
            *body_off = i + 2;
            return buf + i;
        }
    }
    return NULL;
}

static int header_value_int(const uint8_t *buf, size_t header_len, const char *name,
                            size_t name_len)
{
    for (size_t i = 0; i + name_len < header_len; ++i)
    {
        if (i != 0 && buf[i - 1] != '\n')
            continue;
        if (!str_case_equal_n((const char *)buf + i, name, name_len))
            continue;
        size_t j = i + name_len;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t'))
            ++j;
        if (j >= header_len || buf[j] != ':')
            continue;
        ++j;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t'))
            ++j;
        long value = 0;
        int digits = 0;
        while (j < header_len && buf[j] >= '0' && buf[j] <= '9')
        {
            value = value * 10 + (buf[j] - '0');
            ++j;
            ++digits;
        }
        return digits ? (int)value : -1;
    }
    return -1;
}

static void header_copy_value(const uint8_t *buf, size_t header_len,
                              const char *name, size_t name_len,
                              char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = '\0';
    for (size_t i = 0; i + name_len < header_len; ++i)
    {
        if (i != 0 && buf[i - 1] != '\n')
            continue;
        if (!str_case_equal_n((const char *)buf + i, name, name_len))
            continue;
        size_t j = i + name_len;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t'))
            ++j;
        if (j >= header_len || buf[j] != ':')
            continue;
        ++j;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t'))
            ++j;
        size_t k = 0;
        while (j < header_len && buf[j] != '\r' && buf[j] != '\n' && k + 1u < cap)
            out[k++] = (char)buf[j++];
        out[k] = '\0';
        return;
    }
}

static int header_has_token(const uint8_t *buf, size_t header_len, const char *name,
                            size_t name_len, const char *token)
{
    for (size_t i = 0; i + name_len < header_len; ++i)
    {
        if (i != 0 && buf[i - 1] != '\n')
            continue;
        if (!str_case_equal_n((const char *)buf + i, name, name_len))
            continue;
        size_t j = i + name_len;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t'))
            ++j;
        if (j >= header_len || buf[j] != ':')
            continue;
        ++j;
        size_t tlen = strlen(token);
        for (; j + tlen <= header_len; ++j)
        {
            if (str_case_equal_n((const char *)buf + j, token, tlen))
                return 1;
            if (buf[j] == '\n')
                break;
        }
        return 0;
    }
    return 0;
}

static uint32_t cache_ttl_from_headers(const uint8_t *buf, size_t header_len)
{
    int max_age = -1;
    const char *token = "max-age";
    size_t token_len = 7;
    for (size_t i = 0; i + token_len < header_len; ++i)
    {
        if (!str_case_equal_n((const char *)buf + i, token, token_len))
            continue;
        size_t j = i + token_len;
        while (j < header_len && (buf[j] == ' ' || buf[j] == '\t' || buf[j] == '='))
            ++j;
        long value = 0;
        int digits = 0;
        while (j < header_len && buf[j] >= '0' && buf[j] <= '9')
        {
            value = value * 10 + (buf[j] - '0');
            ++j;
            ++digits;
        }
        if (digits)
            max_age = (int)value;
        break;
    }
    uint64_t ticks;
    if (max_age == 0)
        return 0;
    if (max_age > 0)
    {
        ticks = (uint64_t)max_age * 250u;
        if (ticks > 3600ull * 250u)
            ticks = 3600ull * 250u;
        return (uint32_t)ticks;
    }
    return HTTP_CACHE_DEFAULT_TTL_TICKS;
}

static size_t dechunk_in_place(uint8_t *buf, size_t len)
{
    size_t src = 0;
    size_t dst = 0;
    while (src < len)
    {
        size_t size = 0;
        int digits = 0;
        while (src < len && buf[src] != '\r' && buf[src] != '\n')
        {
            char c = (char)buf[src];
            uint32_t digit;
            if (c >= '0' && c <= '9')
                digit = (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f')
                digit = (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                digit = (uint32_t)(c - 'A' + 10);
            else
                break;
            size = size * 16u + digit;
            ++src;
            ++digits;
        }
        if (digits == 0)
            break;
        while (src < len && (buf[src] == '\r' || buf[src] == '\n'))
            ++src;
        if (size == 0)
            break;
        if (src + size > len)
            size = len - src;
        if (dst != src)
            memmove(buf + dst, buf + src, size);
        dst += size;
        src += size;
        while (src < len && (buf[src] == '\r' || buf[src] == '\n'))
            ++src;
    }
    return dst;
}

int http_get(struct net_device *dev, const char *url, uint8_t *body, size_t cap,
             size_t *body_len_out, int *status_out, int use_cache, int *from_cache_out,
             char *location, size_t location_cap)
{
    if (location && location_cap)
        location[0] = '\0';
    if (from_cache_out)
        *from_cache_out = 0;
    if (body_len_out)
        *body_len_out = 0;
    if (status_out)
        *status_out = 0;
    if (!dev || !url || !body || cap < 2)
        return -10;

    struct parsed_url parsed;
    if (http_parse_url(url, &parsed) != 0)
    {
        klog_warn("http: bad or unsupported URL");
        return -10;
    }

    char cache_key[HTTP_URL_MAX];
    {
        size_t pos = 0;
        while (url[pos] && pos + 1 < sizeof(cache_key))
        {
            cache_key[pos] = url[pos];
            ++pos;
        }
        cache_key[pos] = '\0';
    }

    if (use_cache && http_cache_lookup(cache_key, body, cap, body_len_out, status_out))
    {
        if (from_cache_out)
            *from_cache_out = 1;
        klog_info("http: cache hit");
        return 0;
    }

    uint8_t local_ip[4];
    ipv4_get_address(local_ip);
    if (local_ip[0] == 0 && local_ip[1] == 0 && local_ip[2] == 0 && local_ip[3] == 0)
    {
        klog_info("http: no IPv4 address, running DHCP");
        if (dhcp_discover(dev, 3u * 250u * 3u) < 0)
        {
            /* Continue with 0.0.0.0 like the shell ping flow: slirp may
             * still answer, and the error below will be clearer. */
            klog_warn("http: DHCP failed, continuing");
        }
    }

    uint8_t ip[4];
    int dns_cached = 0;
    if (dns_resolve_ex(dev, parsed.host, ip, 3u * 250u * 3u, &dns_cached) < 0)
    {
        klog_warn("http: DNS resolution failed");
        return -11;
    }
    if (dns_cached)
        klog_info("http: host resolved from DNS cache");

    uint16_t local_port = (uint16_t)(HTTP_LOCAL_PORT +
                                     (uint32_t)(get_ticks() % 1024u));
    if (tcp_connect(dev, ip, parsed.port, local_port, HTTP_CONNECT_TICKS) < 0)
    {
        klog_warn("http: TCP connect failed");
        tcp_close(dev);
        return -12;
    }

    char request[512];
    size_t rpos = 0;
    {
        const char *segs[6];
        segs[0] = "GET ";
        segs[1] = parsed.path;
        segs[2] = " HTTP/1.0\r\nHost: ";
        segs[3] = parsed.host;
        segs[4] = parsed.port_explicit ? ":" : "";
        segs[5] = "\r\nUser-Agent: proOS/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n";
        for (size_t s = 0; s < 6; ++s)
        {
            const char *seg = segs[s];
            if (s == 4 && parsed.port_explicit)
            {
                char port_buf[8];
                uint32_t port = parsed.port;
                char rev[8];
                size_t ri = 0;
                if (port == 0)
                    rev[ri++] = '0';
                while (port > 0 && ri < sizeof(rev))
                {
                    rev[ri++] = (char)('0' + (port % 10u));
                    port /= 10u;
                }
                size_t pi = 0;
                while (ri > 0)
                    port_buf[pi++] = rev[--ri];
                port_buf[pi] = '\0';
                seg = port_buf;
                for (const char *c = seg; *c && rpos + 1 < sizeof(request); ++c)
                    request[rpos++] = *c;
                continue;
            }
            for (const char *c = seg; *c && rpos + 1 < sizeof(request); ++c)
                request[rpos++] = *c;
        }
        (void)rpos;
    }

    size_t request_len = rpos;
    if (tcp_send_all(dev, (const uint8_t *)request, request_len, HTTP_CONNECT_TICKS) < 0)
    {
        klog_warn("http: TCP send failed");
        tcp_close(dev);
        return -13;
    }

    size_t total_len = 0;
    int read_rc = tcp_read_until_close(dev, body, cap, &total_len,
                                       HTTP_READ_IDLE_TICKS, HTTP_READ_TOTAL_TICKS);
    tcp_close(dev);
    if (read_rc < 0)
    {
        klog_warn("http: TCP read failed");
        return -13;
    }

    int status = parse_status(body, total_len);
    if (status < 0)
    {
        klog_warn("http: malformed HTTP response");
        return -13;
    }

    size_t body_off = 0;
    const uint8_t *hdr_end = find_header_end(body, total_len, &body_off);
    if (!hdr_end)
    {
        klog_warn("http: response headers not terminated");
        return -13;
    }
    size_t header_len = body_off;

    /* Parse headers before shifting the body over them. */
    int is_chunked = header_has_token(body, header_len, "Transfer-Encoding", 17, "chunked");
    int content_length = header_value_int(body, header_len, "Content-Length", 14);
    uint32_t cache_ttl = cache_ttl_from_headers(body, header_len);
    if (location && location_cap)
        header_copy_value(body, header_len, "Location", 8, location, location_cap);

    size_t body_len = total_len > body_off ? total_len - body_off : 0;
    if (body_len > 0 && body_off > 0)
        memmove(body, body + body_off, body_len);

    if (is_chunked)
    {
        body_len = dechunk_in_place(body, body_len);
    }
    else if (content_length >= 0 && (size_t)content_length < body_len)
    {
        body_len = (size_t)content_length;
    }
    if (body_len + 1 > cap)
        body_len = cap - 1;
    body[body_len] = '\0';

    if (status_out)
        *status_out = status;
    if (body_len_out)
        *body_len_out = body_len;

    if (use_cache)
        http_cache_store(cache_key, status, body, body_len, cache_ttl);

    {
        char line[96];
        size_t pos = 0;
        const char *prefix = "http: GET done status=";
        for (const char *p = prefix; *p && pos + 1 < sizeof(line); ++p)
            line[pos++] = *p;
        char num[16];
        size_t ni = 0;
        int v = status;
        char rev[16];
        size_t ri = 0;
        if (v == 0)
            rev[ri++] = '0';
        while (v > 0 && ri < sizeof(rev))
        {
            rev[ri++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (ri > 0)
            num[ni++] = rev[--ri];
        num[ni] = '\0';
        for (const char *p = num; *p && pos + 1 < sizeof(line); ++p)
            line[pos++] = *p;
        line[pos] = '\0';
        klog_info(line);
    }
    return 0;
}
