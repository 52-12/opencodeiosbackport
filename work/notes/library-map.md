# OpenCode iOS binary — library / import map (iOS 16.1 backport inventory)

Date: 2026-12-10 (local-file inventory only; no device use, no repo modifications)
Method: python3/struct Mach-O parsing (LC_LOAD_DYLIB / LC_LOAD_WEAK_DYLIB /
LC_BUILD_VERSION / LC_SYMTAB / LC_DYLD_CHAINED_FIXUPS imports table) over the
stock and patched binaries, cross-checked against `work/missing.json`
(dlsym-on-16.1 census, 939 missing) and `work/overlay_found.json`.
Ordinals below are dyld chained-fixup ordinals (1-based, LC order excluding
LC_ID_DYLIB and LC_RPATH — `work/patch.py:392-394` uses the same rule).

## 0. Artefacts examined (and what is *not* there)

| Artefact | Size | Identity (sha256[:16]) | Notes |
|---|---|---|---|
| `work/ipa/Payload/OpenCode.app/OpenCode` (stock) | 36,178,736 | `36a7279a43f57ff2` | arm64e (cpu SUBTYPE 0 = arm64e), EXECUTE, 98 LCs |
| `work/patched-obs2/Payload/OpenCode.app/OpenCode` | 36,178,736 (same size) | `62382e2562b3cde1` | only patched main binary present; = `patch.py` OUT (`work/patch.py:4`) |
| `work/patched/Payload/OpenCode.app/`, `work/patched-final/...` | — | — | **IDA databases only** (`.id0/.id1/.nam/…`, no `OpenCode` binary; `patched-final` has a 511 MB `.i64`). Do not treat as patched variants. |
| `work/ipa/.../Frameworks/WebRTC.framework/WebRTC` | 12,525,904 | `b9035c6c4d5a93f1` | dylib, minos 12.0 / sdk 26.5 |
| patched-obs2 `Frameworks/WebRTC` | 12,525,904 | `ba6bc133fc6f9cbc` | differs (patch.py also patches WebRTC: `patch.py:660-662`) |
| `work/libiOS16Compat.dylib` ≡ patched-obs2 `Frameworks/libiOS16Compat.dylib` | 4,132,640 | identical | likewise all 7 SHIMS byte-identical between `work/*.dylib` and patched-obs2 Frameworks |
| `compat/compat.c` (repo) | 7,666 lines, 312,562 B | — | may be *ahead* of the bundled dylib (dylib contains `kpGetterPhase`/`PATMETA` strings, i.e. ≥ touchlog232 era, but exact level unlabelled; device build is authoritative — `work/notes/status-touchlog104.md:822-823`) |

Stock vs patched main header deltas: 98 → 110 LCs (+5 system overlays,
+7 compat SHIMS — `patch.py:400-428`), sizeofcmds 10616 → 11520,
chained imports 6412 → 6413 (the extra one is the `_1` static-hooks alias,
`patch.py:565-595`), weak binds 195 → 861.

## 1. Build-version commands (Swift version skew)

| Binary | LC_BUILD_VERSION | Tool record | Meaning |
|---|---|---|---|
| Stock OpenCode | platform iOS (2), **minos 26.0.0, sdk 27.2.0** | tool 3 = **ld 27106.1** (not swiftc) | Built with Xcode 27.2 / iOS 26 SDK (corroborated: `status-touchlog104.md:680-684` — app 1.0.2 build 769, DTXcode 27.2, Project.swift iOS 26.0 minimum, Swift 6) |
| patched-obs2 OpenCode | unchanged (minos 26.0 / sdk 27.2) | unchanged | patch.py does **not** rewrite LC_BUILD_VERSION; only Info.plist `MinimumOSVersion=16.1` (`patch.py:624-627`). Dyld-sdk spoof was investigated and ruled out as a no-op (`status-touchlog104.md:243-244,613-614`) |
| WebRTC.framework | minos 12.0.0, sdk 26.5.0 | ld 24.0.0 | old deployment target; its risks are API-level, not minos |
| All compat dylibs (libiOS16Compat + 6 overlays) | **minos 16.0.0, sdk 16.2.0** | ld 951.9.0 | built against 16.x SDK (device: `/var/jb/usr/share/SDKs/iPhoneOS.sdk`, `work/notes/debug-tools.md:89-99`) |

**There is no LC_VERSION_MIN_IPHONEOS and no swiftc tool record in the stock
binary** — Swift version must be inferred from symbols. Evidence for
**Swift 6.2-compiled app on Swift 5.7.1 device runtime**:

- Device side: compat dylibs link `libswiftCore`/`libswift_Concurrency`
  with current_version **5.7.1** (from the 16.1 SDK `.tbd`s,
  `debug-tools.md:93-94`); version map Swift 5.7 ↔ iOS 16.0
  (`work/notes/swift-abi-diffs.md:74-88`).
- App side: the 5.9 signed-descriptor `*2` family
  (`swift_getTypeByMangledNameInContext2`, `…InMetadataState2`,
  `swift_getOpaqueTypeMetadata2`, `…Conformance2`, `swift_conformsToProtocol2`),
  `swift_getExtendedFunctionTypeMetadata`, `swift_willThrowTypedImpl`,
  `swift_coroFrameAlloc`, `swift_task_isCancelledWithFlags`,
  `swift_retain/release_xN` (25 register variants),
  `swift_runtimeSupportsNoncopyableTypes`, plus Swift 6.2 `isolation:`
  APIs (`next(isolation:)`, `withTaskGroup(…isolation:…)`,
  `TaskLocal.withValue(…isolation:…)`) — §3 below; full dating in
  `swift-abi-diffs.md:24-37,389-504`.
- Segments/sections: `__swift56_hooks` (0xb0 B, all-zero) in stock →
  renamed `__swift57_hooks` by patcher (`patch.py:378-391`); ~16
  `__swift5_*` metadata sections (typeref 0xfd8ca B largest);
  `LC_DYLD_CHAINED_FIXUPS` present (payload 0x54a40 B, imports_format=1,
  pointer_format=6 DYLD_CHAINED_PTR_64_OFFSET) — this is what makes
  offline ordinal rebinding possible (`patch.py:431-483`, `work/notes/macho-patching.md:57-217`).

## 2. Linked libraries (stock: 79 = 69 LC_LOAD + 10 LC_LOAD_WEAK, + 1 LC_RPATH)

Categories: **(a)** system frameworks present/loadable on iOS 16.1,
**(b)** Swift runtime overlays (`/usr/lib/swift/libswift*.dylib`),
**(c)** app-bundled, **(d)** compat-provided (patched only).
"Missing" = symbols not found by dlsym in that library's own image on the
16.1 device (`work/missing.json`); 0 = fully present on 16.1.

### 2.1 (c) App-bundled

| Ord | Library | LC | cur | Binds | Missing on 16.1 |
|---|---|---|---|---|---|
| 1 | `@rpath/WebRTC.framework/WebRTC` | LOAD | 0.0.0 | 10 (9 `OBJC_CLASS_$_RTC*` + 1) | what WebRTC itself needs is in its own LC list (16 system libs, incl. VideoToolbox/CoreVideo/CoreAudio not linked by main; minos 12.0). Exports 201 symbols (145 ObjC classes/metaclasses + RTC* C). Patched in place by patch.py (`patch.py:660-662`) |

