#ifndef DHCP_H
#define DHCP_H

#include <stdint.h>

#include "net.h"

/* DHCP client over UDP broadcast (68 -> 67). On ACK it installs the
 * offered address/netmask/gateway/DNS into the IPv4 layer.
 * Returns 0 on success, -1 on timeout/error. */
int dhcp_discover(struct net_device *dev, uint32_t timeout_ticks);
int dhcp_is_configured(void);

#endif
