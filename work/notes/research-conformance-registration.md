# Registering `__swift5_proto` with the 5.7 runtime / dyld-cache lookup path

Sources (all line refs to the fetched files):

- `swiftlang/swift@swift-5.7-RELEASE`: `stdlib/public/runtime/ProtocolConformance.cpp` (1388 lines),
  `ImageInspectionMachO.cpp`, `ImageInspection.h`, `ImageInspectionCommon.h`,
  `Metadata.cpp`, `EnvironmentVariables.{cpp,def}`,
  `include/swift/Runtime/{Metadata,Casting,Config,EnvironmentVariables}.h`,
  `stdlib/public/SwiftShims/Visibility.h`, `Bincompat.cpp`.
- `apple-oss-distributions/dyld`: `include/mach-o/dyld_priv.h` (main),
  `dyld/DyldAPIs.cpp` at tags `dyld-940`, `dyld-960`, `dyld-1042.1`, and main.
  Dyld tag → iOS version mapping is **not** verified here; dyld-side statements
  per tag are flagged as such, with on-device checks in §5.

Complements `research-conformance-62.md` (esp. §5 registration, §6.1 lookup, §7 H4).

---

## 0. Verdict

**Yes.** A compat-dylib constructor can register the app image's `__swift5_proto`
section with the 5.7 runtime, via one **exported C symbol**:

```c
// resolved once, e.g. dlsym(RTLD_DEFAULT, "swift_registerProtocolConformances")
void (*reg)(const void *begin, const void *end) = ...;
reg(sectionStart, sectionStart + sectionSize);   // 4-byte records, see §1.3
```

- Declaration: `include/swift/Runtime/Metadata.h` (`swift-5.7-RELEASE`) lines 829–832,
  annotated `SWIFT_RUNTIME_EXPORT`.
- `SWIFT_RUNTIME_EXPORT` = `extern "C"` + `visibility("default")` on Mach-O
  (`stdlib/public/SwiftShims/Visibility.h:213-217`, `:138`), i.e. plain C symbol
  `_swift_registerProtocolConformances` exported from libswiftCore. (Verify on device, §5.1.)
- Definition `ProtocolConformance.cpp:618-623` calls the internal
  `_registerProtocolConformances` (`:543-550`): `SectionsToScan.push_back` + `Cache.clear()`.
  **It bypasses the dyld skip logic entirely** — no `inSharedCache` /
  `_dyld_has_preoptimized_swift_protocol_conformances` check (contrast §1.2). This is
  the supported entry for statically-linked/em­bedded runtimes ("Register a block of
  protocol conformance records for dynamic lookup", `Metadata.h:829`).

Caveats, in decreasing subtlety — registration alone does **not** fix every NULL:

1. **Definitive-failure short-circuit bypasses registration.** In
   `swift_conformsToProtocolMaybeInstantiateSuperclasses`, the dyld query runs
   *before* the cache check and the section scan, and a definitive failure returns
   `{nullptr, false}` immediately (`ProtocolConformance.cpp:985-995`, §2.1). A manually
   registered section is never scanned in that case. Mitigations: keep the own-scan
   interposer fallback (`research-conformance-62.md` §8, already in `compat/compat.c:3522ff`),
   and/or kill dyld optimizations via env before first lookup (§3.3). Evidence that
   the shipped iOS 16.1 dyld ever *produces* `definitive_failure` for this lookup is
   weak — see §2.4; test on device (§5.2).
2. **Registration does not fix 6.2 descriptor misreads.** A registered section is
   scanned by 5.7 code (`:1038-1075`), which calls 5.7
   `Descriptor::getWitnessTable` → `_checkGenericRequirements` (unknown-kind bail,
   §7-H2 of prior note) and 5.7 trailing-object offsets (pack shift, §7-H1). Plain
   non-conditional, non-pack conformances (the DependencyKey shape) instantiate
   correctly once registered.
3. Manual registration **clears the negative cache** (`:547-549`), so conformances
   already negatively cached before the compat constructor runs are re-scanned.
4. Duplicate registration (section already registered via the image callback) is
   benign for correctness: no dedup in `_registerProtocolConformances` (`:543-550`),
   the scan simply processes duplicate records into the same `foundWitnesses` entry
   (`:1050-1055`) and re-derives the same witness table. Cost is scan time only.
   Guard with a once-per-image-base flag anyway.

Also with §5.7-H4 revised: in every open-source dyld snapshot examined, the
on-disk/shared-cache APIs **never return `definitive_failure`**, and in
`dyld-940`/`dyld-960` the on-disk APIs don't exist at all (weak symbols null →
Swift synthesises `not_found`). The registration-skip branch is therefore the
more plausible H4 mechanism than the definitive-failure branch — final answer
requires the on-device symbol checks in §5.

