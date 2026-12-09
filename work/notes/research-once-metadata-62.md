# Research: `swift_once`/`dispatch_once` abandonment + Swift 6.2↔5.7 metadata instantiation

Date: 2026-12-08. Method: fetched upstream sources at `release/5.7` and
`release/6.2` of `swiftlang/swift` and of `swift-corelibs-libdispatch`,
plus Apple OSS libdispatch drops, and diffed the relevant declarations
against each other (full-file diffs for `Metadata.h`, `MetadataValues.h`,
`ValueWitness.def`, `Metadata.cpp` entry points; declaration-level
extraction for the pattern/descriptor structs). Local on-device layout
evidence already in `work/notes/metadata-layout.md` and
`work/notes/swift-abi-diffs.md` is cited where it confirms the upstream
reading. No code files modified.

## TL;DR

**Area A (`swift_once`)**
- On Darwin there is **no version difference that matters**: in both 5.7
  and 6.2, `swift_once` is `dispatch_once_f` on a word-sized token, and
  the compiler emits an inline `token == -1` done-check. The app's
  lazy-global tokens are ordinary `dispatch_once` tokens whose storage
  lives in the app binary; the *implementation* executed is the system
  5.7 `libswiftCore` → system libdispatch.
- Token states (Apple arm64, quiescent-counter variant):
  `0` = unlocked; `mach_port & ~3` (zero-extended, bit0 = waiters) =
  locked-by-owner; `(counter<<2)|2` = quiescing/generation;
  `~0` (`-1`) = done. Re-entry by the owner thread hits
  `_dispatch_lock_is_locked_by(old, self)` in `_dispatch_once_wait` →
  `DISPATCH_CLIENT_CRASH("trying to lock recursively")` → `brk`.
- **There is no supported reset/unlock API.** The only practical remedy
  from a compat dylib that knows the token pointer is: before
  `siglongjmp`-abandoning the frame, CAS the token owner→`0` and
  `__ulock_wake(UL_UNFAIR_LOCK|ULF_WAKE_ALL|ULF_NO_ERRNO, token, 0)`.
  Resetting to `~0` (pretend-done) is the wrong default (see §A.5).

**Area B (metadata)**
- **Canonical-relative layout is identical 5.7↔6.2.** Kind@+0,
  Description@+8, generic args, field-offset vectors, VWT@canonical−8,
  destroy@canonical−16 (class) — all unchanged. This is deliberate:
  the one structural change, a `layoutString` header word, is
  **front-inserted** before the old header, so nothing at or after the
  canonical address point moved.
- Pattern structs (`TargetGenericMetadataPattern`,
  `TargetGenericClassMetadataPattern`, `TargetGenericValueMetadataPattern`,
  `TargetGenericMetadataPartialPattern`) are declaration-identical.
  Descriptor fixed fields are identical (struct FOVOffset @desc+24,
  class FOVOffset @desc+40). VWT field order/offsets identical
  (96 bytes; size@+0x40, flags@+0x50). `swift_initClassMetadata2` /
  `swift_initStructMetadata` signatures and layout-flag enums identical.
- The real 6.2-only hazards are: (1) the extra layoutString word —
  5.7-built allocations are 8 bytes smaller and their `canonical−16`
  (value) / `canonical−24` (class) word is outside/unwritten, so any
  6.2-compiled `getLayoutString()`/CVW read faults; the
  `…WithLayoutString` entry points don't exist in 5.7 libswiftCore at
  all; (2) `GenericContextDescriptorHeader` word 4 was repurposed
  `NumExtraArguments` → `Flags` (bits 0/1/2 = packs / conditional
  inverted protocols / values), so a 5.7 reader computes
  `NumKeyArguments + flags` as the argument-layout size whenever a
  6.2 descriptor sets those bits.

---

## Area A — `swift_once` / `dispatch_once`

### A.1 What `swift_once` is in 5.7 vs 6.2 (Darwin)

5.7, `stdlib/public/runtime/Once.cpp` (`release/5.7`), Darwin branch is
literally:

```cpp
typedef long swift_once_t;               // include/swift/Runtime/Once.h:28-29
static_assert(std::is_same<swift_once_t, dispatch_once_t>::value, ...);
void swift::swift_once(swift_once_t *predicate, void (*fn)(void*), void *context) {
  ...
#elif defined(__APPLE__)
  dispatch_once_f(predicate, context, fn);
```

6.2, same file: the body became `swift::once(*predicate, fn, context)`,
which resolves through the new Threading library
(`include/swift/Threading/Once.h` → `threading_impl::once_impl`) to, on
Darwin (`include/swift/Threading/Impl/Darwin.h`, "Once" section):

```cpp
using once_t = ::dispatch_once_t;
inline void once_impl(once_t &predicate, void (*fn)(void *), void *context) {
  dispatch_once_f(&predicate, context, fn);
}
```

with the same `static_assert(std::is_same<swift_once_t, dispatch_once_t>)`
retained in `Once.cpp`. **So 6.2-on-Darwin is dispatch_once, not a new
pthread-mutex/futex scheme.** The own-implementation paths are
non-Darwin only:

| Platform (6.2) | Token type | Done | Mechanism |
|---|---|---|---|
| Darwin (`SWIFT_THREADING_DARWIN`) | `dispatch_once_t` (`intptr_t`) | `~0`/`-1` | `dispatch_once_f` |
| Pthreads/Linux (`Impl/Pthreads.h` + `lib/Threading/Pthreads.cpp:once_slow`) | `std::atomic<std::intptr_t>` | `< 0` (store `-1`) | CAS `0→1`, run fn, store `-1` release, broadcast on one global `pthread_mutex`+`pthread_cond` |
| Embedded (`stdlib/public/core/EmbeddedRuntime.swift`, `@_cdecl("swift_once")`) | word | `-1` | CAS `0→1`, run fn, store `-1` release, losers spin |

The embedded variant is only used for `-experimental-embedded` targets;
a normal iOS app binary does not contain it. There is no
`___swift_once` helper in normal Darwin codegen (see §A.2).

Sources:
- https://raw.githubusercontent.com/swiftlang/swift/release/5.7/stdlib/public/runtime/Once.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/5.7/include/swift/Runtime/Once.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/stdlib/public/runtime/Once.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/Threading/Impl/Darwin.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/lib/Threading/Pthreads.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/stdlib/public/core/EmbeddedRuntime.swift

### A.2 The compiler-emitted fast path (why app tokens are dispatch tokens)

SIL `builtin "once"` lowers in IRGen (`lib/IRGen/GenBuiltin.cpp`,
identical logic/lines in 5.7 and 6.2, `BuiltinValueKind::Once/OnceWithContext`
at line 1019): if `SwiftTargetInfo::OnceDonePredicateValue` is known, it
emits `load token; icmp eq -1; br done / not_done`, calls `swift_once`
only on the not-done path, then `llvm.assume(token == -1)`. The value is
set identically in both compilers (`lib/IRGen/SwiftTargetInfo.cpp`):

```cpp
// On Apple platforms, we implement "once" using dispatch_once,
// which exposes a barrier-free inline path with -1 as the "done" value.
if (triple.isOSDarwin())
  target.OnceDonePredicateValue = -1L;
```

(5.7: lines 211–212; 6.2: lines 218–219.) Consequences for this project:

- A 6.2-compiled lazy-global token in the app is a zero-initialized
  word (`intptr_t`/`long`) in app storage; the app itself only ever
  *reads* it (== −1?) inline. All writes are done by the callee:
  system 5.7 `swift_once` → `dispatch_once_f`.
- Interposing the `swift_once` symbol gets you every non-fast-path
  entry, which is exactly the set of active (not-done) tokens — but
  note a token only becomes interposer-visible while its init is
  running, which is precisely when you need to track it (§A.5).

Sources:
- https://raw.githubusercontent.com/swiftlang/swift/release/5.7/lib/IRGen/SwiftTargetInfo.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/lib/IRGen/SwiftTargetInfo.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/lib/IRGen/GenBuiltin.cpp

### A.3 libdispatch token encoding (the `ulock` you abandon)

Sources are `src/once.c`, `src/shims/lock.h`, `src/shims/lock.c` of
libdispatch. The iOS 16.1 exact point release is not tag-verifiable
from Apple's OSS drops, but `apple-oss-distributions/libdispatch`
`libdispatch-1324.41.2` (macOS 13.0-era) and `libdispatch-1325.100.36`
have **byte-identical** `once.c` and differ from
`swift-corelibs-libdispatch@release/5.7` only in unrelated lines
(semaphore dispose signature, Windows timeout) — the once/lock
constants below are the same in both. Verify on-device disasm if you
want belt-and-braces.

`dispatch_once_t` is `intptr_t`. Internally it is a
`dispatch_once_gate_t`: a union of `uintptr_t dgo_once` and
`struct dispatch_gate_s { dispatch_lock dgl_lock; }` — **the once word
and the gate's 32-bit lock word are the same address** (low 32 bits).

Owner encoding (`TARGET_OS_MAC` branch of `lock.h`):

```c
typedef mach_port_t dispatch_tid;          // pthread_mach_thread_np(pthread_self())
typedef uint32_t    dispatch_lock;
#define DLOCK_OWNER_MASK         0xfffffffc
#define DLOCK_WAITERS_BIT        0x00000001
#define DLOCK_FAILED_TRYLOCK_BIT 0x00000002
#define DLOCK_ONCE_UNLOCKED      ((uintptr_t)0)
#define DLOCK_ONCE_DONE          (~(uintptr_t)0)
_dispatch_lock_value_for_self() = _dispatch_tid_self() & DLOCK_OWNER_MASK
_dispatch_lock_is_locked_by(v, tid) = (((v ^ tid) & DLOCK_OWNER_MASK) == 0)
```

State machine of the 64-bit token word:

| Value | Meaning | Written by |
|---|---|---|
| `0` | unlocked / never run | initial state |
| `owner & ~3` (zero-extended; high 32 bits 0) | init in progress on that thread (callout running) | `_dispatch_once_gate_tryenter`: CAS `0 → value_for_self` (relaxed) |
| `owner \| 1` | same, plus a waiter has arrived | `_dispatch_once_wait` RMW loop sets bit0 |
| `((quiescent_counter << 2) \| 2)` — i.e. `(token & 3) == 2` | **GEN**: callout finished, quiescing (Apple arm64 only: `DISPATCH_ONCE_USE_QUIESCENT_COUNTER = 1` for `__APPLE__` non-x86) | `_dispatch_once_mark_quiescing`: xchg on broadcast |
| `~(uintptr_t)0` = `-1` | done | `_dispatch_once_mark_done` xchg (non-quiescent builds), or relaxed store by a later caller once `_dispatch_once_generation() − gen >= (4<<2)` |

Failure path (your crash): `dispatch_once_f` (success-path `tryenter`
CAS fails because token ≠ 0) falls into `_dispatch_once_wait`, which
loops: load; if DONE return; if GEN, fence + maybe mark done; else
`new = old | WAITERS_BIT`; then

```c
if (unlikely(_dispatch_lock_is_locked_by((dispatch_lock)old_v, self)))
    DISPATCH_CLIENT_CRASH(0, "trying to lock recursively");
_dispatch_unfair_lock_wait(lock /* = token addr */, (uint32_t)new_v, 0, ...);
```

`DISPATCH_CLIENT_CRASH` sets the crash cause
`"BUG IN CLIENT OF LIBDISPATCH: trying to lock recursively"` and calls
`_dispatch_hardware_crash()` (`__builtin_trap()` → `brk #1` on arm64).
Note the owner comparison **masks off the low 2 bits**, so the waiters
bit doesn't disguise ownership. Two diagnostic corollaries:

- Same-thread re-entry ⇒ immediate `brk` (your case: walker abandons
  via `siglongjmp` on the main thread, real walker re-enters on the
  same thread).
- Different-thread re-entry with an abandoned owner ⇒ that thread
  sleeps forever in `__ulock_wait(UL_UNFAIR_LOCK, token, owner|1, 0)`
  (timeout 0). A hang there, not a crash, is the signature of a
  different-thread abandonment.

Sources:
- https://raw.githubusercontent.com/apple-oss-distributions/libdispatch/libdispatch-1324.41.2/src/once.c
- https://raw.githubusercontent.com/apple-oss-distributions/libdispatch/libdispatch-1324.41.2/src/shims/lock.h
- https://raw.githubusercontent.com/apple-oss-distributions/libdispatch/libdispatch-1324.41.2/src/shims/lock.c
- https://raw.githubusercontent.com/swiftlang/swift-corelibs-libdispatch/release/5.7/dispatch/once.h (`DISPATCH_ONCE_INLINE_FASTPATH 1` on `__APPLE__`; inline `_dispatch_once_f` checks `*predicate != ~0l`)
- https://raw.githubusercontent.com/swiftlang/swift-corelibs-libdispatch/release/5.7/src/internal.h (crash macros, lines ~1016–1026)

### A.4 Is there a supported "unlock/reset"?

