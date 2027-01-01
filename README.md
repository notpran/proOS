# proOS

proOS is a BIOS/MBR 32-bit hobby operating system made by me!

## Repository Layout

- `boot/mbr.asm` – 512-byte MBR that loads the stage-2 loader
- `boot/stage2.asm` – real-mode loader that switches to 32-bit protected mode, loads the kernel and a FAT16 disk image, and passes VBE framebuffer info to the kernel
- `kernel/` – kernel sources (entry stub, linker script, VGA, shell, RAMFS, interrupts, drivers, scheduler)
- `kernel/vbe.c|h` – framebuffer driver and text console shim
- `kernel/gfx.c|h` – minimal compositor and demo windows
- `kernel/fatfs.c|h` – in-memory FAT16/FAT32 filesystem used by VFS mounts
- `kernel/memory.c|h` – kernel allocator used by processes, paging, and GUI buffers
- `kernel/fat16_image.c` – host helper that generates `build/fat16.img` for Stage 2 to load
- `iso/make_iso.sh` – helper to wrap the raw image in an El Torito ISO
- `Makefile` – builds the bootloader, kernel, and raw disk image
- `tests.md` – manual tests for this phase

## Prerequisites

Use MSYS2/WSL2 or another Unix-like environment on Windows. Install:

- `nasm`
- `i686-elf` cross toolchain (`i686-elf-ld`, `i686-elf-objcopy`)
- `xorriso` (for ISO creation)
- `qemu-system-i386` (optional, for quick testing)
- `clang` (host compiler used to build the FAT16 image helper)

Ensure the cross toolchain binaries are on your `PATH`.

## Build

```bash
make
```

Outputs land in `build/`:

- `proos.img` – bootable raw disk image
- `kernel.elf` / `kernel.bin` – linked kernel artifacts
- `mbr.bin`, `stage2.bin` – boot stages
- `fat16.img` – FAT16 volume preloaded with `readme.txt` and `HELLO.PMD`

Create an ISO (requires `xorriso`):

```bash
make iso
```

The script writes `build/proos.iso`.

Clean artifacts:

```bash
make clean
```

## Run in QEMU

```bash
make run-qemu
```
## Expected Boot Flow

1. `mbr.asm` loads `stage2.asm` into 0x7E00.
2. Stage 2 loads the kernel into 0x00010000, enables the A20 line, enters protected mode, copies the kernel to 0x00100000, and jumps to `_start`.
3. `_start` (from `crt0.s`) sets up the stack and calls `kmain`.
4. `kmain` initializes video, paging, VFS, the boot FAT image, device/volume inventory, and kernel services.
5. The shell waits for keyboard input (IRQ-driven) and supports:
   - `help`
   - `clear`
   - `echo <text>` / `echo <text> > <file>`
   - `mem`
   - `reboot`
   - `ls`
   - `cat <file>`
   - `proc_list`
  - `bench [cpu|ram|disk|net|threads]` runs OS micro-benchmarks and checks
  - `pkg list|run|verify|install|update` manages PMD package bundles
6. Scheduler boots the existing init/service threads and demonstrates IPC (`ECHO: Hello` banner at boot); these legacy service threads still run in Ring 0.
7. The boot FAT image is copied to 0x00200000 and mounted at `/Volumes/Disk0`; FAT16 and FAT32 are supported through the in-memory FAT layer.
8. When `gfx` is entered, the framebuffer compositor draws a demo desktop with windowed output; keyboard input remains routed to the shell.

## Known Limitations

- FAT volumes support 8.3 names; FAT long-filename entries are skipped. The VFS path reader is capped at small files and does not provide generic offset-based streaming.
- The volume manager inventories partition block devices, but arbitrary physical partitions are not mounted into VFS. `/Volumes/Disk0` is the boot FAT image; optional additional FAT mounts are in-memory clones.
- RAMFS is a fixed-capacity in-memory filesystem and is volatile across reboot.
- `run <file.pmd|file.elf>` supports static ELF32/i386 images in the limited Ring 3 mapping. Native apps currently have only write, yield, sleep, and exit syscalls; there is no package-ID launcher or filesystem/GUI syscall API.
- The PMD package manager installs local directory bundles on `/Volumes/Disk0` by default and can target another already-mounted VFS volume; `pkg run <id>` launches an installed package and `pkg verify` checks the manifest, ELF entry and optional SHA-256. It does not fetch remote repositories, verify cryptographic signatures, resolve dependencies, or uninstall packages.
- Framebuffer path assumes a 32-bpp VESA mode; systems without that support fall back to VGA text automatically.
- Mouse input currently supports PS/2 relative packets, including wheel and five-button packets when the device reports them. Sensitivity can be overridden for the PS/2 source; USB HID mice, absolute tablets, and multitouch trackpads are not implemented.
- The 32-bit paging setup does not enforce non-executable data pages, so the early native runtime is not a hardened security boundary.
- `reboot` relies on controller reset and may fall through to an infinite `hlt` if unsupported.

See [native-applications.md](docs/native-applications.md),
[native-packages.md](docs/native-packages.md), and
[update-notes-hybrid.md](docs/update-notes-hybrid.md) for the application,
package, and filesystem contracts.
