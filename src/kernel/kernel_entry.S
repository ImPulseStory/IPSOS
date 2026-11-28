/* Shared BIOS/self-hosted entry: clear .bss before entering C. */
.code32
.text
.globl _start
.globl kernel_main
.globl __bss_start
.globl __bss_end
_start:
    cli
    movw $0x00E9, %dx
    movb $'E', %al
    outb %al, %dx
    cld
    xorl %eax, %eax
    movl $__bss_start, %edi
    movl $__bss_end, %ecx
    subl %edi, %ecx
    rep stosb
    movb $'S', %al
    outb %al, %dx
    call kernel_main
1:
    cli
    hlt
    jmp 1b
.section .note.GNU-stack,"",@progbits
