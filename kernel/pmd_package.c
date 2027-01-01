#include "pmd_package.h"

#include "memory.h"
#include "klog.h"
#include "pmd.h"
#include "proc.h"
#include "sha256.h"
#include "vfs.h"
#include "vga.h"

#include <stddef.h>
#include <stdint.h>

#define PMD_PACKAGE_DEFAULT_VOLUME "/Volumes/Disk0"
#define PMD_PACKAGE_MANIFEST "MANIFEST.INI"
#define PMD_PACKAGE_LIST_CAPACITY VFS_INLINE_CAP
#define PMD_PACKAGE_IMAGE_CAP 65536u
#define PMD_PACKAGE_MAX_DEPTH 8u
#define PMD_PACKAGE_MAX_FILES 128u
#define PMD_PACKAGE_MAX_ENTRIES 256u

struct package_manifest
{
    char id[9];
    char name[33];
    char version[8];
    char entry[64];
    char icon[64];
    char sha256[SHA256_HEX_SIZE + 1];
    uint16_t version_parts[3];
};

struct package_copy_context
{
    char *file_buffer;
    size_t files_copied;
    size_t entries_copied;
};

static size_t package_strlen(const char *text)
{
    size_t length = 0;
    if (text)
        while (text[length])
            ++length;
    return length;
}

static int package_text_equal(const char *left, const char *right)
{
    if (!left || !right)
        return 0;
    while (*left && *right)
    {
        if (*left++ != *right++)
            return 0;
    }
    return *left == '\0' && *right == '\0';
}

static int package_copy_text(char *destination, size_t capacity, const char *source)
{
    size_t length = package_strlen(source);
    if (!destination || !source || capacity == 0 || length >= capacity)
        return -1;
    for (size_t i = 0; i <= length; ++i)
        destination[i] = source[i];
    return 0;
}

static char package_to_upper(char value)
{
    if (value >= 'a' && value <= 'z')
        return (char)(value - 'a' + 'A');
    return value;
}

static int package_identifier_valid(const char *id)
{
    size_t length = package_strlen(id);
    if (length == 0 || length > 8)
        return 0;
    for (size_t i = 0; i < length; ++i)
    {
        char value = id[i];
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') ||
              value == '_' || value == '-'))
            return 0;
    }
    return 1;
}

static int package_version_parse(const char *version, uint16_t parts[3])
{
    if (!version || !parts || package_strlen(version) == 0 ||
        package_strlen(version) > 7)
        return -1;

    parts[0] = 0;
    parts[1] = 0;
    parts[2] = 0;
    size_t component = 0;
    uint32_t value = 0;
    int have_digit = 0;

    for (size_t i = 0; ; ++i)
    {
        char current = version[i];
        if (current >= '0' && current <= '9')
        {
            have_digit = 1;
            value = value * 10u + (uint32_t)(current - '0');
            if (value > UINT16_MAX)
                return -1;
            continue;
        }
        if ((current == '.' || current == '\0') && have_digit && component < 3)
        {
            parts[component++] = (uint16_t)value;
            value = 0;
            have_digit = 0;
            if (current == '\0')
                return 0;
            continue;
        }
        return -1;
    }
}

static int package_version_compare(const uint16_t left[3], const uint16_t right[3])
{
    for (size_t i = 0; i < 3; ++i)
    {
        if (left[i] < right[i])
            return -1;
        if (left[i] > right[i])
            return 1;
    }
    return 0;
}

static int package_version_directory(const char *version, char output[9])
{
    size_t length = package_strlen(version);
    if (length == 0 || length > 7)
        return -1;
    output[0] = 'V';
    for (size_t i = 0; i < length; ++i)
        output[i + 1] = version[i] == '.' ? '_' : version[i];
    output[length + 1] = '\0';
    return 0;
}

static int package_component_valid(const char *name)
{
    size_t length = package_strlen(name);
    if (length == 0 || length > 12 ||
        package_text_equal(name, ".") || package_text_equal(name, ".."))
        return 0;

    size_t base_length = 0;
    size_t extension_length = 0;
    int in_extension = 0;
    for (size_t i = 0; i < length; ++i)
    {
        char value = name[i];
        if (value == '.')
        {
            if (in_extension || base_length == 0)
                return 0;
            in_extension = 1;
            continue;
        }
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') ||
              value == '_' || value == '-'))
            return 0;
        if (in_extension)
            ++extension_length;
        else
            ++base_length;
    }
    return base_length <= 8 && extension_length <= 3;
}

