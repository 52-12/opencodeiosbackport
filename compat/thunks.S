 .text
.p2align 2

.macro LOAD_ANYOBJECT_META_X1
    adrp x1, _$syXlN@GOTPAGE
    ldr x1, [x1, _$syXlN@GOTPAGEOFF]
    add x1, x1, #8
.endm

.macro MAKE_CONTIG_META
    mov x0, #0
    LOAD_ANYOBJECT_META_X1
    bl _$ss15ContiguousArrayVMa
.endm

.macro MAKE_ARRAY_META
    mov x0, #0
    LOAD_ANYOBJECT_META_X1
    bl _$sSaMa
.endm

.macro MAKE_ARRAYBUF_META
    mov x0, #0
    LOAD_ANYOBJECT_META_X1
    bl _$ss12_ArrayBufferVMa
.endm

.globl _$ss15ContiguousArrayV15reserveCapacityyySiFyXl_Ts5
_$ss15ContiguousArrayV15reserveCapacityyySiFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x20, [sp, #16]
    MAKE_CONTIG_META
    mov x9, x0
    ldp x0, x20, [sp, #16]
    mov x1, x9
    ldp x29, x30, [sp], #32
    b _$ss15ContiguousArrayV15reserveCapacityyySiF

.globl _$ss15ContiguousArrayV36_reserveCapacityAssumingUniqueBuffer8oldCountySi_tFyXl_Ts5
_$ss15ContiguousArrayV36_reserveCapacityAssumingUniqueBuffer8oldCountySi_tFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x20, [sp, #16]
    MAKE_CONTIG_META
    mov x9, x0
    ldp x0, x20, [sp, #16]
    mov x1, x9
    ldp x29, x30, [sp], #32
    b _$ss15ContiguousArrayV36_reserveCapacityAssumingUniqueBuffer8oldCountySi_tF

.globl _$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyFyXl_Ts5
_$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyFyXl_Ts5:
    stp x29, x30, [sp, #-16]!
    MAKE_CONTIG_META
    ldp x29, x30, [sp], #16
    b _$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyF

.globl _$ss15ContiguousArrayV37_appendElementAssumeUniqueAndCapacity_03newD0ySi_xntFyXl_Ts5
_$ss15ContiguousArrayV37_appendElementAssumeUniqueAndCapacity_03newD0ySi_xntFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x1, [sp, #16]
    MAKE_CONTIG_META
    mov x9, x0
    ldp x0, x1, [sp, #16]
    mov x2, x9
    ldp x29, x30, [sp], #32
    b _$ss15ContiguousArrayV37_appendElementAssumeUniqueAndCapacity_03newD0ySi_xntF

.globl _$ss15ContiguousArrayV12_endMutationyyFyXl_Ts5
_$ss15ContiguousArrayV12_endMutationyyFyXl_Ts5:
    ret

.globl _$sSa034_makeUniqueAndReserveCapacityIfNotB0yyFyXl_Ts5
_$sSa034_makeUniqueAndReserveCapacityIfNotB0yyFyXl_Ts5:
    stp x29, x30, [sp, #-16]!
    MAKE_ARRAY_META
    ldp x29, x30, [sp], #16
    b _$sSa034_makeUniqueAndReserveCapacityIfNotB0yyF

.globl _$sSa37_appendElementAssumeUniqueAndCapacity_03newB0ySi_xntFyXl_Ts5
_$sSa37_appendElementAssumeUniqueAndCapacity_03newB0ySi_xntFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x1, [sp, #16]
    MAKE_ARRAY_META
    mov x9, x0
    ldp x0, x1, [sp, #16]
    mov x2, x9
    ldp x29, x30, [sp], #32
    b _$sSa37_appendElementAssumeUniqueAndCapacity_03newB0ySi_xntF

.globl _$ss12_ArrayBufferV19_getElementSlowPathyyXlSiFyXl_Ts5
_$ss12_ArrayBufferV19_getElementSlowPathyyXlSiFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x1, [sp, #16]
    MAKE_ARRAYBUF_META
    mov x9, x0
    ldp x0, x1, [sp, #16]
    mov x2, x9
    ldp x29, x30, [sp], #32
    b _$ss12_ArrayBufferV19_getElementSlowPathyyXlSiF

