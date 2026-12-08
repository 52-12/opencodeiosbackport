/* ============================================================================
 * ts5_newbuffer.c -- iOS 16.1 (Swift 5.7 stdlib) reimplementations of the
 * three AnyObject-specialized ("_Ts5") stdlib buffer-reallocation functions
 * that are ABSENT from iOS 16.1 libswiftCore (verified by work/missing.json)
 * but imported by the app binary's append/reserve/COW slow paths:
 *
 *   1. _$sSa16_createNewBuffer14bufferIsUnique15minimumCapacity13growForAppendySb_SiSbtFyXl_Ts5
 *        Array._createNewBuffer(bufferIsUnique:minimumCapacity:growForAppend:) -> ()
 *        [mutating; self ADDRESS in x20]
 *   2. _$ss12_ArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13growForAppendAByxGSb_SiSbtFyXl_Ts5
 *        _ArrayBuffer._consumeAndCreateNew(...) -> _ArrayBuffer   [__consuming self]
 *   3. _$ss22_ContiguousArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13growForAppendAByxGSb_SiSbtFyXl_Ts5
 *        _ContiguousArrayBuffer._consumeAndCreateNew(...) -> _ContiguousArrayBuffer
 *        [__consuming self]
 *
 * Element type is AnyObject in all three (the _Ts5 specialization drops the
 * generic metadata argument): elements are single-word ObjC/Swift-class
 * pointers in contiguous storage. Copy == retain each element, destroy ==
 * release each element, move == memcpy with no refcount change.
 *
 * ----------------------------------------------------------------------------
 * EVIDENCE / LAYOUT (all verified in-repo; see work/notes/ts5-audit.md and
 * work/notes/ts5-newbuffer.md for the full trail)
 * ----------------------------------------------------------------------------
 * Stdlib source (work/swiftsrc/ArrayBuffer.swift:189-214,
 * work/swiftsrc/ContiguousArrayBuffer.swift:767-792, Swift 5.7; cross-checked
 * against swiftlang/swift release/5.7 and main):
 *
 *   _consumeAndCreateNew(bufferIsUnique, minimumCapacity, growForAppend):
 *     newCapacity = _growArrayCapacity(oldCapacity: capacity,
 *                                      minimumCapacity: minimumCapacity,
 *                                      growForAppend: growForAppend)
 *     c = count
 *     newBuffer = _ContiguousArrayBuffer(_uninitializedCount: c,
 *                                        minimumCapacity: newCapacity)
 *     if bufferIsUnique { moveInitialize elements; old.mutableCount = 0 }
 *     else              { _copyContents (copy + retain each element) }
 *     return newBuffer            (old buffer released: __consuming self)
 *
 *   _growArrayCapacity (ArrayShared.swift): growForAppend
 *       ? (oldCapacity < minimumCapacity ? max(minimumCapacity, oldCapacity*2)
 *                                        : oldCapacity)
 *       : minimumCapacity.
 *     In-app specialized copy at 0x100b0902c confirms the bound exactly:
 *     computes oldCapacity = [x20,#0x18] >> 1, traps if oldCapacity >= 2^62,
 *     uses max(oldCapacity*2, minimumCapacity), then max(that, count) in the
 *     _uninitializedCount initializer, takes the empty singleton when the
 *     result is 0, otherwise swift_allocObject + malloc_size capacity
 *     adjustment, header store `stp x22(count), x8((realCap<<1)|flag), [x23,#0x10]`.
 *
 * _ContiguousArrayStorage layout (class, @_fixed_layout; HeapObject header is
 * 16 bytes: isa +0x00, refcount/flags +0x08):
 *     +0x10  count            (int64, _ArrayBody.count)
 *     +0x18  capacityAndFlags (uint64, (capacity << 1) | elementTypeIsBridgedVerbatim)
 *     +0x20  elements[]       (tail-allocated, stride 8 for AnyObject)
 *
 * _ArrayBuffer storage (_BridgeStorage<__ContiguousArrayStorageBase>, a
 * single-word BridgeObject: ArrayBuffer.swift:29, BridgeStorage.swift):
 *     native, unflagged : raw pointer bits exactly as-is
 *     native, flagged   : pointer | (1 << _objectPointerLowSpareBitShift)
 *                         (bit 1 on arm64; hence the app wrapper masks with ~7)
 *     ObjC (non-native) : pointer | (1 << 62)   (_objectPointerIsObjCBit)
 *     ObjC tagged ptr   : top-nibble tag (>= 0x8...), value used as-is
 *   The Ts5 wrapper at 0x10184ac6c does `lsr x8,x0,#62; cbnz slowpath` to
 *   discriminate native vs non-native and `and x8,x19,#~7` to untag a native
 *   pointer before reading count at +0x10 -- this file mirrors that test.
 *   `_ArrayBuffer(_buffer:shiftedToStartIndex:0)` uses
 *   `_BridgeStorage(native:)` = `Builtin.reinterpretCast` => plain pointer,
 *   NO flag/tag bits. So the _ArrayBuffer result is returned in x0 as the
 *   bare new storage pointer (confidence: high -- same construction as the
 *   _ContiguousArrayBuffer result, verified at the caller 0x10056d42c:
 *   `mov x22,x0; str x0,[x20]; ldr x8,[x22,#0x10]`).
 *
 * Calling conventions (swiftcall on arm64; argument registers identical to
 * AAPCS64 for these signatures, which is why plain C works here):
 *   _createNewBuffer (923 call sites, e.g. 0x1000f254c):
 *       x0=bufferIsUnique, x1=minimumCapacity, x2=growForAppend,
 *       x20=&self._buffer (address of the single ArrayBuffer word), void return.
 *   _consumeAndCreateNew (each 1 call site: wrappers 0x10184ac6c tail-branch
 *   and 0x100b1bbf8 tail-branch respectively):
 *       x0=bufferIsUnique, x1=minimumCapacity, x2=growForAppend,
 *       x3=self (by value, __owned/consumed), result (_ArrayBuffer /
 *       _ContiguousArrayBuffer, one word) in x0. NOT indirect (no x8 sret):
 *       the _ContiguousArrayBuffer caller at 0x10056d428 immediately does
 *       `mov x22,x0` after `bl wrapper`; the _ArrayBuffer wrapper tail-branches
 *       so its caller sees the same x0 result.
 *
 * ----------------------------------------------------------------------------
 * ALLOCATION STRATEGY
 * ----------------------------------------------------------------------------
 * Primary: call the exported generic
 *   _$ss15ContiguousArrayV28_allocateBufferUninitialized15minimumCapacitys01_abD0VyxGSi_tFZ
 *   (ContiguousArray._allocateBufferUninitialized(minimumCapacity:) ->
 *    _ContiguousArrayBuffer; known present on 16.1 libswiftCore at
 *    0x1a08cceb8). It performs exactly the stdlib
 *    _ContiguousArrayBuffer(_uninitializedCount:0, minimumCapacity:) work:
 *    swift_allocObject of _ContiguousArrayStorage<AnyObject>, malloc_size
 *    capacity adjustment, header with count=0 and the correct
 *    elementTypeIsBridgedVerbatim flag for AnyObject (bit 0 = 1), and the
 *    _swiftEmptyArrayStorage singleton when minimumCapacity == 0.
 *    Resolved lazily via dlsym (with the ContiguousArray<AnyObject> metadata
 *    accessor _$ss15ContiguousArrayVMa, mirroring compat/thunks.S
 *    MAKE_CONTIG_META: x0=0, x1=&_$syXlN+8) so a missing symbol degrades to
 *    the fallback instead of failing dylib load.
 * Fallback: swift_allocObject with _ContiguousArrayStorage<AnyObject>
 *    metadata from its accessor (tries both "_$ss23_..." -- the correctly
 *    counted mangling of "_ContiguousArrayStorage" (23 chars) -- and the
 *    "_$ss24_..." spelling), else the isa word of the old native buffer.
 *    Header: count/capacityAndFlags written exactly as _initStorageHeader
 *    does for AnyObject (verbatim flag set), capacity widened via
 *    malloc_size when available. CAVEAT for main agent: verify the storage
 *    accessor + swift_allocObject size/stride on device (frida_symcheck.js)
 *    before relying on the fallback; the primary path needs neither.
 *
 * Refcounting rules replicated from the stdlib / generated code:
 *   - moved:   memcpy elements, old.count = 0, swift_release(old) frees the
 *              storage and destroys 0 elements.
 *   - copied:  copy + retain each element into the new buffer, then
 *              swift_release(old) whose deinit releases each old element.
 *   - ObjC-bridged (non-native) old buffer: elements obtained via
 *              -count / -objectAtIndex: (the _CocoaArrayWrapper path;
 *              stdlib uses -getObjects:range: + retain pass -- same result),
 *              each retained into the new buffer, old released with
 *              objc_release. bufferIsUnique with a non-native buffer cannot
 *              occur in valid stdlib callers (move requires native); if it
 *              did, this implementation safely falls back to copy semantics
 *              instead of trapping.
 *   - Element retain/release go through swift_retain/swift_release after
 *     canonicalizing a possible ObjC bit and skipping ObjC tagged pointers
 *     (top nibble != 0), which must never be dereferenced. (Generated code
 *     uses swift_arrayInitWithCopy with the element value witness, which
 *     performs the same tagged-pointer skip internally.)
 *   - The empty singleton (_swiftEmptyArrayStorage) is immortal: releasing
 *     it is a runtime no-op, exactly as generated destroying code does.
 *     When new == old (only possible for the empty singleton) the release
 *     is skipped outright.
 *
 * ----------------------------------------------------------------------------
 * CAVEATS / CONFIDENCE
 * ----------------------------------------------------------------------------
 * - Register conventions and layouts above: HIGH confidence (direct disasm of
 *   all three call paths + in-app specialized copy + stdlib source 5.7/main).
 * - _createNewBuffer self capture reads x20 with a volatile inline asm at
 *   entry, before any call can clobber it; the C ABI preserves x19-x28 and
 *   the value is copied to a local immediately. HIGH confidence on arm64.
 * - allocateBufferUninitialized mangling/signature: task-verified present on
 *   16.1; signature from 5.7 ContiguousArray.swift. Resolved via dlsym with
 *   a null check, so a wrong name degrades to the fallback (which the main
 *   agent must verify) rather than corrupting memory silently -- if both
 *   paths fail the function aborts instead of returning garbage.
 * - Overflow (oldCapacity >= 2^62 in the grow path, or capacity*8 overflow
 *   in fallback alloc): aborts, mirroring the stdlib trap at 0x100b09150.
 * - NOT wired into the build: main agent must (a) add this file to
 *   compat/build.sh's clang line, (b) add the three _Ts5 names to
 *   SHIM_SYMBOLS in work/patch.py. See work/notes/ts5-newbuffer.md.
 * ========================================================================== */

