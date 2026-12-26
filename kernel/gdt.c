#include "gdt.h"

#include <stddef.h>
#include <stdint.h>

struct gdt_entry
{
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_middle;
    uint8_t access;
    uint8_t granularity;
    uint8_t base_high;
} __attribute__((packed));

struct gdt_pointer
{
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

struct tss_entry
{
    uint32_t previous_tss;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1;
    uint32_t ss1;
    uint32_t esp2;
    uint32_t ss2;
    uint32_t cr3;
    uint32_t eip;
    uint32_t eflags;
    uint32_t eax;
    uint32_t ecx;
    uint32_t edx;
    uint32_t ebx;
    uint32_t esp;
    uint32_t ebp;
    uint32_t esi;
    uint32_t edi;
    uint32_t es;
    uint32_t cs;
    uint32_t ss;
    uint32_t ds;
    uint32_t fs;
    uint32_t gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} __attribute__((packed));

#define GDT_ENTRY_COUNT 6u
#define BOOT_KERNEL_STACK_TOP 0x002C0000u

static struct gdt_entry gdt[GDT_ENTRY_COUNT];
static struct gdt_pointer gdt_ptr;
static struct tss_entry tss;

extern void gdt_flush(const struct gdt_pointer *pointer);

static void set_gdt_entry(size_t index, uint32_t base, uint32_t limit,
                          uint8_t access, uint8_t granularity)
{
    gdt[index].limit_low = (uint16_t)(limit & 0xFFFFu);
    gdt[index].base_low = (uint16_t)(base & 0xFFFFu);
    gdt[index].base_middle = (uint8_t)((base >> 16) & 0xFFu);
    gdt[index].access = access;
    gdt[index].granularity = (uint8_t)(((limit >> 16) & 0x0Fu) |
                                       (granularity & 0xF0u));
    gdt[index].base_high = (uint8_t)((base >> 24) & 0xFFu);
}

void gdt_init(void)
{
    for (size_t i = 0; i < GDT_ENTRY_COUNT; ++i)
        set_gdt_entry(i, 0, 0, 0, 0);

    set_gdt_entry(1, 0, 0x000FFFFFu, 0x9Au, 0xC0u);
    set_gdt_entry(2, 0, 0x000FFFFFu, 0x92u, 0xC0u);
    set_gdt_entry(3, 0, 0x000FFFFFu, 0xFAu, 0xC0u);
    set_gdt_entry(4, 0, 0x000FFFFFu, 0xF2u, 0xC0u);

    tss.ss0 = GDT_KERNEL_DATA_SELECTOR;
    tss.esp0 = BOOT_KERNEL_STACK_TOP;
    tss.iomap_base = (uint16_t)sizeof(tss);
    set_gdt_entry(5, (uint32_t)(uintptr_t)&tss,
                  (uint32_t)sizeof(tss) - 1u, 0x89u, 0);

    gdt_ptr.limit = (uint16_t)(sizeof(gdt) - 1u);
    gdt_ptr.base = (uint32_t)(uintptr_t)gdt;
    gdt_flush(&gdt_ptr);

    uint16_t tss_selector = GDT_TSS_SELECTOR;
    __asm__ __volatile__("ltr %0" : : "rm"(tss_selector));
}

void gdt_set_kernel_stack(uint32_t stack_top)
{
    if (stack_top != 0)
        tss.esp0 = stack_top;
}