The app bundle also carries 3 resource bundles only
(`swift-composable-architecture_…bundle`, `swift-sharing_Sharing.bundle`,
`SwiftMath_SwiftMath.bundle` — no code dylibs) and PlugIns that patch.py
**deletes** (`patch.py:633` — notification/share extensions dead by design).

### 2.2 (a) System frameworks/dylibs — 49 (ord 2–50)

Fully present on 16.1 (0 missing; binds = stock chained imports):

`Foundation` (847, cur 5027.1.8 — but see partial note below),
`libobjc.A` (65), `libSystem.B` (100), `AVKit` (1), `AudioToolbox` (3),
`Combine` (187), `CoreFoundation` (21), `CoreHaptics` (15),
`CoreMedia` (3), `CoreSpotlight` (5), `CoreText` (19), `CoreTransferable` (23),
`GameController` (1), `ImageIO` (20), `Intents` (4), `JavaScriptCore` (1),
`LocalAuthentication` (1), `Metal` (2), `MetalKit` (2), `OSLog` (2),
`Photos` (11), `QuartzCore` (31), `QuickLook` (1), `Security` (18),
`UserNotifications` (5), `WidgetKit` framework image itself (see partial),
`_AppIntents_SwiftUI` (8), `_AppIntents_UIKit` (1), `_PhotosUI_SwiftUI` (20),
`libc++.1` (0 binds — load-only, see §2.5), `AVFAudio`*, `AVFoundation`*,
`CoreGraphics`*, `CoreMotion` (1), `CryptoKit`*, `MapKit`*,
`MediaAccessibility`*, `Network`*, `PhotosUI`*, `WebKit`*,
`ActivityKit`*, `AppIntents`*, `Charts`*, `MetricKit`*, `Speech`*,
`SwiftUI`*, `UIKit`*, `Symbols`†, `_LocationEssentials`†
(* = partial, † = absent framework; details in 2.3/2.4).

Not linked at all (verified absent from LC list): **BackgroundTasks,
StoreKit** — 0 imports; nothing to shim (`runtime-risks.md:378` agrees).

### 2.3 (a-partial) System frameworks that load on 16.1 but lack post-16 symbols

| Framework (ord) | Binds | Missing | What is missing (evidence) |
|---|---|---|---|
| SwiftUI (40) | 2170 | **398** | iOS 17/18/26 SwiftUI: Glass/`glassEffect*`, `TextRenderer`, `ContentUnavailableView` conveniences, `Bindable`/`LazyState` (Observation-backed), `onChange(of:initial:)` 2-arg form, Transition phase, `ScrollEdgeEffectStyle` — `runtime-risks.md:91-399`, `next-hazards.md` N2/N8 |
| UIKit (42) | 398 | **173** | iOS 17 trait system (`UITraitDefinition`/`UITraitOverrides`/`traitOverrides`), `UIGlassEffect`/`UITab`/scroll-edge/text-loupe classes, `UIMutableTraits` subscript thunks — `next-hazards.md` N6/N9 |
| Foundation (2) | 847 | 7 | `AttributedString.CharacterView` index/count, `Date >=/< =`, `String.data(using:allowLossyConversion:)` (`pairing-risks.md:434-444`) |
| AppIntents (9) | 200 | 29 | iOS 17/18/26 intent-definition metadata (protocol witnesses system never dispatches on 16.1) (`runtime-risks.md:390`) |
| CoreGraphics (14) | 113 | 23 | Swift-overlay extensions (`CGPathFillRule`, CGContext/CGPath methods) — all C APIs present; **all 23 found in system `libswiftCoreGraphics` overlay** |
| Network (32) | 19 | 19 | entire Swift overlay (`NWPathMonitor`×7, `NWPath`×8, `NWInterface`×4); C `nw_*` present; **19/19 in `libswiftNetwork` overlay** (`pairing-risks.md:256-308`) |
| PhotosUI (35) | 5 | 5 | `PHPickerFilter.images/videos/any(of:)` + VMa/VMn; in `libswiftPhotosUI` overlay |
| WebKit (44) | 12 | 5 | `WKWebView.pdf`, `callAsyncJavaScript`, `WKPDFConfiguration.rect`; in `libswiftWebKit` overlay |
| ActivityKit (8) | 42 | 6 | `request(pushType:)`, iOS 17 Content/State additions |
| AVFoundation (6) | 33 | 1 | `OBJC_CLASS_$_AVCaptureDeviceRotationCoordinator` (iOS 17) |
| AVFAudio (5) | 38 | 1 | `OBJC_CLASS_$_AVAudioApplication` |
| CryptoKit (21) | 29 | 1 | `P256.KeyAgreement.PrivateKey.init()` random-init form only (`pairing-risks.md:346-354`) |
| MapKit (27) | 6 | 1 | `OBJC_CLASS_$_MKReverseGeocodingRequest` (iOS 18; 0 code refs) |
| MediaAccessibility (28) | 1 | 1 | `MADimFlashingLightsEnabled` |
| Charts (11, WEAK) | 14 | 6 | internal graph witnesses (`ChartContent` Tq forms) |
| Speech (39) | 49 | **49 (all)** | SpeechAnalyzer stack (`Transcriber`/`Analyzer`/`AssetInventory`) is iOS 26 — framework loads, API absent |
| MetricKit (31) | 55 | 47 | Swift `Manager` + report value types (iOS 26 Swift API; ObjC MX* present) |
| WidgetKit (45) | 3 | 3 | `ControlCenter` (iOS 18) |

### 2.4 (a-absent) Frameworks that do not exist on iOS 16.1 (`loaded=False` in missing.json)

| Library (ord) | cur (stock LC) | Binds | Disposition in patched-obs2 |
|---|---|---|---|
| `libswiftObservation` (66, →WEAK) | 0.0.0 | 9 | rebound to compat `libswiftObservation.dylib` (@executable_path/Frameworks) |
| `libswiftSynchronization` (69, →WEAK) | 0.0.0 | 5 | rebound to compat `libswiftSynchronizationCompat.dylib` |
| `Symbols.framework` (41, →WEAK) | 207.0.0 | 15 | 14 → `libswiftSymbolsCompat`, 1 → libiOS16Compat thunk |
| `_LocationEssentials.framework` (48, →WEAK) | 1.0.0 | 3 | remains weak-null (CLLocation/CLFloor exist in CoreLocation on 16.1; CLLocationSourceInformation does not) — `runtime-risks.md:386` |
| `libswift_DarwinFoundation1` (74, →WEAK) | 428.40.1 | 1 | weak-null (`Darwin.POSIXErrorCode`) |
| `libswift_DarwinFoundation2` (75, →WEAK) | 428.40.1 | 1 | weak-null (`Darwin.stderr`) |

PATCHER weakens exactly these 6 LCs (`patch.py:285-292,648-656`).

### 2.5 (b) Swift runtime libraries in stock binary — 29 (ord 51–79)

