.section __TEXT,__text,regular,pure_instructions
.p2align 2
.macro SAVE_EXTRA
    stp x9, x10, [sp, #-0x50]!
    stp x11, x12, [sp, #0x10]
    stp x13, x14, [sp, #0x20]
    str x15, [sp, #0x30]
    stp fp, lr, [sp, #0x40]
    add fp, sp, #0x40
.endm
.macro RESTORE_EXTRA
    ldp fp, lr, [sp, #0x40]
    ldr x15, [sp, #0x30]
    ldp x13, x14, [sp, #0x20]
    ldp x11, x12, [sp, #0x10]
    ldp x9, x10, [sp], #0x50
    ret
.endm
.macro RETAIN_X reg
    .globl _swift_retain_x\reg
_swift_retain_x\reg:
    SAVE_EXTRA
    mov x0, x\reg
    bl _compat_retainGuarded
    RESTORE_EXTRA
.endm
.macro RELEASE_X reg
    .globl _swift_release_x\reg
_swift_release_x\reg:
    SAVE_EXTRA
    mov x0, x\reg
    bl _compat_releaseGuarded
    RESTORE_EXTRA
.endm
.macro ALL_REGS m
    \m 1
    \m 2
    \m 3
    \m 4
    \m 5
    \m 6
    \m 7
    \m 8
    \m 9
    \m 10
    \m 11
    \m 12
    \m 13
    \m 14
    \m 15
    \m 19
    \m 20
    \m 21
    \m 22
    \m 23
    \m 24
    \m 25
    \m 26
    \m 27
    \m 28
.endm
ALL_REGS RETAIN_X
ALL_REGS RELEASE_X
