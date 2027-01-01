/* pmdtool - host CLI for proOS PMD package bundles.
 *
 * Commands:
 *   pmdtool list <repo>
 *   pmdtool search <repo> [query]
 *   pmdtool query <repo> <id>
 *   pmdtool verify <bundle-dir>
 *   pmdtool pack <src-dir> -o <repo-dir> [--id ID] [--name NAME] [--version V]
 *   pmdtool repack <bundle-dir> -o <repo-dir>
 *   pmdtool build <source.c> -o <repo-dir> [--id ID] [--name NAME] [--version V]
 *
 * A bundle is a directory named <ID>.PMD containing MANIFEST.INI and files in
 * FAT 8.3 layout. pack/repack detect the entry ELF32/i386 image and version,
 * compute SHA-256 and write MANIFEST.INI. build compiles a C source with the
 * freestanding apps/ SDK and packages the result.
 */
#define _XOPEN_SOURCE 700

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../kernel/sha256.h"

#define PATH_CAP 1024
#define MAX_BUNDLE_FILES 128
#define MAX_FILE_BYTES 8191

struct manifest
{
    char format[8];
    char id[9];
    char name[33];
    char version[8];
    char entry[64];
    char icon[64];
    char sha256[SHA256_HEX_SIZE + 1];
    int has_icon;
    int has_sha256;
};

struct options
{
    const char *id;
    const char *name;
    const char *version;
    const char *output;
};

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    if (!src)
        src = "";
    snprintf(dst, cap, "%s", src);
}

static int text_equal_ci(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static int ends_with_ci(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);
    if (suffix_len > text_len)
        return 0;
    return text_equal_ci(text + text_len - suffix_len, suffix);
}

static int contains_ci(const char *haystack, const char *needle)
{
    if (!needle || !*needle)
        return 1;
    size_t needle_len = strlen(needle);
    for (const char *p = haystack; *p; ++p)
    {
        size_t i = 0;
        while (i < needle_len && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == needle_len)
            return 1;
    }
    return 0;
}

static void to_upper(char *text)
{
    for (; *text; ++text)
        *text = (char)toupper((unsigned char)*text);
}

static int join_path(char *out, size_t cap, const char *a, const char *b)
{
    int written = snprintf(out, cap, "%s/%s", a, b);
    return (written > 0 && (size_t)written < cap) ? 0 : -1;
}

static int read_file(const char *path, unsigned char **out_data, size_t *out_len)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        return -1;
    }
    long size = ftell(file);
    if (size < 0)
    {
        fclose(file);
        return -1;
    }
    rewind(file);
    unsigned char *data = (unsigned char *)malloc((size_t)size + 1);
    if (!data)
    {
        fclose(file);
        return -1;
    }
    size_t got = (size > 0) ? fread(data, 1, (size_t)size, file) : 0;
    fclose(file);
    if (got != (size_t)size)
    {
        free(data);
        return -1;
    }
    data[size] = '\0';
    *out_data = data;
    *out_len = (size_t)size;
    return 0;
}

static int write_file(const char *path, const void *data, size_t length)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return -1;
    size_t wrote = (length > 0) ? fwrite(data, 1, length, file) : 0;
    int close_result = fclose(file);
    return (wrote == length && close_result == 0) ? 0 : -1;
}