---

## 1. How `__swift5_proto` sections are registered (Q1)

### 1.1 Trigger chain

1. **Lazy state.** `static Lazy<ConformanceState> Conformances;`
   (`ProtocolConformance.cpp:538`), constructed on first `Conformances.get()`
   (first `swift_conformsToProtocol`, `swift_registerProtocolConformances`, …).
2. **Constructor** `ConformanceState::ConformanceState()` (`:449-484`):
   - `scanSectionsBackwards = bincompat::useLegacyProtocolConformanceReverseIteration()`
     (`:450-451`);
   - dyld-cache range setup (§2.2, `:454-478`);
   - **last line** `:483` `initializeProtocolConformanceLookup();` — comment:
     "This must run last, as it triggers callbacks that require
     ConformanceState to be set up." (`:481-482`)
3. **Image-callback registration** (`ImageInspectionMachO.cpp:150-154`):

   ```cpp
   void swift::initializeProtocolConformanceLookup() {
     REGISTER_FUNC(
         addImageCallback<TextSegment, ProtocolConformancesSection,
                          addImageProtocolConformanceBlockCallbackUnsafe>);
   }
   ```

   with `TextSegment="__TEXT"`, `ProtocolConformancesSection="__swift5_proto"`
   (`ImageInspectionMachO.cpp:38-39`, `48`), section-name macro
   `MachOProtocolConformancesSection "__swift5_proto"` (`ImageInspectionCommon.h:29`).
   `REGISTER_FUNC` (`ImageInspectionMachO.cpp:127-136`): on iOS 13+ with ObjC
   interop it is **`objc_addLoadImageFunc`**; fallback
   `_dyld_register_func_for_add_image`. (On iOS 16.1 the ObjC branch is taken.)
   `objc_addLoadImageFunc` semantics include replay for already-loaded images —
   that is what makes registration-timing (state built long after launch) work;
   the dyld fallback branch does not replay, which is why the runtime prefers ObjC.
4. **Per-image callback** `addImageCallback` (`ImageInspectionMachO.cpp:59-75`):
   `getsectiondata(mh, "__TEXT", "__swift5_proto", &size)`; null → return;
   else `CONSUME_BLOCK(mh, section, size)`. (The `vmaddr_slide` overload at
   `:79-81` just forwards.) Called by dyld/ObjC for every image load after
   registration, including `dlopen`-ed/injected images — no install-method
   distinction at this layer (§4).
5. **Consumer** `swift::addImageProtocolConformanceBlockCallbackUnsafe(base, conformances, size)`
   (`ProtocolConformance.cpp:552-607`), with dyld skip (§1.2), else
   `_registerProtocolConformances(C, ConformanceSection{conformances, conformancesSize})`
   (`:605-606`).

`ConformanceSection` is `{Begin, End}` record pointers (`:359-378`); the
`(ptr, size)` ctor sets `End = ptr + size` (`:366-370`). Records are
`ProtocolConformanceRecord` = one int32 relative pointer each (prior note §5;
stride 4, size asserted multiple-of-record at `:555-556`).

### 1.2 The Unsafe callback's dyld skip (registration side)

`addImageProtocolConformanceBlockCallbackUnsafe`, `:561-602` (compiled only
under `USE_DYLD_SHARED_CACHE_CONFORMANCE_TABLES`, `:89-91`):

