.text
.p2align 2

// The app was built against a Swift stdlib that contains pre-specialized
// ContiguousArray<AnyObject> entry points (the ..._Ts5 symbols).  iOS 16.1
// does not export them, so we forward to the generic implementations.
//
// IMPORTANT: the generic entry points take the metadata for
// `ContiguousArray<AnyObject>` in the metadata register, *not* the metadata
// for AnyObject.  The compiler normally obtains that by calling
// `type metadata accessor for ContiguousArray` with the element metadata.
// Passing the AnyObject metadata directly makes the stdlib read the
// existential's superclass field (null) as the element metadata and crash
// in getContiguousArrayStorageType().

.macro LOAD_ANYOBJECT_META reg
    adrp \reg, _$syXlN@GOTPAGE
    ldr \reg, [\reg, _$syXlN@GOTPAGEOFF]
    add \reg, \reg, #8
.endm

// Result in x0.  Clobbers x0, x1, x30.  Preserves x19-x28.
.macro MAKE_CONTIG_META
    mov x0, #0
    LOAD_ANYOBJECT_META x1
    bl _$ss15ContiguousArrayVMa
.endm

// func reserveCapacity(_ minimumCapacity: Int)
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

// func _reserveCapacityAssumingUniqueBuffer(oldCount: Int)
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

// func _makeUniqueAndReserveCapacityIfNotUnique()
.globl _$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyFyXl_Ts5
_$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyFyXl_Ts5:
    stp x29, x30, [sp, #-16]!
    MAKE_CONTIG_META
    ldp x29, x30, [sp], #16
    b _$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyF

// func endMutation()
.globl _$ss15ContiguousArrayV12_endMutationyyFyXl_Ts5
_$ss15ContiguousArrayV12_endMutationyyFyXl_Ts5:
    ret