static int mkdir_p(const char *path)
{
    char buffer[PATH_CAP];
    if (!path || !*path || strlen(path) >= sizeof(buffer))
        return -1;
    copy_str(buffer, sizeof(buffer), path);
    for (char *p = buffer + 1; *p; ++p)
    {
        if (*p == '/')
        {
            *p = '\0';
            if (mkdir(buffer, 0755) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(buffer, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return -1;
    if (!S_ISDIR(st.st_mode))
        return unlink(path);
    DIR *dir = opendir(path);
    if (!dir)
        return -1;
    struct dirent *entry;
    int result = 0;
    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char child[PATH_CAP];
        if (join_path(child, sizeof(child), path, entry->d_name) < 0)
        {
            result = -1;
            continue;
        }
        if (remove_tree(child) < 0)
            result = -1;
    }
    closedir(dir);
    if (rmdir(path) != 0)
        result = -1;
    return result;
}

static int copy_file(const char *src, const char *dst)
{
    unsigned char *data = NULL;
    size_t length = 0;
    if (read_file(src, &data, &length) < 0)
        return -1;
    int result = write_file(dst, data, length);
    free(data);
    return result;
}

static int id_valid(const char *id)
{
    size_t len = strlen(id);
    if (len == 0 || len > 8)
        return 0;
    for (size_t i = 0; i < len; ++i)
    {
        unsigned char ch = (unsigned char)id[i];
        if (!(isalnum(ch) || ch == '_' || ch == '-'))
            return 0;
    }
    return 1;
}

static int version_valid(const char *version)
{
    size_t len = strlen(version);
    if (len == 0 || len > 7)
        return 0;
    int parts = 0;
    unsigned long value = 0;
    int digits = 0;
    for (size_t i = 0; i <= len; ++i)
    {
        char ch = version[i];
        if (ch >= '0' && ch <= '9')
        {
            value = value * 10u + (unsigned long)(ch - '0');
            if (value > 65535u)
                return 0;
            digits = 1;
        }
        else if ((ch == '.' || ch == '\0') && digits)
        {
            if (++parts > 3)
                return 0;
            value = 0;
            digits = 0;
            if (ch == '\0')
                return 1;
        }
        else
        {
            return 0;
        }
    }
    return 0;
}

static int component_valid(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len > 12 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return 0;
    size_t base = 0;
    size_t ext = 0;
    int in_ext = 0;
    for (size_t i = 0; i < len; ++i)
    {
        char ch = name[i];
        if (ch == '.')
        {
            if (in_ext || base == 0)
                return 0;
            in_ext = 1;
            continue;
        }
        if (!(isalnum((unsigned char)ch) || ch == '_' || ch == '-'))
            return 0;
        if (in_ext)
            ++ext;
        else
            ++base;
    }
    return base <= 8 && ext <= 3;
}

static int relative_path_valid(const char *path)
{
    if (!path || !*path || path[0] == '/' || strlen(path) >= 64)
        return 0;
    const char *start = path;
    for (const char *p = path;; ++p)
    {
        if (*p == '/' || *p == '\0')
        {
            size_t len = (size_t)(p - start);
            if (len == 0 || len > 12)
                return 0;
            char name[13];
            memcpy(name, start, len);
            name[len] = '\0';
            if (!component_valid(name))
                return 0;
            if (*p == '\0')
                return 1;
            start = p + 1;
        }
    }
}

static int parse_manifest(const char *path, struct manifest *out)
{
    unsigned char *data = NULL;
    size_t len = 0;
    memset(out, 0, sizeof(*out));
    if (read_file(path, &data, &len) < 0)
    {
        fprintf(stderr, "pmdtool: cannot read %s\n", path);
        return -1;
    }
    unsigned int seen = 0;
    char *save = NULL;
    char *line = strtok_r((char *)data, "\n", &save);
    while (line)
    {
        size_t line_len = strlen(line);
        while (line_len > 0 && (line[line_len - 1] == '\r' || line[line_len - 1] == ' '))
            line[--line_len] = '\0';
        if (*line && *line != '#')
        {
            char *eq = strchr(line, '=');
            if (!eq || eq == line || eq[1] == '\0')
            {
                fprintf(stderr, "pmdtool: bad manifest line in %s\n", path);
                free(data);
                return -1;
            }
            *eq = '\0';
            const char *key = line;
            const char *value = eq + 1;
            if (strcmp(key, "format") == 0)
            {
                if ((seen & 1u) || strcmp(value, "1") != 0)
                    goto bad;
                copy_str(out->format, sizeof(out->format), value);
                seen |= 1u;
            }
            else if (strcmp(key, "id") == 0)
            {
                if ((seen & 2u) || !id_valid(value))
                    goto bad;
                copy_str(out->id, sizeof(out->id), value);
                seen |= 2u;
            }
            else if (strcmp(key, "name") == 0)
            {
                size_t vlen = strlen(value);
                if ((seen & 4u) || vlen == 0 || vlen >= sizeof(out->name))
                    goto bad;
                for (size_t i = 0; i < vlen; ++i)
                    if ((unsigned char)value[i] < 0x20u || (unsigned char)value[i] > 0x7Eu)
                        goto bad;
                copy_str(out->name, sizeof(out->name), value);
                seen |= 4u;
            }
            else if (strcmp(key, "version") == 0)
            {
                if ((seen & 8u) || !version_valid(value))
                    goto bad;
                copy_str(out->version, sizeof(out->version), value);
                seen |= 8u;
            }
            else if (strcmp(key, "entry") == 0)
            {
                if ((seen & 16u) || !relative_path_valid(value))
                    goto bad;
                copy_str(out->entry, sizeof(out->entry), value);
                seen |= 16u;
            }
            else if (strcmp(key, "icon") == 0)
            {
                if ((seen & 32u) || !relative_path_valid(value))
                    goto bad;
                copy_str(out->icon, sizeof(out->icon), value);
                out->has_icon = 1;
                seen |= 32u;
            }
            else if (strcmp(key, "sha256") == 0)
            {
                if ((seen & 64u) || strlen(value) != SHA256_HEX_SIZE)
                    goto bad;
                for (size_t i = 0; i < SHA256_HEX_SIZE; ++i)
                    if (!isxdigit((unsigned char)value[i]))
                        goto bad;
                copy_str(out->sha256, sizeof(out->sha256), value);
                out->has_sha256 = 1;
                seen |= 64u;
            }
            else
            {
                goto bad;
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(data);
    if ((seen & 31u) != 31u)
    {
        fprintf(stderr, "pmdtool: manifest %s is missing required keys\n", path);
        return -1;
    }
    return 0;

bad:
    fprintf(stderr, "pmdtool: invalid manifest %s\n", path);
    free(data);
    return -1;
}

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Mirrors the kernel subset: static ELF32/i386 ET_EXEC, readable load
 * segments in the 4 MiB user window at 0x40000000, no W+X, executable entry. */
static int elf32_valid(const unsigned char *data, size_t length)
{
    if (length < 52)
        return 0;
    if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F')
        return 0;
    if (data[4] != 1 || data[5] != 1 || data[6] != 1 || data[7] != 0)
        return 0;
    if (read_le16(data + 16) != 2 || read_le16(data + 18) != 3)
        return 0;
    if (read_le32(data + 20) != 1 || read_le16(data + 40) != 52 ||
        read_le16(data + 42) != 32)
        return 0;
    uint16_t phnum = read_le16(data + 44);
    uint32_t phoff = read_le32(data + 28);
    if (phnum == 0 || phnum > 32 || phoff < 52 ||
        (size_t)phoff + (size_t)phnum * 32u > length)
        return 0;
    uint32_t entry = read_le32(data + 24);
    int load_count = 0;
    int entry_exec = 0;
    for (uint16_t i = 0; i < phnum; ++i)
    {
        const unsigned char *ph = data + phoff + (size_t)i * 32u;
        uint32_t type = read_le32(ph);
        if (type == 0 || type == 4 || type == 6)
            continue;
        if (type == 0x6474E551u)
        {
            if (read_le32(ph + 24) & 1u)
                return 0;
            continue;
        }
        if (type != 1)
            return 0;
        uint32_t offset = read_le32(ph + 4);
        uint32_t vaddr = read_le32(ph + 8);
        uint32_t filesz = read_le32(ph + 16);
        uint32_t memsz = read_le32(ph + 20);
        uint32_t flags = read_le32(ph + 24);
        if (filesz > memsz || (size_t)offset > length ||
            (size_t)filesz > length - (size_t)offset)
            return 0;
        if ((flags & ~7u) != 0 || (flags & 4u) == 0)
            return 0;
        if ((flags & 3u) == 3u) /* PF_W | PF_X */
            return 0;
        if (memsz == 0)
            continue;
        if (vaddr < 0x40000000u || vaddr >= 0x40400000u ||
            memsz > 0x40400000u - vaddr)
            return 0;
        ++load_count;
        if ((flags & 1u) && entry >= vaddr && entry < vaddr + memsz)
            entry_exec = 1;
    }
    return load_count > 0 && entry_exec;
}

static int verify_bundle(const char *bundle, struct manifest *out)
{
    char manifest_path[PATH_CAP];
    if (join_path(manifest_path, sizeof(manifest_path), bundle, "MANIFEST.INI") < 0 ||
        parse_manifest(manifest_path, out) < 0)
        return -1;
    char entry_path[PATH_CAP];
    if (join_path(entry_path, sizeof(entry_path), bundle, out->entry) < 0)
    {
        fprintf(stderr, "pmdtool: entry path too long\n");
        return -1;
    }
    unsigned char *image = NULL;
    size_t length = 0;
    if (read_file(entry_path, &image, &length) < 0)
    {
        fprintf(stderr, "pmdtool: cannot read entry %s\n", entry_path);
        return -1;
    }
    if (length > MAX_FILE_BYTES || !elf32_valid(image, length))
    {
        fprintf(stderr, "pmdtool: %s is not a valid static ELF32/i386 entry\n", entry_path);
        free(image);
        return -1;
    }
    if (out->has_sha256)
    {
        uint8_t digest[SHA256_DIGEST_SIZE];
        sha256_compute(image, length, digest);
        if (!sha256_matches_hex(digest, out->sha256))
        {
            fprintf(stderr, "pmdtool: SHA-256 mismatch for %s\n", out->entry);
            free(image);
            return -1;
        }
    }
    free(image);
    return 0;
}

static int is_bundle_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    size_t len = strlen(path);
    if (len <= 4)
        return 0;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    return ends_with_ci(base, ".PMD") && strlen(base) > 4;
}

static int copy_tree(const char *src, const char *dst, int depth, int root, int *files)
{
    if (depth > 8)
    {
        fprintf(stderr, "pmdtool: directory nesting too deep\n");
        return -1;
    }
    DIR *dir = opendir(src);
    if (!dir)
    {
        fprintf(stderr, "pmdtool: cannot open %s\n", src);
        return -1;
    }
    int result = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if (root && text_equal_ci(entry->d_name, "MANIFEST.INI"))
            continue;
        if (!component_valid(entry->d_name))
        {
            fprintf(stderr, "pmdtool: name '%s' is not FAT 8.3 compatible\n", entry->d_name);
            result = -1;
            break;
        }
        char src_child[PATH_CAP];
        char dst_child[PATH_CAP];
        if (join_path(src_child, sizeof(src_child), src, entry->d_name) < 0 ||
            join_path(dst_child, sizeof(dst_child), dst, entry->d_name) < 0)
        {
            result = -1;
            break;
        }
        struct stat st;
        if (lstat(src_child, &st) != 0)
        {
            result = -1;
            break;
        }
        if (S_ISDIR(st.st_mode))
        {
            if (mkdir_p(dst_child) < 0 || copy_tree(src_child, dst_child, depth + 1, 0, files) < 0)
            {
                result = -1;
                break;
            }
        }
        else if (S_ISREG(st.st_mode))
        {
            if (st.st_size >= (off_t)MAX_FILE_BYTES)
            {
                fprintf(stderr, "pmdtool: %s exceeds the %d byte VFS limit\n",
                        src_child, MAX_FILE_BYTES);
                result = -1;
                break;
            }
            if (++(*files) > MAX_BUNDLE_FILES)
            {
                fprintf(stderr, "pmdtool: bundle exceeds %d files\n", MAX_BUNDLE_FILES);
                result = -1;
                break;
            }
            if (copy_file(src_child, dst_child) < 0)
            {
                fprintf(stderr, "pmdtool: cannot copy %s\n", src_child);
                result = -1;
                break;
            }
        }
        else
        {
            fprintf(stderr, "pmdtool: skipping non-regular file %s\n", src_child);
        }
    }
    closedir(dir);
    return result;
}

static int score_entry(const char *relative)
{
    int score = 0;
    if (ends_with_ci(relative, ".elf"))
        score += 5;
    if (ends_with_ci(relative, ".pmd"))
        score += 2;
    if (strstr(relative, "/") != NULL)
        score += 1;
    if (contains_ci(relative, "BIN/"))
        score += 3;
    return score;
}

static int detect_entry(const char *root, char *out, size_t cap)
{
    char stack[64][PATH_CAP];
    char rel_stack[64][PATH_CAP];
    int top = 0;
    copy_str(stack[top], PATH_CAP, root);
    rel_stack[top][0] = '\0';
    ++top;
    char best[PATH_CAP] = "";
    int best_score = -1;
    int visited = 0;

    while (top > 0 && visited++ < 512)
    {
        --top;
        char dir[PATH_CAP];
        char rel[PATH_CAP];
        copy_str(dir, sizeof(dir), stack[top]);
        copy_str(rel, sizeof(rel), rel_stack[top]);
        DIR *d = opendir(dir);
        if (!d)
            continue;
        struct dirent *entry;
        while ((entry = readdir(d)) != NULL)
        {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                continue;
            char child[PATH_CAP];
            if (join_path(child, sizeof(child), dir, entry->d_name) < 0)
                continue;
            char child_rel[PATH_CAP];
            if (rel[0])
                snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, entry->d_name);
            else
                copy_str(child_rel, sizeof(child_rel), entry->d_name);
            struct stat st;
            if (lstat(child, &st) != 0)
                continue;
            if (S_ISDIR(st.st_mode))
            {
                if (top < 64)
                {
                    copy_str(stack[top], PATH_CAP, child);
                    copy_str(rel_stack[top], PATH_CAP, child_rel);
                    ++top;
                }
            }
            else if (S_ISREG(st.st_mode) && st.st_size > 0 &&
                     st.st_size <= MAX_FILE_BYTES && relative_path_valid(child_rel))
            {
                unsigned char *data = NULL;
                size_t length = 0;
                if (read_file(child, &data, &length) == 0)
                {
                    if (elf32_valid(data, length))
                    {
                        int score = score_entry(child_rel);
                        if (score > best_score)
                        {
                            best_score = score;
                            copy_str(best, sizeof(best), child_rel);
                        }
                    }
                    free(data);
                }
            }
        }
        closedir(d);
    }
    if (best_score < 0)
        return -1;
    copy_str(out, cap, best);
    return 0;
}

static int write_manifest(const char *bundle, const struct manifest *m)
{
    char path[PATH_CAP];
    if (join_path(path, sizeof(path), bundle, "MANIFEST.INI") < 0)
        return -1;
    FILE *file = fopen(path, "wb");
    if (!file)
        return -1;
    int result = 0;
    if (fprintf(file, "format=1\nid=%s\nname=%s\nversion=%s\nentry=%s\n",
                m->id, m->name, m->version, m->entry) < 0)
        result = -1;
    if (result == 0 && m->has_icon && fprintf(file, "icon=%s\n", m->icon) < 0)
        result = -1;
    if (result == 0 && m->has_sha256 && fprintf(file, "sha256=%s\n", m->sha256) < 0)
        result = -1;
    if (fclose(file) != 0)
        result = -1;
    return result;
}

static int cmd_pack(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "Usage: pmdtool pack <src-dir> -o <repo-dir> [--id ID] [--name NAME] [--version V]\n");
        return 1;
    }
    const char *src = argv[1];
    struct options opts = {0};
    for (int i = 2; i < argc; ++i)
    {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            opts.output = argv[++i];
        else if (strcmp(argv[i], "--id") == 0 && i + 1 < argc)
            opts.id = argv[++i];
        else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc)
            opts.name = argv[++i];
        else if (strcmp(argv[i], "--version") == 0 && i + 1 < argc)
            opts.version = argv[++i];
        else
        {
            fprintf(stderr, "pmdtool: unknown argument %s\n", argv[i]);
            return 1;
        }
    }
    if (!opts.output)
    {
        fprintf(stderr, "pmdtool: -o <repo-dir> is required\n");
        return 1;
    }

    struct stat st;
    if (stat(src, &st) != 0 || !S_ISDIR(st.st_mode))
    {
        fprintf(stderr, "pmdtool: %s is not a directory\n", src);
        return 1;
    }

    struct manifest existing;
    memset(&existing, 0, sizeof(existing));
    char manifest_path[PATH_CAP];
    int has_manifest = 0;
    if (join_path(manifest_path, sizeof(manifest_path), src, "MANIFEST.INI") == 0 &&
        access(manifest_path, R_OK) == 0 &&
        parse_manifest(manifest_path, &existing) == 0)
        has_manifest = 1;

    struct manifest m;
    memset(&m, 0, sizeof(m));
    copy_str(m.format, sizeof(m.format), "1");

    const char *base = strrchr(src, '/');
    base = base ? base + 1 : src;
    char base_id[16];
    copy_str(base_id, sizeof(base_id), base);
    size_t base_len = strlen(base_id);
    if (base_len > 4 && ends_with_ci(base_id, ".PMD"))
        base_id[base_len - 4] = '\0';

    const char *id = opts.id ? opts.id : (has_manifest ? existing.id : base_id);
    if (!id_valid(id))
    {
        fprintf(stderr, "pmdtool: invalid package id '%s' (1-8 letters/digits/_/-)\n", id);
        return 1;
    }
    copy_str(m.id, sizeof(m.id), id);

    const char *name = opts.name ? opts.name : (has_manifest ? existing.name : base_id);
    if (!name || !*name || strlen(name) >= sizeof(m.name))
    {
        fprintf(stderr, "pmdtool: invalid package name\n");
        return 1;
    }
    copy_str(m.name, sizeof(m.name), name);

    char version_buf[32] = "";
    if (opts.version)
    {
        copy_str(version_buf, sizeof(version_buf), opts.version);
    }
    else if (has_manifest)
    {
        copy_str(version_buf, sizeof(version_buf), existing.version);
    }
    else
    {
        char version_path[PATH_CAP];
        if (join_path(version_path, sizeof(version_path), src, "VERSION") == 0)
        {
            unsigned char *vdata = NULL;
            size_t vlen = 0;
            if (read_file(version_path, &vdata, &vlen) == 0)
            {
                while (vlen > 0 && (vdata[vlen - 1] == '\n' || vdata[vlen - 1] == '\r' ||
                                    vdata[vlen - 1] == ' '))
                    vdata[--vlen] = '\0';
                copy_str(version_buf, sizeof(version_buf), (const char *)vdata);
                free(vdata);
            }
        }
        if (!*version_buf)
            copy_str(version_buf, sizeof(version_buf), "0.1.0");
    }
    if (!version_valid(version_buf))
    {
        fprintf(stderr, "pmdtool: invalid version '%s'\n", version_buf);
        return 1;
    }
    copy_str(m.version, sizeof(m.version), version_buf);

    const char *entry = has_manifest ? existing.entry : "";
    char detected[PATH_CAP];
    if (!*entry)
    {
        if (detect_entry(src, detected, sizeof(detected)) < 0)
        {
            fprintf(stderr, "pmdtool: no static ELF32/i386 executable found in %s\n", src);
            return 1;
        }
        entry = detected;
    }
    if (!relative_path_valid(entry))
    {
        fprintf(stderr, "pmdtool: entry path '%s' is not a valid 8.3 relative path\n", entry);
        return 1;
    }
    copy_str(m.entry, sizeof(m.entry), entry);

    if (has_manifest && existing.has_icon)
    {
        char icon_path[PATH_CAP];
        if (join_path(icon_path, sizeof(icon_path), src, existing.icon) == 0 &&
            access(icon_path, R_OK) == 0)
        {
            copy_str(m.icon, sizeof(m.icon), existing.icon);
            m.has_icon = 1;
        }
    }

    char dest[PATH_CAP];
    char upper_id[16];
    copy_str(upper_id, sizeof(upper_id), id);
    to_upper(upper_id);
    char dest_name[24];
    snprintf(dest_name, sizeof(dest_name), "%s.PMD", upper_id);
    if (join_path(dest, sizeof(dest), opts.output, dest_name) < 0)
    {
        fprintf(stderr, "pmdtool: output path too long\n");
        return 1;
    }

    char src_real[PATH_CAP];
    char dest_real[PATH_CAP];
    int in_place = 0;
    if (realpath(src, src_real) && realpath(dest, dest_real) &&
        strcmp(src_real, dest_real) == 0)
        in_place = 1;

    if (!in_place)
    {
        if (mkdir_p(opts.output) < 0)
        {
            fprintf(stderr, "pmdtool: cannot create %s\n", opts.output);
            return 1;
        }
        if (access(dest, F_OK) == 0)
            remove_tree(dest);
        if (mkdir_p(dest) < 0)
        {
            fprintf(stderr, "pmdtool: cannot create %s\n", dest);
            return 1;
        }
        int files = 0;
        if (copy_tree(src, dest, 0, 1, &files) < 0)
        {
            remove_tree(dest);
            fprintf(stderr, "pmdtool: packing failed\n");
            return 1;
        }
    }

    char entry_path[PATH_CAP];
    if (join_path(entry_path, sizeof(entry_path), dest, m.entry) < 0)
    {
        fprintf(stderr, "pmdtool: entry path too long\n");
        return 1;
    }
    unsigned char *image = NULL;
    size_t image_len = 0;
    if (read_file(entry_path, &image, &image_len) < 0 || !elf32_valid(image, image_len))
    {
        fprintf(stderr, "pmdtool: entry %s is not a valid ELF32/i386 image\n", m.entry);
        free(image);
        return 1;
    }
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_compute(image, image_len, digest);
    sha256_to_hex(digest, m.sha256);
    m.has_sha256 = 1;
    free(image);

    if (write_manifest(dest, &m) < 0)
    {
        fprintf(stderr, "pmdtool: cannot write manifest in %s\n", dest);
        return 1;
    }
    printf("packed %s: id=%s name=%s version=%s entry=%s sha256=%s\n",
           dest, m.id, m.name, m.version, m.entry, m.sha256);
    return 0;
}