static int package_relative_path_valid(const char *path)
{
    if (!path || path[0] == '\0' || path[0] == '/' ||
        package_strlen(path) >= 64)
        return 0;

    const char *component = path;
    for (const char *cursor = path; ; ++cursor)
    {
        if (*cursor == '/' || *cursor == '\0')
        {
            size_t length = (size_t)(cursor - component);
            if (length == 0 || length > 12)
                return 0;
            char name[13];
            for (size_t i = 0; i < length; ++i)
                name[i] = component[i];
            name[length] = '\0';
            if (!package_component_valid(name))
                return 0;
            if (*cursor == '\0')
                return 1;
            component = cursor + 1;
        }
    }
}

static int package_join_path(char *output, size_t capacity, const char *parent, const char *child)
{
    size_t parent_length = package_strlen(parent);
    size_t child_length = package_strlen(child);
    if (!output || !parent || !child || parent_length == 0 ||
        parent_length + child_length + 2u > capacity)
        return -1;

    for (size_t i = 0; i < parent_length; ++i)
        output[i] = parent[i];
    size_t position = parent_length;
    if (output[position - 1] != '/')
        output[position++] = '/';
    for (size_t i = 0; i < child_length; ++i)
        output[position++] = child[i];
    output[position] = '\0';
    return 0;
}

static int package_read_file(const char *path, char *buffer, size_t capacity, size_t *length_out)
{
    int length;
    if (!path || !buffer || capacity == 0 || capacity > INT32_MAX)
        return -1;
    length = vfs_read_path(path, buffer, capacity);
    if (length < 0 || (size_t)length >= capacity)
        return -1;
    buffer[length] = '\0';
    if (length_out)
        *length_out = (size_t)length;
    return 0;
}

static int package_manifest_parse(const char *path, struct package_manifest *manifest)
{
    char *contents;
    size_t length;
    unsigned int seen = 0;
    int status = -1;

    if (!path || !manifest)
        return -1;
    contents = (char *)kalloc(1024);
    if (!contents)
        return -1;
    if (package_read_file(path, contents, 1024, &length) < 0 || length == 0)
        goto done;
    for (size_t i = 0; i < length; ++i)
        if (contents[i] == '\0')
            goto done;

    manifest->id[0] = '\0';
    manifest->name[0] = '\0';
    manifest->version[0] = '\0';
    manifest->entry[0] = '\0';
    manifest->icon[0] = '\0';
    manifest->sha256[0] = '\0';

    char *line = contents;
    char *end = contents + length;
    while (line < end)
    {
        char *line_end = line;
        while (line_end < end && *line_end != '\n')
            ++line_end;
        if (line_end < end)
            *line_end = '\0';
        if (line_end > line && line_end[-1] == '\r')
            line_end[-1] = '\0';
        if (*line && *line != '#')
        {
            char *separator = line;
            while (separator < line_end && *separator != '=')
                ++separator;
            if (separator == line_end || separator == line || separator + 1 == line_end)
                goto done;
            *separator = '\0';
            const char *value = separator + 1;
            if (package_text_equal(line, "format"))
            {
                if ((seen & 1u) || !package_text_equal(value, "1"))
                    goto done;
                seen |= 1u;
            }
            else if (package_text_equal(line, "id"))
            {
                if ((seen & 2u) || package_copy_text(manifest->id, sizeof(manifest->id), value) < 0)
                    goto done;
                seen |= 2u;
            }
            else if (package_text_equal(line, "name"))
            {
                if ((seen & 4u) || package_copy_text(manifest->name, sizeof(manifest->name), value) < 0)
                    goto done;
                seen |= 4u;
            }
            else if (package_text_equal(line, "version"))
            {
                if ((seen & 8u) || package_copy_text(manifest->version, sizeof(manifest->version), value) < 0)
                    goto done;
                seen |= 8u;
            }
            else if (package_text_equal(line, "entry"))
            {
                if ((seen & 16u) || package_copy_text(manifest->entry, sizeof(manifest->entry), value) < 0)
                    goto done;
                seen |= 16u;
            }
            else if (package_text_equal(line, "icon"))
            {
                /* Optional: relative path of the dock icon asset. */
                if ((seen & 32u) || !package_relative_path_valid(value) ||
                    package_copy_text(manifest->icon, sizeof(manifest->icon), value) < 0)
                    goto done;
                seen |= 32u;
            }
            else if (package_text_equal(line, "sha256"))
            {
                /* Optional: hex SHA-256 of the entry executable. */
                if ((seen & 64u) || package_strlen(value) != SHA256_HEX_SIZE ||
                    package_copy_text(manifest->sha256, sizeof(manifest->sha256), value) < 0)
                    goto done;
                for (size_t i = 0; i < SHA256_HEX_SIZE; ++i)
                {
                    char ch = value[i];
                    if (!((ch >= '0' && ch <= '9') ||
                          (ch >= 'a' && ch <= 'f') ||
                          (ch >= 'A' && ch <= 'F')))
                        goto done;
                }
                seen |= 64u;
            }
            else
            {
                goto done;
            }
        }
        line = line_end < end ? line_end + 1 : end;
    }

    if ((seen & 31u) != 31u ||
        !package_identifier_valid(manifest->id) ||
        manifest->name[0] == '\0' ||
        !package_relative_path_valid(manifest->entry) ||
        package_version_parse(manifest->version, manifest->version_parts) < 0)
        goto done;

    for (size_t i = 0; i < package_strlen(manifest->id); ++i)
        manifest->id[i] = package_to_upper(manifest->id[i]);

    for (size_t i = 0; manifest->name[i]; ++i)
    {
        unsigned char value = (unsigned char)manifest->name[i];
        if (value < 0x20u || value > 0x7Eu)
            goto done;
    }
    status = 0;

done:
    kfree(contents);
    return status;
}

