#ifndef PIT_H
#define PIT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIT_DEFAULT_HZ 250u

void pit_init(uint32_t frequency);
uint32_t pit_get_frequency(void);
uint64_t get_ticks(void);

#ifdef __cplusplus
}
#endif

#endif