```cpp
if (!dyld_shared_cache_some_image_overridden()) {          // :574
  if (C.inSharedCache(conformances)) {                     // :577
    /* skip; only kept in DyldOptimizedSections if validateDyldResults */ 
    return;                                                // :583
  } else if (&_dyld_has_preoptimized_swift_protocol_conformances &&
             _dyld_has_preoptimized_swift_protocol_conformances(mh)) {  // :585-587
    /* dyld may optimize images outside the shared cache. Skip those too. */
    return;                                                // :594
  }
}
_registerProtocolConformances(...);                        // :605-606
```

Notes:

- **Not gated** on `dyldOptimizationsActive()` / version / env (contrast §2.2) —
  it is gated only by compile-time `USE_DYLD_SHARED_CACHE_CONFORMANCE_TABLES`
  and, at runtime, on `!dyld_shared_cache_some_image_overridden()`.
- `inSharedCache` is range membership in the dyld shared cache
  (`ConformanceState::inSharedCache`, `:438-441`) — app/injected images are
  outside, so this branch only fires for system images.
- The preoptimized branch is the app-image-relevant one. Dyld side
  (`dyld-1042.1:DyldAPIs.cpp:2400-2421`; identical in main `:2861-2885`):
  returns true iff the image `hasSwift()`, the process PrebuiltLoaderSet exists
  with `hasOptimizedSwift()`, and the `mach_header*` pointer-matches a loader in
  that set (`:2412-2418`). I.e. dyld built a saved "app closure" containing
  optimized-Swift tables and this image is in it. In `dyld-940`/`dyld-960`
  `DyldAPIs.cpp` there is **no** `_dyld_has_preoptimized_swift_protocol_conformances`
  at all (searched `on_disk`, `preoptimized_swift`, `definitive`: zero hits;
  only `_dyld_find_protocol_conformance` at `dyld-960:2200`) → Swift's weak
  `&_dyld_has_preoptimized...` (`ProtocolConformance.cpp:60-61`, `585`) is null
  → branch dead on such a dyld.
- Worked example in the comment (`:562-573`): if any shared-cache image is
  overridden, the prebuilt table is unusable for cross-image conformances, so
  *all* sections (even shared-cache ones) are scanned — skip disabled globally.

### 1.3 Manual registration from an external dylib

Yes — §0. The impl (`ProtocolConformance.cpp:618-623`):

```cpp
void swift::swift_registerProtocolConformances(const ProtocolConformanceRecord *begin,
                                               const ProtocolConformanceRecord *end){
  auto &C = Conformances.get();
  _registerProtocolConformances(C, ConformanceSection{begin, end});
}
```

- `Conformances.get()` forces lazy init (including callback registration, §1.1,
  which replays already-loaded images first — synchronously, before this push).
- No dyld-skip check of any kind: unconditional push onto `SectionsToScan`
  (`:545`) + `Cache.clear()` (`:549`).
- Requirements on the caller: `begin..end` must point at live, relocated
  `ProtocolConformanceRecord`s (int32s) in the target image — i.e. a compat
  *constructor* (post-relocation) is the right time; `end = begin + count`
  (equiv. sectionStart+size). Section location: reuse the project's manual
  section finder (`compat/compat.c:1999` notes `getsectiondata()` faults in
  libmacho; compat already enumerates images and locates `__swift5_proto` at
  `compat/compat.c:3562-3574`).
- The safe wrapper `swift::addImageProtocolConformanceBlockCallback`
  (`ProtocolConformance.cpp:609-616`; decl `ImageInspection.h:86-88`) just does
  `Conformances.get()` then the **Unsafe** callback — still dyld-skippable — and
  unlike `swift_registerProtocolConformances` it has **no**
  `SWIFT_RUNTIME_EXPORT`, so its mangled C++ symbol is hidden/internal in
  libswiftCore. Do not use it; `swift_registerProtocolConformances` is strictly better.

---

## 2. `swift_conformsToProtocolImpl` / dyld lookup path (Q2)

### 2.1 Call order

Exported `swift_conformsToProtocol` (`Casting.h:243-245`, `SWIFT_RUNTIME_EXPORT`)
→ CompatibilityOverride → `swift_conformsToProtocolImpl` (`:1125-1149`: try
without instantiating superclasses, retry with if `hasUninstantiatedSuperclass`)
→ `swift_conformsToProtocolMaybeInstantiateSuperclasses` (`:973-1123`):

