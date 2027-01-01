#include "syscall.h"
#include "interrupts.h"
#include "proc.h"
#include "vga.h"
#include "spinlock.h"
#include "ipc.h"
#include "service.h"
#include "sync.h"
#include "paging.h"
#include "memory.h"
#include "vfs.h"
#include "pmd_package.h"
#include "net.h"
#include "http.h"
#include "string.h"
#include "../gui/terminal.h"

#include "config.h"

#include <stddef.h>
#include <stdint.h>

struct syscall_entry
{
    syscall_handler_t handler;
    const char *name;
};

static struct syscall_entry syscall_table[SYSCALL_TABLE_SIZE];
static spinlock_t syscall_lock;

static void copy_to_user(char *dst, const char *src, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        dst[i] = src[i];
}

static void copy_from_user(char *dst, const char *src, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        dst[i] = src[i];
}

int syscall_validate_user_pointer(const void *ptr)
{
    uintptr_t addr = (uintptr_t)ptr;
    if (addr == 0)
        return 0;
    struct process *proc = process_current();
    if (proc && proc->native_user_mode)
        return paging_user_range_accessible(&proc->address_space,
                                            (uint32_t)addr, 1, 0);
    if (addr >= CONFIG_USER_SPACE_LIMIT)
        return 0;
    return 1;
}

int syscall_validate_user_buffer(const void *ptr, size_t length)
{
    if (length == 0)
        return 1;
    uintptr_t addr = (uintptr_t)ptr;
    if (addr == 0 || addr + length < addr)
        return 0;
    struct process *proc = process_current();
    if (proc && proc->native_user_mode)
    {
        if (addr > UINT32_MAX)
            return 0;
        return paging_user_range_accessible(&proc->address_space,
                                            (uint32_t)addr,
                                            (uint32_t)length, 0);
    }
    if (addr + length > CONFIG_USER_SPACE_LIMIT)
        return 0;
    return 1;
}

int syscall_validate_user_buffer_write(const void *ptr, size_t length)
{
    if (length == 0)
        return 1;
    uintptr_t addr = (uintptr_t)ptr;
    if (addr == 0 || addr + length < addr)
        return 0;
    struct process *proc = process_current();
    if (proc && proc->native_user_mode)
    {
        if (addr > UINT32_MAX)
            return 0;
        return paging_user_range_accessible(&proc->address_space,
                                            (uint32_t)addr,
                                            (uint32_t)length, 1);
    }
    return addr + length <= CONFIG_USER_SPACE_LIMIT;
}

static int32_t sys_write_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 2)
        return -1;

    const char *buf = (const char *)msg->args[0];
    size_t len = (size_t)msg->args[1];
    if (len == 0)
        return 0;
    struct process *proc = process_current();
    if (proc && proc->native_user_mode && len > 4096u)
        return -1;
    if (!syscall_validate_user_buffer(buf, len))
        return -1;

    if (proc && proc->native_user_mode)
    {
        char scratch[128];
        size_t offset = 0;
        while (offset < len)
        {
            size_t chunk = len - offset;
            if (chunk > sizeof(scratch))
                chunk = sizeof(scratch);
            copy_from_user(scratch, buf + offset, chunk);
            terminal_write(scratch, chunk);
            offset += chunk;
        }
        return (int32_t)len;
    }

    for (size_t i = 0; i < len; ++i)
    {
        char ch;
        copy_from_user(&ch, buf + i, 1);
        vga_write_char(ch);
    }

    return (int32_t)len;
}

static int copy_user_string(char *destination, size_t capacity,
                            const char *user_string)
{
    uintptr_t source = (uintptr_t)user_string;
    if (!destination || capacity == 0 || !user_string)
        return -1;
    for (size_t i = 0; i < capacity; ++i)
    {
        if (source > UINTPTR_MAX - i)
            return -1;
        const char *byte = (const char *)(source + i);
        if (!syscall_validate_user_buffer(byte, 1))
            return -1;
        copy_from_user(&destination[i], byte, 1);
        if (destination[i] == '\0')
            return 0;
    }
    return -1;
}

