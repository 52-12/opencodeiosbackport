import json, os, plistlib, shutil, struct, zipfile

SRC = r"work\ipa\Payload\OpenCode.app"
OUT = r"work\\patched-obs2"
APP = os.path.join(OUT, "Payload", "OpenCode.app")

missing = json.load(open(r"work\missing.json"))
overlay_found = json.load(open(r"work\overlay_found.json"))

# bundled compatibility dylibs: (install path, local file); exports are auto-detected
SHIMS = [
    ("@executable_path/Frameworks/libiOS16Compat.dylib", r"work\libiOS16Compat.dylib"),
    ("@executable_path/Frameworks/libswiftObservation.dylib", r"work\libswiftObservation.dylib"),
    ("@executable_path/Frameworks/libswiftSwiftUI.dylib", r"work\libswiftSwiftUI.dylib"),
    ("@executable_path/Frameworks/libswiftConcurrencyCompat.dylib", r"work\libswiftConcurrencyCompat.dylib"),
    ("@executable_path/Frameworks/libswiftSynchronizationCompat.dylib", r"work\libswiftSynchronizationCompat.dylib"),
    ("@executable_path/Frameworks/libswiftSymbolsCompat.dylib", r"work\libswiftSymbolsCompat.dylib"),
    ("@executable_path/Frameworks/libswiftUIKitCompat.dylib", r"work\libswiftUIKitCompat.dylib"),
]

TRAITS_SYMS = {
    "_$s5UIKit16UITraitOverridesVMa",
    "_$s5UIKit16UITraitOverridesVAA15UIMutableTraitsAAWP",
    "_$s5UIKit17UITraitDefinitionMp",
    "_$s5UIKit17UITraitDefinitionP10_isPrivateSbvgZTq",
    "_$s5UIKit17UITraitDefinitionP10identifierSSvgZTq",
    "_$s5UIKit17UITraitDefinitionP12defaultValue0E0QzvgZTq",
    "_$s5UIKit17UITraitDefinitionP22affectsColorAppearanceSbvgZTq",
    "_$s5UIKit17UITraitDefinitionP34_defaultValueRepresentsUnspecifiedSbvgZTq",
    "_$s5UIKit17UITraitDefinitionP4nameSSvgZTq",
    "_$s5UIKit17UITraitDefinitionPAAE10_isPrivateSbvgZ",
    "_$s5UIKit17UITraitDefinitionPAAE10identifierSSvgZ",
    "_$s5UIKit17UITraitDefinitionPAAE22affectsColorAppearanceSbvgZ",
    "_$s5UIKit17UITraitDefinitionPAAE34_defaultValueRepresentsUnspecifiedSbvgZ",
    "_$s5UIKit17UITraitDefinitionPAAE4nameSSvgZ",
    "_$s5Value5UIKit17UITraitDefinitionPTl",
    "_$sSo16UIViewControllerC5UIKitE14traitOverridesAC07UITraitE0Vvg",
    "_$sSo16UIViewControllerC5UIKitE14traitOverridesAC07UITraitE0Vvs",
    "_$sSo6UIViewC5UIKitE14traitOverridesAC07UITraitD0Vvg",
    "_$sSo6UIViewC5UIKitE14traitOverridesAC07UITraitD0Vvs",
}

SYMBOLS_SYMS = {
    "_$s7Symbols18RotateSymbolEffectVAA0cD0AAMc",
    "_$s7Symbols18RotateSymbolEffectVACycfC",
    "_$s7Symbols18RotateSymbolEffectVMa",
    "_$s7Symbols19ReplaceSymbolEffectVAA0cD0AAMc",
    "_$s7Symbols19ReplaceSymbolEffectVACycfC",
    "_$s7Symbols19ReplaceSymbolEffectVMa",
    "_$s7Symbols19SymbolEffectOptionsV5speedyACSdFZ",
    "_$s7Symbols19SymbolEffectOptionsV7defaultACvgZ",
    "_$s7Symbols19SymbolEffectOptionsV9repeatingACvgZ",
    "_$s7Symbols19SymbolEffectOptionsVMa",
    "_$s7Symbols25VariableColorSymbolEffectV9iterativeACvg",
    "_$s7Symbols25VariableColorSymbolEffectVAA0dE0AAMc",
    "_$s7Symbols25VariableColorSymbolEffectVACycfC",
    "_$s7Symbols25VariableColorSymbolEffectVMa",
}

SYNC_SYMS = {
    "_$s15Synchronization5MutexVMa",
    "_$s15Synchronization5MutexVMn",
    "_$s15Synchronization5_CellVMa",
    "_$s15Synchronization5_CellVMn",
    "_$s15Synchronization6AtomicVMn",
}

CONCURRENCY_SYMS = {
    "_$sScS10makeStream2of15bufferingPolicyScSyxG6stream_ScS12ContinuationVyx_G12continuationtxm_AG09BufferingE0Oyx__GtFZ",
}

OBS_SYMBOLS = {
    "_$s11Observation04withA8Tracking_8onChangexxyXE_yyYbcyXKtlF",
    "_$s11Observation0A9RegistrarV12withMutation2of7keyPath_q0_x_s03KeyG0Cyxq_Gq0_yKXEtKAA10ObservableRzr1_lF",
    "_$s11Observation0A9RegistrarV6access_7keyPathyx_s03KeyE0Cyxq_GtAA10ObservableRzr0_lF",
    "_$s11Observation0A9RegistrarV6didSet_7keyPathyx_s03KeyF0Cyxq_GtAA10ObservableRzr0_lF",
    "_$s11Observation0A9RegistrarV7willSet_7keyPathyx_s03KeyF0Cyxq_GtAA10ObservableRzr0_lF",
    "_$s11Observation0A9RegistrarVACycfC",
    "_$s11Observation0A9RegistrarVMa",
    "_$s11Observation0A9RegistrarVMn",
    "_$s11Observation10ObservableMp",
}

