# Research: public implementations for running newer-Swift binaries on older iOS/Swift runtimes

Date: 2026-12-08. Scope: external/public prior art only, for binary-patching the
official OpenCode iOS app (v1.0.2, Swift 6.2 / minOS iOS 26) to run on iOS 16.1
(Swift 5.7 runtime): missing-symbol shims, interposition of
`swift_getTypeByMangledNameInContext2`, `swift_getGenericMetadata`,
`swift_dynamicCast`, `swift_getAtKeyPath`, statically binding the app's
`__swift56_hooks` section renamed to `__swift57_hooks`, and overlaying
SwiftUI/Observation/Concurrency dylibs.

Method: web/GitHub search + fetching upstream sources. Local deep-dives already
in this repo (`existing-implementations-swiftrt.md`, `…-swift57hooks.md`,
`…-keypath.md`, `…-iosbackport.md`) are cross-referenced, not repeated, except
where external evidence changes the picture.

## TL;DR verdict

1. **No public project does what this repo does** — binary-patch a closed
   Swift 6.2/minOS-26 app to run on a Swift 5.7 runtime. Every public find is
   one of: (a) Apple's own forward back-deployment machinery (newer compiler
   patches an older runtime via a hook table in the main executable),
   (b) source-level backport libraries recompiled by the developer, (c) a
   bundled newer *dylib* for one additive feature (Concurrency, Span),
   (d) a from-scratch runtime for self-compiled binaries, or (e) Mach-O
   plumbing tools (insert_dylib, TrollFools, LiveContainer). Negative results
   are stated per-section below.
2. **The single sanctioned hook mechanism is Apple's CompatibilityOverride**
   system (§1). It is also the only public precedent for `__swift57_hooks`:
   upstream's own libraries (`libswiftCompatibility50/51/56.a`) and its unit
   test. There is no third-party `__swift57_hooks` shim example in the wild.
3. **For `swift_getAtKeyPath` there is no public custom walker/interposer.**
   The only public interposition of key-path machinery is InjectionNext/
   HotReloading hooking `swift_getKeyPath` (instantiation, not projection)
   with fishhook to cache objects (§3). The only public *reimplementation* of
   the projection ABI from measured behaviour is `tmc/swiftgo`'s Go
   `swiftkeypath` package, which is a spec for an asm-thunk validator.
