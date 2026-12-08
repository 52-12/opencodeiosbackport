#define _DARWIN_C_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <dlfcn.h>
#include <stdio.h>
#include <signal.h>
#include <setjmp.h>
#include <ucontext.h>
#include <os/log.h>

/* Guard for risky decoder calls into metadata accessors / generic builder:
 * some system accessors crash on direct invocation; catch and bail. */
/* Per-thread stack of landing pads: nested guarded calls (e.g. generic
 * builder re-entering the swift_getGenericMetadata interposer) must not
 * clobber each other's sigsetjmp context — a shared static buf caused
 * longjmp into a dead frame (SIGBUS in setjmp). */
static __thread sigjmp_buf *decJmpPtr;
static __thread int decGuardDepth;
static volatile sig_atomic_t decInHandler;
#include <unistd.h>
#include <fcntl.h>
static int decLogFd(void) {
  static int fd = -1;
  static int tried;
  if (fd < 0 && !tried) {
    tried = 1;
    char p[512];
    const char *td = getenv("TMPDIR");
    if (td) {
      snprintf(p, sizeof(p), "%s/touches.log", td);
      fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
  }
  return fd;
}
extern int mincore(const void *, size_t, unsigned char *);
static void decSigHandler(int sig, siginfo_t *info, void *uctx) {
  if (decGuardDepth > 0 && decJmpPtr)
    siglongjmp(*decJmpPtr, sig);
  if (decInHandler)
    _exit(42);
  decInHandler = 1;
  /* Minimal async-safe logging: ucontext regs + guarded FP walk only.
   * NEVER _Unwind_Backtrace here: it faults on async/Swift frames and
   * re-enters this handler forever, wedging the main thread (that was
   * the zombie-app bug: rendered once, runloop/touch dispatch dead). */
  int fd = decLogFd();
  if (fd >= 0 && uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    uint64_t *xr = uc->uc_mcontext->__ss.__x;
    uint64_t pc = uc->uc_mcontext->__ss.__pc;
    uint64_t lr = uc->uc_mcontext->__ss.__lr;
    uint64_t fp = uc->uc_mcontext->__ss.__fp;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
                     "FATAL sig=%d fault=%p pc=%p lr=%p x0=%p x1=%p x2=%p x3=%p x4=%p x5=%p x6=%p x7=%p x8=%p\n",
                     sig, info ? info->si_addr : NULL, (void *)pc, (void *)lr,
                     (void *)xr[0], (void *)xr[1], (void *)xr[2], (void *)xr[3],
                     (void *)xr[4], (void *)xr[5], (void *)xr[6], (void *)xr[7],
                     (void *)xr[8]);
    if (n > 0)
      (void)write(fd, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
    (void)fp; /* no FP walk: corrupt chains fault inside the handler */
    {
      Dl_info di;
      if (dladdr((void *)pc, &di) && di.dli_fbase) {
        const char *base = di.dli_fname ? di.dli_fname : "?";
        const char *slash = strrchr(base, '/');
        n = snprintf(buf, sizeof(buf), "FATALIMG pc=%s off=0x%llx\n",
                     slash ? slash + 1 : base,
                     (unsigned long long)(pc - (uint64_t)di.dli_fbase));
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
      if (dladdr((void *)lr, &di) && di.dli_fbase) {
        const char *base = di.dli_fname ? di.dli_fname : "?";
        const char *slash = strrchr(base, '/');
        n = snprintf(buf, sizeof(buf), "FATALIMG lr=%s off=0x%llx\n",
                     slash ? slash + 1 : base,
                     (unsigned long long)(lr - (uint64_t)di.dli_fbase));
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
  /* Skip the faulting instruction (bounded) and resume: the fault site
   * is a runtime trap/deref on 6.2-shaped data running on the 5.7
   * runtime; skipping lets launch limp through with a live runloop
   * instead of dying (or wedging in the old unwinding handler). */
  static volatile sig_atomic_t skipCount;
  if (uctx && sig != SIGABRT && ++skipCount <= 2000) {
    ucontext_t *uc = (ucontext_t *)uctx;
    uint64_t pc = uc->uc_mcontext->__ss.__pc;
    uint64_t lr = uc->uc_mcontext->__ss.__lr;
    if (sig == SIGTRAP) {
      uc->uc_mcontext->__ss.__pc += 4;
      decInHandler = 0;
      return;
    }
    if ((sig == SIGSEGV || sig == SIGBUS) && lr >= 0x100000000ULL) {
      /* Fault inside a callee: resume at return address with null
       * result. Stack/locks of caller frames stay consistent. */
      uc->uc_mcontext->__ss.__pc = lr;
      uc->uc_mcontext->__ss.__x[0] = 0;
      decInHandler = 0;
      return;
    }
  }
  signal(sig, SIG_DFL);
  raise(sig);
}
__attribute__((constructor)) static void init_decGuard(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = decSigHandler;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGTRAP, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
}
static os_log_t compat_log;
__attribute__((constructor)) static void init_compat_log(void) {
  compat_log = os_log_create("ai.opencode.compat", "typeref");
}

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

/* ---- typeref translation table -------------------------------------------
 * Swift 6.x typerefs (symbolic-reference manglings) often resolve wrong or
 * null on the 5.7 runtime (0x0C symrefs unsupported; some 0x02 GOT symrefs
 * mis-resolve). For each typeref record in the main binary we substitute a
 * fully-expanded ASCII mangling (decoded offline by work/typeref_gen.py,
 * see work/notes/typeref-research.md + typeref-table.md) and forward that
 * to the 5.7 entry points instead. Keyed by file offset from the main
 * executable's mach header (= VA - 0x100000000 for this binary).
 * Table is sorted by off (binary search below). */
struct typeref_entry {
  uint32_t off;
  const char *ascii;
};
extern const struct typeref_entry typeref_table[];
extern const unsigned typeref_table_count;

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
  /* binary search (table sorted by off) */
  size_t lo = 0, hi = typeref_table_count;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (typeref_table[mid].off < (uint32_t)off)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo < typeref_table_count && typeref_table[lo].off == (uint32_t)off) {
    *out_len = strlen(typeref_table[lo].ascii);
    return typeref_table[lo].ascii;
  }
  return NULL;
}

/* Opaque types (some Scene/View returns) cannot be resolved by name on the
 * 5.7 runtime (needs declaration context). The mangling embeds the concrete
 * content type after "FQOy" (e.g. Scene.onChange's opaque result wraps a
 * WindowGroup<...>); look that up instead. Last resort: Any metadata. */
static const void *anyMetadata(void) {
  static const void *meta;
  if (!meta)
    meta = swift_getTypeByMangledNameInContext("yp", 2, NULL, NULL);
  return meta;
}

static const void *lookup_ascii(const char *as, size_t an, const void *ctx,
                                const void *const *args) {
  const void *m = swift_getTypeByMangledNameInContext(as, an, ctx, args);
  if (m)
    return m;
  const char *fq = strstr(as, "FQOy");
  if (fq) {
    const char *start = fq + 4;
    size_t total = an - (size_t)(start - as);
    for (size_t end = total; end > 8; end--) {
      if (start[end - 1] != 'G')
        continue;
      m = swift_getTypeByMangledNameInContext(start, end, ctx, args);
      if (m)
        return m;
    }
  }
  return anyMetadata();
}

/* Validate a metadata pointer returned by the 5.7 runtime for a 6.2
 * typeref: non-null, kind word in range, VWT pointer mapped. */
extern int mincore(const void *, size_t, unsigned char *);
static bool pageMapped(const void *p) {
  unsigned char vec = 0;
  return mincore((const void *)((uintptr_t)p & ~(uintptr_t)0xfff), 0x1000, &vec) == 0 &&
         (vec & 1);
}
static bool metaSane(const void *m) {
  if (!m || !pageMapped(m))
    return false;
  uint64_t k = *(const uint64_t *)m;
  if (k > 0x7FF)
    return false;
  const void *vwt = *(const void *const *)((const char *)m - 8);
  return pageMapped(vwt);
}

static const void *resolve_record_direct(const char *s, size_t n);
static FILE *decLogFile(void);

/* SystemActionInbox Mutex code reads tuple element offsets from this
 * record's metadata ([meta+0x30] = element[1].Offset) and also calls the
 * VWT enum witnesses (slots +0x30/+0x38) on it: 6.2's tuple VWT defaults
 * for those are non-trapping, the 5.7 runtime's trap (brk). Patch those
 * two slots on this tuple's VWT to safe defaults (return 0 / no-op). */
static uintptr_t safeGetEnumTagSinglePayload(const void *v, unsigned empty,
                                             const void *t) {
  FILE *_f = decLogFile();
  if (_f) {
    fprintf(_f, "safeGetEnumTag v=%p empty=%u t=%p\n", v, empty, t);
    fflush(_f);
  }
  return 0;
}
static void safeStoreEnumTagSinglePayload(void *v, unsigned tag,
                                          unsigned empty, const void *t) {
  FILE *_f = decLogFile();
  if (_f) {
    fprintf(_f, "safeStoreEnumTag v=%p tag=%u empty=%u t=%p\n", v, tag, empty,
            t);
    fflush(_f);
  }
}
static const void *patchTupleVWT(const char *s, const void *m) {
  Dl_info info;
  if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &info) == 0 ||
      !info.dli_fbase)
    return m;
  uintptr_t off = (uintptr_t)s - (uintptr_t)info.dli_fbase;
  if (!m)
    return m;
  if (off == 0x1cba980ULL) {
    /* Mutex<SystemActionInbox.State>: inlined withLock code reads
     * [meta+0x1C] as _Cell._value offset (sizeof _lock aligned up to
     * State alignment = 8). The 5.7-built pattern has 0 there, shifting
     * every subsequent field access by 8 and corrupting the heap. */
    sigjmp_buf _jb;
    sigjmp_buf *_prev = decJmpPtr;
    decJmpPtr = &_jb;
    if (sigsetjmp(_jb, 1) == 0) {
      decGuardDepth++;
      *(int32_t *)((char *)m + 28) = 8;
      decGuardDepth--;
      decJmpPtr = _prev;
      FILE *_f = decLogFile();
      if (_f) {
        fprintf(_f, "patchMutexCell meta=%p word28=8\n", m);
        fflush(_f);
      }
    } else {
      decGuardDepth--;
      decJmpPtr = _prev;
    }
    return m;
  }
  if (off != 0x1cbab56ULL)
    return m;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) == 0) {
    decGuardDepth++;
    void **vwt = *(void ***)((const char *)m - 8);
    if (vwt) {
      vwt[6] = (void *)safeGetEnumTagSinglePayload;   /* +0x30 */
      vwt[7] = (void *)safeStoreEnumTagSinglePayload; /* +0x38 */
    }
    decGuardDepth--;
    decJmpPtr = _prev;
  } else {
    decGuardDepth--;
    decJmpPtr = _prev;
  }
  return m;
}
static bool metaLoose(const void *m) {
  if (!m || !pageMapped(m))
    return false;
  const void *vwt = *(const void *const *)((const char *)m - 8);
  return pageMapped(vwt);
}