typedef __UINTPTR_TYPE__ ts5_uptr;
typedef __INT64_TYPE__ ts5_i64;
typedef __SIZE_TYPE__ ts5_size;

/* ---- runtime / libc entry points (resolved by dynamic_lookup / GOT) ----- */
extern void *swift_retain(void *object);
extern void swift_release(void *object);
extern void *swift_allocObject(const void *metadata, ts5_size size,
                               ts5_size stride);
extern ts5_size malloc_size(const void *ptr);
extern void *objc_retain(void *object);
extern void *objc_release(void *object);
extern void *objc_msgSend(void *receiver, void *selector, ...);
extern void *sel_registerName(const char *name);
extern void *dlsym(void *handle, const char *symbol);
extern void abort(void);

/* AnyObject nominal type descriptor; &symbol + 8 is the generic-argument
 * pointer passed to metadata accessors (mirrors LOAD_ANYOBJECT_META_X1 in
 * compat/thunks.S). */
extern char ts5_anyObjectDescriptor __asm__("_$syXlN");

/* ---- exported entry points (asm labels give the exact _Ts5 symbols) ----- */
void ts5_Sa_createNewBuffer(unsigned char bufferIsUnique,
                            ts5_i64 minimumCapacity,
                            unsigned char growForAppend)
    __asm__("_$sSa16_createNewBuffer14bufferIsUnique15minimumCapacity13growForAppend"
            "ySb_SiSbtFyXl_Ts5");
