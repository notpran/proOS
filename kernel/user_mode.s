.section .text
.global enter_user_mode
.type enter_user_mode, @function
enter_user_mode:
    mov 4(%esp), %eax
    mov 8(%esp), %edx
    mov $0x23, %cx
    mov %cx, %ds
    mov %cx, %es
    mov %cx, %fs
    mov %cx, %gs
    pushl $0x23
    pushl %edx
    pushl $0x202
    pushl $0x1B
    pushl %eax
    iret
