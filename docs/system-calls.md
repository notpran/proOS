# proOS system calls

## ABI

Native applications use the 32-bit `int $0x80` entry point. Register `EAX`
contains the user address of a writable `pmd_syscall_envelope`:

```c
struct pmd_syscall_envelope {
    uint32_t number;
    uint32_t argc;
    uint32_t args[4];
    int32_t result;
    uint32_t status;
};
```

The structure is 32 bytes. `argc` must not exceed four; each syscall also has
its own required argument count. Pointer arguments are 32-bit user addresses.
The kernel validates the envelope and referenced buffers against the calling
process's mapped user pages, then copies data through kernel buffers where
needed.

On return, the kernel writes the signed result to `result`, writes `1` to
`status` when the result is negative (otherwise `0`), and also returns the
result in `EAX`. The SDK wrappers in `apps/sdk/proos.h` build this envelope;
applications should normally use those wrappers rather than issuing
interrupts themselves.

This is a small, internal, versionless ABI. Calls not listed as available to
native applications below are rejected for Ring 3 apps, even if registered
for kernel/service code.

## Native-application calls

| Number | Call | Arguments / behavior |
| ---: | --- | --- |
| 0 | `SYS_WRITE` | `buffer`, `length`. Writes bytes to the app's terminal and returns the byte count. Native calls are limited to 4096 bytes. SDK: `pmd_write`. |
| 1 | `SYS_YIELD` | No arguments. Yields the current process; returns `0`. Use `pmd_syscall(1, 0, 0, 0)`; the SDK does not currently define a named yield wrapper. |
| 5 | `SYS_EXIT` | `status`. Terminates the app; the SDK runtime normally calls this with `main()`'s return value. SDK: `pmd_exit`. |
| 11 | `SYS_SLEEP` | `ticks`. Sleeps for the requested scheduler ticks and returns `0`. Ticks are not milliseconds. SDK: `pmd_syscall(PMD_SYS_SLEEP, 1, ticks, 0)`. |
| 23 | `SYS_PMD_TTY_READ` | Writable pointer to `struct pmd_key_event { uint32_t code, ch; }`. Returns `1` and fills the event, `0` if no key is pending, or a negative error. SDK: `pmd_tty_read` and `pmd_tty_read_wait`. |
| 24 | `SYS_PMD_TTY_CLEAR` | No arguments. Clears the app terminal and returns `0` on success. SDK: `pmd_tty_clear`. |
| 25 | `SYS_PMD_FILE_READ` | `path`, writable `buffer`, `capacity`. Returns bytes read; `-1` for invalid input/path or read failure, `-2` if the file does not fit. Capacity must be 1–8191 bytes. The buffer is not NUL-terminated. SDK: `pmd_file_read`. |
| 26 | `SYS_PMD_FILE_WRITE` | `path`, `buffer`, `length`. Writes/replaces a file and returns bytes written; negative means failure. Length is 0–8191 bytes. SDK: `pmd_file_write`. |
| 27 | `SYS_PMD_PACKAGE_LIST` | Optional absolute VFS volume path; omit it to use the default package volume. Prints the list to the app terminal and returns the package-manager status. SDK: `pmd_package_list`. |
| 28 | `SYS_PMD_PACKAGE_INSTALL` | Absolute VFS path to a local `.PMD` bundle; optional second argument is an absolute install-volume mount path. Returns the package-manager status. SDK: `pmd_package_install` uses the default volume. |
| 29 | `SYS_PMD_PACKAGE_UPDATE` | Absolute VFS path to a bundle or repository; optional second argument is an absolute install-volume mount path. Returns the package-manager status. SDK: `pmd_package_update` uses the default volume. |
| 36 | `SYS_PMD_NET_HTTP` | `url`, writable `buffer`, `capacity`, optional writable `status`. Runs an HTTP/1.0 GET through the kernel TCP/HTTP stack (DHCP runs on first use). Returns body length, or `PMD_NET_ERR_*` (`-1` args, `-2` no NIC, `-3` HTTPS, `-4` DNS, `-5` connect, `-6` I/O, `-7` memory/size, `-8` busy, `-9` redirect to HTTPS). Follows up to two HTTP redirects. SDK: `pmd_net_http`. |
| 37 | `SYS_PMD_NET_INFO` | Writable `buffer`, `capacity` (16–4096). Writes a text report with interface name, MAC, link state, IPv4/netmask/gateway/DNS, and DHCP state. SDK: `pmd_net_info`. |

