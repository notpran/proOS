#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SECTOR_SIZE 512
#define TOTAL_SECTORS 512
#define RESERVED_SECTORS 1
#define FAT_COUNT 1
#define ROOT_ENTRIES 64
#define SECTORS_PER_CLUSTER 1
#define FAT_SECTORS 1
#define ROOT_DIR_SECTORS 4
#define DATA_START (RESERVED_SECTORS + FAT_COUNT * FAT_SECTORS + ROOT_DIR_SECTORS)
#define FONT_SOURCE_PRIMARY "font.bdf"
#define FONT_SOURCE_SECONDARY "assets/font.bdf"
#define FONT_SOURCE_PSF "font.psf"
#define FONT_SOURCE_PSF_FALLBACK "assets/font_256.psf"
#define TEST_PMD_CODE_OFFSET 0x100u
#define TEST_PMD_DATA_OFFSET 0x200u
#define TEST_PMD_IMAGE_CAPACITY (TEST_PMD_DATA_OFFSET + 128u)

static uint8_t image[TOTAL_SECTORS * SECTOR_SIZE];
static uint8_t *fat_area = NULL;
static uint8_t *root_area = NULL;
static uint8_t *data_area = NULL;
static uint16_t next_cluster = 2;
static uint16_t max_clusters = 0;
static uint32_t cluster_bytes = 0;
static int root_entries_used = 0;

