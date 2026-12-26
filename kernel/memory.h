#ifndef MEMORY_H
#define MEMORY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void memory_init(void);
void *kalloc(size_t size);
void *kalloc_zero(size_t size);
void *kalloc_aligned(size_t size, size_t alignment);
void kfree(void *ptr);
void kfree_aligned(void *ptr);

size_t memory_total_bytes(void);
size_t memory_used_bytes(void);
size_t memory_free_bytes(void);
uintptr_t memory_heap_base(void);
uintptr_t memory_heap_limit(void);

#ifdef __cplusplus
}
#endif

#endif