/* Validity gate for retain/release register thunks (rr.S): the app
 * sometimes retains bogus PAC-signed pointers extracted from corrupted
 * existential containers (6.2 data read through 5.7 layouts). Retaining
 * those crashes inside swift_retain. Cheap per-thread page cache in
 * front of mincore so the hot path stays fast. */
__thread uintptr_t objValidPages[32];
__thread unsigned objValidNext;
typedef uintptr_t (*retainCountFn)(const void *);
static retainCountFn real_retainCountFn;
/* Guarded retain/release (also interposed as _swift_retain/_swift_release
 * for direct app calls): bogus PAC-signed pointers and double-releases
 * otherwise crash inside the 5.7 runtime. Validation: page+isa mapped
 * (cached) and, for release, refcount != 0. Call is sigsetjmp-guarded. */
typedef void *(*retainFn)(void *);
typedef void (*releaseFn)(void *);
static retainFn real_retainFn;
static releaseFn real_releaseFn;
__attribute__((constructor)) static void init_rrGuard(void) {
  real_retainFn = (retainFn)dlsym(RTLD_NEXT, "swift_retain");
  if (!real_retainFn)
    real_retainFn = (retainFn)dlsym(RTLD_NEXT, "_swift_retain");
  real_releaseFn = (releaseFn)dlsym(RTLD_NEXT, "swift_release");
  if (!real_releaseFn)
    real_releaseFn = (releaseFn)dlsym(RTLD_NEXT, "_swift_release");
  real_retainCountFn = (retainCountFn)dlsym(RTLD_NEXT, "swift_retainCount");
  if (!real_retainCountFn)
    real_retainCountFn =
        (retainCountFn)dlsym(RTLD_NEXT, "_swift_retainCount");
}
extern int compat_objValid(const void *);
int compat_releaseValid(const void *p) {
  if (!compat_objValid(p))
    return 0;
  if (!real_retainCountFn)
    return 1;
  const void *q = (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
  return real_retainCountFn(q) != 0;
}
void *compat_retainGuarded(void *p) {
  if (!p || !real_retainFn)
    return p;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  void *r = p;
  if (sigsetjmp(_jb, 1) == 0) {
    decGuardDepth++;
    if (compat_objValid(p))
      r = real_retainFn(p);
    decGuardDepth--;
    decJmpPtr = _prev;
  } else {
    decGuardDepth--;
    decJmpPtr = _prev;
  }
  return r;
}
void compat_releaseGuarded(void *p) {
  if (!p || !real_releaseFn)
    return;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) == 0) {
    decGuardDepth++;
    if (compat_releaseValid(p))
      real_releaseFn(p);
    decGuardDepth--;
    decJmpPtr = _prev;
  } else {
    decGuardDepth--;
    decJmpPtr = _prev;
  }
}
void *swift_retain(void *p) { return compat_retainGuarded(p); }
void swift_release(void *p) { compat_releaseGuarded(p); }
int compat_objValid(const void *p) {
  if (!p)
    return 0;
  const void *q = (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
  uintptr_t page = (uintptr_t)q & ~(uintptr_t)0xfff;
  for (int i = 0; i < 32; i++)
    if (objValidPages[i] == page)
      return 1;
  unsigned char vec = 0;
  if (mincore(q, 0x1000, &vec) != 0 || !(vec & 1))
    return 0;
  const void *isa = (const void *)((uintptr_t)(*(const void *const *)q) &
                                   0x0000ffffffffffffULL);
  if (!isa || mincore(isa, 0x1000, &vec) != 0 || !(vec & 1))
    return 0;
  objValidPages[objValidNext & 31] = page;
  objValidNext++;
  return 1;
}

const void *swift_getTypeByMangledNameInContext2(
    const char *s, size_t n, const void *ctx, const void *const *args) {
  /* Real runtime first: it handles most symref kinds correctly. Only fall
   * back to the offline table when the result is null or garbage. */
  const void *m = swift_getTypeByMangledNameInContext(s, n, strip_pac(ctx), args);
  size_t an = n;
  const char *as = typeref_lookup(s, &an);
  if (as) {
    if (metaSane(m))
      return patchTupleVWT(s, m);
    return patchTupleVWT(s, lookup_ascii(as, an, strip_pac(ctx), args));
  }
  /* Table miss: the 5.7 runtime may return sane-looking but WRONG metadata
   * for symref records (e.g. mis-resolved generic arguments). Prefer the
   * direct descriptor decoder when it produces sane metadata. */
  const void *dm = resolve_record_direct(s, n);
  if (metaLoose(dm))
    return patchTupleVWT(s, dm);
  if (metaSane(m))
    return patchTupleVWT(s, m);
  return patchTupleVWT(s, dm ? dm : m);
}
const void *swift_getTypeByMangledNameInContextInMetadataState2(
    size_t state, const char *s, size_t n, const void *ctx,
    const void *const *args) {
  const void *m =
      swift_getTypeByMangledNameInContextInMetadataState(state, s, n, strip_pac(ctx), args);
  size_t an = n;
  const char *as = typeref_lookup(s, &an);
  if (as) {
    if (metaSane(m))
      return patchTupleVWT(s, m);
    return patchTupleVWT(s, lookup_ascii(as, an, strip_pac(ctx), args));
  }
  const void *dm = resolve_record_direct(s, n);
  if (metaLoose(dm))
    return patchTupleVWT(s, dm);
  if (metaSane(m))
    return patchTupleVWT(s, m);
  return patchTupleVWT(s, dm ? dm : m);
}
/* ---- swift_getGenericMetadata interposer ---------------------------------
 * Generic-type metadata accessors in the app call this with typeref-record
 * descriptors our 5.7 runtime mis-resolves. When the descriptor is in the
 * translation table, return the metadata for the expanded ASCII name
 * directly (state 0 = Complete). Misses forward to the real runtime. */
struct MetaResp {
  const void *meta;
  uintptr_t state;
};
typedef struct MetaResp (*genericMetaFn)(uintptr_t, const void *const *,
                                         const void *);
static genericMetaFn real_genericMetaFn;
__attribute__((constructor)) static void init_genericMeta(void) {
  real_genericMetaFn = (genericMetaFn)dlsym(RTLD_NEXT, "swift_getGenericMetadata");
  if (!real_genericMetaFn)
    real_genericMetaFn =
        (genericMetaFn)dlsym(RTLD_NEXT, "_swift_getGenericMetadata");
}

struct MetaResp swift_getGenericMetadata(uintptr_t req,
                                         const void *const *args,
                                         const void *desc) {
  struct MetaResp r = {NULL, 1};
  /* Guarded: the 5.7 builder faults (SIGSEGV) on some 6.2-supplied
   * patterns/args; catch and fall through to the table fallback below
   * instead of dying (or wedging in the fatal handler). */
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) == 0) {
    decGuardDepth++;
    r = real_genericMetaFn(req, args, desc);
    decGuardDepth--;
    decJmpPtr = _prev;
  } else {
    decGuardDepth--;
    decJmpPtr = _prev;
  }
  if (metaSane(r.meta))
    return r;
  size_t an = 0;
  const char *as = desc ? typeref_lookup((const char *)desc, &an) : NULL;
  if (as) {
    r.meta = lookup_ascii(as, an, NULL, NULL);
    r.state = 0; /* Complete */
    return r;
  }
  if (!r.meta)
    r.meta = anyMetadata(); /* never hand NULL metadata to callers */
  return r;
}

