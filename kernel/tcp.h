#ifndef TCP_H
#define TCP_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

/* Single-connection TCP client (the stack is polled, like ICMP ping).
 * Receive buffer is page-allocated (32 KiB); send buffer is capped at
 * 4096 bytes, which covers an HTTP/1.0 request. */

#define TCP_RX_CAPACITY   (32u * 1024u)
#define TCP_TX_CAPACITY   4096u
#define TCP_MSS           1460u

int tcp_init(void);
int tcp_receive(struct net_device *dev, const uint8_t *packet, size_t length,
                const uint8_t src_ipv4[4], const uint8_t dst_ipv4[4]);

/* Active open + wait for ESTABLISHED. Retransmits SYN every ~1 s
 * (250 ticks at PIT 250 Hz) until timeout_ticks elapses. Returns 0/-1. */
int tcp_connect(struct net_device *dev, const uint8_t dst_ipv4[4], uint16_t dst_port,
                uint16_t local_port, uint32_t timeout_ticks);

/* Send all bytes (segmented at TCP_MSS), waiting for cumulative ACKs and
 * retransmitting unacknowledged data. Returns 0/-1. */
int tcp_send_all(struct net_device *dev, const uint8_t *data, size_t length,
                 uint32_t timeout_ticks);

/* Read until peer FIN/RST, idle timeout, or total timeout. Appends payload
 * into buf (NUL-terminated when there is room). Returns 0 on a clean close,
 * 1 on timeout/partial, -1 on hard error. *out_len gets bytes stored. */
int tcp_read_until_close(struct net_device *dev, uint8_t *buf, size_t cap,
                         size_t *out_len, uint32_t idle_timeout_ticks,
                         uint32_t total_timeout_ticks);

/* ACK any pending FIN and send FIN when ESTABLISHED; releases buffers. */
void tcp_close(struct net_device *dev);

int tcp_is_established(void);

#endif
