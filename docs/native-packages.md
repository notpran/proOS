# Native application packages

## Status

proOS supports installing and versioning local PMD directory bundles on the
boot volume. Installation copies package files and validates the declared
ELF32/i386 entry image. `run` can load a raw `.pmd` or `.elf` file into the
limited Ring 3 runtime, but it does not resolve a bundle's `CURRENT.INI`
pointer or launch packages by ID. The desktop remains a system component, and
the Terminal is not packaged as a user application.

## Bundle layout

A repository contains one directory per package. Directory names end in
`.PMD`; the bundle contains a `MANIFEST.INI`, the executable image, and
optional assets:

```text
HELLO.PMD/
  MANIFEST.INI
  BIN/
    HELLO.ELF
  ASSETS/
    ICON.BMP
```

The manifest is UTF-8-compatible ASCII key/value text:

```ini
format=1
id=hello
name=Hello
version=0.1.0
entry=BIN/HELLO.ELF
```

`id` is 1-8 ASCII letters, digits, `_`, or `-`. `version` has one to three
numeric dot-separated components, each fitting in 16 bits; its full spelling
is at most seven characters. `entry` is a relative path made of FAT 8.3
components. Each bundle is limited to 128 files, eight directory levels, and
8191 bytes per file. These limits match the current VFS/FAT path and read
interfaces and will be revisited when those interfaces support long names and
streaming file reads.

## Shell commands

- `pkg list` lists packages with an active installed version.
- `pkg list <volume-mount>` lists packages on a selected mounted volume.
- `pkg install <bundle-path> [volume-mount]` installs a local bundle.
- `pkg update <bundle-or-repository-path> [volume-mount]` updates one package, or
  scans direct `.PMD` subdirectories and updates installed packages when a
  higher version is available.

Bundle and repository paths may be relative to the shell's working directory.
The optional volume mount must be an existing VFS mount such as
`/Volumes/Disk1`; without it, the boot mount `/Volumes/Disk0` is selected.
Installed bundles are stored under `<volume-mount>/Apps/<ID>.PMD/`. Each
version is copied under `VERSIONS/`; the bundle's `CURRENT.INI` selects the
active version. A new version is copied before that pointer is changed, so a
failed copy does not replace the previous active version. The manager does not
resolve dependencies, access network repositories, verify signatures, remove
packages, or launch by package ID. Use only trusted local package directories.

Physical partitions discovered by `volmgr` are inventory records only; the
current FAT filesystem layer does not mount arbitrary partition devices as
VFS volumes. Package installation can target any FAT-backed VFS mount that
already exists, including the boot image and optional in-memory FAT clones;
the selector does not make an unmounted physical partition available.

## Compatibility

`pmdcheck <file.pmd>` validates a raw ELF32/i386 image without executing it.
`run <file.pmd|file.elf>` executes a raw image through the current restricted
Ring 3 runtime. A `.PMD` directory is a package bundle and is not itself an
executable image.
