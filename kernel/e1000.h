#ifndef E1000_H
#define E1000_H

#include <stdint.h>

struct e1000_stats
{
    uint64_t tx_packets;
    uint64_t rx_packets;
    uint64_t tx_bytes;
    uint64_t rx_bytes;
    uint32_t tx_errors;
    uint32_t rx_errors;
};

int e1000_driver_init(void);
int e1000_present(void);
int e1000_link_up(void);
void e1000_get_stats(struct e1000_stats *out);

#endif