static int package_bundle_valid(const char *path, struct package_manifest *manifest)
{
    char manifest_path[VFS_MAX_PATH];
    char entry_path[VFS_MAX_PATH];
    char *image;
    int image_size;
    struct pmd_image_info info;
    int result = -1;

    if (!path || !manifest ||
        package_join_path(manifest_path, sizeof(manifest_path), path, PMD_PACKAGE_MANIFEST) < 0 ||
        package_manifest_parse(manifest_path, manifest) < 0 ||
        package_join_path(entry_path, sizeof(entry_path), path, manifest->entry) < 0)
        return -1;

    image = (char *)kalloc(PMD_PACKAGE_IMAGE_CAP);
    if (!image)
        return -1;
    image_size = vfs_read_path(entry_path, image, PMD_PACKAGE_IMAGE_CAP);
    if (image_size > 0 && (size_t)image_size < PMD_PACKAGE_IMAGE_CAP &&
        pmd_validate_elf32(image, (size_t)image_size, &info) == 0)
    {
        result = 0;
        if (manifest->sha256[0] != '\0')
        {
            uint8_t digest[SHA256_DIGEST_SIZE];
            sha256_compute(image, (size_t)image_size, digest);
            if (!sha256_matches_hex(digest, manifest->sha256))
                result = -1;
        }
    }
    kfree(image);
    return result;
}

static int package_directory_exists(const char *path)
{
    char *listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
        return -1;
    int result = vfs_list(path, listing, PMD_PACKAGE_LIST_CAPACITY);
    kfree(listing);
    return result >= 0;
}

static int package_ensure_directory(const char *path)
{
    if (vfs_mkdir(path) == 0)
        return 0;
    return package_directory_exists(path) == 1 ? 0 : -1;
}

static int package_read_current(const char *bundle_path, char version[8], uint16_t parts[3])
{
    char current_path[VFS_MAX_PATH];
    char contents[16];
    size_t length;
    if (package_join_path(current_path, sizeof(current_path), bundle_path, "CURRENT.INI") < 0 ||
        package_read_file(current_path, contents, sizeof(contents), &length) < 0)
        return -1;

    while (length > 0 && (contents[length - 1] == '\n' || contents[length - 1] == '\r'))
        contents[--length] = '\0';
    if (package_copy_text(version, 8, contents) < 0 ||
        package_version_parse(version, parts) < 0)
        return -1;
    return 0;
}

static int package_entry_name_valid(const char *name)
{
    return package_component_valid(name);
}

