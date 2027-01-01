# Native application packages

## Status

proOS supports installing and versioning local PMD directory bundles on the
boot volume. Installation copies package files and validates the declared
ELF32/i386 entry image. If the manifest has a `sha256` line, the entry image
must match that digest on verify, install, update and launch. `pkg run <id>`
resolves the installed package's `CURRENT.INI` pointer and starts its entry in
the limited Ring 3 runtime. `run` still loads a raw `.pmd` or `.elf` image by
path. The desktop dock enumerates installed bundles and launches their active
entry images. The Editor dock tile is a special case that opens the built-in
graphical editor. The desktop and Terminal remain kernel-owned components.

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
sha256=<64 hex characters>
```

`sha256` is optional and, when present, is the hex SHA-256 of the entry image.

`id` is 1-8 ASCII letters, digits, `_`, or `-`. `version` has one to three
numeric dot-separated components, each fitting in 16 bits; its full spelling
is at most seven characters. `entry` is a relative path made of FAT 8.3
components. Each bundle is limited to 128 files, eight directory levels, and
8191 bytes per file. These limits match the current VFS/FAT path and read
interfaces and will be revisited when those interfaces support long names and
streaming file reads.

## Building and installing an app package

First build a raw static ELF app as described in
[native-applications.md](./native-applications.md). Wrap that file in a
`.PMD` directory; the package is not itself an ELF image:

```text
MYAPP.PMD/
  MANIFEST.INI
  BIN/
    MYAPP.ELF
  ASSETS/
    ICON.BMP
```

Use this manifest (the `icon` line and asset are optional):

```ini
format=1
id=myapp
name=My App
version=0.1.0
entry=BIN/MYAPP.ELF
icon=ASSETS/ICON.BMP
```

The required keys are `format`, `id`, `name`, `version`, and `entry`.
`format` must be `1`; `name` is printable ASCII (up to 32 characters);
`entry` and the optional `icon` are relative paths using FAT 8.3 components.
The entry must point to the built ELF file. The optional icon must be an
uncompressed 24-bit BMP to be displayed in the dock.

The bundle must already be reachable through a mounted VFS path; the package
manager does not import files directly from the developer host. The stock
image includes the `HELLO.PMD`, `EDITOR.PMD`, and `TERMINAL.PMD` sample
bundles. To install the Hello sample and confirm it is registered:

```text
pkg install /Volumes/Disk0/HELLO.PMD
pkg list
```

An installed app appears as a package tile in the desktop dock. To install a
custom bundle, first stage its directory on a mounted volume, then pass that
VFS path to `pkg install`, for example
`pkg install /Volumes/Disk0/MYAPP.PMD`. `pkg update` accepts a bundle path or a
repository directory containing package subdirectories. See
[system-calls.md](./system-calls.md) for the corresponding app-facing package
syscalls.

## Shell commands

- `pkg list` lists packages with an active installed version.
- `pkg list <volume-mount>` lists packages on a selected mounted volume.
- `pkg install <bundle-path> [volume-mount]` installs a local bundle.
- `pkg update <bundle-or-repository-path> [volume-mount]` updates one package, or
  scans direct `.PMD` subdirectories and updates installed packages when a
  higher version is available.
- `pkg run <id> [volume-mount]` validates and launches an installed package.
- `pkg verify <bundle-path>` validates the manifest, ELF entry and optional
  SHA-256 without installing.

Package file operations yield between entries so the GUI and other processes
remain responsive during installs and updates.
In the desktop Terminal, install and update commands run in the background;
the terminal remains interactive and the dock refreshes when the operation
finishes.

Bundle and repository paths may be relative to the shell's working directory.
The optional volume mount must be an existing VFS mount such as
`/Volumes/Disk1`; without it, the boot mount `/Volumes/Disk0` is selected.
Installed bundles are stored under `<volume-mount>/Apps/<ID>.PMD/`. Each
version is copied under `VERSIONS/`; the bundle's `CURRENT.INI` selects the
active version. A new version is copied before that pointer is changed, so a
failed copy does not replace the previous active version. The manager does not
resolve dependencies, access network repositories, remove packages, or verify
cryptographic signatures. SHA-256 detects corruption or a manifest/entry
mismatch, but it is not a signature: anyone who can edit the bundle can also
update the manifest digest. Use only trusted local package directories.

Physical partitions discovered by `volmgr` are inventory records only; the
current FAT filesystem layer does not mount arbitrary partition devices as
VFS volumes. Package installation can target any FAT-backed VFS mount that
already exists, including the boot image and optional in-memory FAT clones;
the selector does not make an unmounted physical partition available.

## Compatibility

`pmdcheck <file.pmd>` validates a raw ELF32/i386 image without executing it.
The host-side `pmdtool` (built with `make pmdtool`) lists, searches, queries,
verifies, compiles and packs bundles. See [pmdtool.md](pmdtool.md).
`run <file.pmd|file.elf>` executes a raw image through the current restricted
Ring 3 runtime. A `.PMD` directory is a package bundle and is not itself an
executable image.