ts5_uptr ts5_ArrayBuffer_consumeAndCreateNew(unsigned char bufferIsUnique,
                                             ts5_i64 minimumCapacity,
                                             unsigned char growForAppend,
                                             ts5_uptr selfRaw)
    __asm__("_$ss12_ArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13"
            "growForAppendAByxGSb_SiSbtFyXl_Ts5");
ts5_uptr ts5_ContiguousArrayBuffer_consumeAndCreateNew(
    unsigned char bufferIsUnique, ts5_i64 minimumCapacity,
    unsigned char growForAppend, ts5_uptr selfRaw)
    __asm__("_$ss22_ContiguousArrayBufferV20_consumeAndCreateNew14bufferIsUnique15minimumCapacity13"
            "growForAppendAByxGSb_SiSbtFyXl_Ts5");

/* ---- storage field offsets (_ContiguousArrayStorage) -------------------- */
#define TS5_OFF_COUNT ((ts5_uptr)0x10)
#define TS5_OFF_CAPFLAGS ((ts5_uptr)0x18)
#define TS5_OFF_ELEMENTS ((ts5_uptr)0x20)

static ts5_i64 ts5_readI64(ts5_uptr base, ts5_uptr off) {
  return *(volatile ts5_i64 *)(base + off);
}
static void ts5_writeI64(ts5_uptr base, ts5_uptr off, ts5_i64 v) {
  *(volatile ts5_i64 *)(base + off) = v;
}