static int pmd_user_path_valid(const char *path)
{
    /* Writable roots for apps. /Volumes/ was missing, so apps could read a
     * .md file on Disk0 but never save edits to it. */
    static const char *const roots[] = { "/Users/", "/Temp/", "/Volumes/" };
    int allowed = 0;
    for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i)
    {
        size_t length = 0;
        while (roots[i][length])
            ++length;
        size_t j = 0;
        while (j < length && path[j] == roots[i][j])
            ++j;
        if (j == length)
        {
            allowed = 1;
            break;
        }
    }
    if (!allowed)
        return 0;

    const char *segment = path;
    for (const char *cursor = path; ; ++cursor)
    {
        if (*cursor == '/' || *cursor == '\0')
        {
            size_t length = (size_t)(cursor - segment);
            if ((length == 1 && segment[0] == '.') ||
                (length == 2 && segment[0] == '.' && segment[1] == '.'))
                return 0;
            if (*cursor == '\0')
                break;
            segment = cursor + 1;
        }
    }
    return 1;
}

static int pmd_copy_path(char path[VFS_MAX_PATH], uint32_t user_address)
{
    if (copy_user_string(path, VFS_MAX_PATH,
                         (const char *)(uintptr_t)user_address) < 0 ||
        !pmd_user_path_valid(path))
        return -1;
    return 0;
}

static int32_t sys_pmd_tty_read_handler(struct syscall_envelope *msg)
{
    struct process *proc = process_current();
    if (!proc || !proc->native_user_mode || msg->argc < 1)
        return -1;
    struct terminal_key_event *user_event =
        (struct terminal_key_event *)(uintptr_t)msg->args[0];
    if (!syscall_validate_user_buffer_write(user_event, sizeof(*user_event)))
        return -1;
    struct terminal_key_event event;
    int result = terminal_input_read(proc->pid, &event);
    if (result <= 0)
        return result;
    copy_to_user((char *)user_event, (const char *)&event, sizeof(event));
    return 1;
}

static int32_t sys_pmd_tty_clear_handler(struct syscall_envelope *msg)
{
    (void)msg;
    struct process *proc = process_current();
    if (!proc || !proc->native_user_mode)
        return -1;
    terminal_clear();
    return 0;
}

static int pmd_read_path_valid(const char *path)
{
    if (!path || path[0] != '/')
        return 0;
    const char *segment = path;
    for (const char *cursor = path; ; ++cursor)
    {
        if (*cursor == '/' || *cursor == '\0')
        {
            size_t len = (size_t)(cursor - segment);
            if ((len == 1u && segment[0] == '.') ||
                (len == 2u && segment[0] == '.' && segment[1] == '.'))
                return 0;
            if (*cursor == '\0')
                return 1;
            segment = cursor + 1;
        }
    }
}

static int pmd_copy_read_path(char path[VFS_MAX_PATH], uint32_t user_address)
{
    if (copy_user_string(path, VFS_MAX_PATH,
                         (const char *)(uintptr_t)user_address) < 0 ||
        !pmd_read_path_valid(path))
        return -1;
    return 0;
}

static int32_t sys_pmd_file_read_handler(struct syscall_envelope *msg)
{
    char path[VFS_MAX_PATH];
    if (msg->argc < 3 || msg->args[2] == 0 ||
        msg->args[2] >= VFS_INLINE_CAP ||
        pmd_copy_read_path(path, msg->args[0]) < 0)
        return -1;
    void *user_buffer = (void *)(uintptr_t)msg->args[1];
    size_t capacity = (size_t)msg->args[2];
    if (!syscall_validate_user_buffer_write(user_buffer, capacity))
        return -1;

    char *scratch = (char *)kalloc(capacity + 1u);
    if (!scratch)
        return -1;
    int length = vfs_read_path(path, scratch, capacity + 1u);
    if (length < 0)
    {
        kfree(scratch);
        return -1;
    }
    if ((size_t)length > capacity)
    {
        kfree(scratch);
        return -2;
    }
    copy_to_user((char *)user_buffer, scratch, (size_t)length);
    kfree(scratch);
    return length;
}

static int32_t sys_pmd_file_write_handler(struct syscall_envelope *msg)
{
    char path[VFS_MAX_PATH];
    if (msg->argc < 3 || msg->args[2] >= VFS_INLINE_CAP ||
        pmd_copy_path(path, msg->args[0]) < 0)
        return -1;
    const void *user_buffer = (const void *)(uintptr_t)msg->args[1];
    size_t length = (size_t)msg->args[2];
    if (length > 0 && !syscall_validate_user_buffer(user_buffer, length))
        return -1;

    char *scratch = (char *)kalloc(length ? length : 1u);
    if (!scratch)
        return -1;
    if (length > 0)
        copy_from_user(scratch, (const char *)user_buffer, length);
    int result = vfs_write_file(path, scratch, length);
    kfree(scratch);
    return result < 0 ? -1 : (int32_t)length;
}