The SDK's key codes are in `apps/sdk/proos.h`: arrows, Page Up/Down, Home,
End, Delete, F1, F2, F10, and Escape have `PMD_KEY_*` constants. Printable
characters and common controls such as Enter and Backspace are returned in
`ch`; special keys are reported in `code`.

Native file syscalls accept only absolute paths under `/Users/` or `/Temp/`.
They reject `.` and `..` path components. The path must fit in the VFS path
limit, and the file data limit is 8191 bytes. Package syscalls take absolute
paths inside the VFS; they do not accept host filesystem paths or download
from a network repository.

## Other registered calls

The following calls are for kernel/service processes, not native Ring 3 apps.
Most return a process, channel, service, mutex, semaphore, or operation result;
a negative return indicates failure.

| Number | Kernel call | Arguments / purpose |
| ---: | --- | --- |
| 2 | `SYS_SPAWN` | Entry-point address, stack size; creates a process. |
| 3 | `SYS_SEND` | Legacy channel ID, `struct ipc_message *`, flags. |
| 4 | `SYS_RECV` | Legacy channel ID, in/out `struct ipc_message *`, flags. |
| 6 | `SYS_CHAN_CREATE` | Name pointer, name length, optional flags. |
| 7 | `SYS_CHAN_JOIN` | Channel ID. |
| 8 | `SYS_CHAN_LEAVE` | Channel ID. |
| 9 | `SYS_CHAN_PEEK` | Channel ID; checks for a queued message. |
| 10 | `SYS_GET_SERVICE_CHANNEL` | Service-channel enum (`0` device manager, `1` module loader, `2` logger, `3` scheduler); returns the channel ID. |
| 12 | `SYS_IPC_SEND` | Target PID, data pointer, byte length (at most 256 bytes). |
| 13 | `SYS_IPC_RECV` | Source PID (or `IPC_ANY_PROCESS`), writable buffer, maximum length, optional flags. `IPC_RECV_NONBLOCK` is `1`. |
| 14 | `SYS_IPC_SHARE` | Target PID, address, number of pages to share. |
| 15 | `SYS_SERVICE_CONNECT` | System-service ID and requested rights; grants capabilities and returns the service PID. IDs are FSD `0`, NETD `1`, INPUTD `2`, LOGD `3`, GUI `4`. |
| 16 | `SYS_SCHED_SET` | PID, policy (`SCHED_POLICY_FAIR` = `0` or `SCHED_POLICY_DEADLINE` = `1`), weight, deadline tick. |
| 17 | `SYS_MUTEX_CREATE` | No arguments; creates a mutex. |
| 18 | `SYS_MUTEX_LOCK` | Mutex ID. |
| 19 | `SYS_MUTEX_UNLOCK` | Mutex ID. |
| 20 | `SYS_SEM_CREATE` | Initial semaphore count. |
| 21 | `SYS_SEM_WAIT` | Semaphore ID. |
| 22 | `SYS_SEM_POST` | Semaphore ID. |

For raw IPC, `IPC_ANY_PROCESS` is PID `-1`; the `SYS_IPC_RECV` nonblocking
flag is `IPC_RECV_NONBLOCK` (`1`). Service capability rights are bit flags:
send `1`, receive `2`, and shared-memory access `4`.

Syscall numbers 30 and 31 are currently unassigned. Numbers 32–63 are
registration slots for kernel modules; they are not a stable application API.

## Implementation references

- ABI numbers, envelope, and app wrappers: `apps/sdk/proos.h`
- Kernel syscall numbers and envelope: `kernel/syscall.h`
- Dispatch, argument checks, native-app allowlist, and handlers: `kernel/syscall.c`
- Native image validation and Ring 3 limits: [native-applications.md](./native-applications.md)
