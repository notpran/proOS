#include <stddef.h>
#include <stdint.h>

#include "module_api.h"
#include "devmgr.h"
#include "interrupts.h"
#include "io.h"
#include "klog.h"
#include "pic.h"
#include "pit.h"
#include "spinlock.h"
#include "syscall.h"
#include "vfs.h"
#include "../kernel/user/inputd.h"

MODULE_METADATA("ps2mouse", "0.3.0", MODULE_FLAG_AUTOSTART);

#define MOUSE_IRQ 12
#define MOUSE_DATA 0x60
#define MOUSE_STATUS 0x64
#define MOUSE_COMMAND 0x64
#define MOUSE_WRITE 0xD4
#define MOUSE_ENABLE 0xF4
#define MOUSE_DISABLE 0xF5
#define MOUSE_SET_SAMPLE_RATE 0xF3
#define MOUSE_GET_ID 0xF2
#define MOUSE_RESET 0xFFu
#define MOUSE_SCALING_1TO1 0xE6u
/* 100 Hz PIT: a packet's bytes arrive back-to-back, so a partial packet
 * older than this is dropped and the parser resynchronises. */
#define MOUSE_PACKET_TIMEOUT_TICKS 5u
#define SYS_MOUSE_POLL (SYS_DYNAMIC_BASE + 1u)
#define MOUSE_FIFO_CAPACITY 32
#define MOUSE_STANDARD_PACKET_SIZE 3u
#define MOUSE_WHEEL_PACKET_SIZE 4u

typedef struct
{
    uint32_t timestamp;
    int32_t dx;
    int32_t dy;
    int32_t wheel;
    uint32_t buttons;
    uint32_t device_id;
} mouse_user_event_t;

static struct irq_mailbox mouse_mailbox;
static mouse_user_event_t fifo[MOUSE_FIFO_CAPACITY];
static uint8_t fifo_head;
static uint8_t fifo_tail;
static uint8_t packet[MOUSE_WHEEL_PACKET_SIZE];
static uint8_t packet_count;
static uint32_t packet_first_tick;
static uint8_t mouse_id;
/* Guards every 8042 transaction (status+data must be atomic w.r.t. the
 * IRQ1/IRQ12 handlers) plus the packet/FIFO state below. Always taken with
 * irqsave: while held, interrupts are off so no handler can interleave a
 * read of the shared output buffer. */
static spinlock_t ps2_lock;
static int registered;
static int syscall_registered;

static int wait_write(void)
{
    for (uint32_t count = 0; count < 100000u; ++count)
        if ((inb(MOUSE_STATUS) & 2u) == 0u)
            return 0;
    return -1;
}

static int wait_read(void)
{
    for (uint32_t count = 0; count < 100000u; ++count)
        if (inb(MOUSE_STATUS) & 1u)
            return 0;
    return -1;
}

static int mouse_write(uint8_t value)
{
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_COMMAND, MOUSE_WRITE);
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_DATA, value);
    return 0;
}

/* Returns 0 on ACK (0xFA), 1 on resend request (0xFE), -1 on failure.
 * Caller must hold ps2_lock. Non-aux bytes are left for the keyboard IRQ. */
static int mouse_read_ack(void)
{
    uint32_t aux_seen = 0;
    for (uint32_t round = 0; round < 64u && aux_seen < 8u; ++round)
    {
        uint8_t status;
        if (wait_read() < 0)
            return -1;
        status = inb(MOUSE_STATUS);
        if ((status & 1u) == 0u)
            continue;
        if ((status & 0x20u) == 0u)
            continue; /* keyboard byte: IRQ1 owns it, do not consume */
        ++aux_seen;
        uint8_t value = inb(MOUSE_DATA);
        if (value == 0xFAu)
            return 0;
        if (value == 0xFEu)
            return 1;
        if (value == 0xFCu || value == 0xFFu)
            return -1;
    }
    return -1;
}

static int mouse_send(uint8_t value)
{
    for (uint32_t attempt = 0; attempt < 3u; ++attempt)
    {
        int ack;
        if (mouse_write(value) < 0)
            return -1;
        ack = mouse_read_ack();
        if (ack == 0)
            return 0;
        if (ack < 0)
            return -1;
        /* 0xFE: device asks for resend -- rewrite the byte. */
    }
    return -1;
}

