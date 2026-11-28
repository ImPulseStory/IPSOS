.code32
.text
.globl idt_load
.globl isr_stub
.globl irq_stub
.globl isr6
.globl irq1_stub
.globl irq0_stub
.globl task_yield_stub
.globl mouse_handler
.globl irq12_stub
.globl mouse_handler
.globl keyboard_handler
.globl task_schedule

irq0_stub:
    push %ds
    push %es
    push %fs
    push %gs
    pushl %eax
    pushl %ecx
    pushl %edx
    pushl %ebx
    leal 16(%esp), %eax
    pushl %eax
    pushl %ebp
    pushl %esi
    pushl %edi
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    cld
    movb $0x20, %al
    outb %al, $0x20
    movl %esp, %eax
    pushl $1
    pushl %eax
    call task_schedule
    addl $8, %esp
    movl %eax, %esp
    popl %edi
    popl %esi
    popl %ebp
    addl $4, %esp
    popl %ebx
    popl %edx
    popl %ecx
    popl %eax
    pop %gs
    pop %fs
    pop %es
    pop %ds
    iret

task_yield_stub:
    push %ds
    push %es
    push %fs
    push %gs
    pushl %eax
    pushl %ecx
    pushl %edx
    pushl %ebx
    leal 16(%esp), %eax
    pushl %eax
    pushl %ebp
    pushl %esi
    pushl %edi
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    cld
    movl %esp, %eax
    pushl $0x0  /* Explicit base avoids the old runtime strtoull zero bug during bootstrap. */
    pushl %eax
    call task_schedule
    addl $8, %esp
    movl %eax, %esp
    popl %edi
    popl %esi
    popl %ebp
    addl $4, %esp
    popl %ebx
    popl %edx
    popl %ecx
    popl %eax
    pop %gs
    pop %fs
    pop %es
    pop %ds
    iret

irq1_stub:
    pushl %eax
    pushl %ecx
    pushl %edx
    pushl %ebx
    leal 16(%esp), %eax
    pushl %eax
    pushl %ebp
    pushl %esi
    pushl %edi
    call keyboard_handler
    movb $0x20, %al
    outb %al, $0x20
    popl %edi
    popl %esi
    popl %ebp
    addl $4, %esp
    popl %ebx
    popl %edx
    popl %ecx
    popl %eax
    iret

idt_load:
    movl 4(%esp), %eax
    lidt (%eax)
    ret

irq_stub:
    pushl %eax
    pushl %ecx
    pushl %edx
    pushl %ebx
    leal 16(%esp), %eax
    pushl %eax
    pushl %ebp
    pushl %esi
    pushl %edi
    movb $0x20, %al
    outb %al, $0x20
    popl %edi
    popl %esi
    popl %ebp
    addl $4, %esp
    popl %ebx
    popl %edx
    popl %ecx
    popl %eax
    iret

isr6:
    cli
    hlt
    jmp isr6

isr_stub:
    iret

irq12_stub:
    pushl %eax
    pushl %ecx
    pushl %edx
    pushl %ebx
    leal 16(%esp), %eax
    pushl %eax
    pushl %ebp
    pushl %esi
    pushl %edi
    call mouse_handler
    movb $0x20, %al
    outb %al, $0xA0
    movb $0x20, %al
    outb %al, $0x20
    popl %edi
    popl %esi
    popl %ebp
    addl $4, %esp
    popl %ebx
    popl %edx
    popl %ecx
    popl %eax
    iret