/* _growArrayCapacity(oldCapacity:minimumCapacity:growForAppend:) */
static ts5_i64 ts5_growArrayCapacity(ts5_i64 oldCapacity, ts5_i64 minimumCapacity,
                                     unsigned char growForAppend) {
  if (!growForAppend)
    return minimumCapacity;
  if (oldCapacity >= minimumCapacity)
    return oldCapacity;
  if (oldCapacity > (ts5_i64)0x3fffffffffffffffLL) /* >= 2^62: stdlib traps */
    abort();
  {
    ts5_i64 grown = oldCapacity * 2;
    return grown > minimumCapacity ? grown : minimumCapacity;
  }
}

/* Element retain/release with tagged-pointer and ObjC-bit handling.
 * Stored elements are canonical raw pointers (no ObjC bit) or ObjC tagged
 * pointers (top nibble >= 8). Canonicalize defensively, never dereference
 * a tagged pointer. */
static void ts5_elemRetain(ts5_uptr elem) {
  ts5_uptr top;
  if (!elem)
    return;
  top = elem >> 60;
  if (top >= 8 || top == 4) {
    if (top == 4) /* non-tagged ObjC object carrying the ObjC bit */
      swift_retain((void *)(elem ^ ((ts5_uptr)1 << 62)));
    return; /* tagged pointer: retain is a no-op */
  }
  swift_retain((void *)elem);
}

/* ---- lazy resolution of the generic allocate helper --------------------- */
typedef void *(*ts5_metaAccessorFn)(ts5_uptr kind, const void *genericArgs);
typedef ts5_uptr (*ts5_allocBufferFn)(ts5_i64 minimumCapacity, const void *meta);

static ts5_metaAccessorFn ts5_contigMetaAccessor;
static ts5_allocBufferFn ts5_allocBufferUninitialized;
static ts5_metaAccessorFn ts5_storageMetaAccessor;
static ts5_uptr ts5_cachedEmptySingleton;

static const void *ts5_anyObjectGenericArg(void) {
  return (const void *)((ts5_uptr)&ts5_anyObjectDescriptor + 8);
}

/* Darwin dlsym hides the Mach-O leading underscore; try both spellings. */
static void *ts5_dlsym(const char *withUnderscore) {
  void *p = dlsym((void *)0, withUnderscore);
  if (!p && withUnderscore[0] == '_')
    p = dlsym((void *)0, withUnderscore + 1);
  return p;
}

static ts5_uptr ts5_emptySingleton(void) {
  if (!ts5_cachedEmptySingleton)
    ts5_cachedEmptySingleton = (ts5_uptr)ts5_dlsym("_swiftEmptyArrayStorage");
  return ts5_cachedEmptySingleton;
}

static void ts5_resolveHelpers(void) {
  if (!ts5_contigMetaAccessor)
    ts5_contigMetaAccessor = (ts5_metaAccessorFn)ts5_dlsym(
        "_$ss15ContiguousArrayVMa");
  if (!ts5_allocBufferUninitialized)
    ts5_allocBufferUninitialized = (ts5_allocBufferFn)ts5_dlsym(
        "_$ss15ContiguousArrayV28_allocateBufferUninitialized15minimumCapacity"
        "s01_abD0VyxGSi_tFZ");
  if (!ts5_storageMetaAccessor) {
    /* "_ContiguousArrayStorage" is 23 chars; try the 24 spelling too. */
    ts5_storageMetaAccessor = (ts5_metaAccessorFn)ts5_dlsym(
        "_$ss23_ContiguousArrayStorageVMa");
    if (!ts5_storageMetaAccessor)
      ts5_storageMetaAccessor = (ts5_metaAccessorFn)ts5_dlsym(
          "_$ss24_ContiguousArrayStorageVMa");
  }
}

/* Allocate a fresh _ContiguousArrayStorage<AnyObject> with count == 0 and
 * capacity >= requestedCapacity (exact-copy semantics of
 * _ContiguousArrayBuffer(_uninitializedCount:0, minimumCapacity:)).
 * oldNative (may be 0) supplies the isa for the fallback path only. */
