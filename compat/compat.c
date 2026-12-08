#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <dlfcn.h>

extern const void *swift_getTypeByMangledNameInContext(
    const char *, size_t, const void *, const void *const *);
extern const void *swift_getTypeByMangledNameInContextInMetadataState(
    size_t, const char *, size_t, const void *, const void *const *);
extern const void *swift_getOpaqueTypeMetadata(
    size_t, const void *const *, const void *, size_t);
extern const void *swift_getOpaqueTypeConformance(
    const void *const *, const void *, size_t);
extern const void *swift_conformsToProtocol(const void *, const void *);
extern bool swift_task_isCancelled(const void *);

/* ---- typeref 0x0C ObjC-protocol symrefs ----------------------------------
 * Swift 6.0 typerefs can contain 0x0C symbolic references (ObjC protocol
 * nominals). The iOS 16.1 (5.7) demangler does not understand 0x0C and
 * returns null/garbage metadata for the whole type. For each such typeref
 * in the main binary we substitute a fully-expanded ASCII mangling
 * (decoded offline, see work/notes/typeref-research.md) and forward that
 * to the 5.7 entry point instead. Keyed by file offset from the main
 * executable's mach header (= VA - 0x100000000 for this binary). */
struct typeref_entry {
  uint32_t off;
  const char *ascii;
};
static const struct typeref_entry typeref_table[] = {
    /* (any UIAppearanceContainer).Type */
    {0x01c099e8u, "So21UIAppearanceContainerP_pXp"},
    /* Swift._ContiguousArrayStorage<(any UIAppearanceContainer).Type> */
    {0x01c099d6u, "s23_ContiguousArrayStorageCySo21UIAppearanceContainerP_pXpG"},
};

static const void *strip_pac(const void *p) {
  /* arm64 user addresses are < 2^48; PAC sits above that. */
  return (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
}

static const char *typeref_lookup(const char *s, size_t *out_len) {
  /* Module base containing the typeref record (the main executable).
   * _dyld_get_image_header(0) is NOT reliable here: under TrollStore /
   * Frida spawn, image 0 is not the OpenCode executable. */
  Dl_info info;
  if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &info) == 0 ||
      !info.dli_fbase)
    return NULL;
  uintptr_t off = (uintptr_t)s - (uintptr_t)info.dli_fbase;
  if (off > 0x7fffffffULL)
    return NULL;
  for (size_t i = 0; i < sizeof(typeref_table) / sizeof(typeref_table[0]); i++) {
    if (typeref_table[i].off == (uint32_t)off) {
      *out_len = strlen(typeref_table[i].ascii);
      return typeref_table[i].ascii;
    }
  }
  return NULL;
}

const void *swift_getTypeByMangledNameInContext2(
    const char *s, size_t n, const void *ctx, const void *const *args) {
  size_t an = n;
  const char *as = typeref_lookup(s, &an);
  if (as)
    return swift_getTypeByMangledNameInContext(as, an, strip_pac(ctx), args);
  return swift_getTypeByMangledNameInContext(s, n, strip_pac(ctx), args);
}
const void *swift_getTypeByMangledNameInContextInMetadataState2(
    size_t state, const char *s, size_t n, const void *ctx,
    const void *const *args) {
  size_t an = n;
  const char *as = typeref_lookup(s, &an);
  if (as)
    return swift_getTypeByMangledNameInContextInMetadataState(state, as, an, strip_pac(ctx), args);
  return swift_getTypeByMangledNameInContextInMetadataState(state, s, n, strip_pac(ctx), args);
}
const void *swift_getOpaqueTypeMetadata2(
    size_t req, const void *const *args, const void *desc, size_t idx) {
  return swift_getOpaqueTypeMetadata(req, args, desc, idx);
}
const void *swift_getOpaqueTypeConformance2(
    const void *const *args, const void *desc, size_t idx) {
  return swift_getOpaqueTypeConformance(args, desc, idx);
}
const void *swift_conformsToProtocol2(const void *type, const void *proto) {
  return swift_conformsToProtocol(type, proto);
}
void swift_willThrowTypedImpl(void *value, const void *type, const void *conf) {
  (void)value; (void)type; (void)conf;
}
void *swift_coroFrameAlloc(size_t size, uint64_t typeId) {
  (void)typeId;
  return calloc(1, size ? size : 1);
}
bool swift_task_isCancelledWithFlags(const void *task, uint64_t flags) {
  (void)flags;
  return swift_task_isCancelled(task);
}
