#ifndef UDP_H
#define UDP_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

#define UDP_MAX_PAYLOAD 1400u

int udp_init(void);
int udp_receive(struct net_device *dev, const uint8_t *packet, size_t length,
                const uint8_t src_ipv4[4], const uint8_t dst_ipv4[4]);
/* Returns ipv4_send() result: 0 sent, 1 ARP pending (retry after polling). */
int udp_send(struct net_device *dev, const uint8_t dst_ipv4[4], uint16_t src_port,
             uint16_t dst_port, const uint8_t *payload, size_t length);
/* Consume the single pending inbound datagram. Returns 1 if one was taken. */
int udp_take_datagram(uint16_t *src_port, uint16_t *dst_port, uint8_t src_ipv4[4],
                      uint8_t *buf, size_t cap, size_t *out_len);
void udp_clear_pending(void);

#endif
