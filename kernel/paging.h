#ifndef PAGING_H
#define PAGING_H

#include <stddef.h>
#include <stdint.h>

#define PAGING_PAGE_SIZE 4096u
#define PAGING_USER_BASE 0x40000000u
#define PAGING_USER_REGION_SIZE 0x00400000u

struct paging_address_space
{
    uint32_t *page_directory;
    uint32_t *user_page_table;
};

int paging_init(void);
int paging_is_enabled(void);
void paging_switch(const struct paging_address_space *space);
int paging_address_space_create(struct paging_address_space *space);
void paging_address_space_destroy(struct paging_address_space *space);
int paging_map_user_page(struct paging_address_space *space, uint32_t virtual_address,
                         uint32_t physical_address, int writable);
int paging_unmap_user_page(struct paging_address_space *space, uint32_t virtual_address);
int paging_user_range_accessible(const struct paging_address_space *space,
                                 uint32_t address, uint32_t length, int writable);

/* Page-aligned, zeroed kernel buffers (backed by the kernel heap, which the
 * identity-mapped kernel page directory covers). Used for network buffers
 * and caches so their footprint is tracked in whole pages. */
void *paging_alloc_pages(size_t page_count);
void paging_free_pages(void *ptr, size_t page_count);
size_t paging_pages_in_use(void);
int paging_range_mapped(uintptr_t address, size_t length);

#endif
