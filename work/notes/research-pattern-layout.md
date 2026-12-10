# Swift 6.2 "pattern" metadata fed to `swift_allocObject` on a 5.9 runtime — layout verdict & hybridize fix

Research only. No repo files modified, no device use.
Local evidence: `compat/compat.c` (`hybridizeStaticAlloc` :2612-2662, `swift_allocObject`
PATMETA path :2663-2734, `hybridize` :6130-6230, `decKindWord` :5953/5971/6496,
DSINST builder-trap notes :3926-4142), `work/touches215.log` tail segment
(lines 151640-151820), `work/notes/research-canonical-fail.md`,
`work/notes/metadata-layout.md`, `work/notes/research-builder-value-faults.md`,
offline decode of `work/ipa/Payload/OpenCode.app/OpenCode` (this session).
Upstream: swiftlang/swift `swift-6.2-RELEASE` and `swift-5.9-RELEASE` (raw GitHub).

## 0. Verdict (one paragraph)

The extraction `(pflags>>21)&0x7FF` from `pat+8` is the **correct formula for the wrong
object**. It is `GenericMetadataPatternFlags::value_getMetadataKind()` — valid only on a
*descriptor-side* `GenericValueMetadataPattern`, where `PatternFlags` (u32) sits at +8
after two 4-byte compact function pointers, bits 21..31 (width 11) holding the kind.
The buffers actually fed to `swift_allocObject` are **metadata-side templates** (static
prespecialized class templates in `__DATA_CONST`, and heap canonical/builder buffers).
For those, `pat+0` is not a kind at all and `pat+8` is not flags:
`pat+0` = ObjC-interop **metaclass ISA pointer** (class), `pat+8` = **Superclass**
(signed pointer). Hence `kind=0x7b4` = bits 21..31 of a superclass pointer's low word,
and the cloned "VWT" (`pvwt = word0`) is the **metaclass object**, whose +0x40/+0x48/+0x50
words are superclass/cache pointers — explaining corrected `vwtsz` (patched from
InstanceSize) but garbage `vwtfl` (pointer low32, e.g. `0x990d5907`, `0x029ba207`) and the
downstream heap-corruption sled (witness slots contain metaclass/cache addresses, not
functions). Correct hybrid for the allocObject path: **kind word = 0 (`MetadataKind::Class`)**,
VWT cloned from **`[pat-8]`** (the real VWT slot; for classes the `Bo`/`BO` NativeObject
VWT), destroy copied verbatim from **`[pat-16]`**, no VWT size/stride patch for classes.
The decoder path's `decKindWord` derivation (descriptor kind 16→0, 18→0x201, else 0x200,
`compat.c:5971`) is already the correct model and should be reused.

## 1. Two different objects both called "pattern"

### 1a. Descriptor-side `GenericMetadataPattern` (lives in the descriptor's generic header)

Layout (identical 5.9/6.2), `include/swift/ABI/Metadata.h` (6.2):
`TargetGenericMetadataPattern` :3546-3566, `TargetGenericClassMetadataPattern` :3648-3700,
`TargetGenericValueMetadataPattern` :3702-3737
(https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/Metadata.h).
Emission order (IRGen, `lib/IRGen/GenMeta.cpp` 6.2): `layoutHeader` :3828-3837 emits
InstantiationFunction, CompletionFunction, PatternFlags; value adds ValueWitnesses
(:3928-3950); class adds Destroy, IVarDestroyer, ClassFlags, RO offsets (:4888-4925).
Compact function references are 32-bit (`lib/IRGen/ConstantBuilder.h`:
`addCompactFunctionReference` adds `RelativeAddressTy` i32; InProcess
`CompactFunctionPointer` = `int32_t` relative pointer,
`include/swift/ABI/TargetLayout.h`). Therefore:

| offset | GenericValueMetadataPattern | GenericClassMetadataPattern |
|---|---|---|
| +0x00 | InstantiationFunction (rel32 compact) | same |
| +0x04 | CompletionFunction (rel32 compact, nullable) | same |
| +0x08 | **PatternFlags u32** | **PatternFlags u32** |
| +0x0C | ValueWitnesses (rel32 indirectable → template VWT elsewhere) | Destroy (rel32 compact) |
| +0x10 | trailing PartialPattern(s) if bits 0/1 | IVarDestroyer (rel32 compact) |
| +0x14 | — | ClassFlags u32; RO offsets u16×4 at +0x18 |

`PatternFlags` bits (`include/swift/ABI/MetadataValues.h` 6.2 :2442-2489,
https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/MetadataValues.h):
bit0 `HasExtraDataPattern`, bit1 `HasTrailingFlags`; **value-only:** `Value_MetadataKind`
at shift 21, width 11 (`value_getMetadataKind()`); **class-only:** bit31
`Class_HasImmediateMembersPattern` — the kind field does not exist for classes
(`getMetadataKind()` on `TargetGenericValueMetadataPattern` :3724-3727 only).
So `(flags>>21)&0x7FF` is correct **iff** the object is a value pattern. For a class
pattern it yields at most `0x400` (bit31) — never `0x7b4`.

Note: `work/notes/research-builder-value-faults.md` §1.1 tabulates PatternFlags at
pattern+16 assuming pointer-sized compact fields; IRGen emits 4-byte compact refs and the
InProcess ABI typedef is `int32_t`, so +8 is right. (Its substantive conclusions are
unaffected.)

### 1b. Metadata-side template buffers (what `swift_allocObject` actually receives)

Canonical address-point layout (`FullMetadata<T>`, ABI/Metadata.h 6.2 :134-196, :246-276):

```
value (struct/enum, 5.7 header 1 word / 6.2 header 2 words):
  [-16] layoutString (6.2 only)   [-8] ValueWitnesses (signed ptr)   [0] Kind   [+8] Description (signed)
class/heap (6.2 heap header 3 words):
  [-24] layoutString   [-16] destroy (signed)   [-8] ValueWitnesses   [0] Kind/ISA
  [+8] Superclass   [+0x10][+0x18] CacheData[2]   [+0x20] Data
  [+0x28] Flags u32 / InstanceAddressPoint u32
  [+0x30] InstanceSize u32 / InstanceAlignMask u16 / Reserved u16
  [+0x38] ClassSize u32 / ClassAddressPoint u32
  [+0x40] Description (signed)   [+0x48] IVarDestroyer (signed)
  [+0x50...] immediate members: parent meta (if any), generic args, FOV, vtable...
```
Class field offsets: `TargetClassMetadata` 6.2 :917-976 (same file URL as above);
value: `TargetValueMetadata` :1327-1354 (`Kind@+0`, `Description@+8`, `sizeof==16`).
`getValueWitnesses()` returns `[canonical-8]` (:331-333); `asFullMetadata` steps back
one header (value 16 B in 6.2, heap 24 B). The 6.2 layout-string word is front-inserted
so `destroy@-16`/`VWT@-8` and all positive offsets are unchanged from 5.7
(`TargetTypeMetadataLayoutPrefix` :136-141; `work/notes/metadata-layout.md` §3).