static int package_remove_tree(const char *path, unsigned int depth)
{
    char *listing;
    int length;
    char *cursor;
    int result = 0;

    if (depth > PMD_PACKAGE_MAX_DEPTH)
        return -1;
    listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
        return -1;
    length = vfs_list(path, listing, PMD_PACKAGE_LIST_CAPACITY);
    if (length < 0 || (size_t)length >= PMD_PACKAGE_LIST_CAPACITY - 1u)
    {
        kfree(listing);
        return -1;
    }
    listing[length] = '\0';
    cursor = listing;
    while (*cursor)
    {
        char *entry = cursor;
        while (*cursor && *cursor != '\n')
            ++cursor;
        if (*cursor)
            *cursor++ = '\0';
        size_t entry_length = package_strlen(entry);
        int is_directory = entry_length > 0 && entry[entry_length - 1] == '/';
        if (is_directory)
            entry[--entry_length] = '\0';
        if (!package_entry_name_valid(entry))
        {
            result = -1;
            break;
        }
        char child[VFS_MAX_PATH];
        if (package_join_path(child, sizeof(child), path, entry) < 0)
        {
            result = -1;
            break;
        }
        if (is_directory)
        {
            if (package_remove_tree(child, depth + 1u) < 0)
            {
                result = -1;
                break;
            }
        }
        if (vfs_remove(child) < 0)
        {
            result = -1;
            break;
        }
        process_yield();
    }
    kfree(listing);
    if (result == 0 && vfs_remove(path) < 0)
        result = -1;
    return result;
}

static int package_copy_tree(const char *source, const char *destination,
                             unsigned int depth, struct package_copy_context *context)
{
    char *listing;
    char *cursor;
    int length;
    int result = 0;

    if (!context || depth > PMD_PACKAGE_MAX_DEPTH)
        return -1;
    listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
        return -1;
    length = vfs_list(source, listing, PMD_PACKAGE_LIST_CAPACITY);
    if (length < 0 || (size_t)length >= PMD_PACKAGE_LIST_CAPACITY - 1u)
    {
        kfree(listing);
        return -1;
    }
    listing[length] = '\0';
    cursor = listing;
    while (*cursor)
    {
        char *entry = cursor;
        while (*cursor && *cursor != '\n')
            ++cursor;
        if (*cursor)
            *cursor++ = '\0';
        if (++context->entries_copied > PMD_PACKAGE_MAX_ENTRIES)
        {
            result = -1;
            break;
        }
        size_t entry_length = package_strlen(entry);
        int is_directory = entry_length > 0 && entry[entry_length - 1] == '/';
        if (is_directory)
            entry[--entry_length] = '\0';
        if (!package_entry_name_valid(entry))
        {
            result = -1;
            break;
        }
        char source_child[VFS_MAX_PATH];
        char destination_child[VFS_MAX_PATH];
        if (package_join_path(source_child, sizeof(source_child), source, entry) < 0 ||
            package_join_path(destination_child, sizeof(destination_child), destination, entry) < 0)
        {
            result = -1;
            break;
        }
        if (is_directory)
        {
            if (package_ensure_directory(destination_child) < 0 ||
                package_copy_tree(source_child, destination_child, depth + 1u, context) < 0)
            {
                result = -1;
                break;
            }
        }
        else
        {
            if (++context->files_copied > PMD_PACKAGE_MAX_FILES)
            {
                result = -1;
                break;
            }
            int file_size = vfs_read_path(source_child, context->file_buffer, PMD_PACKAGE_IMAGE_CAP);
            if (file_size < 0 || (size_t)file_size >= PMD_PACKAGE_IMAGE_CAP ||
                vfs_write_file(destination_child, context->file_buffer, (size_t)file_size) < 0)
            {
                result = -1;
                break;
            }
        }
        process_yield();
    }
    kfree(listing);
    return result;
}

static int package_is_bundle_name(const char *name)
{
    size_t length = package_strlen(name);
    if (length <= 4)
        return 0;
    const char *extension = name + length - 4u;
    return extension[0] == '.' &&
           package_to_upper(extension[1]) == 'P' &&
           package_to_upper(extension[2]) == 'M' &&
           package_to_upper(extension[3]) == 'D';
}

static int package_selected_root(const char *volume_mount, char *root, size_t capacity)
{
    const char *mount = volume_mount ? volume_mount : PMD_PACKAGE_DEFAULT_VOLUME;
    size_t mount_length = package_strlen(mount);
    if (mount_length <= 9u || mount_length >= VFS_MAX_PATH ||
        mount[0] != '/' || mount[1] != 'V' || mount[2] != 'o' ||
        mount[3] != 'l' || mount[4] != 'u' || mount[5] != 'm' ||
        mount[6] != 'e' || mount[7] != 's' || mount[8] != '/' ||
        mount[mount_length - 1u] == '/')
        return -1;

    int mounted = 0;
    size_t count = vfs_mount_count();
    for (size_t i = 0; i < count; ++i)
    {
        char mount_path[VFS_MAX_PATH];
        if (vfs_mount_path_at(i, mount_path, sizeof(mount_path)) == 0 &&
            package_text_equal(mount_path, mount))
        {
            mounted = 1;
            break;
        }
    }
    if (!mounted || mount_length + 5u >= capacity)
        return -1;

    for (size_t i = 0; i < mount_length; ++i)
        root[i] = mount[i];
    root[mount_length] = '/';
    root[mount_length + 1u] = 'A';
    root[mount_length + 2u] = 'p';
    root[mount_length + 3u] = 'p';
    root[mount_length + 4u] = 's';
    root[mount_length + 5u] = '\0';
    return 0;
}

