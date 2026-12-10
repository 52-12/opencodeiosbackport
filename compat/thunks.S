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

// 5.7 _getElementSlowPath expects the ELEMENT metadata (AnyObject) in x2,
// not _ArrayBuffer<AnyObject> metadata: it calls
// _swift_isClassOrObjCExistentialType on x2 to choose native vs Cocoa path
// (verified in live disassembly; struct metadata misroutes Cocoa arrays).
.globl _$ss12_ArrayBufferV19_getElementSlowPathyyXlSiFyXl_Ts5
_$ss12_ArrayBufferV19_getElementSlowPathyyXlSiFyXl_Ts5:
    stp x29, x30, [sp, #-32]!
    stp x0, x1, [sp, #16]
    adrp x2, _$syXlN@GOTPAGE
    ldr x2, [x2, _$syXlN@GOTPAGEOFF]
    add x2, x2, #8
    mov x9, x2
    ldp x0, x1, [sp, #16]
    mov x2, x9
    ldp x29, x30, [sp], #32
    b _$ss12_ArrayBufferV19_getElementSlowPathyyXlSiF

// ---- SwiftUI overlay near-miss forwarders ----------------------------------
// The overlay (built cross-module with -module-abi-name SwiftUI) emits these
// with an extra extension-context marker (AAE) or non-escaping closure
// encoding; the app imports the same-module forms. ABI is identical
// (tail-branch, registers untouched).

.globl _$s7SwiftUI4TextV15foregroundStyleyACxAA05ShapeE0RzlF
_$s7SwiftUI4TextV15foregroundStyleyACxAA05ShapeE0RzlF:
    b _$s7SwiftUI4TextVAAE15foregroundStyleyACxAA05ShapeE0RzlF

.globl _$s7SwiftUI13AnyTransitionVyACxcAA0D0RzlufC
_$s7SwiftUI13AnyTransitionVyACxcAA0D0RzlufC:
    b _$s7SwiftUI13AnyTransitionVAAEyACxcAA0D0RzlufC

.globl _$s7SwiftUI20GlassEffectContainerV7spacing7contentACyxG12CoreGraphics7CGFloatVSg_xyXEtcfC
_$s7SwiftUI20GlassEffectContainerV7spacing7contentACyxG12CoreGraphics7CGFloatVSg_xyXEtcfC:
    b _$s7SwiftUI20GlassEffectContainerV7spacing7contentACyxG12CoreGraphics7CGFloatVSg_xyctcfC

// SymbolEffect.configuration protocol witness thunk (default impl getter
// lives in libswiftSymbolsCompat.dylib under the extension mangling).
.globl _$s7Symbols12SymbolEffectP13configurationAA0bC13ConfigurationVvgTj
_$s7Symbols12SymbolEffectP13configurationAA0bC13ConfigurationVvgTj:
    b _$s7Symbols12SymbolEffectPAAE13configurationAA0bC13ConfigurationVvg

// UITraitOverrides.remove/contains (shim emits .Protocol param encoding,
// app imports .Type; both are single-word metatype values).
.globl _$s5UIKit16UITraitOverridesV6removeyyAA0B10Definition_pXpF
_$s5UIKit16UITraitOverridesV6removeyyAA0B10Definition_pXpF:
    b _$s5UIKit16UITraitOverridesV6removeyyAA0B10Definition_pmF

.globl _$s5UIKit16UITraitOverridesV8containsySbAA0B10Definition_pXpF
_$s5UIKit16UITraitOverridesV8containsySbAA0B10Definition_pXpF:
    b _$s5UIKit16UITraitOverridesV8containsySbAA0B10Definition_pmF

// UIMutableTraits subscript dispatch thunks (generic requirement thunks in
// libswiftUIKit on iOS 17+, absent on 16.1). Our UITraitOverrides is empty,
// so setters are no-ops and the getter leaves the sret buffer untouched
// (callers compare against an expected trait value; garbage != expected
// takes the safe no-override path). Theme code only reaches the getter
// behind a contains() check, which is always false for empty overrides.
.globl _$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluigTj
_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluigTj:
    ret

.globl _$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluisTj
_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluisTj:
    ret

.globl _$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__luisTj
_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__luisTj:
    ret

.globl _$s5UIKit15UIMutableTraitsPySbqd__mcAA17UITraitDefinitionRd__Sb5ValueRtd__luisTj
_$s5UIKit15UIMutableTraitsPySbqd__mcAA17UITraitDefinitionRd__Sb5ValueRtd__luisTj:
    ret

// ContentTransition.symbolEffect (overlay emits extension-context mangling).
.globl _$s7SwiftUI17ContentTransitionV12symbolEffect_7optionsACx_7Symbols06SymbolF7OptionsVtAF0cdiF0RzAF0iF0RzlFZ
_$s7SwiftUI17ContentTransitionV12symbolEffect_7optionsACx_7Symbols06SymbolF7OptionsVtAF0cdiF0RzAF0iF0RzlFZ:
    b _$s7SwiftUI17ContentTransitionVAAE12symbolEffect_7optionsACx_7Symbols06SymbolF7OptionsVtAF0cdiF0RzAF0iF0RzlFZ

// ---- Swift 6.2 isolation: forwarders ---------------------------------------
// work/notes/isolation-forwarders.md has the per-symbol derivation (call-site
// EAs in the patched-obs2 binary, and 5.7 callee entries read on device).
// Pattern for the next() family: the 6.2 caller puts the optional-executor
// existential pair in x1/x2 (usually mov x1,#0 / mov x2,#0) and shifts every
// following argument up by two registers; x8 (async frame/indirect result),
// x20 (swiftself) and x22 (callee context) are preserved untouched. Dropping
// a non-nil executor here just resumes on the current executor, which is the
// semantics the pre-isolation APIs had.
//
// TaskGroup.next(isolation:) / TaskGroup.Iterator.next(isolation:)
.globl _$sScG4next9isolationxSgScA_pSgYi_tYaF
_$sScG4next9isolationxSgScA_pSgYi_tYaF:
    mov x1, x3
    b _$sScG4nextxSgyYaF

.globl _$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaF
_$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaF:
    mov x1, x3
    b _$sScG8IteratorV4nextxSgyYaF

// NOTE: AsyncIteratorProtocol dispatch thunk next(isolation:) (…FTj/…FTjTu)
// is intentionally NOT forwarded here: the six stub tail-call sites imply
// live args x4/x5 after the isolation pair, but a live Frida capture of the
// dispatch path showed x3=heap-ptr, x4=0, x5=0x3900, contradicting that
// mapping. See work/notes/isolation-forwarders.md (skipped symbols).

// AsyncStream.Iterator.next(isolation:)
.globl _$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaF
_$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaF:
    mov x1, x3
    b _$sScS8IteratorV4nextxSgyYaF

// ThrowingTaskGroup.next(isolation:) / .Iterator.next(isolation:)
.globl _$sScg4next9isolationxSgScA_pSgYi_tYaKF
_$sScg4next9isolationxSgScA_pSgYi_tYaKF:
    mov x1, x3
    b _$sScg4nextxSgyYaKF

.globl _$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF
_$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF:
    mov x1, x3
    mov x2, x4
    b _$sScg8IteratorV4nextxSgyYaKF

// AsyncThrowingStream.Iterator.next(isolation:)
.globl _$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF
_$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF:
    mov x1, x3
    mov x2, x4
    b _$sScs8IteratorV4nextxSgyYaKF

// withTaskGroup / withThrowingTaskGroup: isolation pair is x3/x4 (zeroed by
// every 6.2 caller); the 5.7 callee entry saves x0, x3, x4, x5 (x1/x2 are
// overwritten/unused), so shift x5->x3, x6->x4, x7->x5. Order matters: x5
// must be copied to x3 before x5 is overwritten with x7.
.globl _$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lF
_$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lF:
    mov x3, x5
    mov x4, x6
    mov x5, x7
    b _$ss13withTaskGroup2of9returning4bodyq_xm_q_mq_ScGyxGzYaXEtYar0_lF

.globl _$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lF
_$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lF:
    mov x3, x5
    mov x4, x6
    mov x5, x7
    b _$ss21withThrowingTaskGroup2of9returning4bodyq_xm_q_mq_Scgyxs5Error_pGzYaKXEtYaKr0_lF

// TaskLocal.withValue(isolation:) (touchlog170, research-pairing-
// networking-gaps �1.3): 6.2 args x0=self, x1=value, x2=operation fn,
// x3=operation ctx, x4/x5=isolation pair (dropped), x6=file len,
// x7=file ptr, line on stack. 5.7 target wants x4=file len, x5=file
// ptr, x6=line. Order: consume x6/x7 before overwriting.
.globl _$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlF
_$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlF:
    mov x4, x6
    mov x5, x7
    ldr x6, [sp]
    b _$ss9TaskLocalC9withValue_9operation4file4lineqd__x_qd__yYaKXESSSutYaKlF

// ---- Tu async-function descriptors -----------------------------------------
// The 6.2 caller reads only the +4 word (frame size) from these imported
// data symbols (`ldr wN,[x8,#4]` then swift_task_alloc), verified at every
// site. Layout mirrors the 5.7 Tu records read on device: {int32 relative
// offset to the function entry, uint32 frameSize} (8 bytes total). Frame
// sizes are the 5.7 equivalents' +4 words read at runtime via Frida from
// libswift_Concurrency (work/notes/isolation-forwarders.md). Placed in
// __text so the relative offset is a same-section assembler constant; the
// records are only ever read.
    .p2align 2

.globl _$sScG4next9isolationxSgScA_pSgYi_tYaFTu
_$sScG4next9isolationxSgScA_pSgYi_tYaFTu:
    .long _$sScG4next9isolationxSgScA_pSgYi_tYaF - .
    .long 80

.globl _$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu
_$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu:
    .long _$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaF - .
    .long 80

.globl _$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu
_$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu:
    .long _$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaF - .
    .long 48

.globl _$sScg4next9isolationxSgScA_pSgYi_tYaKFTu
_$sScg4next9isolationxSgScA_pSgYi_tYaKFTu:
    .long _$sScg4next9isolationxSgScA_pSgYi_tYaKF - .
    .long 80

.globl _$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu
_$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu:
    .long _$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF - .
    .long 96

.globl _$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu
_$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu:
    .long _$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF - .
    .long 64

.globl _$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lFTu
_$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lFTu:
    .long _$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lF - .
    .long 304

.globl _$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lFTu
_$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lFTu:
    .long _$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lF - .
    .long 336

.globl _$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlFTu
_$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlFTu:
    .long _$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlF - .
    .long 128

/* swift_getAtKeyPath / swift_getAtPartialKeyPath logging trampolines.
 * Swift sret convention: x8=out, x0=root, x1=keypath. Save, log via C
 * shim (out, root, kp), restore, tail-jump to real runtime fn ptr. */
.macro KP_TRAMP NAME, LOGFN, REALFN
    .globl _\NAME
_\NAME:
    sub sp, sp, #48
    str x0, [sp, #0]
    str x1, [sp, #8]
    str x8, [sp, #16]
    str x30, [sp, #24]
    mov x2, x1
    ldr x1, [sp, #0]
    ldr x0, [sp, #16]
    ldr x3, [sp, #24]
    bl _\LOGFN
    ldr x0, [sp, #0]
    ldr x1, [sp, #8]
    ldr x8, [sp, #16]
    ldr x30, [sp, #24]
    add sp, sp, #48
    adrp x16, _\REALFN@PAGE
    ldr x16, [x16, _\REALFN@PAGEOFF]
    br x16
.endm
KP_TRAMP swift_getAtPartialKeyPath, compat_logPartialKeyPath, real_getAtPartialKeyPathFn

.globl _swift_getAtKeyPath
_swift_getAtKeyPath:
    sub sp, sp, #48
    str x0, [sp, #0]
    str x1, [sp, #8]
    str x8, [sp, #16]
    str x30, [sp, #24]
    mov x2, x1
    mov x1, x0
    mov x0, x8
    ldr x3, [sp, #24]
    bl _compat_logKeyPath
    ldr x2, [sp, #8]
    ldr x1, [sp, #0]
    ldr x0, [sp, #16]
    bl _compat_tryWalk
    cmp w0, #1
    b.eq 2f
    cmp w0, #-2
    b.eq 3f
    b 1f
2:  ldr x30, [sp, #24]
    add sp, sp, #48
    ret
3:  /* Getter faulted under guard (may hold dispatch_once ulock):
     * zero first result word and return; NEVER fall back. */
    ldr x16, [sp, #16]
    str xzr, [x16]
    ldr x30, [sp, #24]
    add sp, sp, #48
    ret
1:  ldr x0, [sp, #0]
    ldr x1, [sp, #8]
    ldr x8, [sp, #16]
    ldr x30, [sp, #24]
    add sp, sp, #48
    adrp x16, _real_getAtKeyPathFn@PAGE
    ldr x16, [x16, _real_getAtKeyPathFn@PAGEOFF]
    br x16

/* Classic metadata init logging trampolines (passthrough):
 * save x0-x4, log-before, call real, log-after (fieldOffsets). */
.macro INIT_TRAMP NAME, REALFN, IDNUM
    .globl _\NAME
_\NAME:
    sub sp, sp, #112
    str x0, [sp, #0]
    str x1, [sp, #8]
    str x2, [sp, #16]
    str x3, [sp, #24]
    str x4, [sp, #32]
    str x30, [sp, #40]
    str x8, [sp, #64] /* touchlog398: save sret ptr */
    mov x5, x4
    mov x4, x3
    mov x3, x2
    mov x2, x1
    mov x1, x0
    mov x0, #\IDNUM
    bl _compat_logInitBefore
    bl _compat_initSkipReal
    cbz w0, 9f
    mov x0, xzr
    mov x1, xzr
    .if \IDNUM == 2
    ldr x0, [sp, #64]
    bl _compat_writeLayoutSret /* touchlog398: correct TypeLayout sret */
    .endif
    ldr x30, [sp, #40]
    add sp, sp, #112
    ret
9:  ldr x0, [sp, #0]
    ldr x1, [sp, #8]
    ldr x2, [sp, #16]
    ldr x3, [sp, #24]
    ldr x4, [sp, #32]
    adrp x16, _\REALFN@PAGE
    ldr x16, [x16, _\REALFN@PAGEOFF]
    blr x16
    str x0, [sp, #48]
    str x1, [sp, #56]
    ldr x3, [sp, #16]
    ldr x2, [sp, #32]
    ldr x1, [sp, #0]
    mov x0, #\IDNUM
    bl _compat_logInitAfter
    ldr x0, [sp, #48]
    ldr x1, [sp, #56]
    ldr x30, [sp, #40]
    add sp, sp, #112
    ret
.endm
INIT_TRAMP swift_initClassMetadata2, real_initClassMetadata2Fn, 1
INIT_TRAMP swift_initStructMetadata, real_initStructMetadataFn, 2
INIT_TRAMP swift_initEnumMetadataSinglePayload, real_initEnumSinglePayloadFn, 3
INIT_TRAMP swift_initEnumMetadataMultiPayload, real_initEnumMultiPayloadFn, 4
INIT_TRAMP swift_initEnumMetadataSingleCase, real_initEnumSingleCaseFn, 5