| Ord | lib | LC | cur | Binds | Missing | Note |
|---|---|---|---|---|---|---|
| 51 | libswiftAVFoundation | LOAD | 2475.13.1 | 10 | 4 | isolation: export/load overlays |
| 52 | libswiftCore | LOAD | **0.0.0** | **1297** | **75** | core runtime; see §3.1 |
| 53 | libswiftCoreAudio | LOAD | 482.208.0 | 5 | 0 | |
| 54 | libswiftCoreFoundation | LOAD | 120.100.0 | 13 | 0 | |
| 55 | libswiftCoreImage | WEAK | 3.0.0 | 0 | — | FORCE_LOAD stub only |
| 56 | libswiftCoreLocation | LOAD | 57.0.0 | 18 | 18 | `CLLocationUpdate.liveUpdates` etc (iOS 18) |
| 57 | libswiftCoreMIDI | WEAK | 6.0.0 | 0 | — | FORCE_LOAD only |
| 58 | libswiftDarwin | LOAD | 428.40.1 | 1 | 0 | |
| 59 | libswiftDispatch | LOAD | 1605.40.4 | 83 | 0 | |
| 60 | libswiftIntents | LOAD | 12.0.0 | 2 | 0 | |
| 61 | libswiftMetal | WEAK | 383.1.2 | 0 | — | FORCE_LOAD only |
| 62 | libswiftMetalKit | WEAK | 1.3.0 | 0 | — | FORCE_LOAD only |
| 63 | libswiftModelIO | WEAK | 2.0.0 | 0 | — | FORCE_LOAD only |
| 64 | libswiftOSLog | LOAD | 10.0.0 | 1 | 0 | |
| 65 | libswiftObjectiveC | LOAD | 973.1.0 | 9 | 0 | |
| 66 | libswiftObservation | LOAD→WEAK | 0.0.0 | 9 | 9/9 | absent on 16.1 (§2.4) |
| 67 | libswiftQuartzCore | LOAD | 5.0.0 | 1 | 0 | |
| 68 | libswiftSpatial | WEAK | 1.0.0 | 0 | — | FORCE_LOAD only |
| 69 | libswiftSynchronization | LOAD→WEAK | 0.0.0 | 5 | 5/5 | absent on 16.1 (§2.4) |
| 70 | libswiftUniformTypeIdentifiers | LOAD | 919.1.13 | 53 | 0 | |
| 71 | libswiftXPC | WEAK | 167.0.2 | 0 | — | FORCE_LOAD only |
| 72 | libswift_Builtin_float | WEAK | 0.0.0 | 0 | — | FORCE_LOAD only |
| 73 | libswift_Concurrency | LOAD | **0.0.0** | **207** | **33** | see §3.2 |
| 74 | libswift_DarwinFoundation1 | LOAD→WEAK | 428.40.1 | 1 | 1/1 | §2.4 |
| 75 | libswift_DarwinFoundation2 | LOAD→WEAK | 428.40.1 | 1 | 1/1 | §2.4 |
| 76 | libswift_StringProcessing | LOAD | 0.0.0 | 21 | 0 | |
| 77 | libswiftos | LOAD | 1090.40.3 | 34 | 0 | |
| 78 | libswiftsimd | WEAK | 25.0.0 | 0 | — | FORCE_LOAD only |
| 79 | libswiftCoreMedia | LOAD | 3385.14.1 | 6 | 0 | (listed last, out of alphabetical order in LCs) |

Version-field skew: the unversioned swift overlays (Core, Observation,
Synchronization, _Concurrency, _StringProcessing, _Builtin_float) carry
cur/compat **0.0.0** in the app's LCs — dyld does no version check;
compat dylibs instead record 5.7.1 from the SDK `.tbd`. The 9 zero-bind
WEAK swift libs are pulled in by `__swift_FORCE_LOAD_$_swift*` undefined
symtab stubs (22 such stubs total, not in chained table) to force their
constructors/metadata registration.

### 2.6 (d) Compat-provided + patcher-added system overlays (patched-obs2 only, ord 80–91)

Added LC_LOAD_DYLIBs in header padding (`patch.py:396-428`; ordinals
assigned after the original 79):

| Patched ord | Install name | Binds there | Weak | Source / evidence |
|---|---|---|---|---|
| 80 | `/usr/lib/swift/libswiftUIKit.dylib` | 101 | 0 (strong) | system overlay found on device (`overlay_found.json`: UIKit cand 101/173) |
| 81 | `/usr/lib/swift/libswiftCoreGraphics.dylib` | 23 | 0 | overlay_found 23/23 |
| 82 | `/usr/lib/swift/libswiftNetwork.dylib` | 19 | 0 | overlay_found 19/19 |
| 83 | `/usr/lib/swift/libswiftPhotosUI.dylib` | 5 | 0 | overlay_found 5/5 |
| 84 | `/usr/lib/swift/libswiftWebKit.dylib` | 5 | 0 | overlay_found 5/5 |
| 85 | `@executable_path/Frameworks/libiOS16Compat.dylib` | 125 (incl. synthetic `_1`) | 97 | `compat/compat.c`+`.m`+`thunks.S`+`rr.S`+`chkstk.S`+`ts5_newbuffer.c`+`typeref_table.c`+`hooks.o` (`compat/build.sh:34-46`) |
| 86 | `@executable_path/Frameworks/libswiftObservation.dylib` | 9 | 9 | `compat/Observation.swift` (`build.sh:55-66`) |
| 87 | `@executable_path/Frameworks/libswiftSwiftUI.dylib` | 96 | 96 | `compat/SwiftUIOverlay.swift`, module-abi-name SwiftUI, **device-only build** (`build.sh:68-103`; on-device at `/var/mobile/obs/libswiftSwiftUI.dylib`, `compat/build.sh` inputs in `debug-tools.md:97`) |
| 88 | `@executable_path/Frameworks/libswiftConcurrencyCompat.dylib` | 1 | 1 | `compat/AsyncStreamCompat.swift` (`makeStream`) — **not in repo build.sh** (device/manual build; cf. CI-restoration note `status-touchlog104.md:804-823`) |
| 89 | `@executable_path/Frameworks/libswiftSynchronizationCompat.dylib` | 5 | 5 | `compat/Synchronization.swift` — likewise absent from build.sh |
| 90 | `@executable_path/Frameworks/libswiftSymbolsCompat.dylib` | 14 | 14 | `compat/Symbols.swift` (`build.sh:111-129`, non-fatal on ≥17 SDKs) |
| 91 | `@executable_path/Frameworks/libswiftUIKitCompat.dylib` | 19 | 19 | `compat/UIKitTraits.swift` (`build.sh:131-150`) |

**Strong-bind risk:** the 153 system-overlay binds (ord 80–84) are *strong*
(not weakened) because `overlay_found.json` verified them on the 16.1 device
at census time. If any is absent in a different dyld cache, load fails hard
rather than null-binding. The 269 compat binds are mostly weak (241/269);
only 28 binds to libiOS16Compat remain strong (symbols verified exported).

On-device build inputs (authoritative path, differing from repo build.sh):
sources resident in `/var/mobile`, SDK `/var/jb/usr/share/SDKs/iPhoneOS.sdk`,
clang from device, `hooks.o` prebuilt, overlay dylibs linked as inputs
`obs/libswiftSwiftUI.dylib libswiftSymbolsCompat.dylib libswiftUIKitCompat.dylib`
(`work/notes/debug-tools.md:85-99`). Note the device build used a
`thunks3.S` variant there vs repo `compat/thunks.S` — expect drift.

## 3. Imported symbols per library — risky groups