static int mouse_read_auxiliary(uint8_t *value)
{
    if (!value)
        return -1;
    for (uint32_t count = 0; count < 100000u; ++count)
    {
        uint8_t status = inb(MOUSE_STATUS);
        if ((status & 1u) == 0u)
            continue;
        if ((status & 0x20u) == 0u)
            continue; /* keyboard byte sharing the buffer: skip, keep waiting */
        *value = inb(MOUSE_DATA);
        return 0;
    }
    return -1;
}

static int mouse_set_sample_rate(uint8_t rate)
{
    return mouse_send(MOUSE_SET_SAMPLE_RATE) < 0 ||
           mouse_send(rate) < 0 ? -1 : 0;
}

/* Caller must hold ps2_lock (irqsave) for the whole sequence. */
static void mouse_flush_output(void)
{
    for (uint32_t count = 0; count < 64u; ++count)
    {
        if ((inb(MOUSE_STATUS) & 1u) == 0u)
            return;
        (void)inb(MOUSE_DATA);
    }
}

static int mouse_init_controller(void)
{
    uint8_t config;
    uint8_t bat;
    uint8_t reset_id;

    mouse_flush_output();
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_COMMAND, 0xA8); /* enable auxiliary port */
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_COMMAND, 0x20);
    if (wait_read() < 0)
        return -1;
    config = inb(MOUSE_DATA);
    config |= 0x02u;                    /* IRQ12 enable */
    config &= (uint8_t)~0x20u;          /* aux clock enable */
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_COMMAND, 0x60);
    if (wait_write() < 0)
        return -1;
    outb(MOUSE_DATA, config);
    mouse_flush_output();
    irq_mailbox_flush(&mouse_mailbox);

    mouse_id = 0;
    /* Reset: expect ACK, then BAT result 0xAA and an ID byte. A mouse that
     * fails reset is not trusted; probe failures below keep ID 0. */
    if (mouse_send(MOUSE_RESET) == 0 &&
        mouse_read_auxiliary(&bat) == 0 && bat == 0xAAu &&
        mouse_read_auxiliary(&reset_id) == 0 &&
        (reset_id == 0u || reset_id == 3u || reset_id == 4u))
    {
        mouse_id = reset_id;
        if (mouse_send(MOUSE_DISABLE) == 0 &&
            mouse_send(MOUSE_SCALING_1TO1) == 0 &&
            mouse_set_sample_rate(200u) == 0 &&
            mouse_set_sample_rate(100u) == 0 &&
            mouse_set_sample_rate(80u) == 0 &&
            mouse_send(MOUSE_GET_ID) == 0)
        {
            uint8_t detected_id;
            if (mouse_read_auxiliary(&detected_id) == 0 &&
                (detected_id == 3u || detected_id == 4u))
            {
                mouse_id = detected_id;
                if (mouse_id == 3u &&
                    mouse_set_sample_rate(200u) == 0 &&
                    mouse_set_sample_rate(200u) == 0 &&
                    mouse_set_sample_rate(80u) == 0 &&
                    mouse_send(MOUSE_GET_ID) == 0 &&
                    mouse_read_auxiliary(&detected_id) == 0 &&
                    detected_id == 4u)
                    mouse_id = detected_id;
            }
        }
        /* Probe magic leaves the rate at 80 Hz; settle on a sane default. */
        (void)mouse_set_sample_rate(100u);
    }
    else
    {
        klog_warn("ps2mouse.driver: reset/BAT failed, trying plain stream mode");
        mouse_id = 0;
        (void)mouse_send(MOUSE_ENABLE);
        (void)mouse_set_sample_rate(100u);
    }

    if (mouse_send(MOUSE_ENABLE) < 0)
        return -1;
    /* Drop any ACK/BAT/movement bytes produced during programming so the
     * packet parser starts cleanly instead of eating a stale 0xFA. */
    mouse_flush_output();
    irq_mailbox_flush(&mouse_mailbox);
    packet_count = 0;
    return 0;
}

static int32_t decode_motion(uint8_t value, uint8_t header, uint8_t sign_mask,
                             uint8_t overflow_mask)
{
    if (header & overflow_mask)
        return (header & sign_mask) ? -255 : 255;
    return (int32_t)value - ((header & sign_mask) ? 256 : 0);
}