static int cmd_build(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "Usage: pmdtool build <source.c> -o <repo-dir> [--id ID] [--name NAME] [--version V]\n");
        return 1;
    }
    const char *source = argv[1];
    struct options opts = {0};
    for (int i = 2; i < argc; ++i)
    {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            opts.output = argv[++i];
        else if (strcmp(argv[i], "--id") == 0 && i + 1 < argc)
            opts.id = argv[++i];
        else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc)
            opts.name = argv[++i];
        else if (strcmp(argv[i], "--version") == 0 && i + 1 < argc)
            opts.version = argv[++i];
        else
        {
            fprintf(stderr, "pmdtool: unknown argument %s\n", argv[i]);
            return 1;
        }
    }
    if (!opts.output)
    {
        fprintf(stderr, "pmdtool: -o <repo-dir> is required\n");
        return 1;
    }
    if (strchr(source, '\'') || strchr(opts.output, '\''))
    {
        fprintf(stderr, "pmdtool: single quotes in paths are not supported\n");
        return 1;
    }
    if (access(source, R_OK) != 0)
    {
        fprintf(stderr, "pmdtool: cannot read %s\n", source);
        return 1;
    }
    if (access("apps/start.S", R_OK) != 0 || access("apps/runtime.c", R_OK) != 0 ||
        access("apps/linker.ld", R_OK) != 0)
    {
        fprintf(stderr, "pmdtool: build must run from the proOS project root (apps/ not found)\n");
        return 1;
    }

    const char *base = strrchr(source, '/');
    base = base ? base + 1 : source;
    char app_name[32];
    copy_str(app_name, sizeof(app_name), base);
    char *dot = strrchr(app_name, '.');
    if (dot)
        *dot = '\0';

    char id[16];
    if (opts.id)
        copy_str(id, sizeof(id), opts.id);
    else
    {
        size_t n = 0;
        for (const char *p = app_name; *p && n + 1 < sizeof(id) && n < 8; ++p)
            if (isalnum((unsigned char)*p) || *p == '_' || *p == '-')
                id[n++] = (char)tolower((unsigned char)*p);
        id[n] = '\0';
    }
    if (!id_valid(id))
    {
        fprintf(stderr, "pmdtool: invalid package id '%s'\n", id);
        return 1;
    }
    const char *name = opts.name ? opts.name : app_name;
    if (!*name || strlen(name) >= 33)
    {
        fprintf(stderr, "pmdtool: invalid package name\n");
        return 1;
    }
    char version[32];
    if (opts.version)
        copy_str(version, sizeof(version), opts.version);
    else
        copy_str(version, sizeof(version), "0.1.0");
    if (!version_valid(version))
    {
        fprintf(stderr, "pmdtool: invalid version '%s'\n", version);
        return 1;
    }

    char tmp_template[] = "/tmp/pmdtool-XXXXXX";
    char *tmp = mkdtemp(tmp_template);
    if (!tmp)
    {
        fprintf(stderr, "pmdtool: mkdtemp failed\n");
        return 1;
    }

    char start_o[PATH_CAP], runtime_o[PATH_CAP], app_o[PATH_CAP], app_elf[PATH_CAP];
    join_path(start_o, sizeof(start_o), tmp, "start.o");
    join_path(runtime_o, sizeof(runtime_o), tmp, "runtime.o");
    join_path(app_o, sizeof(app_o), tmp, "app.o");
    join_path(app_elf, sizeof(app_elf), tmp, "app.elf");

    char cmd[4096];
    int failed = 0;
    snprintf(cmd, sizeof(cmd),
             "clang --target=i686-elf -m32 -ffreestanding -fno-stack-protector "
             "-fno-builtin -mno-sse -mno-sse2 -msoft-float -Wall -Wextra "
             "-x assembler-with-cpp -c 'apps/start.S' -o '%s'", start_o);
    if (system(cmd) != 0) failed = 1;
    if (!failed)
    {
        snprintf(cmd, sizeof(cmd),
                 "clang --target=i686-elf -m32 -ffreestanding -fno-stack-protector "
                 "-fno-builtin -mno-sse -mno-sse2 -msoft-float -Wall -Wextra "
                 "-std=gnu99 -Iapps -Iapps/sdk -c 'apps/runtime.c' -o '%s'", runtime_o);
        if (system(cmd) != 0) failed = 1;
    }
    if (!failed)
    {
        snprintf(cmd, sizeof(cmd),
                 "clang --target=i686-elf -m32 -ffreestanding -fno-stack-protector "
                 "-fno-builtin -mno-sse -mno-sse2 -msoft-float -Wall -Wextra "
                 "-std=gnu99 -Iapps -Iapps/sdk -c '%s' -o '%s'", source, app_o);
        if (system(cmd) != 0) failed = 1;
    }
    if (!failed)
    {
        snprintf(cmd, sizeof(cmd),
                 "ld -m elf_i386 -T apps/linker.ld -nostdlib '%s' '%s' '%s' -o '%s'",
                 start_o, runtime_o, app_o, app_elf);
        if (system(cmd) != 0) failed = 1;
    }
    if (failed)
    {
        fprintf(stderr, "pmdtool: compile or link failed\n");
        remove_tree(tmp);
        return 1;
    }

    unsigned char *image = NULL;
    size_t image_len = 0;
    if (read_file(app_elf, &image, &image_len) < 0 || image_len > MAX_FILE_BYTES ||
        !elf32_valid(image, image_len))
    {
        fprintf(stderr, "pmdtool: compiled image is invalid or exceeds %d bytes\n",
                MAX_FILE_BYTES);
        free(image);
        remove_tree(tmp);
        return 1;
    }

    char upper_id[16];
    copy_str(upper_id, sizeof(upper_id), id);
    to_upper(upper_id);
    char dest[PATH_CAP];
    char bundle_name[24];
    snprintf(bundle_name, sizeof(bundle_name), "%s.PMD", upper_id);
    if (join_path(dest, sizeof(dest), opts.output, bundle_name) < 0 ||
        mkdir_p(opts.output) < 0)
    {
        fprintf(stderr, "pmdtool: cannot create output repository\n");
        free(image);
        remove_tree(tmp);
        return 1;
    }
    if (access(dest, F_OK) == 0)
        remove_tree(dest);
    if (mkdir_p(dest) < 0)
    {
        fprintf(stderr, "pmdtool: cannot create %s\n", dest);
        free(image);
        remove_tree(tmp);
        return 1;
    }
    char bin_dir[PATH_CAP];
    char elf_name[24];
    char elf_path[PATH_CAP];
    snprintf(elf_name, sizeof(elf_name), "%s.ELF", upper_id);
    if (join_path(bin_dir, sizeof(bin_dir), dest, "BIN") < 0 || mkdir_p(bin_dir) < 0 ||
        join_path(elf_path, sizeof(elf_path), bin_dir, elf_name) < 0 ||
        write_file(elf_path, image, image_len) < 0)
    {
        fprintf(stderr, "pmdtool: cannot write bundle image\n");
        free(image);
        remove_tree(tmp);
        return 1;
    }

    struct manifest m;
    memset(&m, 0, sizeof(m));
    copy_str(m.format, sizeof(m.format), "1");
    copy_str(m.id, sizeof(m.id), id);
    copy_str(m.name, sizeof(m.name), name);
    copy_str(m.version, sizeof(m.version), version);
    snprintf(m.entry, sizeof(m.entry), "BIN/%s", elf_name);
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_compute(image, image_len, digest);
    sha256_to_hex(digest, m.sha256);
    m.has_sha256 = 1;
    free(image);

    if (write_manifest(dest, &m) < 0)
    {
        fprintf(stderr, "pmdtool: cannot write manifest\n");
        remove_tree(tmp);
        return 1;
    }
    remove_tree(tmp);
    printf("built %s: id=%s name=%s version=%s entry=%s sha256=%s\n",
           dest, m.id, m.name, m.version, m.entry, m.sha256);
    return 0;
}