static int32_t sys_pmd_file_list_handler(struct syscall_envelope *msg)
{
    char path[VFS_MAX_PATH];
    if (msg->argc < 3 || msg->args[2] == 0 ||
        msg->args[2] >= VFS_INLINE_CAP ||
        pmd_copy_read_path(path, msg->args[0]) < 0)
        return -1;
    void *user_buffer = (void *)(uintptr_t)msg->args[1];
    size_t capacity = (size_t)msg->args[2];
    if (!syscall_validate_user_buffer_write(user_buffer, capacity))
        return -1;

    char *scratch = (char *)kalloc(capacity);
    if (!scratch)
        return -1;
    int length = vfs_list(path, scratch, capacity);
    if (length < 0)
    {
        kfree(scratch);
        return -1;
    }
    size_t copy_len = (size_t)length;
    if (copy_len >= capacity)
        copy_len = capacity - 1u;
    copy_to_user((char *)user_buffer, scratch, copy_len);
    copy_to_user((char *)user_buffer + copy_len, "\0", 1);
    kfree(scratch);
    return (int32_t)copy_len;
}

static int32_t sys_pmd_file_mkdir_handler(struct syscall_envelope *msg)
{
    char path[VFS_MAX_PATH];
    if (msg->argc < 1 || pmd_copy_path(path, msg->args[0]) < 0)
        return -1;
    return vfs_mkdir(path) < 0 ? -1 : 0;
}

static int32_t sys_pmd_file_remove_handler(struct syscall_envelope *msg)
{
    char path[VFS_MAX_PATH];
    if (msg->argc < 1 || pmd_copy_path(path, msg->args[0]) < 0)
        return -1;
    return vfs_remove(path) < 0 ? -1 : 0;
}

/* Network syscalls for Ring 3 PMD apps (browser). The kernel already owns
 * the e1000 driver, DHCP, DNS, TCP and HTTP; these calls expose a small,
 * safe slice of that stack to user mode. */
#define PMD_NET_URL_MAX 128u

static spinlock_t g_pmd_net_lock;
static volatile int g_pmd_net_busy;

static int32_t pmd_net_map_http_error(int rc)
{
    if (rc == -10) return -1;   /* bad URL */
    if (rc == -11) return -4;   /* DNS */
    if (rc == -12) return -5;   /* TCP connect */
    if (rc == -13) return -6;   /* send / read / malformed HTTP */
    if (rc == -14) return -7;   /* response too big */
    return -6;
}

static int pmd_net_build_redirect(const char *base, const char *location,
                                  char *out, size_t cap)
{
    if (!base || !location || !out || cap < 2)
        return -1;

    if (strncmp(location, "http://", 7) == 0 ||
        strncmp(location, "https://", 8) == 0)
    {
        size_t i = 0;
        while (location[i] && i + 1u < cap)
        {
            out[i] = location[i];
            ++i;
        }
        out[i] = '\0';
        return location[i] == '\0' ? 0 : -1;
    }

    if (location[0] == '/')
    {
        /* Keep scheme and host from the original URL. */
        size_t prefix = 0;
        while (base[prefix] && base[prefix] != '/')
            ++prefix;
        if (strncmp(base, "http://", 7) == 0)
        {
            prefix = 7;
            while (base[prefix] && base[prefix] != '/') 
                ++prefix;
        }
        else if (strncmp(base, "https://", 8) == 0)
        {
            prefix = 8;
            while (base[prefix] && base[prefix] != '/')
                ++prefix;
        }
        size_t i = 0;
        while (i < prefix && i + 1u < cap)
        {
            out[i] = base[i];
            ++i;
        }
        size_t j = 0;
        while (location[j] && i + 1u < cap)
            out[i++] = location[j++];
        out[i] = '\0';
        return location[j] == '\0' ? 0 : -1;
    }

    return -1;
}

