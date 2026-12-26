#ifndef PROOS_APP_SDK_H
#define PROOS_APP_SDK_H

#include <stdint.h>

enum pmd_syscall_number
{
    PMD_SYS_WRITE = 0,
    PMD_SYS_EXIT = 5
};

struct pmd_syscall_envelope
{
    uint32_t number;
    uint32_t argc;
    uint32_t args[4];
    int32_t result;
    uint32_t status;
};

static inline int32_t pmd_syscall(uint32_t number,
                                  uint32_t argc,
                                  uint32_t arg0,
                                  uint32_t arg1)
{
    struct pmd_syscall_envelope message = {
        number, argc, {arg0, arg1, 0, 0}, 0, 0
    };
    uint32_t message_address = (uint32_t)(uintptr_t)&message;
    __asm__ __volatile__("int $0x80"
                         : "+a"(message_address)
                         :
                         : "memory", "cc");
    return message.result;
}

static inline int32_t pmd_write(const char *text, uint32_t length)
{
    return pmd_syscall(PMD_SYS_WRITE, 2, (uint32_t)(uintptr_t)text, length);
}

static inline void pmd_exit(int32_t status)
{
    (void)pmd_syscall(PMD_SYS_EXIT, 1, (uint32_t)status, 0);
}

int main(void);

#endif