Stock totals: symtab undefined **6434** (unique), chained binds **6412**,
weak binds **195**, defined-ext 1 (`__mh_execute_header`). Mangling classes:
`_$s…` Swift **5372**, C `_swift_…` **205**, `_OBJC_CLASS_$_…` **275**,
`_OBJC_METACLASS_$_…` **22**, C++ `_Z…` **2** (see below), remainder **838**
plain C/ObjC-C symbols (Foundation/Graphics/etc C API).

### 3.1 libswiftCore (ord 52): 1297 binds, 26 weak, 75 missing on 16.1

- 205 `_swift_*` C-runtime imports app-wide (most from here): families —
  metadata lookup (`getTypeByMangledNameInContext{,2}`,
  `…InMetadataState{,2}`, `getOpaqueTypeMetadata{,2}`,
  `getOpaqueTypeConformance{,2}`, `conformsToProtocol{,2}`,
  `getGenericMetadata`, `getSingletonMetadata`, `checkMetadataState`,
  `getAssociatedTypeWitness`, `getAssociatedConformanceWitness`,
  `getWitnessTable`, `getExtendedFunctionTypeMetadata` (weak)),
  init (`initClassMetadata2`, `initStructMetadata`, `initEnumMetadata*`×3,
  `allocateGeneric{Class,Value}Metadata` — **not** shimmed, real 5.7 used),
  keypath (`getAtKeyPath`, `getAtPartialKeyPath`, `getKeyPath`,
  `read/modify/setAt*KeyPath`, `copyKeyPathTrivialIndices`),
  alloc (`allocObject`, `allocBox`, `allocError`, `slowAlloc`,
  `deallocObject/ClassInstance/Partial…`, `coroFrameAlloc`),
  retain/release (**44 imports**: base ×2, `_n` ×2, and register variants
  `retain_x{1,2,3,4,5,8,9,10,11,12,13,15,19–28}` /
  `release_x{1,2,3,5,8,9,10,11,19–28}`), once (1), access
  (`beginAccess`/`endAccess`), cast (`dynamicCast*`×8), existential/box,
  array-init, typed-throws (`willThrow`, `willThrowTypedImpl`),
  `runtimeSupportsNoncopyableTypes` (weak), protocol-witness `Tl` table
  imports (351 `…VMa` metadata accessors + 457 `…Mc` conformances app-wide).
- **Versioned-suffix risk:** `*2` (5.9 signed-descriptor) = 5 symbols,
  `Ts5` (AnyObject-specialized, 6.x stdlib) = **11** (all rebound to compat,
  §4), trailing `Tj/Tq/Tu` thunk/descriptor forms = 172 / 298 / 51.
  No `@@`/symbol-version suffixes and no `_swift57_*` named imports exist
  in the binary (checked: 0) — version skew is *structural* (ABI/mangling),
  not ELF-style versioning.
- Missing-on-16.1 reconciliation (75): 59 → libiOS16Compat, 15 remain
  weak-null on libswiftCore, 1 not in chained table
  (`_swift_runtimeSupportsNoncopyableTypes`, originally weak).

### 3.2 libswift_Concurrency (ord 73): 207 binds, 18 weak, 33 missing

- C runtime: `swift_task_*` (alloc/create/create_common?/switch/
  deinitOnExecutor (6.1)/isCancelled{,WithFlags (weak)}/localValue{Get,Push,Pop}/
  enqueueMainExecutor/getMainExecutor/reportUnexpectedExecutor),
  `continuation_*`, `asyncLet_*`, `taskGroup_*`, `defaultActor_*`.
- Swift `_$sSc…`/`_$ss…` 6.2 isolation forms: `next(isolation:)`×6 families,
  `withTaskGroup/withThrowingTaskGroup(…isolation:…)` (+`Tu` descriptors),
  `TaskLocal.withValue(…isolation:…)` — all rebound to thunks.S forwarders
  (§4). `AsyncStream.makeStream` (1) → AsyncStreamCompat.
- Missing reconciliation (33): 20 → libiOS16Compat isolation forwarders,
  1 → libswiftConcurrencyCompat, 12 remain weak-null.

### 3.3 SwiftUI (ord 40): 2170 binds (largest), 69 weak stock → 335 weak patched; 398 missing

2126 binds are `_$s7SwiftUI…`-module-mangled. Post-16.1 groups (missing.json):
Glass family (`Glass`, `GlassButtonStyle`, `GlassProminentButtonStyle`,
`GlassEffectContainer/Union/Transition`, `glassEffect*`), `TextRenderer`
protocol + `_TextRendererViewModifier`, `ContentUnavailableView`/
`SearchUnavailableContent`/`PlaceholderContentView`, `Transition`/
`TransitionPhase`/`OpacityTransition`/`IdentityTransition` new forms,
`Bindable`/`LazyState` (Observation-backed), `onChange(of:initial:)` ×4,
`scrollEdgeEffect*`, `DebugReplaceableView` v2 forms.
Patched disposition: 96 → libswiftSwiftUI overlay, 4 → libiOS16Compat
thunks (`AnyTransition` erasing init, `ContentTransition.symbolEffect`,
`GlassEffectContainer` spacing init, `Text.foregroundStyle`),
**298 remain weak-null on system SwiftUI** — calling any is a jump to 0
(`next-hazards.md` method note). This is the single largest residual risk.

### 3.4 UIKit (ord 42): 398 binds, 3 weak → 40 weak patched; 173 missing

101 → system `libswiftUIKit` overlay (strong), 19 → libswiftUIKitCompat
(trait definition/overrides), 13 → libiOS16Compat (UIMutableTraits
subscript thunks ×4 = asm `ret` no-ops, `UITraitOverrides.remove/contains`
near-miss forwarders, +6 UIGlass/scroll-edge ObjC stub classes),
**40 remain weak-null**. ObjC class imports from UIKit alone: 113
(`_OBJC_CLASS_$_UI*`/`_NSCollectionLayout*`/text classes).

### 3.5 Other notable groups

| Group | Count | Evidence / risk |
|---|---|---|
| `_OBJC_CLASS_$_` total | 275 across 30 libs | UIKit 113, Foundation 40, AVFoundation 15, AVFAudio 12, QuartzCore 12, CoreFoundation 11, WebRTC 9… Classref binds null safely *only if* never messaged; patched compat adds 7 stub classes for iOS 18/26 UIKit classes (§4) |
| C++ symbols | **2, both SELF (ord 253)**: `__ZdlPv`, `__Znwm` | No C++ library imports at all; libc++ is load-only (0 binds) — C++ exception/personality surface is therefore effectively nil from the app side (see §5.4) |
| Weak binds (stock) | 195: SwiftUI 69, MetricKit 47, libswiftCore 26, _Concurrency 18, Charts 14 (all), Foundation 8, AppIntents 7, libSystem 3, UIKit 3 | Stock weak = API-optional-by-design; patched weak grows to 861 (+666 newly weakened by `build_force_weak`, `patch.py:611-622`) |
| Combinate/Combine | 187 binds, 0 weak, 0 missing | TCA effect plumbing is present on 16.1 — untested post-init (§6) |
| Foundation | 847 binds, 8 weak, 7 missing | URLSession/JSON/SSE/WebSocketTask all resolve (`pairing-risks.md:310-323`) — pairing transport never reached (§6) |

## 4. Compat-provided shim inventory

