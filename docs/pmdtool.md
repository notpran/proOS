# pmdtool - host PMD package CLI

`pmdtool` is a host-side tool for proOS PMD bundles. Build it with:

```bash
make pmdtool
```

It is written against the same manifest rules as the kernel package manager:
FAT 8.3 paths, 1-8 character package IDs, 1-3 numeric version parts (up to seven
characters), 128 files per bundle, 8 directory levels, and entry files below
8192 bytes.

## Commands

| Command | Purpose |
|---------|---------|
| `pmdtool list <repo>` | List valid bundles in a repository directory |
| `pmdtool search <repo> <query>` | Filter by id, name or version (case-insensitive) |
| `pmdtool query <repo> <id>` | Show one bundle's manifest and verification result |
| `pmdtool verify <bundle-dir>` | Check manifest, ELF32/i386 entry and SHA-256 |
| `pmdtool pack <src-dir> -o <repo> [--id ID] [--name NAME] [--version V]` | Package a directory tree into `<repo>/<ID>.PMD` |
| `pmdtool repack <bundle-dir> -o <repo>` | Same as `pack`, regenerating manifest and SHA-256 |
| `pmdtool build <source.c> -o <repo> [--id ID] [--name NAME] [--version V]` | Compile a C app with the `apps/` SDK and package it |

A repository is a directory that contains one `<ID>.PMD/` directory per
package. `pack` and `build` create the bundle directory and its
`MANIFEST.INI`; copy that bundle into a FAT volume (or the FAT image) to
install it from the proOS shell with `pkg install <bundle-path>`.

## Detection rules

- `build` compiles `<source.c>` together with `apps/start.S`,
  `apps/runtime.c` and `apps/linker.ld`, then stores the ELF at
  `BIN/<ID>.ELF`.
- `pack` reads an existing `MANIFEST.INI` when present and uses its `id`,
  `name`, `version`, `entry` and optional `icon`. Without a manifest it reads
  `VERSION` (trimmed text) for the version and scans the tree for a valid
  static ELF32/i386 executable, preferring `.ELF`, `BIN/` and `.PMD` names.
- Version defaults to `0.1.0` when neither `--version`, `VERSION` nor a
  manifest supplies one.
- `sha256` in the manifest is the SHA-256 of the entry image. It is regenerated
  by `pack`, `repack` and `build`.

## Example session

```bash
make pmdtool
build/pmdtool build apps/hello.c -o /tmp/repo --id hello --name Hello --version 0.1.0
build/pmdtool search /tmp/repo hel
build/pmdtool query /tmp/repo hello
build/pmdtool verify /tmp/repo/HELLO.PMD
build/pmdtool repack /tmp/repo/HELLO.PMD -o /tmp/repo2
```

On the proOS shell:

```text
pkg list
pkg verify /Volumes/Disk0/HELLO.PMD
pkg install /Volumes/Disk0/HELLO.PMD
pkg run hello
```
