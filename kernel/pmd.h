#ifndef PMD_H
#define PMD_H

#include <stddef.h>
#include <stdint.h>

struct pmd_image_info
{
    uint32_t entry;
    uint32_t first_address;
    uint32_t last_address;
    uint16_t load_segment_count;
};

/*
 * Validate the supported static ELF32/i386 executable subset.
 * This checks image metadata only; it does not load or execute the image.
 */
int pmd_validate_elf32(const void *image, size_t image_size, struct pmd_image_info *info);

#endif
