# Swift 6.2 protocol conformance descriptors on a Swift 5.7 runtime

Research for the backport compat dylib (Swift 6.2-compiled app on the iOS 16.1 /
Swift 5.7 runtime). Question: why does system SwiftUI (5.7-compiled) call into
app `DependencyKey` machinery with NULL conforming-type / witness-table context
values, and what must a compat interposer implement to resolve
`(typeMeta, protocolDesc) -> witness table` and
`(conformance, associatedType) -> associated type meta` itself?

Sources (raw files fetched from `swiftlang/swift`):

- `include/swift/ABI/Metadata.h` @ `swift-5.7-RELEASE` and `swift-6.2-RELEASE`
- `include/swift/ABI/MetadataValues.h`, `MetadataRef.h`, `GenericContext.h`,
  `Basic/RelativePointer.h` (both tags)
- `include/swift/Runtime/{Metadata,Casting,Config}.h` (both tags)
- `stdlib/public/runtime/ProtocolConformance.cpp` (both tags)
- `stdlib/public/runtime/Metadata.cpp` (both tags; `swift_getWitnessTable`,
  associated-type/conformance witnesses, `equalContexts` live here, not in
  `ProtocolConformance.cpp`)
- `stdlib/public/runtime/ImageInspection{MachO,Common}.{cpp,h}` (both tags)

All offsets below are **arm64e, in-process runtime layout** (`InProcess`),
after dyld relocation/binding. Every "relative pointer" field in these
descriptors is a signed 32-bit offset stored at the field address; resolving
it is `fieldAddr + int32`. Sizes are for the tango `Runtime::StoredSize`
representation used in the image (i.e. the on-disk layout).

---

## 0. Verdict in one paragraph

The **fixed 16-byte header of `TargetProtocolConformanceDescriptor` is
byte-identical in 5.7 and 6.2** (same fields, same order, same sizes), the
`__swift5_proto` section name/record stride is identical, the
`GenericWitnessTable` trailing struct is identical, and the section-scan
algorithm is identical. A 5.7 runtime therefore resolves a plain
non-conditional, non-generic, non-resilient 6.2 conformance correctly
*provided the image's section is registered and dyld does not short-circuit*.
What a 5.7 runtime **does** misread in a 6.2 descriptor is everything after
the conditional-requirement array:

1. 6.2 inserts a `GenericPackShapeDescriptor[]` array into the trailing
   objects (count in new `ConformanceFlags` bits 24–31). 5.7 computes the
   offsets of `ResilientWitnessesHeader`, `ResilientWitness[]` and
   `GenericWitnessTable` without those `8 * numPacks` bytes, so it reads
   garbage `NumWitnesses` / witness-table size / instantiator / private-data
   pointer whenever `numPacks > 0`.
2. 6.2 conditional requirements can use `GenericRequirementKind::SameShape`
   (4) and `::InvertedProtocols` (5), plus pack/value flag bits. 5.7
   `_checkGenericRequirements` fails such a conformance with "unknown kind"
   and `getWitnessTable` returns `nullptr`.
3. If (and only if) the app was built with
   `-enable-relative-protocol-witness-tables`, the witness-table *pattern*
   uses 32-bit relative entries and a relative first word; 5.7 reads that
   first word as an absolute `Description` pointer and gets garbage.
   This is off by default for apps (stdlib-only build option, default FALSE).
4. The 5.7 conformance cache/dyld path can return a definitive-failure and
   skip the section scan entirely (`_dyld_find_protocol_conformance_on_disk`
   with an iOS 16 dyld parser), and can skip registering a section that dyld
   considers pre-optimized. An interposer must do its own section scan and
   must not trust a real-runtime NULL.

Exact layouts, the lookup algorithms, and a concrete interposer algorithm
follow. Hypotheses are ranked in §7 with evidence status; §8 is the
implementable algorithm; §9 lists on-device checks that distinguish them.

---

## 1. `TargetProtocolConformanceDescriptor` — fixed header (identical)

Definition: 5.7 `Metadata.h:2432-2614`, 6.2 `Metadata.h:2822-3054`.
There is **no** `TargetProtocolConformanceDescriptorHeader`, no
`TargetConformanceDescriptorBase`, and no single named "header struct" in
either tag (searched both files). The fixed part is the four private fields
declared at 5.7 `Metadata.h:2461-2472` / 6.2 `Metadata.h:2855-2866`:

| Offset | Field | Type (storage) | Size | Resolution |
|---|---|---|---|---|
| 0 | `Protocol` | `TargetRelativeContextPointer<Runtime, TargetProtocolDescriptor>` = `RelativeIndirectablePointer<const TargetProtocolDescriptor*, nullable=true, int32_t, TargetSignedContextPointer>` (`MetadataRef.h` 5.7:97-100, 6.2:99-102) | 4 | `raw = *(int32*)desc`; `raw==0` → null. `addr = desc + (raw & ~1)`. Low bit set → indirect: result = authenticated signed pointer stored at `addr` (`__ptrauth_swift_type_descriptor`, key `ptrauth_key_process_independent_data`, discriminator `SpecialPointerAuthDiscriminators::TypeDescriptor = 0xae86`, `MetadataValues.h` 5.7:1344 / 6.2:1677). Low bit clear → result = `addr`. |
| 4 | `TypeRef` | `TargetTypeReference` union (`MetadataRef.h` 5.7:328-381, 6.2:330-383), all members `RelativeDirectPointer` (int32) | 4 | Kind from `Flags` bits 3–5 (below). Direct (0): `descContext = (desc+4) + raw`. Indirect (1): `var = (desc+4) + raw`; `descContext = auth(*var)` with discriminator `0xae86`. ObjC name (2): `desc+4+raw` is a C string. Indirect ObjC class (3): `desc+4+raw` points to a `Class` variable. |
| 8 | `WitnessTablePattern` | `RelativeDirectPointer<const TargetWitnessTable<Runtime>>` (nullable `true` in the `RelativeDirectPointer` default; storage int32) | 4 | `pattern = (desc+8) + raw`; `raw==0` → null pattern (pure resilient/generic, instantiated from scratch). **Not** a lazy-entry struct — see §4. |
| 12 | `Flags` | `ConformanceFlags` (`MetadataValues.h`, §2) | 4 | see bit table. |

Total fixed size **16 bytes**, alignment 4, in both versions.
`sizeof` from the C++ side: `getProtocolDescriptorOffset()==0`,
`getTypeRefDescriptorOffset()==4` (methods at 5.7 `Metadata.h:2497-2505` /
6.2 `Metadata.h:2891-2899`).

`TargetWitnessTable` itself (5.7 `Metadata.h:1578-1588`, 6.2 `:1857-1868`,
identical): a class whose only field is
`Description: ConstTargetMetadataPointer<TargetProtocolConformanceDescriptor>`
at offset 0 — i.e. **slot 0 of every classic witness table/pattern is the
absolute conformance-descriptor pointer**. That is what
`wtable->getDescription()` reads, and what associated-type resolution uses to
recover the protocol.

