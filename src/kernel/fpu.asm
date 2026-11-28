[BITS 32]

section .text
global ips_fpu_save
global ips_fpu_restore

ips_fpu_save:
    mov eax, [esp + 4]
    fnsave [eax]
    ret

ips_fpu_restore:
    mov eax, [esp + 4]
    frstor [eax]
    ret
