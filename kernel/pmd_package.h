#ifndef PMD_PACKAGE_H
#define PMD_PACKAGE_H

#include <stddef.h>

#define PMD_PACKAGE_APP_PATH_MAX 128u

struct pmd_package_app
{
    char id[9];
    char name[33];
    char version[8];
    char entry_path[PMD_PACKAGE_APP_PATH_MAX];
    char icon_path[PMD_PACKAGE_APP_PATH_MAX];
};

int pmd_package_list(const char *volume_mount);
int pmd_package_install(const char *bundle_path, const char *volume_mount);
int pmd_package_update(const char *bundle_or_repository_path,
                       const char *volume_mount);

/* Enumerate installed packages (those with a CURRENT.INI active version) on
 * a volume, resolving each manifest's entry and optional icon to absolute
 * VFS paths. Used by the GUI dock; returns 0 and sets *count on success. */
int pmd_package_enumerate(const char *volume_mount,
                          struct pmd_package_app *apps,
                          size_t capacity, size_t *count);

/* Load and start the ELF image at an absolute bundle entry path in Ring 3. */
int pmd_package_launch(const char *entry_path);

/* Find an installed package by ID, verify ELF/SHA-256, then launch it. */
int pmd_package_launch_id(const char *id, const char *volume_mount);

/* Validate a bundle's manifest, ELF entry and optional SHA-256 digest. */
int pmd_package_verify(const char *bundle_path);

#endif