No. The public contract (`dispatch/once.h`: "It must be initialized to
zero"; Swift `docs/Runtime.md`: token "must point to a word-sized
memory location that was initialized to zero at process start… undefined
behavior to reference memory written to by anything other than
`swift_once`") provides no reset, and neither runtime ever resets a
token. `pthread_once` has the same no-reset property. Recursive entry
is defined as a client bug by design — libdispatch detects and traps
rather than deadlocking silently.

### A.5 Practical abandonment recovery from a compat dylib (unsupport­ed, but sound)

If — and only if — you can name the token pointer(s) abandoned on the
faulting thread, the recovery is a two-step atomic dance that exactly
undoes `_dispatch_once_gate_tryenter` + wakes the gate:

```c
extern int __ulock_wake(uint32_t op, void *addr, uint64_t wake_value);
// op = UL_UNFAIR_LOCK(2) | ULF_WAKE_ALL(0x100) | ULF_NO_ERRNO(0x01000000)
//    = 0x01000102     (add ULF_WAKE_ALLOW_NON_OWNER 0x400 if waker != owner)

mach_port_t self = pthread_mach_thread_np(pthread_self()) & ~3u;   // DLOCK_OWNER_MASK
for (;;) {
  uintptr_t t = *(volatile uintptr_t *)token;
  if (t == ~(uintptr_t)0) break;                 // DONE: init completed, leave it
  if ((t & 3) == 2) break;                       // GEN: callout already returned, leave it
  if (t == 0) break;                             // already unlocked
  if ((t & ~3ull) != self || (t >> 32) != 0) break;  // not this thread's lock
  if (__atomic_compare_exchange_n(token, &t, 0, /*weak=*/1,
                                  __ATOMIC_RELEASE, __ATOMIC_RELAXED))
    { __ulock_wake(0x01000102, token, 0); break; }
  // CAS failed: a waiter may have just set bit0 — reload and retry
}
```

ulock constants from XNU `bsd/sys/ulock.h` (`UL_UNFAIR_LOCK=2`,
`ULF_WAKE_ALL=0x00000100`, `ULF_WAKE_ALLOW_NON_OWNER=0x00000400`,
`ULF_NO_ERRNO=0x01000000`):
https://raw.githubusercontent.com/apple/darwin-xnu/main/bsd/sys/ulock.h

Rules that make this correct rather than merely plausible:

1. **Reset to 0, not to DONE.** 0 re-runs the init function from
   scratch on the next entry — the semantics you want for a fault that
   may have been walker-inflicted (bogus root/self) rather than a
   genuine init failure. Writing `~0` would publish a
   partially-initialized global to every future reader; reading it
   later is UB/garbage that fails far from the cause. (If a given
   fault is deterministic-in-init, the retry faults again on the next
   *legitimate* touch — but that touch would crash anyway; DONE only
   converts a clean crash into silent corruption.)
2. **The wake is mandatory if waiters may exist.** Waiters sleep in
   `__ulock_wait` on the token's low word with expected value
   `owner|1` and timeout 0; changing memory to 0 does not wake them.
   Without the wake they sleep forever. With it, one waiter CASes
   `0→self` and runs the (same) init function — desirable.
3. **Reset every abandoned frame, not just the innermost.** A
   `siglongjmp` out of nested lazy inits (global A's init touches B,
   getter faults inside B) abandons *all* their callouts. Scan the
   whole active-token stack down to the guard frame.
4. **Do it on the owner thread, before the longjmp.** The handler runs
   synchronously on the faulting thread while the callout frames are
   still (logically) live; other threads can only be waiters
   (bit0 CAS), which the retry loop absorbs. After the longjmp the
   owner thread must never touch the token again — and doesn't, since
   its frame is gone.
5. **Only on abandon paths.** Your handler (`compat/compat.c:45-47`)
   `siglongjmp`s when `decGuardDepth > 0`; the skip-instruction and
   FP-unwind resume paths (`compat.c:124-…`) continue execution
   *inside* the init, after which libdispatch broadcasts normally —
   resetting there would corrupt a live callout. Hook the reset
   immediately before the `siglongjmp`, gated on the same condition.
6. **How to know the tokens.** Robust: interpose `swift_once` (you
   already interpose other runtime symbols) with a per-thread stack of
   `{token_ptr, owner_port}` pushed before calling the real
   `swift_once` and popped after it returns; the handler walks that
   stack. `pthread_mach_thread_np(pthread_self())` gives the owner
   value to compare (mask `~3`). Fragile fallback: FP-walk from the
   faulting `ucontext` to the `dispatch_once_f` frame and recover its
   `x0` — doable but depends on register allocation in system
   libdispatch; not recommended as the primary mechanism.
7. Current behavior note: `compat_tryWalk` already returns −2 without
   re-entering the getter when `kpGetterPhase >= 1`
   (`compat/compat.c:1256-1266`), which avoids the walker-side crash
   but leaves the token poisoned for *any* later legitimate touch of
   that global. The reset above is what makes abandonment safe
   process-wide, not just walker-local.

Residual risk to accept explicitly: re-running an init that partially
executed can duplicate side effects (e.g. an allocation stored into
the global before the fault). That risk already exists with any
retry-based scheme and is strictly smaller than publishing DONE.

---

## Area B — metadata instantiation, 5.7 vs 6.2

All offsets below are for 64-bit (LP64/arm64e) `InProcess` runtime
views. Field-by-field declaration diffs were done on
`include/swift/ABI/Metadata.h`, `MetadataValues.h`, `MetadataKind.def`,
`ValueWitnessTable.h` + `ValueWitness.def`, `GenericContext.h`,
`Runtime/Metadata.h`, and `stdlib/public/runtime/Metadata.cpp`/`Enum.cpp`
at `release/5.7` vs `release/6.2`.

Sources (fix `release/5.7` ↔ `release/6.2` for the pair):
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/Metadata.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/MetadataValues.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/MetadataKind.def
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/ValueWitnessTable.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/ValueWitness.def
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/ABI/GenericContext.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/include/swift/Runtime/Metadata.h
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/stdlib/public/runtime/Metadata.cpp
- https://raw.githubusercontent.com/swiftlang/swift/release/6.2/stdlib/public/runtime/Enum.cpp

### B.1 The one structural change: front-inserted layoutString word

`TargetTypeMetadataHeader` (the word(s) *before* the canonical address
point):

| | 5.7 | 6.2 |
|---|---|---|
| Value-metadata header | `{ ValueWitnesses }` — 1 word | `TargetTypeMetadataLayoutPrefix{ layoutString }` + `TargetTypeMetadataHeaderBase{ ValueWitnesses }` — 2 words |
| Heap-metadata header | `{ destroy; ValueWitnesses }` — 2 words | `{ layoutString; destroy; ValueWitnesses }` — 3 words |
| `sizeof(FullMetadata<ValueMetadata>)` | 8 + 16 = **24** | 16 + 16 = **32** |
| `sizeof(FullMetadata<ClassMetadata>)` (ObjC-interop variant) | 16 + 80 = **96** | 24 + 80 = **104** |

The layout word is a PAC-signed pointer
(`__ptrauth_swift_type_layout_string`, discriminator
`TypeLayoutString = 0x8b65`, `MetadataValues.h` 6.2 only). Because it
is inserted at the very front, **every canonical-relative offset is
preserved** — this is also why `asFullMetadata()` still works:
`(HeaderType*)canonical − 1` steps back by the (new) header size, and
`->ValueWitnesses` lands at canonical−8 in both versions.

Canonical-relative layout (identical both versions, except the
6.2-only first row):

```
VALUE metadata (struct/enum/optional):
  −16  layoutString     (6.2 ONLY; 5.7 allocation has no such word)
  −8   ValueWitnesses   (both)
  +0   Kind             (both)   \
  +8   Description      (both)    |  sizeof(TargetValueMetadata) = 16
  +16  generic arguments...      /
  ...  extra-data pattern copy, then field-offset vector
       (at descriptor->FieldOffsetVectorOffset words), then
       MetadataTrailingFlags if pattern has trailing flags

CLASS metadata (ObjC-interop variant, isTypeMetadata):
  −24  layoutString     (6.2 ONLY; classes assert !hasLayoutString in
                         getLayoutString, but the word is in the header)
  −16  destroy          (both)
  −8   ValueWitnesses   (both)
  +0   Kind/isa         (both)   \
  +8   Superclass       (both)    |
  +16  CacheData[0]     (both)    |  TargetAnyClassMetadataObjCInterop = 40
  +24  CacheData[1]     (both)    |
  +32  Data             (both)   /
  +40  Flags (ClassFlags u32)          \
  +44  InstanceAddressPoint (u32)      |
  +48  InstanceSize (u32)              |  TargetClassMetadata adds 40 → 80
  +52  InstanceAlignMask (u16)         |
  +54  Reserved (u16)                  |
  +56  ClassSize (u32)                 |
  +60  ClassAddressPoint (u32)         |
  +64  Description                     |
  +72  IVarDestroyer                  /
  +80  superclass immediate members (negative side may extend below
       +80 by NumImmediateMembers words depending on bounds), parent
       metadata ref, generic arguments, vtable...
```

Generic-argument offset (from canonical, in words) is unchanged in
definition and in value computation:
- struct/enum: `sizeof(TargetStructMetadata)/8 = 2` (static
  `getGenericArgumentOffset()`, identical both versions);
- class: `description->getGenericArgumentOffset()` =
  non-resilient: `MetadataPositiveSizeInWords − NumImmediateMembers`
  (or negative form), resilient: superclass-size-based — code
  byte-identical in both headers. `PositiveSizeInWords` is
  header-independent (it counts from the address point), so a 6.2
  descriptor's positive size is consumable by the 5.7 builder as-is.

Where the size difference *does* bite:
- `swift_allocateGenericValueMetadata` computes
  `totalSize = sizeof(FullMetadata<ValueMetadata>) + extraDataSize`
  and `addressPoint = base + sizeof(HeaderType)`. Called through the
  **system 5.7 symbol**, a 6.2 app's instantiation allocates 24+extra
  (not 32+extra) with canonical at base+8 (not base+16). Code that
  later reads `canonical−16` (layoutString) reads 8 bytes *before the
  allocation* (pool predecessor / chunk metadata) — fault or garbage.
  Reads at canonical−8 (VWT), +0, +8, +16… are all correct.
- Class allocation uses descriptor bounds
  (`NegativeSizeInWords`/`PositiveSizeInWords` from the 6.2-compiled
  descriptor). The root-class formula
  `TargetClassMetadataBounds::forSwiftRootClass()` =
  `forAddressPointAndSize(sizeof(HeaderType), sizeof(FullMetadata))`
  gives Negative = 2 words/5.7 vs 3 words/6.2, Positive = 10 both.
  A 6.2 descriptor therefore makes the 5.7 allocator reserve the
  layout word (canonical−24) — but `initializeClassMetadataFromPattern`
  (identical in both `Metadata.cpp`s) writes only
  destroy/VW/Kind/Superclass/Flags/layout fields/Description/
  IVarDestroyer; it never writes layoutString. That word is allocator
  residue (in practice usually pool-zero, hence NULL — which 6.2 CVW
  witnesses then dereference).

This matches your existing local finding exactly
(`compat.c:2273-2277,2362-2364` hybridize zeroes the `[−2]` word, and
`work/notes/metadata-layout.md` §3): shim/hybrid metadata built for
both consumers must satisfy the **5.7 runtime's** allocation shape
while presenting a zeroed layout word at `[−2]`/`[−3]` for 6.2
readers.

### B.2 Patterns — identical field-by-field

All four verified byte-identical declarations (modulo the
`ValueWitnessTable` → `TargetValueWitnessTable<Runtime>` rename in
6.2, same stored type):

`TargetGenericMetadataPattern` (base, 3 words of stored fields):
`InstantiationFunction` (compact fn ptr), `CompletionFunction`
(compact fn ptr, nullable), `PatternFlags`
(`GenericMetadataPatternFlags` u32: bit0 HasExtraDataPattern,
bit1 HasTrailingFlags, bits21+11 Value_MetadataKind,
bit31 Class_HasImmediateMembersPattern).

`TargetGenericValueMetadataPattern` : base +
`ValueWitnesses` (relative-indirectable pointer). No other fields.

`TargetGenericClassMetadataPattern` : base +
`Destroy` (compact fn ptr), `IVarDestroyer` (compact fn ptr,
nullable), `Flags` (`ClassFlags` u32 — identical enum both versions:
IsSwiftPreStableABI 0x1, UsesSwiftRefcounting 0x2, HasCustomObjCName
0x4, IsStaticSpecialization 0x8, IsCanonicalStaticSpecialization 0x10),
`ClassRODataOffset` u16, `MetaclassObjectOffset` u16,
`MetaclassRODataOffset` u16, `Reserved` u16. Trailing partial patterns
(extra-data and, for classes, immediate-members) follow the fixed
part in the same order/count logic both versions.

`TargetGenericMetadataPartialPattern`: `Pattern` (relative-direct
pointer), `OffsetInWords` u16, `SizeInWords` u16 — identical.

Conclusion: a 6.2 EE instantiation function decoding a pattern is
reading the same fields at the same offsets as 5.7 expects. Pattern
*contents* (embedded VWT pattern pointer, embedded template words)
are where 6.2-shaped buffers differ — a buffer-consumption problem,
not a pattern-layout problem.

### B.3 Descriptors — fixed fields identical, trailing objects appended

Fixed parts verified identical (field order and types):

- `TargetContextDescriptor`: `Flags` u32 @+0, `Parent` @+4.
- `TargetTypeContextDescriptor`: `Name` @+8, `AccessFunctionPtr` @+12,
  `Fields` @+16. (6.2 only renames the field-descriptor type to
  `TargetFieldDescriptor<Runtime>`; same stored relative pointer.)
- `TargetClassDescriptor`: `SuperclassType` @+20,
  `MetadataNegativeSizeInWords`/`ResilientMetadataBounds` @+24,
  `MetadataPositiveSizeInWords`/`ExtraClassFlags` @+28,
  `NumImmediateMembers` @+32, `NumFields` @+36,
  **`FieldOffsetVectorOffset` @+40**.
- `TargetStructDescriptor`: `NumFields` @+20,
  **`FieldOffsetVectorOffset` @+24**.
- `TargetEnumDescriptor`: `NumPayloadCasesAndPayloadSizeOffset` @+20,
  `NumEmptyCases` @+24.

This confirms your on-device values (struct FOVOffset word at
descriptor+24, class at descriptor+40; `metadata-layout.md` lines
71–72, 185–186, 241–243) from upstream: **the FOVOffset word position
and semantics (words from canonical metadata) did not move.** A 6.2
EE helper computing `vector = canonical + FOVOffset*8` gets the right
answer on 5.7-built canonical metadata.

Trailing objects are **appended** in 6.2 after all 5.7-known blocks
(so 5.7 walkers compute identical offsets for everything they know):
class/struct/enum gain, in order, `InvertibleProtocolSet` (gated by
common flag bit 5, below), `TargetSingletonMetadataPointer` (gated by
re-interpreted bit 3, below), and for classes
`TargetMethodDefaultOverrideTableHeader` +
`TargetMethodDefaultOverrideDescriptor` (kind-specific bit 6).
5.7 ignores all three.

### B.4 Flag-bit changes (the only "trait"-like additions)

There is **no** `MetadataTrait` type and no `isInstantiationComplete`
symbol in either 5.7 or 6.2 headers/`Metadata.cpp` (searched; the
prompt's example names do not exist as such). Completeness is still
`MetadataState` (verified identical enum both versions:
`Complete=0x00, NonTransitiveComplete=0x01, LayoutComplete=0x3F,
Abstract=0xFF`) plus the VWT `Incomplete` flag (§B.5). The actual
6.2 flag additions, all in previously-zero/unused bits:

`ContextDescriptorFlags` (common u32 word, `MetadataValues.h`):
kind bits0–4, **bit5 0x20 = HasInvertibleProtocols (new in 6.2;
unused in 5.7)**, bit6 Unique, bit7 Generic; bits8–15 were the format
`version` byte in 5.7 and are reserved-zero in 6.2.

`TypeContextDescriptorFlags` (kind-specific u16 in bits16–31):
bits0–1 MetadataInitialization, bit2 HasImportInfo, bit3 (see below),
**bit4 = HasLayoutString (new)**, bit5 unused (both),
**bit6 = Class_HasDefaultOverrideTable (new)**, bit7 Class_IsActor,
bit8 Class_IsDefaultActor, bits9–11 ResilientSuperclassReferenceKind,
bit12 AreImmediateMembersNegative, bit13 HasResilientSuperclass,
bit14 HasOverrideTable, bit15 HasVTable. Bits 7–15 unchanged.

Bit3 reinterpretation (the subtle one): 5.7 reads it as
`HasCanonicalMetadataPrespecializations` unconditionally. 6.2 splits
it: generic types keep that meaning; **non-generic types use bit3 =
`HasSingletonMetadataPointer`** (a trailing relative-pointer block).
5.7's `swift_getSingletonMetadata` never consults the prespecialization
list and `swift_getGenericMetadata` only runs for generic types, so
runtime impact today is nil; offline/reflection walkers are the only
consumers at risk.

`GenericContextDescriptorHeader` word 4 (`GenericContext.h`) — the
one place a 5.7 reader computes a *different size* from a 6.2
descriptor:

```cpp
// 5.7:  uint16_t NumExtraArguments;              // "always zero", repurposable
//       getNumArguments() = NumKeyArguments + NumExtraArguments;
// 6.2:  GenericContextDescriptorFlags Flags;     // bit0 HasTypePacks (0x1)
//       getNumArguments() = NumKeyArguments;     // bit1 HasConditionalInvertedProtocols (0x2)
//                                                // bit2 HasValues (0x4)
```

6.2's own comment: "Flags must remain zero when backward deploying to
Swift 5.7 or earlier." With an iOS-26 deployment target the 6.2
compiler sets these bits freely (type packs, `~Copyable`-conditional
generics, value generics). A 5.7 runtime then inflates the
argument-layout size by 1/2/4… words — cache-key layout and generic
argument decoding shift accordingly. Note this changes the
*arguments array layout size*, not the generic-args offset inside
built metadata (§B.1). Related enum additions (appended values only):
`GenericParamKind::TypePack=1`, `::Value=2` (5.7 has only `Type=0`);
`GenericRequirementKind::SameShape=4`, `::InvertedProtocols=5`
(existing 0–3 and `Layout=0x1F` unchanged).

New metadata kinds (`MetadataKind.def`, appended, nothing renumbered):
`ForeignReferenceType = 4|IsNonHeap = 0x204`,
`FixedArray = 8|IsRuntimePrivate|IsNonHeap = 0x308`.
`MetadataKindIsNonHeap=0x200`, `IsRuntimePrivate=0x100`,
`IsNonType=0x400`, `LastEnumerated=0x7FF` unchanged, so 5.7's
`getEnumeratedMetadataKind` returns these raw (≤0x7FF tolerance) and
its switches default-case them.

### B.5 Value Witness Table — layout identical, three new flag bits

`ValueWitness.def` required-witness order is identical (the only diff
in the file is `getEnumTag` return type `INT_TYPE`→`UINT_TYPE`, same
size). Word offsets (both versions), 96 bytes total:

```
+0x00 initializeBufferWithCopyOfBuffer   +0x30 getEnumTagSinglePayload
+0x08 destroy                            +0x38 storeEnumTagSinglePayload
+0x10 initializeWithCopy                 +0x40 size
+0x18 assignWithCopy                     +0x48 stride
+0x20 initializeWithTake                 +0x50 flags (ValueWitnessFlags, size_t)
+0x28 assignWithTake                     +0x58 extraInhabitantCount
```
(Enum VWT appends `getEnumTag`@+0x60, `destructiveProjectEnumData`@+0x68,
`destructiveInjectEnumTag`@+0x70 — identical; flags word is the low
32 bits of the word at +0x50 on 64-bit.)

`ValueWitnessFlags` bits: existing bits unchanged
(`AlignmentMask 0xFF, IsNonPOD 0x10000, IsNonInline 0x20000,
HasSpareBits 0x80000, IsNonBitwiseTakable 0x100000,
HasEnumWitnesses 0x200000, Incomplete 0x400000`). 6.2 adds in
previously-unused bits: `IsNonCopyable 0x800000`,
`IsNonBitwiseBorrowable 0x1000000`, `IsAddressableForDependencies
0x200000`. A 5.7 runtime *publishing* layout into such a table keeps
the new bits it doesn't know about only if it preserves the word;
`publishLayout` (identical algorithm) writes size/stride/flags/
extraInhabitantCount from its own computed `TypeLayout`, so the new
bits are effectively cleared on 5.7 completion — semantic loss
(noncopyable/borrowable treatment), not a layout fault. Conversely a
6.2-compiled reader testing `isCopyable()` etc. on 5.7-completed
metadata reads "copyable" default — wrong-code risk for
`~Copyable` generics instantiated through the 5.7 builder, not a crash
mechanism. (Your local `hybridize` masks `0x400000` Incomplete at
VWT+0x50, `compat.c:2350-2351` — consistent with these offsets.)

### B.6 `swift_initClassMetadata2` / `swift_initStructMetadata` — signatures unchanged, new siblings

Verified in both `Metadata.cpp` versions:

```cpp
// identical in 5.7 and 6.2 (arg order, types, return):
MetadataDependency swift_initClassMetadata2(ClassMetadata *self,
    ClassLayoutFlags layoutFlags, size_t numFields,
    const TypeLayout * const *fieldTypes, size_t *fieldOffsets);
void swift_initStructMetadata(StructMetadata *structType,
    StructLayoutFlags layoutFlags, size_t numFields,
    const TypeLayout *const *fieldTypes, uint32_t *fieldOffsets);
```

`StructLayoutFlags`/`ClassLayoutFlags` enums are byte-identical
(Swift5Algorithm / IsVWTMutable etc.). The only 6.2 change inside
`_swift_initClassMetadataImpl` is default-override population:
when the class has an override table, it walks superclasses and feeds
`superclassesWithDefaultOverrides` (descriptor bit6, §B.4) into
`initClassVTable`. A 5.7 runtime simply never installs those
replacement thunks (wrong dispatch for resilient open hierarchies,
not a crash).

New 6.2 entry points with **no 5.7 counterpart** (the EE/completer
side of the layout-string feature; `Runtime/Metadata.h` 6.2 lines
310–345, 677–689):

```
swift_allocateGenericClassMetadataWithLayoutString(desc, args, pattern)
swift_allocateGenericValueMetadataWithLayoutString(desc, args, pattern, extraDataSize)
swift_initStructMetadataWithLayoutString(self, flags, n, const uint8_t *const *fieldTypes,
                                         const uint8_t *fieldTags, uint32_t *fieldOffsets)
swift_initEnumMetadata{SingleCase,SinglePayload,MultiPayload}WithLayoutString   (Enum.cpp)
swift_getFixedArrayTypeMetadata(...)   swift_initRawStructMetadata{,2}(...)   (6.0/6.2)
swift_cvw_* aliases for all of the above (CompatibilityOverride spellings)
```

Notes that matter for shim design:
- In 6.2's own runtime these are thin wrappers: the allocate variants
  forward to the classic allocators (same code shown in §B.1 — the
  layout word in the allocation comes from `sizeof(FullMetadata)` in
  the *6.2* build), and `swift_initStructMetadataWithLayoutStringImpl`
  does basic layout over a mixed array (per-field tag byte 0 =
  metadata pointer → `getTypeLayout()`, nonzero = inline `TypeLayout*`
  with ref-storage tags 1–6), builds the layout string
  (`layoutStringHeaderSize = 16` bytes: flags u64 + refCountBytes
  u64, then refcount ops; `BytecodeLayouts.h:337`), stores it via
  `setLayoutString`, then does the same `getMutableVWTableForInit` +
  `publishLayout` tail as the classic init. So a shim forwarding to
  classic `swift_initStructMetadata` must pre-resolve the mixed
  fieldTypes array (tag≠0 entries are `TypeLayout*`, which classic
  init accepts directly; tag=0 entries need `metadata->getTypeLayout()`),
  and must zero/populate the layout word appropriately (§B.1).
- Compiler emission (GenMeta): generic/resilient value types with
  layout strings get EE instantiation functions calling the
  `…WithLayoutString` allocator and completers calling the
  `…WithLayoutString` init; descriptor flag bit4 is set accordingly.
  Local census (`work/notes/swift-abi-diffs.md` §2.2/§4.4): this
  binary imports **none** of the `…WithLayoutString`/`swift_cvw_*`
  symbols and sampled descriptors have bit4=0 — so treat §B.1's
  layout-word hazard as latent-until-a-bit4-type-is-instantiated,
  and keep the census current if new types appear.

### B.7 So why do 6.2 EE helpers fault on 5.7-built canonical metadata?

Putting §B.1–B.6 together, canonical-relative reads (generic args,
FOV, Description, Kind, VWT pointer, destroy) **cannot** fault from
offset drift — they are identical. The faulting reads must be one of:

1. **Full-base-relative reads at negative 6.2-only offsets**:
   `getLayoutString()` at canonical−16 (value) / −24 (class), or any
   helper that reconstructs the allocation base as
   `canonical − sizeof(HeaderType)` with 6.2 sizes (16/24) against a
   5.7 allocation (header 8/16): lands 8 bytes before the allocation
   for value metadata, or on the unwritten layout word for class
   metadata built from a 6.2 descriptor's bounds.
2. **VWT-pattern-indirection reads**: EE helpers that treat the
   pattern's embedded VWT (or a pattern buffer passed as if canonical)
   through 6.2 eyes — e.g. reading a CVW witness at a slot that, on
   the 5.7-cloned table installed in the buffer, is a classic witness
   that dereferences `self`'s layoutString word. (Your
   `hybridize()` in `compat.c:2279-2366` exists precisely for this
   class of buffer; §B.5 offsets above are the ones it patches.)
3. **Generic-context word-4 size inflation** (§B.4): only for
   pack/inverted/value generics; shifts argument-layout accounting,
   presenting as "generic args read at the wrong place" downstream
   even though the in-metadata offset never moved.
4. **Arg metas being pattern buffers** (your existing EE8 finding,
   `work/notes/ee8-trace.md`): orthogonal to version offsets — a
   6.2 EE function correctly reads generic arg *metadatas* at the
   right place, but some slots contain pattern buffers rather than
   canonical metadata. No 5.7↔6.2 layout diff explains or fixes
   that; it needs the EE8 context-semantics work already recorded.

Practical checklist implied by this research: (a) census descriptor
bit4 (HasLayoutString), generic-word4≠0, and bit3-non-generic-singleton
over the app's descriptors before assuming (1)/(3) are inactive;
(b) any hand-built/hybrid metadata must zero the layout word and
present ≥6.2 header extents for 6.2 readers while matching 5.7
allocation extents for the runtime (the current `hybridize` shape);
(c) if a bit4 type ever needs instantiation, shim the three
`…WithLayoutString` entry points per §B.6 rather than aliasing them
to the classic allocators blindly (header-size mismatch of 8 bytes).