**Static templates.** IRGen emits prespecialized metadata as a packed `ConstantStruct`
(`SpecializedGenericClassMetadataBuilder`, GenMeta.cpp 6.2 :5217-5292;
`ClassMetadataBuilderBase::addMetadataFlags` :4298-4315): on ObjC interop the Kind word
is filled with `ptrtoint(metaclass)` — *"The 'metadata flags' field in a class is
actually a pointer to the metaclass object"* — and `addValueWitnessTable` :4276-4286
emits **null** for Resilient/Singleton strategies ("The runtime fills in the value
witness table for us") or a direct signed pointer to the NativeObject/AnyObject VWT for
Fixed. The metaclass is a separate static object (`getAddrOfMetaclassObject`); linker
placement puts it immediately before the class template in `__DATA_CONST`. For **value**
templates the VWT template object similarly sits before canonical and `[-8]` points to
it (verified offline below). "VWT before the meta" is thus linker adjacency of separate
globals, not an ABI offset — the ABI-guaranteed reference is the signed pointer at
`[canonical-8]`, and for classes word0 is the metaclass, never a VWT.

Offline decode (this session, VA = runtime − 0xd90000, launch base `0x100d90000`,
touches215 tail): the two adjacent templates at VA `0x10206d230` (class) and
`0x10206d320` (struct) show both shapes in one dump:

```
class template @...+0x10206d230 (PATMETA meta=0x102dfd230, w0=0x102dfd1f0):
  +0x00 chained-ptr -> 0x10206d1f0   (metaclass object; runtime word0 = its address)
  +0x08 bind 0x18f7                  (Superclass; imported bind)
  +0x10 bind 0xf4  +0x18 0           (CacheData[0]=&_objc_empty_cache-class bind, [1]=0)
  +0x20 chained-ptr                  (Data)
  +0x28 0x2                          (Flags=UsesSwiftRefcounting, InstAddrPt=0 placeholder)
  +0x30 0x20 / align 0x7             (InstanceSize=32, InstanceAlignMask=7)  <- caller reads here
  +0x38 0x80 / 0x18                  (ClassSize=0x80, ClassAddressPoint=0x18=24)
  +0x40 desc-ptr  +0x48 0            (Description, IVarDestroyer)
  +0x50 0x10 +0x58 0x18              (field-offset words)
struct template @0x10206d320 (SINGLETONCV CachedValue canonical):
  [-8] -> 0x10206d2a0 (VWT template: 8 fn words, size@+0x40=0, stride@+0x48=0, flags@+0x50=0x400000 Incomplete)
  [0] 0x200 (Kind=Struct)   [+8] desc-ptr
```

**Heap buffers.** `swift_allocateGenericClassMetadata`
(`stdlib/public/runtime/Metadata.cpp` 6.2 :586-625, 5.9 :698-737,
https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/stdlib/public/runtime/Metadata.cpp)
allocates descriptor-bounds size, then `initializeClassMetadataFromPattern` (:477-584):
destroy@[-16] = `pattern->Destroy`, VWT@[-8] = `&Bo` (UsesSwiftRefcounting) else `&BO`,
`setClassISA(metaclass)` at word0 (ObjC interop) else `setKind(Class)`, Superclass=null,
CacheData[0]=`&_objc_empty_cache`, Data = classRO|`SWIFT_CLASS_IS_SWIFT_MASK`,
InstanceSize/Align = 0 placeholders, ClassSize/ClassAddressPoint from bounds,
Description, IVarDestroyer. The metaclass object lives in the extra-data pattern at the
end of the allocation (`pattern->MetaclassObjectOffset`) — which is why heap PATMETA
word0 points *forward* into the same buffer (off=112/152 in `hybridize()` logs) and is
still a metaclass, not a VWT. For values, `initializeValueMetadataFromPattern` + 
`swift_allocateGenericValueMetadata` (Metadata.cpp 6.2, same file) set
`[-8] = pattern->getValueWitnessesPattern()`, `Kind = pattern->getMetadataKind()`,
Description, then `installGenericArguments` copies (meta,witness) argument words after
the fixed header (value: generic args at canonical+0x10, word offset 2).

So at the allocObject call site the object is canonical-pointed (app code reads
InstanceSize@+0x30 / AlignMask@+0x34 from it, e.g. touches215 ALLOC size/align args),
word0 is a metaclass ISA pointer for classes, and:
- **`pat+8` is Superclass (class) or Description (value)** — a signed pointer, not flags.
  `(low32>>21)&0x7FF` extracts address bits: for a libswiftCore/heap superclass pointer
  this is a stable launch-dependent constant — e.g. `(0x1f7b8a728 & 0xffffffff)>>21 =
  0x7bd`, same form/magnitude as the observed `0x7b4` (identical superclass bind for the
  root-class cases → identical value across lines 151641/151716/151731/151751).
- **`pvwt = word0` is the metaclass object.** Cloning 0x60 B from it: +0x40 = next word
  after metaclass (patched away by the szfield fix → `vwtsz` looks right), +0x48 =
  CacheData-ish word (patched to rounded stride), **+0x50 = Data/cache-bind word →
  `vwtfl` = low32 of a pointer** (`0x990d5907` ≈ libswiftCore-range address,
  `0x029ba207` ≈ app `__TEXT` address `0x1029ba207`). The 8 witness slots are
  isa/superclass/cache/data words — calling them is the downstream sled. For classes the
  real VWT is at `[pat-8]` (null in Resilient/Singleton static templates → runtime-filled
  `Bo`; `Bo` in heap buffers), and the real destroyer at `[pat-16]`.
- Current `hybridizeStaticAlloc` destroy source `resolveCompactPtr(pat+0x0C)`
  (`compat.c:2654`) is the *descriptor-pattern* Destroy offset (pattern+12) applied to a
  metadata template — at +0x0C of a class template sits the high half of CacheData[0].
  Wrong for this object; correct destroy is the signed word at `[pat-16]`.
- Allocation placement also matters: hybrid meta at `buf+16` puts layoutString at
  `[meta-16]` (value header) but 6.2 *heap* readers read `[isa-24]` — heap-clone
  redzone. Use `buf+24` for class hybrids (see §5).

### Kind values (6.2 == 5.9 for nominal kinds)

`include/swift/ABI/MetadataKind.def` (byte-diff 5.9→6.2 is only the appended
`FixedArray=8|Private|NonHeap`):
`Class=0`, `Struct=0|0x200=0x200`, `Enum=1|0x200=0x201`, `Optional=2|0x200=0x202`,
`ForeignClass=0x203`; non-type bit `0x400`, runtime-private bit `0x100`;
`LastEnumerated=0x7FF` (`MetadataValues.h` 6.2 :83-136,
https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/MetadataValues.h).
`getEnumeratedMetadataKind(k)`: `k>0x7FF → Class`, else `(MetadataKind)k` — so a
metaclass pointer word0 already *reads* as Class to 5.7/5.9, but `0x7b4` (≤0x7FF by
construction of the mask, so compat's own `metaUsable` kind≤0x7FF gate can never catch
it) reads as an unknown non-type kind: `isAnyClass()` false, `isTypeMetadataKind()`
false → class consumers fall through/mis-cast. Kind is a small enum field, not a
bitfield to be mined from a pointer.

## 2. VWT layout 5.9 vs 6.2 — identical where it matters

`include/swift/ABI/ValueWitness.def` is **byte-identical** between swift-5.9-RELEASE and
swift-6.2-RELEASE (verified this session: 12141 B, `==`). Required-witness order
(`include/swift/ABI/ValueWitnessTable.h`,
https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/ValueWitnessTable.h):

| +0x00 initializeBufferWithCopyOfBuffer | +0x08 destroy | +0x10 initializeWithCopy | +0x18 assignWithCopy |
|---|---|---|---|
| +0x20 initializeWithTake | +0x28 assignWithTake | +0x30 getEnumTagSinglePayload | +0x38 storeEnumTagSinglePayload |
| **+0x40 size** | **+0x48 stride** | **+0x50 flags (u32)** | **+0x54 extraInhabitantCount (u32)** |

`{size,stride,flags,extraInhabitantCount}` is the `TargetTypeLayout` overlay on the VWT
tail (+0x40..+0x57). Enum witnesses (`getEnumTag` +0x58, `destructiveProjectEnumData`
+0x60, `destructiveInjectEnumTag` +0x68) exist only if `HasEnumWitnesses`; required VWT
size 0x58, enum 0x70. Compat's +0x40/+0x48/+0x50 reads are correct.

Flags (`TargetValueWitnessFlags`, MetadataValues.h): identical low bits in 5.7/5.9/6.2 —
`AlignmentMask 0xFF`, `IsNonPOD 0x10000`, `IsNonInline 0x20000`, `HasSpareBits 0x80000`,
`IsNonBitwiseTakable 0x100000`, `HasEnumWitnesses 0x200000`, `Incomplete 0x400000`.
5.9 adds `IsNonCopyable 0x00800000`; 6.2 adds `IsNonBitwiseBorrowable 0x01000000`,
`IsAddressableForDependencies 0x02000000` (with comment that pre-6 runtimes never set
the borrowable bit). A genuine 6.2 template VWT therefore reads correctly on 5.9;
unknown high bits are inert for single-bit tests but propagate through OR-composition in
`performBasicLayout`. **Nothing in a real 6.2 VWT produces `0x990d5907`** — that is
provenance (metaclass clone), not version skew. When cloning a genuine template VWT for
5.9 consumption, mask flags to the 5.9-known set (`0x00FF00FF` after clearing
`Incomplete`), then set the alignment-mask byte.

One more class-specific point: for class types the VWT is the NativeObject (`Bo`) table
whose size/stride are 8 (one reference word) — instance size lives at meta+0x30, not in
the VWT. Patching a class hybrid's VWT size to InstanceSize (85/120/296 in the log)
would make generic copy witnesses memcpy that many bytes from a reference — corrupt
even if the source object were right. Size/stride patching from the template
InstanceSize is correct only for *value* hybrids.

## 3. Instantiate properly vs hybridize

There is no exported `swift_getGenericMetadataBuilder` in the 5.9 runtime:
`include/swift/Runtime/GenericMetadataBuilder.h` does not exist in swift-5.9-RELEASE
(introduced 2024, PR #70771, for the 6.x out-of-process builder;
`stdlib/public/runtime/GenericMetadataBuilder.cpp` 6.2). The 5.9 in-process route is
`swift_getGenericMetadata(request, arguments, description)` →
`GenericCacheEntry::allocate` → descriptor pattern's compiler-generated
InstantiationFunction (in the app binary) → `swift_allocateGeneric{Class,Value}Metadata`,
then CompletionFunction (`Metadata.cpp` 6.2/5.9, `_swift_getGenericMetadata`).
Arguments are `(meta, witness)` **pairs** per generic parameter (key arguments).
The 6.2 builder's own `initializeValueMetadataFromPattern`
(GenericMetadataBuilder.h 6.2 :262-330) mirrors this: VWT pattern → `[-8]`,
`setKind(pattern->getMetadataKind())`, Description, installGenericArguments; its
completer clones the VWT and publishes size/stride/flags (:765-814) — the correct
shape to mimic, which `hybridize()` approximates for values.

Where full instantiation traps (repo evidence, `compat.c`):
- Flat (non-paired) args or NULL witness for constrained params misalign the
  (meta,witness) stream → instantiation re-enters prespecialization caching
  (`cacheCanonicalSpecializedMetadata`'s `swift_once` token, Metadata.cpp
  `swift_getCanonicalPrespecializedGenericMetadata`) → `dispatch_once` recursion
  SIGABRT (:4026-4030 touchlog196; :4133-4136 touchlog198 — traps "even as first touch"
  for DictionaryStorage, forcing the manual-fabrication fallback :4143+).
- Guard-abandoned instantiation leaves `dispatch_once` gates locked; compat tracks
  tokens (`onceTokStack`, `compat_resetOnceTokens`, :262/:1825) and resets on longjmp.
- 6.2 EE instantiation/completion functions may call `…WithLayoutString` allocator/init
  symbols absent in 5.9 (weak-import null) — `research-builder-value-faults.md` §1.5/§3.

Workarounds that work: sigsetjmp-guarded calls, (meta,witness) pairing with NULL
witnesses left for the builder to complete (`compat.c:6320-6339` decoder `G` step),
pre-completing payload patterns before `Sg` (`compat_completeGeneric`, :4976, used
:5545/:5771/:6425), recording `onceGuardDepth` so abandoned tokens reset on guard exit.

**But at the `swift_allocObject` PATMETA site none of this is available** — the caller
already holds a meta; descriptor and generic arguments are not in hand. Full
instantiation must happen upstream (accessor/decoder layer, as `decKindWord` +
`compat_completeGeneric` already attempt); at allocObject, hybridize-with-corrections
is the right layer. Fixing upstream so PATMETA never reaches allocObject is the
long-term goal; the §5 hybrid is the safe local fix.

## 4. Existing implementations / prior art

- Upstream back-deployment is handled by *not* supporting it generically: 6.2 IRGen
  emits `…WithLayoutString` variants only when the deployment target/runtime supports
  them, and the runtime's `setAsTypeMetadata()` flips the pre-stable/stable IS-SWIFT
  bit in static templates (ABI/Metadata.h 6.2 :1138-1162). The CompatibilityOverride
  (`__swift54_hooks`) mechanism covers keypath/witness-table/CVW-metadata entry points
  (`stdlib/public/CompatibilityOverride/CompatibilityOverride.cpp`) — the sanctioned
  hook surface, not pattern cloning.
- The out-of-process GenericMetadataBuilder (6.x tools) is the documented reference for
  building a concrete meta from a descriptor pattern + args without the EE functions:
  allocate `sizeof(FullMetadata)` + extra data, `metadataOffset = sizeof(HeaderType)`,
  install VWT pattern + kind + descriptor + args, clone VWT, publish layout
  (GenericMetadataBuilder.h 6.2 :411-441, :765-814). It is value-only — classes still go
  through `swift_allocateGenericClassMetadata` semantics (§1b).
- `ppc-swift` (belkadan, https://belkadan.com/blog/2020/09/Swift-Runtime-Type-Metadata/)
  reimplements `swift_allocateGenericValueMetadata` in Swift and documents the same
  `[-8]` VWT / Kind-from-pattern / Description sequence — independent confirmation.
- No published "hybridize pattern for older runtime" implementation was found; searches
  for running Swift 6 binaries on 5.x runtimes surface only upstream bug reports
  (e.g. swiftlang/swift#74333, fixed by back-deployment guards in the compiler) — i.e.
  the ecosystem answer is "compiler must not emit incompatible metadata", which is why
  the local hybridize approach has no upstream counterpart to copy.

## 5. Concrete recommendation for `hybridizeStaticAlloc` / allocObject PATMETA path

Replace kind extraction and VWT sourcing (keep the +16→+24 placement change and the
pageMapped guards). Pseudocode for the class case (the only case allocObject can
receive — heap types; guard: if word0 ≤0x7FF it was already canonical and PATMETA
wouldn't fire):

```c
unsigned char *buf = malloc(0x120 + 24);
unsigned char *canon = buf + 24;             /* 6.2 heap header: [-24] layout, [-16] destroy, [-8] VWT */
uint32_t classSize = *(u32*)(pat+0x38);      /* sane-range check; else fall back to 0xC0 copy */
memcpy(canon, pat, saneClassSize ? classSize : 0xC0);   /* Flags/InstSize@+30/Align@+34 keep for EE8 readers */
/* preserve by memcpy: [+8] Superclass, [+0x10..] CacheData, [+0x20] Data, [+0x28] Flags, [+0x40] Description, generic args/FOV */
*(u64*)(canon + 0x00) = 0;                    /* MetadataKind::Class — never (pat+8>>21) */
*(void**)(canon - 24) = NULL;                 /* layoutString */
*(void**)(canon - 16) = *(void**)(pat - 16);  /* destroy verbatim (signed in template) */
/* VWT from the real slot, not word0: */
const void *vwtSrc = strip_pac(*(void*const*)(pat - 8));
if (!vwtSrcSaneForClass(vwtSrc))              /* mapped+0x58, size==8-ish, witness fns mapped */
    vwtSrc = boVWT();                          /* clone source: [(canonical class meta)-8] once, e.g. TaskLocal/SwiftObject */
clone 0x60 (0x70 if HasEnumWitnesses byte insane — for Bo use 0x58/0x60 as in source);
flags = (flags & 0x00FF00FFu) & ~0x400000u;    /* 5.9-known mask, clear Incomplete; keep align byte */
/* do NOT patch size/stride for classes (Bo: 8/8) */
*(void**)(canon - 8) = compat_signVW(vwtClone, canon - 8);
return canon;
```

Notes:
- `boVWT()` source: any canonical Swift class meta's `[-8]` in libswiftCore (Bo =
  NativeObject VWT, `&VALUE_WITNESS_SYM(Bo)` in Metadata.cpp; `BO` if !UsesSwiftRefcounting
  — check template Flags@+0x28 bit 0x2). Cache stripped clone once.
- `Data@+0x20` preserved by memcpy already carries the 6.2 IS-SWIFT bit; 5.7/5.9
  `isTypeMetadata()` in `swift_allocObject`/`deallocObject` uses its own mask — modern
  (stable-ABI) templates (bit 2) match; only flip if a template shows the pre-stable
  bit (`setAsTypeMetadata` logic, Metadata.h 6.2 :1144-1162). Do not zero Data.
- Copy length: current fixed 0xC0 truncates templates with ClassSize > 0xC0
  (e.g. VoiceCallLogRecorder ClassSize=0xe0 in the log) — use ClassSize@+0x38 when
  sane/mapped, rounded to 8, capped by pageMapped checks; vtable/generic-arg tail must
  survive or downstream reads at +0xC0.. are heap garbage.
- Apply the same word0 fix in `hybridize()` when called from allocObject (`kw` at
  `compat.c:2691-2693`): for allocObject, kind is always 0 for classes; simplest is to
  delete the extraction and pass 0. Keep decoder path's `decKindWord` (descriptor-derived:
  class 0 / struct 0x200 / enum 0x201) for value hybrids — it is correct and is the
  model to copy. For value hybrids, VWT source is likewise `[pat-8]`; size/stride
  patching from szfield@+0x30 is then correct (value template VWT is genuinely
  Incomplete with placeholder size/stride — see struct dump in §1b), with flags masked
  as above.
- `metaUsable()`'s kind≤0x7FF check cannot catch masked-pointer kinds by construction;
  after the fix kind is 0/0x200/0x201, so the gate regains meaning. Consider also
  rejecting `kind==0x7b4`-class values… not needed once extraction is gone.

## Sources

Upstream (swift-6.2-RELEASE unless noted):
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/Metadata.h
  (FullMetadata/header, Kind, ClassMetadata fields, ValueMetadata, Generic*MetadataPattern, setAsTypeMetadata)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/MetadataValues.h
  (kind bits, LastEnumerated, ValueWitnessFlags, GenericMetadataPatternFlags)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/MetadataKind.def
  and .../swift-5.9-RELEASE/.../MetadataKind.def (diff: +FixedArray only)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/ValueWitnessTable.h
  and .../ValueWitness.def (byte-identical in 5.9-RELEASE — verified by download+compare)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/ABI/TargetLayout.h
  (InProcess CompactFunctionPointer=int32_t)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/stdlib/public/runtime/Metadata.cpp
  (initializeClass/ValueMetadataFromPattern, swift_allocateGeneric*, _swift_getGenericMetadata)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/lib/IRGen/GenMeta.cpp
  (GenericMetadataBuilderBase::layoutHeader, ClassMetadataBuilderBase::addMetadataFlags/addValueWitnessTable,
   SpecializedGenericClassMetadataBuilder)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/lib/IRGen/ConstantBuilder.h
  (addCompactFunctionReference = i32)
- https://raw.githubusercontent.com/swiftlang/swift/swift-6.2-RELEASE/include/swift/Runtime/GenericMetadataBuilder.h
  + stdlib/public/runtime/GenericMetadataBuilder.cpp (6.x builder; absent in 5.9)
- https://raw.githubusercontent.com/swiftlang/swift/swift-5.9-RELEASE/include/swift/ABI/MetadataValues.h
  (5.9 ValueWitnessFlags: +IsNonCopyable vs 5.7, −borrowable/addressable vs 6.2)
- https://github.com/swiftlang/swift/blob/main/docs/ABI/TypeMetadata.rst (accessor/pattern contract)
- https://belkadan.com/blog/2020/09/Swift-Runtime-Type-Metadata/ (independent reimplementation)

Local: `compat/compat.c:2612-2734,5953,5971,6130-6230,3926-4142,4976,6320-6339`;
`work/touches215.log:151640-151820`; `work/notes/metadata-layout.md`,
`work/notes/research-canonical-fail.md`, `work/notes/research-builder-value-faults.md`;
offline VA dumps quoted in §1b (OpenCode IPA, this session).
