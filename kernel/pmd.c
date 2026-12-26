#include "pmd.h"

#include "config.h"
#include "elf.h"
#include "memory.h"

#include <stdint.h>

#define PMD_USER_IMAGE_MIN PAGING_USER_BASE
#define PMD_MAX_PROGRAM_HEADERS 32u
#define PMD_MAX_LOAD_SEGMENTS 16u
#define PT_GNU_STACK 0x6474E551u
#define PMD_STACK_PAGE \
    (PAGING_USER_BASE + PAGING_USER_REGION_SIZE - PAGING_PAGE_SIZE)

struct pmd_segment_range
{
    uint32_t start;
    uint32_t end;
};

static void copy_bytes(void *destination, const void *source, size_t length)
{
    uint8_t *dst = (uint8_t *)destination;
    const uint8_t *src = (const uint8_t *)source;
    for (size_t i = 0; i < length; ++i)
        dst[i] = src[i];
}

static int image_range_valid(size_t image_size, uint32_t offset, uint32_t length)
{
    return (size_t)offset <= image_size &&
           (size_t)length <= image_size - (size_t)offset;
}

static int is_power_of_two(uint32_t value)
{
    return value != 0 && (value & (value - 1u)) == 0;
}

int pmd_validate_elf32(const void *image, size_t image_size, struct pmd_image_info *info)
{
    if (!image || image_size < sizeof(Elf32_Ehdr))
        return -1;

    Elf32_Ehdr header;
    copy_bytes(&header, image, sizeof(header));

    if (header.e_ident[0] != 0x7Fu ||
        header.e_ident[1] != 'E' ||
        header.e_ident[2] != 'L' ||
        header.e_ident[3] != 'F' ||
        header.e_ident[4] != 1u ||
        header.e_ident[5] != 1u ||
        header.e_ident[6] != EV_CURRENT ||
        header.e_ident[7] != 0u)
        return -1;

    if (header.e_type != ET_EXEC ||
        header.e_machine != EM_386 ||
        header.e_version != EV_CURRENT ||
        header.e_ehsize != sizeof(Elf32_Ehdr) ||
        header.e_phentsize != sizeof(Elf32_Phdr) ||
        header.e_phnum == 0 ||
        header.e_phnum > PMD_MAX_PROGRAM_HEADERS)
        return -1;

    size_t program_table_size = (size_t)header.e_phnum * sizeof(Elf32_Phdr);
    if ((size_t)header.e_phoff < sizeof(Elf32_Ehdr) ||
        (size_t)header.e_phoff > image_size ||
        program_table_size > image_size - (size_t)header.e_phoff)
        return -1;

    struct pmd_segment_range ranges[PMD_MAX_LOAD_SEGMENTS];
    uint16_t load_count = 0;
    uint32_t first_address = UINT32_MAX;
    uint32_t last_address = 0;
    int entry_is_executable = 0;

    const uint8_t *bytes = (const uint8_t *)image;
    for (uint16_t i = 0; i < header.e_phnum; ++i)
    {
        Elf32_Phdr program;
        size_t offset = (size_t)header.e_phoff + (size_t)i * sizeof(program);
        copy_bytes(&program, bytes + offset, sizeof(program));

        if (program.p_type == PT_NULL ||
            program.p_type == PT_NOTE ||
            program.p_type == PT_PHDR)
            continue;
        if (program.p_type == PT_GNU_STACK)
        {
            if (program.p_flags & PF_X)
                return -1;
            continue;
        }
        if (program.p_type != PT_LOAD)
            return -1;

        if (load_count >= PMD_MAX_LOAD_SEGMENTS ||
            program.p_filesz > program.p_memsz ||
            !image_range_valid(image_size, program.p_offset, program.p_filesz) ||
            (program.p_flags & ~(PF_R | PF_W | PF_X)) != 0 ||
            !(program.p_flags & PF_R) ||
            ((program.p_flags & (PF_W | PF_X)) == (PF_W | PF_X)))
            return -1;

        if (program.p_memsz == 0)
            continue;

        if (program.p_align > 1u &&
            (!is_power_of_two(program.p_align) ||
             (program.p_vaddr & (program.p_align - 1u)) !=
                 (program.p_offset & (program.p_align - 1u))))
            return -1;

        if (program.p_vaddr < PMD_USER_IMAGE_MIN ||
            program.p_vaddr >= PMD_STACK_PAGE ||
            program.p_memsz > PMD_STACK_PAGE - program.p_vaddr)
            return -1;

        uint32_t end = program.p_vaddr + program.p_memsz;
        for (uint16_t previous = 0; previous < load_count; ++previous)
        {
            if (program.p_vaddr < ranges[previous].end &&
                ranges[previous].start < end)
                return -1;
        }

        ranges[load_count].start = program.p_vaddr;
        ranges[load_count].end = end;
        ++load_count;

        if (program.p_vaddr < first_address)
            first_address = program.p_vaddr;
        if (end > last_address)
            last_address = end;
        if ((program.p_flags & PF_X) &&
            header.e_entry >= program.p_vaddr &&
            header.e_entry < end)
            entry_is_executable = 1;
    }

    if (load_count == 0 || !entry_is_executable)
        return -1;

    if (info)
    {
        info->entry = header.e_entry;
        info->first_address = first_address;
        info->last_address = last_address;
        info->load_segment_count = load_count;
    }
    return 0;
}

