.section .text.start
.code32
.global _start
.extern pmd_start

_start:
    call pmd_start
1:
    cli
    hlt
    jmp 1b
