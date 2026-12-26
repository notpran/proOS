#ifndef PAGING_H
#define PAGING_H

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

#endif
