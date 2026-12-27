#include "pit.h"
#include "io.h"
#include "interrupts.h"
#include "proc.h"

#define PIT_CHANNEL0 0x40
#define PIT_COMMAND 0x43
#define PIT_MODE 0x36
#define PIT_FREQUENCY 1193180U

static volatile uint64_t ticks = 0;
static volatile uint32_t configured_frequency = 0;

static void pit_irq_handler(struct regs *frame)
{
    (void)frame;
    ++ticks;
    process_scheduler_tick();
}

void pit_init(uint32_t frequency)
{
    if (frequency == 0)
        frequency = PIT_DEFAULT_HZ;

    uint32_t divisor = PIT_FREQUENCY / frequency;
    if (divisor == 0)
        divisor = 1;
    if (divisor > 65535u)
        divisor = 65535u;

    configured_frequency = PIT_FREQUENCY / divisor;

    irq_install_handler(0, pit_irq_handler);

    outb(PIT_COMMAND, PIT_MODE);
    outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)((divisor >> 8) & 0xFF));
}

uint32_t pit_get_frequency(void)
{
    return configured_frequency ? configured_frequency : PIT_DEFAULT_HZ;
}

uint64_t get_ticks(void)
{
    return ticks;
}