### `ConformanceFlags` (in `MetadataValues.h`, not `Metadata.h`)

5.7 `MetadataValues.h:644-748`; 6.2 `MetadataValues.h:749-904`.
Single `uint32_t Value` at descriptor offset 12. Bits 0–17 identical:

| Bits | Mask | Meaning | 5.7 | 6.2 |
|---|---|---|---|---|
| 0–2 | `0x07` | `UnusedLowBits` (historical conformance kind) | yes | yes |
| 3–5 | `0x7 << 3` | `TypeMetadataKindMask` — `TypeReferenceKind`: 0 DirectTypeDescriptor, 1 IndirectTypeDescriptor, 2 DirectObjCClassName, 3 IndirectObjCClass (`MetadataValues.h` 5.7:407-433 / 6.2:489-515, identical) | yes | yes |
| 6 | `0x01 << 6` | `IsRetroactiveMask` | yes | yes |
| 7 | `0x01 << 7` | `IsSynthesizedNonUniqueMask` | yes | yes |
| 8–15 | `0xFF << 8` | `NumConditionalRequirementsMask` | yes | yes |
| 16 | `0x01 << 16` | `HasResilientWitnessesMask` | yes | yes |
| 17 | `0x01 << 17` | `HasGenericWitnessTableMask` | yes | yes |
| 18 | `0x01 << 18` | `IsConformanceOfProtocolMask` (protocol-to-protocol conformance) | — | **new** (6.2 `MetadataValues.h:768`) |
| 19 | `0x01 << 19` | `HasGlobalActorIsolation` | — | **new** (6.2 `:769`) |
| 20–23 | — | unused | — | — |
| 24–31 | `0xFF << 24` | `NumConditionalPackDescriptorsMask` | — | **new** (6.2 `:771-772`) |

