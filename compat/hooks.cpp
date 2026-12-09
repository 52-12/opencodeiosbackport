// __swift57_hooks getTypeByMangledName hook (Phase 0: passthrough).
// Layouts replicated from swift-5.7-RELEASE headers:
//  - MetadataRequest: FlagSet<size_t> { size_t Bits } (8B trivial)
//  - StringRef: { const char *Data; size_t Length } (16B trivial)
//  - MetadataResponse: { const Metadata*; MetadataState(size_t) } (16B)
//  - TypeReferenceOwnership: { uint8_t Data } (1B)  -> TypeInfo 24B
//  - TypeLookupError: { void *Context; Callback Fn } (16B, non-trivial)
//  - TaggedUnion<TypeInfo, TypeLookupError>: Storage[24] + Kind u8 @24 = 32B
// Returned via sret under swiftcc (non-trivial, >16B).
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <functional>
#include <type_traits>

extern "C" int compat_logHookLine(const char *s, size_t n);
extern "C" const void *compat_resolveTyperefHook(const char *s, size_t n);

// Short alias for static-bind import name (payload slack is 8 bytes).
asm(".globl _1\n.set _1, _swift57hook_getTypeByMangledName\n");

namespace swift {
struct Metadata;
struct WitnessTable;
using SubstGenericParameterFn =
    std::function<const Metadata *(unsigned, unsigned)>;
using SubstDependentWitnessTableFn =
    std::function<const WitnessTable *(const Metadata *, unsigned)>;

struct MetadataRequest {
  size_t Bits;
};
struct StringRef57 {
  const char *Data;
  size_t Length;
};
struct MetadataResponse {
  const Metadata *Value;
  size_t State;
};
struct TypeReferenceOwnership {
  uint8_t Data;
};
struct TypeInfo {
  MetadataResponse Response;
  TypeReferenceOwnership ReferenceOwnership;
};
static_assert(sizeof(TypeInfo) == 24, "TypeInfo layout");
static_assert(std::is_trivially_copyable<TypeInfo>::value, "TypeInfo trivial");

struct TypeLookupErrorRepl {
  void *Context = nullptr;
  void *(*Fn)(void *, int, void *) = nullptr;
  TypeLookupErrorRepl() = default;
  TypeLookupErrorRepl(const TypeLookupErrorRepl &o) : Fn(o.Fn) {
    Context = Fn ? Fn(o.Context, 2 /*CopyContext*/, nullptr) : o.Context;
  }
  TypeLookupErrorRepl(TypeLookupErrorRepl &&o) noexcept
      : Context(o.Context), Fn(o.Fn) {
    o.Context = nullptr;
    o.Fn = nullptr;
  }
  ~TypeLookupErrorRepl() {
    if (Fn)
      Fn(Context, 3 /*DestroyContext*/, nullptr);
  }
  TypeLookupErrorRepl &operator=(const TypeLookupErrorRepl &o) {
    if (this == &o)
      return *this;
    if (Fn)
      Fn(Context, 3, nullptr);
    Fn = o.Fn;
    Context = Fn ? Fn(o.Context, 2, nullptr) : o.Context;
    return *this;
  }
  TypeLookupErrorRepl &operator=(TypeLookupErrorRepl &&o) noexcept {
    if (this == &o)
      return *this;
    if (Fn)
      Fn(Context, 3, nullptr);
    Context = o.Context;
    Fn = o.Fn;
    o.Context = nullptr;
    o.Fn = nullptr;
    return *this;
  }
};

// TaggedUnion<TypeInfo, TypeLookupError>: Storage (24B, align 8) + Kind@24.
struct TypeLookupErrorOrInfo {
  alignas(8) unsigned char Storage[24];
  uint8_t Kind; // 0 = TypeInfo, 1 = TypeLookupError
  TypeLookupErrorOrInfo() : Kind(1) {
    // Default like real TypeLookupErrorOr: error member. Storage left
    // uninitialized except a valid empty TypeLookupError.
    new (Storage) TypeLookupErrorRepl();
  }
  TypeLookupErrorOrInfo(const TypeLookupErrorOrInfo &o) : Kind(o.Kind) {
    if (Kind == 0) {
      std::memcpy(Storage, o.Storage, 24);
    } else {
      new (Storage) TypeLookupErrorRepl(
          *reinterpret_cast<const TypeLookupErrorRepl *>(o.Storage));
    }
  }
  TypeLookupErrorOrInfo(TypeLookupErrorOrInfo &&o) noexcept : Kind(o.Kind) {
    if (Kind == 0) {
      std::memcpy(Storage, o.Storage, 24);
    } else {
      new (Storage) TypeLookupErrorRepl(
          std::move(*reinterpret_cast<TypeLookupErrorRepl *>(o.Storage)));
    }
  }
  ~TypeLookupErrorOrInfo() {
    if (Kind == 1)
      reinterpret_cast<TypeLookupErrorRepl *>(Storage)
          ->~TypeLookupErrorRepl();
  }
  TypeLookupErrorOrInfo &operator=(const TypeLookupErrorOrInfo &o) {
    if (this == &o)
      return *this;
    if (Kind == 1)
      reinterpret_cast<TypeLookupErrorRepl *>(Storage)
          ->~TypeLookupErrorRepl();
    Kind = o.Kind;
    if (Kind == 0) {
      std::memcpy(Storage, o.Storage, 24);
    } else {
      new (Storage) TypeLookupErrorRepl(
          *reinterpret_cast<const TypeLookupErrorRepl *>(o.Storage));
    }
    return *this;
  }
  TypeLookupErrorOrInfo &operator=(TypeLookupErrorOrInfo &&o) noexcept {
    if (this == &o)
      return *this;
    if (Kind == 1)
      reinterpret_cast<TypeLookupErrorRepl *>(Storage)
          ->~TypeLookupErrorRepl();
    Kind = o.Kind;
    if (Kind == 0) {
      std::memcpy(Storage, o.Storage, 24);
    } else {
      new (Storage) TypeLookupErrorRepl(
          std::move(*reinterpret_cast<TypeLookupErrorRepl *>(o.Storage)));
    }
    return *this;
  }
  // Success-value constructor (TypeInfo member, kind 0).
  static TypeLookupErrorOrInfo success(const Metadata *meta) {
    TypeLookupErrorOrInfo r;
    r.Kind = 0;
    TypeInfo ti{};
    ti.Response.Value = meta;
    ti.Response.State = 0; // MetadataState::Complete
    ti.ReferenceOwnership.Data = 0; // strong
    std::memcpy(r.Storage, &ti, sizeof(ti));
    return r;
  }
};
static_assert(sizeof(TypeLookupErrorOrInfo) == 32, "TaggedUnion layout");
static_assert(offsetof(TypeLookupErrorOrInfo, Kind) == 24, "Kind offset");

using OriginalGetTypeByMangledName =
    TypeLookupErrorOrInfo (__attribute__((__swiftcall__)) *)(MetadataRequest,
                                                            StringRef57,
                                                            const void *const *,
                                                            SubstGenericParameterFn,
                                                            SubstDependentWitnessTableFn);
} // namespace swift