/* Caller must hold ps2_lock. */
static void feed_byte(uint8_t value, uint32_t timestamp)
{
    if (packet_count > 0 &&
        (uint32_t)(timestamp - packet_first_tick) > MOUSE_PACKET_TIMEOUT_TICKS)
        packet_count = 0; /* stale partial packet: resynchronise */
    if (packet_count == 0)
    {
        /* Valid header: sync bit set, no overflow flags. Anything else is
         * noise (ACK/BAT leftovers, dropped-byte misalignment) -- skip it. */
        if ((value & 0x08u) == 0u || (value & 0xC0u) != 0u)
            return;
        packet_first_tick = timestamp;
    }
    packet[packet_count++] = value;
    uint8_t packet_size = (mouse_id == 3u || mouse_id == 4u)
                              ? MOUSE_WHEEL_PACKET_SIZE
                              : MOUSE_STANDARD_PACKET_SIZE;
    if (packet_count == packet_size)
    {
        uint8_t header = packet[0];
        packet_count = 0;
        if ((header & 0xC0u) != 0u)
            return; /* X/Y overflow: drop, do not fabricate a ±255 jump */
        uint8_t next = (uint8_t)((fifo_tail + 1u) % MOUSE_FIFO_CAPACITY);
        if (next != fifo_head)
        {
            int32_t dx = decode_motion(packet[1], packet[0], 0x10u, 0x40u);
            int32_t raw_dy = decode_motion(packet[2], packet[0], 0x20u, 0x80u);
            int32_t wheel = 0;
            uint32_t buttons = packet[0] & 0x07u;
            if (packet_size == MOUSE_WHEEL_PACKET_SIZE)
            {
                if (mouse_id == 4u)
                {
                    /* ID4: bits 3:0 wheel (signed nibble), bits 5:4 buttons. */
                    wheel = packet[3] & 0x0Fu;
                    if (wheel & 0x08)
                        wheel -= 16;
                    if (packet[3] & 0x10u)
                        buttons |= 0x08u;
                    if (packet[3] & 0x20u)
                        buttons |= 0x10u;
                }
                else
                {
                    /* ID3: byte 3 is the full signed wheel delta. */
                    wheel = (int32_t)(int8_t)packet[3];
                }
            }
            fifo[fifo_tail].timestamp = timestamp;
            fifo[fifo_tail].dx = dx;
            fifo[fifo_tail].dy = -raw_dy;
            fifo[fifo_tail].wheel = wheel;
            fifo[fifo_tail].buttons = buttons;
            fifo[fifo_tail].device_id = INPUTD_MOUSE_DEVICE_PS2;
            fifo_tail = next;
        }
    }
}

static void process_pending_events(void)
{
    struct irq_event event;
    while (irq_mailbox_receive(&mouse_mailbox, &event))
        feed_byte((uint8_t)(event.data & 0xFFu), event.timestamp);
}

static void poll_controller_stream(void)
{
    for (uint32_t count = 0; count < 64u; ++count)
    {
        uint8_t status = inb(MOUSE_STATUS);
        if ((status & 1u) == 0u)
            break;
        /* The output buffer is shared with the keyboard; only drain bytes
         * tagged as auxiliary (mouse), never touch keyboard data. */
        if ((status & 0x20u) == 0u)
            break;
        feed_byte(inb(MOUSE_DATA), (uint32_t)get_ticks());
    }
}

static void mouse_irq_handler(struct regs *frame, void *context)
{
    uint32_t flags;
    (void)frame;
    (void)context;
    /* Same lock as the polling paths: the status+data read must not race a
     * syscall-context drain of the shared 8042 output buffer. */
    spinlock_lock_irqsave(&ps2_lock, &flags);
    for (uint32_t count = 0; count < 4u; ++count)
    {
        uint8_t status = inb(MOUSE_STATUS);
        /* Only consume auxiliary-tagged bytes; the output buffer is shared
         * with the keyboard and IRQ1 owns non-aux data. */
        if ((status & 1u) == 0u || (status & 0x20u) == 0u)
            break;
        irq_dispatch_event(MOUSE_IRQ, inb(MOUSE_DATA));
    }
    spinlock_unlock_irqrestore(&ps2_lock, flags);
}

