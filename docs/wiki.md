# proOS Wiki

A single-page developer reference: how the system boots, how graphics are
drawn, how `.PMD` apps work, how to build your own app (C, C++, NASM asm,
Rust notes), how the bootable FAT disk image is compiled, and how package
`MANIFEST.INI` files install apps into the dock.

Related deep dives: [native applications](./native-applications.md),
[native packages](./native-packages.md), [GUI architecture](./gui-architecture.md),
[rendering & terminal](./gui-rendering-terminal.md), [networking](./networking.md),
[system calls](./system-calls.md), [shell](./shell.md).

## Contents

- [1. Boot flow and disk image layout](#1-boot-flow-and-disk-image-layout)
- [2. Graphics: framebuffer, backbuffer, compositing](#2-graphics-framebuffer-backbuffer-compositing)
- [3. PMD explained: raw ELF vs package bundle](#3-pmd-explained-raw-elf-vs-package-bundle)
- [4. Building your own app](#4-building-your-own-app)
- [5. Compiling the FAT boot image](#5-compiling-the-fat-boot-image)
- [6. MANIFEST.INI and installing packages](#6-manifestini-and-installing-packages)
- [7. Dock, your data, and networking](#7-dock-your-data-and-networking)
- [8. Troubleshooting](#8-troubleshooting)

## 1. Boot flow and disk image layout

1. `boot/mbr.asm` (sector 0) loads stage 2 (`STAGE2_SECTORS`, currently 6)
   to `0x7E00` and jumps to it.
2. `boot/stage2.asm` reads the kernel into a temp buffer, loads the FAT
   image, probes a 32-bpp linear VBE mode (see §2), enables A20, enters
   protected mode, copies the kernel to `0x00100000`, fills `boot_info`
   at `0xFE00` (framebuffer ptr/pitch/size, RGB masks, FAT location, BIOS
   font), and jumps to the kernel.
3. `kernel/crt0.s` zeroes BSS and calls `kmain`, which initializes memory,
   identity paging, VFS/FAT, devices (including the e1000 NIC), services,
   and the GUI service. The recovery shell thread starts dormant; pressing
   Escape in the GUI hands input to it.

The disk image (`build/proos.img`, assembled by `make`) is laid out as:

| Offset (sectors) | Contents | Makefile knobs |
|---|---|---|
| 0 | MBR | `boot/mbr.asm` (`STAGE2_SECTORS` there must match) |
| 1 | Stage 2 loader (`STAGE2_SECTORS` sectors) | `STAGE2_SECTORS=6` |
| 7 | Kernel binary (`KERNEL_SECTORS` reserved) | `KERNEL_OFFSET=7`, `KERNEL_SECTORS=896` |
| 903 | FAT16 image (512 sectors) with the `.PMD` bundles | `FAT16_SECTORS=512` |

`KERNEL_OFFSET` must equal `1 + STAGE2_SECTORS`, and `FAT16_OFFSET` is
derived as `KERNEL_OFFSET + KERNEL_SECTORS`. If the kernel outgrows its
reservation, raise `KERNEL_SECTORS` (stage 2 reads exactly that many
sectors; overshoot silently overwrites the FAT image). The temp load
addresses in stage 2 (`0x10000` kernel, `0x90000` FAT) and final addresses
(`0x100000` kernel, `0x280000` FAT) constrain how large these regions can
be — the kernel must end before `0x280000`.

## 2. Graphics: framebuffer, backbuffer, compositing

There are two display backends behind one compositor
(`gui/graphics.cpp`, `gui/compositor.c`):

**Mode selection (boot).** Stage 2 enumerates every VBE mode from the BIOS
controller info (`AX=4F00`), keeps the best 32-bpp linear mode — exact
1920×1080 wins via a score bonus, otherwise the largest resolution — and
falls back to a legacy hardcoded list (`0x143, 0x142, 0x141, 0x118`) if
enumeration fails. The preferred size is `CONFIG_DISPLAY_WIDTH/HEIGHT`
(1920×1080) in `kernel/config.h`. Note some BIOSes (SeaVGABIOS under
QXL/StdVGA) only offer up to 800×600; the Virtio-GPU path below is not
BIOS-limited.

**VBE path.** `kernel/vbe.c` validates the handoff (pitch alignment, RGB
masks, no overlap with kernel heap/FAT). GUI pixels are canonical
`0x00RRGGBB`; `gfx_present` copies the backbuffer directly when the VBE
layout is native, or packs channels per the reported masks.

**Virtio-GPU path.** `kernel/virtio_gpu.c` queries the host display mode
and requests at least 1920×1080 (`CONFIG_DISPLAY_*`) — QEMU scales it to
the window. Rendering is ping-pong double-buffered
(`gui/graphics_virtio.cpp`): draw into the CPU backbuffer → transfer the
damaged band with `TRANSFER_TO_HOST_2D` into the *off-screen* host
resource → `SET_SCANOUT` flips atomically → `RESOURCE_FLUSH`. If a second
host resource is rejected, it degrades to single-buffered region presents.

**Compositing.** One kernel-heap backbuffer (`width × height × 4`, allocated
with `kalloc_zero`; 1920×1080 ≈ 8.3 MiB of the 16 MiB heap) holds, in order:
wallpaper, windows, menu bar, dock, then the software cursor (save-under
fast path copies only the cursor box on plain mouse moves). Damage
rectangles are tracked so presents copy only changed regions (full-width
bands for Virtio compatibility). Fonts come from the BIOS font, an embedded
BDF asset (`assets/font.bdf`), or `font.psf` on Disk0, in that priority.

**"Black screen" with QXL?** `-vga qxl`/StdVGA tops out at 800×600 in this
BIOS, so the desktop renders small in the middle of a black QEMU window —
it is not hung. `make run-qemu` on Linux now defaults to Virtio-GPU
(1920×1080, fills the window). To check whether the guest actually
rendered, use the serial log (`make run-qemu-virtio-serial`) and look for
`virtio-gpu: 1080p scanout requested` / `double-buffered scanout enabled`.

## 3. PMD explained: raw ELF vs package bundle

"PMD" is used for two different things:

- A **raw app image**: a static ELF32/i386 `ET_EXEC` file (conventionally
  named `*.pmd` or `*.elf`). This is what you compile and link. Validation
  (`kernel/pmd.c: pmd_validate_elf32`) rejects dynamic linking,
  interpreters, writable+executable segments, and out-of-range addresses.
- A **package bundle**: a *directory* named e.g. `MYAPP.PMD/` containing
  `MANIFEST.INI`, `BIN/MYAPP.ELF` (the raw image) and optional
  `ASSETS/ICON.BMP`. Bundles are what `pkg install` manages; `run` does
  **not** take a bundle directory.

**Runtime.** `run <path>` / dock launches validate the ELF, create a
per-process page directory, map load segments plus a one-page stack into
the 4 MiB user region at `0x40000000` (top page = stack), and enter Ring 3
via `iret`. Entry is `apps/start.S` → `apps/runtime.c` (`pmd_start`) →
your `main(void)` → `pmd_exit`. Apps talk to the kernel through the
syscall envelope SDK in `apps/sdk/proos.h` (`pmd_write`, TTY input, file
read/write limited to `/Users/` and `/Temp/`, package operations, sleep,
exit). There is no hosted libc/C++ runtime, no IPC/window/GUI API for
Ring 3 apps, and no execute-disable bit — treat it as an early isolation
foundation, not a security boundary.

**Limits that bite:** raw images and bundle files are read through VFS
with an 8191-byte cap (`VFS_INLINE_CAP`); FAT names are 8.3; paths in
manifests use 8.3 components. Keep apps tiny.

## 4. Building your own app

### Quick way (C, C++, NASM asm)

```sh
make app APP_SRC=apps/hello.c            # C
make app APP_SRC=myapp.cpp               # C++ (freestanding flags built in)
make app APP_SRC=myapp.asm               # NASM elf32 object
# output: build/custom.pmd (override with APP_OUT=...)
make                                     # rebuilds image; embeds CUSTOM.PMD
```

`make app` compiles `apps/start.S` + `apps/runtime.c` + your source and
links with `apps/linker.ld` at `0x40000000`. The FAT image builder then
embeds `build/custom.pmd` as `CUSTOM.PMD/BIN/CUSTOM.ELF` whenever that
file exists. In-guest:

```text
run /Volumes/Disk0/CUSTOM.PMD/BIN/CUSTOM.ELF
pmdcheck /Volumes/Disk0/CUSTOM.PMD/BIN/CUSTOM.ELF
```

### Writing the app

C — include the SDK and define `main`:

```c
#include "sdk/proos.h"

int main(void)
{
    static const char msg[] = "Hello from my app!\n";
    return pmd_write(msg, sizeof(msg) - 1u) < 0 ? 1 : 0;
}
```

C++ — the SDK header is `extern "C"`-safe, so just define:

```cpp
#include "sdk/proos.h"

extern "C" int main(void) { /* ... */ }
```

The `app` target links C++ with `-ffreestanding -fno-exceptions -fno-rtti
-fno-threadsafe-statics`; do not rely on hosted STL/CRT.

NASM asm — assemble to an elf32 object exporting `main` (the runtime calls
it; there is no `_start` of your own):

```nasm
global main
section .text
main:
    xor eax, eax        ; return 0
    ret
```

Note `pmd_write` is a `static inline` header helper, not an exported
symbol — asm apps that need syscalls must build the syscall envelope
exactly as `apps/sdk/proos.h` does (see `docs/system-calls.md`), or do
the useful work in C and keep asm for leaf routines.

Rust — **not wired into the Makefile.** The viable route today is a
nightly `rustc` with `-Z build-std=core`, target `i686-unknown-none`,
`panic=abort`, `#![no_std]`, emitting an elf32 object with an
`extern "C" fn main`, then linking it with the same `apps/linker.ld`,
`start.S`, and `runtime.c` as C. Expect to hand-roll the syscall envelope
in Rust (layouts are in `apps/sdk/proos.h`).

### Manual commands (equivalent to `make app`)

```sh
clang --target=i686-elf -m32 -ffreestanding -fno-pic -fno-pie \
  -fno-stack-protector -Iapps -c apps/start.S   -o build/start.o
clang --target=i686-elf -m32 -ffreestanding -fno-pic -fno-pie \
  -fno-stack-protector -Iapps -c apps/runtime.c -o build/runtime.o
clang --target=i686-elf -m32 -ffreestanding -fno-pic -fno-pie \
  -fno-stack-protector -Iapps -c myapp.c         -o build/myapp.o
ld -m elf_i386 -static -T apps/linker.ld -nostdlib \
  build/start.o build/runtime.o build/myapp.o -o build/myapp.pmd
```

With an `i686-elf-gcc` toolchain, substitute it for clang everywhere
(`i686-elf-ld` for `ld`); that is the flow in
[native-applications.md](./native-applications.md).

## 5. Compiling the FAT boot image

`make` builds, in order: MBR, stage 2, kernel ELF→bin, the host FAT-image
tool (`build/fat16_image`, from `kernel/fat16_image.c` with
`-DFAT16_IMAGE_STANDALONE`), the sample apps, then `dd`-assembles
`build/proos.img` at the offsets in §1.

The FAT tool creates 8.3 directories and embeds, from `build/`:

| Bundle | Entry ELF | Built from |
|---|---|---|
| `HELLO.PMD` | `BIN/HELLO.ELF` | `apps/hello.c` |
| `EDITOR.PMD` | `BIN/EDITOR.ELF` | `apps/editor.c` |
| `TERMINAL.PMD` | `BIN/TERMINAL.ELF` | `apps/terminal.c` |
| `FILES.PMD` | `BIN/FILES.ELF` | `apps/files.c` |
| `BROWSER.PMD` | `BIN/BROWSER.ELF` | `apps/browser.c` |
| `CUSTOM.PMD` | `BIN/CUSTOM.ELF` | `build/custom.pmd` (`make app`), only if present |

plus icons (24-bpp BMPs from `assets/`) and a sample `HOME.HTM` for the
Browser. To add another bundled app permanently, add a build rule like
the existing `hello.pmd`/`files.pmd` ones in the `Makefile` and a block
in `kernel/fat16_image.c` mirroring the `FILES` block (directory names
are 11-byte space-padded 8.3 fields). `make iso` wraps the disk image
into `build/proos.iso` with xorriso.

## 6. MANIFEST.INI and installing packages

A bundle is a directory ending in `.PMD`:

```text
MYAPP.PMD/
  MANIFEST.INI
  BIN/
    MYAPP.ELF
  ASSETS/
    ICON.BMP          (optional, uncompressed 24-bpp BMP)
```

`MANIFEST.INI` is ASCII `key=value` lines:

| Key | Required | Rules |
|---|---|---|
| `format` | yes | must be `1` |
| `id` | yes | 1–8 chars: ASCII letters, digits, `_`, `-` |
| `name` | yes | printable ASCII, ≤32 chars (dock label) |
| `version` | yes | 1–3 numeric dot components (≤16-bit each), ≤7 chars total, e.g. `0.1.0` |
| `entry` | yes | relative path of FAT 8.3 components, e.g. `BIN/MYAPP.ELF` |
| `icon` | no | relative 8.3 path to a 24-bpp uncompressed BMP |

Example:

```ini
format=1
id=myapp
name=My App
version=0.1.0
entry=BIN/MYAPP.ELF
icon=ASSETS/ICON.BMP
```

Install/update/list from the shell (Terminal or recovery shell):

```text
pkg install /Volumes/Disk0/MYAPP.PMD     # stage the bundle on a volume first
pkg list
pkg update /Volumes/Disk0/MYAPP.PMD      # newer version replaces the active one
```

Installed copies live under `/Volumes/Disk0/Apps/<ID>.PMD/` with versioned
copies in `VERSIONS/` and a `CURRENT.INI` pointer switched only after a
successful copy, so a failed update keeps the old version. Installed apps
appear as dock tiles after the built-ins (Files, Browser, Terminal, Wiki,
Editor) and launch their `entry` image. Limits: ≤128 files per bundle,
≤8 directory levels, ≤8191 bytes per file. There is no dependency
resolution, signature checking, network repo, uninstall, or launch-by-ID.

## 7. Dock, your data, and networking

Built-in dock (always present, lightweight — no media player):

- **Files** — bundled file-manager app (`FILES.PMD`, or its installed copy).
- **Browser** — bundled text/HTML browser (`BROWSER.PMD`); local
  `file:///Volumes/Disk0/...` pages and remote `http://` pages through the
  kernel TCP/HTTP stack (bare names like `example.com` default to `http://`).
  HTTPS shows a clear message because proOS has no TLS stack yet.
- **Terminal** — the kernel shell (same dispatcher as the recovery shell).
- **Wiki** — this documentation, opened in the Editor from `/Temp/WIKI.TXT`.
- **Editor** — graphical editor for `/Users/` and `/Temp/` text files.

Your data:

| Path | What |
|---|---|
| `/Volumes/Disk0` | boot FAT volume: bundles, `CUSTOM.PMD`, sample HTML |
| `/Users/` | your documents (RAMFS, volatile across reboot) |
| `/Temp/` | scratch (wiki page, app scratch files) |

Networking (kernel stack, QEMU user-net: DHCP `10.0.2.15/24`, gateway/DNS
`10.0.2.2`/`10.0.2.3`, host at `10.0.2.2`). `netd` installs a DHCP lease at
boot, and `net list` shows link/IP/gateway/DNS/DHCP state:

```text
net dhcp                        lease IP/netmask/gateway/DNS
net dns example.com             DNS A lookup (cached)
net http http://10.0.2.2:18080/hello.txt   HTTP/1.0 GET over TCP (cached)
net cache                       ARP/DNS/HTTP cache counts + paging pages
net ping 10.0.2.2 4             ICMP
```

Run QEMU with a NIC: `make run-qemu` already passes
`-device e1000,netdev=net0 -netdev user,id=net0`, e.g.
`net http http://10.0.2.2:8080/` reaches an HTTP server on the host at
port 8080 through slirp.

## 8. Troubleshooting

- **Black/small window (QXL):** see §2 — use Virtio-GPU (`make run-qemu`
  default on Linux) for a full-window 1920×1080 desktop; check the serial
  log for `vbe fb_ptr=` and GUI errors.
- **App "exceeds the VFS limit":** raw images and bundle files must be
  < 8192 bytes; strip the ELF / shrink the app (the samples are ~5 KiB).
- **`run` usage error:** the path must end in `.pmd`/`.elf` (any case) and
  resolve on a mounted volume — check with `ls`/`pmdcheck` first. Volume
  names are case-sensitive (`/Volumes/Disk0/...`).
- **Dock tile missing:** the app is only *installed* if you ran
  `pkg install`; bundled-but-not-installed apps are reachable from the
  Files/Terminal, or via `run /Volumes/Disk0/<APP>.PMD/BIN/<APP>.ELF`.
  The Files/Browser dock tiles launch the bundled copy directly.
- **Kernel grew past its reservation:** raise `KERNEL_SECTORS` in the
  Makefile (§1) and keep `mbr.asm`'s `STAGE2_SECTORS` in sync with the
  Makefile's.