_REGS = list(range(1, 16)) + list(range(19, 29))
SHIM_SYMBOLS = {
    "___chkstk_darwin",
    "_swift_getTypeByMangledNameInContext",
    "_$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlF",
    "_$ss9TaskLocalC9withValue_9operation9isolation4file4lineqd__x_qd__yYaKXEScA_pSgYiSSSutYaKlFTu",
    "_swift_getTypeByMangledNameInContext2",
    "_swift_getTypeByMangledNameInContextInMetadataState2",
    "_swift_getOpaqueTypeMetadata2",
    "_swift_getOpaqueTypeConformance2",
    "_swift_conformsToProtocol2",
    "_swift_willThrowTypedImpl",
    "_swift_coroFrameAlloc",
    "_swift_task_isCancelledWithFlags",
    "_swift_dynamicCast",
    "_swift_getGenericMetadata",
    "_swift_getAssociatedTypeWitness",
    "_swift_task_deinitOnExecutor",
    "_swift_getExtendedFunctionTypeMetadata",
    "_swift_retain",
    "_swift_release",
    "_swift_task_alloc",
    "_swift_allocObject",
    "_swift_deallocObject",
    "_swift_getAtKeyPath",
    "_swift_getAtPartialKeyPath",
    "_swift_getKeyPath",
    "_swift_task_create",
    "_swift_task_create_common",
    "_swift_once",
    "_swift_getAssociatedConformanceWitness",
    "_swift_getWitnessTable",
    "_swift_conformsToProtocol",
    "_swift_checkMetadataState",
    "_swift_getSingletonMetadata",
    "_swift_beginAccess",
    "_swift_endAccess",
    "_swift_initClassMetadata2",
    "_swift_initStructMetadata",
    "_swift_initEnumMetadataSinglePayload",
    "_swift_initEnumMetadataMultiPayload",
    "_swift_initEnumMetadataSingleCase",
    "_$s7SwiftUI4TextV15foregroundStyleyACxAA05ShapeE0RzlF",
    "_$s7SwiftUI13AnyTransitionVyACxcAA0D0RzlufC",
    "_$s7SwiftUI20GlassEffectContainerV7spacing7contentACyxG12CoreGraphics7CGFloatVSg_xyXEtcfC",
    "_$s7Symbols12SymbolEffectP13configurationAA0bC13ConfigurationVvgTj",
    "_$s7SwiftUI17ContentTransitionV12symbolEffect_7optionsACx_7Symbols06SymbolF7OptionsVtAF0cdiF0RzAF0iF0RzlFZ",
    "_$s5UIKit16UITraitOverridesV6removeyyAA0B10Definition_pXpF",
    "_$s5UIKit16UITraitOverridesV8containsySbAA0B10Definition_pXpF",
    "_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluigTj",
    "_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__SYAERQluisTj",
    "_$s5UIKit15UIMutableTraitsPy5ValueQyd__qd__mcAA17UITraitDefinitionRd__luisTj",
    "_$s5UIKit15UIMutableTraitsPySbqd__mcAA17UITraitDefinitionRd__Sb5ValueRtd__luisTj",
    "_$ss15ContiguousArrayV15reserveCapacityyySiFyXl_Ts5",
    "_$ss15ContiguousArrayV034_makeUniqueAndReserveCapacityIfNotD0yyFyXl_Ts5",
    "_$ss15ContiguousArrayV36_reserveCapacityAssumingUniqueBuffer8oldCountySi_tFyXl_Ts5",
    "_$ss15ContiguousArrayV37_appendElementAssumeUniqueAndCapacity_03newD0ySi_xntFyXl_Ts5",
    "_$ss15ContiguousArrayV12_endMutationyyFyXl_Ts5",
    "_$sSa034_makeUniqueAndReserveCapacityIfNotB0yyFyXl_Ts5",
    "_$sSa37_appendElementAssumeUniqueAndCapacity_03newB0ySi_xntFyXl_Ts5",
    "_$ss12_ArrayBufferV19_getElementSlowPathyyXlSiFyXl_Ts5",
    "_$sSa16_createNewBuffer14bufferIsUnique15minimumCapacity13growForAppendySb_SiSbtFyXl_Ts5",
    "_$ss12_ArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13growForAppendAByxGSb_SiSbtFyXl_Ts5",
    "_$ss22_ContiguousArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13growForAppendAByxGSb_SiSbtFyXl_Ts5",
    "_$sScG4next9isolationxSgScA_pSgYi_tYaF",
    "_$sScG4next9isolationxSgScA_pSgYi_tYaFTu",
    "_$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaF",
    "_$sScG8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu",
    "_$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaF",
    "_$sScS8IteratorV4next9isolationxSgScA_pSgYi_tYaFTu",
    "_$sScg4next9isolationxSgScA_pSgYi_tYaKF",
    "_$sScg4next9isolationxSgScA_pSgYi_tYaKFTu",
    "_$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF",
    "_$sScg8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu",
    "_$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKF",
    "_$sScs8IteratorV4next9isolationxSgScA_pSgYi_tYaq_YKFTu",
    "_$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lF",
    "_$ss13withTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_ScGyxGzYaXEtYas8SendableRzr0_lFTu",
    "_$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lF",
    "_$ss21withThrowingTaskGroup2of9returning9isolation4bodyq_xm_q_mScA_pSgYiq_Scgyxs5Error_pGzYaKXEtYaKs8SendableRzr0_lFTu",
    "_OBJC_CLASS_$_UIGlassEffect",
    "_OBJC_CLASS_$_UIScrollEdgeEffectStyle",
    "_OBJC_CLASS_$_UIScrollEdgeElementContainerInteraction",
    "_OBJC_CLASS_$_UITab",
    "_OBJC_CLASS_$_UITextLoupeSession",
    "_OBJC_CLASS_$_UITextSelectionDisplayInteraction",
    "_OBJC_CLASS_$_UIViewControllerTransition",
}
SHIM_SYMBOLS |= {f"_swift_retain_x{r}" for r in _REGS}
SHIM_SYMBOLS |= {f"_swift_release_x{r}" for r in _REGS}