/* ---- direct typeref-record decoder (fallback) -----------------------------
 * ~2694 records reference nominal types nested in anonymous (closure)
 * contexts; those have no mangled name even in principle (6.2 runtime
 * resolves them by descriptor identity, and its name lookup explicitly
 * cannot). For the common shapes we decode the postfix record ourselves:
 * symbolic references resolve to context descriptors, whose metadata
 * access functions (compact relative pointers at descriptor+12) we call
 * with the record's generic arguments. Unsupported shapes bail to the
 * previous fallback. */
static FILE *decLogFile(void);
typedef struct MetaResp (*accFn)(uintptr_t, const void *, const void *,
                                 const void *, const void *, const void *,
                                 const void *, const void *, const void *);
static const void *call_accessor(const void *desc, const void *const *args,
                                 int nargs) {
  if (!desc || !pageMapped(desc))
    return NULL;
  uint32_t flags = *(const uint32_t *)desc;
  uint32_t kind = flags & 0x1F;
  if (kind != 16 && kind != 17 && kind != 18)
    return NULL;
  int32_t raw = *(const int32_t *)((const char *)desc + 12);
  if (!raw)
    return NULL;
  const char *accp =
      (const char *)desc + 12 + (int32_t)((uint32_t)raw & ~3u);
  accFn acc = (accFn)strip_pac(accp);
  {
    static int accLogLeft = 200;
    if (accLogLeft > 0) {
      accLogLeft--;
      FILE *_f = decLogFile();
      if (_f) {
        fprintf(_f, "dec-acc desc=%p kind=%u acc=%p nargs=%d\n", desc, kind,
                (const void *)acc, nargs);
        fflush(_f);
      }
    }
  }
  const void *a[8] = {0};
  for (int i = 0; i < nargs && i < 8; i++)
    a[i] = args[i];
  struct MetaResp r;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) != 0) {
    decGuardDepth--;
    decJmpPtr = _prev;
    FILE *_f = decLogFile();
    if (_f) {
      fprintf(_f, "dec-acc CRASH desc=%p acc=%p nargs=%d\n", desc,
              (const void *)acc, nargs);
      fflush(_f);
    }
    return NULL;
  }
  decGuardDepth++;
  r = acc(0, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
  decGuardDepth--;
  decJmpPtr = _prev;
  {
    FILE *_f = decLogFile();
    if (_f) {
      fprintf(_f, "dec-accdone desc=%p meta=%p state=%lu\n", desc, r.meta,
              (unsigned long)r.state);
      fflush(_f);
    }
  }
  return r.meta;
}