static int32_t sys_pmd_net_http_handler(struct syscall_envelope *msg)
{
    struct process *proc = process_current();
    if (!proc || !proc->native_user_mode || msg->argc < 3)
        return -1;

    char url[PMD_NET_URL_MAX];
    if (copy_user_string(url, sizeof(url), (const char *)(uintptr_t)msg->args[0]) < 0)
        return -1;

    char *user_buffer = (char *)(uintptr_t)msg->args[1];
    size_t capacity = (size_t)msg->args[2];
    if (capacity < 2u || capacity > 64u * 1024u ||
        !syscall_validate_user_buffer_write(user_buffer, capacity))
        return -1;

    int32_t *user_status = NULL;
    if (msg->argc >= 4 && msg->args[3] != 0)
    {
        user_status = (int32_t *)(uintptr_t)msg->args[3];
        if (!syscall_validate_user_buffer_write(user_status, sizeof(*user_status)))
            return -1;
    }

    if (strncmp(url, "https://", 8) == 0)
        return -3;
    if (strncmp(url, "http://", 7) != 0)
        return -1;

    struct net_device *dev = net_get_device(0);
    if (!dev)
        return -2;

    uint32_t flags = 0;
    spinlock_lock_irqsave(&g_pmd_net_lock, &flags);
    if (g_pmd_net_busy)
    {
        spinlock_unlock_irqrestore(&g_pmd_net_lock, flags);
        return -8;
    }
    g_pmd_net_busy = 1;
    spinlock_unlock_irqrestore(&g_pmd_net_lock, flags);

    char *scratch = (char *)kalloc(capacity + 1u);
    if (!scratch)
    {
        g_pmd_net_busy = 0;
        return -7;
    }

    int32_t result = -6;
    int status = 0;
    size_t body_len = 0;
    char current_url[PMD_NET_URL_MAX];
    size_t copy_len = strlen(url);
    if (copy_len >= sizeof(current_url))
        copy_len = sizeof(current_url) - 1u;
    memcpy(current_url, url, copy_len);
    current_url[copy_len] = '\0';

    for (int hop = 0; hop < 3; ++hop)
    {
        char location[PMD_NET_URL_MAX];
        location[0] = '\0';
        int from_cache = 0;
        int rc = http_get(dev, current_url, (uint8_t *)scratch, capacity,
                          &body_len, &status, 1, &from_cache,
                          location, sizeof(location));
        if (rc < 0)
        {
            result = pmd_net_map_http_error(rc);
            break;
        }

        if ((status == 301 || status == 302 || status == 303 ||
             status == 307 || status == 308) && location[0])
        {
            if (strncmp(location, "https://", 8) == 0)
            {
                result = -9;
                break;
            }
            char next_url[PMD_NET_URL_MAX];
            if (pmd_net_build_redirect(current_url, location,
                                       next_url, sizeof(next_url)) < 0)
            {
                result = -6;
                break;
            }
            memcpy(current_url, next_url, strlen(next_url) + 1u);
            continue;
        }

        copy_to_user(user_buffer, scratch, body_len + 1u);
        if (user_status)
            copy_to_user((char *)user_status, (const char *)&status, sizeof(status));
        result = (int32_t)body_len;
        break;
    }

    kfree(scratch);
    g_pmd_net_busy = 0;
    return result;
}

static int32_t sys_pmd_net_info_handler(struct syscall_envelope *msg)
{
    struct process *proc = process_current();
    if (!proc || !proc->native_user_mode || msg->argc < 2)
        return -1;

    char *user_buffer = (char *)(uintptr_t)msg->args[0];
    size_t capacity = (size_t)msg->args[1];
    if (capacity < 16u || capacity > 4096u ||
        !syscall_validate_user_buffer_write(user_buffer, capacity))
        return -1;

    char *scratch = (char *)kalloc(capacity);
    if (!scratch)
        return -7;
    size_t length = net_format_status(scratch, capacity);
    if (length + 1u > capacity)
        length = capacity - 1u;
    copy_to_user(user_buffer, scratch, length + 1u);
    kfree(scratch);
    return (int32_t)length;
}

static void pmd_terminal_sink(char value)
{
    terminal_write(&value, 1);
}

static int pmd_package_argument(char destination[VFS_MAX_PATH],
                                uint32_t user_address, int optional)
{
    if (user_address == 0 && optional)
    {
        destination[0] = '\0';
        return 0;
    }
    if (copy_user_string(destination, VFS_MAX_PATH,
                         (const char *)(uintptr_t)user_address) < 0 ||
        destination[0] != '/')
        return -1;
    return 0;
}

static int32_t sys_pmd_package_handler(struct syscall_envelope *msg,
                                       uint32_t operation)
{
    char path[VFS_MAX_PATH];
    char volume[VFS_MAX_PATH];
    const char *volume_path = NULL;
    int is_list = operation == SYS_PMD_PACKAGE_LIST;
    if (msg->argc > 2 || (!is_list && msg->argc < 1))
        return -1;
    if (is_list)
        path[0] = '\0';
    else if (pmd_package_argument(path, msg->args[0], 0) < 0)
        return -1;
    uint32_t volume_address = is_list ?
        (msg->argc >= 1 ? msg->args[0] : 0u) :
        (msg->argc >= 2 ? msg->args[1] : 0u);
    if (pmd_package_argument(volume, volume_address, 1) < 0)
        return -1;
    if (volume[0])
        volume_path = volume;

    vga_set_text_sink(pmd_terminal_sink, terminal_clear);
    int result;
    if (operation == SYS_PMD_PACKAGE_LIST)
        result = pmd_package_list(volume_path);
    else if (operation == SYS_PMD_PACKAGE_INSTALL)
        result = pmd_package_install(path, volume_path);
    else
        result = pmd_package_update(path, volume_path);
    vga_set_text_sink(NULL, NULL);
    return result;
}

