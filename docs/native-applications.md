# Native application images (.pmd)

## Current runtime

The kernel accepts static ELF32/i386 `ET_EXEC` images through `run`. It creates
a per-process page directory, maps the image and a one-page stack as user
pages, enters Ring 3 through `iret`, and updates the TSS kernel stack when the
scheduler switches processes. User exception faults terminate the application;
the scheduler releases its image frames and page tables during zombie cleanup.
Existing `process_create` service threads still run in Ring 0; this user-mode
path is currently specific to native ELF images started with `run`.

The available user virtual region is the 4 MiB range beginning at
`0x40000000`. The top page is reserved for the stack. ELF load pages must be
within this range, may not share a page, and are limited to read-only or
read/write mappings. ELF metadata is validated before allocation. The current
VFS path reader limits a raw application image to 8191 bytes.

Native applications may use `SYS_WRITE` (up to 4096 bytes per call),
`SYS_YIELD`, `SYS_EXIT`, `SYS_SLEEP`, restricted TTY input/clear, file
read/write, and package-manager syscalls. File access is limited to `/Users/`
and `/Temp/`. Syscall envelopes and buffers are checked against present user
page-table entries; output buffers additionally require writable mappings.
IPC, window, and GUI APIs are not exposed to these applications.
The 32-bit paging setup has no execute-disable bit, so page permissions do not
provide hardware-enforced non-executable data pages. Treat this runtime as an
early isolation foundation, not a hardened security boundary.

See [system-calls.md](./system-calls.md) for the syscall ABI, native-app call
reference, argument rules, and return values.

The desktop and Terminal remain kernel-owned system components. A `.PMD`
directory bundle is managed by the package commands; installed package entries
are also shown in the desktop dock. The Editor dock entry opens the built-in
graphical editor rather than its bundled native terminal editor. See
[native-packages.md](./native-packages.md) for package details.

## Editor

Clicking the installed Editor app in the desktop dock opens the kernel-owned
graphical editor. Its toolbar provides New, Open, Save, Save As, and Revert;
the text area supports ordinary typing, mouse placement, arrow keys, Home/End,
Page Up/Down, Backspace, and Delete. Open and Save As accept paths under
`/Users/` or `/Temp/`. Files are limited to 8191 bytes, and unsaved changes
must be saved or reverted before opening another file or closing the window.

The bundled native executable remains available for direct `run` commands.
It opens or creates files under `/Users/` or `/Temp/` and supports files up to
8191 bytes. It starts in insert mode; use the arrow keys, Home/End, Page
Up/Down, Backspace, and Delete to edit. F1 toggles between insert and normal
modes, F2 saves, and F10 quits when there are no unsaved changes. In normal
mode, `:` opens commands and `/` starts a search. Commands include `:w` to
save, `:q` to quit, `:q!` to discard changes, and `:s/old/new/g` to replace
matching text.

## ELF support and commands

The filename extension is a convention; the image itself must be a static
ELF32/i386 executable. Dynamic linking, interpreters, writable-and-executable
segments, unsupported program headers, invalid addresses, and malformed
images are rejected.

- `pmdcheck <path.pmd>` validates a raw image without launching it.
- `run <path.pmd|path.elf>` validates, loads, and starts a raw image in Ring 3.

Both commands read through VFS and are therefore subject to its current
small-file limit. `build/fat16.img` includes `HELLO.PMD`; the boot volume is
mounted at `/Volumes/Disk0`.

## Freestanding SDK

`apps/sdk/proos.h` defines the current `main(void)` entry convention and
wrappers for output, TTY input, file access, package operations, sleep, and
exit. `apps/start.S` calls `pmd_start` from `apps/runtime.c`; it calls `main`,
passes its return value to `pmd_exit`, then halts if that call returns. No
hosted libc or C++ runtime is linked. The syscall envelope is an internal,
versionless ABI and should not yet be treated as a stable third-party
interface.

With an `i686-elf` GCC/binutils toolchain, build the sample with:

```sh
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/hello.c -o build/hello.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -c apps/start.S -o build/hello_start.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/runtime.c -o build/hello_runtime.o
i686-elf-ld -m elf_i386 -static -T apps/linker.ld -o build/hello.pmd build/hello_start.o build/hello_runtime.o build/hello.o
```

The linker places the image at `0x40000000`, matching the current user mapping.
The sample is a raw executable image, not a `.PMD` directory bundle. It is
built into the boot FAT image as the entry file in the `HELLO.PMD` sample
bundle.

## Making a raw application

Create a C file that includes `sdk/proos.h` and defines `int main(void)`.
Use the SDK instead of hosted-library functions; for example:

```c
#include "sdk/proos.h"

int main(void)
{
    static const char message[] = "Hello from my proOS app!\n";
    return pmd_write(message, sizeof(message) - 1u) < 0 ? 1 : 0;
}
```

Build it with the same startup, runtime, linker script, and `i686-elf`
toolchain used by the sample:

```sh
mkdir -p build
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/start.S -o build/myapp_start.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/runtime.c -o build/myapp_runtime.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/myapp.c -o build/myapp.o
i686-elf-ld -m elf_i386 -static -T apps/linker.ld -o build/myapp.pmd build/myapp_start.o build/myapp_runtime.o build/myapp.o
```

The `.pmd` suffix on this output is only a filename convention: the file is a
raw static ELF32/i386 executable. Keep it below 8192 bytes and make it
available at a VFS path before using the in-system commands:

```text
pmdcheck /path/in/vfs/myapp.pmd
run /path/in/vfs/myapp.pmd
```

`run` also accepts `.elf`. The stock image's `HELLO.PMD` bundle contains the
sample ELF at `/Volumes/Disk0/HELLO.PMD/BIN/HELLO.ELF`, which can be run
directly. The shell cannot read a developer host path; custom images must be
staged on a mounted VFS volume. To install an app as a managed package, wrap
the raw executable in a `.PMD` directory bundle as described in
[native-packages.md](./native-packages.md).

## Package bundles

The shell package manager accepts local `.PMD` directory bundles containing a
`MANIFEST.INI`, an ELF entry image, and optional assets. It installs versioned
copies under `/Volumes/Disk0/Apps` by default and validates the entry image.
It can target another already-mounted VFS volume. Packages remain separate
from raw `.pmd`/`.elf` images; see
[native-packages.md](native-packages.md) for the bundle format and current
limitations. An optional mounted volume can be selected for package
installation, but physical partitions not mounted into VFS are unavailable.
