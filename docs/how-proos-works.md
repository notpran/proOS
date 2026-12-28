# How proOS works, in plain words

No jargon-first explanations here: each section says what the thing does,
then names the code that does it.

## 1. Opening a file: what a "file descriptor" means here

When any code opens a file, the kernel (VFS, `kernel/vfs.c`) does this:

1. Finds which mounted filesystem owns the path. `/Users/...` goes to the
   RAM filesystem mounted at `/Users`, `/Volumes/Disk0/...` goes to the
   FAT16 driver, `/Temp/...` to another RAM volume, and so on.
2. Takes the first free slot in a small table of **32 slots**
   (`VFS_MAX_OPEN_FILES`) and writes down two things in it: which mount
   owns the file, and the path *inside* that mount (for example the full
   path `/Volumes/Disk0/README.MD` becomes mount `Disk0` + `README.MD`).
3. Hands back the slot number. **That number is the file descriptor**
   (fd). It is just an index into the table — the file's *contents* are
   not copied anywhere yet.

Each open slot is this struct (`kernel/vfs.c`):

```c
struct vfs_handle {
    int used;                          /* slot taken? */
    struct vfs_mount *mount;           /* which filesystem owns it */
    char relative[VFS_MAX_PATH];       /* path inside that filesystem */
};
```

Reading and writing then use the fd, not the path:

- `vfs_read(fd, buffer, size)` looks up the slot, finds the mount's `read`
  function, and calls it with the stored relative path. The filesystem
  driver (FAT16 or RAMFS) does the actual disk/RAM work.
- `vfs_write(fd, ...)` is the same with the mount's `write` function.
- `vfs_close(fd)` just marks the slot free. There is no buffered data to
  flush — writes go straight to the filesystem — so after the 32nd open
  file, `vfs_open` fails until something closes one.

Two shortcuts wrap open+read/write+close into one call, and most of the
system uses these instead of raw fds:

- `vfs_read_path(path, buffer, size)` — read a whole file.
- `vfs_write_file(path, data, length)` — replace a whole file.
- `vfs_list(path, buffer, size)` — list a folder, one entry per line;
  folders end with `/` (for example `FILES.PMD/`).

**Important limit:** proOS files are read whole into memory, so one file
can be at most **8191 bytes** (`VFS_INLINE_CAP`). There is no file
position/seek: every read reads from byte 0. That is why the editor says
"That file is bigger than 8191 bytes" instead of opening big files.

### What apps (`.PMD` programs) may do

Apps in Ring 3 cannot call VFS directly; they use syscalls
(`kernel/syscall.c`, numbers in `apps/sdk/proos.h`):

| Syscall | What it does | Paths allowed |
|---|---|---|
| `pmd_file_read` (25) | read a whole file (max 8191 bytes; `-2` if too big) | any path starting with `/`, no `..` |
| `pmd_file_write` (26) | replace a whole file | `/Users/`, `/Temp/`, `/Volumes/` only |
| `pmd_file_list` (30) | list a folder | any path starting with `/`, no `..` |
| `pmd_file_mkdir` (31) | make a folder | same as write |

These numbers must also be in the Ring-3 allowlist in
`syscall_invoke` (`kernel/syscall.c`); listing/mkdir were missing there,
so every PMD app folder listing returned -1 and the file manager showed
empty folders everywhere, even though kernel `ls` worked.

So the file manager (`apps/files.c`) *reads* anywhere — that is how it
shows Disk0 — but can only *create folders* under `/Users/`, `/Temp/` and
`/Volumes/`.

### I/O operations, i.e. how bytes move

- **Disk read:** FAT16 driver (`kernel/fatfs.c`) follows the file's
  cluster chain in the FAT and copies cluster by cluster into your buffer.
- **Disk write:** the FAT16 image is memory-backed at boot (see §4), and
  the driver writes by updating that image plus the directory entry;
  persistent writes go through the block device to the same sectors.
- **RAM files:** RAMFS (`kernel/ramfs.c`) keeps file contents in heap
  blocks; read/write is a memory copy (with CRLF normalized by callers
  that want text).