### 4.1 libiOS16Compat.dylib — 173 exports (exports-trie verified)

Mutually-exclusive categorisation of the 173 exported symbols:

| Category | n | Members (representative) |
|---|---|---|
| Swift `_$s` shim symbols (thunks.S + ts5_newbuffer.c) | 40 | Ts5 array-buffer family ×11 (8 thunks.S `…_Ts5` thunks + 3 real bodies in ts5_newbuffer.c), isolation forwarders + `Tu` descriptors ×18 (`next(isolation:)`×6+Tu, `withTaskGroup`×2+Tu, `TaskLocal.withValue(isolation:)`+Tu), SwiftUI near-miss ×4, Symbols `SymbolEffectP.configuration…Tj` ×1, UIKitTraits near-miss ×6 |
| Metadata/conformance interposers (`_swift_*`) | 26 | `getTypeByMangledNameInContext{,2}`, `…InMetadataState2`, `getOpaqueTypeMetadata2`, `getOpaqueTypeConformance2`, `conformsToProtocol{,2}`, `getGenericMetadata`, `getAssociatedTypeWitness`, `getAssociatedConformanceWitness`, `getWitnessTable`, `getSingletonMetadata`, `checkMetadataState`, `getExtendedFunctionTypeMetadata`, `initClassMetadata2`, `initStructMetadata`, `initEnumMetadata{SinglePayload,MultiPayload,SingleCase}`, `dynamicCast`, `beginAccess`, `endAccess`, `willThrowTypedImpl`, `task_isCancelledWithFlags`, `asyncLet_{begin,start}` |
| Retain/release (guarded) | 56 | `_swift_retain`/`_swift_release` + `rr.S` register variants ×50 (`_swift_retain_x{1–15,19–28}`, `_swift_release_x{…}`; `compat/rr.S:35-63`, macro-generated) + `_compat_retainGuarded`/`_compat_releaseGuarded`/`_compat_releaseValid`/`_compat_objValid` (`compat.c:4163-4222`) |
| KeyPath walker | 11 | `_swift_getAtKeyPath`, `_swift_getAtPartialKeyPath`, `_swift_getKeyPath` (hook), `_compat_kpWalk` (`compat.c:3473`), `_compat_tryWalk` (`compat.c:3735`), `_compat_fakeKeyPathOut`, `_compat_log{Partial}KeyPath`, `_compat_kpTrapShape`, data `_real_getAt{Partial}KeyPathFn` |
| Alloc/task/coroutine | 7 | `_swift_allocObject` (`compat.c:3063`), `_swift_deallocObject`, `_swift_task_alloc` (`compat.c:2960`), `_swift_task_create{,_common}`, `_swift_task_deinitOnExecutor`, `_swift_coroFrameAlloc` |
| `__swift57_hooks` hooks | 5 | `_swift57hook_getTypeByMangledName` (`compat/hooks.cpp:178`), `_swift57hook_getKeyPath` (`compat.c:4053`), alias `_1` (`hooks.cpp:21`), `_compat_resolveTyperefHook`, `_compat_logHookLine` |
| ObjC stub classes | 14 | 7 classes + 7 metaclasses: UIGlassEffect, UIScrollEdgeEffectStyle, UIScrollEdgeElementContainerInteraction, UITab, UITextLoupeSession, UITextSelectionDisplayInteraction, UIViewControllerTransition (`compat/compat.m:464-497`; last 4 only when SDK <18.5) |
| Once | 1 | `_swift_once` interposer w/ abandoned-token reset (`compat.c:2836-2861,2188+`) |
| Internal helpers/data | 12 | `_compat_initSkipReal`, `_compat_logInit{Before,After}` (INIT_TRAMP logging), `_real_init*Fn`×5 data ptrs, `_objValid{Next,Pages}`, `_typeref_table`, `_typeref_table_count` |
| `___chkstk_darwin` | 1 | stack-probe (`compat/chkstk.S:1-17`) |

Source-file map (`compat/build.sh:46` link line; device variant
`debug-tools.md:96` also links the 3 overlay dylibs as inputs):

| File | Lines | Provides |
|---|---|---|
| `compat/compat.c` | 7,666 | decSigHandler fault-rescue (`:243`, installed `:2277-2287` for SIGSEGV/BUS/ABRT/TRAP/ILL), 24 constructors (confReg `:2231`, decGuard `:2277`, rrGuard `:2808`, allocLog `:2828`, onceLog `:2843`, keypathLog `:3160`, genericMeta `:5003`, checkState `:5658`, singleton `:5760`, begin/endAccess `:5922/:5954`, assocWitness `:6986`, assocConf `:7121`, witnessTable `:7179`, seedSlots162 `:7195`, conforms `:7399`, dynamicCast `:7609`, sampler `:3887`, swift57hooks `:4137`, …), ~77 `dlsym(RTLD_NEXT,…)` real-fn resolutions, decoder (`compat_resolveTyperefHook`/`genericMeta`/`hybridize` `:6597`, manual DS meta `:4606-4641`, manual class/struct init `:5221/:5340`), KP walker, signVW PAC (`:2351-2370`) |
| `compat/thunks.S` | 425, 40 `.globl` sites | Ts5 thunks (`:28-105`), SwiftUI/Symbols/UIKit near-miss tail-forwarders (`:107-166`), isolation-arg-dropping forwarders (`:168-248`), `Tu` async descriptors ×9 (`:250-304`, frame sizes 48–336), KP logging trampolines (`:306-371`), INIT_TRAMP metadata-init loggers ×5 (`:373-424`) |
| `compat/rr.S` | 63 | 50 register-variant retain/release trampolines via 2 macros |
| `compat/hooks.cpp` | 236 | `__swift57_hooks` getTypeByMangledName hook (passthrough; decoder phase **disabled** `:184-187`) + `_1` alias |
| `compat/ts5_newbuffer.c` | 481 | 3 real `_Ts5` createNewBuffer/consumeAndCreateNew bodies (`:1-19` header documents 923 call sites for one) |
| `compat/typeref_table.c` | 14,520 (generated, `work/typeref_gen.py`) | **≈11,817** typeref records keyed by VA offset (`:1-5`) feeding the decoder fallback |
| `compat/compat.m` | 497 | touch/HID diagnostic ladder: swizzles `sendEvent:`, `hitTest:withEvent:`, `_enqueueHIDEvent:`, `_windowWithContextId:`, `UIEventFetcher`/`UITouchesEvent` (`:385-451`), BKSHID (`:133-148`) + IOHID (`:202-243`, dlopens `libIOKit`/`IOHIDFamily`/`BackBoardServices`) taps, SimRun-style touch injection (`:286-383`), `UIView.updateTraitsIfNeeded` no-op category (`:453-462`), 7 stub classes (`:464-497`) |
| `compat/chkstk.S` | 17 | `___chkstk_darwin` |

### 4.2 Swift overlay dylibs (exports via exports-trie / nm -g)