1. **Dyld first** (only if `C.dyldOptimizationsActive()`, `:985`): iterate the
   (maybe incomplete) superclass chain calling `findConformanceWithDyld`
   (`:986-992`). `definitiveFailure` → **`return {nullptr, false}` at `:994-995`,
   before cache or scan**. First hit breaks the loop (`:997-998`).
   `validateDyldResults` (`:1001-1003`, no-op unless debug env, `:747`).
   Non-generic dyld witness table returned immediately unless
   `scanSectionsBackwards` (`:1007-1009`).
2. **Conformance cache** `searchInConformanceCache` (`:1015-1024`).
3. **Dyld generic descriptor** deferred handling (`:1026-1036`).
4. **Section scan** of `SectionsToScan` (`:1038-1115`): forward order normally,
   reversed iff `scanSectionsBackwards` (`:1059-1075`); per descriptor
   `getProtocol()` identity, `ConformanceCandidate` type match, then 5.7
   `Descriptor::getWitnessTable` (`:338-356`) and cache insert.

`swift_getWitnessTable(conformance, type, args)` (`Metadata.cpp:5310-5355`)
contains **no dyld involvement at all** — pattern return / generic instantiation
only. A NULL witness table reaching SwiftUI therefore comes from step 1 or 4
above (or a misread descriptor inside them), never from `swift_getWitnessTable` itself.

### 2.2 When dyld optimizations are active

`ConformanceState` ctor, `:453-479`, all required:

- `__builtin_available(macOS 12.0, iOS 15.0, …)` (`:454`) — true on iOS 16.1;
- env `SWIFT_DEBUG_ENABLE_SHARED_CACHE_PROTOCOL_CONFORMANCES()` truthy
  (`:455`) — default **true** (`EnvironmentVariables.def:59-61`); read via
  one-time `getenv` (`EnvironmentVariables.cpp:222-227`, getter `SWIFT_ONCE_F`
  in `EnvironmentVariables.h`);
- `&_dyld_swift_optimizations_version` non-null **and**
  `_dyld_swift_optimizations_version() == 1` (`:456-458`;
  `DYLD_EXPECTED_SWIFT_OPTIMIZATIONS_VERSION 1u` at `:39`);
- then `dyldSharedCacheStart/End` from `_dyld_get_shared_cache_range` (`:461-463`).

Otherwise `dyldSharedCacheStart` stays 0 → `dyldOptimizationsActive()==false`
(`:443`) → step 1 of §2.1 never runs, definitive-failure impossible, scan always runs.
(Variant: version mismatch explicitly zeroes the range, `:468-475`.)

### 2.3 Inside `findConformanceWithDyld` (`:876-966`)

Weak dyld imports are redeclared at `:43-72` (`_dyld_find_protocol_conformance`,
`_dyld_find_foreign_type_protocol_conformance`, `_dyld_swift_optimizations_version`,
and under `DYLD_FIND_PROTOCOL_ON_DISK_CONFORMANCE_DEFINED`:
`_dyld_has_preoptimized_swift_protocol_conformances`,
`_dyld_find_protocol_conformance_on_disk`,
`_dyld_find_foreign_type_protocol_conformance_on_disk`), guarded by
`__has_include(<mach-o/dyld_priv.h>)` (`:37`). Result-kind enum:
`dyld_priv.h` (main) `:724-728` — found_descriptor=0, found_witness_table=1,
not_found=2, definitive_failure=3; comment `:729-730`: unknown kinds must be
treated as non-definitive.

Order (`:895-909`): normal (`scanSectionsBackwards==false`, the 6.2-app case —
`Bincompat.cpp:123-133` returns true only for pre-Spring-2021 apps on new OS):
**shared-cache first; on `not_found`, on-disk second**. Legacy:
on-disk first, then shared-cache.

**Shared-cache helper** `getDyldSharedCacheConformance` (`:801-840`) — Swift-side
short-circuits returning synthetic `not_found` *without calling dyld*:

- protocol not in shared cache → `:807-812` (DependencyKey's SwiftUI protocol
  *is* in cache, so not this one);
- foreign-type identity non-empty → `_dyld_find_foreign_type_protocol_conformance`
  (`:814-822`);
