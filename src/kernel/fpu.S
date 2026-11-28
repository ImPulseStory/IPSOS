.code32
.text
.globl ips_fpu_save
.globl ips_fpu_restore
ips_fpu_save:
    movl 4(%esp), %eax
    fnsave (%eax)
    ret
ips_fpu_restore:
    movl 4(%esp), %eax
    frstor (%eax)
    ret