5.7 reads bits 18/19/24–31 as zero/reserved and ignores them. That is benign
for bits 18/19 (isolation checks simply don't happen), but **fatal for
bits 24–31**, because the pack count says how many trailing objects sit
between the conditional requirements and the resilient-witness header (§3).

---

## 2. Trailing objects — where 6.2 actually diverges

`TargetProtocolConformanceDescriptor` inherits
`swift::ABI::TrailingObjects<Self, ...>` (`TrailingObjects.h`):
trailing object *k* starts at `sizeof(Self)` (16) plus the sum of
`sizeof(T) * numTrailingObjects(T)` for all earlier types, realigning up to
`alignof(T)` when alignment increases (`TrailingObjects.h:168-181`).
For conformance descriptors all alignments here are 4 except
`GenericPackShapeDescriptor` (align 2, size 8, always at a 4-aligned offset
in practice), so offsets are plain cumulative sums.

5.7 trailing order (`Metadata.h:2433-2439`, counts at `:2591-2613`):

1. `TargetRelativeContextPointer` — retroactive context, 4 bytes, count = `Flags.isRetroactive() ? 1 : 0`
2. `TargetGenericRequirementDescriptor[]` — conditional requirements, **12 bytes each**, count = `Flags.getNumConditionalRequirements()` (bits 8–15)
3. `TargetResilientWitnessesHeader` — **4 bytes, 0 or 1**, present iff bit 16; contains `uint32_t NumWitnesses` at +0 (`Metadata.h:2422-2425`)
4. `TargetResilientWitness[]` — **8 bytes each**: `Requirement` int32 relative-indirectable protocol-requirement pointer (`Metadata.h:574-576` in 5.7 numbering: `TargetRelativeProtocolRequirementPointer = RelativeIndirectablePointer<..., nullable=true>`) at +0, `union { Impl; FuncImpl; }` int32 at +4. Count = header `NumWitnesses`.
5. `TargetGenericWitnessTable` — **12 bytes, 0 or 1**, present iff bit 17 (§4)

6.2 trailing order (`Metadata.h:2823-2831`, counts at `:3022-3053`):

1. `TargetRelativeContextPointer` — same
2. `TargetGenericRequirementDescriptor[]` — same
3. **`GenericPackShapeDescriptor[]` — NEW, 8 bytes each**, count = `Flags.getNumConditionalPackShapeDescriptors()` (bits 24–31); struct at 6.2 `GenericContext.h:291-304`: `GenericPackKind Kind` (uint16 enum: Metadata=0, WitnessTable=1) at +0, `uint16_t Index` at +2, `uint16_t ShapeClass` at +4, `uint16_t Unused` at +6
4. `TargetResilientWitnessesHeader` — same
5. `TargetResilientWitness[]` — same
6. `TargetGenericWitnessTable` — same
7. **`TargetGlobalActorReference` — NEW, last, 8 bytes**, present iff bit 19. Struct 6.2 `Metadata.h:2794-2811`: `type` (RelativeDirectPointer<const char>, int32) at +0, `conformance` (RelativeIndirectablePointer to a conformance descriptor signed with `__ptrauth_swift_protocol_conformance_descriptor`, discriminator `0xc6eb`, int32) at +4.

So in 6.2:

```
off_resilientHeader = 16 + 4*isRetroactive + 12*numCondReqs + 8*numPacks
off_genericTable    = off_resilientHeader + (hasResilient ? 4 + 8*numWitnesses : 0)
```

A 5.7 runtime computes both without the `8*numPacks` term. When
`numPacks > 0`:

- `getResilientWitnesses()` reads the first pack descriptor's first 4 bytes
  (`Kind | Index<<16`) as `NumWitnesses`, then walks "witnesses" through the
  pack array.
- `getGenericWitnessTable()` returns a pointer `8*numPacks` bytes early —
  into the pack array / resilient witnesses — and `swift_getWitnessTable`
  reads garbage `WitnessTableSizeInWords`, private size, `Instantiator` and
  `PrivateData` from it (`Metadata.cpp` 5.7:5310-5355, 6.2:6447-6491).
- `doesNotRequireInstantiation` (both `Metadata.cpp` 5.7:4969-4998 /
  6.2:6085-6114, textually identical) calls `getResilientWitnesses()` and
  `getGenericWitnessTable()`, so its answer is garbage too.

When `numPacks == 0` (the common case: no parameter-pack conditional
requirements) the 5.7 trailing offsets coincide with 6.2, and the appended
`TargetGlobalActorReference` (after the generic table) is simply never read
by 5.7. Note also 6.2 `getWitnessTable(type, context)` additionally calls
`_checkWitnessTableIsolation` and returns `nullptr` if the global-actor
check fails (6.2 `ProtocolConformance.cpp:419-421, 442-500`); 5.7 has no
such failure mode. That asymmetry cannot explain 5.7 returning NULL — it
explains the opposite.

### `TargetGenericRequirementDescriptor` (12 bytes, layout identical)

5.7 `GenericContext.h:97-207`; 6.2 `GenericContext.h:121-260` (6.2 adds the
`InvertedProtocols` union member at +8, which reuses the same 4 bytes).

| +0 | `Flags` `GenericRequirementFlags` (uint32) |
|---|---|
| +4 | `Param` RelativeDirectPointer<const char> (int32) — mangled subject type |
| +8 | union (int32): `Type` (mangled SameType/BaseClass type) / `Protocol` (RelativeTargetProtocolDescriptorPointer) / `Conformance` (RelativeIndirectablePointer to conformance descriptor) / `Layout` (uint32) / 6.2-only `InvertedProtocols { uint16_t GenericParamIndex; InvertibleProtocolSet Protocols; }` |

`GenericRequirementFlags` (5.7 `MetadataValues.h:1868-1916`;
6.2 `:2318-2387`): kind = bits 0–4; bit 5 = 6.2-only `isPackRequirement`
(5.7: unused); bit 6 = 5.7 `hasExtraArgument` (6.2: deliberately never set,
"Don't set 0x40 for compatibility with pre-Swift 5.8 runtimes", 6.2:2319);
bit 7 = `hasKeyArgument` (both); bit 8 = 6.2-only `isValueRequirement`.

`GenericRequirementKind`: 5.7 (`MetadataValues.h:1854-1866`) =
Protocol 0, SameType 1, BaseClass 2, SameConformance 3, Layout 0x1F.
6.2 (`:2296-2316`) adds **SameShape = 4** and **InvertedProtocols = 5**.
5.7 `hasKnownKind()` (`GenericContext.h:195-206`) returns false for 4/5,
and 5.7 `_checkGenericRequirements` (`ProtocolConformance.cpp:1258-1373`)
bails at its first loop iteration with `TypeLookupError("unknown kind")`
(line 1265-1266), making `Descriptor::getWitnessTable` return `nullptr`
before `swift_getWitnessTable` is ever reached. 6.2's version
(`ProtocolConformance.cpp:2206-2308`) dispatches pack/value requirements
first (lines 2218-2232) and handles SameShape/InvertedProtocols explicitly
(lines 1734-1751, 1890-1930).

Instantiation-argument layout also differs for pack requirements: 6.2
`instantiateWitnessTable` heap-allocates a witness-table pack
(`swift_allocateWitnessTablePack`) for `isPackRequirement()` key arguments
(6.2 `Metadata.cpp:6360-6373`), whereas 5.7 copies one pointer per
key/extra argument (5.7 `Metadata.cpp:5227-5243`). Any conformance whose
conditional signature contains a pack requirement therefore gets misaligned
instantiation args even if the trailing-object offset problem is fixed.

---

## 3. `TargetGenericWitnessTable` — the "lazy witness table" (identical)

There is no `WitnessTableLazyEntry` type in either tag. Laziness is this
trailing struct (5.7 `Metadata.h:2315-2353`, 6.2 `:2679-2717`, identical):

| +0 | `WitnessTableSizeInWords` uint16 — words copied from the pattern |
|---|---|
| +2 | `WitnessTablePrivateSizeInWordsAndRequiresInstantiation` uint16 — private words are `value >> 1`; low bit `requiresInstantiation()` (compiler always sets it when emitting a generic table; functionally meaningless today) |
| +4 | `Instantiator` `TargetCompactFunctionPointer<...>` — int32 relative offset to a function `(instantiatedTable, type, instantiationArgs)`, nullable |
| +8 | `PrivateData` `RelativeDirectPointer<PrivateDataType>` (int32) → `void *[NumGenericMetadataPrivateDataWords=16]` cache storage (128 bytes), or null if preallocated caches disabled |

Total 12 bytes. Caching (both versions, `Metadata.cpp`): if the conforming
type descriptor is non-generic and `PrivateData != null`, the instantiated
table is a singleton stored atomically in `PrivateData[0]`
(`getNondependentWitnessTable`, 5.7:5274-5308); otherwise a
`MetadataCache<GenericWitnessTableCacheTag>` keyed by the
`GenericWitnessTable*` (5.7:4950-4964, `getCache()`), or a global cache if
`PrivateData == nullptr`. Table size =
`(privateWords + 1 + protocol->NumRequirements) * 8`
(`WitnessTableCacheEntry::getWitnessTableSize`, 5.7 `Metadata.cpp:4903-4911`).

`swift_getWitnessTable(conformance, type, instantiationArgs)`
(5.7 `Metadata.cpp:5310-5355`; 6.2 `:6447-6491`; logic unchanged):

1. `genericTable = conformance->getGenericWitnessTable()` (trailing, bit 17).
2. If `!genericTable || doesNotRequireInstantiation(...)` → return
   `conformance->getWitnessTablePattern()` directly (after foreign-table
   uniquing for synthesized-non-unique conformances).
   `doesNotRequireInstantiation` = `!requiresInstantiation() &&
   getResilientWitnesses().empty() &&
   WitnessTableSizeInWords == NumRequirements + 1 &&
   Instantiator.isNull() && privateWords == 0`.
3. Else if conforming type is non-generic and `PrivateData != nullptr` →
   singleton-cache instantiation.
4. Else → per-`GenericWitnessTable*` cache `getOrInsert(type, ...)`.

`instantiateWitnessTable` (5.7 `Metadata.cpp:5181-5255`; 6.2 `:6295-6391`,
differences only in conditional-arg copying noted above):

- allocate `(privateWords + 1 + NumRequirements)` words, zeroed;
  address point = base + privateWords (private area addressed negatively);
- slot 0: if pattern non-null, copy pattern slots verbatim for slot 0 and
  `copyProtocolWitness` (re-sign per requirement kind) for the rest, up to
  `WitnessTableSizeInWords` entries; if pattern null, slot 0 = conformance
  descriptor pointer, `WitnessTableSizeInWords` must be 0;
- copy conditional-requirement key/extra args into `table[-1-i]`;
- `initializeResilientWitnessTable` (5.7:5114-5177): place each resilient
  witness at slot `requirementIndex + 1`, fill still-empty slots from
  protocol-requirement defaults, then realize base-protocol slots via
  `swift_getAssociatedConformanceWitnessSlow`;
- call `Instantiator(table, type, instantiationArgs)` if non-null.

This is the *dependent generic witness table* mechanism: the pattern is a
template, `Instantiator` is compiler-generated code that patches dependent
slots (associated-type metadata, dependent conformances) for the concrete
generic arguments. **An interposer must not skip the `Instantiator` call**,
and must allocate the same `(privateWords + 1 + NumReqs)` size — SwiftUI
code addresses private storage at negative offsets from the address point.

---

## 4. Related fixed layouts (all identical unless noted)

**Protocol descriptor** `TargetProtocolDescriptor`
(5.7 `Metadata.h:2855-2943`; 6.2 `:3311-3399`). Inherits
`TargetContextDescriptor` (5.7 `:2637-2642`): `Flags` uint32 at +0,
`Parent` relative-indirectable int32 at +4 (8 bytes total). Then:

| +8 | `Name` RelativeDirectPointer<const char> (int32) |
|---|---|
| +12 | `NumRequirementsInSignature` uint32 |
| +16 | `NumRequirements` uint32 |
| +20 | `AssociatedTypeNames` RelativeDirectPointer<const char, nullable> (int32) |

Fixed part 24 bytes. Trailing: `GenericRequirementDescriptor[NumRequirementsInSignature]`
(12 ea, from offset 24), then `TargetProtocolRequirement[NumRequirements]`
(5.7 `Metadata.h:1545-1562`; 6.2 `:1823-1840`, identical):
`Flags` uint32 at +0 (kind bits 0–3: BaseProtocol 0, Method 1, Init 2,
Getter 3, Setter 4, ReadCoroutine 5, ModifyCoroutine 6,
AssociatedTypeAccessFunction 7, AssociatedConformanceAccessFunction 8;
`IsInstance` 0x10, `IsAsync` 0x20, extra discriminator bits 16+ —
`MetadataValues.h` 5.7:540-641 / 6.2:621-746),
default-implementation union int32 at +4 → **8 bytes per requirement**.
Requirement *i* lives at `proto + 24 + 12*NumReqSig + 8*i`; the witness
table slot for requirement *i* is `i + 1` (`WitnessTableFirstRequirementOffset
= 1`, `MetadataValues.h` 5.7:1441 / 6.2: same).

**Context descriptor flags** (`ContextDescriptorFlags`,
`MetadataValues.h` 5.7:1478-1553; 6.2:1843+): kind bits 0–4
(Module 0, Extension 1, Anonymous 2, Protocol 3, OpaqueType 4,
Type_First 16 … Type_Last 31), bit 5 (5.7: unused; **6.2:
`hasInvertibleProtocols`**), bit 6 unique (`0x40`), bit 7 generic (`0x80`),
format version bits 8–15, kind-specific flags bits 16–31. 5.7
`equalContexts` (below) reads only kind/unique — new bit 5 is harmless
there, but 5.7 *generic-context* walking (`TrailingGenericContextObjects`,
5.7 `GenericContext.h:349-365` vs 6.2 `:506-536`) does not know the 6.2
appended trailing types (`GenericPackShapeHeader` 4B,
`GenericPackShapeDescriptor[]`, `ConditionalInvertibleProtocolSet`,
counts, conditional invertible requirements, `GenericValueHeader`/descriptors
— all appended *after* params+requirements, so params/requirements offsets
still agree; only full-signature consumers diverge).

**Type context descriptor** `TargetTypeContextDescriptor`
(5.7 `Metadata.h:3524-3546`; 6.2 `:4007-4025`): base 8 bytes, then
`Name` int32 at +8, `AccessFunctionPtr` compact-fn-pointer int32 at **+12**,
`Fields` int32 at +16; fixed part 20 bytes, identical. `AccessFunctionPtr`
is what `getCanonicalTypeMetadata` calls for non-generic types and what an
interposer can use as a type-identity oracle (§8).

**Nominal type metadata `Description` offsets** (canonical address point):
struct/enum/optional (`TargetValueMetadata`, 5.7 `Metadata.h:1164-1172`):
`Kind` word at +0, signed `Description` pointer at **+8**.
Class (`TargetClassMetadata` over the ObjC-interop variant,
5.7 `Metadata.h:790-843` + `:722-761`): isa +0, Superclass +8,
CacheData +16/+24, Data +32, Flags +40, InstanceAddressPoint +44,
InstanceSize +48, InstanceAlignMask/Reserved +52, ClassSize +56,
ClassAddressPoint +60, signed `Description` at **+64**. All signed with
`__ptrauth_swift_type_descriptor` (discriminator `0xae86`, unchanged).

**Relative witness tables (6.2-only, opt-in).**
`TargetRelativeWitnessTable` (6.2 `Metadata.h:1895-1905`): slot 0 is an
int32 `RelativeIndirectablePointer` to the conformance descriptor; all base
protocol slots are int32 relative pointers; associated-type/conformance
slots hold a relative pointer with low bit **set** to
`(mangledName | 1)`. `swift_getWitnessTableRelative`
(6.2 `Metadata.cpp:6743-6792`) returns either the (signed, disc `0xb830`)
static pattern or a cached dynamic table whose pointer has low bit **1**
set as the "conditional/dynamic" tag (`((uintptr_t)table | 1)`, :6790-6792);
`lookThroughOptionalConditionalWitnessTable` strips it and reads slot 0 via
the relative pointer. `instantiateRelativeWitnessTable`
(6.2 `Metadata.cpp:6627-6706`) builds such tables with size
`(privateWords + 1 + numBaseProtocolRequirements) * 8` — note: *fewer* slots
than a classic table.

Emission is controlled by the compiler frontend flag
`-enable-relative-protocol-witness-tables`, which the stdlib build passes
only when `SWIFT_STDLIB_USE_RELATIVE_PROTOCOL_WITNESS_TABLES=ON`
(default **FALSE** in `stdlib/cmake/modules/StdlibOptions.cmake`; the flag
is added for stdlib sources in `SwiftSource.cmake`). Normal app code does
not get relative patterns. If the app *was* built with it, a 5.7 runtime
reading `swift_getWitnessTable` (classic) on such a conformance gets:
pattern slot 0 = int32 offset sign-extended as if it were an absolute
pointer → `getDescription()` garbage → `getProtocol()` garbage/null, and
every other slot misinterpreted as an 8-byte pointer. Detectable in one
check: `pattern[0]` (as int32 at pattern+0) resolves via
`pattern+0 + int32 == desc`, whereas a classic pattern has
`*(void**)pattern == desc`.

**Pointer-auth discriminators** (`SpecialPointerAuthDiscriminators`,
`MetadataValues.h`): `TypeDescriptor = 0xae86` and
`ProtocolConformanceDescriptor = 0xc6eb` are **unchanged** between tags
(5.7:1344,1350; 6.2:1677,1683). `RelativeProtocolWitnessTable = 0xb830`
exists only in 6.2 (`:1786`). 6.2 adds `__ptrauth_swift_protocol_conformance_descriptor`
(`Config.h` 6.2:275-277) used for the new `TargetGlobalActorReference::
conformance` field, and annotates context-descriptor structs with
`swift_ptrauth_struct_context_descriptor(name)` =
`ptrauth_struct(ptrauth_key_process_dependent_data, ptrauth_string_discriminator(#name))`
(6.2 `Config.h:385-387`, used throughout 6.2 `Metadata.h`); 5.7 has no such
annotations in its runtime headers. Whether the 6.2 *compiler* signs any
given descriptor field with the struct schema vs. the legacy
`__ptrauth_swift_type_descriptor` schema depends on IRGen pointer-auth
schemas and deployment target — not determinable from these runtime headers.
Treat as an unverified hypothesis (§7 H5) with a concrete on-device test.

---

## 5. The `__swift5_proto` section

- Section: `__TEXT,__swift5_proto`
  (`MachOProtocolConformancesSection`, `ImageInspectionCommon.h:29` both tags).
  Sibling: `__TEXT,__swift5_protos` (protocol descriptors), `:26`.
- Contents: an array of `ProtocolConformanceRecord` =
  `RelativeDirectPointer<TargetProtocolConformanceDescriptor, nullable=false>`
  (5.7 `Metadata.h:2618-2623`; 6.2 `:3058-3063`) — **one int32 per record,
  stride 4, pointing at the conformance descriptor; no witness-table pointers
  in the section itself.**
- Registration (5.7 `ImageInspectionMachO.cpp:150-154`; 6.2 `:264-269`):
  `initializeProtocolConformanceLookup()` registers an image callback
  (`objc_addLoadImageFunc` / `_dyld_register_func_for_add_image`; 6.2 adds
  the `objc_addLoadImageFunc2`/`_dyld_lookup_section_info` fast path with
  section-location kinds `swift5_protos=0`, `swift5_proto=1` — same bytes).
  The callback does `getsectiondata(mh, "__TEXT", "__swift5_proto", &size)`
  and calls `addImageProtocolConformanceBlockCallbackUnsafe`, which appends
  a `ConformanceSection{begin,end}` (record pointers, 5.7
  `ProtocolConformance.cpp:359-378`) and **clears the conformance cache**
  (`:543-607`). There is no name-based "descriptor list" API in the runtime;
  iteration is always over these registered sections. Static images can
  instead call the exported `swift_registerProtocolConformances(begin, end)`
  (5.7 `ProtocolConformance.cpp:619-623`).
- Caveat: if dyld shared-cache/on-disk optimizations are active, the
  callback may *skip* a section (`:561-601`): shared-cache sections are
  ignored in favor of dyld's prebuilt tables, and images with
  `_dyld_has_preoptimized_swift_protocol_conformances` are skipped too
  (kept only in `DyldOptimizedSections` for debug validation).

---

## 6. Runtime lookup algorithms

### 6.1 `(type, protocol) -> witness table`: `swift_conformsToProtocol`

Exported as `swift_conformsToProtocol(type, protocol)`
(`Casting.h` 5.7:243-245; via the CompatibilityOverride machinery its Impl is
`swift_conformsToProtocolImpl`, 5.7 `ProtocolConformance.cpp:1126-1149`;
6.2 adds `swift_conformsToProtocol2/Common/WithExecutionContext`).
There is **no `swift_getWitnessTableSlow(type, protocol)` in either tag** —
that name does not exist in 5.7 or 6.2 runtime sources. The two entry points are:

- `swift_getWitnessTable(conformance, type, instantiationArgs)` —
  descriptor → table (§3). Exported, C calling convention
  (`Runtime/Metadata.h` 5.7:344-348; 6.2:367-370, +Relative variant
  6.2:372-376).
- `swift_conformsToProtocol(type, protocol)` — the section-scanning lookup:

1. **Cache**: `searchInConformanceCache` (5.7 `:631-647`) walks the type and
   its (possibly incomplete) superclasses, key `(type, protocol)`.
2. **Dyld** (if optimizations active): `findConformanceWithDyld`
   (5.7 `:876-966`). Result kinds: found-descriptor (asserts
   `getProtocol()==protocol` and candidate matches; if the descriptor has a
   generic witness table it defers to the scan with
   `{nullptr, desc, false}`, else returns its table), found-witness-table,
   not-found (fall through), **definitive-failure → return `{nullptr,false}`
   immediately, no section scan** (5.7 `:994-995`, `:949-955`).
3. **Section scan** (5.7 `:1038-1075`; 6.2 equivalent at
   `ProtocolConformance.cpp:1313-1346`): for each registered section
   (forward, or reversed iff `scanSectionsBackwards` from legacy bincompat,
   `:449-451`), for each record `desc = *record.get()`:
   - `if (desc.getProtocol() != protocol) continue;` — this is the int32
     indirectable resolution at desc+0 compared by pointer identity.
   - `ConformanceCandidate(desc)` (5.7 `:682-703`): if
     `desc.getTypeDescriptor()` (TypeRef resolution, §1) is non-null, the
     candidate is that *context descriptor*; else if
     `desc.getCanonicalTypeMetadata()` (5.7 `:303-334`: ObjC class →
     `getMetadataForClass`; non-generic type descriptor → access function
     at Abstract; protocol type descriptor → simple protocol metadata)
     is non-null, the candidate is that *metadata pointer*.
   - `candidate.getMatchingType(type, instantiateSuperclasses)` walks the
     superclass chain; `matches()` (5.7 `:706-722`) is pointer equality for
     metadata candidates, else
     `equalContexts(type->getTypeContextDescriptor(), candidateDesc)`
     where `getContextDescriptor(type)` (5.7 `:652-677`) also special-cases
     single-protocol existentials (candidate descriptor = the protocol
     descriptor itself, for self-conformance).
   - `equalContexts` (5.7 `Metadata.cpp:2141-2188`; 6.2 `:2660-2707`,
     identical): pointer-equal fast path; null → false; either unique
     (bit 0x40) → false; kind must match; parents recurse via the int32
     indirectable `Parent` at +4; Module → name strcmp; Extension/Anonymous
     → false; type kinds → `TypeContextIdentity` (parent + name at +8).
   - On match: `desc.getWitnessTable(matchingType)`, cache under
     `(matchingType, protocol)`.
4. Pick the most specific (closest to the given type) scanned hit; cache
   negative results only if no uninstantiated superclass was skipped.

`Descriptor::getWitnessTable(type)` (5.7 `:338-356`): if
`hasConditionalRequirements()`, run `_checkGenericRequirements` with
`SubstGenericParametersFromMetadata(type)`; error → `nullptr`. Then
`swift_getWitnessTable(this, type, args.data())`. 6.2 (`:378-423`) always
runs the check when the type has generic params, uses the new 7-arg
`_checkGenericRequirements`, dispatches to
`swift_getWitnessTableRelative` under
`SWIFT_STDLIB_USE_RELATIVE_PROTOCOL_WITNESS_TABLES`, and finally applies the
global-actor isolation check (can return `nullptr`).

### 6.2 Associated type: `swift_getAssociatedTypeWitness`

Signature (SWIFT_CC(swift), i.e. indirect-result registers on arm64):
`swift_getAssociatedTypeWitness(request, wtable, conformingType, reqBase, assocType)`
(`Runtime/Metadata.h` 5.7:359-364). `reqBase` is defined as
`protocol->getRequirements().data() - 1` (slot-0-relative), so
`witnessIndex = assocType - reqBase` = requirement index + 1.
`swift_getAssociatedTypeWitnessSlow` is the internal slow half
(CompatibilityOverride def), called after the fast-path test in
5.7 `Metadata.cpp:5386-5525` / `:5528-5557`:

1. `witnessAddr = &((atomic<const Metadata*>*)wtable)[witnessIndex]`;
   load slot; authenticate with `ptrauth_key_process_independent_code`,
   discriminator = blend(witnessAddr, `assocType->Flags.getExtraDiscriminator()`
   = Flags bits 16+).
2. Low bit clear → already a metadata pointer; return `{meta, Complete}`.
3. Else slot = `(mangledName | 1)`: strip bit 0. If first byte is `0xFF`,
   the name is relative to the protocol context (generic param depth 0
   index 0 = `conformingType`); else substitutions come from the conforming
   type (after `findConformingSuperclass(conformingType, conformance)`).
   Resolve with `swift_getTypeByMangledName(request, mangled, genericArgs,
   substMeta, substWitness)`, where dependent witness tables recurse into
   `swift_getAssociatedConformanceWitness`.
4. On demangle error or null meta, 5.7 **fatalErrors** (5.7
   `Metadata.cpp:5493-5505`) — it does not return NULL. On Complete, it
   stores the meta back into the slot, signed the same way (only safe for
   writable tables).
5. 6.2 relative variant (`swift_getAssociatedTypeWitnessRelative`, 6.2
   `Metadata.cpp:7097-7108`; slow impl `:7015-7094`): slot is int32,
   `value = slotAddr + int32`, low bit must be set, `mangled = value & ~1`;
   **no store-back** (relative tables are immutable); always goes through
   the demangle path.

### 6.3 Associated conformance: `swift_getAssociatedConformanceWitness`

(5.7 `Metadata.cpp:5562-5700`; 6.2 classic `:7113-7251`, relative
`:7254-7340`.) Same slot/index/authentication as §6.2, except:

- Authentication only if `req.Flags.isSignedWithAddress()` (kind !=
  BaseProtocol); key `ptrauth_key_associated_conformance`
  (= process-independent code), blend(slotAddr, extraDiscriminator).
- Low bit clear → already a `WitnessTable*` (for BaseProtocol slots this is
  the normal case, unsigned).
- Else the slot is a 5-byte mangled "relative accessor" stub:
  `mangledName[0]` is `0x07` or `0x08`, bytes 1–4 are an int32 offset;
  resolve with `TargetCompactFunctionPointer::resolve(mangled+1, offset)`,
  sign as function pointer (key `ptrauth_key_function_pointer`, disc 0),
  and call `witnessFn(assocTypeMeta, conformingType, wtable)` — this is the
  *witness-table accessor* function pointer stored in the slot. Cache the
  result back (signed) if applicable.
- 6.2 relative variant resolves the accessor the same way but callers pass
  the *original* (possibly `|1`-tagged dynamic) table pointer
  (6.2 `Metadata.cpp:7297-7320`).

Base-protocol slots are normally pre-realized during instantiation
(`initializeResilientWitnessTable` calls the slow function, 5.7
`Metadata.cpp:5165-5176`); the fast entry point asserts
kind == AssociatedConformanceAccessFunction.

---

## 7. What a 5.7 runtime misreads — hypotheses ranked

Evidence status is from the sources above only; on-device confirmation steps
are in §9.

- **H1 (proven, source-level) — pack trailing-object shift.**
  If `Flags` bits 24–31 (`numPacks`) > 0, every 5.7-computed offset after
  the conditional requirements is wrong by `8*numPacks` bytes (§2). Affects
  `getResilientWitnesses()`, `getGenericWitnessTable()`, and therefore
  `doesNotRequireInstantiation()` and `swift_getWitnessTable()`.
  Requires parameter-pack conditional requirements to trigger.
- **H2 (proven, source-level) — unknown requirement kinds / pack+value bits.**
  Conditional requirements with kind SameShape (4) or InvertedProtocols (5),
  or with the pack (0x20) / value (0x100) flag bits, make 5.7
  `_checkGenericRequirements` return an error → `getWitnessTable` returns
  `nullptr` for that conformance even though the descriptor, type and
  protocol all match. Also, 5.7's instantiation-arg copying
  (`hasExtraArgument` bit 6) no longer matches 6.2's pack-aware layout
  (§2), so even a "successful" check produces wrong private-area args for
  pack conformances.
- **H3 (proven, conditional) — relative witness-table patterns.**
  Only if the app was compiled with
  `-enable-relative-protocol-witness-tables` (default OFF for apps; stdlib
  option default FALSE). Then the pattern's slot 0 is an int32 relative
  pointer and other slots are int32s; 5.7 treats slot 0 as an absolute
  `Description*` → garbage protocol → NULL/garbage witnesses, and
  `swift_getAssociatedTypeWitness` slot arithmetic (8-byte slots) is wrong.
  One-line check: `*(void**)pattern == desc` (classic) vs
  `pattern + *(int32*)pattern == desc` (relative).
- **H4 (proven, source-level) — dyld short-circuit / section skip.**
  On iOS 16, if dyld optimizations are active, a
  `_dyld_protocol_conformance_on_disk` *definitive failure* returns NULL
  without scanning sections (5.7 `ProtocolConformance.cpp:994-995`), and
  pre-optimized images' sections are never registered (`:585-601`). The
  dyld-side parser is the OS's, version-matched to iOS 16, not to the 6.2
  compiler — the same H1/H2 conditions can produce a dyld definitive
  failure. An interposer that only calls RTLD_NEXT inherits this.
- **H5 (unverified) — pointer-auth schema drift for descriptor pointers.**
  6.2 annotates context-descriptor structs with
  `swift_ptrauth_struct_context_descriptor` (process-dependent data + string
  discriminator of struct name) in its runtime headers, which 5.7 lacks;
  the legacy discriminators (`0xae86`, `0xc6eb`) are unchanged. If 6.2-compiled
  metadata signs e.g. `Description`/`Parent`/indirect `TypeRef` pointers with
  the new struct schema, 5.7 authentication in `getTypeDescriptor()`,
  `getCanonicalTypeMetadata()` and `equalContexts()` yields garbage → the
  candidate never matches → NULL witness table, and associated-type slots
  (signed per-slot, scheme unchanged) would still work once a table is in
  hand. This cannot be settled from runtime headers alone (compiler IRGen
  schema selection is deployment-target dependent); test per §9.
- **H6 (proven negative) — the fixed header, section, and matching logic.**
  Offsets 0/4/8/12, `TypeReferenceKind` values, protocol-descriptor layout,
  generic-requirement layout, `GenericWitnessTable` layout, section name and
  stride, `equalContexts`, `doesNotRequireInstantiation`, and the scan
  algorithm are identical in both tags. **A plain non-conditional,
  non-generic (or simply-conditional with classic kinds), non-resilient,
  classic-pattern 6.2 conformance resolves correctly on 5.7** if its section
  is registered and dyld doesn't intervene. Observed NULLs for such
  conformances therefore point at H3/H4/H5 or at section registration, not
  at header misreads. (The DependencyKey conformances in a typical TCA-style
  app are exactly this plain shape, which makes H4/H5/registration the prime
  suspects there, with H1/H2 applying to any generic conditional conformance
  in the same app.)

Also relevant: negative-result caching. The runtime caches
`(type, protocol) -> nullptr` guarded by section count; registering a new
section clears it (`:543-550`). An interposer with its own cache must
replicate invalidation on image load, or must not cache negatives across
image registrations.

---

## 8. Interposer algorithm (what the compat dylib needs)

Interpose the *lookup* entry points, not just the forwarding wrappers:

- `swift_conformsToProtocol(type, protocol)` (and, if dlsym'd by 6.2 code,
  provide `swift_conformsToProtocol2/Common/WithExecutionContext` stubs
  forwarding to the same logic) — 2 args, C convention.
- `swift_getWitnessTable(conformance, type, instantiationArgs)` — **3 args**,
  C convention (`Runtime/Metadata.h`). (Existing compat code declares this
  with 2 args and drops `instantiationArgs`; fix the signature when
  implementing — harmless for plain conformances, wrong for generic ones.)
- `swift_getAssociatedTypeWitness(request, wtable, conformingType, reqBase, assocType)`
  and `swift_getAssociatedConformanceWitness(wtable, conformingType, assocType, reqBase, assocConformance)`
  — SWIFT_CC(swift) convention (return `MetadataResponse` in r0/r1;
  arguments in the Swift indirect-result register sequence — declare with
  `__attribute__((swiftcall))` equivalents or asm thunks matching existing
  compat shims). The 6.2-generated app code calls the classic variants
  unless built with relative tables; if relative tables are detected (H3),
  also provide `swift_getAssociatedTypeWitnessRelative` /
  `swift_getAssociatedConformanceWitnessRelative` /
  `swift_getWitnessTableRelative` with the same SWIFT_CC(swift) convention.

Resolution of `(typeMeta, protocolDesc)`:

1. Call real `swift_conformsToProtocol` (RTLD_NEXT) first; non-null → return.
   (Keeps all 5.7-native conformances bit-identical.)
2. Own scan — do not rely on dyld or on the runtime's section list:
   enumerate images (`_dyld_image_count`, `_dyld_get_image_header`,
   `_dyld_get_image_name`), `getsectiondata(mh, "__TEXT", "__swift5_proto", &size)`
   per image (at minimum the app image and any image whose
   `__swift5_types`/`__swift5_protos` your compat code already scans).
   Records are int32s; `desc = (recordAddr) + *(int32*)recordAddr`.
   Re-scan or version-stamp on dlopen/image-add notifications (or simply
   scan lazily on every miss — records are cheap).
3. Parse the descriptor 6.2-style (§1–§2): resolve `Protocol` (int32
   indirectable; authenticate indirect targets with disc `0xae86`,
   key process-independent data — or `ptrauth_strip` then compare, which is
   sufficient for identity); skip if `!= protocolDesc`.
4. Type match (any of, in order):
   a. Resolve `TypeRef` (kind from Flags bits 3–5) to `candDesc`.
      Get `typeDesc` by authenticating the `Description` field of
      `typeMeta` (struct/enum: canonical+8; class: canonical+64; signed,
      disc `0xae86`). Pointer-equal → match.
   b. Else, if `candDesc` is a type context descriptor and non-generic
      (its Flags@(candDesc) bit 7 clear), call its access function
      (compact fn ptr int32 at candDesc+12; resolve `fieldAddr+raw`, sign
      fn-pointer key 0) SWIFT_CC(swift) with request `0xFF` (Abstract,
      blocking) → `MetadataResponse{Value,State}` in r0/r1. Match if
      `Value == typeMeta`, or `Value` appears walking superclasses of
      `typeMeta` via exported `_swift_class_getSuperclass`.
      (For generic candidate types the access function needs generic args —
      do not call it with only a request.)
   c. Else replicate `equalContexts` (§6.1): recursive parent walk
      (`Parent` int32 indirectable at desc+4, authenticated disc `0xae86`),
      unique-bit rejection, Module name (int32 rel at +8) strcmp, type name
      (int32 rel at typeDesc+8) equality. Exported helper
      `swift_compareTypeContextDescriptors(a, b)` (SWIFT_CC(swift)) can be
      RTLD_NEXT'd for step (a)/(c) if both descriptors are in hand.
   d. Self-conformance: if `candDesc == protocolDesc` and `typeMeta` is a
      single-protocol existential over `protocolDesc`, treat as match
      (mirrors 5.7 `getContextDescriptor`).
   Walk superclasses for class types (same `_swift_class_getSuperclass`
   chain) — a conformance on a superclass matches the subclass, with the
   *matching superclass* as the effective conforming type for step 5.
5. Build the witness table for the matched descriptor:
   - Compute 6.2 trailing offsets (§2 formula). Check the "safe for real
     runtime" predicate: `numPacks == 0`, every conditional requirement has
     kind ∈ {0,1,2,3,0x1F} and pack/value bits clear, pattern slot 0 is
     classic (`*(void**)pattern == desc` or pattern null). If safe, call
     real `swift_getWitnessTable(desc, type, args)` where `args` are built
     by the real runtime's own conditional check — i.e. simply call
     `desc`-based real entry with `instantiationArgs = NULL` only when
     `numCondReqs == 0`; when `numCondReqs > 0` you must supply args
     (step 6), because 5.7's `Descriptor::getWitnessTable` is internal.
     Practical shortcut: for `numCondReqs == 0` conformances the real entry
     with NULL args is exact.
   - If not safe (or real returned NULL), instantiate yourself:
     size = `(privateWords + 1 + proto->NumRequirements) * 8` (proto =
     resolved Protocol at desc+0; `NumRequirements` u32 at proto+16);
     zeroed allocation; `table = base + privateWords`;
     copy `min(WitnessTableSizeInWords, ...)` pattern slots — slot 0
     verbatim, other slots re-signed per requirement kind (strip, then
     `ptrauth_sign_unauthenticated` with key process-independent-code and
     disc = blend(newSlotAddr, reqExtraDisc); BaseProtocol slots unsigned
     copy; method slots signed as code only if `!req.Flags.isAsync()` per
     5.7 `initProtocolWitness`, bit 5 of requirement Flags) — or, if the
     pattern is relative (H3), convert each int32 entry to
     `entryAddr + int32` and then apply the same signing, treating
     low-bit-set entries as mangled-name slots (`ptr|1` classic encoding);
     fill conditional args at negative slots (step 6); run the resilient
     fill (witness.Requirement resolves to requirement index →
     slot index+1; defaults from requirement +4 default-impl union);
     call `Instantiator` (compact fn ptr at genericTable+4, fn-pointer
     key 0, SWIFT_CC(swift), args `(table, effectiveType, args)`).
     Cache by `(desc, effectiveType, argsHash)` in your own table — do not
     write into `GenericWitnessTable->PrivateData` (the real 5.7 runtime may
     concurrently use it, and two different table objects for one
     conformance break witness-table identity that SwiftUI may rely on via
     `swift_compareWitnessTables`, which compares descriptions).
   - Relative-pattern dynamic tables (only under H3): replicate
     `instantiateRelativeWitnessTable` instead (size uses base-protocol
     count only) and return the `|1`-tagged pointer; classic callers must
     never see these — keep the two worlds separate by which interposed
     entry point was called.
6. Conditional args (only when `numCondReqs > 0`): for each requirement in
   order, resolve `Param` (int32 rel char* at req+4, symbolic mangled name)
   under substitutions from the effective type's generic arguments
   (generic args storage: nominal type metadata, offset from the type
   descriptor's `getGenericArgumentOffset()` — replicate by reading the
   descriptor's trailing generic header; or delegate the whole check+args
   build to RTLD_NEXT `swift_getTypeByMangledName` with subst callbacks
   implemented as SWIFT_CC(swift) thunks). Protocol-kind requirements push
   the witness table from recursive interposed `swift_conformsToProtocol`
   (only if the protocol needs a witness table — dispatch strategy bits in
   protocol Flags kind-specific word); SameType/BaseClass/Layout check as
   in 5.7 `_checkGenericRequirements` (`ProtocolConformance.cpp:1276-1369`);
   SameConformance is a no-op check. Push order/count must match 6.2:
   one pointer per `hasKeyArgument` requirement, packs expanded to
   heap packs via RTLD_NEXT/exported `swift_allocateWitnessTablePack`.
   SameShape (4) and InvertedProtocols (5): accept (return no error, push
   nothing for InvertedProtocols; SameShape compares pack shapes — if you
   cannot evaluate it, accept rather than fail: the Instantiator will
   fault loudly if the assumption was wrong, which is preferable to a
   silent NULL).

Resolution of `(wtable, assocTypeReq)` → associated type metadata:

1. `protoDesc`/`conformance`: slot 0 of a classic table is an absolute
   `Description*` → `desc = *(void**)wtable`; `proto = resolve(desc+0)`.
   For a relative table, `desc = relResolve(wtable+0)` (strip `|1` dynamic
   tag first via `lookThroughOptionalConditionalWitnessTable` logic:
   `tag = (uintptr_t)wtable & 1; base = wtable & ~1`).
2. `reqs = proto + 24 + 12 * *(uint32*)(proto+12)` (NumRequirementsInSignature
   at +12); `witnessIndex = (assocReq - (reqs - 8)) / 8` (i.e.
   `assocReq - reqBase`, `reqBase = reqs - 8`); `slotAddr = wtable + witnessIndex*8`
   (classic) or `((int32*)wtable)[witnessIndex]` (relative).
3. Classic: authenticate slot (key process-independent-code,
   disc = blend(slotAddr, assocReqFlags>>16, Flags = *(uint32*)assocReq)).
   Low bit clear → return `{slot, Complete=0}`.
   Relative: `v = slotAddr_int32 + int32slot`; require `v&1`; `mangled = v&~1`.
4. Mangled-name path: strip leading `0xFF` (protocol-context flag).
   Demangle via RTLD_NEXT `swift_getTypeByMangledName` (SWIFT_CC(swift);
   signature per `MetadataLookup` — verify symbol presence with dlsym;
   it is `_swift_getTypeByMangledName` in libswiftCore). Substitutions:
   protocol-context → depth0/index0 = `conformingType`, dependent witnesses
   via your associated-conformance resolver; otherwise substitutions from
   the conforming type that actually declared the conformance (find it by
   the §8.4 match against `desc`, then its generic arguments).
   **Do not delegate blindly to real `swift_getAssociatedTypeWitness` for
   the mangled path**: on demangle failure 5.7 calls `fatalError`
   (process abort), it does not return NULL. Only delegate after your own
   demangle attempt has succeeded (then the real call is a safe cache-fill),
   or if `swift_getTypeByMangledName` resolves to a 6.2-capable demangler
   in your compat dylib. Concrete associated types (the DependencyKey
   `Value` case) need no substitutions and work with NULL subst callbacks.
5. Cache the resulting metadata pointer in your own memo keyed by
   `(wtableBase, witnessIndex)`; optionally store back into the slot
   (signed as in step 3) only if the slot page is writable (probe with
   `mincore`/page checks like the existing compat code) — static patterns
   may be const. Never cache a failure.
6. Associated conformance: same slot logic; mangled 5-byte stub
   (`0x07`/`0x08` + int32) → resolve compact fn ptr relative to stub+1,
   sign fn-pointer key 0, call `fn(assocTypeMeta, conformingType, wtable)`
   (pass the original, possibly `|1`-tagged, table for relative tables);
   BaseProtocol slots are already-resolved unsigned table pointers.

Threading/identity notes: conformance lookup happens during early launch
and recursively (conditional checks call back into conformance lookup).
Keep the memo lock-free-ish (sharded/no lock during scan) or use a
recursive lock held only for cache mutation, and never hold it across
`Instantiator`/access-function calls.

---

## 9. On-device verification (distinguishes H1–H5)

For one failing `(type, protocol)` pair, log from the interposer before
falling back:

1. Scan found a descriptor? (If no image has `__swift5_proto` records for
   the protocol → registration/dyld-skip problem, H4.)
2. `Flags` u32 at desc+12: `numPacks` (bits 24–31), `numCondReqs`,
   `hasResilient`, `hasGeneric`, `hasGlobalActor` — H1 if `numPacks>0`;
   dump each conditional requirement's kind/flag bits — H2 if kind ∈ {4,5}
   or pack/value bits set.
3. Pattern check: `*(void**)pattern == desc` vs
   `pattern + *(int32*)pattern == desc` — H3 if the latter.
4. Type-descriptor identity: resolved `TypeRef` descriptor vs authenticated
   `typeMeta.Description` vs access-function result — mismatch/garbage
   under auth but equality after `ptrauth_strip` → H5.
5. Real-runtime result for the same pair, and whether the conformance is a
   superclass conformance — separates H4 (dyld definitive failure: real
   returns NULL but own scan finds a plain match) from H1/H2 (own scan
   finds it but real instantiation is broken).

---

## 10. Quick-reference: names that do not exist

Searched in both tags' `Metadata.h` (and `MetadataValues.h`/`GenericContext.h`
for the flags/requirement types): no `TargetProtocolConformanceDescriptorHeader`,
no `TargetConformanceDescriptorBase`, no `WitnessTableLazyEntry`, no
`ProtocolConformanceFlags`. The actual types are
`TargetProtocolConformanceDescriptor` (fixed 16B + trailing objects),
`ConformanceFlags` (uint32 at +12), and `TargetGenericWitnessTable`
(trailing lazy-instantiation control, §3). Likewise no
`swift_getWitnessTableSlow` in either tag; the `(type, protocol)` entry is
`swift_conformsToProtocol`, and the slow associated-type/conformance halves
are `swift_getAssociatedTypeWitnessSlow` /
`swift_getAssociatedConformanceWitnessSlow` (internal, SWIFT_CC(swift),
CompatibilityOverride-exported).