- **both** ObjC class metadata and type descriptor outside shared cache →
  `:828-833`. For an app struct conforming to SwiftUI.DependencyKey: protocol in
  cache, type descriptor (app image) outside, ObjC class metadata null/outside
  ⇒ synthetic `not_found`, dyld shared-cache API **never called**. Falls through
  to on-disk (`:906-908`).
- else `_dyld_find_protocol_conformance(protocol, objcClassMetadata, description)`
  (`:837-838`).

**On-disk helper** `getDyldOnDiskConformance` (`:842-867`): body compiled only
under `DYLD_FIND_PROTOCOL_ON_DISK_CONFORMANCE_DEFINED` (`:846`; defined=1 in
current `dyld_priv.h:807-809`, symbols documented iOS 16.0+ at `:781-789`).
No `inSharedCache` guard. If both weak symbols non-null
(`:847-848`): foreign → `_dyld_find_foreign_type_protocol_conformance_on_disk(...,0)`
(`:855-856`); else `_dyld_find_protocol_conformance_on_disk(protocol, objcClassMetadata, description, 0)`
(`:861-862`). Otherwise synthetic `not_found` (`:866`) — the outcome whenever the
symbols are absent (dyld-940/960) **or** the 5.7 runtime binary was built against
an SDK without the define (build-time unknown from source; check with `nm`, §5).

**Kind mapping** (`:911-962`): found_descriptor → generic table? defer as
descriptor (`:921-925`) : `descriptor->getWitnessTable(type)` up front
(`:931-932`); found_witness_table → return table (`:936-941`); not_found →
`{nullptr,nullptr,false}` fall through (`:942-947`); **definitive_failure →
`{nullptr,nullptr,true}` (`:949-954`, comment: "This type is known not to
conform… Return failure without any further checks")**; unknown → not_found.

### 2.4 What dyld actually returns (producers)

Searched `dyld/DyldAPIs.cpp` in tags `dyld-940`, `dyld-960`, `dyld-1042.1`, main:

- `_dyld_find_protocol_conformance` (shared cache): hash-table lookup in the
  cache's `SwiftOptimizationHeader` keyed by (typeDescriptor|metadata,
  protocol) **cache offsets** (`dyld-960:2214-2220`, `2244-2250`); returns
  `found_descriptor` if entry exists *and* its image is loaded
  (`objcHeaderInfoRW->isLoaded`, `dyld-960:2224`, `2254`), else falls to
  `not_found` (`dyld-960:2273`; no header/version 1 mismatch → `not_found`,
  `:2211-2212`). **No `definitive_failure` return anywhere in any tag searched.**
- `_dyld_find_protocol_conformance_on_disk`: absent in dyld-940/960 (zero hits
  for `on_disk` in `DyldAPIs.cpp`). Present in `dyld-1042.1:2424-2496` and main
  `:2888-2964`: looks up the process **PrebuiltLoaderSet** (saved app closure);
  `mainSet==nullptr || !hasOptimizedSwift()` → `not_found` (`dyld-1042.1:2429-2432`);
  type-table hit → `found_descriptor` (`:2455-2460`), metadata-table hit →
  `found_descriptor` (`:2486-2490`); **otherwise `not_found` (`:2495`). Never
  definitive-failure.** Foreign variant identical shape (`:2499-2542`).
- `_dyld_swift_optimizations_version()` returns `1` (`dyld-960:2324-2326`;
  main `:2855-2858`) — matches Swift's expectation (§2.2) on all tags.

Conclusion: `definitive_failure` handling in Swift (`:949-954`, `:994-995`) is
dead/forward-compat code against every open-source dyld producer examined.
Either the shipped iOS 16.1 dyld differs from these tags, or H4's
definitive-failure variant **cannot** explain the DependencyKey NULLs and the
registration-skip (§1.2) / scan-miss mechanisms (§2.1 step 4 never seeing the app
section) must. §5.2 gives the decisive on-device test. (If it *does* fire on
device, note it pre-empts registration — §0 caveat 1.)

---

## 3. Exported APIs a compat dylib can call (Q3)