static int package_install_bundle(const char *source, int updating,
                                  const char *package_root)
{
    struct package_manifest manifest;
    char app_name[13];
    char app_path[VFS_MAX_PATH];
    char versions_path[VFS_MAX_PATH];
    char version_name[9];
    char version_path[VFS_MAX_PATH];
    char current_version[8];
    uint16_t current_parts[3];
    char current_path[VFS_MAX_PATH];
    char current_contents[16];
    struct package_copy_context copy_context;
    int installed = 0;

    if (!package_is_bundle_name(source) || package_bundle_valid(source, &manifest) < 0)
    {
        vga_write_line("pkg: invalid package bundle or manifest.");
        return -1;
    }

    size_t id_length = package_strlen(manifest.id);
    for (size_t i = 0; i < id_length; ++i)
        app_name[i] = manifest.id[i];
    app_name[id_length++] = '.';
    app_name[id_length++] = 'P';
    app_name[id_length++] = 'M';
    app_name[id_length++] = 'D';
    app_name[id_length] = '\0';

    if (package_join_path(app_path, sizeof(app_path), package_root, app_name) < 0)
        return -1;
    installed = package_read_current(app_path, current_version, current_parts) == 0;
    if (!updating && installed)
    {
        vga_write_line("pkg: already installed; use 'pkg update <bundle-or-repository>'.");
        return -1;
    }
    if (updating && !installed)
    {
        vga_write_line("pkg: package is not installed.");
        return 1;
    }
    if (updating && package_version_compare(manifest.version_parts, current_parts) <= 0)
    {
        vga_write_line("pkg: installed version is current or newer.");
        return 0;
    }
    if (package_version_directory(manifest.version, version_name) < 0 ||
        package_join_path(versions_path, sizeof(versions_path), app_path, "VERSIONS") < 0 ||
        package_join_path(version_path, sizeof(version_path), versions_path, version_name) < 0 ||
        package_join_path(current_path, sizeof(current_path), app_path, "CURRENT.INI") < 0)
        return -1;

    if (package_ensure_directory(package_root) < 0 ||
        package_ensure_directory(app_path) < 0 ||
        package_ensure_directory(versions_path) < 0)
    {
        vga_write_line("pkg: install volume is not writable or package directories cannot be created.");
        return -1;
    }

    int version_exists = package_directory_exists(version_path);
    if (version_exists < 0)
    {
        vga_write_line("pkg: unable to inspect package destination.");
        return -1;
    }
    if (version_exists > 0)
    {
        if (package_remove_tree(version_path, 0) < 0)
        {
            vga_write_line("pkg: cannot replace an incomplete version directory.");
            return -1;
        }
    }
    if (package_ensure_directory(version_path) < 0)
    {
        vga_write_line("pkg: cannot create package version directory.");
        return -1;
    }

    copy_context.file_buffer = (char *)kalloc(PMD_PACKAGE_IMAGE_CAP);
    copy_context.files_copied = 0;
    copy_context.entries_copied = 0;
    if (!copy_context.file_buffer)
    {
        vga_write_line("pkg: insufficient memory for package copy.");
        return -1;
    }
    if (package_copy_tree(source, version_path, 0, &copy_context) < 0)
    {
        kfree(copy_context.file_buffer);
        vga_write_line("pkg: bundle copy failed; previous active version was kept.");
        return -1;
    }
    kfree(copy_context.file_buffer);

    size_t version_length = package_strlen(manifest.version);
    for (size_t i = 0; i < version_length; ++i)
        current_contents[i] = manifest.version[i];
    current_contents[version_length++] = '\n';
    if (vfs_write_file(current_path, current_contents, version_length) < 0)
    {
        vga_write_line("pkg: package copied, but active-version metadata could not be updated.");
        return -1;
    }

    vga_write("pkg: ");
    vga_write(manifest.name);
    vga_write(" ");
    vga_write_line(manifest.version);
    return 0;
}