static ts5_uptr ts5_allocateBuffer(ts5_i64 requestedCapacity, ts5_uptr oldNative) {
  ts5_resolveHelpers();

  if (ts5_allocBufferUninitialized && ts5_contigMetaAccessor) {
    const void *meta =
        ts5_contigMetaAccessor(0, ts5_anyObjectGenericArg());
    if (meta) {
      ts5_uptr buf = ts5_allocBufferUninitialized(requestedCapacity, meta);
      if (buf)
        return buf;
    }
  }

  if (requestedCapacity == 0) {
    ts5_uptr empty = ts5_emptySingleton();
    if (empty)
      return empty;
    abort();
  }

  /* Fallback: swift_allocObject with the storage class metadata. */
  {
    const void *storageMeta = (const void *)0;
    ts5_size allocSize;
    ts5_uptr buf;
    ts5_i64 realCapacity;

    if (ts5_storageMetaAccessor)
      storageMeta = ts5_storageMetaAccessor(0, ts5_anyObjectGenericArg());
    if (!storageMeta && oldNative && oldNative != ts5_emptySingleton())
      storageMeta = *(const void *const *)oldNative; /* isa word */
    if (!storageMeta)
      abort();

    if ((ts5_uptr)requestedCapacity >
        (~(ts5_uptr)0 - (ts5_uptr)0x20) / 8)
      abort();
    allocSize = (ts5_size)(0x20 + (ts5_uptr)requestedCapacity * 8);
    buf = (ts5_uptr)swift_allocObject(storageMeta, allocSize, 8);
    if (!buf)
      abort();

    realCapacity = requestedCapacity;
    {
      ts5_size sz = malloc_size((const void *)buf);
      if (sz >= 0x20) {
        ts5_i64 byMalloc = (ts5_i64)((sz - 0x20) / 8);
        if (byMalloc > realCapacity)
          realCapacity = byMalloc;
      }
    }
    ts5_writeI64(buf, TS5_OFF_COUNT, 0);
    /* (capacity << 1) | elementTypeIsBridgedVerbatim(AnyObject) == ...|1 */
    ts5_writeI64(buf, TS5_OFF_CAPFLAGS, (realCapacity << 1) | 1);
    return buf;
  }
}

/* Shared native consume-and-create-new core (old is an untagged
 * _ContiguousArrayStorage pointer). Mirrors
 * _ContiguousArrayBuffer._consumeAndCreateNew and the native half of
 * _ArrayBuffer._consumeAndCreateNew. */
static ts5_uptr ts5_consumeNative(ts5_uptr oldStorage, unsigned char bufferIsUnique,
                                  ts5_i64 minimumCapacity,
                                  unsigned char growForAppend) {
  ts5_i64 oldCount = ts5_readI64(oldStorage, TS5_OFF_COUNT);
  ts5_i64 oldCapacity = ts5_readI64(oldStorage, TS5_OFF_CAPFLAGS) >> 1;
  ts5_i64 newCapacity =
      ts5_growArrayCapacity(oldCapacity, minimumCapacity, growForAppend);
  ts5_i64 requested = newCapacity > oldCount ? newCapacity : oldCount;
  ts5_uptr newBuffer;
  void **src, **dst;
  ts5_i64 i;

  if (requested < 0)
    abort();
  newBuffer = ts5_allocateBuffer(requested, oldStorage);
  if (newBuffer == oldStorage)
    return newBuffer; /* empty singleton -> empty singleton; nothing to move */

  src = (void **)(oldStorage + TS5_OFF_ELEMENTS);
  dst = (void **)(newBuffer + TS5_OFF_ELEMENTS);

  if (bufferIsUnique) {
    /* Move: transfer element ownership, then release the emptied shell. */
    if (oldCount > 0)
      __builtin_memmove(dst, src, (ts5_size)oldCount * sizeof(void *));
    ts5_writeI64(newBuffer, TS5_OFF_COUNT, oldCount);
    ts5_writeI64(oldStorage, TS5_OFF_COUNT, 0);
    swift_release((void *)oldStorage);
  } else {
    /* Copy: retain each element into the new buffer; releasing the old
     * buffer destroys its references (deinit releases each element). */
    for (i = 0; i < oldCount; i++) {
      dst[i] = src[i];
      ts5_elemRetain((ts5_uptr)src[i]);
    }
    ts5_writeI64(newBuffer, TS5_OFF_COUNT, oldCount);
    swift_release((void *)oldStorage);
  }
  return newBuffer;
}