| Dylib | Size | Exports | Linked by app binds | Content |
|---|---|---|---|---|
| libswiftObservation | 70,448 | 11 | 9 | `Observation.swift` (55 lines): `Observable` protocol, 8-byte `ObservationRegistrar` (access/willSet/didSet/withMutation no-ops **by design** — views go stale silently, never crash; `runtime-risks.md:438-455`), `withObservationTracking` runs apply() only |
| libswiftSwiftUI | 270,464 | **264** | 96 | `SwiftUIOverlay.swift` (958 lines, ~44 types): DebugReplaceableView(+storage), LazyState tick-box, Bindable, onChange (View+Scene), _TaskModifier2/_TaskValueModifier2, Glass/GlassButtonStyle/GlassProminentButtonStyle, transitions + PlaceholderContentView, ContentUnavailableView/SearchUnavailableContent, TextRenderer protocol + _TextRendererViewModifier, scrollEdgeEffect modifiers. **Only 96 of its 264 exports are rebound**; rest are internal/materializer/`Tj` forms (signature-audit cross-check: 0 missed rebinds — `research-signature-audit.md:311`) |
| libswiftConcurrencyCompat | 52,064 | 1 | 1 | `AsyncStream.makeStream(of:bufferingPolicy:)` silgen-forged mangling (`AsyncStreamCompat.swift:1-21`) |
| libswiftSynchronizationCompat | 56,144 | 27 | 5 | `Synchronization.swift` (24 lines): `Mutex<_Cell{lock,value}>`, `Atomic{value}` metadata-only structs (locking is inlined by 6.2 compiler; layout must mirror upstream — `runtime-risks.md:67-152`) |
| libswiftSymbolsCompat | 75,584 | 55 | 14 | `Symbols.swift` (57 lines): SymbolEffectOptions + Rotate/Replace/VariableColor effects |
| libswiftUIKitCompat | 76,288 | 37 | 19 | `UIKitTraits.swift` (76 lines): UITraitDefinition protocol, empty UITraitOverrides, UIView/UIViewController traitOverrides accessors (inert empty overrides) |

Total compat-provided exports across all 7 dylibs: 173+11+264+1+27+55+37 = **568**
(but only 269 are bound from the main binary; the SwiftUI overlay's extra
~168 exports serve its own internal `Tj`/materializer graph).

### 4.3 Patcher tables (`work/patch.py`) — the rebind contract

| Table | Literal n | Lines | Target in patched-obs2 |
|---|---|---|---|
| `SHIM_SYMBOLS` (+ `_REGS`×2 generated = 50) | 85 (+50) | `patch.py:85-173` | libiOS16Compat (125 bound incl. `_1`; remainder unmatched — patcher warns `patch.py:599-602`) |
| `SWIFTUI_SYMS` | 96 | `patch.py:175-272` | libswiftSwiftUI (96/96 bound) |
| `TRAITS_SYMS` | 19 | `patch.py:21-41` | libswiftUIKitCompat (19/19) |
| `SYMBOLS_SYMS` | 14 | `patch.py:43-58` | libswiftSymbolsCompat (14/14) |
| `SYNC_SYMS` | 5 | `patch.py:60-66` | libswiftSynchronizationCompat (5/5) |
| `OBS_SYMBOLS` | 9 | `patch.py:72-82` | libswiftObservation (9/9) |
| `CONCURRENCY_SYMS` | 1 | `patch.py:68-70` | libswiftConcurrencyCompat (1/1) |
| Overlays (from `overlay_found.json`, `build_overlays()` `patch.py:604-609`) | 153 symbols | — | system libswift{UIKit,CoreGraphics,Network,PhotosUI,WebKit} (strong) |
| `BIN_PATCHES` | 4 sites | `patch.py:319-345` | BRK probe @0x101A159C4, `ret` @0x101A02500, NOP `cbz` @0x101A15AB4, BRK probe @0x1019BEDAC (all touchlog113–183 era; later handler rescues live in compat.c, not binary patches) |
| `MISSING_DYLIBS` force-weak LCs | 6 | `patch.py:285-292` | §2.4 |
| `SHIMS` bundle list | 7 dylibs | `patch.py:11-19` | copied to Frameworks (`patch.py:635-636`) |

Force-weak rule: a missing symbol (per missing.json) not resolved by a
*system overlay* becomes weak — including symbols resolved by compat shims,
which is why 241/269 compat binds end up weak (null-tolerant if the compat
export is absent in a given build). Rebind arithmetic (verified):
421 ordinal-changed binds = 153 system-overlay + 268 compat; 939 missing →
394 resolved (153 system overlay + 241 compat-provided), **545 remain
weak-null** on their original system library (+1 not-in-chained).

## 5. Known version-skew hazards (5.7 runtime vs 6.2 app)

### 5.1 Metadata layout — mostly *not* shifted (falsified-shift verdict)

Canonical-positive layout is **identical 5.7↔6.2**: Kind@+0, Description@+8,
field-offset/generic-arg vectors, VWT@canonical−8 (`metadata-layout.md:9-33`,
`swift-abi-diffs.md:99-121`). The one structural change is a front-inserted
`layoutString` word at canonical−16 (5.9+, bit4 `HasLayoutString`,
discriminator 0x8b65) — tolerated because all 5.7 offsets are preserved;
no `swift_cvw_*`/`…WithLayoutString` symbols are imported and sampled
descriptors have bit4=0 (`swift-abi-diffs.md:122-143`).
Real hazards are in descriptor *trailing* objects/flags:

- **(a) Generic-context word4**: 5.7 `NumExtraArguments` repurposed in 6.x as
  Flags (bit0 HasTypePacks 5.9, bit1 HasConditionalInvertedProtocols 6.0,
  bit2 HasValues 6.2). 5.7 adds it to key-arg count → shifted generic args
  for pack/inverted/value generics. iOS 26 deployment target sets these
  freely. Mitigation is patch-time census; no runtime shim exists
  (`swift-abi-diffs.md:200-227`).
- **(b) Bit3 reinterpretation**: non-generic singleton descriptorscarry a
  6.2 `TargetSingletonMetadataPointer` where 5.7 reads prespecializations —
  impact nil for `getSingletonMetadata`/`getGenericMetadata` paths today
  (`swift-abi-diffs.md:189-198`).
- Appended trailing blocks (InvertibleProtocolSet 6.0, SingletonMetadataPtr
  6.2, DefaultOverrideTable post-5.9) are after all 5.7-known objects →
  ignored, except default-override thunks for resilient open classes are
  never installed (wrong-code, not crash) (`swift-abi-diffs.md:163-186,229-246`).
- New MetadataKinds (ForeignReferenceType, FixedArray) misclassified by 5.7
  switches; neither imported here (`swift-abi-diffs.md:248-254`).
- Observed runtime consequence in this project is *not* layout shift but
  **pattern-buffer returns**: 5.7 builder returns incomplete/pattern metas
  (VWT-ptr at word0, size 8) for 6.2 generic types, rejected by compat's
  `metaUsable` Kind≤0x7FF gate (`compat.c:2635`; `status-touchlog104.md:13-20,117-125`),
  requiring hybridize/manual-DS/singleton-seeding rescues downstream
  (`status-touchlog104.md:857-896,1137-1165`).

### 5.2 PAC discriminators actually used