int pmd_package_list(const char *volume_mount)
{
    char package_root[VFS_MAX_PATH];
    if (package_selected_root(volume_mount, package_root, sizeof(package_root)) < 0)
    {
        vga_write_line("pkg: selected volume is not mounted in VFS.");
        return -1;
    }

    char *listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
    {
        vga_write_line("pkg: insufficient memory.");
        return -1;
    }
    int length = vfs_list(package_root, listing, PMD_PACKAGE_LIST_CAPACITY);
    if (length < 0)
    {
        int volume_exists = package_directory_exists(volume_mount ? volume_mount :
                                                     PMD_PACKAGE_DEFAULT_VOLUME);
        if (volume_exists == 1)
            vga_write_line("No PMD packages installed.");
        else
            vga_write_line("pkg: selected package volume is unavailable.");
        kfree(listing);
        return volume_exists == 1 ? 0 : -1;
    }
    if ((size_t)length >= PMD_PACKAGE_LIST_CAPACITY - 1u)
    {
        kfree(listing);
        vga_write_line("pkg: installed package list is too large.");
        return -1;
    }
    listing[length] = '\0';
    int found = 0;
    char *cursor = listing;
    while (*cursor)
    {
        char *entry = cursor;
        while (*cursor && *cursor != '\n')
            ++cursor;
        if (*cursor)
            *cursor++ = '\0';
        size_t entry_length = package_strlen(entry);
        if (entry_length > 1 && entry[entry_length - 1] == '/')
        {
            entry[entry_length - 1] = '\0';
            if (package_is_bundle_name(entry))
            {
                char app_path[VFS_MAX_PATH];
                char version[8];
                uint16_t parts[3];
                if (package_join_path(app_path, sizeof(app_path), package_root, entry) == 0 &&
                    package_read_current(app_path, version, parts) == 0)
                {
                    vga_write(entry);
                    vga_write(" ");
                    vga_write_line(version);
                    found = 1;
                }
            }
        }
    }
    if (!found)
        vga_write_line("No PMD packages installed.");
    kfree(listing);
    return 0;
}

int pmd_package_install(const char *bundle_path, const char *volume_mount)
{
    if (!bundle_path || bundle_path[0] != '/')
    {
        vga_write_line("Usage: pkg install <absolute-bundle-path> [/Volumes/DiskN]");
        return -1;
    }
    char package_root[VFS_MAX_PATH];
    if (package_selected_root(volume_mount, package_root, sizeof(package_root)) < 0)
    {
        vga_write_line("pkg: selected volume is not mounted in VFS.");
        return -1;
    }
    return package_install_bundle(bundle_path, 0, package_root);
}

int pmd_package_update(const char *bundle_or_repository_path,
                       const char *volume_mount)
{
    if (!bundle_or_repository_path || bundle_or_repository_path[0] != '/')
    {
        vga_write_line("Usage: pkg update <absolute-bundle-or-repository-path> [/Volumes/DiskN]");
        return -1;
    }
    char package_root[VFS_MAX_PATH];
    if (package_selected_root(volume_mount, package_root, sizeof(package_root)) < 0)
    {
        vga_write_line("pkg: selected volume is not mounted in VFS.");
        return -1;
    }
    if (package_is_bundle_name(bundle_or_repository_path))
        return package_install_bundle(bundle_or_repository_path, 1, package_root);

    char *listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
    {
        vga_write_line("pkg: insufficient memory.");
        return -1;
    }
    int length = vfs_list(bundle_or_repository_path, listing, PMD_PACKAGE_LIST_CAPACITY);
    if (length < 0 || (size_t)length >= PMD_PACKAGE_LIST_CAPACITY - 1u)
    {
        kfree(listing);
        vga_write_line("pkg: unable to read repository directory.");
        return -1;
    }
    listing[length] = '\0';
    int failures = 0;
    unsigned int candidates = 0;
    char *cursor = listing;
    while (*cursor)
    {
        char *entry = cursor;
        while (*cursor && *cursor != '\n')
            ++cursor;
        if (*cursor)
            *cursor++ = '\0';
        size_t entry_length = package_strlen(entry);
        if (entry_length <= 1 || entry[entry_length - 1] != '/')
            continue;
        entry[entry_length - 1] = '\0';
        if (!package_is_bundle_name(entry))
            continue;
        char bundle_path[VFS_MAX_PATH];
        if (package_join_path(bundle_path, sizeof(bundle_path),
                              bundle_or_repository_path, entry) < 0)
        {
            ++failures;
            continue;
        }
        ++candidates;
        if (package_install_bundle(bundle_path, 1, package_root) < 0)
            ++failures;
    }
    kfree(listing);
    if (candidates == 0)
    {
        vga_write_line("pkg: repository has no .PMD package directories.");
        return -1;
    }
    if (failures)
    {
        vga_write_line("pkg: some repository packages could not be updated.");
        return -1;
    }
    vga_write_line("pkg: repository update scan complete.");
    return 0;
}