struct repo_entry
{
    char id[9];
    char name[33];
    char version[8];
    char entry[64];
    struct manifest manifest;
    char path[PATH_CAP];
};

static int collect_repo(const char *repo, struct repo_entry **out_list, size_t *out_count)
{
    DIR *dir = opendir(repo);
    if (!dir)
    {
        fprintf(stderr, "pmdtool: cannot open repository %s\n", repo);
        return -1;
    }
    struct repo_entry *list = NULL;
    size_t count = 0;
    size_t cap = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char path[PATH_CAP];
        if (join_path(path, sizeof(path), repo, entry->d_name) < 0 || !is_bundle_dir(path))
            continue;
        struct manifest m;
        if (verify_bundle(path, &m) < 0)
        {
            fprintf(stderr, "pmdtool: warning: skipping invalid bundle %s\n", path);
            continue;
        }
        if (count == cap)
        {
            size_t new_cap = cap ? cap * 2 : 8;
            struct repo_entry *grown = (struct repo_entry *)realloc(list, new_cap * sizeof(*list));
            if (!grown)
            {
                free(list);
                closedir(dir);
                return -1;
            }
            list = grown;
            cap = new_cap;
        }
        struct repo_entry *slot = &list[count++];
        memset(slot, 0, sizeof(*slot));
        copy_str(slot->id, sizeof(slot->id), m.id);
        copy_str(slot->name, sizeof(slot->name), m.name);
        copy_str(slot->version, sizeof(slot->version), m.version);
        copy_str(slot->entry, sizeof(slot->entry), m.entry);
        slot->manifest = m;
        copy_str(slot->path, sizeof(slot->path), path);
    }
    closedir(dir);
    *out_list = list;
    *out_count = count;
    return 0;
}