SWIFTUI_SYMS = {
    "_$s4Body7SwiftUI10TransitionPTl",
    "_$s7SwiftUI10TransitionP012_makeContentC010transitionyAA01_c1_eC0Vz_tFTq",
    "_$s7SwiftUI10TransitionP10propertiesAA0C10PropertiesVvgZTq",
    "_$s7SwiftUI10TransitionP4BodyAC_AA4ViewTn",
    "_$s7SwiftUI10TransitionP4body7content5phase4BodyQzAA22PlaceholderContentViewVyxG_AA0C5PhaseOtFTq",
    "_$s7SwiftUI10TransitionPAAE012_makeContentC010transitionyAA01_c1_eC0Vz_tF",
    "_$s7SwiftUI10TransitionPAAE10propertiesAA0C10PropertiesVvgZ",
    "_$s7SwiftUI24SearchUnavailableContentV11DescriptionVMn",
    "_$s7SwiftUI24SearchUnavailableContentV5LabelVMn",
    "_$s7SwiftUI24SearchUnavailableContentV7ActionsVMn",
    "_$s7SwiftUI15TransitionPhaseO2eeoiySbAC_ACtFZ",
    "_$s7SwiftUI9LazyStateV7StorageO5valueyAEyx_GxcAGmlFWC",
    "_$s7SwiftUI10TransitionMp",
    "_$s7SwiftUI15TransitionPhaseO10isIdentitySbvg",
    "_$s7SwiftUI16GlassButtonStyleVAA09PrimitivedE0AAMc",
    "_$s7SwiftUI16GlassButtonStyleVACycfC",
    "_$s7SwiftUI16GlassButtonStyleVMa",
    "_$s7SwiftUI16GlassButtonStyleVMn",
    "_$s7SwiftUI17OpacityTransitionVAA0D0AAMc",
    "_$s7SwiftUI17OpacityTransitionVACycfC",
    "_$s7SwiftUI17OpacityTransitionVMa",
    "_$s7SwiftUI18IdentityTransitionVAA0D0AAMc",
    "_$s7SwiftUI18IdentityTransitionVACycfC",
    "_$s7SwiftUI18IdentityTransitionVMa",
    "_$s7SwiftUI20DebugReplaceableViewV8_erasingACx_tcAA0E0RzlufC",
    "_$s7SwiftUI20DebugReplaceableViewVAA0E0AAMc",
    "_$s7SwiftUI20DebugReplaceableViewVMa",
    "_$s7SwiftUI20DebugReplaceableViewVMn",
    "_$s7SwiftUI20GlassEffectContainerVMn",
    "_$s7SwiftUI20GlassEffectContainerVyxGAA4ViewAAMc",
    "_$s7SwiftUI21GlassEffectTransitionV11materializeACvgZ",
    "_$s7SwiftUI21GlassEffectTransitionV15matchedGeometryACvgZ",
    "_$s7SwiftUI21GlassEffectTransitionVMa",
    "_$s7SwiftUI21ScrollEdgeEffectStyleV4hardACvgZ",
    "_$s7SwiftUI21ScrollEdgeEffectStyleV4softACvgZ",
    "_$s7SwiftUI21ScrollEdgeEffectStyleVMa",
    "_$s7SwiftUI21ScrollEdgeEffectStyleVMn",
    "_$s7SwiftUI22ContentUnavailableViewV5label11description7actionsACyxq_q0_GxyXE_q_yXEq0_yXEtcfC",
    "_$s7SwiftUI22ContentUnavailableViewVA2A06SearchdC0V5LabelVRszAE11DescriptionVRs_AE7ActionsVRs0_rlE6search4textACyAgiKGSS_tFZ",
    "_$s7SwiftUI22ContentUnavailableViewVMn",
    "_$s7SwiftUI22ContentUnavailableViewVyxq_q0_GAA0E0AAMc",
    "_$s7SwiftUI22PlaceholderContentViewVMn",
    "_$s7SwiftUI22PlaceholderContentViewVyxGAA0E0AAMc",
    "_$s7SwiftUI25GlassProminentButtonStyleVAA09PrimitiveeF0AAMc",
    "_$s7SwiftUI25GlassProminentButtonStyleVACycfC",
    "_$s7SwiftUI25GlassProminentButtonStyleVMa",
    "_$s7SwiftUI25GlassProminentButtonStyleVMn",
    "_$s7SwiftUI4ViewPAAE11glassEffect_2inQrAA5GlassV_qd__tAA5ShapeRd__lF",
    "_$s7SwiftUI4ViewPAAE11glassEffect_2inQrAA5GlassV_qd__tAA5ShapeRd__lFQOMQ",
    "_$s7SwiftUI4ViewPAAE13glassEffectID_2inQrqd__Sg_AA9NamespaceV0F0VtSHRd__s8SendableRd__lF",
    "_$s7SwiftUI4ViewPAAE13glassEffectID_2inQrqd__Sg_AA9NamespaceV0F0VtSHRd__s8SendableRd__lFQOMQ",
    "_$s7SwiftUI4ViewPAAE21glassEffectTransitionyQrAA05GlasseF0VF",
    "_$s7SwiftUI4ViewPAAE21glassEffectTransitionyQrAA05GlasseF0VFQOMQ",
    "_$s7SwiftUI4ViewPAAE16glassEffectUnion2id9namespaceQrqd__Sg_AA9NamespaceV2IDVtSHRd__lF",
    "_$s7SwiftUI4ViewPAAE16glassEffectUnion2id9namespaceQrqd__Sg_AA9NamespaceV2IDVtSHRd__lFQOMQ",
    "_$s7SwiftUI22ContentUnavailableViewVA2A5LabelVyAA4TextVAA5ImageVGRszAGSgRs_AA05EmptyE0VRs0_rlE_06systemH011descriptionACyAjkMGAA18LocalizedStringKeyV_SSAKtcfC",
    "_$s7SwiftUI22ContentUnavailableViewVA2A5LabelVyAA4TextVAA5ImageVGRszAGSgRs_AA05EmptyE0VRs0_rlE_06systemH011descriptionACyAjkMGqd___SSAKtcSyRd__lufC",
    "_$s7SwiftUI12TextRendererMp",
    "_$s7SwiftUI12TextRendererP12sizeThatFits8proposal4textSo6CGSizeVAA16ProposedViewSizeV_AA0C5ProxyVtFTq",
    "_$s7SwiftUI12TextRendererP14displayPaddingAA10EdgeInsetsVvgTq",
    "_$s7SwiftUI12TextRendererP4draw6layout2inyAA0C0V6LayoutV_AA15GraphicsContextVztFTq",
    "_$s7SwiftUI12TextRendererPAA10AnimatableTb",
    "_$s7SwiftUI25_TextRendererViewModifierVMa",
    "_$s7SwiftUI25_TextRendererViewModifierVMn",
    "_$s7SwiftUI25_TextRendererViewModifierVyxGAA0eF0AAMc",
    "_$s7SwiftUI4ViewPAAE21scrollEdgeEffectStyle_3forQrAA06ScrollefG0VSg_AA0E0O3SetVtF",
    "_$s7SwiftUI4ViewPAAE21scrollEdgeEffectStyle_3forQrAA06ScrollefG0VSg_AA0E0O3SetVtFQOMQ",
    "_$s7SwiftUI4ViewPAAE22scrollEdgeEffectHidden_3forQrSb_AA0E0O3SetVtF",
    "_$s7SwiftUI4ViewPAAE22scrollEdgeEffectHidden_3forQrSb_AA0E0O3SetVtFQOMQ",
    "_$s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lF",
    "_$s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lFQOMQ",
    "_$s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___SbyyctSQRd__lF",
    "_$s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___SbyyctSQRd__lFQOMQ",
    "_$s7SwiftUI5GlassV11interactiveyACSbF",
    "_$s7SwiftUI5GlassV4tintyAcA5ColorVSgF",
    "_$s7SwiftUI5GlassV7regularACvgZ",
    "_$s7SwiftUI5GlassV8identityACvgZ",
    "_$s7SwiftUI5GlassVMa",
    "_$s7SwiftUI5GlassVMn",
    "_$s7SwiftUI5ScenePAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lF",
    "_$s7SwiftUI5ScenePAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lFQOMQ",
    "_$s7SwiftUI8BindableV12wrappedValuexvg",
    "_$s7SwiftUI8BindableV14projectedValueACyxGvg",
    "_$s7SwiftUI8BindableVAARlzC11Observation10ObservableRzlE12wrappedValueACyxGx_tcfC",
    "_$s7SwiftUI8BindableVAARlzC11Observation10ObservableRzlEyACyxGxcfC",
    "_$s7SwiftUI8BindableVAARlzClE13dynamicMemberAA7BindingVyqd__Gs24ReferenceWritableKeyPathCyxqd__G_tcluig",
    "_$s7SwiftUI8BindableVMa",
    "_$s7SwiftUI8BindableVMn",
    "_$s7SwiftUI9LazyStateV12wrappedValueACyxGxyXA_tcfC",
    "_$s7SwiftUI9LazyStateV12wrappedValuexvg",
    "_$s7SwiftUI9LazyStateV12wrappedValuexvs",
    "_$s7SwiftUI9LazyStateV14projectedValueAA7BindingVyxGvg",
    "_$s7SwiftUI9LazyStateV7StorageOMa",
    "_$s7SwiftUI9LazyStateV7StorageOMn",
    "_$s7SwiftUI9LazyStateVMa",
    "_$s7SwiftUI9LazyStateVMn",
}