static int32_t sys_pmd_package_list_handler(struct syscall_envelope *msg)
{
    return sys_pmd_package_handler(msg, SYS_PMD_PACKAGE_LIST);
}

static int32_t sys_pmd_package_install_handler(struct syscall_envelope *msg)
{
    return sys_pmd_package_handler(msg, SYS_PMD_PACKAGE_INSTALL);
}

static int32_t sys_pmd_package_update_handler(struct syscall_envelope *msg)
{
    return sys_pmd_package_handler(msg, SYS_PMD_PACKAGE_UPDATE);
}

static int32_t sys_yield_handler(struct syscall_envelope *msg)
{
    (void)msg;
    process_yield();
    return 0;
}

static int32_t sys_spawn_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 2)
        return -1;

    void (*entry)(void) = (void (*)(void))msg->args[0];
    size_t stack_size = (size_t)msg->args[1];
    if (!syscall_validate_user_pointer((const void *)entry))
        return -1;
    return process_create(entry, stack_size);
}

static int32_t sys_sleep_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;

    uint32_t ticks = msg->args[0];
    process_sleep(ticks);
    return 0;
}

static int32_t sys_ipc_send_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 3)
        return -1;

    pid_t target = (pid_t)msg->args[0];
    const void *buffer = (const void *)(uintptr_t)msg->args[1];
    size_t size = (size_t)msg->args[2];

    if (size > CONFIG_MSG_DATA_MAX)
        return -1;
    if (size > 0 && !syscall_validate_user_buffer(buffer, size))
        return -1;

    uint8_t local[CONFIG_MSG_DATA_MAX];
    if (size > 0)
        copy_from_user((char *)local, (const char *)buffer, size);

    return ipc_send(target, (size > 0) ? local : NULL, size);
}

static int32_t sys_ipc_recv_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 3)
        return -1;

    pid_t source = (pid_t)msg->args[0];
    void *buffer = (void *)(uintptr_t)msg->args[1];
    size_t max = (size_t)msg->args[2];
    uint32_t flags = (msg->argc >= 4) ? msg->args[3] : 0u;

    if (max > 0 && !syscall_validate_user_buffer_write(buffer, max))
        return -1;

    size_t scratch_cap = (max > CONFIG_MSG_DATA_MAX) ? CONFIG_MSG_DATA_MAX : max;
    uint8_t scratch[CONFIG_MSG_DATA_MAX];
    uint8_t *recv_buf = (scratch_cap > 0) ? scratch : NULL;

    int rc = ipc_recv(source, recv_buf, scratch_cap, flags);
    if (rc <= 0)
        return rc;

    if (buffer && max > 0 && recv_buf)
    {
        size_t available = (size_t)rc;
        size_t copy_len = (available > max) ? max : available;
        if (copy_len > scratch_cap)
            copy_len = scratch_cap;
        if (copy_len > 0)
            copy_to_user((char *)buffer, (const char *)recv_buf, copy_len);
    }

    return rc;
}

static int32_t sys_ipc_share_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 3)
        return -1;

    pid_t target = (pid_t)msg->args[0];
    void *addr = (void *)(uintptr_t)msg->args[1];
    size_t pages = (size_t)msg->args[2];

    if (pages == 0)
        return -1;
    struct process *proc = process_current();
    if ((proc && proc->native_user_mode) ||
        !syscall_validate_user_pointer(addr))
        return -1;

    uintptr_t end_addr = (uintptr_t)addr + (pages * (size_t)CONFIG_IPC_PAGE_SIZE);
    if (end_addr < (uintptr_t)addr)
        return -1;
    if (end_addr >= CONFIG_USER_SPACE_LIMIT)
        return -1;

    return ipc_share(target, addr, pages);
}

static int32_t sys_service_connect_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 2)
        return -1;

    enum system_service service = (enum system_service)msg->args[0];
    uint32_t rights = msg->args[1];

    struct process *proc = process_current();
    if (!proc || proc->pid <= 0)
        return -1;

    if (service_grant_capabilities(proc->pid, service, rights) < 0)
        return -1;

    return service_pid(service);
}

