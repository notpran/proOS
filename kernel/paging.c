#include "paging.h"

#include "memory.h"

#include <stddef.h>
#include <stdint.h>

#define PAGE_DIRECTORY_ENTRIES 1024u
#define PAGE_TABLE_ENTRIES     1024u
#define PAGE_PRESENT           0x001u
#define PAGE_WRITABLE          0x002u
#define PAGE_USER              0x004u
#define PAGE_LARGE             0x080u
#define PAGE_ADDRESS_MASK      0xFFFFF000u
#define LARGE_PAGE_ADDRESS_MASK 0xFFC00000u
#define PAGE_DIRECTORY_USER_INDEX (PAGING_USER_BASE >> 22)

static uint32_t *kernel_page_directory;
static uint32_t *identity_page_tables;
static int paging_ready;
static int large_pages_enabled;
static uint32_t *active_page_directory;
static size_t paging_pages_used;

static void invalidate_page(uint32_t address)
{
    __asm__ __volatile__("invlpg (%0)" : : "r"((uintptr_t)address) : "memory");
}

static int cpu_supports_large_pages(void)
{
    uint32_t eax = 1u;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
    __asm__ __volatile__("cpuid"
                         : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    (void)ebx;
    (void)ecx;
    return (edx & (1u << 3)) != 0;
}

static void fill_identity_page_table(uint32_t *table, uint32_t physical_base)
{
    for (uint32_t i = 0; i < PAGE_TABLE_ENTRIES; ++i)
        table[i] = physical_base + i * PAGING_PAGE_SIZE |
                   PAGE_PRESENT | PAGE_WRITABLE;
}

int paging_init(void)
{
    uint32_t *page_directory;
    if (paging_ready)
        return 0;

    page_directory = (uint32_t *)kalloc_aligned(PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
    if (!page_directory)
        return -1;

    for (uint32_t i = 0; i < PAGE_DIRECTORY_ENTRIES; ++i)
        page_directory[i] = 0;

    large_pages_enabled = cpu_supports_large_pages();
    if (large_pages_enabled)
    {
        uint32_t cr4;
        for (uint32_t i = 0; i < PAGE_DIRECTORY_ENTRIES; ++i)
            page_directory[i] = (i << 22) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_LARGE;
        __asm__ __volatile__("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= 1u << 4;
        __asm__ __volatile__("mov %0, %%cr4" : : "r"(cr4) : "memory");
    }
    else
    {
        identity_page_tables = (uint32_t *)kalloc_aligned(
            PAGE_DIRECTORY_ENTRIES * PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
        if (!identity_page_tables)
        {
            kfree_aligned(page_directory);
            return -1;
        }

        for (uint32_t i = 0; i < PAGE_DIRECTORY_ENTRIES; ++i)
        {
            uint32_t *table = identity_page_tables + i * PAGE_TABLE_ENTRIES;
            fill_identity_page_table(table, i << 22);
            page_directory[i] = ((uint32_t)(uintptr_t)table) |
                                PAGE_PRESENT | PAGE_WRITABLE;
        }
    }

    uint32_t directory_address = (uint32_t)(uintptr_t)page_directory;
    uint32_t cr0;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(directory_address) : "memory");
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= (1u << 31) | (1u << 16);
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(cr0) : "memory");

    kernel_page_directory = page_directory;
    active_page_directory = page_directory;
    paging_ready = 1;
    return 0;
}

int paging_is_enabled(void)
{
    return paging_ready;
}

void paging_switch(const struct paging_address_space *space)
{
    uint32_t *directory = (space && space->page_directory)
                              ? space->page_directory
                              : kernel_page_directory;
    if (!paging_ready || !directory || directory == active_page_directory)
        return;

    uint32_t address = (uint32_t)(uintptr_t)directory;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(address) : "memory");
    active_page_directory = directory;
}

int paging_address_space_create(struct paging_address_space *space)
{
    if (!paging_ready || !space)
        return -1;

    space->page_directory = NULL;
    space->user_page_table = NULL;
    uint32_t *directory = (uint32_t *)kalloc_aligned(PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
    uint32_t *user_table = (uint32_t *)kalloc_aligned(PAGING_PAGE_SIZE, PAGING_PAGE_SIZE);
    if (!directory || !user_table)
    {
        kfree_aligned(directory);
        kfree_aligned(user_table);
        return -1;
    }

    for (uint32_t i = 0; i < PAGE_DIRECTORY_ENTRIES; ++i)
        directory[i] = kernel_page_directory[i];

    if (large_pages_enabled)
    {
        fill_identity_page_table(user_table,
                                 PAGE_DIRECTORY_USER_INDEX << 22);
    }
    else
    {
        const uint32_t *kernel_user_table =
            identity_page_tables + PAGE_DIRECTORY_USER_INDEX * PAGE_TABLE_ENTRIES;
        for (uint32_t i = 0; i < PAGE_TABLE_ENTRIES; ++i)
            user_table[i] = kernel_user_table[i];
    }

    directory[PAGE_DIRECTORY_USER_INDEX] =
        ((uint32_t)(uintptr_t)user_table) |
        PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER;
    space->page_directory = directory;
    space->user_page_table = user_table;
    return 0;
}

void paging_address_space_destroy(struct paging_address_space *space)
{
    if (!space)
        return;
    if (space->page_directory == active_page_directory)
        paging_switch(NULL);
    kfree_aligned(space->user_page_table);
    kfree_aligned(space->page_directory);
    space->user_page_table = NULL;
    space->page_directory = NULL;
}

int paging_map_user_page(struct paging_address_space *space, uint32_t virtual_address,
                         uint32_t physical_address, int writable)
{
    if (!space || !space->user_page_table ||
        virtual_address < PAGING_USER_BASE ||
        virtual_address >= PAGING_USER_BASE + PAGING_USER_REGION_SIZE ||
        physical_address % PAGING_PAGE_SIZE != 0 ||
        virtual_address % PAGING_PAGE_SIZE != 0)
        return -1;

    uint32_t index = (virtual_address - PAGING_USER_BASE) / PAGING_PAGE_SIZE;
    if (space->user_page_table[index] & PAGE_USER)
        return -1;

    uint32_t flags = PAGE_PRESENT | PAGE_USER;
    if (writable)
        flags |= PAGE_WRITABLE;
    space->user_page_table[index] = (physical_address & PAGE_ADDRESS_MASK) | flags;
    if (space->page_directory == active_page_directory)
        invalidate_page(virtual_address);
    return 0;
}

int paging_unmap_user_page(struct paging_address_space *space, uint32_t virtual_address)
{
    if (!space || !space->user_page_table ||
        virtual_address < PAGING_USER_BASE ||
        virtual_address >= PAGING_USER_BASE + PAGING_USER_REGION_SIZE ||
        virtual_address % PAGING_PAGE_SIZE != 0)
        return -1;

    uint32_t index = (virtual_address - PAGING_USER_BASE) / PAGING_PAGE_SIZE;
    if (!(space->user_page_table[index] & PAGE_USER))
        return -1;

    space->user_page_table[index] =
        virtual_address | PAGE_PRESENT | PAGE_WRITABLE;
    if (space->page_directory == active_page_directory)
        invalidate_page(virtual_address);
    return 0;
}

int paging_user_range_accessible(const struct paging_address_space *space,
                                 uint32_t address, uint32_t length, int writable)
{
    if (!space || !space->page_directory || !space->user_page_table)
        return 0;
    if (length == 0)
        return 1;
    if (address < PAGING_USER_BASE ||
        address >= PAGING_USER_BASE + PAGING_USER_REGION_SIZE ||
        length > PAGING_USER_BASE + PAGING_USER_REGION_SIZE - address)
        return 0;

    uint32_t end = address + length;
    uint32_t page = address & ~(PAGING_PAGE_SIZE - 1u);
    uint32_t last_page = (end - 1u) & ~(PAGING_PAGE_SIZE - 1u);
    for (;;)
    {
        uint32_t index = (page - PAGING_USER_BASE) / PAGING_PAGE_SIZE;
        uint32_t entry = space->user_page_table[index];
        if ((entry & (PAGE_PRESENT | PAGE_USER)) !=
                (PAGE_PRESENT | PAGE_USER) ||
            (writable && !(entry & PAGE_WRITABLE)))
            return 0;
        if (page == last_page)
            break;
        page += PAGING_PAGE_SIZE;
    }
    return 1;
}

void *paging_alloc_pages(size_t page_count)
{
    if (page_count == 0 || page_count > ((size_t)-1) / PAGING_PAGE_SIZE)
        return NULL;

    size_t bytes = page_count * PAGING_PAGE_SIZE;
    uint8_t *ptr = (uint8_t *)kalloc_aligned(bytes, PAGING_PAGE_SIZE);
    if (!ptr)
        return NULL;

    for (size_t i = 0; i < bytes; ++i)
        ptr[i] = 0;
    paging_pages_used += page_count;
    return ptr;
}

void paging_free_pages(void *ptr, size_t page_count)
{
    if (!ptr)
        return;
    if (page_count <= paging_pages_used)
        paging_pages_used -= page_count;
    else
        paging_pages_used = 0;
    kfree_aligned(ptr);
}

size_t paging_pages_in_use(void)
{
    return paging_pages_used;
}

int paging_range_mapped(uintptr_t address, size_t length)
{
    if (!paging_ready || !kernel_page_directory)
        return 0;
    if (length == 0)
        return 1;

    uintptr_t page = address & ~(uintptr_t)(PAGING_PAGE_SIZE - 1u);
    uintptr_t last = (address + length - 1u) & ~(uintptr_t)(PAGING_PAGE_SIZE - 1u);
    for (;;)
    {
        uint32_t dir_index = (uint32_t)(page >> 22);
        uint32_t entry = kernel_page_directory[dir_index];
        if ((entry & PAGE_PRESENT) == 0)
            return 0;
        if (!large_pages_enabled)
        {
            uint32_t *table = identity_page_tables + dir_index * PAGE_TABLE_ENTRIES;
            uint32_t pte = table[(page >> 12) & (PAGE_TABLE_ENTRIES - 1u)];
            if ((pte & PAGE_PRESENT) == 0)
                return 0;
        }
        if (page == last)
            break;
        page += PAGING_PAGE_SIZE;
    }
    return 1;
}