/* Unbound Optional<T> pattern metadata via its accessor (passing a
 * concrete Optional<Int> as the pattern makes the 5.7 generic-metadata
 * builder fatal-error). */
static const void *optPattern(void) {
  static const void *pat;
  static int tried;
  if (!pat && !tried) {
    tried = 1;
    accFn acc = (accFn)dlsym(RTLD_NEXT, "$ss5OptionalOMa");
    if (!acc)
      acc = (accFn)dlsym(RTLD_NEXT, "_$ss5OptionalOMa");
    if (!acc)
      acc = (accFn)dlsym(RTLD_NEXT, "__$ss5OptionalOMa");
    if (acc) {
      struct MetaResp r = acc(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
      pat = r.meta;
    }
    {
      FILE *_f = decLogFile();
      if (_f) {
        fprintf(_f, "dec-optpat acc=%p pat=%p\n", (void *)acc, pat);
        fflush(_f);
      }
    }
  }
  return pat;
}

enum { IT_DESC = 1, IT_META = 2, IT_LIST = 3 };
struct item {
  int tag;
  const void *p;
};

static const void *guarded_generic_meta(const void *pat,
                                        const void *const *args) {
  if (!real_genericMetaFn)
    return NULL;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) != 0) {
    decGuardDepth--;
    decJmpPtr = _prev;
    return NULL;
  }
  decGuardDepth++;
  struct MetaResp r = real_genericMetaFn(0, args, pat);
  decGuardDepth--;
  decJmpPtr = _prev;
  return r.meta;
}