static int32_t sys_send_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 3)
        return -1;

    int channel_id = (int)msg->args[0];
    struct ipc_message *user_message = (struct ipc_message *)(uintptr_t)msg->args[1];
    uint32_t flags = msg->args[2];

    if (!syscall_validate_user_buffer(user_message, sizeof(struct ipc_message)))
        return -1;

    struct ipc_message local;
    copy_from_user((char *)&local, (const char *)user_message, sizeof(struct ipc_message));

    if (local.size > CONFIG_MSG_DATA_MAX)
        return -1;

    uint8_t data_buf[CONFIG_MSG_DATA_MAX];
    if (local.size > 0)
    {
        if (!syscall_validate_user_buffer(local.data, local.size))
            return -1;
        copy_from_user((char *)data_buf, (const char *)local.data, local.size);
    }

    struct process *sender = process_current();
    if (!sender)
        return -1;

    return ipc_channel_send(channel_id, sender->pid, local.header, local.type, (local.size > 0) ? data_buf : NULL, local.size, flags);
}

static int32_t sys_recv_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 3)
        return -1;

    int channel_id = (int)msg->args[0];
    struct ipc_message *user_message = (struct ipc_message *)(uintptr_t)msg->args[1];
    uint32_t flags = msg->args[2];

    if (!syscall_validate_user_buffer_write(user_message, sizeof(struct ipc_message)))
        return -1;

    struct ipc_message request;
    copy_from_user((char *)&request, (const char *)user_message, sizeof(struct ipc_message));

    void *user_buffer = request.data;
    size_t user_capacity = request.size;
    if (user_buffer && user_capacity > 0 &&
        !syscall_validate_user_buffer_write(user_buffer, user_capacity))
        return -1;

    struct process *proc = process_current();
    if (!proc)
        return -1;

    uint8_t data_buf[CONFIG_MSG_DATA_MAX];
    struct ipc_message delivery;

    int rc = ipc_channel_receive(proc, channel_id, &delivery, (user_buffer && user_capacity > 0) ? data_buf : NULL, (user_buffer && user_capacity > 0) ? CONFIG_MSG_DATA_MAX : 0, flags);
    if (rc <= 0)
        return rc;

    size_t copy_len = delivery.size;
    if (copy_len > CONFIG_MSG_DATA_MAX)
        copy_len = CONFIG_MSG_DATA_MAX;

    if (user_buffer && user_capacity > 0)
    {
        size_t to_copy = (copy_len < user_capacity) ? copy_len : user_capacity;
        if (to_copy > 0)
            copy_to_user((char *)user_buffer, (const char *)data_buf, to_copy);
        if (copy_len > user_capacity)
            delivery.header |= IPC_MESSAGE_TRUNCATED;
        delivery.size = (uint32_t)to_copy;
        delivery.data = user_buffer;
    }
    else
    {
        delivery.size = 0;
        delivery.data = NULL;
    }

    copy_to_user((char *)user_message, (const char *)&delivery, sizeof(struct ipc_message));
    return 1;
}

static int32_t sys_chan_create_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 2)
        return -1;

    const char *name = (const char *)(uintptr_t)msg->args[0];
    size_t name_len = (size_t)msg->args[1];
    uint32_t flags = (msg->argc >= 3) ? msg->args[2] : 0;

    char buffer[CONFIG_IPC_CHANNEL_NAME_MAX];
    size_t copy_len = 0;

    if (name && name_len > 0)
    {
        if (!syscall_validate_user_buffer(name, name_len))
            return -1;
        copy_len = (name_len < (CONFIG_IPC_CHANNEL_NAME_MAX - 1)) ? name_len : (CONFIG_IPC_CHANNEL_NAME_MAX - 1);
        copy_from_user(buffer, name, copy_len);
        buffer[copy_len] = '\0';
    }
    else
    {
        buffer[0] = '\0';
    }

    return ipc_channel_create((copy_len > 0) ? buffer : NULL, copy_len, flags);
}

static int32_t sys_chan_join_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;

    int channel_id = (int)msg->args[0];
    struct process *proc = process_current();
    if (!proc)
        return -1;
    return ipc_channel_join(proc, channel_id);
}

static int32_t sys_chan_leave_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;

    int channel_id = (int)msg->args[0];
    struct process *proc = process_current();
    if (!proc)
        return -1;
    return ipc_channel_leave(proc, channel_id);
}

