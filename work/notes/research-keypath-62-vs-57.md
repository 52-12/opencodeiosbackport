# KeyPath ABI: Swift 6.2-RELEASE vs swift-5.7-RELEASE

Scope: iOS arm64 (Mach-O, ptrauth) unless noted. Line numbers are in the
tagged upstream files (`swift-6.2-RELEASE` / `swift-5.7-RELEASE` in
`swiftlang/swift`). Abbrev: **57** = 5.7, **62** = 6.2.

Sources fetched (raw.githubusercontent.com/swiftlang/swift/<tag>/…):

| File | 57 path | 62 path |
|---|---|---|
| Stdlib walker | `stdlib/public/core/KeyPath.swift` (3695 lines) | same (4463 lines) |
| ABI constants (C++) | `include/swift/ABI/KeyPath.h` (238 lines) | same (240 lines) |
| Shim constants | `stdlib/public/SwiftShims/KeyPath.h` (138 lines) | **`stdlib/public/SwiftShims/swift/shims/KeyPath.h`** (142 lines) — moved; ABI header include changed `../../../stdlib/public/SwiftShims/KeyPath.h` → `"swift/shims/KeyPath.h"` (`include/swift/ABI/KeyPath.h:25` in 62) |
| Runtime C++ | `stdlib/public/runtime/KeyPaths.cpp` (**plural**; there is no `KeyPath.cpp`) | same |
| PtrAuth helpers | `stdlib/public/core/PtrAuth.swift` | same |
| Assert helpers | `stdlib/public/core/Assert.swift` | same |
| Compiler pattern emission | `lib/IRGen/GenKeyPath.cpp` | same |

Headline: the *instantiated-object* layout is almost unchanged. Exactly two
ABI additions exist — buffer-header **bit 29** and computed-ID resolution
**value 3** — plus one layout addition (trailing `maxSize` word) and a
rewrite of the read walker that changes no on-disk component encoding.
The 6.2 compiler only emits resolution 3 for Wasm, so on Mach-O arm64 bit
29 and resolution 3 are, by themselves, very unlikely to be what a stock
5.7 walker traps on. Details and ranked trap hypotheses in §5.

---

## 1. Buffer/component header constants (shim + ABI)

### 1.1 Buffer header (`KeyPathBufferHeader`, 32-bit word at tail-elems base)

| Constant | 57 | 62 |
|---|---|---|
| `_SwiftKeyPathBufferHeader_SizeMask` | `0x00FFFFFF` (shim 57:29-30) | same (62:29-30) |
| `_SwiftKeyPathBufferHeader_TrivialFlag` | `0x80000000` (bit 31) (57:31-32) | same |
| `_SwiftKeyPathBufferHeader_HasReferencePrefixFlag` | `0x40000000` (bit 30) (57:33-34) | same |
| `_SwiftKeyPathBufferHeader_IsSingleComponentFlag` | — (bit 29 did not exist) | **`0x20000000` (bit 29)** (62:35-36) |
| `_SwiftKeyPathBufferHeader_ReservedMask` | `0x3F000000` (bits 24-29) (57:35-36) | **`0x1F000000`** (bits 24-28) (62:37-38) |

**Bit 29 = `isSingleComponent`** — not "object-only" in any access-control
sense; the name is literal. It is set **only on instantiated objects** (never
in compiler-emitted patterns, see below) when the key path has exactly one
component:

- Swift stdlib instantiation sets it from the instantiate walker:
  `isSingleComponent: walker.isPureStruct.count == 1`
  (62 `KeyPath.swift:4173-4178`). `isPureStruct` gets one entry per visited
  component — `true` only for `.struct` stored components, `false` for
  computed (`62:3821`), optional (`3961,3967,3973`) and non-struct stored —
  so the flag means "exactly one component", regardless of kind. A
  single-component *computed* key path therefore also carries bit 29.