static int cmd_list(int argc, char **argv, int with_query)
{
    if (argc < 2)
    {
        fprintf(stderr, "Usage: pmdtool %s <repo>%s\n",
                with_query ? "search" : "list", with_query ? " [query]" : "");
        return 1;
    }
    const char *repo = argv[1];
    const char *query = (with_query && argc >= 3) ? argv[2] : "";
    struct repo_entry *list = NULL;
    size_t count = 0;
    if (collect_repo(repo, &list, &count) < 0)
        return 1;
    size_t shown = 0;
    for (size_t i = 0; i < count; ++i)
    {
        if (query && *query && !contains_ci(list[i].id, query) &&
            !contains_ci(list[i].name, query) && !contains_ci(list[i].version, query))
            continue;
        printf("%-8s %-20s %-7s %-24s %s\n",
               list[i].id, list[i].name, list[i].version, list[i].entry,
               list[i].manifest.has_sha256 ? "sha256" : "no-sha256");
        ++shown;
    }
    if (query && *query && shown == 0)
        printf("no packages match '%s'\n", query);
    free(list);
    return 0;
}

static int cmd_query(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "Usage: pmdtool query <repo> <id>\n");
        return 1;
    }
    struct repo_entry *list = NULL;
    size_t count = 0;
    if (collect_repo(argv[1], &list, &count) < 0)
        return 1;
    int result = 1;
    for (size_t i = 0; i < count; ++i)
    {
        if (!text_equal_ci(list[i].id, argv[2]))
            continue;
        struct manifest *m = &list[i].manifest;
        printf("id:      %s\n", m->id);
        printf("name:    %s\n", m->name);
        printf("version: %s\n", m->version);
        printf("entry:   %s\n", m->entry);
        if (m->has_icon)
            printf("icon:    %s\n", m->icon);
        printf("sha256:  %s\n", m->has_sha256 ? m->sha256 : "(not present)");
        printf("bundle:  %s\n", list[i].path);
        result = 0;
        break;
    }
    if (result)
        fprintf(stderr, "pmdtool: package '%s' not found\n", argv[2]);
    free(list);
    return result;
}