static int32_t sys_chan_peek_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int channel_id = (int)msg->args[0];
    return ipc_channel_peek(channel_id);
}

static int32_t sys_service_channel_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int service = (int)msg->args[0];
    return ipc_get_service_channel((enum ipc_service_channel)service);
}

static int32_t sys_exit_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int code = (int)msg->args[0];
    process_exit(code);
    return 0;
}

static int32_t sys_sched_set_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 4)
        return -1;

    int pid = (int)msg->args[0];
    uint8_t policy = (uint8_t)msg->args[1];
    uint32_t weight = msg->args[2];
    uint64_t deadline = (uint64_t)msg->args[3];
    return process_set_scheduler(pid, policy, weight, deadline);
}

static int32_t sys_mutex_create_handler(struct syscall_envelope *msg)
{
    (void)msg;
    return sync_mutex_create();
}

static int32_t sys_mutex_lock_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int id = (int)msg->args[0];
    return sync_mutex_lock(id);
}

static int32_t sys_mutex_unlock_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int id = (int)msg->args[0];
    return sync_mutex_unlock(id);
}

static int32_t sys_sem_create_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int initial = (int)msg->args[0];
    return sync_semaphore_create(initial);
}

static int32_t sys_sem_wait_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int id = (int)msg->args[0];
    return sync_semaphore_wait(id);
}

static int32_t sys_sem_post_handler(struct syscall_envelope *msg)
{
    if (msg->argc < 1)
        return -1;
    int id = (int)msg->args[0];
    return sync_semaphore_post(id);
}

static int32_t syscall_invoke(struct syscall_envelope *msg)
{
    struct process *proc = process_current();
    if (proc && proc->native_user_mode &&
        msg->number != SYS_WRITE &&
        msg->number != SYS_YIELD &&
        msg->number != SYS_EXIT &&
        msg->number != SYS_SLEEP &&
        msg->number != SYS_PMD_TTY_READ &&
        msg->number != SYS_PMD_TTY_CLEAR &&
        msg->number != SYS_PMD_FILE_READ &&
        msg->number != SYS_PMD_FILE_WRITE &&
        msg->number != SYS_PMD_PACKAGE_LIST &&
        msg->number != SYS_PMD_PACKAGE_INSTALL &&
        msg->number != SYS_PMD_PACKAGE_UPDATE &&
        /* FILE_LIST/MKDIR were missing here: every PMD app listing a
         * folder (Files, the PMD editor's folder view) got -1 even
         * though the handler was registered -- the file manager
         * appeared empty everywhere. */
        msg->number != SYS_PMD_FILE_LIST &&
        msg->number != SYS_PMD_FILE_MKDIR &&
        msg->number != SYS_PMD_FILE_REMOVE &&
        msg->number != SYS_PMD_NET_HTTP &&
        msg->number != SYS_PMD_NET_INFO)
        return -1;

    if (msg->number >= SYSCALL_TABLE_SIZE)
        return -1;

    syscall_handler_t handler = syscall_table[msg->number].handler;
    if (!handler)
        return -1;

    return handler(msg);
}

int syscall_register_handler(uint32_t number, syscall_handler_t handler, const char *name)
{
    if (number >= SYSCALL_TABLE_SIZE || !handler)
        return -1;

    uint32_t flags;
    spinlock_lock_irqsave(&syscall_lock, &flags);
    struct syscall_entry *entry = &syscall_table[number];
    if (entry->handler && entry->handler != handler)
    {
        spinlock_unlock_irqrestore(&syscall_lock, flags);
        return -1;
    }
    entry->handler = handler;
    entry->name = name;
    spinlock_unlock_irqrestore(&syscall_lock, flags);
    return 0;
}

int syscall_unregister_handler(uint32_t number)
{
    if (number >= SYSCALL_TABLE_SIZE)
        return -1;

    uint32_t flags;
    spinlock_lock_irqsave(&syscall_lock, &flags);
    syscall_table[number].handler = NULL;
    syscall_table[number].name = NULL;
    spinlock_unlock_irqrestore(&syscall_lock, flags);
    return 0;
}