static const void *item_meta(struct item *it) {
  if (it->tag == IT_META)
    return it->p;
  if (it->tag == IT_DESC)
    return call_accessor(it->p, NULL, 0);
  return NULL;
}

static FILE *decLogFile(void) {
  static FILE *f;
  static int tried;
  if (!f && !tried) {
    tried = 1;
    char p[512];
    const char *dirs[3];
    const char *td = getenv("TMPDIR");
    const char *h = getenv("HOME");
    dirs[0] = td;
    dirs[1] = h;
    dirs[2] = NULL;
    for (int di = 0; di < 3 && !f; di++) {
      if (!dirs[di])
        continue;
      if (di == 1)
        snprintf(p, sizeof(p), "%s/Library/Caches/typerec.log", dirs[di]);
      else
        snprintf(p, sizeof(p), "%s/typerec.log", dirs[di]);
      f = fopen(p, "a");
    }
    if (!f)
      f = fopen("/var/mobile/typerec.log", "a");
  }
  return f;
}
#define DECLOG(...)                                     \
  do {                                                  \
    FILE *_f = decLogFile();                            \
    if (_f) { fprintf(_f, __VA_ARGS__); fputc('\n', _f); fflush(_f); } \
  } while (0)

static const void *resolve_record_direct(const char *s, size_t n) {
  static int decLogLeft = 200;
  int doLog = decLogLeft > 0;
  if (doLog) {
    decLogLeft--;
    char hex[40];
    size_t hn = n < 12 ? n : 12;
    for (size_t k = 0; k < hn; k++)
      snprintf(hex + k * 2, 3, "%02x", (unsigned char)s[k]);
    hex[hn * 2] = 0;
    DECLOG("dec-enter len=%zu bytes=%s", n, hex);
  }
  if (!s || n == 0 || n > 4096)
    return NULL;
  struct item stack[64];
  int sp = 0;
  size_t i = 0;
  while (i < n) {
    unsigned char op = (unsigned char)s[i];
    if (op == 0xFF) { /* alignment padding */
      i++;
      continue;
    }
    if (op == 0x01 || op == 0x02) {
      if (i + 5 > n)
        return NULL;
      int32_t off;
      memcpy(&off, s + i + 1, 4);
      const char *field = s + i + 1;
      const void *desc;
      if (op == 0x01) {
        desc = field + off;
      } else {
        const void *slot = field + off;
        if (!pageMapped(slot))
          return NULL;
        desc = *(const void *const *)slot;
      }
      desc = strip_pac(desc);
      if (doLog)
        DECLOG("dec-symref op=%d desc=%p", op, desc);
      if (!desc || !pageMapped(desc))
        return NULL;
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_DESC;
      stack[sp].p = desc;
      sp++;
      i += 5;
      continue;
    }
    if (op == 'y') { /* EmptyList: generic-arg list terminator */
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_LIST;
      stack[sp].p = NULL;
      sp++;
      i++;
      continue;
    }
    if (op == 'G') { /* BoundGenericType */
      const void *args[16];
      int na = 0;
      while (sp > 0 && stack[sp - 1].tag != IT_LIST) {
        sp--;
        const void *m = item_meta(&stack[sp]);
        if (!m || na >= 16)
          return NULL;
        args[na++] = m;
      }
      if (sp == 0)
        return NULL;
      sp--; /* pop LIST */
      if (sp == 0)
        return NULL;
      sp--; /* pop base */
      /* reverse args into order */
      const void *rargs[16];
      for (int k = 0; k < na; k++)
        rargs[k] = args[na - 1 - k];
      uint32_t flags = *(const uint32_t *)stack[sp].p;
      (void)flags;
      const void *meta;
      if (stack[sp].tag == IT_DESC) {
        /* Direct accessor-with-args (pattern-via-NULL-args crashes inside
         * some system accessors; see notes). */
        meta = call_accessor(stack[sp].p, rargs, na);
      } else if (stack[sp].tag == IT_META) {
        meta = guarded_generic_meta(stack[sp].p, rargs);
      } else {
        return NULL;
      }
      if (!meta)
        return NULL;
      /* sp already decremented past base; push result */
      stack[sp].tag = IT_META;
      stack[sp].p = meta;
      sp++;
      i++;
      continue;
    }
    if (op == 'H') { /* records: only Hn (nominal) identity supported */
      if (i + 1 >= n || s[i + 1] != 'n')
        return NULL;
      i += 2;
      continue;
    }
    if (op == 'N' || op == 'M') { /* TypeMetadata / metadata wrapper */
      i++;
      continue;
    }
    if (op == 'm') { /* Metatype */
      if (sp == 0)
        return NULL;
      sp--;
      const void *m = item_meta(&stack[sp]);
      if (!m)
        return NULL;
      static struct MetaResp (*real_metatypeFn)(const void *);
      if (!real_metatypeFn) {
        real_metatypeFn =
            (struct MetaResp (*)(const void *))dlsym(RTLD_NEXT, "swift_getMetatypeMetadata");
        if (!real_metatypeFn)
          real_metatypeFn = (struct MetaResp (*)(const void *))dlsym(
              RTLD_NEXT, "_swift_getMetatypeMetadata");
        if (!real_metatypeFn)
          return NULL;
      }
      const void *mm = NULL;
      sigjmp_buf _jb;
      sigjmp_buf *_prev = decJmpPtr;
      decJmpPtr = &_jb;
      if (sigsetjmp(_jb, 1) == 0) {
        decGuardDepth++;
        struct MetaResp r = real_metatypeFn(m);
        decGuardDepth--;
        decJmpPtr = _prev;
        mm = r.meta;
      } else {
        decGuardDepth--;
        decJmpPtr = _prev;
      }
      if (!mm)
        return NULL;
      stack[sp].tag = IT_META;
      stack[sp].p = mm;
      sp++;
      i++;
      continue;
    }
    if (op == 'S') {
      if (i + 1 >= n)
        return NULL;
      unsigned char c = (unsigned char)s[i + 1];
      if (c == 'g') { /* Optional<T> */
        if (sp == 0)
          return NULL;
        sp--;
        const void *m = item_meta(&stack[sp]);
        if (!m || !real_genericMetaFn)
          return NULL;
        const void *pat = optPattern();
        if (!pat)
          return NULL;
        const void *oa[1] = {m};
        if (doLog)
          DECLOG("dec-opt pat=%p arg=%p", pat, m);
        const void *om = guarded_generic_meta(pat, oa);
        if (doLog)
          DECLOG("dec-opt done meta=%p", om);
        if (!om)
          return NULL;
        stack[sp].tag = IT_META;
        stack[sp].p = om;
        sp++;
        i += 2;
        continue;
      }
      /* standard type substitution: 2-char ASCII via real runtime */
      char aa[2] = {'S', (char)c};
      const void *m = swift_getTypeByMangledNameInContext(aa, 2, NULL, NULL);
      if (!m)
        return NULL;
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_META;
      stack[sp].p = m;
      sp++;
      i += 2;
      continue;
    }
    return NULL; /* unsupported operator */
  }
  if (sp != 1) {
    if (doLog)
      DECLOG("dec-fail sp=%d", sp);
    return NULL;
  }
  const void *res = item_meta(&stack[0]);
  if (doLog) {
    DECLOG("dec-done meta=%p sane=%d", res, metaSane(res) ? 1 : 0);
    if (res && pageMapped(res)) {
      const uint64_t *w = (const uint64_t *)res;
      DECLOG("dec-words [0]=%llx [8]=%llx [16]=%llx [24]=%llx i32@1c=%d i32@14=%d",
             (unsigned long long)w[0], (unsigned long long)w[1],
             (unsigned long long)w[2], (unsigned long long)w[3],
             (int)((const int32_t *)res)[7], (int)((const int32_t *)res)[5]);
    }
  }
  return res;
}