4. **Swift 6-compiled-on-5.x-runtime crashes are documented upstream as
   compiler bugs fixed forward**, not shimmed (§5: issues #74333, #75155,
   #73327). The known 6.x-on-5.7 structural hazards are: CVW/layout-string
   metadata header (+1 word, `metadata[-2]`), signed descriptors
   (`0xae86`/`0xb5e3` authentication the 5.7 runtime does not do),
   `TrailingGenericContextObjects` growth (packs ≥5.9, invertible protocols
   ≥6.0, generic values ≥6.1) shifting `immediateMembersOffset`, and
   availability/bincompat checks keyed to the *executable's* SDK version.

---

## 1. `__swift56_hooks` / `__swift57_hooks` — Apple's CompatibilityOverride system

### 1.1 Mechanism (upstream, verified in source)

- `stdlib/public/CompatibilityOverride/CompatibilityOverride.h` (swiftlang/swift):
  section name is computed as `"__swift" SWIFT_VERSION_MAJOR SWIFT_VERSION_MINOR "_hooks"`
  for `swiftRuntimeCore` (→ `__swift57_hooks` on 5.7, `__swift62_hooks` on a 6.2
  runtime) and `"__s<major><minor>async_hook"` for `swift_Concurrency`
  (`__s57async_hook`, `__s_async_hook` in the 5.6-era spelling the app carries).
  https://github.com/swiftlang/swift/blob/main/stdlib/public/CompatibilityOverride/CompatibilityOverride.h
- `CompatibilityOverride.cpp`: the runtime looks **only in the main executable**
  (`_NSGetMachExecuteHeader()` + `getsectiondata("__DATA", …)`; a section in a
  dylib is never seen), requires `Size >= sizeof(OverrideSection)` or ignores
  the whole table, does not read the `version` word (write 0), and resolves the
  section pointer once via `swift_once`.
  https://github.com/swiftlang/swift/blob/main/stdlib/public/CompatibilityOverride/CompatibilityOverride.cpp
- Dispatch (header macro `COMPATIBILITY_OVERRIDE`): each overridable public
  symbol becomes a wrapper that `swift_once`-caches its slot and calls
  `Override(args…, originalImpl)` — **the original implementation is passed as
  a trailing argument** — or falls through to the static `…Impl`. Calling the
  exported symbol from inside a hook recurses; a hook must call `originalImpl`.
  Slots are PAC-signed with `SpecialPointerAuthDiscriminators::CompatibilityOverride`
  (auth at runtime; on arm64e synthesized fixups must be IA-key/0/no-diversity
  auth-binds — see local `existing-implementations-swift57hooks.md` §6.4.3).
- `CompatibilityOverrideRuntime.def` defines the slot order.
  https://github.com/swiftlang/swift/blob/main/stdlib/public/CompatibilityOverride/CompatibilityOverrideRuntime.def
  The 5.7 list (21 slots + version = 176 bytes) is: `dynamicCast`,
  `dynamicCastClass(Unconditional)`, `dynamicCastUnknownClass(Unconditional)`,
  `dynamicCastMetatype(Unconditional)`, `dynamicCastForeignClassMetatype(Unconditional)`,
  `conformsToProtocol`, **`getKeyPath`**, `getTypeByMangledNode`,
  **`getTypeByMangledName`**, `getAssociatedTypeWitnessSlow`,
  `getAssociatedConformanceWitnessSlow`, `dynamicCastObjCClass*`,
  `dynamicCastForeignClass*`. In 6.1, `OVERRIDE_CVW*` entries were **appended**
  (commit `30f195c7`, PR #78983) — appending is ABI-safe, reordering is not.
  **Use the 5.7 `.def`, not `main`'s.**
  Critically, the 5.7 list contains **no** `swift_getGenericMetadata`, **no**
  `swift_getAtKeyPath`, and **no** `swift_cvw_*` — those cannot be hooked this way.
- Forum thread on the versioning policy ("Shouldn't we need to load
  `swift55_hooks`?", 2021): section names are per-runtime-version because the
  `.def` may differ per release; 5.5 reused the 5.4 name since its `.def` was
  unchanged. https://forums.swift.org/t/shouldnt-we-need-to-load-swift55-hooks/52350

### 1.2 Who sets these up in the wild — Apple's compat libraries

- `stdlib/toolchain/Compatibility50/Overrides.cpp` (+ `Overrides.h`,
  `ProtocolConformance.cpp`, `KeyPath.cpp`), `Compatibility51/Overrides.cpp`,
  `Compatibility56/Overrides.cpp` in swiftlang/swift. Pattern:
  ```cpp
  struct OverrideSection { uintptr_t version;
  #define OVERRIDE(name,…) Override_##name name;
  #include "…CompatibilityOverride.def" };
  __attribute__((used, section("__DATA,__swift_hooks")))   // 5.0; __swift51_hooks / __swift56_hooks for 5.1/5.6
  OverrideSection Overrides = { .version = 0, .conformsToProtocol = swift50override_conformsToProtocol, … };
  __attribute__((weak, visibility("hidden"))) extern "C" char _swift_FORCE_LOAD_$_swiftCompatibility50 = 0;
  ```
  The `_swift_FORCE_LOAD_$_…` weak symbol exists so the static archive member is
  force-loaded **into the main executable** — the only image the runtime reads.
  Mirrored at https://github.com/xamarin/binding-tools-for-swift-reflector/blob/master/stdlib/toolchain/Compatibility50/Overrides.cpp
- `Compatibility56/Overrides.cpp` (fetched from `main`): its
  `RuntimeOverrideSection` in `__DATA,__swift56_hooks` is **empty**
  (`.version = 0` only — exactly the all-zero section found in the OpenCode
  binary), while its `ConcurrencyOverrideSection` in `__DATA,__s_async_hook`
  carries three populated task hooks (`swift56override_swift_task_create_common`,
  `…_task_future_wait`, `…_task_future_wait_throwing`) plus
  `__asm__(".linker_option \"-lc++\"")`. This is the shape our rename reuses.
- `Compatibility50/KeyPath.cpp`: `swift50override_getKeyPath(pattern, arguments, original)`
  plus `swift50override_keyPath_create` (allocates via `swift_allocObject(Self,
  3*sizeof(void*)+capacity, …)`, zeroes the KVC word, runs the initializer) —
  Apple's own back-deployed key-path *instantiator*, factored out in PR #25421
  "so bug fixes/extensions to the 5.1 runtime can be back-deployed to 5.0 using
  the compatibility override for swift_getKeyPath". This is the precedent that
  `getKeyPath` is *the* intended translation point, not `swift_getAtKeyPath`.
- `Compatibility50/ProtocolConformance.cpp`: `swift50override_conformsToProtocol`
  walks the superclass chain when `original` returns null (5.0 false-negative),
  and registers a dyld add-image callback rewriting NULL conformance-record
  descriptors to a dummy descriptor — directly relevant if 6.2 conformances on
  weakly-linked types fault on 5.7.
- `unittests/runtime/CompatibilityOverrideRuntime.cpp` (5.7 branch): builds the
  full 21-slot table into the test executable with
  `section("__DATA,__swift57_hooks")`, each override either marking itself ran
  or forwarding to `originalImpl`. **This is the only `__swift57_hooks` table
  construction in public code** and the reference shape for a shim hook
  (including the `TypeLookupErrorOr<TypeInfo>` empty-value specialization).
- `include/swift/Frontend/BackDeploymentLibs.def` + `lib/Driver/DarwinToolChains.cpp`:
  the toolchain force-loads `swiftCompatibility50`, `…51`,
  `swiftCompatibilityDynamicReplacements`, `swiftCompatibilityConcurrency` (≤5.4),
  `swiftCompatibility56` (≤5.6), `swiftCompatibilityPacks` (≤5.8, not forced)
  into executables whose `-runtime-compatibility-version` (or deployment target)
  is ≤ that version; accepted versions: `5.0|5.1|5.5|5.6|5.8|6.0|6.2|none`.
  **There is no Compatibility57 library** — nothing needed back-deployment to 5.7.
  PR #70627 documents the visibility caveat (`hidden` breaks autolinking).
- Known failure mode in the wild (Swift forums, 2025): apps linked with
  `-lswiftCompatibility50/51` crash at launch with
  `Symbol not found: __ZN5swift39swift51override…` when the archive isn't
  force-loaded — i.e. hook symbols must be reachable from the main executable.

**Adoptable:** our rename of the existing all-zero `__swift56_hooks` (0xb0 bytes,
identical 5.6/5.7 `.def`) to `__swift57_hooks` is exactly Apple's own empty-table
shape. Fill `getKeyPath` (plain C) and `getTypeByMangledName` (swiftcc, C++ with
5.7 headers) first; leave `getTypeByMangledNode` null until the ObjC-class-by-name
path needs it (Name hook → NameImpl → Node wrapper covers the rest). See local
`existing-implementations-swift57hooks.md` §2–3 for the slot table/signatures.

### 1.3 Concurrency analogue

`CompatibilityOverrideConcurrency.def` (`__s57async_hook` on 5.7,
`__s_async_hook` in 5.6-era binaries): 46 task/executor hooks.
PR #63192 ("Fixes for the compat56 library") documents a real ABI lesson:
`AsyncContext` lost its `AsyncContextFlags` field between 5.6-backdeploy copy
and the 5.7 runtime — copying a header from the wrong release caused "lots of
carnage". Forums thread on the iOS 15.0/15.1 structured-concurrency crash
(`swift56override_swift_task_future_wait_throwing` in the stack) confirms these
hooks fire in production on OS runtimes. **Adopt:** pin every shim struct to the
5.7 headers, never to 5.6-backdeploy or 6.2 copies.

---

## 2. Bundled newer-dylib back-deployment (the other public pattern)

Apple ships *some* new functionality as a separate dylib the app bundles;
dyld prefers the OS copy when present. This is the precedent for our overlay
dylibs, with an important limitation: it only works for additive features.

- **Concurrency back-deploy library** (`libswift_Concurrency.dylib`, pre-iOS 15):
  weak-linked `@rpath` dylib + static `libswiftCompatibilityConcurrency.a`
  whose symbols `dlsym(RTLD_DEFAULT,…)` the real runtime symbol first and fall
  back to `…Standalone` implementations. Deleted upstream in PR #68029 (2023);
  the Xcode-shipped copy is frozen at the oldest native version (Jordan Rose,
  forums.swift.org/t/new-xcode-old-libswift-concurrency-dylib/56754) — do not
  bundle hoping for 5.9+ symbols.
- **`libswiftCompatibilitySpan.dylib`** (Swift 6.2, PR #79703 "Build
  CompatibilitySpan shim", slavapestov): `Span`/`MutableSpan` are declared in
  `stdlib/public/core/Span/Span.swift` with
  `@available(SwiftCompatibilitySpan 5.0, *)`,
  `@_originallyDefinedIn(module: "Swift;CompatibilitySpan", SwiftCompatibilitySpan 6.2)`
  and (in `MutableSpan.swift`) `@backDeployed(before: SwiftStdlib 6.2)`. The
  toolchain ships `$TOOLCHAIN/usr/lib/swift-6.2/libswiftCompatibilitySpan.dylib`;
  Xcode's `CopySwiftLibs --back-deploy-swift-span` embeds it when
  `SDKSettings.json`'s `SwiftSpanMinimumDeploymentTarget` (26.0) > deployment
  target. Chromium's `ios/rules.gni` does the equivalent packaging for
  iOS 15–18 targets (https://chromium.googlesource.com/chromium/src/build/config/+/refs/heads/main/ios/rules.gni),
  and apple/swift-collections#732 + Darko Tasevski's writeup
  (https://darkotasevski.dev/writing/why-xcode-skips-libswiftcompatibilityspan-on-a-newer-simulator/)
  document the failure mode: a non-weak `@rpath/libswiftCompatibilitySpan.dylib`
  load command with the file not embedded = dyld abort at launch; Xcode decides
  via `TARGET_DEVICE_OS_VERSION` before `IPHONEOS_DEPLOYMENT_TARGET`.
  Counterexample in the same release: `InlineArray` is **not** back-deployed
  (needs the 26 runtime). **Adoptable technique:** `@_originallyDefinedIn` lets
  a type compiled into a compat module satisfy a client that imports the
  original module — the mangling-level trick our ordinal rebinding achieves
  mechanically for a prebuilt binary. And the packaging lesson: every
  overlay load command must be weak (see §7.3).
- **SE-0376 `@backDeployed`** (Swift 5.8): compiler-emitted thunks copy a
  function into clients with `#available` dispatch. Functions/methods only,
  statically dispatched only, own-module only, never types. Dead end for a
  closed binary, but it bounds what Apple itself can back-deploy.

---

## 3. `swift_getAtKeyPath` / key-path projection in the wild

### 3.1 Upstream implementations (the code to copy from)

- `stdlib/public/core/KeyPath.swift` (all versions): `_getAtKeyPath` is
  `@_silgen_name("swift_getAtKeyPath")` → `keyPath._projectReadOnly(from:)`.
  The walker: `getOffsetFromStorage()` fast path (pure-struct offset smuggled
  in the KVC word, ≥5.8), single-component fast path, then a temp-buffer loop
  opening existentials per component (`RawKeyPathComponent._projectReadOnly`
  handling `.struct`/`.class` offsets, `.get`/`.mutatingGetSet` getter thunks
  called as `(result, base, argPtr, argSize)`, optional chain/force/wrap).
  The Embedded-Swift variant in the same file (`#if hasFeature(Embedded)`,
  `project(current:currentType:)`) is the simplest public byte-level walker —
  struct/class offset arithmetic + getter invocation via
  `_swift_embedded_kp_invokeGetter`, no existential opening — and is the best
  template for a stored+computed fallback walker in a shim.
  https://github.com/swiftlang/swift/blob/main/stdlib/public/core/KeyPath.swift
- `stdlib/public/runtime/KeyPaths.cpp`: `swift_readAtKeyPath` /
  `swift_modifyAtWritableKeyPath` / `swift_modifyAtReferenceWritableKeyPath`
  are thin yield-once coroutine ramps that call
  `swift_getAtKeyPath(result, root, keyPath)` with `SWIFT_CC(swift)`
  (x8 = indirect result, x0 = root, x1 = keypath; Root/Value types come from
  the keypath object's isa generic args, **no metadata arguments**). Their ABI
  is explicitly "fixed for non-embedded Swift". Note these call
  `swift_getAtKeyPath` *intra-image* inside libswiftCore — neither fishhook
  nor app-image ordinal rebinding intercepts those calls.
- Docs: `docs/ABI/KeyPaths.md` (pattern = the only strictly-ABI part; buffer
  header bits 0–23 size, 30 reference-prefix, 31 trivial; component header
  bits 0–23 payload, 24–30 kind, 31 end-of-reference-prefix) — stale tag
  table, trust `SwiftShims/KeyPath.h` instead (tags External=0, Struct=1,
  Computed=2, Class=3, Optional=4, unchanged 5.7→6.2).
- Yuta Saito (@kateinoigakukun), "Swift KeyPath Internals",
  https://speakerdeck.com/kateinoigakukun/swift-keypath-internals — walkthrough
  of `_projectReadOnly` buffer/component decoding.

### 3.2 Public interpositions

- **InjectionNext / HotReloading** (johnno1962): `Sources/HotReloading/SwiftKeyPath.swift`
  — `hookKeyPaths()` fishhook-rebinds **`swift_getKeyPath`** (instantiation) to
  `@_cdecl("injection_getKeyPath")` with signature
  `@convention(c) (UnsafeMutableRawPointer pattern, UnsafeRawPointer arguments) -> UnsafeRawPointer`,
  saving the original (`save_getKeyPath`) via SwiftTrace's `rebindings`/
  `SwiftTrace.apply`. The replacement identifies the caller site
  (`dladdr` + demangle, `.body.getter` suffix, caller offset/index), caches and
  *recycles* previously instantiated keypath objects across code injections,
  retains the returned object, and forwards to the original otherwise.
  https://github.com/johnno1962/HotReloading/blob/main/Sources/HotReloading/SwiftKeyPath.swift
  Its issue #97 (2025) shows the complementary fact: crashes occur *inside*
  system `swift_getAtKeyPath` called from `KeyPath._projectReadOnly` in
  libswiftCore (frame `…$ss7KeyPathC16_projectReadOnly4fromq_x_tF + swift_getAtKeyPath + 20`),
  i.e. hooking `swift_getKeyPath` does not protect projection, and the
  `INJECTION_NOKEYPATHS` env var disables the hook. **Adopt:** the
  `@convention(c)` shape + saved-original tail-call + caller-site caching; do
  not expect it to intercept AttributeGraph/SwiftUI-internal calls — for those,
  only the `__swift57_hooks` `getKeyPath` slot (inside libswiftCore's wrapper)
  or a prologue hook on the libswiftCore symbol works.
- **`tmc/swiftgo`** (`swiftkeypath/swiftkeypath.go`, Go): independently
  *measured* the pattern layout and SwiftCC shapes by constructing patterns
  from scratch and invoking the runtime:
  pattern `+0` cache rel32 (8-byte aligned, writable, holds the instantiated
  object +1), `+4` generic env rel32, `+8`/`+12` root/value mangled-name rel32
  |1, `+16` KVC rel32, `+20` buffer header (trivial `0x80000000` | size),
  `+24` components (struct tag `1<<24`, mutable `0x00800000`, class-indirect
  `0x037ffffd`); `Path.Get` calls `swift_getAtKeyPath` via a swiftcall invoker
  with x8=result buffer, x0=root pointer, x1=keypath object, result at +1
  (caller must run the destroy witness). https://github.com/tmc/swiftgo/blob/v0.2.2/swiftkeypath/swiftkeypath.go
  **Adopt as spec** for a validator/fallback asm thunk: register use, ownership,
  pattern rel32 delta-adjustment when copying a pattern, and the alignment
  trap (cache word read atomically — misaligned pattern crashes inside the
  runtime with "load from misaligned raw pointer").

### 3.3 Negative result

No public project reimplements `KeyPath._projectReadOnly`/`swift_getAtKeyPath`
as a drop-in older-runtime walker, and no 6.x→5.x keypath-format translator
exists. Upstream deliberately froze the pattern format and back-deploys new
instantiation features via §1 instead. Any `swift_getAtKeyPath` shim here is
necessarily novel; keep it a validating guard + stored-offset fallback and do
translation at `swift_getKeyPath` (see local `existing-implementations-keypath.md` §6).

---

## 4. Runtime-function interposition techniques (general)

- **fishhook** (meta/fishhook, https://github.com/meta/fishhook):
  `rebind_symbols` rewrites `__nl_symbol_ptr`/`__la_symbol_ptr` slots by
  matching indirect-symbol-table names. Limits: only searches images at call
  time, only app-image imports — calls originating inside libswiftCore or a
  system framework that bound its own import are not intercepted. This is the
  structural reason `__swift57_hooks` (dispatched inside libswiftCore) is
  strictly stronger for `getTypeByMangledName`/`getKeyPath`.
- **SwiftTrace / InjectionIII** (johnno1962): modified fishhook plus vtable
  slot replacement for non-final Swift classes (witness-table patching for
  structs via protocols). https://github.com/johnno1962/SwiftTrace
- **Interposing SwiftCC functions** (Khudobakhshov, Medium 2023,
  https://medium.com/product-science-ai/interposing-swift-methods-using-fishhook-44862459be18):
  a Swift method cannot be cast to a C function pointer (curried/thick
  convention); self must be recovered by inline asm (`mov %0, x20` on arm64)
  and the replacement written in C with a saved original. Directly applicable
  caution for `swift_getGenericMetadata` / `swift_getTypeByMangledNameInContext2`
  (both SwiftCC; `MetadataResponse` returned in registers): use an asm thunk
  capturing x8/x0–x2 or a `@_silgen_name` Swift replacement, never a naive
  C cast. Jack Youstra's dylib-swizzling writeup
  (https://www.jackyoustra.com/blog/dylib-swizzling) adds the practical
  `@convention(thin)` + `rebinding(name: C-string with correct lifetime, …)`
  pitfalls.
- **objc_direct rebinding** (opa334/libundirect, https://github.com/opa334/libundirect):
  direct methods are unexported C functions, but the dyld shared cache retains
  their symbols; `libundirect_rebind` rebinds them to the class. Relevant only
  if a shim must call a direct method in a system binary.
- Swift forums ("How to hook dynamic casting runtime functions", 2021) confirm
  there is no official Swift API for hooking `swift_dynamicCast*` — the
  sanctioned route is the §1 hook slots (`dynamicCast`, `dynamicCastClass`, …),
  which is presumably not accidental.

---

## 5. Swift 6.x-compiled code on 5.x runtimes: documented breaks

### 5.1 Upstream crash issues (the breaks are compiler bugs, fixed forward)

- **#74333** "Runtime crash when compiling with Swift 6 and running on Swift
  5.X runtime" (2024-06): `TestGenericStruct<Date?>` and a `@propertyWrapper`
  generic over `Optional` crash on iOS 17/macOS 14 in
  `TargetMetadata::getTypeContextDescriptor` ← `getGenericArgs` ←
  `instantiateWitnessTable` (null metadata). Fixed by PR #74604 in the
  *compiler*, not the runtime. Lesson: generic-over-`Optional` witness
  instantiation is exactly where 6.x-on-5.7 breaks first.
  https://github.com/swiftlang/swift/issues/74333
- **#75155** "ABI incompatibility between Swift 5 & 6 with inherited protocols"
  (2024-07): a resilient Swift-5-built library called from Swift 6 crashes in
  the dispatch thunk for the *inherited* protocol method (`ldr x9,[x4,#0x8]`
  on a bad witness table); regression from commit `b333fb1`, fixed by PR #75769.
  Lesson: inherited-protocol witness-table layout is compiler-version-sensitive;
  the reverse direction (5.7 runtime completing 6.2 conformance descriptors) is
  the analogous risk here.
  https://github.com/swiftlang/swift/issues/75155
- **#73327** (kateinoigakukun): SwiftPM snapshots crash on macOS 14 because
  `_stdlib_isOSVersionAtLeast(9999,…)` always returns true (PR #22658), so
  `@available(macOS 9999)` symbols are referenced at runtime but absent from
  the OS stdlib. Lesson for us: spoofing SDK/minOS upward (or interposing
  availability) can *cause* references to 6.2-only symbols — cf. LiveContainer's
  SDK-version spoofing being needed in the opposite direction (§7.2).
  https://github.com/apple/swift/issues/73327

### 5.2 Metadata / descriptor layout deltas (verified upstream)

- **CVW / layout strings (≥5.9):** value-type metadata header grew one word:
  PAC-signed `layoutString` (discriminator `0x8b65`, descriptor flag bit 4
  `HasLayoutString`) at `metadata[-2]`, VWT still at `metadata[-1]`; class
  header likewise (destroy word between). New entry points
  `swift_cvw_allocateGeneric{Value,Class}MetadataWithLayoutString`,
  `swift_cvw_init{Struct,Enum…}MetadataWithLayoutString`, generic witnesses
  `swift_cvw_destroy`, `swift_cvw_singlePayloadEnumGeneric_getEnumTag`, …
  that read `metadata[-2]`. Upstream test
  `layout_string_witnesses_dynamic.swift` is marked
  `UNSUPPORTED: back_deployment_runtime`. PRs #62059, #64023 (layout strings),
  #78983 (made CVW functions CompatibilityOverride-able and renamed
  `swift_generic_*`→`swift_cvw_*` in 6.1). **Consequence:** forwarding a
  `swift_cvw_*WithLayoutString` name to the 5.7 classic allocator corrupts the
  word at `−2` and installs layout-string-reading witnesses on 1-word-header
  metadata. A shim must either allocate the 2-word header and port the bounded
  CVW subset from `stdlib/public/runtime/BytecodeLayouts.cpp`, or translate
  patterns back to classic allocation — never alias the names. (Detail: local
  `existing-implementations-swiftrt.md` §3.)
- **Signed descriptors:** `swift_getTypeByMangledNameInContext2` /
  `…InMetadataState2` / `swift_getOpaqueTypeMetadata2` (availability
  `SignedDescriptorAvailability` in `include/swift/Runtime/RuntimeFunctions.def`)
  differ from the vs-less forms only by
  `swift_auth_data_non_address(context, ContextDescriptor=0xb5e3)` before the
  identical impl (`stdlib/public/runtime/MetadataLookup.cpp`). Likewise 6.x
  `swift_getGenericMetadata` first authenticates `description` with
  `TypeDescriptor=0xae86`; 5.7's does not. **Adopt:** strip with the correct
  discriminator (`ptrauth_strip` process-independent-data `0xb5e3`/`0xae86`)
  then forward — a one-line shim; forwarding the raw signed pointer makes 5.7
  dereference a PAC-tagged address. Independent confirmations:
  `swift_runtime_sys` (Rust) `MetadataIntrospection.rs` and `cidre`
  `src/cidre/swift/abi.rs` (`type_by_mangled_name` wrapper calling
  `…InContext2` with null context).
- **`swift_getGenericMetadata` cache/pattern semantics:** cache key =
  descriptor + `NumKeyArguments` key arguments (params − concrete-constrained
  + conformances; Jordan Rose's table in §6). 6.x `GenericContext.h` notes the
  former `NumExtraArguments` field must be flags and "must remain zero when
  backward deploying to Swift 5.7 or earlier" — i.e. 6.2 generic signatures rely
  on it being zero, good news for forwarding.
- **`TrailingGenericContextObjects` growth** (Swift forums, 2025-06,
  https://forums.swift.org/t/objects-of-trailinggenericcontextobjects/80695):
  `GenericPackShapeHeader/Descriptor[]` inserted before the class-specific
  trailing objects in 5.9, `ConditionalInvertibleProtocolSet/…` in 6.0,
  `GenericValueHeader/Descriptor[]` in 6.1 — shifting `TargetResilientSuperclass`
  and hence `immediateMembersOffset` for any 6.2 class descriptor the 5.7
  runtime parses. **Adopt:** in any descriptor-walking shim, compute trailing
  offsets from the actual counts/flags present, and log descriptors whose
  flags indicate packs/invertible/generic-value sections; expect misreads
  otherwise.
- **`swift_initClassMetadata2`:** signature is stable
  (`MetadataDependency (self, flags, numFields, fieldTypes, fieldOffsets)`,
  SwiftCC; vs v1 void/C with `allowDependency=false`) via
  `_swift_initClassMetadataImpl` in `Metadata.cpp`. The 5.7→6.2 risk is inside:
  superclass resolution by mangled name, default-override tables
  (`hasOverrideTable`/`hasDefaultOverrideTable` ancestor walk),
  `_objc_realizeClassFromSwift` weak-check branch, and
  `swift_updateClassMetadata2`. Jordan Rose's simplified reimplementation
  (§6) shows the minimal correct sequence. **Adopt:** if a shim must complete
  class metadata, delegate to the 5.7 original rather than reimplementing;
  only the *pattern/allocation* side (CVW) needs porting.
- **Completion / "instantiation observers":** there is no public
  `swift_registerInstantiabilityObserver`/EE-observer API. Upstream's mechanism
  is the metadata-cache wait queue: `GenericCacheEntry::tryInitialize`
  (`stdlib/public/runtime/GenericCacheEntry.h`) calls the pattern's
  `CompletionFunction(metadata, &context, pattern)`, defers on returned
  `MetadataDependency`, and `publishCompleteMetadata` stores into the
  descriptor's instantiation cache; `SingletonMetadataCacheEntry` is analogous.
  A shim that instantiates metadata itself must either replicate this deferral
  or force `Complete` and accept cycle risk (Jordan Rose explicitly does the
  latter). This is the correct mental model for "EE"/instantiation hooks:
  hook the pattern's completion function return, don't look for an observer registry.

### 5.3 Bincompat / SDK-version gates (a spoofable lever)

- `stdlib/public/runtime/Bincompat.cpp`: `_swift_stdlib_isExecutableLinkedOnOrAfter(version)`
  consults (a) env `SWIFT_BINARY_COMPATIBILITY_VERSION` — only values in
  `knownVersions` (5.6.0, 5.7.0) are honoured, and only in non-restricted
  processes; (b) on Apple platforms, `dyld_program_sdk_at_least()` against a
  hardcoded version map (spring/fall 2022 …). `_SwiftStdlibVersion.current`
  exists since 5.7 (`stdlib/public/core/Availability.swift`), with constants
  up to `v6_5_0` in current stdlib source.
- **Hypothesis (no public impl found):** rebinding the app's import of
  `_swift_stdlib_isExecutableLinkedOnOrAfter` to a shim that returns true for
  ≤6.2 queries would flip stdlib/overlay branches to their post-5.7 behaviour.
  Dangerous in the #73327 direction (newer branches reference newer symbols);
  test per-symbol. The env-var route cannot fake 6.2 on a 5.7 runtime
  (unknown versions are rejected with a warning).

---

## 6. From-scratch runtime reimplementations (specs to copy code from)

- **ppc-swift / "Swift on Mac OS 9"** (Jordan Rose, belkadan.com blog series
  Aug–Oct 2020; sources at https://belkadan.com/source/ppc-swift-project):
  a stripped-down Swift runtime written in Swift. Posts include complete
  working implementations of `swift_allocObject`/`swift_retain`/`swift_release`
  (simplified biased refcount), `swift_allocateGenericValueMetadata`,
  `swift_getGenericMetadata` (cache key = descriptor + key arguments via
  `CFDictionary` keyed on raw argument words, lazy cache in the descriptor's
  instantiation-cache slot, `instantiationFunction` then `completionFunction`
  if incomplete, critical-region lock), and `swift_initClassMetadata2`
  (`getSuperclassMetadata` → `copySuperclassMetadataToSubclass` →
  `initClassFieldOffsetVector`). Explicitly does **not** handle metadata
  cycles/completion deferral, ObjC interop, or PAC. Best readable skeleton for
  a shim-side generic-metadata allocator; blog index:
  https://belkadan.com/blog/tags/swift-runtime/ (Type Metadata,
  Uniquing Caches, Class Metadata Initialization posts).
- **Embedded Swift runtime** (`stdlib/public/core/EmbeddedRuntime.swift` and
  the embedded paths in `KeyPath.swift`): the upstream minimal walker using
  `_swift_embedded_metadata_get_size/_align_mask/_destroy`,
  `_swift_embedded_kp_invokeGetter` — a second, simpler reference than the
  classic existential-heavy walker.

---

## 7. Framework-overlay backports & binary-patching precedents

### 7.1 Source-level backport libraries (algorithms/specs only)

All of these are recompiled by the developer's compiler; none can supply a
symbol to a prebuilt binary. Transferable content is fallback algorithms:

- **Point-Free Perception** (https://github.com/pointfreeco/swift-perception;
  blog https://www.pointfree.co/blog/posts/129-perception-a-back-port-of-observable):
  a renamed copy of upstream Observation sources (`@Perceptible`,
  `_PerceptionRegistrar`); `PerceptionRegistrar` forwards to the native
  `ObservationRegistrar` on iOS 17+ (existential-open + `unsafeDowncast` of
  the keypath) and falls back otherwise. Perception 2.0 (2025-07) backports
  Swift 6.2 `Observations`. Ceiling for us: pre-17 SwiftUI never installs
  tracking, so a rehosted registrar still has no subscriber on 16.1.
- **Dave DeLong's `Backport<Content>` pattern**
  (https://davedelong.com/blog/2021/10/09/simplifying-backwards-compatibility-in-swift/),
  **shaps80/SwiftUIBackports**, **superwall/iOS-Backports**,
  **EmadBeyrami/SwiftUIBackportKit**, **swiftaddict.com/blog/backport**
  (backports `onChange` via `onReceive(Just(...))`, `Transition` via
  `AnyTransition.modifier(active:identity:)` + `.asymmetric`, scoped
  transactions via `ViewModifier`): fallback-modifier specs usable as the
  spec catalogue for overlay symbols. All confirmed source-level; DeLong
  documents the hard limit (new *types*/environment keys don't backport by
  branching).

### 7.2 Binary-level precedents (closest to this repo)

- **Revenant** (kern0x1b/revenant): toolchain + per-framework
  `lib<Name>Backports.dylib`s for running newer Swift apps on iOS 6+.
  `docs/explanation/backports-loading.md` (fetched) explains two-level
  binding (a merely-loaded dylib cannot satisfy an import naming another
  library — flat-namespace only) and gives the adoptable patterns:
  ObjC class proxies (`RevenantX` in `frameworks/Backports/src/revenant_alias.h`,
  `_OBJC_CLASS_$_X` alias, `+load` registers a runtime subclass named `X`
  when the system lacks it, `attach.c` reparents/adopts methods+protocols at
  load); Swift overlays in `frameworks/Backports/src/<Framework>/*.swift`
  that implement over their own C/ObjC layer and **never forward Swift
  symbols to the system's** (value-type layouts belong to the defining
  module); and a `rebind` tool for prebuilt images that rewrites import
  ordinals + adds the backports load command — the same two operations our
  patcher performs. https://github.com/kern0x1b/revenant/blob/main/docs/explanation/backports-loading.md
- **LiveContainer** (https://livecontainer.github.io/docs/development/architecture):
  `LCMachOUtils`/`LCPatchExecSlice` rewrites guest executables
  (`MH_EXECUTE→MH_DYLIB`, `__PAGEZERO` shrink to `0xFFFFC000/0x4000`, inject
  `LC_LOAD_DYLIB`/`LC_ID_DYLIB`), and `Dyld.m` fishhooks dyld's
  `_NSGetExecutablePath` and `dyld_program_sdk_at_least`/
  `dyld_get_program_sdk_version` to return the *guest's* SDK version.
  Adoptable: the SDK-spoof hook shape if availability branches misbehave.
- **TrollFools** (Lessica/TrollFools) + **insert_dylib** (tyilo/insert_dylib)
  + **ChOma** (opa334/ChOma): the canonical in-place injection pipeline
  (`insert_dylib --weak`, fake-sign, `ct_bypass`). **SliceFixup** (opa334)
  is a smaller relevant tool: dyld prefers the old arm64e-ABI slice, so it
  removes the incompatible slice by editing only the FAT header — keep in
  mind if a fat binary's slice selection fights the patcher.

### 7.3 Weak-link discipline (repeatedly documented failure mode)

Launching an app that strongly links a framework introduced after the target
OS aborts in dyld before any shim constructor runs, regardless of
`#available` guards: JuniperPhoton, "Addressing SwiftData Weakly Linking
Issues on iOS 16" (2025, https://juniperphoton.substack.com/p/addressing-swiftdata-weakly-linking)
— fix is Optional linking / `-weak_framework SwiftData`, or declaring package
platform iOS 15 to force weak linking (SwiftData is wrongly strong-linked for
iOS 16 packages because `PersistentIdentifier` is @available iOS 16);
SDWebImageSwiftUI docs (`-weak_framework SwiftUI -weak_framework Combine`);
Jaxter2017/swiftui_xcode16_bug (Capacitor apps crash ≤iOS 17 loading
`SwiftUICore`, iOS 18-only; workaround `-weak_framework SwiftUICore`).
**Adopt:** in the patched IPA every new-framework load must be
`LC_LOAD_WEAK_DYLIB` *and* every import from it weak-bit set; verify with
`otool -L` that no `weak` is missing.

### 7.4 Clean-room reimplementations (not adoptable on device, useful as specs)

- **OpenSwiftUI / OpenAttributeGraph** (OpenSwiftUIProject): reimplemented
  AttributeGraph + SwiftUI; uses the experimental `AvailabilityMacro=`
  compiler feature (swift#65218) to remap availability to iOS 13;
  `INTEGRATION.md` warns iOS *device* builds are unsupported (AttributeGraph
  missing device symbols) and the private renderer ABI covers only
  iOS 18.5–<26. https://github.com/OpenSwiftUIProject/OpenSwiftUI ,
  https://github.com/OpenSwiftUIProject/OpenAttributeGraph
  The `AvailabilityMacro` idea is the one transferable trick: building our
  overlay with an old compiler while pretending newer availability, if a
  symbol's *declaration* (not implementation) blocks compilation.

---

## 8. Negative results (searched, not found)

- No public `__swift57_hooks` shim/dylib example outside upstream's unit test
  and the Compatibility50/51/56 libraries (§1.2).
- No public `swift_getAtKeyPath` interposer or custom `_projectReadOnly`
  walker for older runtimes (§3.3).
- No opa334/Procursus "SwiftUI backport" dylib: opa334's relevant public work
  is ChOma/TrollStore/opainject/libundirect/SliceFixup (Mach-O/signing/
  injection plumbing); Procursus debs are build infrastructure. No public
  project overlays a newer SwiftUI/Observation framework dylib onto an older
  OS for third-party apps (jailbreak "feature backports" reimplement system
  UI in SpringBoard; they export no Swift symbols to apps).
- No public "Swift runtime compatibility layer" dylib for 6.x-on-5.x; the
  closest artefacts are Apple's own per-feature shims (§2) and the
  from-scratch runtimes in §6 (self-compiled binaries only — a bundled newer
  libswiftCore is inert next to OS SwiftUI/Foundation bound to the system
  runtime, per swift.org's ABI-stability post,
  https://www.swift.org/blog/abi-stability-and-apple/).
- No public instantiation-observer/EE hook API (§5.2); the mechanism is the
  completion-function/metadata-cache machinery.

## 9. Ranked adoptable techniques for this repo

| # | Technique | Source | Target symbol(s) | Notes |
|---|---|---|---|---|
| 1 | Strip signed descriptor (`0xb5e3` context / `0xae86` type) then forward to 5.7 impl | upstream `MetadataLookup.cpp`, `Metadata.cpp` | `…InContext2`, `swift_getGenericMetadata` | One-liner each; verify PAC bits on entry logs |
| 2 | `__swift57_hooks` table in main executable (rename existing `__swift56_hooks`), fill `getKeyPath` + `getTypeByMangledName`, forward everything else to `originalImpl` | Compatibility50/56 `Overrides.cpp`, upstream unittest | `swift_getKeyPath`, `swift_getTypeByMangledName` (+ internal callers: AttributeGraph, `…InContext*`) | Use 5.7 `.def` order; hook must not call exported symbol (recursion) |
| 3 | Keypath guard at `swift_getAtKeyPath`: read-only buffer walk (BH/tags/bodySize/PAC-auth getters), stored-only fallback via offset sum, else zero-fill+log | swiftgo measured layout; Embedded walker in `KeyPath.swift` | `swift_getAtKeyPath` (x8/x0/x1 asm thunk or `@_silgen_name` Swift) | Intra-libswiftCore calls bypass this — guard is defence-in-depth, translation belongs at `swift_getKeyPath` |
| 4 | Descriptor trailing-object accounting (packs/invertible/generic-values) in any descriptor walk | forums 2025-06; `GenericContext.h` | `swift_getGenericMetadata` shim, typeref decoder | Expect `immediateMembersOffset` skew on 6.2 class descriptors |
| 5 | CVW: allocate 2-word header, port bounded `BytecodeLayouts.cpp` subset; never alias `swift_cvw_*WithLayoutString` → classic allocators | upstream PR #62059/#64023/#78983; ppc-swift skeleton | `swift_cvw_allocate…`, `swift_cvw_init…`, `swift_cvw_*` witnesses | Upstream marks these `UNSUPPORTED: back_deployment_runtime` |
| 6 | Weak-link every new framework load (LC + per-import weak bits) | SwiftData/SwiftUICore writeups; SDWebImage docs | SwiftUI/Observation/SwiftData/etc. load commands | Dyld abort precedes all constructors if strong |
| 7 | Proxy-class pattern for ObjC classes absent on 16.1 (alias `_OBJC_CLASS_$_X`, register subclass in `+load`, adopt protocols) | Revenant `revenant_alias.h`/`attach.c` | missing Foundation/SwiftUI ObjC classes | Two-level binding means the alias must be reachable via the rebound ordinal |
| 8 | SDK/bincompat spoofing (`dyld_program_sdk_at_least` hook; optionally rebind `_swift_stdlib_isExecutableLinkedOnOrAfter`) | LiveContainer `Dyld.m`; `Bincompat.cpp` | availability branches in overlays/app | Hypothesis for the latter; env var can't fake 6.2 on 5.7 |
| 9 | Fishhook rebinding of app-image imports with saved-original tail-call | InjectionNext `SwiftKeyPath.swift`; fishhook | app-image `swift_getKeyPath`, any app-only symbol | Does not cover intra-framework/libswiftCore calls |

## 10. Source index (primary URLs)

- CompatibilityOverride: `CompatibilityOverride.h/.cpp`, `CompatibilityOverrideRuntime.def`,
  `CompatibilityOverrideConcurrency.def` — https://github.com/swiftlang/swift/blob/main/stdlib/public/CompatibilityOverride/
  Compat libs: `stdlib/toolchain/Compatibility50/{Overrides.cpp,Overrides.h,ProtocolConformance.cpp,KeyPath.cpp}`,
  `Compatibility51/Overrides.cpp`, `Compatibility56/Overrides.cpp` (same repo);
  `BackDeploymentLibs.def` — https://github.com/swiftlang/swift/blob/main/include/swift/Frontend/BackDeploymentLibs.def ;
  PRs #25030, #25421, #63192, #68029, #70627, #78983.
- KeyPath: https://github.com/swiftlang/swift/blob/main/stdlib/public/core/KeyPath.swift ;
  `stdlib/public/runtime/KeyPaths.cpp`; `docs/ABI/KeyPaths.md`;
  InjectionNext/HotReloading `Sources/HotReloading/SwiftKeyPath.swift`;
  tmc/swiftgo `swiftkeypath/swiftkeypath.go`; kateinoigakukun SpeakerDeck (above).
- ABI breaks: swiftlang/swift issues #74333, #75155, #73327; PRs #62059, #64023,
  #74604, #75769; `Bincompat.cpp`, `Availability.swift`, `GenericContext.h`,
  `RuntimeFunctions.def` (`SignedDescriptorAvailability`); forums
  TrailingGenericContextObjects (2025-06) and `swift55_hooks` (2021).
- Span back-deploy: PR #79703; `stdlib/public/core/Span/Span.swift`;
  apple/swift-collections#732; Chromium `ios/rules.gni`; Darko Tasevski writeup.
- Runtime reimpls: belkadan.com ppc-swift project + blog series (Heap Objects,
  Type Metadata, Uniquing Caches, Class Metadata, Class Metadata Initialization).
- Overlays/patching: pointfreeco/swift-perception (+ blog #129, Perception 2.0);
  shaps80/SwiftUIBackports; superwall/iOS-Backports; davedelong.com Backport post;
  swiftaddict.com/blog/backport; kern0x1b/revenant `backports-loading.md`;
  LiveContainer architecture docs; Lessica/TrollFools; tyilo/insert_dylib;
  opa334/{ChOma,SliceFixup,libundirect}; meta/fishhook; johnno1962/{SwiftTrace,InjectionNext};
  OpenSwiftUIProject/{OpenSwiftUI,OpenAttributeGraph};
  JuniperPhoton SwiftData weak-linking post; SDWebImageSwiftUI backward-deployment docs;
  Jaxter2017/swiftui_xcode16_bug.
