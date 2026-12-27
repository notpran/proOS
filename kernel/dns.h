#ifndef DNS_H
#define DNS_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

#define DNS_DEFAULT_PORT 53u
#define DNS_SRC_PORT     53535u

void dns_set_server(const uint8_t addr[4]);
void dns_get_server(uint8_t out[4]);
void dns_cache_clear(void);
size_t dns_cache_count(void);

/* 1 if text is a dotted-quad IPv4 literal (copied to out). */
int dns_parse_ipv4_literal(const char *text, uint8_t out[4]);

/* Resolve an A record. *from_cache (if non-NULL) reports a cache hit.
 * Returns 0 on success, -1 on timeout/parse failure. */
int dns_resolve_ex(struct net_device *dev, const char *name, uint8_t out_ip[4],
                   uint32_t timeout_ticks, int *from_cache);
int dns_resolve(struct net_device *dev, const char *name, uint8_t out_ip[4],
                uint32_t timeout_ticks);

#endif