void syscall_init(void)
{
    spinlock_init(&syscall_lock);
    for (size_t i = 0; i < SYSCALL_TABLE_SIZE; ++i)
    {
        syscall_table[i].handler = NULL;
        syscall_table[i].name = NULL;
    }

    syscall_register_handler(SYS_WRITE, sys_write_handler, "sys_write");
    syscall_register_handler(SYS_YIELD, sys_yield_handler, "sys_yield");
    syscall_register_handler(SYS_SPAWN, sys_spawn_handler, "sys_spawn");
    syscall_register_handler(SYS_SEND, sys_send_handler, "sys_send");
    syscall_register_handler(SYS_RECV, sys_recv_handler, "sys_recv");
    syscall_register_handler(SYS_EXIT, sys_exit_handler, "sys_exit");
    syscall_register_handler(SYS_CHAN_CREATE, sys_chan_create_handler, "sys_chan_create");
    syscall_register_handler(SYS_CHAN_JOIN, sys_chan_join_handler, "sys_chan_join");
    syscall_register_handler(SYS_CHAN_LEAVE, sys_chan_leave_handler, "sys_chan_leave");
    syscall_register_handler(SYS_CHAN_PEEK, sys_chan_peek_handler, "sys_chan_peek");
    syscall_register_handler(SYS_GET_SERVICE_CHANNEL, sys_service_channel_handler, "sys_get_service_channel");
    syscall_register_handler(SYS_SLEEP, sys_sleep_handler, "sys_sleep");
    syscall_register_handler(SYS_IPC_SEND, sys_ipc_send_handler, "sys_ipc_send");
    syscall_register_handler(SYS_IPC_RECV, sys_ipc_recv_handler, "sys_ipc_recv");
    syscall_register_handler(SYS_IPC_SHARE, sys_ipc_share_handler, "sys_ipc_share");
    syscall_register_handler(SYS_SERVICE_CONNECT, sys_service_connect_handler, "sys_service_connect");
    syscall_register_handler(SYS_SCHED_SET, sys_sched_set_handler, "sys_sched_set");
    syscall_register_handler(SYS_MUTEX_CREATE, sys_mutex_create_handler, "sys_mutex_create");
    syscall_register_handler(SYS_MUTEX_LOCK, sys_mutex_lock_handler, "sys_mutex_lock");
    syscall_register_handler(SYS_MUTEX_UNLOCK, sys_mutex_unlock_handler, "sys_mutex_unlock");
    syscall_register_handler(SYS_SEM_CREATE, sys_sem_create_handler, "sys_sem_create");
    syscall_register_handler(SYS_SEM_WAIT, sys_sem_wait_handler, "sys_sem_wait");
    syscall_register_handler(SYS_SEM_POST, sys_sem_post_handler, "sys_sem_post");
    syscall_register_handler(SYS_PMD_TTY_READ, sys_pmd_tty_read_handler, "pmd_tty_read");
    syscall_register_handler(SYS_PMD_TTY_CLEAR, sys_pmd_tty_clear_handler, "pmd_tty_clear");
    syscall_register_handler(SYS_PMD_FILE_READ, sys_pmd_file_read_handler, "pmd_file_read");
    syscall_register_handler(SYS_PMD_FILE_WRITE, sys_pmd_file_write_handler, "pmd_file_write");
    syscall_register_handler(SYS_PMD_PACKAGE_LIST, sys_pmd_package_list_handler, "pmd_package_list");
    syscall_register_handler(SYS_PMD_PACKAGE_INSTALL, sys_pmd_package_install_handler, "pmd_package_install");
    syscall_register_handler(SYS_PMD_PACKAGE_UPDATE, sys_pmd_package_update_handler, "pmd_package_update");
    syscall_register_handler(SYS_PMD_FILE_LIST, sys_pmd_file_list_handler, "pmd_file_list");
    syscall_register_handler(SYS_PMD_FILE_MKDIR, sys_pmd_file_mkdir_handler, "pmd_file_mkdir");
    syscall_register_handler(SYS_PMD_FILE_REMOVE, sys_pmd_file_remove_handler, "pmd_file_remove");
    syscall_register_handler(SYS_PMD_NET_HTTP, sys_pmd_net_http_handler, "pmd_net_http");
    syscall_register_handler(SYS_PMD_NET_INFO, sys_pmd_net_info_handler, "pmd_net_info");
}

void syscall_handler(struct regs *frame)
{
    struct syscall_envelope *message = (struct syscall_envelope *)frame->eax;
    if (!syscall_validate_user_buffer_write(message, sizeof(struct syscall_envelope)))
    {
        frame->eax = (uint32_t)-1;
        return;
    }

    if (message->argc > SYSCALL_MAX_ARGS)
    {
        message->status = 1;
        message->result = -1;
        frame->eax = (uint32_t)-1;
        return;
    }

    int32_t result = syscall_invoke(message);
    message->result = result;
    message->status = (result < 0) ? 1u : 0u;
    frame->eax = (uint32_t)result;
}