extern "C" {

// Phase 2: resolve main-executable records via compat decoder core
// (unifies metadata source for AG-internal callers); forward the rest.
__attribute__((__swiftcall__)) swift::TypeLookupErrorOrInfo
swift57hook_getTypeByMangledName(
    swift::MetadataRequest request, swift::StringRef57 typeName,
    const void *const *arguments,
    swift::SubstGenericParameterFn substGenericParam,
    swift::SubstDependentWitnessTableFn substWitnessTable,
    swift::OriginalGetTypeByMangledName originalImpl) {
  static thread_local int hkDepth = 0;
  if (hkDepth == 0 && typeName.Data && typeName.Length > 0 &&
      typeName.Length <= 65536) {
    hkDepth++;
    const swift::Metadata *meta =
        reinterpret_cast<const swift::Metadata *>(
            compat_resolveTyperefHook(typeName.Data, typeName.Length));
    hkDepth--;
    if (meta) {
      static volatile int hitLeft = 40;
      if (hitLeft > 0) {
        hitLeft--;
        char hbuf[64];
        int pos = 0;
        const char *tag = "HKGT2 hit\n";
        while (*tag)
          hbuf[pos++] = *tag++;
        compat_logHookLine(hbuf, (size_t)pos);
      }
      return swift::TypeLookupErrorOrInfo::success(meta);
    }
  }
  static volatile int left = 40;
  if (left > 0) {
    left--;
    char buf[256];
    // Minimal snprintf-free formatting via manual hex append.
    // (Use compat_logHookLine with a stack buffer filled by float-free code.)
    // Fallback simple: use __builtin_snprintf via <cstdio> would pull libc++
    // i/o; instead hand-roll with offsets.
    int pos = 0;
    const char *tag = "HKGT name=";
    while (*tag)
      buf[pos++] = *tag++;
    const uintptr_t v = reinterpret_cast<uintptr_t>(typeName.Data);
    const char *hexd = "0123456789abcdef";
    bool started = false;
    for (int s = 60; s >= 0; s -= 4) {
      int d = (v >> s) & 0xf;
      if (d || started || s == 0) {
        buf[pos++] = hexd[d];
        started = true;
      }
    }
    buf[pos++] = ' ';
    const char *tag2 = "len=";
    while (*tag2)
      buf[pos++] = *tag2++;
    size_t ln = typeName.Length;
    char tmp[24];
    int tl = 0;
    if (ln == 0)
      tmp[tl++] = '0';
    while (ln) {
      tmp[tl++] = char('0' + (ln % 10));
      ln /= 10;
    }
    while (tl)
      buf[pos++] = tmp[--tl];
    buf[pos++] = '\n';
    compat_logHookLine(buf, (size_t)pos);
    (void)request;
    (void)arguments;
    (void)substGenericParam;
    (void)substWitnessTable;
  }
  return originalImpl(request, typeName, arguments, substGenericParam,
                      substWitnessTable);
}

} // extern "C"