static void put_le16(uint8_t *buffer, size_t offset, uint16_t value)
{
    buffer[offset] = (uint8_t)value;
    buffer[offset + 1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *buffer, size_t offset, uint32_t value)
{
    buffer[offset] = (uint8_t)value;
    buffer[offset + 1] = (uint8_t)(value >> 8);
    buffer[offset + 2] = (uint8_t)(value >> 16);
    buffer[offset + 3] = (uint8_t)(value >> 24);
}

static uint32_t build_test_pmd(uint8_t *buffer, size_t capacity)
{
    static const uint8_t code[] = {
        0xB8, 0x00, 0x10, 0x00, 0x40, 0xCD, 0x80,
        0xB8, 0x20, 0x10, 0x00, 0x40, 0xCD, 0x80,
        0xF4, 0xEB, 0xFD
    };
    static const uint8_t message[] = "Hello from the FAT16 .pmd test app.\n";
    const uint32_t data_size = 48u + (uint32_t)(sizeof(message) - 1u);
    const uint32_t image_size = TEST_PMD_DATA_OFFSET + data_size;
    uint32_t program_header_offset = 52u;

    if (!buffer || capacity < image_size)
        return 0;

    memset(buffer, 0, image_size);
    buffer[0] = 0x7F;
    buffer[1] = 'E';
    buffer[2] = 'L';
    buffer[3] = 'F';
    buffer[4] = 1;
    buffer[5] = 1;
    buffer[6] = 1;
    put_le16(buffer, 16, 2);
    put_le16(buffer, 18, 3);
    put_le32(buffer, 20, 1);
    put_le32(buffer, 24, 0x40000000u);
    put_le32(buffer, 28, program_header_offset);
    put_le16(buffer, 40, 52);
    put_le16(buffer, 42, 32);
    put_le16(buffer, 44, 2);

    put_le32(buffer, program_header_offset, 1);
    put_le32(buffer, program_header_offset + 4, TEST_PMD_CODE_OFFSET);
    put_le32(buffer, program_header_offset + 8, 0x40000000u);
    put_le32(buffer, program_header_offset + 12, 0x40000000u);
    put_le32(buffer, program_header_offset + 16, sizeof(code));
    put_le32(buffer, program_header_offset + 20, sizeof(code));
    put_le32(buffer, program_header_offset + 24, 5);
    put_le32(buffer, program_header_offset + 28, 0x100);

    program_header_offset += 32;
    put_le32(buffer, program_header_offset, 1);
    put_le32(buffer, program_header_offset + 4, TEST_PMD_DATA_OFFSET);
    put_le32(buffer, program_header_offset + 8, 0x40001000u);
    put_le32(buffer, program_header_offset + 12, 0x40001000u);
    put_le32(buffer, program_header_offset + 16, data_size);
    put_le32(buffer, program_header_offset + 20, data_size);
    put_le32(buffer, program_header_offset + 24, 6);
    put_le32(buffer, program_header_offset + 28, 0x100);

    memcpy(buffer + TEST_PMD_CODE_OFFSET, code, sizeof(code));
    put_le32(buffer, TEST_PMD_DATA_OFFSET, 0);
    put_le32(buffer, TEST_PMD_DATA_OFFSET + 4, 2);
    put_le32(buffer, TEST_PMD_DATA_OFFSET + 8, 0x40001030u);
    put_le32(buffer, TEST_PMD_DATA_OFFSET + 12, sizeof(message) - 1u);
    put_le32(buffer, TEST_PMD_DATA_OFFSET + 32, 5);
    put_le32(buffer, TEST_PMD_DATA_OFFSET + 36, 1);
    memcpy(buffer + TEST_PMD_DATA_OFFSET + 48, message, sizeof(message) - 1u);

    return image_size;
}

static void write_boot_sector(void)
{
    uint8_t *b = image;
    memset(b, 0, SECTOR_SIZE);
    b[0] = 0xEB;
    b[1] = 0x3C;
    b[2] = 0x90;
    memcpy(b + 3, "PROOS   ", 8);
    b[11] = 0x00;
    b[12] = 0x02; /* 512 bytes per sector */
    b[13] = SECTORS_PER_CLUSTER;
    b[14] = RESERVED_SECTORS & 0xFF;
    b[15] = RESERVED_SECTORS >> 8;
    b[16] = FAT_COUNT;
    b[17] = ROOT_ENTRIES & 0xFF;
    b[18] = ROOT_ENTRIES >> 8;
    b[19] = TOTAL_SECTORS & 0xFF;
    b[20] = TOTAL_SECTORS >> 8;
    b[21] = 0xF8;
    b[22] = FAT_SECTORS & 0xFF;
    b[23] = FAT_SECTORS >> 8;
    b[24] = 0x01;
    b[26] = 0x01;
    b[28] = 0x00;
    b[29] = 0x00;
    b[36] = 'F';
    b[37] = 'A';
    b[38] = 'T';
    b[39] = '1';
    b[40] = '6';
    b[41] = ' ';
    b[42] = ' ';
    b[43] = ' ';
    b[44] = ' ';
    b[510] = 0x55;
    b[511] = 0xAA;
}

static void set_fat_entry(uint16_t cluster, uint16_t value)
{
    uint8_t *entry = fat_area + (size_t)cluster * 2u;
    entry[0] = (uint8_t)(value & 0xFF);
    entry[1] = (uint8_t)((value >> 8) & 0xFF);
}

static void filesystem_init(void)
{
    memset(image, 0, sizeof(image));
    write_boot_sector();

    fat_area = image + RESERVED_SECTORS * SECTOR_SIZE;
    root_area = image + (RESERVED_SECTORS + FAT_COUNT * FAT_SECTORS) * SECTOR_SIZE;
    data_area = image + DATA_START * SECTOR_SIZE;

    memset(fat_area, 0, FAT_SECTORS * SECTOR_SIZE);
    memset(root_area, 0, ROOT_DIR_SECTORS * SECTOR_SIZE);
    memset(data_area, 0, (TOTAL_SECTORS - DATA_START) * SECTOR_SIZE);

    set_fat_entry(0, 0xFFF8);
    set_fat_entry(1, 0xFFFF);

    next_cluster = 2;
    max_clusters = (uint16_t)((TOTAL_SECTORS - DATA_START) / SECTORS_PER_CLUSTER);
    cluster_bytes = SECTOR_SIZE * SECTORS_PER_CLUSTER;
    root_entries_used = 0;
}

static void append_file(const char name[11], const uint8_t *data, uint32_t size)
{
    if (!data || root_entries_used >= ROOT_ENTRIES)
        return;

    uint32_t clusters_needed = (size + cluster_bytes - 1) / cluster_bytes;
    uint16_t start_cluster = 0;

    if (clusters_needed > 0)
    {
        uint32_t used = (uint32_t)(next_cluster - 2);
        if (used + clusters_needed > max_clusters)
        {
            fprintf(stderr, "[fat16_image] skipping %.*s (insufficient space)\n", 11, name);
            return;
        }

        start_cluster = next_cluster;
        uint16_t cluster = start_cluster;
        uint32_t remaining = size;
        uint8_t *dst = data_area + (size_t)(cluster - 2u) * cluster_bytes;

        while (clusters_needed-- > 0)
        {
            uint32_t to_copy = (remaining < cluster_bytes) ? remaining : cluster_bytes;
            if (to_copy > 0)
                memcpy(dst, data, to_copy);
            if (to_copy < cluster_bytes)
                memset(dst + to_copy, 0, cluster_bytes - to_copy);

            remaining -= to_copy;
            data += to_copy;

            uint16_t value = (remaining > 0) ? (uint16_t)(cluster + 1) : 0xFFFF;
            set_fat_entry(cluster, value);

            ++cluster;
            dst += cluster_bytes;
        }

        next_cluster = start_cluster + (uint16_t)((size + cluster_bytes - 1) / cluster_bytes);
    }

    uint8_t *entry = root_area + (size_t)root_entries_used * 32u;
    memset(entry, 0, 32);
    memcpy(entry, name, 11);
    entry[11] = 0x20;
    entry[26] = (uint8_t)(start_cluster & 0xFF);
    entry[27] = (uint8_t)(start_cluster >> 8);
    entry[28] = (uint8_t)(size & 0xFF);
    entry[29] = (uint8_t)((size >> 8) & 0xFF);
    entry[30] = (uint8_t)((size >> 16) & 0xFF);
    entry[31] = (uint8_t)((size >> 24) & 0xFF);

    ++root_entries_used;
}

static uint16_t store_clusters(const uint8_t *data, uint32_t size)
{
    uint32_t clusters_needed = (size + cluster_bytes - 1) / cluster_bytes;
    uint16_t start_cluster;
    uint16_t cluster;
    uint32_t remaining = size;
    uint8_t *dst;

    if (clusters_needed == 0)
        return 0;
    if ((uint32_t)(next_cluster - 2) + clusters_needed > max_clusters)
        return 0;
    start_cluster = next_cluster;
    cluster = start_cluster;
    dst = data_area + (size_t)(cluster - 2u) * cluster_bytes;
    while (clusters_needed-- > 0)
    {
        uint32_t to_copy = remaining < cluster_bytes ? remaining : cluster_bytes;
        if (data && to_copy > 0)
            memcpy(dst, data, to_copy);
        if (to_copy < cluster_bytes)
            memset(dst + to_copy, 0, cluster_bytes - to_copy);
        data = data ? data + to_copy : data;
        remaining -= to_copy;
        set_fat_entry(cluster, remaining > 0 ? (uint16_t)(cluster + 1) : 0xFFFF);
        ++cluster;
        dst += cluster_bytes;
    }
    next_cluster = cluster;
    return start_cluster;
}

static void write_entry(uint8_t *area, int index, const char name[11], uint8_t attr,
                        uint16_t cluster, uint32_t size)
{
    uint8_t *entry = area + (size_t)index * 32u;
    memset(entry, 0, 32);
    memcpy(entry, name, 11);
    entry[11] = attr;
    entry[26] = (uint8_t)(cluster & 0xFF);
    entry[27] = (uint8_t)(cluster >> 8);
    entry[28] = (uint8_t)(size & 0xFF);
    entry[29] = (uint8_t)((size >> 8) & 0xFF);
    entry[30] = (uint8_t)((size >> 16) & 0xFF);
    entry[31] = (uint8_t)((size >> 24) & 0xFF);
}

/* Create a subdirectory in the root or in dir_cluster; returns its cluster. */
static uint16_t make_subdir(uint16_t parent_cluster, const char name[11])
{
    static const char dot[11] = {'.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    static const char dotdot[11] = {'.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    uint16_t cluster = store_clusters(NULL, cluster_bytes);
    uint8_t *dir_area;
    uint8_t *parent_area;
    int slot;

    if (cluster == 0)
        return 0;
    dir_area = data_area + (size_t)(cluster - 2u) * cluster_bytes;
    write_entry(dir_area, 0, dot, 0x10, cluster, 0);
    write_entry(dir_area, 1, dotdot, 0x10, parent_cluster, 0);

    if (parent_cluster == 0)
    {
        if (root_entries_used >= ROOT_ENTRIES)
            return 0;
        write_entry(root_area, root_entries_used, name, 0x10, cluster, 0);
        ++root_entries_used;
        return cluster;
    }
    parent_area = data_area + (size_t)(parent_cluster - 2u) * cluster_bytes;
    for (slot = 0; slot < (int)(cluster_bytes / 32u); ++slot)
    {
        if (parent_area[(size_t)slot * 32u] == 0)
        {
            write_entry(parent_area, slot, name, 0x10, cluster, 0);
            return cluster;
        }
    }
    return 0;
}

static void append_file_in_dir(uint16_t dir_cluster, const char name[11],
                               const uint8_t *data, uint32_t size)
{
    uint8_t *dir_area;
    int slot;
    if (dir_cluster < 2 || !data)
        return;
    dir_area = data_area + (size_t)(dir_cluster - 2u) * cluster_bytes;
    for (slot = 0; slot < (int)(cluster_bytes / 32u); ++slot)
    {
        if (dir_area[(size_t)slot * 32u] == 0)
        {
            write_entry(dir_area, slot, name, 0x20,
                        store_clusters(data, size), size);
            return;
        }
    }
}

static uint8_t *load_file(const char *path, uint32_t *size_out)
{
    if (size_out)
        *size_out = 0;

    if (!path)
        return NULL;

    struct stat st;
    if (stat(path, &st) != 0)
        return NULL;
    if (st.st_size <= 0)
        return NULL;

    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    uint8_t *buffer = (uint8_t *)malloc((size_t)st.st_size);
    if (!buffer)
    {
        fclose(f);
        return NULL;
    }

    size_t read = fread(buffer, 1, (size_t)st.st_size, f);
    fclose(f);
    if (read != (size_t)st.st_size)
    {
        free(buffer);
        return NULL;
    }

    if (size_out)
        *size_out = (uint32_t)read;
    return buffer;
}

struct font_source
{
    const char *path;
    int is_bdf;
};

static uint8_t *load_font_file(uint32_t *size_out, int *is_bdf)
{
    static const struct font_source paths[] = {
        {FONT_SOURCE_PRIMARY, 1},
        {FONT_SOURCE_SECONDARY, 1},
        {FONT_SOURCE_PSF, 0},
        {FONT_SOURCE_PSF_FALLBACK, 0}
    };

    if (is_bdf)
        *is_bdf = 0;

    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i)
    {
        FILE *f = fopen(paths[i].path, "rb");
        if (!f)
            continue;

        if (fseek(f, 0, SEEK_END) != 0)
        {
            fclose(f);
            continue;
        }
        long len = ftell(f);
        if (len <= 0)
        {
            fclose(f);
            continue;
        }
        rewind(f);

        uint8_t *buffer = (uint8_t *)malloc((size_t)len);
        if (!buffer)
        {
            fclose(f);
            continue;
        }
        size_t read = fread(buffer, 1, (size_t)len, f);
        fclose(f);
        if (read != (size_t)len)
        {
            free(buffer);
            continue;
        }

        if (size_out)
            *size_out = (uint32_t)len;

        if (is_bdf)
            *is_bdf = paths[i].is_bdf;

        printf("[fat16_image] embedded %s (%lu bytes)\n", paths[i].path, (unsigned long)len);
        return buffer;
    }

    return NULL;
}

static void build_image(void)
{
    filesystem_init();

    static const char readme_name[11] = {'R','E','A','D','M','E',' ',' ','T','X','T'};
    static const char readme_text[] = "Hello from proOS FAT16!\n";
    append_file(readme_name, (const uint8_t *)readme_text, (uint32_t)strlen(readme_text));

    uint32_t pmd_size = 0;
    uint8_t *pmd_data = load_file("build/hello.pmd", &pmd_size);
    uint8_t test_pmd[TEST_PMD_IMAGE_CAPACITY];
    if (!pmd_data)
    {
        pmd_size = build_test_pmd(test_pmd, sizeof(test_pmd));
        pmd_data = test_pmd;
    }
    uint32_t font_size = 0;
    int font_is_bdf = 0;
    uint8_t *font_data = load_font_file(&font_size, &font_is_bdf);
    if (font_data && font_size > 0)
    {
        static const char font_psf_name[11] = {'F','O','N','T',' ',' ',' ',' ','P','S','F'};
        static const char font_bdf_name[11] = {'F','O','N','T',' ',' ',' ',' ','B','D','F'};
        const char *name = font_is_bdf ? font_bdf_name : font_psf_name;
        append_file(name, font_data, font_size);
        free(font_data);
    }

    uint32_t stub_size = 0;
    uint8_t *stub_data = load_file("build/modules/stub.kmd", &stub_size);
    if (stub_data && stub_size > 0)
    {
        static const char stub_name[11] = {'S','T','U','B',' ',' ',' ',' ','K','M','D'};
        append_file(stub_name, stub_data, stub_size);
        printf("[fat16_image] embedded build/modules/stub.kmd (%u bytes)\n", (unsigned)stub_size);
        free(stub_data);
    }

    /* Sample installable bundle: HELLO.PMD/ on the boot volume root. Install
     * it in the shell with: pkg install /Volumes/Disk0/HELLO.PMD */
    {
        static const char bundle_name[11] = {'H','E','L','L','O',' ',' ',' ','P','M','D'};
        static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
        static const char assets_name[11] = {'A','S','S','E','T','S',' ',' ',' ',' ',' '};
        static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
        static const char hello_elf_name[11] = {'H','E','L','L','O',' ',' ',' ','E','L','F'};
        static const char icon_name[11] = {'I','C','O','N',' ',' ',' ',' ','B','M','P'};
        static const char manifest_text[] =
            "format=1\n"
            "id=hello\n"
            "name=Hello\n"
            "version=0.1.0\n"
            "entry=BIN/HELLO.ELF\n"
            "icon=ASSETS/ICON.BMP\n";
        uint16_t bundle = make_subdir(0, bundle_name);
        uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;
        uint16_t assets_dir = bundle ? make_subdir(bundle, assets_name) : 0;

        if (bundle)
            append_file_in_dir(bundle, manifest_name,
                               (const uint8_t *)manifest_text,
                               (uint32_t)strlen(manifest_text));
        if (bin_dir && pmd_data && pmd_size > 0)
            append_file_in_dir(bin_dir, hello_elf_name, pmd_data, pmd_size);
        {
            uint32_t icon_size = 0;
            uint8_t *icon_data = load_file("assets/hello-icon.bmp", &icon_size);
            if (assets_dir && icon_data && icon_size > 0)
                append_file_in_dir(assets_dir, icon_name, icon_data, icon_size);
            free(icon_data);
        }
        printf("[fat16_image] embedded HELLO.PMD bundle (install: pkg install /Volumes/Disk0/HELLO.PMD)\n");
    }

    /* EDITOR.PMD bundle: install with pkg install /Volumes/Disk0/EDITOR.PMD */
    {
        static const char bundle_name[11] = {'E','D','I','T','O','R',' ',' ','P','M','D'};
        static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
        static const char assets_name[11] = {'A','S','S','E','T','S',' ',' ',' ',' ',' '};
        static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
        static const char editor_elf_name[11] = {'E','D','I','T','O','R',' ',' ','E','L','F'};
        static const char icon_name[11] = {'I','C','O','N',' ',' ',' ',' ','B','M','P'};
        static const char manifest_text[] =
            "format=1\n"
            "id=editor\n"
            "name=Editor\n"
            "version=0.1.0\n"
            "entry=BIN/EDITOR.ELF\n"
            "icon=ASSETS/ICON.BMP\n";
        uint16_t bundle = make_subdir(0, bundle_name);
        uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;
        uint16_t assets_dir = bundle ? make_subdir(bundle, assets_name) : 0;

        uint32_t editor_size = 0;
        uint8_t *editor_data = load_file("build/editor.pmd", &editor_size);
        uint32_t icon_size = 0;
        uint8_t *icon_data = load_file("assets/editor-icon.bmp", &icon_size);

        if (bundle)
            append_file_in_dir(bundle, manifest_name,
                               (const uint8_t *)manifest_text,
                               (uint32_t)strlen(manifest_text));
        if (bin_dir && editor_data && editor_size > 0)
            append_file_in_dir(bin_dir, editor_elf_name, editor_data, editor_size);
        if (assets_dir && icon_data && icon_size > 0)
            append_file_in_dir(assets_dir, icon_name, icon_data, icon_size);
        free(editor_data);
        free(icon_data);
        printf("[fat16_image] embedded EDITOR.PMD bundle (install: pkg install /Volumes/Disk0/EDITOR.PMD)\n");
    }

    /* TERMINAL.PMD bundle: install with pkg install /Volumes/Disk0/TERMINAL.PMD */
    {
        static const char bundle_name[11] = {'T','E','R','M','I','N','A','L','P','M','D'};
        static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
        static const char assets_name[11] = {'A','S','S','E','T','S',' ',' ',' ',' ',' '};
        static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
        static const char terminal_elf_name[11] = {'T','E','R','M','I','N','A','L','E','L','F'};
        static const char icon_name[11] = {'I','C','O','N',' ',' ',' ',' ','B','M','P'};
        static const char manifest_text[] =
            "format=1\n"
            "id=terminal\n"
            "name=Terminal\n"
            "version=0.1.0\n"
            "entry=BIN/TERMINAL.ELF\n"
            "icon=ASSETS/ICON.BMP\n";
        uint16_t bundle = make_subdir(0, bundle_name);
        uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;
        uint16_t assets_dir = bundle ? make_subdir(bundle, assets_name) : 0;

        uint32_t terminal_size = 0;
        uint8_t *terminal_data = load_file("build/terminal.pmd", &terminal_size);
        uint32_t icon_size = 0;
        uint8_t *icon_data = load_file("assets/terminal-icon.bmp", &icon_size);

        if (bundle)
            append_file_in_dir(bundle, manifest_name,
                               (const uint8_t *)manifest_text,
                               (uint32_t)strlen(manifest_text));
        if (bin_dir && terminal_data && terminal_size > 0)
            append_file_in_dir(bin_dir, terminal_elf_name, terminal_data, terminal_size);
        if (assets_dir && icon_data && icon_size > 0)
            append_file_in_dir(assets_dir, icon_name, icon_data, icon_size);
        free(terminal_data);
        free(icon_data);
        printf("[fat16_image] embedded TERMINAL.PMD bundle (install: pkg install /Volumes/Disk0/TERMINAL.PMD)\n");
    }

    /* FILES.PMD bundle (Yazi-style TUI file manager). */
    {
        static const char bundle_name[11] = {'F','I','L','E','S',' ',' ',' ','P','M','D'};
        static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
        static const char assets_name[11] = {'A','S','S','E','T','S',' ',' ',' ',' ',' '};
        static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
        static const char files_elf_name[11] = {'F','I','L','E','S',' ',' ',' ','E','L','F'};
        static const char icon_name[11] = {'I','C','O','N',' ',' ',' ',' ','B','M','P'};
        static const char manifest_text[] =
            "format=1\n"
            "id=files\n"
            "name=Files\n"
            "version=0.1.0\n"
            "entry=BIN/FILES.ELF\n"
            "icon=ASSETS/ICON.BMP\n";
        uint16_t bundle = make_subdir(0, bundle_name);
        uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;
        uint16_t assets_dir = bundle ? make_subdir(bundle, assets_name) : 0;

        uint32_t files_size = 0;
        uint8_t *files_data = load_file("build/files.pmd", &files_size);
        uint32_t icon_size = 0;
        uint8_t *icon_data = load_file("assets/files-icon.bmp", &icon_size);

        if (bundle)
            append_file_in_dir(bundle, manifest_name,
                               (const uint8_t *)manifest_text,
                               (uint32_t)strlen(manifest_text));
        if (bin_dir && files_data && files_size > 0)
            append_file_in_dir(bin_dir, files_elf_name, files_data, files_size);
        if (assets_dir && icon_data && icon_size > 0)
            append_file_in_dir(assets_dir, icon_name, icon_data, icon_size);
        free(files_data);
        free(icon_data);
        printf("[fat16_image] embedded FILES.PMD bundle (install: pkg install /Volumes/Disk0/FILES.PMD)\n");
    }

    /* BROWSER.PMD bundle (Lynx/w3m-style TUI browser). */
    {
        static const char bundle_name[11] = {'B','R','O','W','S','E','R',' ','P','M','D'};
        static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
        static const char assets_name[11] = {'A','S','S','E','T','S',' ',' ',' ',' ',' '};
        static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
        static const char browser_elf_name[11] = {'B','R','O','W','S','E','R',' ','E','L','F'};
        static const char icon_name[11] = {'I','C','O','N',' ',' ',' ',' ','B','M','P'};
        static const char manifest_text[] =
            "format=1\n"
            "id=browser\n"
            "name=Browser\n"
            "version=0.1.0\n"
            "entry=BIN/BROWSER.ELF\n"
            "icon=ASSETS/ICON.BMP\n";
        uint16_t bundle = make_subdir(0, bundle_name);
        uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;
        uint16_t assets_dir = bundle ? make_subdir(bundle, assets_name) : 0;

        uint32_t browser_size = 0;
        uint8_t *browser_data = load_file("build/browser.pmd", &browser_size);
        uint32_t icon_size = 0;
        uint8_t *icon_data = load_file("assets/browser-icon.bmp", &icon_size);

        if (bundle)
            append_file_in_dir(bundle, manifest_name,
                               (const uint8_t *)manifest_text,
                               (uint32_t)strlen(manifest_text));
        if (bin_dir && browser_data && browser_size > 0)
            append_file_in_dir(bin_dir, browser_elf_name, browser_data, browser_size);
        if (assets_dir && icon_data && icon_size > 0)
            append_file_in_dir(assets_dir, icon_name, icon_data, icon_size);
        free(browser_data);
        free(icon_data);
        printf("[fat16_image] embedded BROWSER.PMD bundle (install: pkg install /Volumes/Disk0/BROWSER.PMD)\n");
    }

    /* CUSTOM.PMD bundle: embeds build/custom.pmd (`make app`) when present,
     * so a locally built C/C++/asm app can be run in-guest. */
    {
        uint32_t custom_size = 0;
        uint8_t *custom_data = load_file("build/custom.pmd", &custom_size);
        if (custom_data && custom_size > 0)
        {
            static const char bundle_name[11] = {'C','U','S','T','O','M',' ',' ','P','M','D'};
            static const char bin_name[11] = {'B','I','N',' ',' ',' ',' ',' ',' ',' ',' '};
            static const char manifest_name[11] = {'M','A','N','I','F','E','S','T','I','N','I'};
            static const char custom_elf_name[11] = {'C','U','S','T','O','M',' ','E','L','F'};
            static const char manifest_text[] =
                "format=1\n"
                "id=custom\n"
                "name=Custom\n"
                "version=0.1.0\n"
                "entry=BIN/CUSTOM.ELF\n";
            uint16_t bundle = make_subdir(0, bundle_name);
            uint16_t bin_dir = bundle ? make_subdir(bundle, bin_name) : 0;

            if (bundle)
                append_file_in_dir(bundle, manifest_name,
                                   (const uint8_t *)manifest_text,
                                   (uint32_t)strlen(manifest_text));
            if (bin_dir)
                append_file_in_dir(bin_dir, custom_elf_name, custom_data, custom_size);
            printf("[fat16_image] embedded CUSTOM.PMD bundle from build/custom.pmd\n");
        }
        free(custom_data);
    }

    /* Sample HTML page for BROWSER.PMD (file:///Volumes/Disk0/HOME.HTM). */
    {
        static const char home_name[11] = {'H','O','M','E',' ',' ',' ',' ','H','T','M'};
        static const char home_html[] =
            "<title>proOS Local Home</title>"
            "<h1>proOS Local Portal</h1>"
            "<p>Loaded directly from FAT16 via file://</p>"
            "<li><a href=\"about:proos\">Browser Home</a></li>"
            "<li><a href=\"about:sys\">System Info</a></li>"
            "<li><a href=\"file:///Volumes/Disk0/README.TXT\">README.TXT</a></li>";
        append_file(home_name, (const uint8_t *)home_html, (uint32_t)strlen(home_html));
    }

    if (pmd_data != test_pmd)
        free(pmd_data);
}

#ifndef FAT16_IMAGE_STANDALONE
size_t fat16_image_generate(uint8_t *buffer, size_t max_len)
{
    if (!buffer || max_len < sizeof(image))
        return 0;
    build_image();
    memcpy(buffer, image, sizeof(image));
    return sizeof(image);
}
#else
int main(int argc, char **argv)
{
    build_image();
    const char *path = (argc > 1) ? argv[1] : NULL;

    if (path)
    {
        FILE *f = fopen(path, "wb");
        if (!f)
            return 1;
        fwrite(image, 1, sizeof(image), f);
        fclose(f);
    }
    else
    {
        fwrite(image, 1, sizeof(image), stdout);
    }
    return 0;
}
#endif
