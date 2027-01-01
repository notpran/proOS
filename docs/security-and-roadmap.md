# Security, accounts, SSH and performance notes

This document records what is implemented, what is not, and what each larger
request would require. It avoids claiming features that do not exist.

## Accounts and permissions (already present)

- `security.c` holds users and reference-counted sessions.
- Built-in users: `kernel` (UID `0xFFFFFFFE`) and root (UID 0), both with
  `SECURITY_PERMISSION_ALL`.
- Process sessions carry `uid`, `gid` and a permission mask. `login` creates and
  binds a session; `logout` returns to the root session.
- `whoami` and `users` expose session and account state.

## Gaps and risks

- `login <username>` currently has no password check. Anyone at the shell can
  create a session for any registered user. This is the largest account gap.
- There is no `useradd` / `passwd` command, so only the built-in accounts exist.
- File permissions and ownership are not stored by RAMFS or FAT16, and VFS does
  not check read/write rights per path. Session permissions are tracked but are
  not enforced on filesystem calls.
- The 32-bit paging setup has no NX bit. Ring 3 pages are isolated, but a
  compromised kernel driver or DMA device is outside that boundary.

## Encryption and authentication design notes

- `kernel/sha256.c` now provides SHA-256 for package integrity. The same file
  compiles for host tools, so `pmdtool` and the kernel produce identical digests.
- Next step for passwords: store a per-user random salt and
  `SHA-256(salt || password)`, never the plaintext, and require the password in
  `login`. A slow KDF (e.g. PBKDF2-HMAC-SHA256 iterations) is better than a
  single SHA-256 for passwords.
- Package security: SHA-256 in `MANIFEST.INI` detects accidental or naive
  modification. It is not a signature because the digest lives in the same
  editable bundle. A real signature needs an Ed25519 or RSA key pair, a trusted
  public key in the kernel, and a signature file outside the mutable bundle.
- File isolation: add owner UID/GID and mode bits to RAMFS entries (FAT16 has
  attribute bits only), then check `process_current()` session rights inside
  `vfs_open`, `vfs_read_path`, `vfs_write_file`, `vfs_remove` and `vfs_list`.
  Root/session permissions can bypass checks; other sessions get owner/group/
  other bits.

## SSH

SSH is not implemented. The networking stack has Ethernet, ARP, IPv4 and ICMP
with raw frame sockets; TCP and UDP are absent, and there is no crypto library.
SSH needs: a TCP implementation, the SSH transport/key exchange (e.g. curve25519
or ECDH), host keys, user authentication, the connection protocol and an
interactive shell channel. A later step would be a small SSH server in a user
service once TCP exists, or a serial/TCP console bridge first.

## Multi-core and multi-threading

- Multi-threading works: the scheduler runs kernel threads and processes with
  preemption and sleep primitives. `bench threads` demonstrates several threads
  on one core.
- Multi-core does not: there is no APIC, ACPI/MADT parsing, SIPI startup or
  per-CPU scheduler state. The kernel starts the bootstrap processor only.
  Booting on multi-core hardware works, but extra cores stay halted.

## Performance and C++

- `bench` provides a baseline for CPU, RAM, disk, network and thread tests. The
  kernel Makefile builds without optimization; adding `-O2` safely would be the
  first real speed step, followed by profiling hot paths (rendering, VFS path
  resolution, scheduler selection).
- A 10x target across the whole OS is not something that can be promised without
  measuring each path and changing algorithms/drivers. Use `bench` before and
  after each change to compare the same machine and QEMU settings.
- C++ is already used for the framebuffer renderer (`gui/graphics.cpp`) behind a
  C API. Porting more files to C++ does not by itself give 10x; C++ helps with
  structure and type safety. Hot loops can be improved with better algorithms,
  `-O2`, and avoiding per-pixel virtual calls. The C ABI boundaries in this
  kernel stay plain C so files can be moved one at a time.