SHIM_SYMS = {
    "@executable_path/Frameworks/libiOS16Compat.dylib": SHIM_SYMBOLS,
    "@executable_path/Frameworks/libswiftObservation.dylib": OBS_SYMBOLS,
    "@executable_path/Frameworks/libswiftSwiftUI.dylib": SWIFTUI_SYMS,
    "@executable_path/Frameworks/libswiftConcurrencyCompat.dylib": CONCURRENCY_SYMS,
    "@executable_path/Frameworks/libswiftSynchronizationCompat.dylib": SYNC_SYMS,
    "@executable_path/Frameworks/libswiftSymbolsCompat.dylib": SYMBOLS_SYMS,
    "@executable_path/Frameworks/libswiftUIKitCompat.dylib": TRAITS_SYMS,
}

# libs with no system implementation; make the load weak and their imports weak
MISSING_DYLIBS = {
    "/usr/lib/swift/libswiftObservation.dylib",
    "/usr/lib/swift/libswiftSynchronization.dylib",
    "/System/Library/Frameworks/_LocationEssentials.framework/_LocationEssentials",
    "/System/Library/Frameworks/Symbols.framework/Symbols",
    "/usr/lib/swift/libswift_DarwinFoundation1.dylib",
    "/usr/lib/swift/libswift_DarwinFoundation2.dylib",
}

def align8(n):
    return (n + 7) & ~7

def _alignup(n, a):
    return (n + a - 1) & ~(a - 1)

def cmd_iter(raw, ncmds, sizeofcmds, header_size=32):
    off = header_size
    end = header_size + sizeofcmds
    while off < end:
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        yield off, cmd, cmdsize
        if cmdsize == 0:
            break
        off += cmdsize