| Disc. | Role | Where signed/verified | Skew risk |
|---|---|---|---|
| `0x2e3f` | ValueWitnessTable (data key, blended with slot addr) | compat signs cloned VWTs: `compat.c:2351-2370` (`.inst 0xDAC10928` = pacda x8,x9, `:2361`); 5.7 runtime `autda` consumers in libswiftCore (`compat.c:936-951,1289-1299`) | Cloned/fabricated metas (TaskLocal clonepatch, DS manual meta) must sign with the *slot* address; verbatim-copied signed ptrs fail auth at heap slots — documented open item (`status-touchlog104.md:734-736`) |
| `0xae86` | TypeDescriptor (`__ptrauth_swift_type_descriptor`, non-address) | DS descriptor signed `compat.c:4606,4641`; 5.7 helper brks at core+0x3e0f58/+0x3e0ff8 auth `[meta+0x40]` (`compat.c:1386`, `status-touchlog104.md:754-757`) | 6.2 descriptors arrive pre-signed; 5.7 generic-metadata path authenticates some slots and not others — mismatch is a primary fault family |
| `0x6ae1` | ObjCISA (keypath root word: modifier = kp_addr | 0x6ae1<<48) | compat KP walker (`compat.c:3156,3219`); 5.7 walker `autda` (`research-getsite-fault.md:75,111`) | 6.2 keypaths fail 5.7 auth → garbage root → walker reimplementation required (now solved for computed KPs, `status-touchlog104.md:1055-1069`) |
| `0x6f72` | KeyPath Getter (`_SwiftKeyPath_ptrauth_Getter`, 'or') | **not used by compat** — used by device 5.7 runtime getter loader; identical in 5.7 and 6.2 (`research-keypath-62-vs-57.md:231,290`; `keypath-translation.md:250`) | Stable across versions; risk is ABI (args in x1/x2, x3–x7 unset), not discriminator (`status-touchlog104.md:991-1002`) |
| `0x4a7e` | blraa disc for component getter call | device runtime only (`status-touchlog104.md:995-996`); **no compat site** (grep: 0 hits in compat/) | Same as above — compat must call getters with 6.2 thunk ABI or faults at core+0x3f22xx (ANYINIT/ASSIGN rescues, `status-touchlog104.md:700-719`) |
| (others, for reference) | ContextDescriptor 0xb5e3, HeapDestructor 0xbbbf, TypeLayoutString 0x8b65 | notes only (`swift-abi-diffs.md:307-328`, `theorize-new-ideas.md:505`) | layout-string disc irrelevant here (bit4=0 census) |

### 5.3 Chained fixups & `__swift57_hooks` splice

- Main binary: `LC_DYLD_CHAINED_FIXUPS`, imports_format=1 (4-byte binds:
  ord@0-7, weak@8, nameoff@9), pointer_format=6. Patcher rewrites ord+weak
  bits in place (`patch.py:437-483`); assert ord≤240 for format1
  (`patch.py:470,495`). Ordinal arithmetic must exclude RPATH/ID commands
  (the classic patch.py bug class — `macho-patching.md:57-76,771-813`).
- `__DATA_CONST` banner: patcher clears SG_READ_ONLY (0x10) for iOS 16 ObjC
  (`patch.py:373-377`).
- Hooks splice: `__swift56_hooks`→`__swift57_hooks` rename
  (`patch.py:378-391`, size 0xb0 ≥ required), constructor fill at slots
  0x58 (getKeyPath) / 0x68 (getTypeByMangledName) (`compat.c:4137-4152`),
  **plus** a static chained-bind splice for slot 0x68 only, using a
  synthetic 3-char import `_1` aliasing the compat hook (`hooks.cpp:21`),
  exploiting exactly 8 B of payload tail slack (`patch.py:560-596`) —
  because the 5.7 runtime caches the slot via `swift_once` *before* the
  compat constructor runs. Slot 0x58 works via constructor fill alone.
- Compat dylibs themselves use classic binds (no chained fixups in
  libiOS16Compat) / chained format1 in the small Swift overlays; their
  LC_IDs are `@executable_path/Frameworks/lib*.dylib` (build.sh install_name).

### 5.4 Personality / unwind

- **No personality-routine evidence either way**: term "personality" has
  0 hits in `work/notes/` + `compat/`; no `__eh_frame`/personality symbols
  are imported by the app (only 2 C++ SELF symbols, §3.5). Swift 5.7 vs 6.2
  async/unwind personality differences are therefore *uncharacterised*,
  not known-safe.
- The documented unwind hazard is compat's own: `decSigHandler`
  (SIGSEGV/BUS/ABRT/TRAP/ILL, `compat.c:2277-2287`) must **never** call
  `_Unwind_Backtrace` — it faults on async/Swift frames and re-enters
  forever (`compat.c:517`; the typerec18 zombie wedge,
  `status-touchlog104.md:153-195`). Its FP-walk abandons frames without
  cleanup (x0=0, sp=fp+16) → awaited operations can orphan silently
  (`research-downstream-hazards.md:98-112`). App `__gcc_except_tab` is
  0x18 B (negligible); real exposure is Swift async-frame unwinding through
  the handler, exercised heavily (GUARDLJ/FP-pop tiers) but never validated
  by a completed async operation (§6).

### 5.5 Other documented skew items

- Mangling: post-5.7 symbolic-reference kinds/operators make 5.7 demangler
  reject whole typerefs → null metadata; compat works around via the
  ≈11.8k-entry typeref table + decoder (`swift-abi-diffs.md:17-23,280-373`).
- `swift_willThrowTypedImpl`: **correction recorded** — upstream 6.x impl is
  a debugger-hook no-op; compat's empty stub is correct, contra earlier
  `runtime-risks.md:470-543` hypothesis (`swift-abi-diffs.md:41-51`).
- `swift_getExtendedFunctionTypeMetadata`: degraded forwarder to
  plain/GlobalActor getters is sanctioned (loses typed-throws/isolation
  bits) (`swift-abi-diffs.md:60-65`); compat binds it (`patch.py:102`).
- `swift_task_deinitOnExecutor` is 6.1/iOS 18.4, signature
  `(object,work,executor,flags)` — compat forwarder must not be a plain
  `swift_release` (`swift-abi-diffs.md:52-59`).
- Synchronization (6.0/iOS 18) and Observation (iOS 17) have *no* system
  implementation to forward to — compat overlays are layout-faithful
  reimplementations (Mutex lock word at offset 0) (`runtime-risks.md:67-152`).

## 6. Risks NOT yet exercised (linked/imported but untested)

**Global fact first:** in the entire touchlog104→240 lineage the app has
never reached a live runloop — `winctx=0` (no `_windowWithContextId:`
result) and `runtimer fired=0` in every segment (`status-touchlog104.md:31-32,311-314`),
death <1–2 s in registration/init garbage flow, most recently KP-computed
solved (seg191/194/196: KPWALK ok=1×9–16) with death still pre-first-frame
(`status-touchlog104.md:1055-1095,1166-1176`). The only rendering ever seen
was typerec18 with the *old* minimal handler (zombie wedge, pairing screen
painted once — `status-touchlog104.md:137-142,153-174`), not the current
patched-obs2 bind set. **Every library below is therefore untested at
runtime in the current lineage**, including the "0 missing" ones.