static int32_t sys_mouse_poll(struct syscall_envelope *message)
{
    if (!message || message->argc < 1)
        return -1;
    mouse_user_event_t *event = (mouse_user_event_t *)(uintptr_t)message->args[0];
    if (!syscall_validate_user_buffer_write(event, sizeof(*event)))
        return -1;
    uint32_t flags;
    int32_t result;
    spinlock_lock_irqsave(&ps2_lock, &flags);
    process_pending_events();
    poll_controller_stream();
    if (fifo_head == fifo_tail)
    {
        result = 0;
    }
    else
    {
        *event = fifo[fifo_head];
        fifo_head = (uint8_t)((fifo_head + 1u) % MOUSE_FIFO_CAPACITY);
        result = 1;
    }
    spinlock_unlock_irqrestore(&ps2_lock, flags);
    return result;
}

int module_init(void)
{
    struct device_descriptor controller = { "ps2ctrl0", "bus.ps2", "platform0", NULL, DEVICE_FLAG_INTERNAL, NULL };
    struct device_descriptor device = { "ps2mouse0", "input.mouse", "ps2ctrl0", NULL, DEVICE_FLAG_PUBLISH, NULL };
    spinlock_init(&ps2_lock);
    fifo_head = 0;
    fifo_tail = 0;
    packet_count = 0;
    packet_first_tick = 0;
    mouse_id = 0;
    registered = 0;
    syscall_registered = 0;
    if (!devmgr_find("ps2ctrl0") && devmgr_register_device(&controller, NULL) < 0)
        return -1;

    /* Register the IRQ path first so bytes produced during controller
     * programming are captured in the mailbox instead of being lost. */
    irq_mailbox_init(&mouse_mailbox);
    if (irq_register_shared_handler(MOUSE_IRQ, mouse_irq_handler, NULL) < 0)
        return -1;
    if (irq_mailbox_subscribe(MOUSE_IRQ, &mouse_mailbox) < 0)
    {
        irq_unregister_shared_handler(MOUSE_IRQ, mouse_irq_handler, NULL);
        return -1;
    }
    registered = 1;
    /* Unmask IRQ 12 so the PS/2 mouse interrupt actually reaches the CPU. */
    pic_clear_mask(MOUSE_IRQ);
    if (syscall_register_handler(SYS_MOUSE_POLL, sys_mouse_poll, "ps2mouse.poll") < 0)
    {
        irq_mailbox_unsubscribe(MOUSE_IRQ, &mouse_mailbox);
        irq_unregister_shared_handler(MOUSE_IRQ, mouse_irq_handler, NULL);
        registered = 0;
        return -1;
    }
    syscall_registered = 1;

    int controller_ready;
    {
        uint32_t flags;
        spinlock_lock_irqsave(&ps2_lock, &flags);
        controller_ready = mouse_init_controller();
        spinlock_unlock_irqrestore(&ps2_lock, flags);
    }
    if (controller_ready < 0)
        klog_warn("ps2mouse.driver: controller init incomplete; will rely on polling drain");
    else if (mouse_id == 4u)
        klog_info("ps2mouse.driver: controller initialized (id4: wheel+5 buttons)");
    else if (mouse_id == 3u)
        klog_info("ps2mouse.driver: controller initialized (id3: wheel)");
    else
        klog_info("ps2mouse.driver: controller initialized (id0: standard)");

    if (devmgr_register_device(&device, NULL) < 0)
        klog_warn("ps2mouse.driver: device registration failed");
    const char *status = controller_ready == 0 ? "mouse: ready\n" : "mouse: degraded\n";
    size_t status_len = 0;
    while (status[status_len])
        ++status_len;
    vfs_write_file("/Devices/ps2mouse0.status", status, status_len);
    return 0;
}

void module_exit(void)
{
    if (syscall_registered)
        syscall_unregister_handler(SYS_MOUSE_POLL);
    /* Stop the device from streaming into the shared output buffer before
     * the IRQ path goes away, or unread mouse bytes will stall the keyboard. */
    {
        uint32_t flags;
        spinlock_lock_irqsave(&ps2_lock, &flags);
        (void)mouse_send(MOUSE_DISABLE);
        pic_set_mask(MOUSE_IRQ);
        irq_mailbox_flush(&mouse_mailbox);
        fifo_head = 0;
        fifo_tail = 0;
        packet_count = 0;
        spinlock_unlock_irqrestore(&ps2_lock, flags);
    }
    if (registered)
    {
        irq_mailbox_unsubscribe(MOUSE_IRQ, &mouse_mailbox);
        irq_unregister_shared_handler(MOUSE_IRQ, mouse_irq_handler, NULL);
        registered = 0;
    }
    devmgr_unregister_device("ps2mouse0");
    vfs_remove("/Devices/ps2mouse0.status");
}