| Symbol / mechanism | Exported? | Effect | Caveats |
|---|---|---|---|
| **`swift_registerProtocolConformances(begin,end)`** C symbol | Yes — `SWIFT_RUNTIME_EXPORT`, `Metadata.h:829-832`; impl `ProtocolConformance.cpp:618-623` | Push section to `SectionsToScan`, clear cache (`:543-550`). **Bypasses dyld skip.** | Does not defeat definitive-failure (§2.1) or H1/H2 misreads. Duplicates benign. |
| `swift_registerProtocols(begin,end)` / `swift_registerTypeMetadataRecords(begin,end)` | Yes — `Metadata.h:824-827`, `:834-837` (`SWIFT_RUNTIME_EXPORT`) | Same pattern for `__swift5_protos` / `__swift5_types` | Their image callbacks have **no dyld-skip branch** (only the conformance callback does), so app sections there are normally already registered; duplicate registration not proven benign for protocols — register conformances only unless evidence says otherwise. |
| `swift_conformsToProtocol(type,proto)` | Yes — `Casting.h:243-245`; Impl `:1125-1149` | The real lookup (§2.1) | Subject to dyld definitive + scan-miss. |
| `swift_getWitnessTable(conf,type,args)` | Yes — impl `Metadata.cpp:5310-5355` | Descriptor → table, no dyld | 3-arg; already noted in prior §8. |
| `swift::addImageProtocolConformanceBlockCallback[Unsafe]` | **No** — C++ mangled, no export annotation (`ImageInspection.h:86-91`; impl `:552-616`) | Would register section | Unsafe variant applies dyld skip (§1.2) anyway. Don't use. |
| `swift::_searchConformancesByMangledTypeName` | No (internal; impl `:1151-1164`) | Reads `SectionsToScan` | Benefits automatically from manual registration. |
| `_swift_prepareProtocolConformance` / any "prepare/force-scan" API | **Does not exist in 5.7** — zero hits for `prepare.*[Cc]onformance`/`_swift_prepare` in `ProtocolConformance.cpp`, `Metadata.cpp`, `Metadata.h`, `Casting.h` | — | Registration (§0) is the only force-scan lever; it works by clearing the cache (`:549`). |
| `runtime::environment::*` getters | Internal SPI (`EnvironmentVariables.h`), values cached at first read | `SWIFT_DEBUG_ENABLE_SHARED_CACHE_PROTOCOL_CONFORMANCES` gate at `:455` | See env kill-switch below; no exported setter. |

### 3.1 Exact registration recipe (constructor)

```c
typedef void (*reg_fn)(const void *begin, const void *end);
reg_fn reg = (reg_fn)dlsym(RTLD_DEFAULT, "swift_registerProtocolConformances");
if (reg) {
  for each non-cache image (app binary first, then injected 6.2 dylibs):
    sec = find "__TEXT,__swift5_proto" (manual finder, cf. compat/compat.c:1999);
    if (sec && size >= 4) reg(sec, (char*)sec + size);   // once per image base
}
```

`RTLD_DEFAULT` resolution works because libswiftCore is already loaded when a
dependent dylib's constructor runs; fall back to `dlsym(RTLD_NEXT, …)` handle
from the caller's own lookup if needed. Calling `reg` itself forces
`ConformanceState` construction (`:621`), after which the image callback is live.

### 3.2 Recommended constructor ordering

1. `setenv("SWIFT_DEBUG_ENABLE_SHARED_CACHE_PROTOCOL_CONFORMANCES", "0", 1)`
   **first**, before anything that could trigger a conformance lookup (dlsym
   itself does not construct the state). Effect if it lands in time
   (§2.2): dyld optimizations inactive → `findConformanceWithDyld` never
   called (`:985`) → definitive-failure impossible; all lookups use
   cache+scan. It does **not** affect the registration skip (§1.2), hence step 2.
   If the state was already built (some system initializer performed a lookup
   before this constructor — possible in principle, unlikely in practice),
   the env var is silently ignored and only step 2 + the interposer help.
2. Register the app image's `__swift5_proto` via §3.1 (clears any negative
   cache entries already made, `:549`).
3. Keep the existing own-scan interposer
   (`compat.c:3522ff` confScan fallback) for the residual cases registration
   cannot fix: definitive-failure (if it exists on device) and H1/H2
   descriptor misreads during 5.7 scan instantiation.