def dylib_name(raw, off):
    no = struct.unpack_from("<I", raw, off + 8)[0]
    start = off + no
    end = raw.index(0, start)
    return raw[start:end].decode()

# Direct code patches applied to the main binary: (file VA, replacement bytes)
# sub_101128994 = SystemActionInbox synchronous send path that traps on 5.7
# (inlined Mutex/Optional witness layout mismatch). RET = drop the send.
BIN_PATCHES = [
    # (EE8-family retargeting touchlog71/73/76 all regressed:
    # context semantics misunderstood at each site. Handler
    # fault-only translations in compat.c retained. See notes.)
    # Diagnostic probe (touchlog113): BRK #0x1594 at sub_101A159C4 entry
    # (SharedKey helper). compat.c handler logs X5/X6 + FP chain on
    # null-interest, emulates the overwritten `SUB SP,SP,#0x140`, resumes.
    (0x101A159C4, bytes.fromhex("80b222d4")),
    # Loop break (touchlog152, research-159c4-loop.md patch A):
    # sub_101A02500 entry `str x28,[sp,#-0x60]!` -> `ret`. 02500's
    # walker/EE8 dispatch is the fault source feeding the compat
    # FP-abandon cascade + SwiftUI re-invocation loop; immediate ret
    # returns stable entry x0 and preserves callee-saved regs for all
    # 4 callers. A/B against touchlog151 (spin/walk deaths).
    (0x101A02500, bytes.fromhex("c0035fd6")),
    # Patch B (touchlog153, research-159c4-loop.md): `cbz x25` at
    # 0x1A15AB4 -> nop. With A active, 159C4's cbz arm (accessor
    # 048E0/getWitnessTable/0FD78) aborts inside libswiftCore; forcing
    # fallthrough returns the stable entry triple (x19,x22,x23) after
    # cleanup bl 15CB4. A/B touchlog152 (SIGABRT at 1170c40 chain).
    (0x101A15AB4, bytes.fromhex("1f2003d5")),
    # Diagnostic probe (touchlog183): BRK at BEDAC entry (0x19bedac,
    # DictionaryStorage resize for CachedValues). compat.c handler
    # logs swiftself x20 + *x20 (storage ptr), emulates overwritten
    # `stp x28,x27,[sp,#-0x60]!`, resumes.
    (0x1019BEDAC, bytes.fromhex("c07b21d4")),
    # touchlog275: Dictionary insert temp-destroy tails skip.
    # 0x19bb7a8 `b 0x19bb82c` (destroy wrapper) -> `b 0x19bb830`
    # (insert epilogue); 0x19bb81c `bl wrapper` -> nop. Wrapper
    # 0x1884180 canonical-meta resolution on pattern meta-global
    # fetches DSC garbage (seg258/269 final fault). Temp inline
    # copies leak (retain-safe) instead of corrupting.
    (0x1019BB7A8, bytes.fromhex("22000014")),
    (0x1019BB81C, bytes.fromhex("1f2003d5")),
    # touchlog278: same destroy-tail wrapper bl at sibling insert
    # variants (0x19bb718/940/950/f60) -> nop (temp copies leak).
    (0x1019BB718, bytes.fromhex("1f2003d5")),
    (0x1019BB940, bytes.fromhex("1f2003d5")),
    (0x1019BB950, bytes.fromhex("1f2003d5")),
    (0x1019BBF60, bytes.fromhex("1f2003d5")),
    # touchlog392: brk probes at 190e558/18e508c entries + blr copy
    # sites (initWithCopy witnesses). compat.c PROBE392 tier logs
    # VWT size/witness and emulates stp/blr.
    (0x10190E558, bytes.fromhex("002427d4")),
    (0x10190E608, bytes.fromhex("002427d4")),
    (0x10190E61C, bytes.fromhex("002427d4")),
    (0x1018E508C, bytes.fromhex("002427d4")),
    (0x1018E513C, bytes.fromhex("002427d4")),
    (0x1018E5150, bytes.fromhex("002427d4")),
    # touchlog393: tail probes (ldrsw offset / ret / post-return mov)
    (0x1018E51C0, bytes.fromhex("002427d4")),
    (0x1018E51F8, bytes.fromhex("002427d4")),
    (0x10190E94C, bytes.fromhex("002427d4")),
    # touchlog401: take-into-B1 redirect + copyback mov
    (0x1018E51AC, bytes.fromhex("002427d4")),
    (0x1018E51B0, bytes.fromhex("002427d4")),
    (0x1018E5140, bytes.fromhex("002427d4")),  # touchlog403 copyback point
    (0x10190E6B4, bytes.fromhex("002427d4")),  # touchlog406: 190e558 ret shadow probe
    (0x10190E620, bytes.fromhex("002427d4")),  # touchlog422: bufA copyback point
    (0x1018F57D0, bytes.fromhex("002427d4")),  # touchlog424: C2 completer entry probe
    (0x1000B7BB4, bytes.fromhex("002427d4")),  # touchlog425: State-copy witness ldur rescue
    (0x10190B57C, bytes.fromhex("002427d4")),  # touchlog426: populate entry probe
    (0x1018F1770, bytes.fromhex("002427d4")),  # touchlog427: 174c disp guard
    (0x1018F17A8, bytes.fromhex("002427d4")),  # touchlog427: 174c blr redirect
    (0x1018F17AC, bytes.fromhex("002427d4")),  # touchlog427: 174c copyback
    (0x10190B6E0, bytes.fromhex("002427d4")),  # touchlog432: populate Core.didSet blr rescue
    (0x1018F618C, bytes.fromhex("002427d4")),  # touchlog439: C2->18e508c call redirect
    (0x1018F6190, bytes.fromhex("002427d4")),  # touchlog439: C2 copyback point
    # touchlog520 (slayout.md P1-P3): WindowAppFeature<tau> template
    # VWT size/stride 0 -> 0xb08 (S 0xa08 + 2xDependency 0x80), flags
    # clear Incomplete. Uncompleted pattern readers see concrete size;
    # completed clones overwrite. Single-tau (AppFeature) evidence.
    (0x101EE9E90, bytes.fromhex("080b000000000000")),
    (0x101EE9E98, bytes.fromhex("080b000000000000")),
    (0x101EE9EA0, bytes.fromhex("07000300ffffff7f")),
]

