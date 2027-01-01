#include "memory.h"

#include <stdint.h>

/* The machine has 256 MiB of RAM (QEMU runs with -m 256). Addresses
 * 0x00000000-0x00400000 are the BIOS/low area, kernel image (loaded at
 * 0x100000), early stacks, and the FAT16 image copy at 0x300000, so the
 * heap starts at 0x400000 and runs to 0xF000000 (236 MiB). The old size was
 * 16 MiB, which ran the heap to 0x1300000 -- 3 MiB past the end of
 * physical RAM, where a big allocation would silently corrupt nothing
 * real (the bump allocator would hand out addresses that do not exist).
 * To use more RAM later, detect it from the BIOS memory map in stage 2
 * and pass the size in boot_info instead of hard-coding this. */
/* 0x400000-0xF000000 = 236 MiB; the top 16 MiB of RAM stays unused.
 * Host tests override these two values to run the allocator under ASan/UBSan. */
#ifndef HEAP_START_ADDR
#define HEAP_START_ADDR ((uint8_t *)0x00400000)
#endif
#ifndef HEAP_SIZE_BYTES
#define HEAP_SIZE_BYTES (0x0F000000u - 0x00400000u)
#endif
#define HEAP_ALIGN      16u
#define HEAP_MIN_SPLIT  (sizeof(struct free_block) + HEAP_ALIGN)

static uint8_t *heap_ptr = HEAP_START_ADDR;
static uint8_t *const heap_end = HEAP_START_ADDR + HEAP_SIZE_BYTES;

struct free_block
{
    size_t size; /* usable payload bytes following this header */
    struct free_block *next;
};

static struct free_block *free_list;
static size_t free_list_payload_bytes;
static size_t live_used_bytes;

static inline uint32_t mem_irq_save(void)
{
#ifdef __i386__
    uint32_t flags;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
#else
    return 0;
#endif
}

static inline void mem_irq_restore(uint32_t flags)
{
#ifdef __i386__
    __asm__ __volatile__("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
#else
    (void)flags;
#endif
}

static size_t align_up(size_t value, size_t alignment)
{
    size_t mask = alignment - 1u;
    return (value + mask) & ~mask;
}

void memory_init(void)
{
    uint32_t flags = mem_irq_save();
    heap_ptr = HEAP_START_ADDR;
    free_list = NULL;
    free_list_payload_bytes = 0;
    live_used_bytes = 0;
    mem_irq_restore(flags);
}

void *kalloc(size_t size)
{
    struct free_block **link;
    struct free_block *block;
    uint32_t flags;

    if (size == 0)
        return NULL;

    if (size > HEAP_SIZE_BYTES - sizeof(struct free_block) - HEAP_ALIGN)
        return NULL;
    size = align_up(size, HEAP_ALIGN);

    flags = mem_irq_save();
    link = &free_list;
    while (*link)
    {
        if ((*link)->size >= size)
        {
            block = *link;
            if (block->size >= size + HEAP_MIN_SPLIT)
            {
                struct free_block *remainder =
                    (struct free_block *)((uint8_t *)block + sizeof(*block) + size);
                remainder->size = block->size - size - sizeof(*block);
                remainder->next = block->next;
                block->size = size;
                *link = remainder;
                free_list_payload_bytes -= (size + sizeof(*block));
            }
            else
            {
                *link = block->next;
                free_list_payload_bytes -= block->size;
            }
            live_used_bytes += block->size;
            mem_irq_restore(flags);
            return (uint8_t *)block + sizeof(*block);
        }
        link = &(*link)->next;
    }

    size_t total = size + sizeof(struct free_block);
    if ((size_t)(heap_end - heap_ptr) < total)
    {
        mem_irq_restore(flags);
        return NULL;
    }

    block = (struct free_block *)heap_ptr;
    block->size = size;
    block->next = NULL;
    heap_ptr += total;
    live_used_bytes += block->size;
    mem_irq_restore(flags);
    return (uint8_t *)block + sizeof(*block);
}

void *kalloc_zero(size_t size)
{
    uint8_t *ptr = (uint8_t *)kalloc(size);
    if (!ptr)
        return NULL;

    for (size_t i = 0; i < size; ++i)
        ptr[i] = 0;

    return ptr;
}

void *kalloc_aligned(size_t size, size_t alignment)
{
    if (size == 0 || alignment < sizeof(void *) ||
        (alignment & (alignment - 1u)) != 0 ||
        size > (size_t)-1 - alignment - sizeof(void *))
        return NULL;

    void *base = kalloc(size + alignment - 1u + sizeof(void *));
    if (!base)
        return NULL;

    uintptr_t start = (uintptr_t)base + sizeof(void *);
    uintptr_t aligned = (start + alignment - 1u) & ~((uintptr_t)alignment - 1u);
    ((void **)aligned)[-1] = base;
    return (void *)aligned;
}

void kfree(void *ptr)
{
    struct free_block *block;
    struct free_block **link;
    struct free_block *prev = NULL;
    uint32_t flags;

    if (!ptr)
        return;
    if ((uint8_t *)ptr < HEAP_START_ADDR + sizeof(struct free_block) || (uint8_t *)ptr >= heap_ptr)
        return;

    block = (struct free_block *)((uint8_t *)ptr - sizeof(*block));
    if (block->size == 0 || (uint8_t *)block + sizeof(*block) + block->size > heap_ptr)
        return;

    flags = mem_irq_save();
    /* Ignore a double free: the block is already on the free list. */
    for (struct free_block *scan = free_list; scan; scan = scan->next)
    {
        if (scan == block)
        {
            mem_irq_restore(flags);
            return;
        }
    }
    if (live_used_bytes >= block->size)
        live_used_bytes -= block->size;
    else
        live_used_bytes = 0;
    free_list_payload_bytes += block->size;

    /* Insert sorted by address so adjacent blocks coalesce in O(1). */
    link = &free_list;
    while (*link && *link < block)
    {
        prev = *link;
        link = &(*link)->next;
    }

    block->next = *link;
    *link = block;

    /* Coalesce with next block. */
    if (block->next &&
        (uint8_t *)block + sizeof(*block) + block->size == (uint8_t *)block->next)
    {
        block->size += sizeof(*block) + block->next->size;
        free_list_payload_bytes += sizeof(*block);
        block->next = block->next->next;
    }

    /* Coalesce with previous block. */
    if (prev && (uint8_t *)prev + sizeof(*prev) + prev->size == (uint8_t *)block)
    {
        prev->size += sizeof(*prev) + block->size;
        free_list_payload_bytes += sizeof(*prev);
        prev->next = block->next;
    }

    mem_irq_restore(flags);
}

void kfree_aligned(void *ptr)
{
    if (ptr)
        kfree(((void **)ptr)[-1]);
}

size_t memory_total_bytes(void)
{
    return HEAP_SIZE_BYTES;
}

size_t memory_used_bytes(void)
{
    uint32_t flags = mem_irq_save();
    size_t used = live_used_bytes;
    mem_irq_restore(flags);
    return used;
}

size_t memory_free_bytes(void)
{
    uint32_t flags = mem_irq_save();
    size_t bump_free = (size_t)(heap_end - heap_ptr);
    size_t total_free = bump_free + free_list_payload_bytes;
    mem_irq_restore(flags);
    return total_free;
}

uintptr_t memory_heap_base(void)
{
    return (uintptr_t)HEAP_START_ADDR;
}

uintptr_t memory_heap_limit(void)
{
    return (uintptr_t)heap_end;
}