---

## 4. TrollStore-style injection vs dyld-cache images (Q4)

From source, the Swift runtime's registration is **install-method agnostic**:
`objc_addLoadImageFunc` fires for any dyld-loaded image
(`ImageInspectionMachO.cpp:127-154`), and the callback is a pure
`getsectiondata` + skip-decision (§1.2). Injection style matters only through
the *dyld-side* inputs to that decision:

- **Prebuilt closure membership** (`_dyld_has_preoptimized…`,
  `dyld-1042.1:2400-2421`): true iff dyld built/saved a closure for this
  process with `hasOptimizedSwift()` **and** the image's `mach_header*` is one
  of its loaders. This depends on whether dyld generated and reused a closure
  cache for the (possibly re-signed / mission-control-patched) app binary —
  not determinable from Swift/dyld source alone; TrollStore-modified binaries
  may invalidate a previously saved closure (signature/load-command change),
  in which case dyld rebuilds or runs without one. An image `dlopen`-ed after
  launch by an injector can never be in the pre-launch PrebuiltLoaderSet →
  `has_preoptimized == false` → registered normally. A dylib present as an
  `LC_LOAD_DYLIB` of the main executable at first launch *can* end up in a
  saved closure on subsequent launches.
- **Shared-cache membership**: TrollStore apps/dylibs are never in the dyld
  shared cache, so `inSharedCache(section)` (`:577`) is false for them; the
  shared-cache *lookup* short-circuit (§2.3, `:828-833`) is about the
  protocol/type pointers, unaffected by injection.
- **`dyld_shared_cache_some_image_overridden()`** (`:574`): if *any* cache image
  is overridden at runtime, the skip is disabled process-wide (all sections
  scanned — the safe direction). Ordinary TrollStore installation does not
  override cache images; a substituted/copied system framework (e.g. a fake
  libswiftCore) would flip this and ironically make registration work.
- **On-disk lookup** (`dyld-1042.1:2429-2432`): without a prebuilt closure it
  returns `not_found` → Swift falls through to the section scan — so for
  closure-less (typical sideload/inject) processes the *only* failure mode left
  is "app section was skipped at registration" (§1.2) or scan-side misreads.
  Manual registration (§3.1) removes the first regardless of closure state,
  which is why it is the robust compat fix.

One-line summary: dyld-cache images get skipped-by-design (prebuilt tables
answer for them); injected/app images are registered normally *unless* dyld
built an optimized closure containing them (post-dyld-960) — and with
dyld-940/960 semantics neither skip nor definitive-failure can fire at all.

---

## 5. On-device checks that settle the open branches

1. **Symbols:** `dlsym(RTLD_DEFAULT, …)` / `nm` on the iOS 16.1 libswiftCore:
   `swift_registerProtocolConformances` (expect present), undefined refs to
   `_dyld_find_protocol_conformance_on_disk` /
   `_dyld_has_preoptimized_swift_protocol_conformances` (present ⇒ 5.7 binary
   was built with the on-disk code compiled in and they can resolve non-null;
   absent ⇒ §2.3 on-disk path compiled out).
2. **Definitive-failure existence:** for one failing (appType, DependencyKey)
   pair, call `_dyld_find_protocol_conformance_on_disk(proto, objcClass, typeDesc, 0)`
   and `_dyld_find_protocol_conformance(proto, objcClass, typeDesc)` directly
   (if dlsym'd) and log `kind`. `kind==3` ⇒ definitive branch is live and
   registration alone is insufficient (need §3.2 steps 1+3). `kind==2` ⇒ dead.
3. **Registration skip:** call `_dyld_has_preoptimized_swift_protocol_conformances(appMH)`
   if present; and/or empirically: interposed `swift_conformsToProtocol` on the
   failing pair *before vs after* §3.1 registration — NULL→table flip proves
   skip (§1.2) was the cause; NULL→NULL with scan-found descriptor points at
   H1/H2/H5 (prior note §9).
4. **Env kill-switch timing:** log from compat ctor whether a lookup has
   already occurred (e.g. interposer counter > 0 before ctor) — if so the
   `setenv` of §3.2 step 1 is inert.