def patch_macho(path, force_weak, overlays):
    raw = bytearray(open(path, "rb").read())
    if os.path.basename(path) == "OpenCode" and BIN_PATCHES:
        _nc, _sc = struct.unpack_from("<II", raw, 16)
        _segs = []
        for _off, _cmd, _cs in cmd_iter(raw, _nc, _sc):
            if _cmd == 0x19:  # LC_SEGMENT_64: vmaddr@+24, fileoff@+40, vmsize@+32
                _segs.append(struct.unpack_from("<QQQ", raw, _off + 24))
        for _va, _bytes in BIN_PATCHES:
            for _vmaddr, _vmsize, _foff in _segs:
                if _vmaddr <= _va < _vmaddr + _vmsize:
                    _o = _foff + (_va - _vmaddr)
                    print(f"binpatch VA {hex(_va)} -> fileoff {hex(_o)}: {raw[_o:_o+4].hex()} -> {_bytes.hex()}")
                    raw[_o:_o+len(_bytes)] = _bytes
                    break
    magic = struct.unpack_from("<I", raw, 0)[0]
    if magic != 0xFEEDFACF:
        print("skip (not arm64 mach-o)", path, hex(magic))
        return
    ncmds, sizeofcmds = struct.unpack_from("<II", raw, 16)
    cmds = list(cmd_iter(raw, ncmds, sizeofcmds))

    # existing dylib ordinal by path
    ordinal_by_path = {}
    dylib_count = 0
    for off, cmd, cmdsize in cmds:
        if cmd == 0x19:  # LC_SEGMENT_64: clear SG_READ_ONLY on __DATA_CONST for iOS 16 ObjC
            segname = raw[off+8:off+24].rstrip(b"\0").decode()
            if segname == "__DATA_CONST":
                flags = struct.unpack_from("<I", raw, off + 68)[0]
                struct.pack_into("<I", raw, off + 68, flags & ~0x10)
            if segname == "__DATA" and os.path.basename(path) == "OpenCode":
                # Rename the app's zeroed __swift56_hooks section to
                # __swift57_hooks: 5.7 runtime reads hooks from main
                # executable __DATA,__swift57_hooks (CompatibilityOverride).
                # compat constructor fills slots at runtime (Phase 1).
                _nsects = struct.unpack_from("<I", raw, off + 64)[0]
                for _si in range(_nsects):
                    _soff = off + 72 + _si * 80
                    _sect = raw[_soff:_soff+16].rstrip(b"\0").decode()
                    if _sect == "__swift56_hooks":
                        _size = struct.unpack_from("<Q", raw, _soff + 40)[0]
                        assert _size >= 0xB0, f"hooks section too small {_size}"
                        raw[_soff:_soff+16] = b"__swift57_hooks\0"
                        print(f"hooks: renamed __swift56_hooks -> __swift57_hooks (size {hex(_size)})")
        if cmd in (0xC, 0x8000001F, 0x80000018, 0x20, 0x80000023):
            dylib_count += 1
            ordinal_by_path[dylib_name(raw, off)] = dylib_count

    # add overlay load commands into the header padding
    insert_off = 32 + sizeofcmds
    added = 0
    rebind = {}
    for base_lib, cand, found in overlays:
        p = cand.encode() + b"\0"
        cmdsize = align8(24 + len(p))
        if insert_off + cmdsize > 0x4000:
            raise RuntimeError("no header space for overlay " + cand)
        struct.pack_into("<IIIIII", raw, insert_off, 0xC, cmdsize, 24, 2, 0, 0)
        raw[insert_off+24:insert_off+24+len(p)] = p
        insert_off += cmdsize
        added += 1
        new_ord = dylib_count + added
        for sym in found:
            macho_sym = "_" + sym
            rebind[macho_sym] = new_ord

    compat_ord = None
    for install_path, local in SHIMS:
        p = install_path.encode() + b"\0"
        cmdsize = align8(24 + len(p))
        if insert_off + cmdsize > 0x4000:
            raise RuntimeError("no header space for shim " + install_path)
        struct.pack_into("<IIIIII", raw, insert_off, 0xC, cmdsize, 24, 2, 0, 0)
        raw[insert_off+24:insert_off+24+len(p)] = p
        insert_off += cmdsize
        added += 1
        new_ord = dylib_count + added
        if install_path.endswith("libiOS16Compat.dylib"):
            compat_ord = new_ord
        for sym in SHIM_SYMS[install_path]:
            rebind[sym] = new_ord
    struct.pack_into("<II", raw, 16, ncmds + added, sizeofcmds + (insert_off - (32 + sizeofcmds)))

    # patch chained fixups: weak imports + overlay rebinds
    # Formats: 1=4B (ord8, weak@8, name@9), 2=8B (same low word + addend),
    # 3=16B (ord16, weak@16, name@32 + u64 addend). See notes/macho-patching.md §1.3.
    weak_count = 0
    rebound = 0
    matched = set()
    for off, cmd, cmdsize in cmds:
        if cmd == 0x80000034:  # LC_DYLD_CHAINED_FIXUPS
            dataoff, datasize = struct.unpack_from("<II", raw, off + 8)
            (_ver, _starts, imports_off, symbols_off, imports_count,
             imports_format, _sformat) = struct.unpack_from("<7I", raw, dataoff)
            assert _sformat == 0, "compressed symbols pool unsupported"
            if imports_format == 1:
                entry_size = 4
            elif imports_format == 2:
                entry_size = 8
            elif imports_format == 3:
                entry_size = 16
            else:
                raise RuntimeError(f"unknown imports_format {imports_format}")
            for i in range(imports_count):
                eoff = dataoff + imports_off + entry_size * i
                if imports_format == 3:
                    bind = struct.unpack_from("<Q", raw, eoff)[0]
                    nameoff = (bind >> 32) & 0xFFFFFFFF
                    weak_bit = 1 << 16
                    ord_mask = 0xFFFF
                else:
                    bind = struct.unpack_from("<I", raw, eoff)[0]
                    nameoff = bind >> 9
                    weak_bit = 1 << 8
                    ord_mask = 0xFF
                sstart = dataoff + symbols_off + nameoff
                send = raw.index(0, sstart)
                name = raw[sstart:send].decode()
                changed = False
                if name in rebind:
                    new_ord = rebind[name]
                    if imports_format != 3:
                        assert 0 <= new_ord <= 240, f"ordinal {new_ord} out of format1/2 range"
                    bind = (bind & ~ord_mask) | new_ord
                    matched.add(name)
                    rebound += 1
                    changed = True
                if name in force_weak and not (bind & weak_bit):
                    bind |= weak_bit
                    weak_count += 1
                    changed = True
                if changed:
                    if imports_format == 3:
                        struct.pack_into("<Q", raw, eoff, bind)
                    else:
                        struct.pack_into("<I", raw, eoff, bind & 0xFFFFFFFF)
    # --- static-bind __swift57_hooks slots (getTypeByMangledName caching) ---
    # The 5.7 runtime caches hook slots via swift_once on first wrapper
    # call, which happens during dyld init BEFORE our compat constructor
    # fills them (slot68 never fires). Write chained-fixup bind words into
    # the section at build time so dyld binds them at load.
    # Payload is relocated by insertion at the code-signature offset:
    # imports have no slack (gap_to_symbols == 0), so 2 entries + names
    # require growing the payload by 8 + len(names) bytes.
    if os.path.basename(path) == "OpenCode" and compat_ord is not None:
        def _u32(o): return struct.unpack_from("<I", raw, o)[0]
        def _u64(o): return struct.unpack_from("<Q", raw, o)[0]
        assert compat_ord <= 240, f"compat ordinal {compat_ord} too large for fmt1"
        chain_at = chain_sz = sig_at = sig_sz = None
        chain_lc = sig_lc = le_lc = None
        seg_idx = -1
        data_seg = None
        hooks_sec = None
        for _off, _cmd, _cs in cmds:
            if _cmd == 0x80000034:
                chain_at, chain_sz = struct.unpack_from("<II", raw, _off + 8)
                chain_lc = _off
            elif _cmd == 0x1D:
                sig_at, sig_sz = struct.unpack_from("<II", raw, _off + 8)
                sig_lc = _off
            elif _cmd == 0x19:
                seg_idx += 1
                _segname = raw[_off+8:_off+24].rstrip(b"\0").decode()
                if _segname == "__LINKEDIT":
                    le_lc = _off
                    le_vmaddr, le_vmsize, le_fileoff, le_filesize = \
                        struct.unpack_from("<QQQQ", raw, _off + 24)
                elif _segname == "__DATA":
                    data_seg = (seg_idx,) + struct.unpack_from("<QQQQ", raw, _off + 24)
                    _nsects = _u32(_off + 64)
                    for _si in range(_nsects):
                        _so = _off + 72 + _si * 80
                        if raw[_so:_so+16].rstrip(b"\0") == b"__swift57_hooks":
                            hooks_sec = (struct.unpack_from("<Q", raw, _so+32)[0],
                                         _u64(_so+40), _u32(_so+48))
        assert chain_at is not None and sig_at is not None and le_lc is not None \
            and data_seg is not None and hooks_sec is not None, "static-hooks: missing LCs/section"
        (_ver, _starts, _imp_off, _sym_off, _imp_count,
         _imp_fmt, _sf) = struct.unpack_from("<7I", raw, chain_at)
        assert _imp_fmt == 1, f"static-hooks: imports_format {_imp_fmt} != 1"
        _seg_idx, _vmaddr, _vmsize, _fileoff, _filesize = data_seg
        _seg_count = _u32(chain_at + _starts)
        _rel = _u32(chain_at + _starts + 4 + _seg_idx * 4)
        _sbase = chain_at + _starts + _rel
        _page_size, _ptr_fmt = struct.unpack_from("<HH", raw, _sbase + 4)
        _page_count = struct.unpack_from("<H", raw, _sbase + 20)[0]
        assert _ptr_fmt == 6, f"static-hooks: pointer_format {_ptr_fmt} != 6 (64_OFFSET)"
        _hooks_va = hooks_sec[0]
        _page = (_hooks_va - _vmaddr) // _page_size
        _page_va = _vmaddr + _page * _page_size
        _ps_off = _sbase + 22 + _page * 2
        _ps = struct.unpack_from("<H", raw, _ps_off)[0]
        _slot58 = _hooks_va + 0x58
        _slot68 = _hooks_va + 0x68
        def _va2fo(va): return _fileoff + (va - _vmaddr)
        # walk page chain to find prev/next around the slots
        _prev = None
        _next_node = None
        if _ps != 0xFFFF:
            _addr = _page_va + _ps
            for _step in range(100000):
                _w = _u64(_va2fo(_addr))
                _nxt = (_w >> 51) & 0xFFF
                if _addr < _slot58:
                    _prev = _addr
                elif _addr >= _slot68 + 8:
                    _next_node = _addr
                    break
                if _nxt == 0:
                    break
                _addr += _nxt * 4
                assert _addr < _page_va + _page_size, "static-hooks: chain overruns page"
        # In-place expansion (TrollStore rebuilds LINKEDIT and breaks
        # payload relocation): ONE short-named import ("_h1" alias of the
        # getTypeByMangledName hook) for slot68 only (slot58 already works
        # via constructor fill). Growth = 4B entry + 4B name = 8B, exactly
        # the measured payload tail slack. No LC changes.
        _payload = bytearray(raw[chain_at:chain_at + chain_sz])
        _imp_end = _imp_off + _imp_count * 4
        _name = b"_1\0"
        _last_nz = max(i for i, b in enumerate(_payload) if b)
        _pool_end = _last_nz + 1
        assert chain_sz - _pool_end >= 8, \
            f"static-hooks: payload slack {chain_sz - _pool_end} < 8"
        _new_payload = _payload[:_imp_end] + b"\0" * 4 + _payload[_imp_end:]
        struct.pack_into("<I", _new_payload, 16, _imp_count + 1)
        struct.pack_into("<I", _new_payload, 12, _sym_off + 4)
        # +5: skip previous string's NUL terminator (at _pool_end+4 after
        # shift) — overwriting it corrupts that import's name (dyld abort).
        _name_rel = _pool_end + 5  # payload-relative after shift
        _new_payload[_name_rel:_name_rel + len(_name)] = _name
        _nameoff = _name_rel - (_sym_off + 4)
        struct.pack_into("<I", _new_payload, _imp_end,
                         (_nameoff << 9) | compat_ord)
        raw[chain_at:chain_at + chain_sz] = _new_payload[:chain_sz]
        # splice slot68 only (DYLD_CHAINED_PTR_64_OFFSET bind: bind@63, next@51, ordinal@0)
        def _bindword(ordinal, nxt):
            return (1 << 63) | (nxt << 51) | ordinal
        _w2_next = ((_next_node - _slot68) // 4) if _next_node else 0
        struct.pack_into("<Q", raw, _va2fo(_slot68), _bindword(_imp_count, _w2_next))
        if _prev is not None:
            _po = _va2fo(_prev)
            _pw = _u64(_po)
            _pw = (_pw & ~(0xFFF << 51)) | (((_slot68 - _prev) // 4) << 51)
            struct.pack_into("<Q", raw, _po, _pw)
        else:
            struct.pack_into("<H", raw, _ps_off, _slot68 - _page_va)
        print(f"static-hooks: slot68 bound to import {_imp_count} (_1, "
              f"compat ord {compat_ord}), in-place +8B")
    open(path, "wb").write(raw)
    print(os.path.basename(path), "overlays+", added, "rebound", rebound, "weak imports", weak_count)
    if os.path.basename(path) == "OpenCode":
        unmatched = sorted(set(rebind) - matched)
        if unmatched:
            print(f"WARNING unmatched rebind symbols ({len(unmatched)}):", unmatched[:20])

def build_overlays():
    out = []
    for base_lib, r in overlay_found.items():
        if r and r["found"]:
            out.append((base_lib, r["cand"], set(r["found"])))
    return out

def build_force_weak(overlays):
    resolved = set()
    for _, _, found in overlays:
        resolved |= found
    out = set()
    for lib, r in missing.items():
        if not r["missing"]:
            continue
        for s in r["missing"]:
            if s not in resolved:
                out.add("_" + s)
    return out

def patch_plist(path):
    d = plistlib.load(open(path, "rb"))
    d["MinimumOSVersion"] = "16.1"
    plistlib.dump(d, open(path, "wb"))

if os.path.exists(OUT):
    shutil.rmtree(OUT)
os.makedirs(APP)
shutil.copytree(SRC, APP, dirs_exist_ok=True)
shutil.rmtree(os.path.join(APP, "PlugIns"), ignore_errors=True)
os.makedirs(os.path.join(APP, "Frameworks"), exist_ok=True)
for install_path, local in SHIMS:
    shutil.copy2(local, os.path.join(APP, "Frameworks", os.path.basename(install_path)))

for root, dirs, files in os.walk(APP):
    if "Info.plist" in files:
        try:
            patch_plist(os.path.join(root, "Info.plist"))
        except Exception as e:
            print("plist fail", root, e)

overlays = build_overlays()
print("overlays:", [(b, c, len(f)) for b, c, f in overlays])

# patch load commands on the main binary before computing force_weak
# first pass: weak-link missing dylibs
raw = bytearray(open(os.path.join(APP, "OpenCode"), "rb").read())
ncmds, sizeofcmds = struct.unpack_from("<II", raw, 16)
for off, cmd, cmdsize in list(cmd_iter(raw, ncmds, sizeofcmds)):
    if cmd in (0xC, 0x8000001F, 0x80000018, 0x20, 0x80000023):
        if dylib_name(raw, off) in MISSING_DYLIBS:
            struct.pack_into("<I", raw, off, 0x80000018)
open(os.path.join(APP, "OpenCode"), "wb").write(raw)

force_weak = build_force_weak(overlays)
print("force weak:", len(force_weak))
for p in [os.path.join(APP, "OpenCode"), os.path.join(APP, "Frameworks/WebRTC.framework/WebRTC")]:
    if os.path.exists(p):
        patch_macho(p, force_weak, overlays if p.endswith("OpenCode") else [])

ipa = r"work\\OpenCode-1.0.2-ios16.1-final.ipa"
if os.path.exists(ipa):
    os.remove(ipa)
with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    for root, dirs, files in os.walk(OUT):
        for f in files:
            full = os.path.join(root, f)
            zip_rel = os.path.relpath(full, OUT)
            z.write(full, zip_rel)
print("wrote", ipa, os.path.getsize(ipa))
