# Native application images (.pmd)

## Current target and limitations

The kernel and boot path are 32-bit i386 protected mode. The kernel linker script
emits `elf32-i386`; the existing `.kmd` module loader handles relocatable
`ET_REL` modules, not applications. The process scheduler's `THREAD_KIND_USER`
label does not mean CPU user mode: those threads currently share the kernel
address space and execute at Ring 0. Paging, per-process address spaces, user
GDT descriptors, a TSS/kernel stack transition, and safe user-fault teardown
are not implemented. Consequently proOS must not execute a `.pmd` image yet.
The existing GUI and window ownership cleanup do not constitute an application
GUI or isolation interface.

## Supported validation subset

`.pmd` is a filename convention for a static ELF32/i386 `ET_EXEC` image. The
kernel's `pmd_validate_elf32` checks ELF identity, class, byte order, machine,
header and program-header sizes, load-segment bounds, address range, alignment,
permissions, overlapping segments, and that the entry point lies in an
executable segment. Dynamic/interpreter images, writable-and-executable
segments, addresses outside the provisional user range, and malformed images
are rejected. This validation is not a loader and does not allocate or map
segments. `pmdcheck <path.pmd>` reads an image through VFS (up to 8191 bytes)
and reports validation status only; it never transfers control to the image.
The FAT16 image generator places `HELLO.PMD` immediately after `README.TXT`,
before optional font/module files, so it remains within the bootloader's
currently loaded FAT16 prefix. It uses `build/hello.pmd` when that artifact is
available, otherwise it generates a tiny ELF32 syscall demonstration image.
That fallback is a disk fixture, not the C sample's compiled output.

`run <path.pmd>` currently validates the file and then refuses execution. This
is intentional: jumping to it would execute untrusted code in Ring 0, without
an isolated address space or safe fault/exit handling. The boot FAT volume is
mounted at `/Volumes/Disk0`; use `pmdcheck /Volumes/Disk0/HELLO.PMD` to exercise
the supported validation path. `run /Volumes/Disk0/HELLO.PMD` reports that
execution is unavailable.

The provisional application address range starts at `0x00400000` and ends
before `CONFIG_USER_SPACE_LIMIT`. It is a validation convention only, not a
mapped or protected address space.

## Freestanding SDK foundation

`apps/sdk/proos.h` defines the current `main(void)` entry convention and wrappers
for the existing `SYS_WRITE` and `SYS_EXIT` syscall numbers. `apps/start.S`
calls `pmd_start` from `apps/runtime.c`; it calls `main`, passes its return
value to `pmd_exit`, then halts if the call returns. No hosted libc or C++
runtime is linked. The syscall envelope mirrors the current kernel ABI; it must
be versioned before being treated as a stable third-party ABI. File, allocator,
window, and GUI-event syscalls are not implemented for native applications.

With an `i686-elf` GCC/binutils toolchain, the sample can be built without a
hosted runtime:

```sh
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/hello.c -o build/hello.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -c apps/start.S -o build/hello_start.o
i686-elf-gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -Iapps -c apps/runtime.c -o build/hello_runtime.o
i686-elf-ld -m elf_i386 -static -T apps/linker.ld -o build/hello.pmd build/hello_start.o build/hello_runtime.o build/hello.o
```

The produced image is a build artifact, not proof of execution. A genuine
runtime milestone still requires page tables and physical-frame ownership,
per-process address spaces, ring transitions and TSS setup, a syscall stack and
user-pointer copying, user exception termination, and end-to-end QEMU tests.
The existing windowed terminal and compositor must remain kernel-owned; GUI
services should be introduced through validated syscall or IPC interfaces
after isolation exists.