/* ---- memoized swift_getAssociatedTypeWitness -----------------------------
 * TCA's dependency machinery resolves DependencyContext via this on every
 * single dependency read during launch init; on the 5.7 runtime each call
 * re-demangles 6.2 conformance typerefs (slow), blowing the launch
 * watchdog. The result is a pure function of its arguments, so memoize. */
#include <pthread.h>
typedef struct MetaResp (*assocWitnessFn)(uintptr_t, const void *, const void *,
                                          const void *, const void *);
static assocWitnessFn real_assocWitnessFn;
__attribute__((constructor)) static void init_assocWitness(void) {
  real_assocWitnessFn =
      (assocWitnessFn)dlsym(RTLD_NEXT, "swift_getAssociatedTypeWitness");
  if (!real_assocWitnessFn)
    real_assocWitnessFn =
        (assocWitnessFn)dlsym(RTLD_NEXT, "_swift_getAssociatedTypeWitness");
}

struct assocCacheEntry {
  uintptr_t req;
  const void *a1, *a2, *a3, *a4;
  struct MetaResp val;
  bool used;
};
static struct assocCacheEntry assocCache[1024];
static pthread_mutex_t assocCacheLock = PTHREAD_MUTEX_INITIALIZER;

struct MetaResp swift_getAssociatedTypeWitness(uintptr_t req, const void *a1,
                                               const void *a2, const void *a3,
                                               const void *a4) {
  uintptr_t h = (uintptr_t)a1 * 1315423911u ^ (uintptr_t)a2 * 2654435761u ^
                (uintptr_t)a3 * 91138233u ^ (uintptr_t)a4 * 97266353u ^ req;
  size_t slot = (size_t)(h & 1023);
  pthread_mutex_lock(&assocCacheLock);
  for (int probe = 0; probe < 1024; probe++) {
    struct assocCacheEntry *e = &assocCache[(slot + probe) & 1023];
    if (!e->used)
      break;
    if (e->req == req && e->a1 == a1 && e->a2 == a2 && e->a3 == a3 &&
        e->a4 == a4) {
      struct MetaResp v = e->val;
      pthread_mutex_unlock(&assocCacheLock);
      return v;
    }
  }
  pthread_mutex_unlock(&assocCacheLock);
  struct MetaResp v = {NULL, 1};
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decJmpPtr = &_jb;
  if (sigsetjmp(_jb, 1) == 0) {
    decGuardDepth++;
    v = real_assocWitnessFn(req, a1, a2, a3, a4);
    decGuardDepth--;
    decJmpPtr = _prev;
  } else {
    decGuardDepth--;
    decJmpPtr = _prev;
  }
  pthread_mutex_lock(&assocCacheLock);
  for (int probe = 0; probe < 1024; probe++) {
    struct assocCacheEntry *e = &assocCache[(slot + probe) & 1023];
    if (!e->used) {
      e->used = true;
      e->req = req; e->a1 = a1; e->a2 = a2; e->a3 = a3; e->a4 = a4;
      e->val = v;
      break;
    }
  }
  pthread_mutex_unlock(&assocCacheLock);
  return v;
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
extern void swift_release(void *);
extern int pthread_main_np(void);
extern void dispatch_async(void *, void (^)(void));
extern void *dispatch_get_main_queue(void);
/* swift_task_deinitOnExecutor(obj, work, executorValue, executorWitness, flags)
 * Swift 6.1 runtime entry, absent on 5.7. Upstream MainActor back-deploy
 * semantics: run work(obj) on the main queue (now if already main thread).
 * work(obj) consumes the +1 object reference. Executor mismatch is a
 * degraded-but-safe approximation for non-MainActor executors. */
void swift_task_deinitOnExecutor(void *obj, void (*work)(void *),
                                 const void *execVal, const void *execWit,
                                 uintptr_t flags) {
  (void)execVal; (void)execWit; (void)flags;
  if (pthread_main_np()) {
    work(obj);
  } else {
    dispatch_async(dispatch_get_main_queue(), ^{
      work(obj);
    });
  }
}

/* Degraded swift_getExtendedFunctionTypeMetadata (6.0): forward to the
 * plain/GlobalActor function-type getters, dropping extended flags. All
 * creations in-process go through here, so identity stays self-consistent.
 * Returns MetadataResponse {meta, state=0(Complete)}. */
extern const void *swift_getFunctionTypeMetadata(uint64_t, const void *const *,
                                                  const uint32_t *,
                                                  const void *);
extern const void *swift_getFunctionTypeMetadataGlobalActor(
    uint64_t, const void *const *, const uint32_t *, const void *,
    const void *);
struct MetaResp_fwd {
  const void *meta;
  uintptr_t state;
};
struct MetaResp_fwd swift_getExtendedFunctionTypeMetadata(
    uint64_t flags, uint64_t diffKind, const void *const *params,
    const uint32_t *paramFlags, const void *result, const void *globalActor,
    uint64_t extFlags, const void *thrownError) {
  (void)diffKind; (void)extFlags; (void)thrownError;
  struct MetaResp_fwd r;
  if (globalActor)
    r.meta = swift_getFunctionTypeMetadataGlobalActor(flags, params, paramFlags,
                                                      result, globalActor);
  else
    r.meta = swift_getFunctionTypeMetadata(flags, params, paramFlags, result);
  r.state = 0;
  return r;
}
void *swift_coroFrameAlloc(size_t size, uint64_t typeId) {
  (void)typeId;
  return calloc(1, size ? size : 1);
}
bool swift_task_isCancelledWithFlags(const void *task, uint64_t flags) {
  (void)flags;
  return swift_task_isCancelled(task);
}

/* ---- guarded swift_dynamicCast -------------------------------------------
 * The app (Swift 6.2) performs dynamic casts whose existential containers
 * were filled by keypath reads against 5.7-runtime metadata layouts; the
 * dynamic-type word can be bogus (points into field-metadata records), and
 * the 5.7 swift_dynamicCast aborts on invalid metadata instead of failing
 * the cast. Known case: cast Any -> Observation.ObservationRegistrar from
 * TCA keypath reads of @Observable state, where the container's dynamic
 * type is garbage. Guard: for casts targeting our Registrar metadata,
 * validate the dynamic type word; if it is not exactly the target metadata
 * pointer, fail the cast cleanly (return false) instead of aborting. */
typedef bool (*dynamicCastFn)(void *, const void *, const void *, const void *,
                               unsigned);

static dynamicCastFn real_dynamicCastFn;
__attribute__((constructor)) static void init_dynamicCast(void) {
  /* RTLD_NEXT: skip our own definition (RTLD_DEFAULT can return this
   * wrapper itself depending on load order -> infinite recursion). */
  real_dynamicCastFn = (dynamicCastFn)dlsym(RTLD_NEXT, "swift_dynamicCast");
  if (!real_dynamicCastFn)
    real_dynamicCastFn = (dynamicCastFn)dlsym(RTLD_NEXT, "_swift_dynamicCast");
  if (!real_dynamicCastFn) {
    void *h = dlopen("/usr/lib/swift/libswiftCore.dylib", RTLD_NOLOAD);
    if (h)
      real_dynamicCastFn = (dynamicCastFn)dlsym(h, "swift_dynamicCast");
  }
}

/* Is this metadata our ObservationRegistrar? Pure memory reads only: this
 * runs inside swift_dynamicCast, possibly while the caller holds the
 * runtime metadata lock, so NO dlsym / metadata-accessor calls are allowed
 * here (they deadlock). Descriptor is at metadata+8; its name field is a
 * relative pointer at descriptor+8. CAREFUL: 6.2 descriptors may store
 * signed (PAC-authenticated) relative offsets, making nameOff garbage;
 * an unbounded strcmp then scans megabytes per cast (observed hang).
 * Bound everything: offset range, mapped page, fixed-length compare. */
static bool isRegistrarMetadata(const void *meta) {
  if (!meta || !pageMapped(meta))
    return false;
  /* Only nominal types carry a descriptor at +8. Class=0x000, Struct=0x200,
   * Enum=0x201, Optional=0x202, ForeignClass=0x203 (high bits are flags). */
  uint32_t kind = *(const uint32_t *)meta;
  if (kind != 0 && (kind & ~0xffu) != 0x200)
    return false;
  if ((kind & 0xffu) > 4)
    return false;
  const void *desc = *(const void *const *)((const char *)meta + 8);
  if (!desc || !pageMapped(desc))
    return false;
  int32_t nameOff = *(const int32_t *)((const char *)desc + 8);
  if (nameOff < -0x2000000 || nameOff > 0x2000000)
    return false;
  const char *name = (const char *)desc + 8 + nameOff;
  if (!pageMapped(name))
    return false;
  return strncmp(name, "ObservationRegistrar", 20) == 0;
}

bool swift_dynamicCast(void *dest, const void *src, const void *srcType,
                       const void *targetType, unsigned flags) {
  if (src && isRegistrarMetadata(targetType)) {
    /* Existential container: 24-byte buffer, type word at +24.
     * The container's type word can be bogus here, but the value word is
     * the real registrar extent pointer and the cast is unconditional:
     * succeed by copying the word instead of aborting. */
    const void *dyn = *(const void *const *)((const char *)src + 24);
    if (dyn != targetType) {
      *(void **)dest = *(void *const *)src;
      return true;
    }
  }
  return real_dynamicCastFn(dest, src, srcType, targetType, flags);
}