- Appended key paths explicitly pass `isSingleComponent: false`
  ("We've already checked if either is an identity, so both have at least
  1 component", 62 `KeyPath.swift:2695-2703`).
- `_createOffsetBasedKeyPath` (reflection helper, `@available(SwiftStdlib 5.9)`)
  sets it `true` (62:4227-4232); `_rerootKeyPath` copies it through
  (62:4264-4269, 4304-4309).
- Consumer: 62 `KeyPath._projectReadOnly` fast path
  `if _fastPath(buffer.isSingleComponent)` (62:354-367) skips existential
  opening and calls the sole component's getter directly root→value.
- The C++ `KeyPathBufferHeader` class has **no** single-component accessor
  in either version — constructor `(size, trivialOrInstantiableInPlace,
  hasReferencePrefix)` only (57 `ABI/KeyPath.h:41-48` ≡ 62:41-48). Patterns
  are built with that ctor (`lib/IRGen/GenKeyPath.cpp` 62:1208-1209 ≡ 57:1309-1310),
  so **pattern buffer headers always have bit 29 = 0 in both compilers**.

Swift-side mirrors: 57 `KeyPathBuffer.Header` has only
`size/trivial/hasReferencePrefix` (57 `KeyPath.swift:1793-1841`); 62 adds
`isSingleComponentFlag`/`isSingleComponent` (62:2106-2136) and threads the
field through `KeyPathBuffer` (62:2004-2028). `validateReservedBits()`
(57:1837-1840 ≡ 62:2144-2147) is unchanged in logic:
`_precondition(_value & reservedMask == 0, …)` — the only effect of the mask
change is that bit 29 stops counting as "reserved" in 62.

### 1.2 Component header (32-bit, discriminator in bits 24-30, payload in bits 0-23)

All values identical in both shims except the one resolution value in §1.3:

| Constant | Value (both) |
|---|---|
| `_SwiftKeyPathComponentHeader_PayloadMask` | `0x00FFFFFF` |
| `_SwiftKeyPathComponentHeader_DiscriminatorMask` / `Shift` | `0x7F000000` / `24` |
| Tags: External / Struct / Computed / Class / Optional | `0` / `1` / `2` / `3` / `4` |
| `_SwiftKeyPathComponentHeader_TrivialPropertyDescriptorMarker` | `0` |
| Stored offset payload mask | `0x007FFFFF` |
| Max inline offset / UnresolvedIndirect / UnresolvedFieldOffset / OutOfLine | `0x007FFFFC` / `0x007FFFFD` / `0x007FFFFE` / `0x007FFFFF` |
| StoredMutableFlag | `0x00800000` |
| Optional payloads Chain / Wrap / Force | `0` / `1` / `2` |
| EndOfReferencePrefixFlag | `0x80000000` (bit 31) |
| ComputedMutatingFlag | `0x00800000` |
| ComputedSettableFlag | `0x00400000` |
| ComputedIDByStoredPropertyFlag | `0x00200000` |
| ComputedIDByVTableOffsetFlag | `0x00100000` |
| ComputedHasArgumentsFlag | `0x00080000` |
| ComputedInstantiatedFromExternalWithArgumentsFlag (internal, not ABI) | `0x00000010` |
| ComputedIDResolutionMask | `0x0000000F` (low nibble of payload) |

Shim line refs (62): payload/discriminator/tags 40-63; stored offsets
65-82; optional 84-89; computed flags 93-106. 57 shim is line-identical
for these (57:40-103).

Kind decoding is unchanged: Swift `Header.kind` switches on
`(discriminator, payload)` (57 `KeyPath.swift:952-971` ≡ 62:1194-1213);
`discriminator = (_value & 0x7F000000) >> 24`, `payload = _value & 0x00FFFFFF`.
`pointerAlignmentSkew = MemoryLayout<Int>.size - MemoryLayout<Int32>.size = 4`
on 64-bit (57:1132-1134 ≡ 62:1379-1381) — computed components are
`header(4) + skew(4) + id(8) + getter(8) [+ setter(8)] [+ args…]`.

### 1.3 Computed-ID resolution — the one new enum value

| Resolution | Low-nibble value | 57 | 62 |
|---|---|---|---|
| Resolved | `0x0` | yes | yes |
| FunctionCall | `0x1` | yes | yes |
| IndirectPointer | `0x2` | yes | yes |
| **ResolvedAbsolute** | **`0x3`** | **—** | **new** |

- Shim: `_SwiftKeyPathComponentHeader_ComputedIDResolvedAbsolute = 0x00000003U`
  added at 62 shim:108-109 (between Resolved `0x0` and IndirectPointer `0x2`).
- C++ ABI: `enum ComputedPropertyIDResolution { Resolved, ResolvedAbsolute,
  IndirectPointer, FunctionCall }` (62 `ABI/KeyPath.h:193-198`) and the
  `forComputedProperty` bit-packing gains the `resolution == ResolvedAbsolute`
  branch (62:216). This is the *only* semantic ABI diff.
- Swift: `KeyPathComputedIDResolution.resolvedAbsolute` (62:1116);
  `Header.computedIDResolution` switch gains
  `case Header.computedIDResolvedAbsolute: return .resolvedAbsolute`
  (62:1362-1375). In 57 the switch has only 0/1/2 and `default:
  _internalInvariantFailure("invalid key path resolution")` (57:1117-1128).
- **Pattern-side only.** Resolution is consumed during instantiation
  (`_walkKeyPathPattern` passes `header.computedIDResolution` to
  `visitComputedComponent`, 57:2881-2889 ≡ 62:3283-3291) and the
  instantiated header is written by `Header(computedWithIDKind:mutating:
  settable:hasArguments:instantiatedFromExternalWithArguments:)` which
  never sets resolution bits — payload low nibble is always 0 (Resolved)
  in instantiated objects, byte-identical code in 57:1240-1262 and
  62:1487-1509. So a 6.2-*instantiated* object is readable by a 5.7 reader
  w.r.t. resolution; resolution 3 can only bite a 5.7 *pattern* walker.
- When does the 62 compiler emit it? `lib/IRGen/GenKeyPath.cpp:850-856`:
  only for `ComputedPropertyId::Function` kind, only when the reference is
  **not** indirect, and only when
  `IGM.getOptions().CompactAbsoluteFunctionPointer` is set — which is set
  iff `Triple.isOSBinFormatWasm()` (`lib/Frontend/CompilerInvocation.cpp`
  62:3645). Emission stores the absolute value inline instead of a relative
  offset (GenKeyPath 62:990-996). **On Mach-O (iOS) this never fires**;
  indirect function IDs (the common case) still get IndirectPointer (2),
  direct ones get Resolved (0) with a relative reference. The 62 stdlib
  instantiate walker handles it as `UInt(UInt32(bitPattern: idValue))`
  zero-extended, no base added (62 `KeyPath.swift:3847-3850`), and its
  FunctionCall branch switches from `_resolveRelativeAddress` (57:3385)
  to `_resolveCompactFunctionPointer` (62:3863) — identical on arm64
  (compact-absolute is Wasm/32-bit only, `SWIFT_COMPACT_ABSOLUTE_FUNCTION_POINTER`).

## 2. `RawKeyPathComponent._projectReadOnly` (instantiated-object walker)

### 2.1 Signature and plumbing changed; per-component semantics did not

- 57: `func _projectReadOnly<CurValue, NewValue, LeafValue>(_ base: CurValue,
  to: NewValue.Type, endingWith: LeafValue.Type) -> ProjectionResult<NewValue, LeafValue>`
  (57:1559-1563), returning `.continue(value)` / `.break(leaf)`.
- 62: `func _projectReadOnly<CurValue, NewValue, LeafValue>(_ base: CurValue,
  to: NewValue.Type, endingWith: LeafValue.Type, _ isBreak: inout Bool,
  pointer: UnsafeMutablePointer<NewValue>)` (62:1789-1795) — writes in place,
  break reported via out-param. Driven by a rewritten
  `KeyPath._projectReadOnly` (62:335-440) that replaces 57's `Any`-boxing
  loop (57:240-279) with a stack temp buffer sized from a new trailing
  `maxSize` word (`KeyPathBuffer.maxSize`, 62:2034-2041; read at 62:369-377),
  plus two fast paths (pure-struct offset storage, §5.3; single-component
  bit 29, §1.1). `_getAtKeyPath` itself is unchanged in shape:
  `@_silgen_name("swift_getAtKeyPath") … return keyPath._projectReadOnly(from: root)`
  (57:1917-1924 ≡ 62:2226-2234), as are `swift_getAtPartialKeyPath` /
  `swift_getAtAnyKeyPath` (existential opening on `_rootAndValueType`).

### 2.2 Computed getter call — identical

Both versions, for `.get` / `.mutatingGetSet` / `.nonmutatingGetSet`:

```swift
accessors.getter()(base,
                   argument?.data.baseAddress ?? accessors._value,
                   argument?.data.count ?? 0)
```

(57:1592-1597; 62:1825-1836, result then `pointer.initialize(to:)`).
Thin convention getter typealias is unchanged (§3). Argument pointer falls
back to `accessors._value` (the getter slot address itself) and size 0 when
the component has no arguments — same in `_projectMutableAddress` writeback
paths (57:1659-1667/1681-1689 ≡ 62:1929-1937/1951-1959).

ID resolution handling *in the object walker*: none in either version.
`RawKeyPathComponent.value` (57:1380-1427 ≡ 62:1627-1674) reads
`_computedID` (raw `Int` at `body + skew`, 57:1319-1326 ≡ 62:1566-1573) and
`_computedAccessors` (57:1328-1336 ≡ 62:1575-1583) without consulting
`computedIDResolution` at all. Resolution exists only in the pattern walker
and instantiate/size visitors (§1.3).

### 2.3 Stored/class and optional handling

- `.struct(offset)`: 57 takes `withUnsafeBytes(of: &base)` copy
  (57:1565-1572); 62 uses `_withUnprotectedUnsafeBytes` and
  `pointer.initialize(to: pointee)` (62:1797-1804). Same addressing
  (`base + offset`, `assumingMemoryBound(to: NewValue.self)`).
- `.class(offset)`: unchanged logic (57:1574-1590 ≡ 62:1806-1823):
  `_internalInvariant(CurValue.self is AnyObject.Type, "base is not a class")`,
  bridge-to-raw-pointer, `Builtin.performInstantaneousReadAccess`.
- `.optionalChain`: 57 casts to `Optional<NewValue>`, on `.some` returns the
  payload, on `.none` returns `.break((Optional<()>.none as Any) as! LeafValue)`
  (57:1599-1610). 62 reads the tag directly — `UInt32(Builtin.getEnumTag(base))`,
  some=0/none=1 — reinitializes the payload on `tag == 0`, else sets
  `isBreak = true` and `Builtin.injectEnumTag(&leaf, tag)` (62:1838-1864).
  Layout assumption (payload at offset 0) is the same.
- `.optionalForce`: 57 force-casts `Optional<NewValue>` (traps on nil via
  stdlib force-unwrap, 57:1612-1615); 62 checks tag `== 0` and otherwise
  `_preconditionFailure("unwrapped nil optional")` (62:1866-1880).
- `.optionalWrap`: 57 `unsafeBitCast(base as Optional<CurValue>, to: NewValue.self)`
  (57:1617-1621); 62 `Builtin.reinterpretCast` + inject tag 0 (62:1882-1891).
- Invariants retained verbatim (messages included):
  `"should be unwrapping optional value"` (×3), `"leaf result should be
  optional"`, `"should be wrapping optional value"`, `"base is not a class"`,
  and in `_projectMutableAddress` `"class component should not appear in the
  middle of mutation"` / `"nonmutating component should not appear in the
  middle of mutation"` / `"not a mutable key path component"`
  (57:1638-1707 ≡ 62:1908-1977).

## 3. `ComputedAccessorsPtr` and ptrauth discriminators

**No change.** Discriminator constants (shim, both versions; 57:122-131 ≡ 62:126-135):

| Use | Constant | Value |
|---|---|---|
| Getter | `_SwiftKeyPath_ptrauth_Getter` | `0x6f72` ('or') |
| Nonmutating setter | `_SwiftKeyPath_ptrauth_NonmutatingSetter` | `0x6f70` ('op') |
| Mutating setter | `_SwiftKeyPath_ptrauth_MutatingSetter` | `0x7469` ('ti') |
| Argument destroy/copy/equals/hash/layout/init | `_SwiftKeyPath_ptrauth_Argument*` | `0x7072` / `0x6f66` / `0x756e` / `0x6374` / `0x6373` / `0x6275` |
| Metadata accessor | `_SwiftKeyPath_ptrauth_MetadataAccessor` | `0x7474` |

Swift side is byte-equivalent (modulo 62's `unsafe` annotations):
`getterPtrAuthKey`/`nonmutatingSetterPtrAuthKey`/`mutatingSetterPtrAuthKey`
return `UInt64(_SwiftKeyPath_ptrauth_…)` (57:468-479 ≡ 62:695-706);
typealiases unchanged (57:481-486 ≡ 62:708-713):

```swift
Getter           = @convention(thin) (CurValue, UnsafeRawPointer, Int) -> NewValue
NonmutatingSetter= @convention(thin) (NewValue, CurValue, UnsafeRawPointer, Int) -> ()
MutatingSetter   = @convention(thin) (NewValue, inout CurValue, UnsafeRawPointer, Int) -> ()
```

Slot layout unchanged: `getterPtr = _value`, `setterPtr = _value +
MemoryLayout<Int>.size` (57:488-501 ≡ 62:715-728), with `INTERNAL_CHECKS`
guards `"not a computed property"` / `"not a settable property"` /
`"not a nonmutating settable property"` / `"not a mutating settable property"`.
`_computedAccessors` base = `body.baseAddress + pointerAlignmentSkew(4) +
MemoryLayout<Int>.size` (skips the ID slot) in both (57:1332-1335 ≡ 62:1579-1582).
Instantiation signing (`pushAddressDiscriminatedFunctionPointer`, getter then
setter with mutating/nonmutating discriminator chosen by `mutating` flag) is
identical (57:3274-3286, 3424-3430 ≡ 62:3706-3718, 3884-3890), as is clone-time
re-signing via `_copyAddressDiscriminatedFunctionPointer` (57:1479-1492 ≡
62:1726-1739) and the `KeyPathGenericWitnessTable` ptrauth keys
(`SpecialPointerAuthDiscriminators::KeyPathCopy/Equals/Hash` in
`KeyPaths.cpp:44-49`, both versions).

## 4. Getter authentication (`_loadAddressDiscriminatedFunctionPointer`)

Defined in `stdlib/public/core/PtrAuth.swift` (in `extension UnsafeRawPointer`,
57:175-222 ≡ 62:178-227). Algorithm **identical** in both versions:

```
src          = self + fromByteOffset
srcDisc      = _PtrAuth.blend(pointer: src, discriminator: disc)   // disc = §3 constant
ptr          = src.load(as: UnsafeRawPointer.self)
resigned     = _PtrAuth.authenticateAndResign(ptr,
                   oldKey: .processIndependentCode, oldDiscriminator: srcDisc,
                   newKey: .processIndependentCode,
                   newDiscriminator: _PtrAuth.discriminator(for: T.self))
```

with `_PtrAuth.Key.processIndependentCode = .ASIA = Key(0)` (57:37 ≡ 62:37;
full key enum ASIA=0/ASIB=1/ASDA=2/ASDB=3 at 57:26-33 ≡ 62:26-33), and on
arm64e `blend`/`sign`/`authenticateAndResign` lower to
`Builtin.int_ptrauth_blend[_Int64]` / `int_ptrauth_sign` / `int_ptrauth_resign`
(57:90-125 ≡ 62:90-128; 62 only drops the `_Int64` suffix and adds
`@_semantics("no.preserve.debugger")`). The store side
`_storeFunctionPointerWithAddressDiscrimination` signs with
`blend(destAddr, disc)` under ASIA (57:250-260 ≡ 62:255-265); copy resigns
src→dst blend (57:227-247 ≡ 62:232-252). On non-ptrauth targets everything
is identity in both (57:139-170 ≡ 62:143-173).

So for a getter at slot address `S` inside a key-path object, authentication
is `autda`-with-context where the context is
`blend(S, 0x6f72)`, key ASIA — in **both** runtimes, and the signed value in
the object was produced at instantiation with exactly that context. There is
no version-dependent modifier/key change. Consequences for a hand walker:

- The slot address used for `blend` must be the getter slot's address **in
  the live object** (`tailElems + 8 (buffer-header word) + 4 (skew) + 8 (ID)
  [+ 8·(index of preceding components) + types…]` — in practice:
  `accessors._value`, i.e. component body + 4 + 8). Authenticating with any
  other address (e.g. a copied buffer's address) fails.
- Objects must not be byte-copied/memcpy'd to a new allocation without
  re-signing each accessor slot (that's what `clone` does). A copied object
  authenticates to garbage and the subsequent authenticated branch faults —
  in the *caller* (the walker), which matches a "brk at libswiftCore" report
  if the branch lives there.

C++ outer walker (`stdlib/public/runtime/KeyPaths.cpp`, 195 lines in 62):
`swift_getAtKeyPath` is only *declared* there (57:76 ≡ 62:76); the
implementation is the Swift `@_silgen_name("swift_getAtKeyPath")` above.
`swift_readAtKeyPath` (57:124-137 ≡ 62:124-137) derives the value type from
the object's isa metadata — `HeapObject->metadata` → `getGenericArgs()[1]` —
allocates a yield-once buffer and calls `swift_getAtKeyPath`. This is
unchanged (62 only appends `YieldOnceCoroutine` static_asserts at 176-195).
There is no `autda` and no skew handling in the C++ layer; skew is a
Swift-side constant (§1.2). `_rootAndValueType` (used by
`swift_getAtAnyKeyPath`) is `(Root.self, Value.self)` via generic metadata
in both (57 `KeyPath.swift:205-210` ≡ 62:299-304).

## 5. Why might the 5.7 walker trap on a 6.2 key path?

First, what "trap" means in a *release* libswiftCore: `_internalInvariant`
and friends are **no-ops unless `INTERNAL_CHECKS_ENABLED`**
(`stdlib/public/core/Assert.swift` 57:291-308 ≡ 62:407-424). The shipped
iOS runtime is built without internal checks, so a failing
`_internalInvariant(cond)` does nothing and execution continues (often into
UB). The only unconditional traps are:

- `_internalInvariantFailure(msg)` → `_internalInvariant(false)` (noop) →
  `_conditionallyUnreachable()` (57:362-368 ≡ 62:485-491) — an unconditional
  `brk`/ud2. This is the classic "brk at libswiftCore".
- `_precondition(...)` (57:335-358 ≡ 62:453-482) → `Builtin.condfail_message`
  in release configs — traps iff condition is false (and, for
  `validateReservedBits`, no linked-on-or-after gate: plain
  `_precondition(_value & reservedMask == 0)`).
- Force unwraps / `_preconditionFailure` (optional-force nil, §2.3).

### 5.1 Ranked candidates for a 6.2-compiled app on the 5.7 runtime

1. **Pattern-side resolution 3 (`ResolvedAbsolute`)** — would trap 5.7 at
   *instantiation* time: `_walkKeyPathPattern` evaluates
   `header.computedIDResolution` (57:2883), the 5.7 switch hits `default`
   → `_internalInvariantFailure("invalid key path resolution")` (57:1126)
   → unconditional brk, before any getter runs — consistent with "traps
   even for a simple computed property". **But** per §1.3 the 62 compiler
   emits value 3 only for Wasm (`CompactAbsoluteFunctionPointer`), so this
   should not occur in Mach-O iOS binaries. Verifiable in one instruction:
   dump the pattern's computed component header and check `payload & 0xF`.
   If it is 3 in your binary, this is your bug and the fix is to handle
   resolution 3 pattern-side (zero-extend `idValue`, don't relative-add).
   If it is 0/1/2, rule this out.

2. **Pattern-side reserved-bits check vs bit 29** — 5.7
   `validateReservedBits()` (mask `0x3F000000`) is called on the *pattern*
   buffer header during instantiation (57:2454-2456). If a 6.2 pattern ever
   carried bit 29, 5.7 would `condfail`-trap here. But 6.2 patterns never
   carry it (§1.1: C++ ctor used by GenKeyPath has no such parameter).
   Conversely, bit 29 on an *instantiated* object is invisible to the 5.7
   reader: `KeyPathBuffer.init(base:)` reads only `size`/`trivial`/
   `hasReferencePrefix` (57:1738-1745) and nothing on the read/destroy path
   calls `validateReservedBits`. **Bit 29 alone does not explain a stock
   5.7 read-time trap.**

3. **Getter-slot authentication failure (address discrimination)** — the
   most likely read-time failure if the object was copied, relocated, or
   if a hand walker authenticates with a context derived from anything
   other than the live slot address (§4). Failure mode: `autda` yields a
   tagged/garbage pointer; the subsequent authenticated call branches to a
   non-canonical target and faults at the call site in libswiftCore.
   Indistinguishable from a walker trap without checking the return
   address / authenticated pointer value.

4. **External-component handling (pattern-side)** — 62's pattern walker
   gained a null-descriptor guard: `if descriptor != UnsafeRawPointer(bitPattern: 0)`
   else skip to local candidate (62:3309-3322). 57 loads the descriptor
   header unconditionally (57:2904-2907). A 6.2 pattern with a null external
   descriptor would fault (bad access, not brk) in 57 instantiation. Only
   relevant to external (cross-module) properties.

5. Things that are *not* traps on this path (checked, unchanged):
   component tags/flags (§1.2), getter/setter discriminators and thin
   signatures (§3), `pointerAlignmentSkew` (4), component body layout,
   `Header.kind` decoding, the `(settable, mutating) == (false, true)` →
   `"impossible"` failure (57:1421-1422) can only fire on a malformed
   header since 62's compiler never emits mutating-without-settable, and
   `.external` in an instantiated object (`"should have been instantiated
   away"`, 57:1424-1425) cannot occur in objects produced by either
   runtime's instantiation (external is always resolved to stored/computed
   local candidates).

### 5.2 Layout addition that a hand walker must not assume (backwards)

62-instantiated objects carry a **trailing `maxSize` word**: the instantiate
visitor's `finish()` pushes `maxSize` (max intermediate type size,
62:3993-3996) after the last component, and the buffer header's `size`
*excludes* it (`sizeBeforeMaxSize - MemoryLayout<Int>.size`, 62:4173-4178;
size visitor tracks `sizeWithMaxSize`, 62:4117-4121). Appended key paths do
the same (size accounting at 62:2623-2635; `rootMaxSize`/`leafMaxSize` read
via `buffer.maxSize` at 62:2705, 2734). 57 objects have
**no** trailing word (57 `finish()` at 57:3526-3531 only asserts the buffer is
full) and 57 readers never look past `header.size` bytes. Practical upshot
for a walker running on iOS 16.1: objects there are instantiated by the
**5.7 runtime**, so neither bit 29 (§1.1, 57 Header doesn't know it) nor a
trailing `maxSize` exists unless your own code created the object — a
walker ported from 62 must not read `buffer.maxSize` (62:2034-2041) or
trust `isSingleComponent` on device-created objects; conversely a 62
reader tolerates 57 objects re bit 29 (reads 0) but would read a garbage
`maxSize` past the end on the multi-component path.

### 5.3 The other 62-only object field: `_kvcKeyPathStringPtr` reuse

62 repurposes `AnyKeyPath._kvcKeyPathStringPtr` to cache a pure-struct
offset (`assignOffsetToStorage`: bitPattern `-offset-1` on 64-bit;
`getOffsetFromStorage` decodes it, 62:72-118), written at instantiation when
*all* components are struct-stored (`_instantiateKeyPathBuffer` returns the
offset, 62:4190-4201; `_create` nils the field, 62:158). 57 always treats
the field as an optional C-string pointer. This does not affect
`swift_getAtKeyPath` in 57 (never read there), but any 57 code path that
reads `_kvcKeyPathString` on a 62-created pure-struct key path would
dereference a small negative integer as a `char*`. Computed key paths
always append `isPureStruct = false` (62:3821) so the field stays nil —
not a candidate for the computed-property trap.

## 6. Bottom line for the reimplemented walker

- Component/buffer encoding to parse: **unchanged** (§1.2 table), getter
  thin signature `(base, argPtr, argSize) -> value` with argPtr =
  `accessors._value` fallback (§2.2), setter slots at `+8` (§3).
- Authenticate getter/setter slots with context `blend(slotAddr, disc)`
  (`0x6f72`/`0x6f70`/`0x7469`), key ASIA(0), at the **live** slot address;
  never memcpy key-path objects without re-signing (§4).
- Ignore bit 29 of the buffer header; do not read a trailing `maxSize`;
  do not consult `_kvcKeyPathStringPtr` as a string.
- If the trap reproduces at *creation* time (first use of the literal),
  check the pattern's computed-component low nibble for `3` and the
  pattern buffer header for bit 29 — those are the only two 62-ABI values
  a 5.7 pattern walker cannot ingest (§5.1.1-2). On Mach-O arm64 neither
  should be present, which points the investigation at slot-address
  authentication (5.1.3) rather than at header decoding.