- **Console I/O:** apps write with `pmd_write` into the GUI terminal
  window; keyboard input arrives as key events read with
  `pmd_tty_read_wait`. The GUI editor instead draws straight into its
  window surface and the compositor presents it.

## 2. FAT16 and the 8.3 naming rule

FAT16 is an old Microsoft disk format. proOS's boot disk (Disk0) is one.

An **8.3 file name** is at most 8 characters, a dot, then at most 3
characters: `README.MD`, `FILES.PMD`, `WIKI.TXT`. On disk the name is
stored in a fixed 32-byte directory entry: 11 bytes for the name
(`README  MD ` — space-padded, upper-case), 1 attribute byte (bit 0x10 =
"this is a folder"), timestamps, the first cluster number, and the size.
Long file names (the LFN entries Windows creates) exist on real FAT
disks, but proOS **skips them**: it only understands the plain 8.3 entry,
and formats names back as `NAME.EXT`.

How a file is stored: the disk is divided into **clusters** (groups of
sectors). A file's bytes live in a chain of clusters linked by the **FAT**
(File Allocation Table) — essentially an array where each entry says
"next cluster is N" or "end of file". FAT16 entries are 16 bits, so
cluster numbers fit in 65535 and a FAT16 volume holds at most
65525 clusters. The **root directory** of FAT16 sits in a fixed area
right after the FATs; subfolders are themselves files whose contents are
more directory entries, stored in clusters like any file. proOS lists
folders by walking those entries and appends `/` to folder names, which
is the one format every proOS program (file manager, editor tree,
`pkg`) parses.

proOS specifics: the boot image is built on the host by
`tools/fat16_image` (`build/fat16.img`, 512 sectors = 256 KiB) with the
bundled `.PMD` apps and a sample page in it, laid out as
`NAME.EXT` files and `APP.PMD/` folders containing `MANIFEST.INI` and
`BIN/APP.ELF`.

## 3. Fitting in 16 MiB of RAM

proOS is built for a machine with **16 MiB** of RAM (both QEMU launch
targets and the smoke test now pass `-m 16`). Where it goes
(`kernel/link.ld`, `kernel/memory.c`, `boot/stage2.asm`):

| Area | Addresses | Size | What |
|---|---|---|---|
| BIOS + low memory | `0x0–0x100000` | 1 MiB | boot code at `0x7C00`, stage 2 at `0x7E00`, buffers |
| Kernel image | `0x100000` … ~`0x240000` | ~1.4 MiB | code, data, BSS (zeroed by crt0) |
| FAT16 image copy | `0x280000` | 256 KiB | the boot disk, loaded by stage 2 |
| Early PM stack | top `0x2C0000` | small | stack until processes start |
| **Heap** | `0x300000–0x1000000` | **13 MiB** | everything allocated with `kalloc` |

Rules that keep it inside 16 MiB:

- **The heap is sized to the RAM that exists.** It used to claim 16 MiB
  starting at 3 MiB, i.e. up to 19 MiB — past the end of physical RAM.
  It is now 13 MiB (`HEAP_SIZE_BYTES 0x00D00000`), so the last heap byte
  is the last RAM byte. The allocator (`kernel/memory.c`) is a bump
  allocator with a free list: freed blocks go back on the list and
  neighbours merge, so short-lived allocations (file reads, BMP icon
  decode) do not leak.
- **Big fixed buffers are static, not per-call.** Anything over a few
  hundred bytes lives in file-scope `static` arrays (BSS, counted above),
  because process stacks are only 4 KiB. The GUI thread also avoids
  large stack arrays for the same reason (see the comment in
  `dock_scan_apps`).
- **One copy of big things.** The framebuffer backbuffer at 1920×1080 is
  ~8 MiB on its own — half the machine. Virtio-GPU attaches that same
  backbuffer to the device instead of allocating a second scanout copy,
  and PMD app images are read into one `kalloc`ed buffer, validated,
  copied into the new process, then freed.
- **Files are capped at 8191 bytes** (see §1), so a stray huge file can
  never eat the heap through the read path.
- **Nothing caches the whole disk.** FAT16 reads go cluster-by-cluster
  from the memory image; listings stream into a caller buffer.