int pmd_package_enumerate(const char *volume_mount,
                          struct pmd_package_app *apps,
                          size_t capacity, size_t *count)
{
    char package_root[VFS_MAX_PATH];
    char *listing;
    int length;
    size_t found = 0;

    if (!apps || capacity == 0 || !count)
        return -1;
    *count = 0;
    if (package_selected_root(volume_mount, package_root, sizeof(package_root)) < 0)
        return -1;

    listing = (char *)kalloc(PMD_PACKAGE_LIST_CAPACITY);
    if (!listing)
        return -1;
    length = vfs_list(package_root, listing, PMD_PACKAGE_LIST_CAPACITY);
    if (length < 0 || (size_t)length >= PMD_PACKAGE_LIST_CAPACITY - 1u)
    {
        kfree(listing);
        return length < 0 ? 0 : -1; /* no Apps dir yet: zero apps, not an error */
    }
    listing[length] = '\0';

    char *cursor = listing;
    while (*cursor && found < capacity)
    {
        char *entry = cursor;
        while (*cursor && *cursor != '\n')
            ++cursor;
        if (*cursor)
            *cursor++ = '\0';
        size_t entry_length = package_strlen(entry);
        if (entry_length <= 1 || entry[entry_length - 1] != '/')
            continue;
        entry[entry_length - 1] = '\0';
        if (!package_is_bundle_name(entry))
            continue;

        /* Static scratch: callers (GUI/shell) run on 4 KiB stacks. */
        static char app_path[VFS_MAX_PATH];
        static char version[8];
        static char version_name[9];
        static char version_path[VFS_MAX_PATH];
        static char manifest_path[VFS_MAX_PATH];
        uint16_t parts[3];
        struct package_manifest manifest;
        struct pmd_package_app *app = &apps[found];

        if (package_join_path(app_path, sizeof(app_path), package_root, entry) < 0 ||
            package_read_current(app_path, version, parts) < 0 ||
            package_version_directory(version, version_name) < 0 ||
            package_join_path(version_path, sizeof(version_path), app_path, "VERSIONS") < 0 ||
            package_join_path(version_path, sizeof(version_path), version_path, version_name) < 0 ||
            package_join_path(manifest_path, sizeof(manifest_path), version_path,
                              PMD_PACKAGE_MANIFEST) < 0 ||
            package_manifest_parse(manifest_path, &manifest) < 0)
            continue;

        if (package_copy_text(app->id, sizeof(app->id), manifest.id) < 0 ||
            package_copy_text(app->name, sizeof(app->name), manifest.name) < 0 ||
            package_copy_text(app->version, sizeof(app->version), manifest.version) < 0 ||
            package_join_path(app->entry_path, sizeof(app->entry_path), version_path,
                              manifest.entry) < 0)
            continue;
        app->icon_path[0] = '\0';
        if (manifest.icon[0] != '\0' &&
            package_join_path(app->icon_path, sizeof(app->icon_path), version_path,
                              manifest.icon) < 0)
            continue;
        ++found;
    }
    kfree(listing);
    *count = found;
    return 0;
}

static int package_starts_with(const char *text, const char *prefix)
{
    while (*prefix)
    {
        if (*text++ != *prefix++)
            return 0;
    }
    return 1;
}

