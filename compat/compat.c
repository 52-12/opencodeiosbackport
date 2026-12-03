#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>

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

const void *swift_getTypeByMangledNameInContext2(
    const char *s, size_t n, const void *ctx, const void *const *args) {
  return swift_getTypeByMangledNameInContext(s, n, ctx, args);
}
const void *swift_getTypeByMangledNameInContextInMetadataState2(
    size_t state, const char *s, size_t n, const void *ctx,
    const void *const *args) {
  return swift_getTypeByMangledNameInContextInMetadataState(state, s, n, ctx, args);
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
  return malloc(size ? size : 1);
}
bool swift_task_isCancelledWithFlags(const void *task, uint64_t flags) {
  (void)flags;
  return swift_task_isCancelled(task);
}