To use more than 16 MiB someday: teach stage 2 to ask the BIOS for the
memory map (INT 15h E820), pass the real size in the boot-info block at
`0xFE00`, and size the heap from that instead of the constant.

## 4. The bootloader (two stages, in `boot/`)

Disk layout of `build/proos.img`: sector 1 = MBR (stage 1), sectors
2–7 = stage 2 (6 sectors), then the kernel (896 sectors), then the
FAT16 image (512 sectors at sector 903).

**Stage 1 — MBR, 512 bytes at `0x7C00`** (`boot/mbr.asm`). Sets up
segments and a stack, saves the boot drive the BIOS passed in `DL`, then
loads stage 2 from sectors 2–7 to `0x7E00`. It tries the INT 13h
extensions (LBA packet, AH=42h) first and falls back to classic CHS
reads (AH=02h) if the BIOS lacks them. On failure it prints
`Disk read error` and halts. Success = jump to `0x7E00`.

**Stage 2 — loader** (`boot/stage2.asm`). Runs still in 16-bit real mode:

1. Loads the kernel sectors to a temporary buffer at `0x10000` and the
   FAT16 image to `0x90000` (same INT 13h read helper).
2. Picks a video mode: tries VBE modes for a framebuffer, falls back to
   text mode 3.
3. Enables the A20 line (so addresses above 1 MiB work), builds a flat
   32-bit GDT, and switches to protected mode.
4. In 32-bit code: copies the kernel from `0x10000` to its final home
   `0x100000`, copies the FAT16 image to `0x280000`, writes a boot-info
   block (magic `PROS`, boot drive, FAT pointer/size/sector) at
   `0xFE00`, sets the early stack top at `0x2C0000`, and jumps to the
   kernel entry `_start`.

From there `kernel/crt0` zeroes BSS and calls `kmain`
(`kernel/kmain.c`).

## 5. Init: how services start (the runit-like part)

proOS has no runit, but it has the same idea in miniature: a **service
manager** (`kernel/service.c`). Each service is just a process with a
well-known name and default IPC rights. Boot order in `kmain`:

1. Hardware and core subsystems: video, paging (identity-mapped), VFS,
   FAT16 mount at `/Volumes/Disk0`, IDT/PIC/PIT (250 Hz), IPC, device
   manager, network stack, volume manager, security, processes, sync,
   syscalls, modules, keyboard.
2. `service_register(...)` for the five built-in services, then
   `service_bootstrap()` starts every registered one with
   `process_create`:

   | Service | Entry point | Job |
   |---|---|---|
   | `fsd` | `user_fsd` (`kernel/user/fsd.c`) | filesystem service |
   | `netd` | `user_netd` (`kernel/user/netd.c`) | network service |
   | `inputd` | `user_inputd` (`kernel/user/inputd.c`) | input events |
   | `logd` | `user_logd` (`kernel/user/logger.c`) | log sink |
   | `gui` | `user_gui` (`kernel/user/gui.c`) | desktop/compositor loop |

3. `user_init` (`kernel/user/init.c`) is the first user process: it
   connects to `logd`, creates an `echo` IPC channel, spawns the echo
   service on it, sends one "Hello" message, waits for the reply, and
   exits. It is a smoke test of spawn + IPC, not a supervisor — if a
   service dies, nothing restarts it (that is the main difference from
   runit, and the first thing to add if services grow).
4. The kernel shell thread starts last; pressing Esc drops to the CLI
   recovery shell (`cli_request_recovery`).

Apps installed with `pkg install` are separate: they live under
`/Volumes/Disk0/Apps/<APP>/VERSIONS/<ver>/...`, are enumerated by
`pmd_package_enumerate`, and get dock tiles from that list (the four
built-ins launch their installed copies from their own tile, so they
never appear twice).

## 6. The desktop and its dock

The dock (`gui/shell.c`) is now a plain app launcher with no empty
slots: **Files, Browser, Terminal, Editor** — then one tile per
installed `.PMD` app that is not already one of those four. Tiles are
36 px slots with a 4 px gap around a 28 px icon, in a 44 px panel sized
to exactly fit the tiles present. The help wiki used to be a fifth
built-in tile; it moved to the top-left menu ("Wiki (help)") next to
About, Log Out, Reboot and Shut Down.