| Library / feature | Binds (stock) | 16.1 status in patched | Why it will be hit / trigger | Evidence |
|---|---|---|---|---|
| Network — `NWPathMonitor` only (no NWConnection/NWListener/NWBrowser anywhere) | 19 | strong → system libswiftNetwork overlay | Server connect / reroute / retry waits; first call is in NetworkPathMonitor init | `pairing-risks.md:256-308,455-483` |
| Foundation URLSession (data/bytes/upload/download, SSE `bytes(for:)`) + voice `NSURLSessionWebSocketTask` | 847 (7 missing, none in transport) | system, resolves | Pairing redemption race (GET /auth/connect/<code>), SSE steady-state, voice providers | `pairing-risks.md:310-323,434-444`; `status-touchlog104.md:685-691` (official source now available) |
| Security `SecItem{Add,CopyMatching,Update,Delete}` | 18 | system, 0 missing | Persisting paired token after pairing; risk is sideload access-group, not version | `pairing-risks.md:415-422,573-586` |
| CryptoKit (SHA256/AES-GCM/HKDF/P256) | 29 | 28 system + 1 **weak-null** (`P256.KeyAgreement.PrivateKey.init()`) | Notification keypair generation (ECDH→HKDF→AES-GCM); pairing itself uses **no** crypto | `pairing-risks.md:325-369,600-621` |
| UserNotifications | 5 | system, 0 missing | Permission + APNs token before push registration; extension stripped by patcher so decrypt/preview path is dead regardless | `pairing-risks.md:361-369`; `patch.py:633` |
| AVFoundation/AVFAudio + WebRTC audio | 33+38 (+WebRTC's own 16 libs: VideoToolbox, CoreVideo, CoreAudio, Metal…) | 2 classrefs weak-null (RotationCoordinator, AVAudioApplication); 4 AVFoundation isolation overlays weak-null | QR pairing scanner (works on 16.1 except rotation coord, which scanner doesn't use), composer camera, voice calls (RTCPeerConnectionFactory etc: 9 class binds) | `pairing-risks.md:423-433`; `runtime-risks.md:393` |
| Photos / PhotosUI | 11 + 5 | Photos system; PhotosUI 5 strong → libswiftPhotosUI overlay (`PHPickerFilter`) | Composer photo attach only | `runtime-risks.md:380` |
| CoreMotion | 1 (`CMMotionManager`) | system, 0 missing | Motion features; single class import, never exercised | inv. §2.2 |
| BackgroundTasks / StoreKit | **0 / 0 — not linked** | n/a | Nothing to test; absence is itself the finding | LC census §2.2; `runtime-risks.md:378` |
| Speech (SpeechAnalyzer) | 49 | **all 49 weak-null** | Dictation only; no faithful shim possible — feature-hide if reached | `runtime-risks.md:383,547-558` |
| MetricKit | 55 | 47 weak-null (8 ObjC MX* resolve) | DiagnosticsClient at launch — possible *early* hit; empty-stream Manager shim sketched but not shipped | `runtime-risks.md:384` |
| CoreLocation / libswiftCoreLocation (`CLLocationUpdate.liveUpdates`) | 18 | **all 18 weak-null** | SharedLocation feature; typed-throws call site cluster — null-jump if executed | `runtime-risks.md:385,479-488` |
| AppIntents / ActivityKit / WidgetKit / Charts | 200 / 42 / 3 / 14 | 29 / 6 / 3 / 6 weak-null resp. | Intent metadata (lazy), Live Activities (active session), controls reload, diagnostics chart | `runtime-risks.md:387-391` |
| WebKit (`pdf`, `callAsyncJavaScript`) | 12 | 5 strong → libswiftWebKit overlay | In-app browser feature only; `callAsyncJavaScript` semantics differ from `evaluateJavaScript` | `runtime-risks.md:392` |
| SwiftUI remaining surface | 2170 | **298 weak-null** + 96 overlay (mostly stub/no-op semantics: LazyState plain box, Bindable stale, Glass empty) | First frame and every screen; overlay degradations are silent-wrong, weak-nulls are null-jump crashes — see `research-downstream-hazards.md:359-503` | §3.3 |
| UIKit remaining | 398 | 40 weak-null + 101 system-overlay + 19 empty-trait compat | Trait changes, glass/scroll-edge classes (stub classes empty) | §3.4 |
| libswiftCore remaining | 1297 | 15 weak-null (incl. `runtimeSupportsNoncopyableTypes`) | Noncopyable/Span/borrowing-iterator types in stdlib (11 `TsTp`/`Tl` witnesses) — unshimmable, watch only | `runtime-risks.md:278-295,547-558` |
| Combine / Observation-adjacent | 187 / 9 | Combine system 0-missing; Observation compat no-op registrar | TCA effects run on Combine; `@Observable` views will **not re-render** on state change (no `_installTracking` consumer on 16.1) — frozen-UI symptom, not crash | `runtime-risks.md:424-466` |
| LocalAuthentication (`LAContext`) | 1 | system, 0 missing | App-lock only; not in pairing path | `pairing-risks.md:421-422` |
| MapKit / GameController / JavaScriptCore / Metal(Kit) / CoreSpotlight / QuickLook / Intents | 6/1/1/2+2/5/1/4 | all resolve except 1 MapKit classref weak-null | Feature screens only; lowest priority | §2.2 table |
| Zero-bind linked libs (libc++ LOAD; 9 WEAK swift overlays) | 0 | load-only | FORCE_LOAD constructor/metadata side effects; weak ones tolerate absence on 16.1 — presence in 16.1 dyld cache **not verified** by missing.json (no entry) | §2.5 |

Pairing-specific untested chain (once first frame renders): QR camera
(AVFoundation, resolves) → `withTaskGroup` redemption race (isolation
forwarder, §3.2) → Basic-auth token → Keychain `SecItem` persistence →
URLSession/SSE — every step after the first is unexercised, and the
single-use/5-minute code expiry makes each failed attempt costly
(`pairing-risks.md:448-563`, R2/R3 operational traps).

## 7. Bottom-line map

```
stock 79 LCs ──► 6412 chained binds (5372 _$s / 205 _swift_ / 275 OBJC_CLASS / 2 C++ SELF)
   ├─ 49 system non-swift libs ── 939 missing on 16.1 (dlsym census)
   │     ├─ 153 resolved STRONG ──► system libswift{UIKit,CoreGraphics,Network,PhotosUI,WebKit}
   │     ├─ 241 resolved weak ────► 7 compat dylibs in Frameworks (export 568 syms, 269 bound)
   │     └─ 545 remain WEAK-NULL ─► SwiftUI 298 · Speech 49 · MetricKit 47 · UIKit 40 ·
   │                                AppIntents 29 · CoreLocation 18 · libswiftCore 15 …
   ├─ 29 stock swift overlays (9 load-only WEAK, 6 absent-on-16.1 frameworks)
   └─ WebRTC (bundled, minos 12, patched in place)
patched-obs2: 91 LCs, 6413 binds, 861 weak — first frame still never reached
(winctx=0/runtimer=0 through touchlog240); §6 = everything downstream.
```

Key files: patcher `work/patch.py` (tables §4.3), compat `compat/compat.c`
(7,666 lines, 24 constructors), `compat/thunks.S`, `compat/rr.S`,
`compat/hooks.cpp`, `compat/ts5_newbuffer.c`, `compat/typeref_table.c`,
`compat/compat.m`, `compat/{SwiftUIOverlay,Observation,Symbols,
UIKitTraits,Synchronization,AsyncStreamCompat}.swift`, `compat/build.sh`
(device build differs — `work/notes/debug-tools.md:78-119`), censuses
`work/missing.json` + `work/overlay_found.json`.