static void clear_bytes(void *destination, size_t length)
{
    uint8_t *bytes = (uint8_t *)destination;
    for (size_t i = 0; i < length; ++i)
        bytes[i] = 0;
}

static struct pmd_loaded_page *find_loaded_page(struct pmd_loaded_image *loaded,
                                                 uint32_t address)
{
    uint32_t page_address = address & ~(PAGING_PAGE_SIZE - 1u);
    for (uint16_t i = 0; i < loaded->page_count; ++i)
    {
        if (loaded->pages[i].virtual_address == page_address)
            return &loaded->pages[i];
    }
    return NULL;
}

void pmd_unload_elf32(struct paging_address_space *space,
                      struct pmd_loaded_image *loaded)
{
    if (!space || !loaded)
        return;

    for (uint16_t i = 0; i < loaded->page_count; ++i)
    {
        paging_unmap_user_page(space, loaded->pages[i].virtual_address);
        kfree_aligned(loaded->pages[i].physical_address);
        loaded->pages[i].physical_address = NULL;
    }
    loaded->page_count = 0;
    loaded->entry = 0;
    loaded->stack_pointer = 0;
}

int pmd_load_elf32(const void *image, size_t image_size,
                   struct paging_address_space *space,
                   struct pmd_loaded_image *loaded)
{
    if (!image || !space || !loaded)
        return -1;

    clear_bytes(loaded, sizeof(*loaded));
    struct pmd_image_info info;
    if (pmd_validate_elf32(image, image_size, &info) < 0)
        return -1;

    Elf32_Ehdr header;
    copy_bytes(&header, image, sizeof(header));
    const uint8_t *bytes = (const uint8_t *)image;

    for (uint16_t i = 0; i < header.e_phnum; ++i)
    {
        Elf32_Phdr program;
        size_t offset = (size_t)header.e_phoff + (size_t)i * sizeof(program);
        copy_bytes(&program, bytes + offset, sizeof(program));
        if (program.p_type != PT_LOAD || program.p_memsz == 0)
            continue;

        uint32_t segment_end = program.p_vaddr + program.p_memsz;
        uint32_t page = program.p_vaddr & ~(PAGING_PAGE_SIZE - 1u);
        uint32_t end_page = (segment_end + PAGING_PAGE_SIZE - 1u) &
                            ~(PAGING_PAGE_SIZE - 1u);
        for (; page < end_page; page += PAGING_PAGE_SIZE)
        {
            if (loaded->page_count >= PMD_MAX_IMAGE_PAGES - 1u ||
                find_loaded_page(loaded, page))
                goto fail;

            void *physical = kalloc_aligned(PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
            if (!physical)
                goto fail;
            clear_bytes(physical, PAGING_PAGE_SIZE);
            if (paging_map_user_page(space, page,
                                     (uint32_t)(uintptr_t)physical,
                                     (program.p_flags & PF_W) != 0) < 0)
            {
                kfree_aligned(physical);
                goto fail;
            }

            struct pmd_loaded_page *mapping =
                &loaded->pages[loaded->page_count++];
            mapping->virtual_address = page;
            mapping->physical_address = physical;
        }
    }

    void *stack_page = kalloc_aligned(PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
    if (!stack_page)
        goto fail;
    clear_bytes(stack_page, PAGING_PAGE_SIZE);
    if (paging_map_user_page(space, PMD_STACK_PAGE,
                             (uint32_t)(uintptr_t)stack_page, 1) < 0)
    {
        kfree_aligned(stack_page);
        goto fail;
    }
    loaded->pages[loaded->page_count].virtual_address = PMD_STACK_PAGE;
    loaded->pages[loaded->page_count].physical_address = stack_page;
    ++loaded->page_count;

    for (uint16_t i = 0; i < header.e_phnum; ++i)
    {
        Elf32_Phdr program;
        size_t offset = (size_t)header.e_phoff + (size_t)i * sizeof(program);
        copy_bytes(&program, bytes + offset, sizeof(program));
        if (program.p_type != PT_LOAD || program.p_filesz == 0)
            continue;

        for (uint32_t copied = 0; copied < program.p_filesz; ++copied)
        {
            uint32_t address = program.p_vaddr + copied;
            struct pmd_loaded_page *mapping = find_loaded_page(loaded, address);
            if (!mapping)
                goto fail;
            uint32_t page_offset = address & (PAGING_PAGE_SIZE - 1u);
            ((uint8_t *)mapping->physical_address)[page_offset] =
                bytes[program.p_offset + copied];
        }
    }

    loaded->entry = info.entry;
    loaded->stack_pointer = PAGING_USER_BASE + PAGING_USER_REGION_SIZE;
    return 0;

fail:
    pmd_unload_elf32(space, loaded);
    return -1;
}