static int cmd_verify(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "Usage: pmdtool verify <bundle-dir>\n");
        return 1;
    }
    struct manifest m;
    if (verify_bundle(argv[1], &m) < 0)
    {
        fprintf(stderr, "verify FAILED: %s\n", argv[1]);
        return 1;
    }
    printf("verify OK: id=%s name=%s version=%s entry=%s %s\n",
           m.id, m.name, m.version, m.entry,
           m.has_sha256 ? "(SHA-256 matched)" : "(no sha256 in manifest)");
    return 0;
}

static void print_usage(void)
{
    printf(
        "Usage: pmdtool <command> [arguments]\n"
        "  list <repo> [query]                 list bundles in a repository\n"
        "  search <repo> <query>               search bundles by id/name/version\n"
        "  query <repo> <id>                   show one bundle's manifest and verification\n"
        "  verify <bundle-dir>                 validate manifest, ELF entry and SHA-256\n"
        "  pack <src-dir> -o <repo> [--id ID] [--name NAME] [--version V]\n"
        "  repack <bundle-dir> -o <repo>       same as pack (regenerates manifest and SHA-256)\n"
        "  build <source.c> -o <repo> [--id ID] [--name NAME] [--version V]\n");
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        print_usage();
        return 1;
    }
    const char *command = argv[1];
    if (strcmp(command, "list") == 0)
        return cmd_list(argc - 1, argv + 1, 0);
    if (strcmp(command, "search") == 0)
        return cmd_list(argc - 1, argv + 1, 1);
    if (strcmp(command, "query") == 0)
        return cmd_query(argc - 1, argv + 1);
    if (strcmp(command, "verify") == 0)
        return cmd_verify(argc - 1, argv + 1);
    if (strcmp(command, "pack") == 0 || strcmp(command, "repack") == 0)
        return cmd_pack(argc - 1, argv + 1);
    if (strcmp(command, "build") == 0)
        return cmd_build(argc - 1, argv + 1);
    if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0 ||
        strcmp(command, "-h") == 0)
    {
        print_usage();
        return 0;
    }
    fprintf(stderr, "pmdtool: unknown command '%s'\n", command);
    print_usage();
    return 1;
}