int pmd_package_launch_id(const char *id, const char *volume_mount)
{
    char package_root[VFS_MAX_PATH];
    char app_name[13];
    char app_path[VFS_MAX_PATH];
    char version_name[9];
    char version_path[VFS_MAX_PATH];
    char manifest_path[VFS_MAX_PATH];
    char entry_path[VFS_MAX_PATH];
    char version[8];
    uint16_t parts[3];
    struct package_manifest manifest;

    if (!id || !package_identifier_valid(id))
    {
        vga_write_line("pkg: invalid package id.");
        return -1;
    }
    if (package_selected_root(volume_mount, package_root, sizeof(package_root)) < 0)
    {
        vga_write_line("pkg: selected volume is not mounted in VFS.");
        return -1;
    }

    size_t id_length = package_strlen(id);
    for (size_t i = 0; i < id_length; ++i)
        app_name[i] = package_to_upper(id[i]);
    app_name[id_length] = '\0';
    if (id_length + 5u > sizeof(app_name))
    {
        vga_write_line("pkg: package id too long.");
        return -1;
    }
    app_name[id_length++] = '.';
    app_name[id_length++] = 'P';
    app_name[id_length++] = 'M';
    app_name[id_length++] = 'D';
    app_name[id_length] = '\0';

    if (package_join_path(app_path, sizeof(app_path), package_root, app_name) < 0 ||
        package_read_current(app_path, version, parts) < 0)
    {
        vga_write_line("pkg: package is not installed.");
        return -1;
    }
    if (package_version_directory(version, version_name) < 0 ||
        package_join_path(version_path, sizeof(version_path), app_path, "VERSIONS") < 0 ||
        package_join_path(version_path, sizeof(version_path), version_path, version_name) < 0 ||
        package_join_path(manifest_path, sizeof(manifest_path), version_path,
                          PMD_PACKAGE_MANIFEST) < 0 ||
        package_manifest_parse(manifest_path, &manifest) < 0 ||
        package_bundle_valid(version_path, &manifest) < 0 ||
        package_join_path(entry_path, sizeof(entry_path), version_path, manifest.entry) < 0)
    {
        vga_write_line("pkg: installed package failed validation (manifest, ELF or SHA-256).");
        return -1;
    }

    if (pmd_package_launch(entry_path) < 0)
    {
        vga_write_line("pkg: failed to load or start the application.");
        return -1;
    }
    vga_write("pkg: launched ");
    vga_write(manifest.name);
    vga_write(" ");
    vga_write_line(manifest.version);
    return 0;
}

int pmd_package_verify(const char *bundle_path)
{
    struct package_manifest manifest;
    if (!bundle_path || !package_is_bundle_name(bundle_path) ||
        package_bundle_valid(bundle_path, &manifest) < 0)
    {
        vga_write_line("pkg: verify FAILED (manifest, ELF or SHA-256 mismatch).");
        return -1;
    }
    if (manifest.sha256[0] != '\0')
        vga_write_line("pkg: verify OK (ELF valid, SHA-256 matches).");
    else
        vga_write_line("pkg: verify OK (ELF valid; manifest has no sha256).");
    return 0;
}

int pmd_package_launch(const char *entry_path)
{
    uint8_t *image;
    int length;
    struct pmd_image_info info;
    int pid;

    if (!entry_path || entry_path[0] != '/')
        return -1;
    image = (uint8_t *)kalloc(PMD_PACKAGE_IMAGE_CAP);
    if (!image)
    {
        klog_error("pmd: launch: out of memory for image");
        return -1;
    }
    length = vfs_read_path(entry_path, (char *)image, PMD_PACKAGE_IMAGE_CAP);
    if (length <= 0 || (size_t)length >= PMD_PACKAGE_IMAGE_CAP)
    {
        klog_error("pmd: launch: could not read app image");
        kfree(image);
        return -1;
    }
    if (pmd_validate_elf32(image, (size_t)length, &info) < 0)
    {
        klog_error("pmd: launch: invalid ELF image");
        kfree(image);
        return -1;
    }
    /* Window title from the bundle folder in the path, e.g.
     * /Volumes/Disk0/BROWSER.PMD/BIN/BROWSER.ELF -> "BROWSER.PMD",
     * or .../Apps/browser/VERSIONS/V1/BIN/BROWSER.ELF -> file stem. */
    {
        char title[40];
        const char *begin = entry_path;
        const char *cursor = entry_path;
        const char *segment = entry_path;
        title[0] = '\0';
        while (*cursor)
        {
            if (*cursor == '/')
            {
                const char *next = cursor + 1;
                if (package_starts_with(next, "BIN/") && cursor > entry_path)
                {
                    size_t n = 0;
                    while (segment + n < cursor && n + 1u < sizeof(title))
                    {
                        title[n] = segment[n];
                        ++n;
                    }
                    title[n] = '\0';
                    break;
                }
                segment = next;
            }
            ++cursor;
        }
        (void)begin;
        pid = process_create_pmd_named(image, (size_t)length,
                                       title[0] ? title : "PMD app");
    }
    kfree(image);
    return pid < 0 ? -1 : 0;
}
