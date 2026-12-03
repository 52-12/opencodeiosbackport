.text
.globl ___chkstk_darwin
.p2align 2
___chkstk_darwin:
    cmp w9, #4096
    mov x10, sp
    b.lo Lend
Lloop:
    sub x10, x10, #4096
    ldr x11, [x10]
    sub w9, w9, #4096
    cmp w9, #4096
    b.hi Lloop
Lend:
    sub x10, x10, x9
    ldr x11, [x10]
    ret
