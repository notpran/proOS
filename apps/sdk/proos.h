#ifndef PROOS_APP_SDK_H
#define PROOS_APP_SDK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pmd_syscall_number
{
    PMD_SYS_WRITE = 0,
    PMD_SYS_EXIT = 5,
    PMD_SYS_SLEEP = 11,
    PMD_SYS_TTY_READ = 23,
    PMD_SYS_TTY_CLEAR = 24,
    PMD_SYS_FILE_READ = 25,
    PMD_SYS_FILE_WRITE = 26,
    PMD_SYS_PACKAGE_LIST = 27,
    PMD_SYS_PACKAGE_INSTALL = 28,
    PMD_SYS_PACKAGE_UPDATE = 29,
    PMD_SYS_FILE_LIST = 30,
    PMD_SYS_FILE_MKDIR = 31,
    PMD_SYS_FILE_REMOVE = 35,
    PMD_SYS_NET_HTTP = 36,
    PMD_SYS_NET_INFO = 37
};

/* Return codes for pmd_net_http(). */
#define PMD_NET_ERR_ARGS     (-1)
#define PMD_NET_ERR_NO_NIC   (-2)
#define PMD_NET_ERR_HTTPS    (-3)
#define PMD_NET_ERR_DNS      (-4)
#define PMD_NET_ERR_CONNECT  (-5)
#define PMD_NET_ERR_IO       (-6)
#define PMD_NET_ERR_MEM      (-7)
#define PMD_NET_ERR_BUSY     (-8)
#define PMD_NET_ERR_REDIRECT (-9)

#define PMD_KEY_ARROW_UP 0x80u
#define PMD_KEY_ARROW_DOWN 0x81u
#define PMD_KEY_ARROW_LEFT 0x82u
#define PMD_KEY_ARROW_RIGHT 0x83u
#define PMD_KEY_PAGE_UP 0x84u
#define PMD_KEY_PAGE_DOWN 0x85u
#define PMD_KEY_HOME 0x86u
#define PMD_KEY_END 0x87u
#define PMD_KEY_DELETE 0x88u
#define PMD_KEY_F2 0x89u
#define PMD_KEY_F10 0x8Au
#define PMD_KEY_F1 0x8Bu
#define PMD_KEY_ESCAPE 0x01u

struct pmd_syscall_envelope
{
    uint32_t number;
    uint32_t argc;
    uint32_t args[4];
    int32_t result;
    uint32_t status;
};

struct pmd_key_event
{
    uint32_t code;
    uint32_t ch;
};

static inline int32_t pmd_syscall4(uint32_t number, uint32_t argc,
                                   uint32_t arg0, uint32_t arg1,
                                   uint32_t arg2, uint32_t arg3)
{
    struct pmd_syscall_envelope message = {
        number, argc, {arg0, arg1, arg2, arg3}, 0, 0
    };
    uint32_t message_address = (uint32_t)(uintptr_t)&message;
    __asm__ __volatile__("int $0x80"
                         : "+a"(message_address)
                         :
                         : "memory", "cc");
    return message.result;
}

static inline int32_t pmd_syscall(uint32_t number, uint32_t argc,
                                  uint32_t arg0, uint32_t arg1)
{
    return pmd_syscall4(number, argc, arg0, arg1, 0, 0);
}

static inline int32_t pmd_write(const char *text, uint32_t length)
{
    return pmd_syscall(PMD_SYS_WRITE, 2, (uint32_t)(uintptr_t)text, length);
}

static inline void pmd_tty_clear(void)
{
    (void)pmd_syscall(PMD_SYS_TTY_CLEAR, 0, 0, 0);
}

static inline int32_t pmd_tty_read(struct pmd_key_event *event)
{
    return pmd_syscall(PMD_SYS_TTY_READ, 1, (uint32_t)(uintptr_t)event, 0);
}

static inline int32_t pmd_tty_read_wait(struct pmd_key_event *event)
{
    int32_t result;
    while ((result = pmd_tty_read(event)) == 0)
        (void)pmd_syscall(PMD_SYS_SLEEP, 1, 1, 0);
    return result;
}

static inline int32_t pmd_file_read(const char *path, char *buffer,
                                    uint32_t capacity)
{
    return pmd_syscall4(PMD_SYS_FILE_READ, 3,
                        (uint32_t)(uintptr_t)path,
                        (uint32_t)(uintptr_t)buffer, capacity, 0);
}

static inline int32_t pmd_file_write(const char *path, const char *buffer,
                                     uint32_t length)
{
    return pmd_syscall4(PMD_SYS_FILE_WRITE, 3,
                        (uint32_t)(uintptr_t)path,
                        (uint32_t)(uintptr_t)buffer, length, 0);
}

static inline int32_t pmd_package_list(const char *volume)
{
    return pmd_syscall4(PMD_SYS_PACKAGE_LIST, volume ? 1u : 0u,
                        (uint32_t)(uintptr_t)volume, 0, 0, 0);
}

static inline int32_t pmd_package_install(const char *path)
{
    return pmd_syscall(PMD_SYS_PACKAGE_INSTALL, 1,
                       (uint32_t)(uintptr_t)path, 0);
}

static inline int32_t pmd_package_update(const char *path)
{
    return pmd_syscall(PMD_SYS_PACKAGE_UPDATE, 1,
                       (uint32_t)(uintptr_t)path, 0);
}

static inline int32_t pmd_file_list(const char *path, char *buffer,
                                    uint32_t capacity)
{
    return pmd_syscall4(PMD_SYS_FILE_LIST, 3,
                        (uint32_t)(uintptr_t)path,
                        (uint32_t)(uintptr_t)buffer, capacity, 0);
}

static inline int32_t pmd_file_mkdir(const char *path)
{
    return pmd_syscall(PMD_SYS_FILE_MKDIR, 1,
                       (uint32_t)(uintptr_t)path, 0);
}

static inline int32_t pmd_file_remove(const char *path)
{
    return pmd_syscall(PMD_SYS_FILE_REMOVE, 1,
                       (uint32_t)(uintptr_t)path, 0);
}

/* HTTP/1.0 GET over the kernel TCP stack. Returns the body length on
 * success, or a PMD_NET_ERR_* code. status_out may be NULL. */
static inline int32_t pmd_net_http(const char *url, char *buffer,
                                   uint32_t capacity, int32_t *status_out)
{
    return pmd_syscall4(PMD_SYS_NET_HTTP, 4,
                        (uint32_t)(uintptr_t)url,
                        (uint32_t)(uintptr_t)buffer,
                        capacity,
                        (uint32_t)(uintptr_t)status_out);
}

/* Write a short text report about the network interface. Returns the
 * number of bytes written, or a negative error code. */
static inline int32_t pmd_net_info(char *buffer, uint32_t capacity)
{
    return pmd_syscall(PMD_SYS_NET_INFO, 2,
                       (uint32_t)(uintptr_t)buffer, capacity);
}

static inline void pmd_exit(int32_t status)
{
    (void)pmd_syscall(PMD_SYS_EXIT, 1, (uint32_t)status, 0);
}

int main(void);

#ifdef __cplusplus
}
#endif

#endif
