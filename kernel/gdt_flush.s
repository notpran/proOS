.section .text
.code32

.global gdt_flush

/* void gdt_flush(const struct gdt_pointer *pointer) */
gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)

    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss

    ljmp $0x08, $1f
1:
    ret
