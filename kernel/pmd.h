#ifndef PMD_H
#define PMD_H

#include <stddef.h>
#include <stdint.h>

#include "paging.h"

#define PMD_MAX_IMAGE_PAGES \
    (PAGING_USER_REGION_SIZE / PAGING_PAGE_SIZE)

struct pmd_image_info
{
    uint32_t entry;
    uint32_t first_address;
    uint32_t last_address;
    uint16_t load_segment_count;
};

struct pmd_loaded_page
{
    uint32_t virtual_address;
    void *physical_address;
};

struct pmd_loaded_image
{
    uint32_t entry;
    uint32_t stack_pointer;
    uint16_t page_count;
    struct pmd_loaded_page pages[PMD_MAX_IMAGE_PAGES];
};

/*
 * Validate the supported static ELF32/i386 executable subset.
 * The loader accepts ELF pages within the existing 4 MiB user mapping.
 */
int pmd_validate_elf32(const void *image, size_t image_size, struct pmd_image_info *info);
int pmd_load_elf32(const void *image, size_t image_size,
                   struct paging_address_space *space,
                   struct pmd_loaded_image *loaded);
void pmd_unload_elf32(struct paging_address_space *space,
                      struct pmd_loaded_image *loaded);

#endif
