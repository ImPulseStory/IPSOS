/* x86 RDRAND entropy primitive. The caller must handle failure. */
.section .text
.globl cpu_rdrand32
.type cpu_rdrand32, @function
cpu_rdrand32:
    pushl %ebx
    movl $1, %eax
    cpuid
    testl $0x40000000, %ecx
    jz 2f
    movl $10, %ecx
1:
    /* RDRAND EAX: 0F C7 F0. */
    .byte 0x0f, 0xc7, 0xf0
    jnc 3f
    movl 8(%esp), %edx
    movl %eax, (%edx)
    movl $1, %eax
    popl %ebx
    ret
3:
    loop 1b
2:
    xorl %eax, %eax
    popl %ebx
    ret
.size cpu_rdrand32, .-cpu_rdrand32
