#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

/* HTTP/1.0 GET over the kernel TCP client.
 * Error codes: -10 bad URL, -11 DNS, -12 connect, -13 send/read, -14 too big. */

#define HTTP_CACHE_CAPACITY 4u
#define HTTP_CACHE_BODY_MAX 8192u

void http_cache_clear(void);
size_t http_cache_count(void);
size_t http_cache_hits(void);

/* On success returns 0 and fills status_out / body (NUL-terminated).
 * If from_cache_out is non-NULL it reports whether the reply came from
 * the in-kernel HTTP cache (no network traffic).
 * location (optional) receives the Location header for redirects. */
int http_get(struct net_device *dev, const char *url, uint8_t *body, size_t cap,
             size_t *body_len_out, int *status_out, int use_cache, int *from_cache_out,
             char *location, size_t location_cap);

#endif