/* Canonical ObjC object pointer from a non-native BridgeObject word. */
static ts5_uptr ts5_bridgeToObjC(ts5_uptr raw) {
  ts5_uptr top = raw >> 60;
  if (top == 4) /* ObjC bit set, non-tagged: strip it */
    return raw ^ ((ts5_uptr)1 << 62);
  if (top == 0) /* native (defensive; callers check first) */
    return raw & ~(ts5_uptr)7;
  return raw; /* ObjC tagged pointer: value is the object */
}

#pragma clang diagnostic ignored "-Wcast-function-type-mismatch"
static ts5_i64 ts5_objcCount(ts5_uptr obj) {
  typedef ts5_uptr (*countFn)(void *, void *);
  static void *selCount;
  if (!selCount)
    selCount = sel_registerName("count");
  return (ts5_i64)((countFn)objc_msgSend)((void *)obj, selCount);
}

static ts5_uptr ts5_objcObjectAt(ts5_uptr obj, ts5_i64 index) {
  typedef void *(*objAtFn)(void *, void *, ts5_i64);
  static void *selObjectAt;
  if (!selObjectAt)
    selObjectAt = sel_registerName("objectAtIndex:");
  return (ts5_uptr)((objAtFn)objc_msgSend)((void *)obj, selObjectAt, index);
}

/* _ArrayBuffer._consumeAndCreateNew core: selfRaw is the BridgeObject word. */
ts5_uptr ts5_ArrayBuffer_consumeAndCreateNew(unsigned char bufferIsUnique,
                                             ts5_i64 minimumCapacity,
                                             unsigned char growForAppend,
                                             ts5_uptr selfRaw) {
  if ((selfRaw >> 62) == 0) {
    /* Native (flagged or unflagged): strip the flag bits in the low word. */
    return ts5_consumeNative(selfRaw & ~(ts5_uptr)7, bufferIsUnique,
                             minimumCapacity, growForAppend);
  }

  /* Non-native (bridged NSArray): capacity == count for Cocoa arrays. */
  {
    ts5_uptr obj = ts5_bridgeToObjC(selfRaw);
    ts5_i64 count = ts5_objcCount(obj);
    ts5_i64 newCapacity =
        ts5_growArrayCapacity(count, minimumCapacity, growForAppend);
    ts5_i64 requested = newCapacity > count ? newCapacity : count;
    ts5_uptr newBuffer;
    void **dst;
    ts5_i64 i;

    if (requested < 0)
      abort();
    newBuffer = ts5_allocateBuffer(requested, 0);
    dst = (void **)(newBuffer + TS5_OFF_ELEMENTS);
    /* bufferIsUnique cannot be true for a non-native buffer in valid
     * stdlib callers; copy semantics are correct either way here. */
    (void)bufferIsUnique;
    for (i = 0; i < count; i++) {
      ts5_uptr elem = ts5_objcObjectAt(obj, i);
      dst[i] = (void *)elem;
      ts5_elemRetain(elem);
    }
    ts5_writeI64(newBuffer, TS5_OFF_COUNT, count);
    objc_release((void *)obj); /* consume the bridged NSArray */
    return newBuffer;
  }
}

/* _ContiguousArrayBuffer._consumeAndCreateNew core: selfRaw is the bare
 * storage pointer (no BridgeStorage tagging on this type). */
ts5_uptr ts5_ContiguousArrayBuffer_consumeAndCreateNew(
    unsigned char bufferIsUnique, ts5_i64 minimumCapacity,
    unsigned char growForAppend, ts5_uptr selfRaw) {
  return ts5_consumeNative(selfRaw, bufferIsUnique, minimumCapacity,
                           growForAppend);
}

/* Array._createNewBuffer: mutating self arrives by address in x20.
 * Capture x20 before any call can clobber it. */
__attribute__((used)) void ts5_Sa_createNewBuffer(unsigned char bufferIsUnique,
                                                  ts5_i64 minimumCapacity,
                                                  unsigned char growForAppend) {
  ts5_uptr *bufferSlot;
  __asm__ volatile("mov %0, x20" : "=r"(bufferSlot));
  *bufferSlot = ts5_ArrayBuffer_consumeAndCreateNew(bufferIsUnique,
                                                    minimumCapacity,
                                                    growForAppend,
                                                    *bufferSlot);
}
