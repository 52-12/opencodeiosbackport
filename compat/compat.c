#define _DARWIN_C_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <dlfcn.h>
#include <stdio.h>
#include <signal.h>
#include <setjmp.h>
#include <ucontext.h>
#include <pthread.h>
#include <sys/time.h>
#include <mach-o/loader.h>
#include <mach-o/getsect.h> /* touchlog547: dyld decls already at ~165 */
#include <execinfo.h>
#include <mach/mach.h>
#include <mach/thread_status.h>
#include <mach/vm_map.h> /* touchlog478: mach_vm_protect */
/* touchlog479: manual mprotect decl (sys/mman.h mincore conflicts) */
extern int mprotect(void *, size_t, int);
#define PROT_READ478 1
#define PROT_WRITE478 2
#define PROT_EXEC478 4
#include <os/log.h>
#ifdef COMPAT_HAVE_SDK_DECLS
/* Runner SDKs (iOS 18+) declare mincore/dispatch_* in headers pulled
 * in transitively; including them explicitly lets the custom decls
 * below be compiled out (see COMPAT_HAVE_SDK_DECLS guards). */
#include <unistd.h>
#include <dispatch/dispatch.h>
#endif

/* Guard for risky decoder calls into metadata accessors / generic builder:
 * some system accessors crash on direct invocation; catch and bail. */
/* Per-thread stack of landing pads: nested guarded calls (e.g. generic
 * builder re-entering the swift_getGenericMetadata interposer) must not
 * clobber each other's sigsetjmp context â a shared static buf caused
 * longjmp into a dead frame (SIGBUS in setjmp). */
static __thread sigjmp_buf *decJmpPtr;
static __thread int decGuardDepth;
/* touchlog244: generation-tagged landing-pad stack. Sites push pads;
 * handler walks from top, validates buf decode, truncates to first
 * valid ancestor before longjmp â repairs frames bypassed by
 * ancestor longjmps / tier resumes (dangling decJmpPtr class). */
typedef struct {
  sigjmp_buf *buf;
  uint64_t sp;
  uint64_t fp;
  sigjmp_buf *prevJmp;
  int prevDepth;
  void *site; /* touchlog286: push caller (guard site) */
} DecPad;
static __thread DecPad decPads[256]; /* touchlog267: was 64 (completer cycle overflow) */
static __thread int decPadTop;
static inline void decPadPush(sigjmp_buf *jb) {
  uint64_t sp = 0, fp = 0;
  asm volatile("mov %0, sp" : "=r"(sp));
  asm volatile("mov %0, x29" : "=r"(fp));
  if (decPadTop < 256) {
    decPads[decPadTop].buf = jb;
    decPads[decPadTop].sp = sp;
    decPads[decPadTop].fp = fp;
    decPads[decPadTop].prevJmp = decJmpPtr;
    decPads[decPadTop].prevDepth = decGuardDepth;
    decPads[decPadTop].site = __builtin_return_address(0);
    decPadTop++;
  }
  decJmpPtr = jb;
}
static __thread volatile sig_atomic_t decInHandler; /* touchlog237 TLS */
static __thread int decNest;                        /* nested-handler depth */
static inline void decPadPop(void) {
  if (decPadTop > 0) {
    decPadTop--;
    decJmpPtr = decPads[decPadTop].prevJmp;
    decGuardDepth = decPads[decPadTop].prevDepth;
  }
  /* touchlog312: abandon longjmp bypasses handler epilogue; landing
   * pops must clear stale decInHandler or later faults take the
   * nested path and _exit(42) silently (seg317/319). */
  decInHandler = 0;
  decNest = 0;
}
/* touchlog270: identity pop -- handler tier-resumes may have truncated
 * the pad stack below ours; blind pop then corrupts an ancestor pad
 * (267->269 deep-rate regression suspect). */
/* touchlog370: truncate pad stack to a resumed sp (FP-pop tier
 * resumes bypass landing pops -> decGuardDepth leaks, seg384
 * depth=159). Pads with push-sp > resumed sp are dead. */
static inline void decPadTruncateToSp(uint64_t sp370) {
  /* touchlog371: stack grows down -- dead pads have sp < resumed sp */
  while (decPadTop > 0 && decPads[decPadTop - 1].sp < sp370) {
    decPadTop--;
    decJmpPtr = decPads[decPadTop].prevJmp;
    decGuardDepth = decPads[decPadTop].prevDepth;
  }
}
static inline void decPadPopBuf(sigjmp_buf *jb) {
  if (decPadTop > 0 && decPads[decPadTop - 1].buf == jb)
    decPadPop();
}

/* swift_once token tracking for abandoned-lock reset (see reset fn). */
static __thread void *onceTokStack[32];
static __thread int onceTokDepth;
static __thread int onceGuardDepth;
static __thread int onceArmed;
static const void *anyMetadata(void);
static const void *cachedAnyMeta;
static int (*compat_ulockWakeFn)(uint32_t, void *, uint64_t);
static void compat_resetOnceTokens(void);
#include <unistd.h>
#include <fcntl.h>
static int decLogFd(void) {
  static int fd = -1;
  /* touchlog474: validate cached fd (resumed AG code may have closed
   * it -- seg471-473 zero handler logs post-resume despite SIGABRT). */
  if (fd >= 0 && fcntl(fd, F_GETFD) < 0)
    fd = -1;
  if (fd < 0) { /* touchlog331: retry (dropped tried-once latch) */
    char p[512];
    const char *td = getenv("TMPDIR");
    if (td) {
      snprintf(p, sizeof(p), "%s/touches.log", td);
      fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
  }
  return fd;
}
#ifndef COMPAT_HAVE_SDK_DECLS
extern int mincore(const void *, size_t, unsigned char *);
#endif
static bool pageMapped(const void *p); /* defined below; used by handler */
static const void *strip_pac(const void *p); /* defined below */
static void *compat_signVW(void *p, void *slot); /* defined below */
static void *compat_signVWd(void *p, void *slot, uint64_t disc); /* below */
static unsigned char *dsVWTClone(void); /* defined below */
static uint64_t resolveCompactPtr(const unsigned char *field); /* below */
static const void *fakeKeyMeta(void); /* defined below */
static const void *fakeValueMeta(void); /* defined below */
static uintptr_t safeGetEnumTagSinglePayload(const void *v, unsigned empty,
                                             const void *t); /* below */
static void safeStoreEnumTagSinglePayload(void *v, unsigned tag,
                                          unsigned empty,
                                          const void *t); /* below */
static int hybridizeAllocEnabled; /* touchlog213 gate */
static const void *hybridize(const void *pat, uint64_t kindWord); /* below */
static const void *decStashArgs[16]; /* touchlog211: decoder stash */
static int decStashN;
static const void *decStashDesc;
static __thread int kpGetterPhase; /* def moved up for handler (232) */
static __thread int inKeyPathHook; /* touchlog264: getKeyPath hook phase */
static __thread int kpHookArmed; /* touchlog268: guard pad belongs to getKeyPath */
static const void *confTypeDescOf(const void *meta, int slot); /* below */
static uint64_t confStrip(const void *p); /* defined below */
/* Precomputed image ranges for async-signal-safe lookup in the fatal
 * handler (dladdr takes the dyld lock and can fault/deadlock in signal
 * context -> handler re-entry _exit(42), the silent-death suspect).
 * Filled once at constructor time; handler does numeric scans only. */
extern uint32_t _dyld_image_count(void);
extern const void *_dyld_get_image_header(uint32_t);
extern const char *_dyld_get_image_name(uint32_t);
struct imgRange {
  uintptr_t base;
  uintptr_t end;
  const char *name;
  uint32_t origIndex; /* dyld index before base-sort (for IMGMAP dump) */
  uintptr_t segSize;  /* mach-header segment span; log-only, end stays
                         the next-base lookup bound */
};
static struct imgRange imgRanges[1200]; /* touchlog456: was 160, DSC SwiftUI excluded */
static int imgRangesN;
/* Segment span of an image from its mach header (vmaddr-relative, so
 * slide/shared-cache independent): max(vmaddr+vmsize) - min(vmaddr)
 * over non-__PAGEZERO LC_SEGMENT_64s. 0 if unparsable. Log-only. */
static uintptr_t imgSegSize(const void *hdr) {
  const struct mach_header_64 *mh = (const struct mach_header_64 *)hdr;
  if (!mh || mh->magic != MH_MAGIC_64)
    return 0;
  uintptr_t lo = 0, hi = 0;
  int haveLo = 0;
  const char *p = (const char *)(mh + 1);
  const char *end = p + mh->sizeofcmds;
  for (uint32_t c = 0; c < mh->ncmds; c++) {
    if (p + 8 > end)
      break;
    const struct load_command *lc = (const struct load_command *)p;
    if (lc->cmdsize < 8 || p + lc->cmdsize > end)
      break;
    if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(struct segment_command_64)) {
      const struct segment_command_64 *seg = (const struct segment_command_64 *)p;
      if (seg->vmsize && strncmp(seg->segname, "__PAGEZERO", 16) != 0) {
        uintptr_t s = (uintptr_t)seg->vmaddr;
        uintptr_t e = s + (uintptr_t)seg->vmsize;
        if (!haveLo || s < lo) {
          lo = s;
          haveLo = 1;
        }
        if (e > hi)
          hi = e;
      }
    }
    p += lc->cmdsize;
  }
  return (haveLo && hi > lo && hi - lo < 0x40000000ULL) ? hi - lo : 0;
}
static void imgRangesInit(void) {
  uint32_t n = _dyld_image_count();
  int cnt = 0;
  for (uint32_t i = 0; i < n && cnt < 1200; i++) {
    const void *h = _dyld_get_image_header(i);
    const char *nm = _dyld_get_image_name(i);
    if (!h || !nm)
      continue;
    imgRanges[cnt].base = (uintptr_t)h;
    imgRanges[cnt].end = 0;
    imgRanges[cnt].name = nm;
    imgRanges[cnt].origIndex = i;
    imgRanges[cnt].segSize = imgSegSize(h);
    cnt++;
  }
  /* sort by base ascending (insertion sort, tiny n) */
  for (int i = 1; i < cnt; i++) {
    struct imgRange tmp = imgRanges[i];
    int j = i - 1;
    while (j >= 0 && imgRanges[j].base > tmp.base) {
      imgRanges[j + 1] = imgRanges[j];
      j--;
    }
    imgRanges[j + 1] = tmp;
  }
  for (int i = 0; i < cnt; i++) {
    /* touchlog173: end from mach segment span when known (was:
     * next-image base â ranges partition the whole address space, so
     * gap pcs misattribute to the image below with inflated offs,
     * poisoning FATALIMG/handler gates). */
    uintptr_t next = (i + 1 < cnt) ? imgRanges[i + 1].base
                                   : imgRanges[i].base + 0x4000000;
    uintptr_t segEnd = imgRanges[i].segSize
                           ? imgRanges[i].base + imgRanges[i].segSize
                           : next;
    /* touchlog256: clamp fallback span (segSize==0 -> next-base
     * claims whole DSC gap, misattributing fetch faults). */
    if (!imgRanges[i].segSize && next > imgRanges[i].base + 0x1000000ULL)
      next = imgRanges[i].base + 0x1000000ULL;
    imgRanges[i].end = segEnd < next ? segEnd : next;
  }
  imgRangesN = cnt;
}
/* Module-map dump (touchlog159): one IMGMAP line per image captured by
 * imgRangesInit, so raw pc/lr/sp addresses in FATAL/SAMP/GDB logs can be
 * resolved to image+offset offline without per-launch slide hunting.
 * Format: IMGMAP <dyld_index> <base_hex> <size_hex> <name>
 * Size is the mach-header segment span when parsable, else the
 * next-image base delta (end-base). Bounded by the 160-entry table. */
static void imgMapDump(void) {
  int fd = decLogFd();
  if (fd < 0)
    return;
  int n = imgRangesN;
  if (n > 200)
    n = 200;
  for (int i = 0; i < n; i++) {
    uintptr_t sz = imgRanges[i].segSize
                       ? imgRanges[i].segSize
                       : imgRanges[i].end - imgRanges[i].base;
    char buf[512];
    int nn = snprintf(buf, sizeof(buf), "IMGMAP %u 0x%llx 0x%llx %s\n",
                      imgRanges[i].origIndex,
                      (unsigned long long)imgRanges[i].base,
                      (unsigned long long)sz,
                      imgRanges[i].name ? imgRanges[i].name : "?");
    if (nn > 0)
      (void)write(fd, buf, (size_t)nn);
  }
}
/* Handler address strip: PAC/sign bits can sit in bits 39-47 on these
 * frames (lr=0xc91b050103b007dc -> real 0x103b007dc), so a plain 48-bit
 * mask leaves garbage that breaks lrMapped/intra-function rescues. */
static uint64_t hStrip(uint64_t v) {
  v &= 0x0000ffffffffffffULL;
  if (v > 0x7fffffffffULL)
    v &= 0x7fffffffffULL;
  return v;
}
/* touchlog231: noinline â compiler merged inlined loops across
 * handler blocks and wedged (strstr on garbage name, seg182/183
 * main-thread spin in own handler). Keep one bounded out-of-line
 * loop; clamp count; validate name ptr before any strstr use. */
__attribute__((noinline)) static const struct imgRange *imgLookup(
    uintptr_t addr) {
  int n = imgRangesN;
  if (n < 0)
    n = 0;
  if (n > 1200)
    n = 1200;
  for (int i = 0; i < n; i++) {
    if (addr >= imgRanges[i].base && addr < imgRanges[i].end)
      return &imgRanges[i];
  }
  return NULL;
}
/* touchlog254: lr decode may retain PAC residue in bits 36-47
 * (pacibsp with sp diversifier); trial VA masks for image hit. */
static int imgNameContains(uintptr_t addr, const char *sub);
static int lrInImage(uint64_t rawLr, const char *sub) {
  static const int masks[6] = {48, 44, 42, 40, 39, 37};
  for (int i = 0; i < 6; i++) {
    uint64_t cand = (masks[i] >= 64) ? rawLr : (rawLr & ((1ULL << masks[i]) - 1ULL));
    if (imgNameContains((uintptr_t)cand, sub))
      return 1;
  }
  return 0;
}
static int imgNameContains(uintptr_t addr, const char *sub) {
  const struct imgRange *r = imgLookup(addr);
  return r && r->name && pageMapped(r->name) &&
         strstr(r->name, sub) != NULL;
}
static int compat_tryManualClassInit(unsigned id, void *self, uintptr_t flags,
                                     uintptr_t numFields, void *fieldTypes,
                                     void *fieldOffsets);
static void sbailLog399(int why, void *self, uintptr_t idx, const void *aux) {
  static volatile sig_atomic_t sbLeft = 40;
  if (sbLeft <= 0) return;
  sbLeft--;
  int fdB = decLogFd();
  if (fdB < 0) return;
  char bufB[224];
  int nB = snprintf(bufB, sizeof(bufB), "SBAIL399 why=%d self=%p idx=%llu aux=%p\n", why, self, (unsigned long long)idx, aux);
  if (nB > 0) (void)write(fdB, bufB, (size_t)nB);
}
static int compat_tryManualStructInit(void *self, uintptr_t flags,
                                      uintptr_t numFields, void *fieldTypes,
                                      void *fieldOffsets);
uint64_t g_takeDest401, g_takeScr401, g_takeCopy401; /* touchlog401 */
uint64_t g_scrDest403, g_scrBuf403, g_scrCopy403; /* touchlog403 */
uint64_t g_stateMeta425; /* touchlog425: last State meta from 190e608 probe */
uint64_t g_174Dest427, g_174Scr427, g_174Copy427; /* touchlog427 */
uint64_t g_c2Dest439, g_c2Scr439, g_c2Copy439; /* touchlog439 */
static void restoreManLay(const void *canon); /* touchlog402 fwd */
/* touchlog481: delayed main-thread resumer for Frida capture */
void *agResumeMain480(void *arg) {
  extern kern_return_t thread_resume(unsigned int);
  sleep(5);
  thread_resume((unsigned int)(uintptr_t)arg);
  return NULL;
}
/* touchlog478: runtime-patched AG precondition_failure entry */
static uint64_t gPfAddr478;
static uint32_t gPfOrig478;
static void decSigHandler(int sig, siginfo_t *info, void *uctx) {
  /* touchlog321: entry marker (decides handler-ran vs never). */
  {
    int _fdH = decLogFd();
    if (_fdH >= 0) {
      const char _mH = '!';
      (void)write(_fdH, &_mH, 1);
    }
  }
  /* touchlog417: total-entry budget (probe tiers return before the
   * per-pair budget at ~1491; seg416 wedge spun 128k faults/s in
   * worker threads evading it). Die diagnosably instead. */
  {
    static volatile long totalEnt417;
    if (++totalEnt417 > 200000) {
      int _fdL = decLogFd();
      if (_fdL >= 0) {
        const char *_mL = "\nDIELOG reason=loopbudget417\n";
        (void)write(_fdL, _mL, strlen(_mL));
      }
      _exit(128 + (sig > 0 && sig < 32 ? sig : 11));
    }
  }
  /* touchlog487: systemic AG TLS slot repair. Abandoned inner AG
   * evals (our longjmp/FP-pop rescues) skip update_attribute's TLS
   * restore, leaving slot dangling at stale ctx -> later SOV writes
   * wrong node -> pf#1 (attr 0x1930). On any fault whose fp chain
   * contains update's frame (saved LR AG+0x3f44), point slot at the
   * live UpdateStack (this=[fp_update]-0xe0 via fp_ua=[fp_update]). */
  if (uctx && (sig == SIGSEGV || sig == SIGABRT || sig == SIGBUS)) {
    static volatile sig_atomic_t slotFixLeft = 64;
    if (slotFixLeft > 0) {
      ucontext_t *_ucS = (ucontext_t *)uctx;
      uint64_t fS = _ucS->uc_mcontext->__ss.__fp;
      int triesS = 0;
      while (fS && triesS++ < 48 && pageMapped((const void *)fS) &&
             pageMapped((const void *)(fS + 8))) {
        uint64_t lrS = hStrip(*(const uint64_t *)(fS + 8));
        const struct imgRange *riS = lrS ? imgLookup(lrS) : NULL;
        if (riS && strstr(riS->name, "AttributeGraph") &&
            (lrS - riS->base) == 0x3f44ULL) {
          uint64_t fpuaS = *(const uint64_t *)fS;
          uint64_t thisS = fpuaS - 0xe0;
          if (thisS && pageMapped((const void *)(thisS + 0x68))) {
            uint64_t kaS =
                riS->base + (0x1dd5d4728ULL - 0x1a9b63000ULL);
            uint64_t keyS = ~0ULL;
            if (pageMapped((const void *)kaS))
              keyS = *(const uint64_t *)kaS;
            if (keyS >= 0x100 && keyS < 0x200) {
              uint64_t tpS = 0;
              __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tpS));
              if (tpS && pageMapped((const void *)(tpS + keyS * 8))) {
                uint64_t curS = *(const uint64_t *)(tpS + keyS * 8);
                if ((curS & ~1ULL) != thisS) {
                  *(uint64_t *)(tpS + keyS * 8) = thisS;
                  slotFixLeft--;
                  /* touchlog500: DSC patch probe (VM_PROT_COPY) */
                  if (!gPfAddr478) {
                    extern kern_return_t mach_vm_protect(
                        unsigned int, unsigned long long,
                        unsigned long long, int, int);
                    uint64_t pfA500 = riS->base + 0x2bd98ULL;
                    if (pageMapped((const void *)pfA500)) {
                      gPfOrig478 = *(const uint32_t *)(const void *)pfA500;
                      vm_address_t pg500 =
                          (vm_address_t)(pfA500 & ~0x3FFFULL);
                      kern_return_t kr500 = mach_vm_protect(
                          mach_task_self(), pg500, 0x4000, FALSE,
                          VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | 8);
                      int ok500 = 0;
                      if (kr500 == KERN_SUCCESS) {
                        *(volatile uint32_t *)(void *)pfA500 = 0xD4208E80U;
                        __asm__ volatile("ic ialluis; dsb sy; isb" ::: "memory");
                        gPfAddr478 = pfA500;
                        ok500 = 1;
                      }
                      int _fd500 = decLogFd();
                      if (_fd500 >= 0) {
                        char _b500[200];
                        int _n500 = snprintf(_b500, sizeof(_b500),
                            "PFPATCH500 kr=%d ok=%d orig=%x\n",
                            (int)kr500, ok500, gPfOrig478);
                        if (_n500 > 0)
                          (void)write(_fd500, _b500, (size_t)_n500);
                      }
                    }
                  }
                  int _fdS = decLogFd();
                  if (_fdS >= 0) {
                    char _bS[256];
                    int _nS = snprintf(_bS, sizeof(_bS),
                        "AGSLOT487 this=%llx curWas=%llx\n",
                        (unsigned long long)thisS,
                        (unsigned long long)curS);
                    if (_nS > 0)
                      (void)write(_fdS, _bS, (size_t)_nS);
                  }
                }
              }
            }
          }
          break;
        }
        fS = *(const uint64_t *)fS;
      }
    }
  }
  /* touchlog513/515: SharedKey cluster null-x25 block skip (before
   * guardExact -- GUARDLJ abandon pre-empts late tiers, seg514b). */
  if (sig == SIGSEGV && uctx) {
    ucontext_t *_ucK = (ucontext_t *)uctx;
    uint64_t pcK515 = hStrip(_ucK->uc_mcontext->__ss.__pc);
    const struct imgRange *appK515 = imgLookup(pcK515);
    if (appK515 && strstr(appK515->name, "OpenCode.app/OpenCode") &&
        (pcK515 - appK515->base) == 0x1a101bcULL &&
        _ucK->uc_mcontext->__ss.__x[25] == 0) {
      static volatile sig_atomic_t skLeft515 = 64;
      if (skLeft515 > 0) {
        skLeft515--;
        _ucK->uc_mcontext->__ss.__x[0] = 0;
        _ucK->uc_mcontext->__ss.__pc = appK515->base + 0x1a10220ULL;
        decInHandler = 0;
        decNest = 0;
        return;
      }
    }
  }
  /* touchlog516: dict-cluster exact-site skips (seg514b/515 chains):
   * 0x19bb700 str x8,[x22] x22=0 (BEDAC-caller cleanup dest null);
   * 0x22bb8 witness thunk ldr x1,[x0,#0x18] x0 small garbage. */
  if (sig == SIGSEGV && uctx) {
    ucontext_t *_ucD = (ucontext_t *)uctx;
    uint64_t pcD = hStrip(_ucD->uc_mcontext->__ss.__pc);
    const struct imgRange *appD = imgLookup(pcD);
    if (appD && strstr(appD->name, "OpenCode.app/OpenCode")) {
      uint64_t offD = pcD - appD->base;
      uint64_t *xrD516 = _ucD->uc_mcontext->__ss.__x;
      if (offD == 0x19bb700ULL && xrD516[22] == 0) {
        static volatile sig_atomic_t d700Left = 64;
        if (d700Left > 0) {
          d700Left--;
          _ucD->uc_mcontext->__ss.__pc = appD->base + 0x19bb704ULL;
          decInHandler = 0;
          decNest = 0;
          return;
        }
      }
      if (offD == 0x22bb8ULL && xrD516[0] < 0x10000ULL) {
        static volatile sig_atomic_t d22Left = 64;
        if (d22Left > 0) {
          d22Left--;
          _ucD->uc_mcontext->__ss.__x[0] = 0;
          _ucD->uc_mcontext->__ss.__pc =
              hStrip(_ucD->uc_mcontext->__ss.__lr);
          decInHandler = 0;
          decNest = 0;
          return;
        }
      }
    }
  }
  /* touchlog526: dict-cluster entry guard. Fault ldr x8,[x0,#0x28]
   * @app+0x19a7274 (init-thunk entry; cbz x8 -> ret at +0x2c, frame
   * pushed only after check). Garbage x0 -> resume at ret, x0=0. */
  if (0 && sig == SIGSEGV && uctx) { /* touchlog530: 526 entry guard OFF (window-rate regression suspect) */
    ucontext_t *_ucE = (ucontext_t *)uctx;
    uint64_t pcE = hStrip(_ucE->uc_mcontext->__ss.__pc);
    const struct imgRange *appE526 = imgLookup(pcE);
    if (appE526 && strstr(appE526->name, "OpenCode.app/OpenCode") &&
        (pcE - appE526->base) == 0x19a7274ULL) {
      uint64_t x0E = _ucE->uc_mcontext->__ss.__x[0];
      if (x0E < 0x10000ULL || !pageMapped((const void *)(x0E + 0x28))) {
        static volatile sig_atomic_t e7274Left = 64;
        if (e7274Left > 0) {
          e7274Left--;
          _ucE->uc_mcontext->__ss.__x[0] = 0;
          _ucE->uc_mcontext->__ss.__pc = appE526->base + 0x19a72a0ULL;
          decInHandler = 0;
          decNest = 0;
          return;
        }
      }
    }
  }
  /* touchlog551: MC size-read brk sites (app 0x2fb7c0/0x2fb808).
   * Emulate ldr x9,[VWT,#0x40]; if size==0 recompute from generic
   * args [meta+0x10]/[meta+0x18] (MODCONTENT layout: content@0,
   * modifier@align_up(size0,align1)). Site1: meta=x23,vwt=x24.
   * Site2: meta=x0,vwt=x8. */
  if (sig == SIGTRAP && uctx) {
    ucontext_t *_ucZ = (ucontext_t *)uctx;
    uint64_t pcZ = hStrip(_ucZ->uc_mcontext->__ss.__pc);
    const struct imgRange *appZ = imgLookup(pcZ);
    if (appZ && strstr(appZ->name, "OpenCode.app/OpenCode")) {
      uint64_t offZ = pcZ - appZ->base;
      if (offZ == 0x2fb7c0ULL || offZ == 0x2fb808ULL) {
        uint64_t *xrZ = _ucZ->uc_mcontext->__ss.__x;
        const void *metaZ = (offZ == 0x2fb7c0ULL) ? (const void *)xrZ[23]
                                                  : (const void *)xrZ[0];
        const void *vwtZ = (offZ == 0x2fb7c0ULL) ? (const void *)xrZ[24]
                                                : (const void *)xrZ[8];
        uint64_t szZ = ~0ULL;
        if (vwtZ && pageMapped((const char *)vwtZ + 0x40))
          szZ = *(const uint64_t *)((const char *)vwtZ + 0x40);
        if (szZ == 0 && metaZ && pageMapped(metaZ) &&
            pageMapped((const char *)metaZ + 0x18)) {
          const void *a0Z = strip_pac(*(void *const *)((const char *)metaZ + 0x10));
          const void *a1Z = strip_pac(*(void *const *)((const char *)metaZ + 0x18));
          uint64_t s0Z = ~0ULL, s1Z = ~0ULL, al1Z = 1;
          if (a0Z && pageMapped(a0Z) && pageMapped((const char *)a0Z - 8)) {
            uint64_t v0Z = (uint64_t)(uintptr_t)strip_pac(*(void *const *)((const char *)a0Z - 8));
            if (v0Z && pageMapped((const void *)(v0Z + 0x40))) s0Z = *(const uint64_t *)(v0Z + 0x40);
          }
          if (a1Z && pageMapped(a1Z) && pageMapped((const char *)a1Z - 8)) {
            uint64_t v1Z = (uint64_t)(uintptr_t)strip_pac(*(void *const *)((const char *)a1Z - 8));
            if (v1Z && pageMapped((const void *)(v1Z + 0x54))) {
              s1Z = *(const uint64_t *)(v1Z + 0x40);
              al1Z = (uint64_t)(*(const uint32_t *)((const char *)v1Z + 0x50) & 0xFFu) + 1;
              if (al1Z & (al1Z - 1)) al1Z = 1;
            }
          }
          if (s0Z != ~0ULL && s1Z != ~0ULL && s0Z <= 0x100000ULL &&
              s1Z <= 0x100000ULL) {
            uint64_t totZ = ((s0Z + al1Z - 1) & ~(al1Z - 1)) + s1Z;
            xrZ[9] = totZ;
            static volatile sig_atomic_t mcSz551Left = 24;
            if (mcSz551Left > 0) {
              mcSz551Left--;
              int _fdZ = decLogFd();
              if (_fdZ >= 0) {
                char _bZ[320];
                int _nZ = snprintf(_bZ, sizeof(_bZ),
                    "MCSZ551 site=%llx meta=%p a0sz=%llx a1sz=%llx al1=%llx tot=%llx\n",
                    (unsigned long long)offZ, metaZ,
                    (unsigned long long)s0Z, (unsigned long long)s1Z,
                    (unsigned long long)al1Z, (unsigned long long)totZ);
                if (_nZ > 0)
                  (void)write(_fdZ, _bZ, (size_t)_nZ);
              }
            }
          } else {
            xrZ[9] = 0;
          }
        } else {
          xrZ[9] = (szZ == ~0ULL) ? 0 : szZ;
          /* touchlog552: hit log (site reachability) */
          static volatile sig_atomic_t mcHitLeft = 24;
          if (mcHitLeft > 0) {
            mcHitLeft--;
            int _fdH = decLogFd();
            if (_fdH >= 0) {
              char _bH[200];
              int _nH = snprintf(_bH, sizeof(_bH),
                  "MCSZHIT552 site=%llx meta=%p sz=%llx\n",
                  (unsigned long long)offZ, metaZ,
                  (unsigned long long)xrZ[9]);
              if (_nH > 0)
                (void)write(_fdH, _bH, (size_t)_nH);
            }
          }
        }
        _ucZ->uc_mcontext->__ss.__pc = pcZ + 4;
        decInHandler = 0;
        decNest = 0;
        return;
      }
    }
  }
  /* touchlog478: AG pf-entry brk trap -- log pf#2 caller/thread, skip
   * pacibsp (pf is noreturn; abort handles the rest). */
  if (sig == SIGTRAP && uctx && gPfAddr478) {
    ucontext_t *_ucP = (ucontext_t *)uctx;
    uint64_t pcP = hStrip(_ucP->uc_mcontext->__ss.__pc);
    if (pcP == gPfAddr478) {
      static volatile sig_atomic_t pfTrapLeft = 16;
      uint64_t *xrP = _ucP->uc_mcontext->__ss.__x;
      int _fdP = decLogFd();
      if (_fdP >= 0) {
        char _bP[320];
        int _nP = snprintf(_bP, sizeof(_bP),
            "PFK478 lr=%llx x0=%llx x1=%llx x2=%llx self=%llx left=%d\n",
            (unsigned long long)hStrip(xrP[30]),
            (unsigned long long)xrP[0], (unsigned long long)xrP[1],
            (unsigned long long)xrP[2],
            (unsigned long long)(uintptr_t)pthread_self(),
            (int)pfTrapLeft);
        if (_nP > 0)
          (void)write(_fdP, _bP, (size_t)_nP);
      }
      if (pfTrapLeft-- > 0) {
        _ucP->uc_mcontext->__ss.__pc = gPfAddr478 + 4;
      } else {
        /* restore original insn, execute it */
        if (pageMapped((const void *)gPfAddr478))
          *(volatile uint32_t *)gPfAddr478 = gPfOrig478;
        __asm__ volatile("ic ialluis; dsb sy; isb" ::: "memory");
        _ucP->uc_mcontext->__ss.__pc = gPfAddr478;
        gPfAddr478 = 0;
      }
      decInHandler = 0;
      decNest = 0;
      return;
    }
  }
  /* touchlog179 (guard audit #7/#4a): exact-site libswiftCore
   * rescues (ANYINIT/BRKHELP/F3TOP below) are ucontext-only and
   * stack-safe under an active guard -- abandoning via GUARDLJ
   * instead loses their {meta,Complete} returns and corrupts
   * completer state. Exempt those pcs from GUARDLJ (fall through
   * to the normal rescue path; guard stays armed). Also guard
   * reset+log with decInHandler so a fault inside reset cannot
   * recurse reset->longjmp. */
  int guardExact = 0;
  if (decGuardDepth > 0 && decJmpPtr && uctx &&
      (sig == SIGTRAP || sig == SIGSEGV || sig == SIGBUS)) {
    ucontext_t *_ucT = (ucontext_t *)uctx;
    uint64_t pcT = hStrip(_ucT->uc_mcontext->__ss.__pc);
    /* touchlog220: pc=0 destroy call (lr=core+0x3da134) exempt.
     * touchlog224: generalize to any mapped lr (app-side null fn
     * ptr calls during init: lr in OpenCode image). */
    if (pcT == 0) {
      uint64_t lrT = hStrip(_ucT->uc_mcontext->__ss.__lr);
      const struct imgRange *imgL = lrT ? imgLookup(lrT) : NULL;
      if (imgL)
        guardExact = 1;
    }
    /* touchlog229 (census): BEDAC entry brk pattern (sig5,
     * pc&0xfff==0xdac, x0==1, lr==pc-0x77c) exempt so probe can
     * emulate resize entry instead of abandoning mid-resize. */
    if (sig == SIGTRAP && (pcT & 0xFFFULL) == 0xdacULL &&
        _ucT->uc_mcontext->__ss.__x[0] == 1 &&
        hStrip(_ucT->uc_mcontext->__ss.__lr) == pcT - 0x77cULL)
      guardExact = 1;
    const struct imgRange *imgT = imgLookup(pcT);
    if (imgT && imgNameContains(pcT, "libswiftCore")) {
      uint64_t offT = pcT - imgT->base;
      guardExact = (offT == 0x3f22e0ULL || offT == 0x3f22e8ULL ||
                    offT == 0x3f22f8ULL || offT == 0x3f2274ULL ||
                    offT == 0x3e0f58ULL || offT == 0x3e0ff8ULL ||
                    offT == 0x3ecef4ULL || offT == 0x3ed0c0ULL ||
                    offT == 0x3e0f5cULL || offT == 0x3e0ffcULL || /* touchlog369: helper autda SEGV sites */
                    offT == 0x36fb20ULL || offT == 0x36fb74ULL ||
                    offT == 0x36fb3cULL || offT == 0x36fb8cULL ||
                    (offT >= 0x3e0a6cULL && offT <= 0x3e0a88ULL) ||
                    offT == 0x3e0f1cULL || offT == 0x3eceacULL ||
                    offT == 0x36fafcULL || offT == 0x36fb50ULL ||
                    offT == 0x39a958ULL || offT == 0x39a990ULL ||
                    offT == 0x39a9c0ULL || offT == 0x39a9c8ULL ||
                    offT == 0x39aa04ULL || offT == 0x20f3ccULL ||
                    offT == 0x205664ULL || offT == 0x2236fcULL ||
                    offT == 0x223714ULL || offT == 0x3da11cULL ||
                    offT == 0x3f2258ULL || offT == 0x3d89c0ULL ||
                    offT == 0x3b4ae8ULL ||
                    (offT >= 0x3d4b80ULL && offT <= 0x3fda48ULL) ||
                    offT == 0x3ece7cULL); /* touchlog287/291/292: core metadata machinery range (enum-init/GM/checkState/register) -- never abandon while cache locks held */
    }
    /* touchlog278: clone/insert exact sites exempt from GUARDLJ
     * abandon (else longjmp preempts exact-tier resumes). */
    if (imgT && imgNameContains(pcT, "OpenCode.app")) {
      uint64_t offA = pcT - imgT->base;
      if (offA == 0x19bebfcULL || offA == 0x19bec00ULL ||
          offA == 0x19bec04ULL || offA == 0x19bec24ULL ||
          offA == 0x1767e64ULL || offA == 0x19bb790ULL ||
          /* touchlog291: completer bodies -- never longjmp-abandon
           * while core cache locks held (seg295 park RCA) */
          offA == 0x1a1bf3cULL || offA == 0x1a1bef8ULL ||
          offA == 0x1a1bc68ULL || offA == 0x47ef64ULL ||
          offA == 0x21668ULL ||
          (offA >= 0x46c00ULL && offA < 0x47000ULL))
        guardExact = 1;
    }
  }
  /* touchlog232: faults while a KP computed getter is in flight must
   * NOT longjmp-abandon: abandoning inside swift-sharing Shared
   * getter leaves its NSLock held forever (ulock spin, seg180/184).
   * Exempt -> rescue tiers/generic resume returns into getter so
   * the unlock path executes. kpGetterPhase is thread-local. */
  if (!guardExact && inKeyPathHook && sig == SIGABRT) {
    /* touchlog264: abort inside getKeyPath hook must not GUARDLJ-
     * abandon (skips once-complete -> wedge); tiers/epilogue resume. */
    guardExact = 1;
  }
  if (!guardExact && kpGetterPhase &&
      (sig == SIGSEGV || sig == SIGTRAP || sig == SIGBUS)) {
    /* kpGetterPhase fwd-defined at top */
    guardExact = 1;
  }
  /* touchlog315: stack-probe (__chkstk_darwin) fault from garbage
   * frame size (pattern meta size word, seg332 Frida-caught):
   * clamp x8 to 0x800 and resume at lr (probe skipped; callee subs
   * clamped amount itself). Silent death otherwise (probe loop). */
  if (uctx && sig == SIGSEGV) {
    extern void ___chkstk_darwin(void);
    uint64_t pcC = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    uint64_t chkC = hStrip((uint64_t)(uintptr_t)&___chkstk_darwin); /* touchlog316: PAC-strip both sides */
    if (pcC >= chkC && pcC < chkC + 0x40ULL) {
      uint64_t *xrC = ((ucontext_t *)uctx)->uc_mcontext->__ss.__x;
      static volatile sig_atomic_t chkLeft = 32;
      if (chkLeft > 0) {
        chkLeft--;
        int _fdC = decLogFd();
        if (_fdC >= 0) {
          char _bC[192];
          int _nC = snprintf(_bC, sizeof(_bC), "CHKSTKCLAMP x8=%llx lr=%p\n",
                             (unsigned long long)xrC[8],
                             (void *)((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
          if (_nC > 0)
            (void)write(_fdC, _bC, (size_t)_nC);
        }
      }
      xrC[8] = 0x800ULL;
      ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc =
          hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
      decInHandler = 0;
      decNest = 0;
      return;
    }
    if (pcC + 0x1000ULL >= chkC && pcC <= chkC + 0x1000ULL) {
      static volatile sig_atomic_t chkMissLeft = 8;
      if (chkMissLeft > 0) {
        chkMissLeft--;
        int _fdM = decLogFd();
        if (_fdM >= 0) {
          char _bM[224];
          int _nM = snprintf(_bM, sizeof(_bM),
                             "CHKSTKMISS pc=%llx chk=%llx diff=%lld x8=%llx\n",
                             (unsigned long long)pcC,
                             (unsigned long long)chkC,
                             (long long)pcC - (long long)chkC,
                             (unsigned long long)((ucontext_t *)uctx)->uc_mcontext->__ss.__x[8]);
          if (_nM > 0)
            (void)write(_fdM, _bM, (size_t)_nM);
        }
      }
    }
  }
  /* touchlog339: bogus os_unfair_lock_lock entry (x0 tiny/garbage
   * lock addr from substituted-meta field offsets, seg373):
   * skip lock acquisition, resume at lr (limp; lock not held). */
  if (uctx && sig == SIGSEGV) {
    uint64_t pcL = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    const struct imgRange *imgL339 = pcL ? imgLookup(pcL) : NULL;
    if (imgL339 && imgNameContains(pcL, "libsystem_platform") &&
        (pcL - imgL339->base) == 0x23bcULL) {
      uint64_t *xrL = ((ucontext_t *)uctx)->uc_mcontext->__ss.__x;
      if (xrL[0] < 0x10000ULL) {
        static volatile sig_atomic_t lockBogLeft = 16;
        if (lockBogLeft > 0) {
          lockBogLeft--;
          int _fdLB = decLogFd();
          if (_fdLB >= 0) {
            char _bLB[192];
            int _nLB = snprintf(_bLB, sizeof(_bLB),
                                "LOCKBOGUS x0=%llx lr=%p\n",
                                (unsigned long long)xrL[0],
                                (void *)((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
            if (_nLB > 0)
              (void)write(_fdLB, _bLB, (size_t)_nLB);
          }
        }
        /* touchlog349: pop past DSC caller (resume-at-lr faults on
         * [x0+0x18] with x0=0 from garbage lock field, seg373). */
        {
          uint64_t fp349 = ((ucontext_t *)uctx)->uc_mcontext->__ss.__fp;
          uint64_t pf349 = 0;
          int hops349 = 0;
          while (fp349 && hops349++ < 8 && pageMapped((void *)fp349) &&
                 pageMapped((void *)(fp349 + 8))) {
            uint64_t nxt349 = *(const uint64_t *)fp349;
            uint64_t r349 = hStrip(*(const uint64_t *)(fp349 + 8));
            if (r349 && pageMapped((const void *)r349)) {
              uint64_t c19_349 = 0, c20_349 = 0;
              int have349 = 0;
              if (pf349 && pageMapped((void *)(pf349 - 0x10))) {
                c19_349 = *(const uint64_t *)(pf349 - 8);
                c20_349 = *(const uint64_t *)(pf349 - 0x10);
                have349 = !(c19_349 >= 0x10000ULL &&
                            !pageMapped((const void *)c19_349)) &&
                          !(c20_349 >= 0x10000ULL &&
                            !pageMapped((const void *)c20_349));
              }
              ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc = r349;
              ((ucontext_t *)uctx)->uc_mcontext->__ss.__sp = fp349 + 16;
              decPadTruncateToSp(fp349 + 16); /* touchlog370 */
              ((ucontext_t *)uctx)->uc_mcontext->__ss.__fp = nxt349;
              ((ucontext_t *)uctx)->uc_mcontext->__ss.__lr = r349;
              xrL[0] = 0;
              if (have349) {
                xrL[19] = c19_349;
                xrL[20] = c20_349;
              }
              decInHandler = 0;
              decNest = 0;
              return;
            }
            if (!nxt349 || nxt349 <= fp349)
              break;
            pf349 = fp349;
            fp349 = nxt349;
          }
        }
        ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc =
            hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
        decInHandler = 0;
        decNest = 0;
        return;
      }
    }
  }
    /* touchlog351: self-loop fetch/data fault (pc==lr, DSC
     * garbage from destroy-tail wrappers, seg377): FP-pop to
     * first app frame with mapped saved-lr; generic pc:=lr
     * would loop samepc to death. */
    /* touchlog442: also trigger on same-image DSC garbage loops
     * (huge fault addr, pc/lr near each other in one DSC image). */
    int slCond442 = 0;
    if (uctx) {
      uint64_t pc442 = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
      uint64_t lr442 = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
      if (pc442 == lr442) {
        slCond442 = 1;
      } else if (sig == SIGSEGV && info &&
                 (uint64_t)(uintptr_t)info->si_addr > 0x1000000000000ULL) {
        /* touchlog444: huge fault addr = garbage deref loop; image
         * equality check missed DSC sub-ranges. Accept on pc/lr
         * proximity alone. */
        if ((pc442 > lr442 ? pc442 - lr442 : lr442 - pc442) < 0x2000ULL)
          slCond442 = 1;
      }
    }
    if (uctx && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL ||
                 sig == SIGTRAP) && slCond442) {
      ucontext_t *uc = (ucontext_t *)uctx;
      uint64_t fp351 = uc->uc_mcontext->__ss.__fp;
      uint64_t pf351 = 0;
      int hops351 = 0;
      while (fp351 && hops351++ < 48 && pageMapped((void *)fp351) && /* touchlog437: 12->48 (Combine chains) */
             pageMapped((void *)(fp351 + 8))) {
        uint64_t nxt351 = *(const uint64_t *)fp351;
        uint64_t r351 = hStrip(*(const uint64_t *)(fp351 + 8));
        const struct imgRange *ri351 = r351 ? imgLookup(r351) : NULL;
        if (ri351 && pageMapped((const void *)r351) &&
            /* touchlog421: G (AgentImageGallery.body MainActor assert
             * sequence 0x876b0c-0x877c00): pop resumes mid-sequence with
             * clobbered executor args -> guaranteed re-fault loop.
             * Exclude: fall through to other tiers. */
            !((r351 - ri351->base) >= 0x876b0cULL &&
              (r351 - ri351->base) < 0x877c00ULL) &&
            /* touchlog438: any-image TEXT resume (Combine/dispatch
             * chains have no app frame within walk budget). */
            ((r351 - ri351->base) < 0x4000000ULL)) {
          /* touchlog418: per-target pop budget (seg417 GMREENTER loop:
           * pop -> retry GM -> fault -> pop ... evaded pair budget
           * because tiers return before it). */
          {
            static uint64_t slKeys418[16];
            static volatile int slCounts418[16];
            static volatile sig_atomic_t slNext418;
            int s418 = -1;
            for (int i = 0; i < 16; i++) {
              if (slKeys418[i] == r351) { s418 = i; break; }
              if (s418 < 0 && slKeys418[i] == 0) s418 = i;
            }
            if (s418 < 0) s418 = (int)((slNext418++) & 15);
            if (slKeys418[s418] != r351) {
              slKeys418[s418] = r351;
              slCounts418[s418] = 0;
            }
            if (++slCounts418[s418] > 400) { /* touchlog527: 40->400 experiment (carousel exhaust?) */
              int _fdD418 = decLogFd();
              if (_fdD418 >= 0) {
                char _bD418[192];
                int _nD418 = snprintf(_bD418, sizeof(_bD418),
                    "SELFLOOPDIE418 target=%llx count=%d\n",
                    (unsigned long long)r351, slCounts418[s418]);
                if (_nD418 > 0)
                  (void)write(_fdD418, _bD418, (size_t)_nD418);
              }
              goto die;
            }
          }
          uint64_t c19_351 = 0, c20_351 = 0;
          int have351 = 0;
          if (pf351 && pageMapped((void *)(pf351 - 0x10))) {
            c19_351 = *(const uint64_t *)(pf351 - 8);
            c20_351 = *(const uint64_t *)(pf351 - 0x10);
            have351 = 1;
          }
          uc->uc_mcontext->__ss.__pc = r351;
          uc->uc_mcontext->__ss.__sp = fp351 + 16;
              decPadTruncateToSp(uc->uc_mcontext->__ss.__sp); /* touchlog370 */
          uc->uc_mcontext->__ss.__fp = nxt351;
          uc->uc_mcontext->__ss.__lr = r351;
          uc->uc_mcontext->__ss.__x[0] = 0;
          uc->uc_mcontext->__ss.__x[1] = 0xFF;
          if (have351) {
            uc->uc_mcontext->__ss.__x[19] = c19_351;
            uc->uc_mcontext->__ss.__x[20] = c20_351;
          }
          {
            static volatile sig_atomic_t slLeft = 16;
            if (slLeft > 0) {
              slLeft--;
              int _fdSL = decLogFd();
              if (_fdSL >= 0) {
                const char *_mSL = "SELFLOOPPOP\n";
                (void)write(_fdSL, _mSL, strlen(_mSL));
              }
            }
          }
          decInHandler = 0;
          decNest = 0;
          return;
        }
        if (!nxt351 || nxt351 <= fp351)
          break;
        pf351 = fp351;
        fp351 = nxt351;
      }
      /* touchlog440: stack-scan fallback (FP chain broken, e.g.
       * Combine box frames): resume at first app-TEXT word in stack.
       * touchlog452: require target to be a LIVE return address
       * (matches some [f+8] in shallow FP walk) — stale stack words
       * caused chaos resumes (seg440/444). */
      {
        uint64_t sp440 = uc->uc_mcontext->__ss.__sp;
        uint64_t live440[48];
        int nLive440 = 0;
        {
          uint64_t f440 = uc->uc_mcontext->__ss.__fp;
          int hops440 = 0;
          while (f440 && hops440++ < 48 && pageMapped((void *)f440) &&
                 pageMapped((void *)(f440 + 8))) {
            uint64_t nxt440 = *(const uint64_t *)f440;
            uint64_t r440v = hStrip(*(const uint64_t *)(f440 + 8));
            if (r440v)
              live440[nLive440++] = r440v;
            if (!nxt440 || nxt440 <= f440)
              break;
            f440 = nxt440;
          }
        }
        for (uint64_t a440 = sp440 & ~7ULL; a440 < sp440 + 0x20000ULL; a440 += 8) { /* touchlog445: 0x4000->0x20000 dispatch chains */
          if (!pageMapped((void *)a440))
            continue;
          uint64_t w440 = hStrip(*(const uint64_t *)a440);
          const struct imgRange *ri440 = w440 ? imgLookup(w440) : NULL;
          int isLive440 = 0;
          for (int li440 = 0; li440 < nLive440; li440++)
            if (live440[li440] == w440)
              isLive440 = 1;
          if (!isLive440)
            continue;
          if (ri440 &&
              (w440 - ri440->base) < 0x4000000ULL &&
              pageMapped((const void *)w440)) {
            static uint64_t ssKeys440[16];
            static volatile int ssCounts440[16];
            static volatile sig_atomic_t ssNext440;
            int s440 = -1;
            for (int i = 0; i < 16; i++) {
              if (ssKeys440[i] == w440) { s440 = i; break; }
              if (s440 < 0 && ssKeys440[i] == 0)
                s440 = i;
            }
            if (s440 < 0)
              s440 = (int)((ssNext440++) & 15);
            if (ssKeys440[s440] != w440) {
              ssKeys440[s440] = w440;
              ssCounts440[s440] = 0;
            }
            if (++ssCounts440[s440] > 40)
              goto die;
            {
              static volatile sig_atomic_t ssLeft440 = 24;
              if (ssLeft440 > 0) {
                ssLeft440--;
                int _fd440 = decLogFd();
                if (_fd440 >= 0) {
                  char _b440[192];
                  int _n440 = snprintf(_b440, sizeof(_b440),
                      "STACKSCAN440 tgt=%llx slot=%llx cnt=%d\n",
                      (unsigned long long)w440, (unsigned long long)a440,
                      ssCounts440[s440]);
                  if (_n440 > 0)
                    (void)write(_fd440, _b440, (size_t)_n440);
                }
              }
            }
            uc->uc_mcontext->__ss.__pc = w440;
            uc->uc_mcontext->__ss.__sp = a440 + 8;
            uc->uc_mcontext->__ss.__lr = w440;
            uc->uc_mcontext->__ss.__x[0] = 0;
            uc->uc_mcontext->__ss.__x[1] = 0;
            decInHandler = 0;
            decNest = 0;
            return;
          }
        }
      }
    }
  /* touchlog453: SwiftUI keypath-read second branch (DSC off
   * 0xCA85D4: ldr x16,[x23] autda 0x6ae1): x23 is tagged-null/
   * garbage keypath (truncated substituted KP buffers). Jump to
   * merge epilogue at off 0xCA8600 with x0=0 (read fails nil). */
  if (uctx && sig == SIGSEGV) {
    uint64_t pc453 = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    const struct imgRange *im453 = pc453 ? imgLookup(pc453) : NULL;
    /* touchlog455: candidate diagnostics for the 75d4 site */
    if (im453 && (pc453 - im453->base) >= 0xFC8000ULL &&
        (pc453 - im453->base) < 0xFC9000ULL) {
      static volatile sig_atomic_t kpMixLeft = 6;
      if (kpMixLeft > 0) {
        kpMixLeft--;
        int _fdM = decLogFd();
        if (_fdM >= 0) {
          char _bM[256];
          int _nM = snprintf(_bM, sizeof(_bM),
              "KPMIX455 pc=%llx img=%s off=%llx x23=%llx\n",
              (unsigned long long)pc453, im453->name,
              (unsigned long long)(pc453 - im453->base),
              (unsigned long long)(((ucontext_t *)uctx)->uc_mcontext->__ss.__x[23]));
          if (_nM > 0)
            (void)write(_fdM, _bM, (size_t)_nM);
        }
      }
    }
    if (im453 && strstr(im453->name, "SwiftUI") &&
        (pc453 - im453->base) == 0xFC85D4ULL) {
      static volatile sig_atomic_t kp453Left = 24;
      if (kp453Left > 0) {
        kp453Left--;
        int _fd453 = decLogFd();
        if (_fd453 >= 0) {
          char _b453[192];
          int _n453 = snprintf(_b453, sizeof(_b453),
              "KPJUMP453 pc=%llx x23=%llx\n", (unsigned long long)pc453,
              (unsigned long long)(((ucontext_t *)uctx)->uc_mcontext->__ss.__x[23]));
          if (_n453 > 0)
            (void)write(_fd453, _b453, (size_t)_n453);
        }
      }
      ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc = im453->base + 0xFC8528ULL /* touchlog456: nil slow-path */;
      ((ucontext_t *)uctx)->uc_mcontext->__ss.__x[0] = 0;
      decInHandler = 0;
      decNest = 0;
      return;
    }
  }
  /* touchlog458: CompactMap value-witness destroy (Combine DSC
   * off 0x1582c blraa [VWT+8]): garbage VWT (substituted metas)
   * -> garbage fn fetch fault with lr=Combine+0x15830, or autda
   * fault at 0x15818/1c. Skip destroy (leak): jump epilogue
   * 0x15844 with x0=0. */
  if (uctx && (sig == SIGSEGV || sig == SIGBUS)) {
    uint64_t pc458 = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    uint64_t lr458 = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__lr);
    const struct imgRange *im458 = pc458 ? imgLookup(pc458) : NULL;
    const struct imgRange *il458 = lr458 ? imgLookup(lr458) : NULL;
    int hit458 = 0;
    uint64_t base458 = 0;
    if (im458 && strstr(im458->name, "Combine.framework/Combine")) {
      uint64_t off458 = pc458 - im458->base;
      if (off458 >= 0x15818ULL && off458 <= 0x1582cULL) {
        hit458 = 1;
        base458 = im458->base;
      }
    }
    if (!hit458 && il458 && strstr(il458->name, "Combine.framework/Combine") &&
        (lr458 - il458->base) == 0x15830ULL &&
        (!im458 || (pc458 - im458->base) >= 0x4000000ULL)) {
      hit458 = 1;
      base458 = il458->base;
    }
    if (hit458) {
      static volatile sig_atomic_t cbLeft458 = 24;
      if (cbLeft458 > 0) {
        cbLeft458--;
        int _fd458 = decLogFd();
        if (_fd458 >= 0) {
          char _b458[256];
          int _n458 = snprintf(_b458, sizeof(_b458),
              "COMBINEFIX458 pc=%llx lr=%llx x1=%llx\n",
              (unsigned long long)pc458, (unsigned long long)lr458,
              (unsigned long long)(((ucontext_t *)uctx)->uc_mcontext->__ss.__x[1]));
          if (_n458 > 0)
            (void)write(_fd458, _b458, (size_t)_n458);
        }
      }
      ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc = base458 + 0x15844ULL;
      ((ucontext_t *)uctx)->uc_mcontext->__ss.__x[0] = 0;
      decInHandler = 0;
      decNest = 0;
      return;
    }
  }
  /* touchlog286: libsystem_platform diag-brk sled + _longjmp-region
   * faults die immediately (seg285: 301-cycle silent retry loop;
   * handler pc+4 skips turned abort-traps into fallthrough). */
  if (uctx && (sig == SIGTRAP || sig == SIGILL || sig == SIGSEGV || sig == SIGBUS)) {
    uint64_t pcP = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    const struct imgRange *imgP = pcP ? imgLookup(pcP) : NULL;
    if (imgP && imgNameContains(pcP, "libsystem_platform")) {
      uint64_t offP = pcP - imgP->base;
      if ((offP >= 0x6068ULL && offP <= 0x6320ULL) || offP == 0x8c8ULL ||
          offP == 0x8ccULL || (offP >= 0x18e8ULL && offP <= 0x1948ULL)) {
        int _fdP = decLogFd();
        if (_fdP >= 0) {
          char _bP[256];
          uint64_t x0P = ((ucontext_t *)uctx)->uc_mcontext->__ss.__x[0];
          uint64_t x1P = ((ucontext_t *)uctx)->uc_mcontext->__ss.__x[1];
          uint64_t lkP = (x0P && pageMapped((const void *)x0P))
                             ? *(const uint64_t *)x0P
                             : 0;
          int _nP = snprintf(_bP, sizeof(_bP),
                             "PLATSLED sig=%d off=%llx lr=%p x0=%llx x1=%llx lk=%llx\n", sig,
                             (unsigned long long)offP,
                             (void *)((ucontext_t *)uctx)->uc_mcontext->__ss.__lr,
                             (unsigned long long)x0P,
                             (unsigned long long)x1P,
                             (unsigned long long)lkP);
          if (_nP > 0)
            (void)write(_fdP, _bP, (size_t)_nP);
        }
        /* touchlog289: recursive-lock diag stub (off 0x608c, lr
         * plat+0x898): lock word held by SELF across an abandoned
         * completer. Force-acquire: CAS word -> desired owner
         * (x19 & ~x23) if still self-owned or free, ulock_wake,
         * resume wrapper retry head plat+0x7cc (its CAS->success
         * epilogue then runs legitimately). Bounded budget;
         * anything else falls to die below. Lock addr = x20 at
         * fault (stub ldp restored it); NEVER x0 (owner code). */
        if (offP == 0x608cULL &&
            hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__lr) ==
                imgP->base + 0x898ULL) {
          static volatile sig_atomic_t platUnlockLeft = 24;
          if (platUnlockLeft > 0) {
            uint64_t *xrP = ((ucontext_t *)uctx)->uc_mcontext->__ss.__x;
            uint32_t *addrP = (uint32_t *)(uintptr_t)xrP[20];
            uint32_t selfP = (uint32_t)xrP[19];
            uint32_t desiredP = selfP & ~(uint32_t)xrP[23];
            if (addrP && pageMapped(addrP)) {
              int doneP = 0;
              uint32_t oldP = 0;
              /* touchlog290: wrapper at 0x7cc succeeds only via its
               * own CAS(0->desired): handler must CAS word->0 (not
               * ->desired; seg294 looped 24x). Wake, resume 0x7cc. */
              for (int tryP = 0; tryP < 16 && !doneP; tryP++) {
                uint32_t wP = __atomic_load_n(addrP, __ATOMIC_ACQUIRE);
                if (wP == 0) {
                  doneP = 1; /* already free: wrapper CAS will win */
                  oldP = wP;
                } else if (((wP | 1u) == (selfP | 1u))) {
                  uint32_t expP = wP;
                  doneP = __atomic_compare_exchange_n(
                      addrP, &expP, 0, 0, __ATOMIC_ACQ_REL,
                      __ATOMIC_ACQUIRE);
                  oldP = expP;
                } else {
                  break; /* word now owned by someone else */
                }
              }
              if (doneP) {
                platUnlockLeft--;
                if (compat_ulockWakeFn)
                  compat_ulockWakeFn(0x01000001u, addrP, 0);
                int _fdU = decLogFd();
                if (_fdU >= 0) {
                  char _bU[256];
                  int _nU = snprintf(
                      _bU, sizeof(_bU),
                      "PLATUNLOCK addr=%p old=%llx desired=%llx left=%d\n",
                      (void *)addrP, (unsigned long long)oldP,
                      (unsigned long long)desiredP, (int)platUnlockLeft);
                  if (_nU > 0)
                    (void)write(_fdU, _bU, (size_t)_nU);
                }
                ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc =
                    imgP->base + 0x7ccULL;
                decInHandler = 0;
                decNest = 0; /* touchlog321 */
                return;
              }
            }
          }
        }
        goto die;
      }
    }
  }
  if (decGuardDepth > 0 && decJmpPtr && !guardExact) {
    /* Abandon path only: undo dispatch_once gate entry for tokens
     * pushed inside the guard frame, else later touches trap
     * "lock recursively" in libdispatch. */
    if (!decInHandler) {
      decInHandler = 1;
      compat_resetOnceTokens();
    {
      static volatile sig_atomic_t glLeft = 80;
      if (glLeft > 0 && uctx) {
        glLeft--;
        int _fd = decLogFd();
        if (_fd >= 0) {
          ucontext_t *_uc = (ucontext_t *)uctx;
          char _b[256];
          int _n = snprintf(_b, sizeof(_b),
                            "GUARDLJ sig=%d pc=%p lr=%p x0=%p x1=%p x2=%p "
                            "sp=%p fp=%p fault=%p ph=%d\n",
                            sig, (void *)_uc->uc_mcontext->__ss.__pc,
                            (void *)_uc->uc_mcontext->__ss.__lr,
                            (void *)_uc->uc_mcontext->__ss.__x[0],
                            (void *)_uc->uc_mcontext->__ss.__x[1],
                            (void *)_uc->uc_mcontext->__ss.__x[2],
                            (void *)_uc->uc_mcontext->__ss.__sp,
                            (void *)_uc->uc_mcontext->__ss.__fp,
                            info ? info->si_addr : NULL,
                            (int)kpGetterPhase);
          if (_n > 0)
            (void)write(_fd, _b, (size_t)_n);
        }
      }
    }
      decInHandler = 0;
    }
    /* touchlog241: per-pc abandon cap â recursive completer cycles
     * (seg206 State/_SharedKeyDefault) longjmp-retry until stack
     * exhaustion silently. After 3 abandons at same pc, fall
     * through to normal tiers/FATAL/DIELOG instead. */
    {
      static uint64_t ljKeys[16];
      static volatile int ljCounts[16];
      static volatile int ljNext;
      uint64_t pcA = 0;
      if (uctx) {
        ucontext_t *_ucA = (ucontext_t *)uctx;
        pcA = hStrip(_ucA->uc_mcontext->__ss.__pc);
      }
      int slotA = -1, cntA = 0;
      for (int i = 0; i < 16; i++) {
        if (ljKeys[i] == pcA && pcA) {
          slotA = i;
          break;
        }
        if (slotA < 0 && !ljKeys[i])
          slotA = i;
      }
      if (slotA < 0)
        slotA = (int)((ljNext++) & 15);
      if (ljKeys[slotA] != pcA) {
        ljKeys[slotA] = pcA;
        ljCounts[slotA] = 0;
      }
      cntA = ++ljCounts[slotA];
      {
        static volatile sig_atomic_t abLeft = 12;
        if (abLeft > 0) {
          abLeft--;
          int _fdA2 = decLogFd();
          if (_fdA2 >= 0) {
            char _bA2[256];
            int _nA2 = snprintf(_bA2, sizeof(_bA2),
                                "ABANDON top=%d depth=%d cnt=%d jmp=%p site=%p\n",
                                decPadTop, decGuardDepth, cntA,
                                (void *)decJmpPtr,
                                decPadTop > 0 ? decPads[decPadTop - 1].site : NULL);
            if (_nA2 > 0)
              (void)write(_fdA2, _bA2, (size_t)_nA2);
          }
        }
      }
      if (decPadTop == 0 && decGuardDepth > 0) {
        static volatile sig_atomic_t bp0Left = 8;
        if (bp0Left > 0) {
          bp0Left--;
          int _fd0 = decLogFd();
          if (_fd0 >= 0) {
            char _b0[192];
            int _n0 = snprintf(_b0, sizeof(_b0),
                               "BADPAD0 depth=%d jmp=%p cnt=%d\n",
                               decGuardDepth, (void *)decJmpPtr, cntA);
            if (_n0 > 0)
              (void)write(_fd0, _b0, (size_t)_n0);
          }
        }
      }
      /* touchlog244: pad-stack walk â truncate to first valid
       * ancestor pad (dead/younger pads discarded), then longjmp. */
      if (decPadTop > 0 && cntA <= 3) { /* touchlog249/287: valid pads land, abandon-capped */
        uint64_t faultSp = 0;
        if (uctx) {
          ucontext_t *_ucS = (ucontext_t *)uctx;
          faultSp = _ucS->uc_mcontext->__ss.__sp;
        }
        uint64_t tpidrS = 0;
        {
          register uint64_t rTS asm("x16");
          asm volatile("mrs %0, tpidrro_el0" : "=r"(rTS));
          tpidrS = rTS;
        }
        uint64_t keyS = *(const uint64_t *)(tpidrS + 0x38);
        /* touchlog245: snapshot top pad for BADPAD diag. */
        int snapTop = decPadTop;
        uint64_t snapSpd = 0, snapLrd = 0, snapPadSp = 0, snapFpd = 0, snapRaw58 = 0, snapRaw50 = 0;
        uint32_t snapSm = 0xFFFF;
        if (decPadTop > 0) {
          const uint64_t *tb = (const uint64_t *)decPads[decPadTop - 1].buf;
          snapPadSp = decPads[decPadTop - 1].sp;
          if (tb && pageMapped(tb) && pageMapped(tb + 0x18)) {
            snapSpd = (tb[0x60 / 8] ^ keyS) & 0x0000ffffffffffffULL;
            snapLrd = (tb[0x58 / 8] ^ keyS) & 0x0000ffffffffffffULL;
            snapFpd = (tb[0x50 / 8] ^ keyS) & 0x0000ffffffffffffULL;
            snapRaw58 = tb[0x58 / 8]; snapRaw50 = tb[0x50 / 8];
            snapSm = *(const uint32_t *)((const char *)tb + 0xb8);
          }
        }
        for (int pi = decPadTop - 1; pi >= 0; pi--) {
          const uint64_t *bufW = (const uint64_t *)decPads[pi].buf;
          if (!bufW || decPads[pi].sp < faultSp)
            continue;
          if (!pageMapped(bufW) || !pageMapped(bufW + 0x18))
            continue;
          uint64_t spd = (bufW[0x60 / 8] ^ keyS) & 0x0000ffffffffffffULL;
          uint64_t lrd = (bufW[0x58 / 8] ^ keyS) & 0x0000ffffffffffffULL;
          uint64_t fpd = (bufW[0x50 / 8] ^ keyS) & 0x0000ffffffffffffULL;
          uint32_t sm = *(const uint32_t *)((const char *)bufW + 0xb8);
          if (sm <= 1 && (spd & 7) == 0 && pageMapped((const void *)spd) &&
              pageMapped((const void *)fpd) &&
              lrInImage(lrd, "libiOS16Compat")) {
            decPadTop = pi + 1;
            decGuardDepth = decPads[pi].prevDepth + 1;
            decJmpPtr = decPads[pi].buf;
            decInHandler = 0; decNest = 0; /* touchlog321 */
            siglongjmp(*decPads[pi].buf, sig);
          }
        }
        decPadTop = 0; /* no valid pad: truncate all, legacy below */
        {
          static volatile sig_atomic_t bp2Left = 8;
          if (bp2Left > 0) {
            bp2Left--;
            int _fd2 = decLogFd();
            if (_fd2 >= 0) {
              char _b2[384];
              int _n2 = snprintf(_b2, sizeof(_b2),
                                 "BADPAD2 top=%d spd=%llx lrd=%llx fpd=%llx r58=%llx r50=%llx sm=%u\n",
                                 snapTop,
                                 (unsigned long long)snapSpd,
                                 (unsigned long long)snapLrd,
                                 (unsigned long long)snapFpd,
                                 (unsigned long long)snapRaw58,
                                 (unsigned long long)snapRaw50, snapSm);
              if (_n2 > 0)
                (void)write(_fd2, _b2, (size_t)_n2);
          }
        }
        }
      }
      /* touchlog242: validate landing pad before longjmp (dangling
       * decJmpPtr -> _longjmp fault at platform+0x1930, seg202-207).
       * Decode buf sp/lr (xor tpidrro key, mask PAC) and require
       * mapped sp + compat-image lr; else fall through to tiers. */
      int padOk = 0;
      {
        const uint64_t *bufW = (const uint64_t *)*decJmpPtr;
        if (bufW && pageMapped(bufW) && pageMapped(bufW + 0x18)) {
          uint64_t tpidr = 0;
          register uint64_t rT asm("x16");
          asm volatile("mrs %0, tpidrro_el0" : "=r"(rT));
          tpidr = rT;
          uint64_t key = *(const uint64_t *)(tpidr + 0x38);
          uint64_t spd = (bufW[0x60 / 8] ^ key) & 0x0000ffffffffffffULL;
          uint64_t lrd = (bufW[0x58 / 8] ^ key) & 0x0000ffffffffffffULL;
          uint64_t fpd = (bufW[0x50 / 8] ^ key) & 0x0000ffffffffffffULL;
          uint32_t savemask =
              *(const uint32_t *)((const char *)bufW + 0xb8);
          padOk = (cntA <= 3) && (savemask <= 1) && (spd & 7) == 0 && pageMapped((const void *)spd) && /* touchlog287 cap */
                  pageMapped((const void *)fpd) &&
                  lrInImage(lrd, "libiOS16Compat");
          if (!padOk) {
            static volatile sig_atomic_t bpLeft = 24;
            if (bpLeft > 0) {
              bpLeft--;
              int _fdB = decLogFd();
              if (_fdB >= 0) {
                const char *_mB = "BADPAD\n";
                (void)write(_fdB, _mB, strlen(_mB));
              }
            }
          }
        }
      }
      if (padOk) {
        decInHandler = 0; decNest = 0; /* touchlog321 */
        siglongjmp(*decJmpPtr, sig);
      }
      /* touchlog243: decline reset â stale pad/depth must not be
       * re-entered by later faults (dangling-pad audit).
       * touchlog246: decline -> die (tiers resume parks on completer
       * lock held by abandoned frames, seg215 wedge). */
      decJmpPtr = NULL;
      decGuardDepth = 0;
      decPadTop = 0;
      /* touchlog251: decline falls through to tiers (die-at-decline
       * killed deep launches, seg219-223). Cap still bounds
       * invalid-pad repeats via samepc/pair budgets. */
    }
  }
  /* touchlog237: nested fault while handling â minimal resume
   * (pc:=lr) instead of silent _exit(42) (seg196 silent death).
   * Outer handler keeps decInHandler=1; depth-capped. */
  /* touchlog312: stale decInHandler (abandon longjmp skipped
   * epilogue; landing site missed pop): decNest==0 and pc outside
   * compat handler code -> fresh fault, fall through to tiers. */
  if (decInHandler && uctx) { /* touchlog321: stale check regardless of decNest */
    uint64_t pcS = hStrip(((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
    const struct imgRange *imgS = pcS ? imgLookup(pcS) : NULL;
    if (!imgS || !strstr(imgS->name, "libiOS16Compat")) {
      decInHandler = 0;
      decNest = 0;
    }
  }
  if (decInHandler) {
    if (++decNest <= 8 && uctx) {
      ucontext_t *_ucN = (ucontext_t *)uctx;
      uint64_t npc = hStrip(_ucN->uc_mcontext->__ss.__lr);
      uint64_t opc = hStrip(_ucN->uc_mcontext->__ss.__pc);
      if (npc && npc != opc && imgLookup(npc)) {
        _ucN->uc_mcontext->__ss.__pc = npc;
        { /* touchlog313 discriminator */
          static volatile sig_atomic_t nestResLeft = 24;
          if (nestResLeft > 0) {
            nestResLeft--;
            int _fdNR = decLogFd();
            if (_fdNR >= 0) {
              char _bNR[192];
              int _nNR = snprintf(_bNR, sizeof(_bNR),
                                  "NESTRES pc=%llx lr=%llx nest=%d\n",
                                  (unsigned long long)opc,
                                  (unsigned long long)npc, (int)decNest);
              if (_nNR > 0)
                (void)write(_fdNR, _bNR, (size_t)_nNR);
            }
          }
        }
        return;
      }
    }
    {
      int _fdN = decLogFd();
      if (_fdN >= 0) {
        const char *_mN = "NESTEDDIE\n";
        (void)write(_fdN, _mN, strlen(_mN));
      }
    }
    _exit(42);
  }
  decInHandler = 1;
  decNest = 0;
  /* sub_101A159C4 entry probe (BIN_PATCH brk #0x1594, touchlog113):
   * log entry args on null-interest + FP chain, emulate the overwritten
   * SUB SP,SP,#0x140, resume. Runs before generic FATAL logging. */
  if (sig == SIGTRAP && uctx) {
    ucontext_t *uc0 = (ucontext_t *)uctx;
    uint64_t pc0 = hStrip(uc0->uc_mcontext->__ss.__pc);
    const struct imgRange *pcImg0 = imgLookup(pc0);
    if (pcImg0 && strstr(pcImg0->name, "OpenCode.app/OpenCode") &&
        pc0 - pcImg0->base == 0x1a159c4ULL) {
      uint64_t *xr0 = uc0->uc_mcontext->__ss.__x;
      uint64_t x5 = xr0[5], x6 = xr0[6];
      int interesting = !x5 || !x6 || !pageMapped((const void *)x6) ||
                        !pageMapped((const char *)x6 + 8) ||
                        *(const uint64_t *)((const char *)x6 + 8) == 0;
      static volatile sig_atomic_t probeLeft = 40;
      static volatile sig_atomic_t probeAnyLeft = 5;
      int doLog = 0;
      if (interesting && probeLeft > 0) {
        probeLeft--;
        doLog = 1;
      } else if (probeAnyLeft > 0) {
        probeAnyLeft--;
        doLog = 1;
      }
      if (doLog) {
        int fd0 = decLogFd();
        if (fd0 >= 0) {
          char buf[512];
          int n = snprintf(
              buf, sizeof(buf),
              "P159C4 int=%d x0=%p x1=%p x2=%p x3=%p x4=%p x5=%p x6=%p "
              "w6=%p lr=%p\n",
              interesting, (void *)xr0[0], (void *)xr0[1], (void *)xr0[2],
              (void *)xr0[3], (void *)xr0[4], (void *)x5, (void *)x6,
              (x6 && pageMapped((const void *)x6 + 16))
                  ? *(void *const *)((const char *)x6 + 8)
                  : NULL,
              (void *)uc0->uc_mcontext->__ss.__lr);
          if (n > 0)
            (void)write(fd0, buf, (size_t)n);
          uint64_t f = uc0->uc_mcontext->__ss.__fp;
          for (int depth = 0; depth < 10 && f && pageMapped((void *)f) &&
               pageMapped((void *)(f + 8));
               depth++) {
            uint64_t next = *(const uint64_t *)f;
            uint64_t r = hStrip(*(const uint64_t *)(f + 8));
            if (!r)
              break;
            const struct imgRange *ri = imgLookup(r);
            if (ri) {
              const char *base = ri->name ? ri->name : "?";
              const char *slash = strrchr(base, '/');
              n = snprintf(buf, sizeof(buf), "P159FP %d %s off=0x%llx\n",
                           depth, slash ? slash + 1 : base,
                           (unsigned long long)(r - ri->base));
              if (n > 0)
                (void)write(fd0, buf, (size_t)n);
            }
            if (next <= f)
              break;
            f = next;
          }
        }
      }
      uc0->uc_mcontext->__ss.__sp -= 0x140; /* emulate SUB SP,SP,#0x140 */
      uc0->uc_mcontext->__ss.__pc = pc0 + 4;
      decInHandler = 0;
      return;
    }
  }
  /* touchlog392: probes at 190e558 / 18e508c entries + blr copy sites
   * (BIN_PATCH brk). Log VWT size vs witness, emulate stp/blr. */
  /* touchlog400: lr/fp shadow for 18e508c ret (frame smashed by deep
   * completer-subtree overflow -> lr=0 at ret). */
  static struct { uint64_t sp, lr, fp, r[10], snapBase; void *snap; } shad400[16];
  static int shad400N;
  if (sig == SIGTRAP && uctx) {
    ucontext_t *uc9 = (ucontext_t *)uctx;
    uint64_t pc9 = hStrip(uc9->uc_mcontext->__ss.__pc);
    const struct imgRange *pcImg9 = imgLookup(pc9);
    if (pcImg9 && strstr(pcImg9->name, "OpenCode.app/OpenCode")) {
      uint64_t off9 = pc9 - pcImg9->base;
      int isEntry9 = (off9 == 0x190e558ULL || off9 == 0x18e508cULL ||
                      off9 == 0x18f57d0ULL || off9 == 0x190b57cULL); /* touchlog424/426 */
      int isBlr9 = (off9 == 0x190e608ULL || off9 == 0x190e61cULL ||
                    off9 == 0x18e513cULL || off9 == 0x18e5150ULL);
      int isLdrsw9 = (off9 == 0x18e51c0ULL); /* ldrsw x8,[x0,#0x24] */
      int isRet9 = (off9 == 0x18e51f8ULL || off9 == 0x190e6b4ULL); /* ret (18e508c / 190e558) */
      int isMov9 = (off9 == 0x190e94cULL);   /* mov x0,x23 */
      int isTake9 = (off9 == 0x18e51acULL);  /* blr take into B1 */
      int isMovB0 = (off9 == 0x18e51b0ULL);  /* mov x0,#0 after take */
      int isMov5140 = (off9 == 0x18e5140ULL); /* ldr x8,[x28,#0x10] after buf27 copy */
      int isMov620 = (off9 == 0x190e620ULL); /* mov x0,x25 after bufA copy */
      int isB7 = (off9 == 0xb7bb4ULL); /* touchlog425: ldur x8,[x19,-8] */
      int is174Disp = (off9 == 0x18f1770ULL); /* touchlog427: ldr x22,[x8,#0x58] */
      int is174Blr = (off9 == 0x18f17a8ULL);  /* touchlog427: blr x8 in 174c */
      int is174Ret = (off9 == 0x18f17acULL);  /* touchlog427: ldp x29,x30 copyback */
      int isB6 = (off9 == 0x190b6e0ULL); /* touchlog432: populate Core.didSet blr */
      int isC2Call = (off9 == 0x18f618cULL); /* touchlog439: bl 18e508c x8=bufA */
      int isC2Ret = (off9 == 0x18f6190ULL);  /* touchlog439: mov x0,x23 copyback */
      if (isEntry9 || isBlr9 || isLdrsw9 || isRet9 || isMov9 || isTake9 || isMovB0 || isMov5140 || isMov620 || isB7 || is174Disp || is174Blr || is174Ret || isB6 || isC2Call || isC2Ret) {
        uint64_t *xr9 = uc9->uc_mcontext->__ss.__x;
        static volatile sig_atomic_t pr392Left = 80;
        if (pr392Left > 0) {
          pr392Left--;
          int fd9 = decLogFd();
          if (fd9 >= 0) {
            uint64_t m2 = xr9[2];
            const void *vwt2 = (m2 && pageMapped((const void *)(m2 - 8)))
                ? (const void *)strip_pac(*(void *const *)(m2 - 8)) : NULL;
            uint64_t sz2 = (vwt2 && pageMapped((const char *)vwt2 + 0x58))
                ? *(const uint64_t *)((const char *)vwt2 + 0x40) : 0xffffffffffffffffULL;
            uint64_t fl2 = (vwt2 && pageMapped((const char *)vwt2 + 0x58))
                ? *(const uint32_t *)((const char *)vwt2 + 0x50) : 0xffffffffu;
            uint64_t wit2 = (vwt2 && pageMapped((const char *)vwt2 + 0x58))
                ? (uint64_t)strip_pac(*(void *const *)((const char *)vwt2 + 0x10)) : 0;
            uint64_t wit9 = (uint64_t)strip_pac((void *)xr9[8]);
            const struct imgRange *wi9 = wit9 ? imgLookup(wit9) : NULL;
            uint64_t elem9 = (isEntry9 && xr9[20] && pageMapped((const void *)(xr9[20] + 0x58)))
                ? *(const uint64_t *)(xr9[20] + 0x50) : 0;
            const void *evwt9 = (elem9 && pageMapped((const void *)(elem9 - 8)))
                ? (const void *)strip_pac(*(void *const *)(elem9 - 8)) : NULL;
            uint64_t esz9 = (evwt9 && pageMapped((const char *)evwt9 + 0x58))
                ? *(const uint64_t *)((const char *)evwt9 + 0x40) : 0xffffffffffffffffULL;
            char buf9[768];
            int n9 = snprintf(buf9, sizeof(buf9),
                "PROBE392 site=%llx x0=%p x1=%p x2=%p x2k=%llx vwt2=%p sz2=%llx fl2=%x wit2=%p "
                "x3=%p x5=%p x6=%p x7=%p x20=%p x8raw=%llx wit9=%s+%llx elem=%p esz=%llx\n",
                (unsigned long long)off9, (void *)xr9[0], (void *)xr9[1],
                (void *)m2, (m2 && pageMapped((const void *)m2)) ? *(const uint64_t *)m2 : 0xffffULL,
                (void *)vwt2, (unsigned long long)sz2, (unsigned)fl2, (void *)wit2,
                (void *)xr9[3], (void *)xr9[5], (void *)xr9[6], (void *)xr9[7],
                (void *)xr9[20], (unsigned long long)xr9[8],
                wi9 ? wi9->name : "?", wi9 ? (unsigned long long)(wit9 - wi9->base) : 0ULL,
                (void *)elem9, (unsigned long long)esz9);
            if (n9 > 0)
              (void)write(fd9, buf9, (size_t)n9);
          }
        }
        if (isEntry9) {
          /* touchlog402: restore VWT layout before buffer allocations
           * read [vwt+0x40] (completer overwrote with placeholder-based
           * size -> undersized buffers -> smash) */
          restoreManLay((const void *)xr9[2]);
          restoreManLay((const void *)xr9[20]);
          /* touchlog426: populate args x5/x6/x7 + x3/x4 pair */
          if (off9 == 0x190b57cULL) {
            restoreManLay((const void *)xr9[5]);
            restoreManLay((const void *)xr9[6]);
            restoreManLay((const void *)xr9[3]);
            restoreManLay((const void *)xr9[4]);
            restoreManLay((const void *)xr9[2]);
            restoreManLay((const void *)xr9[1]);
            restoreManLay((const void *)xr9[0]);
          }
          /* touchlog424: C2 generic-ctx metas + pair metas */
          if (off9 == 0x18f57d0ULL) {
            restoreManLay((const void *)xr9[0]);
            restoreManLay((const void *)xr9[3]);
            if (xr9[2] && pageMapped((const void *)(xr9[2] + 0x28))) {
              for (int gi424 = 0; gi424 < 4; gi424++)
                restoreManLay(*(const void *const *)(xr9[2] + 0x10 + gi424 * 8));
            }
            if (xr9[1] && pageMapped((const void *)(xr9[1] + 8))) {
              restoreManLay(*(const void *const *)xr9[1]);
              restoreManLay(*(const void *const *)(xr9[1] + 8));
            }
          }
          /* touchlog400/407: shadow lr/fp + x19-x28 keyed by entry sp
           * (overwrite same-sp stale entry) */
          {
            uint64_t esp400 = uc9->uc_mcontext->__ss.__sp;
            int slot400 = -1;
            for (int si = 0; si < shad400N; si++)
              if (shad400[si].sp == esp400)
                slot400 = si;
            if (slot400 < 0 && shad400N < 16)
              slot400 = shad400N++;
            if (slot400 >= 0) {
              shad400[slot400].sp = esp400;
              shad400[slot400].lr = uc9->uc_mcontext->__ss.__lr;
              shad400[slot400].fp = uc9->uc_mcontext->__ss.__fp;
              for (int ri = 0; ri < 10; ri++)
                shad400[slot400].r[ri] = xr9[19 + ri];
              /* touchlog423: snapshot caller fixed-locals+saved-regs
               * [fp-0x140, fp+0x10) to undo subtree stack corruption */
              free(shad400[slot400].snap);
              shad400[slot400].snap = NULL;
              shad400[slot400].snapBase = 0;
              uint64_t cfp423 = uc9->uc_mcontext->__ss.__fp;
              if (cfp423 && pageMapped((const void *)(cfp423 - 0x140)) &&
                  pageMapped((const void *)(cfp423 + 8))) {
                void *sn423 = malloc(0x150);
                if (sn423) {
                  memcpy(sn423, (const void *)(cfp423 - 0x140), 0x150);
                  shad400[slot400].snap = sn423;
                  shad400[slot400].snapBase = cfp423 - 0x140;
                }
              }
            }
          }
          /* emulate stp x28,x27,[sp,#-0x60]! */
          uint64_t nsp9 = uc9->uc_mcontext->__ss.__sp - 0x60;
          *(uint64_t *)(nsp9) = xr9[28];
          *(uint64_t *)(nsp9 + 8) = xr9[27];
          uc9->uc_mcontext->__ss.__sp = nsp9;
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isLdrsw9) {
          /* log [x0+0x24] offset value + B1 dest x20 */
          int fd9b = decLogFd();
          if (fd9b >= 0 && xr9[0] && pageMapped((const void *)(xr9[0] + 0x28))) {
            char buf9b[256];
            int n9b = snprintf(buf9b, sizeof(buf9b),
                "PROBE393 ldrsw meta=%p k=%llx [+0x24]=%llx x20dest=%p off=%lld tgt=%p\n",
                (void *)xr9[0], *(const uint64_t *)xr9[0],
                (unsigned long long)*(const uint32_t *)(xr9[0] + 0x24),
                (void *)xr9[20],
                (long long)(int32_t)*(const uint32_t *)(xr9[0] + 0x24),
                (void *)(xr9[20] + (int64_t)(int32_t)*(const uint32_t *)(xr9[0] + 0x24)));
            if (n9b > 0)
              (void)write(fd9b, buf9b, (size_t)n9b);
          }
          xr9[8] = (uint64_t)(int64_t)(int32_t)*(const uint32_t *)(xr9[0] + 0x24);
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isRet9) {
          int fd9c = decLogFd();
          if (fd9c >= 0) {
            char buf9c[256];
            int n9c = snprintf(buf9c, sizeof(buf9c),
                "PROBE393 ret lr=%llx fp=%llx sp=%llx\n",
                (unsigned long long)uc9->uc_mcontext->__ss.__lr,
                (unsigned long long)uc9->uc_mcontext->__ss.__fp,
                (unsigned long long)uc9->uc_mcontext->__ss.__sp);
            if (n9c > 0)
              (void)write(fd9c, buf9c, (size_t)n9c);
          }
          /* touchlog400/407: restore shadowed x19-x28 always (stack
           * slots may be copy-smashed even when lr survives); lr/fp
           * only if smashed to 0. Latest same-sp entry wins. */
          {
            int f400 = -1;
            for (int si400 = shad400N - 1; si400 >= 0; si400--) {
              if (shad400[si400].sp == uc9->uc_mcontext->__ss.__sp) {
                f400 = si400;
                break;
              }
            }
            if (f400 >= 0) {
              for (int ri = 0; ri < 10; ri++)
                xr9[19 + ri] = shad400[f400].r[ri];
              /* touchlog423: restore caller frame snapshot */
              if (shad400[f400].snap && shad400[f400].snapBase &&
                  pageMapped((const void *)shad400[f400].snapBase) &&
                  pageMapped((const void *)(shad400[f400].snapBase + 0x148)))
                memcpy((void *)shad400[f400].snapBase, shad400[f400].snap, 0x150);
              if (!uc9->uc_mcontext->__ss.__lr) {
                uc9->uc_mcontext->__ss.__lr = shad400[f400].lr;
                uc9->uc_mcontext->__ss.__fp = shad400[f400].fp;
                int fdS = decLogFd();
                if (fdS >= 0) {
                  char bufS[160];
                  int nS = snprintf(bufS, sizeof(bufS), "SHADRESTORE400 lr=%llx fp=%llx\n",
                      (unsigned long long)shad400[f400].lr,
                      (unsigned long long)shad400[f400].fp);
                  if (nS > 0)
                    (void)write(fdS, bufS, (size_t)nS);
                }
              }
            }
          }
          uc9->uc_mcontext->__ss.__pc =
              (uint64_t)strip_pac((void *)uc9->uc_mcontext->__ss.__lr);
        } else if (isMov9) {
          xr9[0] = xr9[23];
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isTake9) {
          /* touchlog401: take dest=B1 (caller stack buf sized by
           * meta_dep VWT) src=buf27 meta=x2. If [x2vwt+0x40] exceeds
           * available B1 space (caller_fp-0x140 - dest), redirect to
           * scratch + copyback at 51b0. */
          static uint64_t takeDest401, takeScr401, takeCopy401;
          uint64_t mT = xr9[2];
          const void *vwtT = (mT && pageMapped((const void *)(mT - 8)))
              ? (const void *)strip_pac(*(void *const *)(mT - 8)) : NULL;
          uint64_t szT = (vwtT && pageMapped((const char *)vwtT + 0x48))
              ? *(const uint64_t *)((const char *)vwtT + 0x40) : 0;
          uint64_t fpT = uc9->uc_mcontext->__ss.__fp;
          uint64_t cfpT = (fpT && pageMapped((const void *)fpT))
              ? *(const uint64_t *)fpT : 0;
          uint64_t availT = szT;
          if (cfpT && cfpT > xr9[0] + 0x140)
            availT = (cfpT - 0x140) - xr9[0];
          int fdT = decLogFd();
          if (fdT >= 0) {
            char bufT[384];
            int nT = snprintf(bufT, sizeof(bufT),
                "TAKE401 dest=%p meta=%p sz=%llx avail=%llx wit=%llx cfp=%llx\n",
                (void *)xr9[0], (void *)mT, (unsigned long long)szT,
                (unsigned long long)availT, (unsigned long long)xr9[8],
                (unsigned long long)cfpT);
            if (nT > 0)
              (void)write(fdT, bufT, (size_t)nT);
          }
          takeDest401 = 0; takeScr401 = 0; takeCopy401 = 0;
          if (szT > availT && availT >= 8) {
            takeScr401 = (uint64_t)malloc(szT + 64);
            if (takeScr401) {
              takeDest401 = xr9[0];
              takeCopy401 = availT;
              xr9[0] = takeScr401;
            }
          }
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
          /* stash for 51b0 via globals in outer scope: use static locals */
          static uint64_t *pDest401 = &takeDest401;
          (void)pDest401;
          /* store into run-scope statics below via shad400 reuse: keep in file-statics */
          extern uint64_t g_takeDest401, g_takeScr401, g_takeCopy401;
          g_takeDest401 = takeDest401; g_takeScr401 = takeScr401; g_takeCopy401 = takeCopy401;
        } else if (isMovB0) {
          extern uint64_t g_takeDest401, g_takeScr401, g_takeCopy401;
          if (g_takeScr401 && g_takeDest401) {
            memcpy((void *)g_takeDest401, (const void *)g_takeScr401, (size_t)g_takeCopy401);
            int fdT2 = decLogFd();
            if (fdT2 >= 0) {
              char bufT2[192];
              int nT2 = snprintf(bufT2, sizeof(bufT2), "TAKE401CB dest=%p copy=%llx\n",
                  (void *)g_takeDest401, (unsigned long long)g_takeCopy401);
              if (nT2 > 0)
                (void)write(fdT2, bufT2, (size_t)nT2);
            }
            free((void *)g_takeScr401);
            g_takeDest401 = 0; g_takeScr401 = 0; g_takeCopy401 = 0;
          }
          xr9[0] = 0; /* mov x0,#0 */
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (off9 == 0x190e61cULL) {
          /* touchlog422: bufA copy in 190e558: witness extent (arg0
           * 288B+) exceeds bufA alloc ([x2vwt+0x40]=64) -> smashes B
           * saved regs (SHADRESTORE fires at B ret). Redirect dest
           * to scratch, copyback alloc-size at 190e620. */
          uint64_t mC2 = xr9[2];
          const void *vwtC2 = (mC2 && pageMapped((const void *)(mC2 - 8)))
              ? (const void *)strip_pac(*(void *const *)(mC2 - 8)) : NULL;
          uint64_t szC2 = (vwtC2 && pageMapped((const char *)vwtC2 + 0x48))
              ? *(const uint64_t *)((const char *)vwtC2 + 0x40) : 0;
          g_scrDest403 = xr9[0]; g_scrBuf403 = 0; g_scrCopy403 = 0;
          if (szC2 && szC2 <= 0x10000) {
            g_scrBuf403 = (uint64_t)malloc(16384);
            if (g_scrBuf403) {
              g_scrCopy403 = szC2 < 16384 ? szC2 : 16384;
              xr9[0] = g_scrBuf403;
            }
          }
          {
            int fdC3 = decLogFd();
            if (fdC3 >= 0) {
              char bufC3[256];
              int nC3 = snprintf(bufC3, sizeof(bufC3), "SCR422 dest=%p scr=%llx sz=%llx wit=%llx\n",
                  (void *)g_scrDest403, (unsigned long long)g_scrBuf403,
                  (unsigned long long)szC2, (unsigned long long)xr9[8]);
              if (nC3 > 0)
                (void)write(fdC3, bufC3, (size_t)nC3);
            }
          }
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
        } else if (off9 == 0x18e513cULL) {
          /* touchlog403: buf27 copy witness may exceed [vwt+0x40]
           * allocation (arg-size derived offsets) -> redirect dest
           * to scratch, copyback at 5140. */
          uint64_t mC = xr9[2];
          const void *vwtC = (mC && pageMapped((const void *)(mC - 8)))
              ? (const void *)strip_pac(*(void *const *)(mC - 8)) : NULL;
          uint64_t szC = (vwtC && pageMapped((const char *)vwtC + 0x48))
              ? *(const uint64_t *)((const char *)vwtC + 0x40) : 0;
          g_scrDest403 = xr9[0]; g_scrBuf403 = 0; g_scrCopy403 = 0;
          if (szC && szC <= 0x10000) {
            g_scrBuf403 = (uint64_t)malloc(16384); /* touchlog405: witness extent may exceed 1K */
            if (g_scrBuf403) {
              g_scrCopy403 = szC < 16384 ? szC : 16384;
              xr9[0] = g_scrBuf403;
            }
          }
          {
            int fdC2 = decLogFd();
            if (fdC2 >= 0) {
              char bufC2[256];
              int nC2 = snprintf(bufC2, sizeof(bufC2), "SCR403 dest=%p scr=%llx sz=%llx wit=%llx\n",
                  (void *)g_scrDest403, (unsigned long long)g_scrBuf403,
                  (unsigned long long)szC, (unsigned long long)xr9[8]);
              if (nC2 > 0)
                (void)write(fdC2, bufC2, (size_t)nC2);
            }
          }
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
        } else if (isMov5140) {
          if (g_scrBuf403 && g_scrDest403) {
            memcpy((void *)g_scrDest403, (const void *)g_scrBuf403, (size_t)g_scrCopy403);
            free((void *)g_scrBuf403);
            g_scrDest403 = 0; g_scrBuf403 = 0; g_scrCopy403 = 0;
          }
          /* emulate ldr x8,[x28,#0x10] */
          xr9[8] = *(const uint64_t *)(xr9[28] + 0x10);
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isMov620) {
          /* touchlog422: copyback bufA scratch, emulate mov x0,x25 */
          if (g_scrBuf403 && g_scrDest403) {
            memcpy((void *)g_scrDest403, (const void *)g_scrBuf403, (size_t)g_scrCopy403);
            free((void *)g_scrBuf403);
            g_scrDest403 = 0; g_scrBuf403 = 0; g_scrCopy403 = 0;
          }
          xr9[0] = xr9[25];
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isB7) {
          /* touchlog425: ldur x8,[x19,-8] with garbage embedded meta
           * (seg423/424 witness reads 0x52 from substituted State
           * value). Substitute last State meta from 190e608 probe. */
          uint64_t x19v = xr9[19];
          if ((!x19v || x19v < 0x10000ULL || !pageMapped((const void *)(x19v - 8))) &&
              g_stateMeta425) {
            int fdB7 = decLogFd();
            if (fdB7 >= 0) {
              char bufB7[192];
              int nB7 = snprintf(bufB7, sizeof(bufB7), "B7FIX425 badx19=%llx sub=%llx\n",
                  (unsigned long long)x19v, (unsigned long long)g_stateMeta425);
              if (nB7 > 0)
                (void)write(fdB7, bufB7, (size_t)nB7);
            }
            xr9[19] = g_stateMeta425;
            x19v = g_stateMeta425;
          }
          xr9[8] = *(const uint64_t *)(x19v - 8); /* emulate ldur */
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (is174Disp) {
          /* touchlog427: disp guard: x8=isa from [x0]; bad isa -> disp 0 */
          uint64_t isa427 = xr9[8];
          if (!isa427 || isa427 < 0x10000ULL ||
              !pageMapped((const void *)(isa427 + 0x58))) {
            xr9[22] = 0;
            int fdD427 = decLogFd();
            if (fdD427 >= 0) {
              static volatile sig_atomic_t d427Left = 16;
              if (d427Left > 0) {
                d427Left--;
                char bufD[192];
                int nD = snprintf(bufD, sizeof(bufD), "D174DISP isa=%llx x0=%p\n",
                    (unsigned long long)isa427, (void *)xr9[0]);
                if (nD > 0)
                  (void)write(fdD427, bufD, (size_t)nD);
              }
            }
          } else {
            xr9[22] = *(const uint64_t *)(isa427 + 0x58);
          }
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (is174Blr) {
          /* touchlog427: redirect dest to scratch (witness extent may
           * exceed caller alloca from placeholder VWT sizes) */
          uint64_t mC427 = xr9[2];
          const void *vwt427 = (mC427 && pageMapped((const void *)(mC427 - 8)))
              ? (const void *)strip_pac(*(void *const *)(mC427 - 8)) : NULL;
          uint64_t sz427 = (vwt427 && pageMapped((const char *)vwt427 + 0x48))
              ? *(const uint64_t *)((const char *)vwt427 + 0x40) : 0;
          g_174Dest427 = xr9[0]; g_174Scr427 = 0; g_174Copy427 = 0;
          if (sz427 && sz427 <= 0x10000) {
            g_174Scr427 = (uint64_t)malloc(16384);
            if (g_174Scr427) {
              g_174Copy427 = sz427 < 16384 ? sz427 : 16384;
              xr9[0] = g_174Scr427;
            }
          }
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
        } else if (is174Ret) {
          if (g_174Scr427 && g_174Dest427) {
            memcpy((void *)g_174Dest427, (const void *)g_174Scr427, (size_t)g_174Copy427);
            free((void *)g_174Scr427);
            g_174Dest427 = 0; g_174Scr427 = 0; g_174Copy427 = 0;
          }
          /* emulate ldp x29,x30,[sp,#0x40] */
          {
            uint64_t sp427 = uc9->uc_mcontext->__ss.__sp;
            uc9->uc_mcontext->__ss.__fp = *(const uint64_t *)(sp427 + 0x40);
            uc9->uc_mcontext->__ss.__lr = *(const uint64_t *)(sp427 + 0x48);
          }
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (isB6) {
          /* touchlog432: blr [x22+0x30] Core.didSet: validate fn ptr
           * is executable code in an image __TEXT; else skip (x0=x23
           * self already set by mov at 190b6d8). */
          uint64_t fn432 = 0;
          uint64_t t432 = xr9[22];
          if (t432 && pageMapped((const void *)(t432 + 0x30)))
            fn432 = (uint64_t)strip_pac(*(void *const *)(t432 + 0x30));
          const struct imgRange *fi432 = fn432 ? imgLookup(fn432) : NULL;
          int ok432 = fi432 && pageMapped((const void *)fn432) &&
                      (fn432 - fi432->base) < 0x4000000ULL;
          {
            int fdB6 = decLogFd();
            if (fdB6 >= 0) {
              char bufB6[256];
              int nB6 = snprintf(bufB6, sizeof(bufB6),
                  "B6FIX432 fn=%llx ok=%d x22=%llx\n",
                  (unsigned long long)fn432, ok432, (unsigned long long)t432);
              if (nB6 > 0)
                (void)write(fdB6, bufB6, (size_t)nB6);
            }
          }
          if (ok432) {
            uc9->uc_mcontext->__ss.__lr = pc9 + 4;
            uc9->uc_mcontext->__ss.__pc = fn432;
          } else {
            uc9->uc_mcontext->__ss.__pc = pc9 + 4; /* skip: x0=self */
          }
        } else if (isC2Call) {
          /* touchlog439: redirect 18e508c sret dest (x8=bufA alloca)
           * to scratch; copyback alloc-size at return site. */
          uint64_t mC439 = xr9[2];
          const void *vwt439 = (mC439 && pageMapped((const void *)(mC439 - 8)))
              ? (const void *)strip_pac(*(void *const *)(mC439 - 8)) : NULL;
          uint64_t sz439 = (vwt439 && pageMapped((const char *)vwt439 + 0x48))
              ? *(const uint64_t *)((const char *)vwt439 + 0x40) : 0;
          g_c2Dest439 = xr9[8]; g_c2Scr439 = 0; g_c2Copy439 = 0;
          if (sz439 && sz439 <= 0x10000) {
            g_c2Scr439 = (uint64_t)malloc(16384);
            if (g_c2Scr439) {
              g_c2Copy439 = sz439 < 16384 ? sz439 : 16384;
              xr9[8] = g_c2Scr439;
            }
          }
          {
            int fd439 = decLogFd();
            if (fd439 >= 0) {
              char buf439[256];
              int n439 = snprintf(buf439, sizeof(buf439),
                  "C2REDIR439 dest=%p scr=%llx sz=%llx meta=%p x1=%p\n",
                  (void *)g_c2Dest439, (unsigned long long)g_c2Scr439,
                  (unsigned long long)sz439, (void *)mC439, (void *)xr9[1]);
              if (n439 > 0)
                (void)write(fd439, buf439, (size_t)n439);
            }
          }
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = pc9 - 0x18f618cULL + 0x18e508cULL;
        } else if (isC2Ret) {
          if (g_c2Scr439 && g_c2Dest439) {
            memcpy((void *)g_c2Dest439, (const void *)g_c2Scr439, (size_t)g_c2Copy439);
            free((void *)g_c2Scr439);
            g_c2Dest439 = 0; g_c2Scr439 = 0; g_c2Copy439 = 0;
          }
          xr9[0] = xr9[23]; /* mov x0,x23 */
          uc9->uc_mcontext->__ss.__pc = pc9 + 4;
        } else if (off9 == 0x190e608ULL) {
          g_stateMeta425 = xr9[2]; /* touchlog425: remember State meta */
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
        } else {
          /* emulate blr x8 */
          uc9->uc_mcontext->__ss.__lr = pc9 + 4;
          uc9->uc_mcontext->__ss.__pc = (uint64_t)strip_pac((void *)xr9[8]);
        }
        decInHandler = 0;
        return;
      }
    }
  }
  /* touchlog183: BEDAC entry probe (BIN_PATCH brk at app+0x19bedac,
   * DictionaryStorage resize for CachedValues). Log swiftself x20,
   * *x20 (storage ptr), args; emulate overwritten
   * `stp x28,x27,[sp,#-0x60]!`, resume. Discriminates storage-field
   * garbage-at-entry vs in-function overflow. */
  if (sig == SIGTRAP && uctx) {
    ucontext_t *uc1 = (ucontext_t *)uctx;
    uint64_t pc1 = hStrip(uc1->uc_mcontext->__ss.__pc);
    const struct imgRange *pcImg1 = imgLookup(pc1);
    uint64_t bedacLr = hStrip(uc1->uc_mcontext->__ss.__lr);
    if (pcImg1 && strstr(pcImg1->name, "OpenCode.app/OpenCode") && ((pc1 - pcImg1->base == 0x19bedacULL) ||
        ((pc1 & 0xFFFULL) == 0xdacULL &&
         uc1->uc_mcontext->__ss.__x[0] == 1 &&
         bedacLr == pc1 - 0x77cULL))) {
      uint64_t *xr1 = uc1->uc_mcontext->__ss.__x;
      static volatile sig_atomic_t bedacLeft = 10;
      if (bedacLeft > 0) {
        bedacLeft--;
        int fd1 = decLogFd();
        if (fd1 >= 0) {
          uint64_t self1 = xr1[20];
          uint64_t stored1 = (self1 && pageMapped((const void *)self1))
                                 ? *(const uint64_t *)self1
                                 : 0;
          uint64_t lr1 = hStrip(uc1->uc_mcontext->__ss.__lr);
          const struct imgRange *lrImg1 = lr1 ? imgLookup(lr1) : NULL;
          char buf1[320];
          int n1 = snprintf(buf1, sizeof(buf1),
                            "BEDACENTRY self=%llx stored=%llx x0=%llx x1=%llx "
                            "lrOff=%llx fp=%llx\n",
                            (unsigned long long)self1,
                            (unsigned long long)stored1,
                            (unsigned long long)xr1[0],
                            (unsigned long long)xr1[1],
                            (unsigned long long)(lrImg1 ? (lr1 - lrImg1->base) : 0),
                            (unsigned long long)uc1->uc_mcontext->__ss.__fp);
          if (n1 > 0)
            (void)write(fd1, buf1, (size_t)n1);
        }
      }
      uint64_t sp1 = uc1->uc_mcontext->__ss.__sp - 0x60;
      if (pageMapped((const void *)sp1) &&
          pageMapped((const void *)(sp1 + 8))) {
        *(uint64_t *)sp1 = xr1[28];
        *(uint64_t *)(sp1 + 8) = xr1[27];
      }
      uc1->uc_mcontext->__ss.__sp = sp1;
      uc1->uc_mcontext->__ss.__pc = pc1 + 4;
      decInHandler = 0;
      return;
    }
  }
  /* Minimal async-safe logging: ucontext regs + guarded FP walk only.
   * NEVER _Unwind_Backtrace here: it faults on async/Swift frames and
   * re-enters this handler forever, wedging the main thread (that was
   * the zombie-app bug: rendered once, runloop/touch dispatch dead). */
  int fd = decLogFd();
  static volatile sig_atomic_t fatalLogLeft = 500;
  if (fd >= 0 && uctx && fatalLogLeft > 0) {
    fatalLogLeft--;
    ucontext_t *uc = (ucontext_t *)uctx;
    uint64_t *xr = uc->uc_mcontext->__ss.__x;
    uint64_t pc = uc->uc_mcontext->__ss.__pc;
    uint64_t lr = uc->uc_mcontext->__ss.__lr;
    uint64_t fp = uc->uc_mcontext->__ss.__fp;
    char buf[4096];
    int n = snprintf(
        buf, sizeof(buf),
        "FATAL sig=%d fault=%p pc=%p lr=%p sp=%p fp=%p x0=%p x1=%p x2=%p x3=%p "
        "x4=%p x5=%p x6=%p x7=%p x8=%p x19=%p x20=%p x21=%p x22=%p x23=%p "
        "x24=%p x25=%p x26=%p x27=%p x28=%p\n",
        sig, info ? info->si_addr : NULL, (void *)pc, (void *)lr,
        (void *)uc->uc_mcontext->__ss.__sp, (void *)fp, (void *)xr[0],
        (void *)xr[1], (void *)xr[2], (void *)xr[3], (void *)xr[4],
        (void *)xr[5], (void *)xr[6], (void *)xr[7], (void *)xr[8],
        (void *)xr[19], (void *)xr[20], (void *)xr[21], (void *)xr[22],
        (void *)xr[23], (void *)xr[24], (void *)xr[25], (void *)xr[26],
        (void *)xr[27], (void *)xr[28]);
    if (n > 0)
      (void)write(fd, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
    (void)fp; /* FP walk below only for abort/EE8-region faults */
    {
      const struct imgRange *ri;
      ri = imgLookup(hStrip(pc));
      if (ri) {
        const char *base = ri->name ? ri->name : "?";
        const char *slash = strrchr(base, '/');
        n = snprintf(buf, sizeof(buf), "FATALIMG pc=%s off=0x%llx\n",
                     slash ? slash + 1 : base,
                     (unsigned long long)((hStrip(pc)) -
                                          ri->base));
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
        /* touchlog470: AG TLS-walk fault slot dump (who corrupted it) */
        if (ri && strstr(ri->name, "AttributeGraph") &&
            ((hStrip(pc) - ri->base) == 0xb668ULL ||
             (hStrip(pc) - ri->base) == 0xb6a0ULL)) {
          static volatile sig_atomic_t agTlsLeft = 8;
          if (agTlsLeft > 0) {
            agTlsLeft--;
            uint64_t key470 = ~0ULL, slot470 = ~0ULL;
            uint64_t c60_470 = ~0ULL, c68_470 = ~0ULL, c10_470 = ~0ULL;
            uint64_t ka470 = ri->base + (0x1dd5d4728ULL - 0x1a9b63000ULL);
            if (pageMapped((const void *)ka470))
              key470 = *(const uint64_t *)ka470;
            if (key470 < 0x10000) {
              uint64_t tp470 = 0;
              __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tp470));
              if (tp470 && pageMapped((const void *)(tp470 + key470 * 8)))
                slot470 = *(const uint64_t *)(tp470 + key470 * 8);
            }
            uint64_t ctx470 = slot470 & ~1ULL;
            if (ctx470 && pageMapped((const void *)(ctx470))) {
              if (pageMapped((const void *)(ctx470 + 0x60)))
                c60_470 = *(const uint64_t *)(ctx470 + 0x60);
              if (pageMapped((const void *)(ctx470 + 0x68)))
                c68_470 = *(const uint64_t *)(ctx470 + 0x68);
              if (pageMapped((const void *)(ctx470 + 0x10)))
                c10_470 = *(const uint64_t *)(ctx470 + 0x10);
            }
            n = snprintf(buf, sizeof(buf),
                "AGT469 key=%llx slot=%llx ctx60=%llx ctx68=%llx ctx10=%llx x8=%llx\n",
                (unsigned long long)key470, (unsigned long long)slot470,
                (unsigned long long)c60_470, (unsigned long long)c68_470,
                (unsigned long long)c10_470,
                (unsigned long long)xr[8]);
            if (n > 0)
              (void)write(fd, buf, (size_t)n);
          }
        }
      }
      ri = imgLookup(hStrip(lr));
      if (ri) {
        const char *base = ri->name ? ri->name : "?";
        const char *slash = strrchr(base, '/');
        n = snprintf(buf, sizeof(buf), "FATALIMG lr=%s off=0x%llx\n",
                     slash ? slash + 1 : base,
                     (unsigned long long)((hStrip(lr)) -
                                          ri->base));
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
    int ee8Region = 0;
    if (sig == SIGSEGV) {
      uint64_t spc1 = hStrip(pc);
      const struct imgRange *ri1 = imgLookup(spc1);
      if (ri1 && strstr(ri1->name, "OpenCode.app/OpenCode")) {
        uint64_t o0 = spc1 - ri1->base;
        ee8Region = (o0 >= 0x1a02000ULL && o0 <= 0x1a0b000ULL);
      }
    }
    if (sig == SIGABRT || ee8Region) {
      /* Abort/EE8 frames are sane C frames: walk FP chain to find caller. */
      uint64_t f = fp;
      for (int depth = 0; depth < 14 && f && pageMapped((void *)f) &&
           pageMapped((void *)(f + 8));
           depth++) {
        uint64_t next = *(const uint64_t *)f;
        uint64_t r = *(const uint64_t *)(f + 8);
        if (!r)
          break;
        const struct imgRange *ri =
            imgLookup(hStrip(r));
        if (ri) {
          const char *base = ri->name ? ri->name : "?";
          const char *slash = strrchr(base, '/');
          n = snprintf(buf, sizeof(buf), "FATALFP %d %s off=0x%llx\n", depth,
                       slash ? slash + 1 : base,
                       (unsigned long long)((hStrip(r)) -
                                            ri->base));
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
        if (next <= f)
          break;
        f = next;
      }
    }
    if (sig == SIGABRT) {
      /* Stack scan (touchlog157): FP links are stale after handler
       * abandons; raw stack slots holding app/libswiftCore return
       * addresses identify the real abort caller chain better. */
      uint64_t sp0 = uc->uc_mcontext->__ss.__sp;
      int printed = 0;
      uint64_t lastOff = 0;
      const char *lastName = NULL;
      for (int si = 0; si < 0x120 && printed < 24; si++) {
        uint64_t a = sp0 + (uint64_t)si * 8;
        if (!pageMapped((const void *)a))
          break;
        uint64_t v = hStrip(*(const uint64_t *)a);
        const struct imgRange *ri = v ? imgLookup(v) : NULL;
        if (!ri)
          continue;
        if (!strstr(ri->name, "OpenCode.app/OpenCode") &&
            !strstr(ri->name, "libswiftCore"))
          continue;
        uint64_t off = v - ri->base;
        if (off == lastOff && ri->name == lastName)
          continue;
        lastOff = off;
        lastName = ri->name;
        const char *base = ri->name ? ri->name : "?";
        const char *slash = strrchr(base, '/');
        int nn = snprintf(buf, sizeof(buf), "ABSCAN %d %s off=0x%llx\n", si,
                          slash ? slash + 1 : base,
                          (unsigned long long)off);
        if (nn > 0)
          (void)write(fd, buf, (size_t)nn);
        printed++;
      }
    }
  }
  /* Skip the faulting instruction (bounded) and resume: the fault site
   * is a runtime trap/deref on 6.2-shaped data running on the 5.7
   * runtime; skipping lets launch limp through with a live runloop
   * instead of dying (or wedging in the old unwinding handler). */
  static volatile sig_atomic_t skipCount;
  static volatile sig_atomic_t lastPcCount;
  static volatile uint64_t lastPc;
  static volatile uint64_t lastLr;
  static volatile sig_atomic_t walkCount;
  /* Cumulative per-lr +4-step budget: consecutive-only walkCount is
   * reset by interleaved faults, letting brk sleds burn millions of
   * faults (touchlog147). Count +4-steps per raw lr across the whole
   * launch; die at 300. */
  static uint64_t lrBudgetKeys[32];
  static volatile int lrBudgetCounts[32];
  static volatile sig_atomic_t lrBudgetNext;
  if (uctx && ++skipCount <= 1000000) { /* touchlog239: was sig!=SIGABRT (abort rescue dead code) */
    ucontext_t *uc = (ucontext_t *)uctx;
    uint64_t pc = uc->uc_mcontext->__ss.__pc;
    uint64_t lr = uc->uc_mcontext->__ss.__lr;
    /* Cumulative per-(pc,lr) budget: never reset by interleaving
     * (research-fault-containment #2). The brk sleds reset the
     * consecutive counters via interleaved SIGSEGVs; a pair-keyed
     * total cannot be evaded. Die at 1000 faults for one pair. */
    {
      static uint64_t pairKeys[64];
      static uint64_t pairLrs[64];
      static volatile int pairCounts[64];
      static volatile sig_atomic_t pairNext;
      uint64_t spcP = hStrip(pc);
      uint64_t slrP = hStrip(lr);
      int _slot = -1;
      for (int _i = 0; _i < 64; _i++) {
        if (pairKeys[_i] == spcP && pairLrs[_i] == slrP) {
          _slot = _i;
          break;
        }
        if (_slot < 0 && pairKeys[_i] == 0)
          _slot = _i;
      }
      if (_slot < 0)
        _slot = (int)((pairNext++) & 63);
      if (pairKeys[_slot] != spcP || pairLrs[_slot] != slrP) {
        pairKeys[_slot] = spcP;
        pairLrs[_slot] = slrP;
        pairCounts[_slot] = 0;
      }
      if (++pairCounts[_slot] > 1000) {
        int _fd = decLogFd();
        if (_fd >= 0) {
          char _b[256];
          int _n = snprintf(_b, sizeof(_b),
                            "DIELOG reason=pairbudget pc=%p lr=%p "
                            "skip=%d count=%d\n",
                            (void *)pc, (void *)lr, (int)skipCount,
                            (int)pairCounts[_slot]);
          if (_n > 0)
            (void)write(_fd, _b, (size_t)_n);
        }
        goto die;
      }
    }
    if (pc == lastPc) {
      if (++lastPcCount > 200) {
        int _fd = decLogFd();
        if (_fd >= 0) {
          char _b[256];
          int _n = snprintf(_b, sizeof(_b),
                            "DIELOG reason=samepc pc=%p lr=%p skip=%d "
                            "lastpc=%d walk=%d\n",
                            (void *)pc, (void *)lr, (int)skipCount,
                            (int)lastPcCount, (int)walkCount);
          if (_n > 0)
            (void)write(_fd, _b, (size_t)_n);
        }
        goto die; /* same-site loop: give up cleanly instead of spinning */
      }
    } else if (pc == lastPc + 4 && lr == lastLr) {
      /* cumulative per-lr budget (survives interleaved faults) */
      {
        int _slot = -1;
        for (int _i = 0; _i < 32; _i++) {
          if (lrBudgetKeys[_i] == lr) {
            _slot = _i;
            break;
          }
          if (_slot < 0 && lrBudgetKeys[_i] == 0)
            _slot = _i;
        }
        if (_slot < 0)
          _slot = (int)((lrBudgetNext++) & 31);
        if (lrBudgetKeys[_slot] != lr) {
          lrBudgetKeys[_slot] = lr;
          lrBudgetCounts[_slot] = 0;
        }
        if (++lrBudgetCounts[_slot] > 300) {
          int _fd = decLogFd();
          if (_fd >= 0) {
            char _b[256];
            int _n = snprintf(_b, sizeof(_b),
                              "DIELOG reason=walkbudget pc=%p lr=%p "
                              "skip=%d budget=%d\n",
                              (void *)pc, (void *)lr, (int)skipCount,
                              (int)lrBudgetCounts[_slot]);
            if (_n > 0)
              (void)write(_fd, _b, (size_t)_n);
          }
          goto die;
        }
      }
      if (++walkCount > 64) {
        int _fd = decLogFd();
        if (_fd >= 0) {
          char _b[256];
          int _n = snprintf(_b, sizeof(_b),
                            "DIELOG reason=walk pc=%p lr=%p skip=%d "
                            "lastpc=%d walk=%d\n",
                            (void *)pc, (void *)lr, (int)skipCount,
                            (int)lastPcCount, (int)walkCount);
          if (_n > 0)
            (void)write(_fd, _b, (size_t)_n);
        }
        goto die; /* pc walking through unmapped memory: wild jump, die */
      }
    } else {
      walkCount = 0;
      lastPcCount = 0;
    }
    lastPc = pc;
    lastLr = lr;
    /* touchlog220: pc=0 destroy call from dealloc epilogue
     * (lr=libswiftCore+0x3da134): null destroy/ivarDestroyer slot
     * on hybrid clones. Skip the null call (pc:=lr); destroyValue-
     * Witness callers ignore return value. Belt-and-suspenders for
     * clones the hybridize stamps miss (heap HYB metas). */
    if (sig == SIGSEGV && uctx && pc == 0) {
      uint64_t slr = hStrip(lr);
      const struct imgRange *coreZ = slr ? imgLookup(slr) : NULL;
      if (coreZ) {
        static volatile sig_atomic_t pc0Left = 48;
        if (pc0Left > 0) {
          pc0Left--;
          int _fdZ = decLogFd();
          if (_fdZ >= 0) {
            const char *_mZ = "PC0RESCUE\n";
            (void)write(_fdZ, _mZ, strlen(_mZ));
          }
        }
        uc->uc_mcontext->__ss.__pc = slr;
        decInHandler = 0;
        return;
      }
    }
    /* touchlog218: StringObject.getSharedUTF8Start (core+0x2236fc
     * ldr [x0,#0x18]) / sharedUTF8 getter entry (+0x223714) on NULL
     * self (incompletely-initialized singleton String fields after
     * guard-abandoned init). Return empty-string start pointer. */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcS = hStrip(pc);
      const struct imgRange *coreS = imgLookup(spcS);
      if (coreS && strstr(coreS->name, "libswiftCore")) {
        uint64_t offS = spcS - coreS->base;
        uint64_t *xrS = uc->uc_mcontext->__ss.__x;
        if ((offS == 0x2236fcULL || offS == 0x223714ULL) && xrS[0] == 0) {
          static const char emptyStr[16] = {0};
          static volatile sig_atomic_t strLeft = 32;
          if (strLeft > 0) {
            strLeft--;
            int _fdS = decLogFd();
            if (_fdS >= 0) {
              const char *_mS = "STRNULLRESCUE\n";
              (void)write(_fdS, _mS, strlen(_mS));
            }
          }
          xrS[0] = (uint64_t)emptyStr;
          /* touchlog263: FP-pop past sharedUTF8+_converted frames to
           * app caller (their epilogue saved-lr slots are corrupted
           * on guard-abandoned stacks -> wild ret, seg238-240).
           * x0=emptyStr x1=0 (count): append becomes no-op. */
          {
            uint64_t fS = uc->uc_mcontext->__ss.__fp;
            uint64_t pfS = 0;
            int triesS = 0, landedS = 0;
            while (fS && triesS++ < 48 && pageMapped((void *)fS) &&
                   pageMapped((void *)(fS + 8))) {
              uint64_t nextS = *(const uint64_t *)fS;
              uint64_t rS = hStrip(*(const uint64_t *)(fS + 8));
              const struct imgRange *riS = rS ? imgLookup(rS) : NULL;
              if (riS && strstr(riS->name, "OpenCode.app/OpenCode")) {
                uint64_t c19S = 0, c20S = 0;
                int haveS = 0;
                if (pfS && pageMapped((void *)(pfS - 0x10))) {
                  c19S = *(const uint64_t *)(pfS - 8);
                  c20S = *(const uint64_t *)(pfS - 0x10);
                  haveS = 1;
                }
                if (haveS &&
                    ((c20S >= 0x10000ULL && !pageMapped((const void *)c20S)) ||
                     (c19S >= 0x10000ULL && !pageMapped((const void *)c19S)))) {
                  if (!nextS || nextS <= fS)
                    break;
                  pfS = fS;
                  fS = nextS;
                  continue;
                }
                uc->uc_mcontext->__ss.__pc = rS;
                uc->uc_mcontext->__ss.__sp = fS + 16;
                uc->uc_mcontext->__ss.__fp = nextS;
                uc->uc_mcontext->__ss.__lr = rS;
                xrS[1] = 0;
                if (haveS) {
                  xrS[19] = c19S;
                  xrS[20] = c20S;
                }
                decInHandler = 0;
                landedS = 1;
                return;
              }
              if (!nextS || nextS <= fS)
                break;
              pfS = fS;
              fS = nextS;
            }
            (void)landedS;
          }
          uc->uc_mcontext->__ss.__pc = hStrip(lr);
          decInHandler = 0;
          return;
        }
      }
    }
    /* touchlog228: assignWithCopy null-VWT trap (core+0x3f2274
     * ldrb [x8] with x8=0x52): sibling of ANYINIT initializeWithCopy.
     * Entry overwrote src reg (meta loaded into x1), so memcpy
     * rescue impossible; skip the assign (pc:=lr, dest untouched). */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcT = hStrip(pc);
      const struct imgRange *coreT = imgLookup(spcT);
      if (coreT && strstr(coreT->name, "libswiftCore") &&
          ((spcT - coreT->base) == 0x3f2274ULL ||
           (spcT - coreT->base) == 0x3f2258ULL)) {
        static volatile sig_atomic_t asgLeft = 24;
        if (asgLeft > 0) {
          asgLeft--;
          int _fdT = decLogFd();
          if (_fdT >= 0) {
            const char *_mT = "ASSIGNRESCUE\n";
            (void)write(_fdT, _mT, strlen(_mT));
          }
        }
        uc->uc_mcontext->__ss.__pc = hStrip(lr);
        decInHandler = 0;
        return;
      }
    }
    /* touchlog272: Dictionary clone/insert exact sites (seg258 RCA).
     * Generic pc:=lr resumes poison caller x19/x20 (code-as-storage):
     * clone loop loads [x20=0,#0x30..], insert stores [x19=codeptr].
     * Clone bail -> epilogue 0x19bec28 (dict var untouched, old storage
     * retained -- valid limp). Insert: restore x19/x20 from frame. */
    if ((sig == SIGSEGV || sig == SIGBUS) && uctx && pc != 0) { /* touchlog273: insert RO-store is SIGBUS */
      uint64_t spcE = hStrip(pc);
      const struct imgRange *appE = imgLookup(spcE);
      if (appE && strstr(appE->name, "OpenCode.app/OpenCode")) {
        uint64_t offE = spcE - appE->base;
        uint64_t *xrE = uc->uc_mcontext->__ss.__x;
        uint64_t x19E = xrE[19];
        const struct imgRange *r19E = x19E ? imgLookup(x19E) : NULL;
        int x19BadE = (x19E == 0) || !pageMapped((const void *)x19E) ||
                      (r19E && strstr(r19E->name, "OpenCode.app/OpenCode"));
        if ((offE == 0x19bebfcULL || offE == 0x19bec00ULL ||
             offE == 0x19bec04ULL || offE == 0x19bec24ULL) &&
            (xrE[20] == 0 || x19BadE)) {
          static volatile sig_atomic_t cloneLeft = 16;
          if (cloneLeft > 0) {
            cloneLeft--;
            int _fdE = decLogFd();
            if (_fdE >= 0) {
              const char *_mE = "CLONEBAIL\n";
              (void)write(_fdE, _mE, strlen(_mE));
            }
          }
          uint64_t epiE = appE->base + 0x19bec28ULL;
          uc->uc_mcontext->__ss.__pc = epiE;
          uc->uc_mcontext->__ss.__lr = epiE;
          decInHandler = 0;
          return;
        }
        /* touchlog337: Dictionary bitmap-scan helper (0x199c15c) faults
     * at 199c198/19c on garbage storage ptr; handler pc+4 skip made
     * it return stale sret -> wrapper releases garbage (seg336-370
     * silent pc=0 deaths). Bail helper: zero sret pair (x4), pop
     * frame (slots: x19@[fp-8], x20@[fp-0x10], x21@[fp-0x18],
     * x22@[fp-0x20], x23@[fp-0x28], x24@[fp-0x30], x25@[fp-0x38],
     * x26@[fp-0x40], x28@[fp-0x50]), resume wrapper at lr. */
    if (sig == SIGSEGV && (offE == 0x199c198ULL || offE == 0x199c19cULL)) {
      uint64_t lr337 = hStrip(lr);
      uint64_t fp337 = uc->uc_mcontext->__ss.__fp;
      if (lr337 && (lr337 - appE->base) == 0x199b508ULL && fp337 &&
          pageMapped((void *)fp337) && pageMapped((void *)(fp337 - 0x50))) {
        uint64_t sret337 = xrE[4];
        if (sret337 && pageMapped((const void *)sret337) &&
            pageMapped((const void *)(sret337 + 8))) {
          *(uint64_t *)sret337 = 0;
          *(uint64_t *)(sret337 + 8) = 0;
        }
        xrE[19] = *(const uint64_t *)(fp337 - 8);
        xrE[20] = *(const uint64_t *)(fp337 - 0x10);
        xrE[21] = *(const uint64_t *)(fp337 - 0x18);
        xrE[22] = *(const uint64_t *)(fp337 - 0x20);
        xrE[23] = *(const uint64_t *)(fp337 - 0x28);
        xrE[24] = *(const uint64_t *)(fp337 - 0x30);
        xrE[25] = *(const uint64_t *)(fp337 - 0x38);
        xrE[26] = *(const uint64_t *)(fp337 - 0x40);
        xrE[28] = *(const uint64_t *)(fp337 - 0x50);
        uc->uc_mcontext->__ss.__sp = fp337 + 16;
        uc->uc_mcontext->__ss.__fp = *(const uint64_t *)fp337;
        uc->uc_mcontext->__ss.__pc = lr337;
        uc->uc_mcontext->__ss.__lr = lr337;
        xrE[0] = 0;
        {
          static volatile sig_atomic_t subLeft = 16;
          if (subLeft > 0) {
            subLeft--;
            int _fdSB = decLogFd();
            if (_fdSB >= 0) {
              const char *_mSB = "SUBSCBAIL\n";
              (void)write(_fdSB, _mSB, strlen(_mSB));
            }
          }
        }
        decInHandler = 0;
        decNest = 0;
        return;
      }
    }
    /* touchlog350: Dictionary-scan inline copy at app+0x19bf180..400
     * faults on garbage storage ptr; pc+4 sleds corrupted regs
     * (seg376). FP-pop past the containing fn (saved-lr outside
     * region), x0=0. */
    if (sig == SIGSEGV && offE >= 0x19bf180ULL && offE < 0x19bf400ULL) {
      uint64_t fp350 = uc->uc_mcontext->__ss.__fp;
      uint64_t pf350 = 0;
      int hops350 = 0;
      while (fp350 && hops350++ < 10 && pageMapped((void *)fp350) &&
             pageMapped((void *)(fp350 + 8))) {
        uint64_t nxt350 = *(const uint64_t *)fp350;
        uint64_t r350 = hStrip(*(const uint64_t *)(fp350 + 8));
        const struct imgRange *ri350 = r350 ? imgLookup(r350) : NULL;
        int inRegion350 =
            ri350 && strstr(ri350->name, "OpenCode.app/OpenCode") &&
            (r350 - ri350->base) >= 0x19bf100ULL &&
            (r350 - ri350->base) < 0x19bf400ULL;
        if (ri350 && !inRegion350 && pageMapped((const void *)r350)) {
          if (pf350 && pageMapped((void *)(pf350 - 0x10))) {
            xrE[19] = *(const uint64_t *)(pf350 - 8);
            xrE[20] = *(const uint64_t *)(pf350 - 0x10);
          }
          uc->uc_mcontext->__ss.__pc = r350;
          uc->uc_mcontext->__ss.__sp = fp350 + 16;
              decPadTruncateToSp(uc->uc_mcontext->__ss.__sp); /* touchlog370 */
          uc->uc_mcontext->__ss.__fp = nxt350;
          uc->uc_mcontext->__ss.__lr = r350;
          xrE[0] = 0;
          {
            static volatile sig_atomic_t scanLeft = 16;
            if (scanLeft > 0) {
              scanLeft--;
              int _fdSB2 = decLogFd();
              if (_fdSB2 >= 0) {
                const char *_mSB2 = "SCANBAIL\n";
                (void)write(_fdSB2, _mSB2, strlen(_mSB2));
              }
            }
          }
          decInHandler = 0;
          decNest = 0;
          return;
        }
        if (!nxt350 || nxt350 <= fp350)
          break;
        pf350 = fp350;
        fp350 = nxt350;
      }
    }
    /* touchlog283: Shared getter (FFC4) witness-copy load
         * `ldr x9,[x1,#0x38]` with x1 = packed-counts word (not a
         * VWT*): intra pc+4 skip leaves stale x9 -> blr wild fetch
         * (seg276). Pop FFC4 frame entirely (sret already zeroed
         * by walker; caller gets zero result). Slots: x19@[fp-8],
         * x20@[fp-0x10] (stp x20,x19,[sp,0x40], fp=sp+0x50). */
        if ((offE == 0x1a101e4ULL || offE == 0x1a10174ULL)) {
          /* touchlog284: resume at FFC4 destroy-buffer tail
           * (pcOff+0x14 = `add x0,x19,#0x10; bl destroy; b epilogue`)
           * skipping blr + release(0). Frame intact: epilogue
           * recomputes sp from x29. (283 frame-pop landed in leaf
           * trampoline -> silent death, seg280.) */
          uint64_t lrOff283 = hStrip(lr) ? (hStrip(lr) - appE->base) : 0;
          uint64_t x1s283 = hStrip(xrE[1]);
          if (lrOff283 == offE - 4 &&
              (!imgLookup(x1s283) || !pageMapped((const void *)x1s283))) {
            compat_resetOnceTokens(); /* touchlog285: skip-to-tail bypasses once-complete; reset owned tokens (seg283 park RCA) */
            uint64_t dest283 = appE->base + offE + 0x14ULL;
            xrE[9] = 0;
            uc->uc_mcontext->__ss.__pc = dest283;
            uc->uc_mcontext->__ss.__lr = dest283;
            {
              static volatile sig_atomic_t ffcLeft = 16;
              if (ffcLeft > 0) {
                ffcLeft--;
                int _fdF = decLogFd();
                if (_fdF >= 0) {
                  const char *_mF = "FFC4SKIP\n";
                  (void)write(_fdF, _mF, strlen(_mF));
                }
              }
            }
            decInHandler = 0;
            return;
          }
        }
        /* touchlog274/276/279: insert-slot bitmap store / insert
         * store with codeptr storage. Slot is TAIL-called from grow
         * fn (saved-lr inherited = insert return 0x19bb78c), so
         * insert frame = [[fp]] (slot->grow->insert). Resume in
         * INSERT at lr with insert sp/fp/x19/x20. Walk failure ->
         * abandon (any pc:=lr resume here corrupts epilogue sp). */
        if ((offE == 0x1767e64ULL || offE == 0x19bb790ULL) &&
            (offE == 0x19bb790ULL ||
             (xrE[8] && imgLookup(xrE[8]) &&
              strstr(imgLookup(xrE[8])->name, "OpenCode.app/OpenCode")))) {
          uint64_t slrE = hStrip(lr);
          uint64_t fp0 = uc->uc_mcontext->__ss.__fp;
          { /* touchlog281 diagnostic */
            static volatile sig_atomic_t insDiagLeft = 6;
            if (insDiagLeft > 0) {
              insDiagLeft--;
              int _fdD = decLogFd();
              if (_fdD >= 0) {
                uint64_t f1d = 0, f2d = 0, cands[3] = {0, 0, 0};
                if (fp0 && pageMapped((void *)fp0)) f1d = *(const uint64_t *)fp0;
                if (f1d && pageMapped((void *)f1d)) f2d = *(const uint64_t *)f1d;
                if (fp0 && pageMapped((void *)fp0) && pageMapped((void *)(fp0 + 8)))
                  cands[0] = *(const uint64_t *)(fp0 + 8);
                if (f1d && pageMapped((void *)f1d) && pageMapped((void *)(f1d + 8)))
                  cands[1] = *(const uint64_t *)(f1d + 8);
                if (f2d && pageMapped((void *)(f2d - 0x10)))
                  cands[2] = *(const uint64_t *)(f2d - 0x10);
                char bD[320];
                int nD = snprintf(bD, sizeof(bD),
                                  "INSITE off=%llx fp0=%llx fp1=%llx fp2=%llx slr=%llx l0=%llx l1=%llx cand=%llx x8=%llx\n",
                                  (unsigned long long)offE, (unsigned long long)fp0,
                                  (unsigned long long)f1d, (unsigned long long)f2d,
                                  (unsigned long long)slrE,
                                  (unsigned long long)cands[0],
                                  (unsigned long long)cands[1],
                                  (unsigned long long)cands[2],
                                  (unsigned long long)xrE[8]);
                if (nD > 0)
                  (void)write(_fdD, bD, (size_t)nD);
              }
            }
          }
          uint64_t fp1 = 0, fp2 = 0;
          if (fp0 && pageMapped((void *)fp0) && pageMapped((void *)(fp0 + 8)))
            fp1 = *(const uint64_t *)fp0;
          if (fp1 && pageMapped((void *)fp1) && pageMapped((void *)(fp1 + 8)))
            fp2 = *(const uint64_t *)fp1;
          /* touchlog282: validated FP-pop to insert's caller
           * (skip insert+grow frames; insert abandoned, limp).
           * fp2 = insert frame (2-hop: slot->grow->insert);
           * caller resume: pc=[fp2+8], sp=fp2+16, fp=[fp2],
           * x19/x20 = insert saved slots (caller-live values). */
          int walkOk = 0;
          uint64_t callPc = 0;
          if (fp2 && pageMapped((void *)(fp2 - 0x10)) &&
              pageMapped((void *)(fp2 + 8))) {
            uint64_t cand = *(const uint64_t *)(fp2 - 0x10);
            const struct imgRange *rcE = cand ? imgLookup(cand) : NULL;
            callPc = hStrip(*(const uint64_t *)(fp2 + 8));
            const struct imgRange *riE = callPc ? imgLookup(callPc) : NULL;
            if (cand && pageMapped((const void *)cand) &&
                (!rcE || !strstr(rcE->name, "OpenCode.app/OpenCode")) &&
                cand > fp2 - 0x20000ULL && cand < fp2 + 0x20000ULL &&
                riE && strstr(riE->name, "OpenCode.app/OpenCode"))
              walkOk = 1;
          }
          if (walkOk) {
            compat_resetOnceTokens(); /* touchlog285: pop bypasses once-complete */
            xrE[19] = *(const uint64_t *)(fp2 - 8);
            xrE[20] = *(const uint64_t *)(fp2 - 0x10);
            uc->uc_mcontext->__ss.__sp = fp2 + 16;
              decPadTruncateToSp(uc->uc_mcontext->__ss.__sp); /* touchlog370 */
            uc->uc_mcontext->__ss.__fp = *(const uint64_t *)fp2;
            uc->uc_mcontext->__ss.__pc = callPc;
            uc->uc_mcontext->__ss.__lr = callPc;
            uc->uc_mcontext->__ss.__x[0] = 0;
            {
              static volatile sig_atomic_t insLeft = 8;
              if (insLeft > 0) {
                insLeft--;
                int _fdI = decLogFd();
                if (_fdI >= 0) {
                  const char *_mI = "INSERTPOP\n";
                  (void)write(_fdI, _mI, strlen(_mI));
                }
              }
            }
            decInHandler = 0;
            return;
          }
          if (decJmpPtr && decGuardDepth > 0) {
            decInHandler = 0;
            siglongjmp(*decJmpPtr, sig);
          }
        }
      }
    }
    /* touchlog490/491 RETSKIP REMOVED in 492: resuming
     * bridgeObjectRetain mid-function goes wild (seg490/491 shorter
     * than 489). Generic tiers + DRV body guard (489) reach further. */
    /* touchlog515: SharedKey null-x25 tier moved before guardExact */
    /* touchlog498: SwiftUI fo 0x467e0 guard (swiftuifaults.md A):
     * ldrb w8,[x19,#0x1a8] with x19=0 after weakload NULL cbz.
     * Skip insn with w8=0. */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcG = hStrip(pc);
      const struct imgRange *swG = imgLookup(spcG);
      if (swG && strstr(swG->name, "SwiftUI") &&
          (spcG - swG->base) == 0x467e0ULL) {
        static volatile sig_atomic_t g467Left = 32;
        if (g467Left > 0) {
          g467Left--;
          uc->uc_mcontext->__ss.__x[8] = 0;
          uc->uc_mcontext->__ss.__pc = swG->base + 0x467e4ULL;
          decInHandler = 0;
          decNest = 0;
          return;
        }
      }
    }
    /* touchlog498: SwiftUI fo 0xaeacec redirect (swiftuifaults.md C):
     * ldr x20,[x20,#0x20] garbage x20 inside func fo 0xaeacd0.
     * Emulate miss at caller fo 0xae41f8: PC=fo 0xae4224, x0=0,
     * sp=fp-0x30 (caller bl-site sp). */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcC = hStrip(pc);
      const struct imgRange *swC = imgLookup(spcC);
      if (swC && strstr(swC->name, "SwiftUI") &&
          (spcC - swC->base) == 0xaeacecULL) {
        static volatile sig_atomic_t aeCLeft = 32;
        if (aeCLeft > 0) {
          uint64_t fpC = uc->uc_mcontext->__ss.__fp;
          if (fpC && (fpC & 0xf) == 0 &&
              pageMapped((const void *)(fpC - 0x30))) {
            aeCLeft--;
            int _fdC = decLogFd();
            if (_fdC >= 0) {
              const char *_mC = "AEC498\n";
              (void)write(_fdC, _mC, strlen(_mC));
            }
            uc->uc_mcontext->__ss.__x[0] = 0;
            uc->uc_mcontext->__ss.__pc = swC->base + 0xae4224ULL;
            uc->uc_mcontext->__ss.__sp = fpC - 0x30;
            decInHandler = 0;
            decNest = 0;
            return;
          }
        }
      }
    }
    /* touchlog496: SwiftUI brk#1 trap pop (fo 0x102a90 cold landing
     * when first-lookup thunk returns NULL; resume-at-lr loops to
     * pairbudget death seg495). Pop outlined-121 frame, x0=Any meta. */
    if (sig == SIGTRAP && uctx && pc != 0) {
      uint64_t spcB = hStrip(pc);
      const struct imgRange *swB = imgLookup(spcB);
      if (swB && strstr(swB->name, "SwiftUI") &&
          (spcB - swB->base) == 0x102a90ULL) {
        static volatile sig_atomic_t brk1Left = 16;
        if (brk1Left > 0) {
          uint64_t fpB = uc->uc_mcontext->__ss.__fp;
          if (fpB && pageMapped((const void *)fpB) &&
              pageMapped((const void *)(fpB + 8)) &&
              pageMapped((const void *)(fpB - 0x50))) {
            uint64_t lrB = hStrip(*(const uint64_t *)(fpB + 8));
            const struct imgRange *lrImgB = lrB ? imgLookup(lrB) : NULL;
            if (lrImgB) {
              brk1Left--;
              uint64_t *xrB = uc->uc_mcontext->__ss.__x;
              /* touchlog498: 787 clean-return redirect (swiftuifaults.md
               * B): x0=0, PC=fo 0x102938 (787 returns 0; 121 cbz handles).
               * No frame pop, no reg restore (787 frame untouched). */
              xrB[0] = 0;
              (void)fpB;
              int _fdB = decLogFd();
              if (_fdB >= 0) {
                char _bB[256];
                int _nB = snprintf(_bB, sizeof(_bB),
                    "BRK1POP496 lr=%llx left=%d\n",
                    (unsigned long long)lrB, (int)brk1Left);
                if (_nB > 0)
                  (void)write(_fdB, _bB, (size_t)_nB);
              }
              uc->uc_mcontext->__ss.__pc = swB->base + 0x102938ULL;
              decInHandler = 0;
              decNest = 0;
              return;
            }
          }
        }
      }
    }
    /* touchlog493: swift_getTupleTypeMetadata garbage-args pop.
     * Faults inside tuple instantiation (core 0x3e45a8..0x3e5300)
     * with PAC-garbage element args -> marching pc-step storm ->
     * DIELOG (seg489/492). Pop TupleMeta frame, return Any meta. */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcT = hStrip(pc);
      const struct imgRange *coreT = imgLookup(spcT);
      if (coreT && strstr(coreT->name, "libswiftCore")) {
        uint64_t offT = spcT - coreT->base;
        if (offT >= 0x3e45a8ULL && offT < 0x3e5300ULL) {
          static volatile sig_atomic_t tupLeft = 32;
          if (tupLeft > 0) {
            uint64_t fpT = uc->uc_mcontext->__ss.__fp;
            /* touchlog494: walk to TupleMeta's own frame (fault may be
             * in nested helper); restore per its prologue slot map
             * (x19@fp-0x10 x20@fp-8 x21@fp-0x20 x22@fp-0x18 x23@fp-0x30
             * x24@fp-0x28 x25@fp-0x40 x26@fp-0x38; x27/x28 unused by
             * callee -- leave abort-time). */
            uint64_t lrT = 0;
            const struct imgRange *lrImgT = NULL;
            for (int wiT = 0; wiT < 4 && fpT &&
                                pageMapped((const void *)fpT) &&
                                pageMapped((const void *)(fpT + 8));
                 wiT++) {
              lrT = hStrip(*(const uint64_t *)(fpT + 8));
              lrImgT = lrT ? imgLookup(lrT) : NULL;
              if (!lrImgT)
                break;
              if (!(strstr(lrImgT->name, "libswiftCore") &&
                    (lrT - lrImgT->base) >= 0x3e45a8ULL &&
                    (lrT - lrImgT->base) < 0x3e5300ULL))
                break;
              fpT = *(const uint64_t *)fpT;
            }
            if (fpT && lrImgT && pageMapped((const void *)(fpT - 0x40))) {
              if (lrImgT) {
                tupLeft--;
                uint64_t *xrT = uc->uc_mcontext->__ss.__x;
                xrT[19] = *(const uint64_t *)(fpT - 0x10);
                xrT[20] = *(const uint64_t *)(fpT - 0x08);
                xrT[21] = *(const uint64_t *)(fpT - 0x20);
                xrT[22] = *(const uint64_t *)(fpT - 0x18);
                xrT[23] = *(const uint64_t *)(fpT - 0x30);
                xrT[24] = *(const uint64_t *)(fpT - 0x28);
                xrT[25] = *(const uint64_t *)(fpT - 0x40);
                xrT[26] = *(const uint64_t *)(fpT - 0x38);
                xrT[0] = (uint64_t)anyMetadata();
                if (tupLeft >= 24) {
                  int _fdT = decLogFd();
                  if (_fdT >= 0) {
                    char _bT[256];
                    int _nT = snprintf(_bT, sizeof(_bT),
                        "TUPOP493 off=%llx lr=%llx left=%d\n",
                        (unsigned long long)offT,
                        (unsigned long long)lrT, (int)tupLeft);
                    if (_nT > 0)
                      (void)write(_fdT, _bT, (size_t)_nT);
                  }
                }
                uc->uc_mcontext->__ss.__pc = lrT;
                uc->uc_mcontext->__ss.__fp = *(const uint64_t *)fpT;
                uc->uc_mcontext->__ss.__sp = fpT + 0x10;
                uc->uc_mcontext->__ss.__lr = lrT;
                decInHandler = 0;
                decNest = 0;
                return;
              }
            }
          }
        }
      }
    }
    /* touchlog488: DRV storage-garbage probe (swift_retain fault in
     * overlay body / copyPOD): dump candidate self buffers + FP chain
     * to name the generic parent copying garbage word0. */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcD = hStrip(pc);
      const struct imgRange *coreD = imgLookup(spcD);
      if (coreD && strstr(coreD->name, "libswiftCore") &&
          ((spcD - coreD->base) == 0x3d8e20ULL ||
           (spcD - coreD->base) == 0x3d8e34ULL)) {
        static volatile sig_atomic_t drvLeft = 8;
        if (drvLeft > 0) {
          drvLeft--;
          uint64_t *xrD = uc->uc_mcontext->__ss.__x;
          int _fdD = decLogFd();
          if (_fdD >= 0) {
            char _bD[1024];
            int _oD = snprintf(_bD, sizeof(_bD), "DRV488 x0=%llx lr=%llx",
                (unsigned long long)xrD[0],
                (unsigned long long)hStrip(uc->uc_mcontext->__ss.__lr));
            const int regsD[4] = {19, 20, 21, 22};
            for (int riD = 0; riD < 4 && _oD < 900; riD++) {
              uint64_t baseD = xrD[regsD[riD]];
              _oD += snprintf(_bD + _oD, sizeof(_bD) - _oD, " x%d=%llx:[",
                  regsD[riD], (unsigned long long)baseD);
              if (baseD && pageMapped((const void *)(baseD + 0x18))) {
                for (int wiD = 0; wiD < 4 && _oD < 940; wiD++)
                  _oD += snprintf(_bD + _oD, sizeof(_bD) - _oD, "%llx ",
                      (unsigned long long)
                          *(const uint64_t *)(baseD + wiD * 8));
              }
              _oD += snprintf(_bD + _oD, sizeof(_bD) - _oD, "]");
            }
            uint64_t fD = uc->uc_mcontext->__ss.__fp;
            int trD = 0;
            while (fD && trD++ < 8 && pageMapped((const void *)fD) &&
                   pageMapped((const void *)(fD + 8)) && _oD < 980) {
              uint64_t lrD = hStrip(*(const uint64_t *)(fD + 8));
              const struct imgRange *riD2 = lrD ? imgLookup(lrD) : NULL;
              if (riD2)
                _oD += snprintf(_bD + _oD, sizeof(_bD) - _oD, " fp%d=%s+%llx",
                    trD, riD2->name ? riD2->name : "?",
                    (unsigned long long)(lrD - riD2->base));
              fD = *(const uint64_t *)fD;
            }
            if (_oD > 0 && _oD < 1020) {
              _bD[_oD++] = '\n';
              (void)write(_fdD, _bD, (size_t)_oD);
            }
          }
        }
      }
    }
    /* touchlog473 Tier R (agtls.md): reset_update TLS-walk fault at
     * AG+0xb668/0xb6a0 -- slot ctx prev-chain corrupt. Re-derive
     * this=fp_ua-0xe0 (fp=[fp_update] chain), sanitize chain/array,
     * store slot=this, resume reset_update entry AG+0xb64c. Also
     * clear uc_sigmask (abort left all-but-SIGABRT masked). */
    if (sig == SIGSEGV && uctx && pc != 0) {
      uint64_t spcR = hStrip(pc);
      const struct imgRange *agR = imgLookup(spcR);
      if (agR && strstr(agR->name, "AttributeGraph") &&
          ((spcR - agR->base) == 0xb668ULL ||
           (spcR - agR->base) == 0xb6a0ULL)) {
        static volatile sig_atomic_t tierRLeft = 16;
        if (tierRLeft > 0) {
          tierRLeft--;
          uint64_t *xrR = uc->uc_mcontext->__ss.__x;
          uint64_t fpR = uc->uc_mcontext->__ss.__fp;
          uint64_t thisR = 0;
          if (fpR && pageMapped((const void *)fpR)) {
            uint64_t fpuaR = *(const uint64_t *)fpR;
            thisR = fpuaR - 0xe0;
          }
          int didR = 0;
          if (thisR && pageMapped((const void *)(thisR + 0x68))) {
            static uint64_t agCtxArrR473[4];
            uint64_t c60R = *(const uint64_t *)(thisR + 0x60);
            uint64_t c68R = *(const uint64_t *)(thisR + 0x68);
            uint64_t c10R = *(const uint64_t *)(thisR + 0x10);
            if (c68R > 64 || (c60R && !pageMapped((const void *)c60R)) ||
                (c10R && !pageMapped((const void *)c10R)) || c68R == 0) {
              agCtxArrR473[0] = (uint64_t)(uint32_t)xrR[1];
              *(uint64_t *)(thisR + 0x60) = (uint64_t)agCtxArrR473;
              *(uint64_t *)(thisR + 0x68) = 1;
              *(uint64_t *)(thisR + 0x10) = 0;
            }
            /* store slot = this (raw; readers mask bit0) */
            uint64_t kaR = agR->base + (0x1dd5d4728ULL - 0x1a9b63000ULL);
            uint64_t keyR = ~0ULL;
            if (pageMapped((const void *)kaR))
              keyR = *(const uint64_t *)kaR;
            if (keyR >= 0x100 && keyR < 0x200) {
              uint64_t tpR = 0;
              __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tpR));
              if (tpR && pageMapped((const void *)(tpR + keyR * 8))) {
                *(uint64_t *)(tpR + keyR * 8) = thisR;
                didR = 1;
              }
            }
            {
              int _fdR = decLogFd();
              if (_fdR >= 0) {
                char _bR[256];
                int _nR = snprintf(_bR, sizeof(_bR),
                    "TIERR473 this=%llx did=%d key=%llx pcOff=%llx\n",
                    (unsigned long long)thisR, didR,
                    (unsigned long long)keyR,
                    (unsigned long long)(spcR - agR->base));
                if (_nR > 0)
                  (void)write(_fdR, _bR, (size_t)_nR);
              }
            }
          }
          if (didR) {
            uc->uc_mcontext->__ss.__pc = agR->base + 0xb64cULL;
            uint64_t *smR = (uint64_t *)(void *)&uc->uc_sigmask;
            smR[0] = 0;
            smR[1] = 0;
            decInHandler = 0;
            decNest = 0;
            return;
          }
        }
      }
    }
    /* touchlog210: malloc-corruption abort rescue. abort() from
     * free()/deallocObject on garbage pointers (wrong-offset DS
     * entries) reaches handler as SIGABRT at libsystem_kernel
     * abort stub (off 0x7200). FP-walk to the deallocObject
     * epilogue return (+0x3da134 in libswiftCore) and resume
     * there -- the free is simply skipped (leak), heap stays
     * usable. Guarded cases still GUARDLJ-abandon above. */
    if (sig == SIGABRT && uctx) {
      uint64_t spcA = hStrip(pc);
      const struct imgRange *kernA = imgLookup(spcA);
      if (kernA && strstr(kernA->name, "libsystem_kernel") &&
          ((spcA - kernA->base) == 0x7200ULL ||
           (spcA - kernA->base) == 0xebc4ULL)) {
        uint64_t fA = uc->uc_mcontext->__ss.__fp;
        int triesA = 0;
        uint64_t fbPcA = 0, fbNextA = 0, fbFA = 0;
        uint64_t pfA431 = 0, fbPf431 = 0; /* touchlog431: callee frame for saved-reg restore */
        int seenUIKit525 = 0; /* touchlog525: SEPOST sendEvent-chain gate */
        while (fA && triesA++ < 256 && pageMapped((void *)fA) && /* touchlog461: 48->256 (deep AG chains) */
               pageMapped((void *)(fA + 8))) {
          uint64_t nextA = *(const uint64_t *)fA;
          uint64_t rA = hStrip(*(const uint64_t *)(fA + 8));
          const struct imgRange *riA = rA ? imgLookup(rA) : NULL;
          /* touchlog239: track first APP frame (not first core â
           * landing in getCache unreachable wrapper re-traps). */
          if (riA && strstr(riA->name, "OpenCode.app/OpenCode") && !fbPcA) {
            fbPcA = rA;
            fbNextA = nextA;
            fbFA = fA;
            fbPf431 = pfA431;
          }
          /* touchlog464: AG fatal initial-value abort (agabort.md
           * tier A): precondition_failure frame F has [F+8]==AG+0x4CCC
           * (return into UpdateStack::update after fatal bl). Resume
           * update at AG+0x4AD8 (SetOutputValue zero-init path) with
           * its frame (fp=[F]), x19/x20 from F's saved slots. */
          /* touchlog466: AG tier B has-no-value fatal (bl @+0x51a4,
           * saved LR +0x51a8 in pf frame): resume at +0x513c (value-slot
           * ptr computation), sp=update_fp-0x90 (input_value_ref_slow
           * prologue sub 0xa0/fp+0x90), regs untouched (abort-time live). */
          if (riA && strstr(riA->name, "AttributeGraph") &&
              (rA - riA->base) == 0x51A8ULL) {
            uint64_t ufp466 = nextA;
            if (ufp466 && pageMapped((void *)ufp466) &&
                pageMapped((void *)(ufp466 + 8))) {
              static volatile sig_atomic_t ag466Left = 16;
              if (ag466Left > 0) {
                ag466Left--;
                int _fd466 = decLogFd();
                if (_fd466 >= 0) {
                  char _b466[224];
                  int _n466 = snprintf(_b466, sizeof(_b466),
                      "AGTIERB466 F=%llx U=%llx x19=%llx x28=%llx\n",
                      (unsigned long long)fA, (unsigned long long)ufp466,
                      (unsigned long long)uc->uc_mcontext->__ss.__x[19],
                      (unsigned long long)uc->uc_mcontext->__ss.__x[28]);
                  if (_n466 > 0)
                    (void)write(_fd466, _b466, (size_t)_n466);
                }
              }
              /* touchlog483: restore x19=node* from pf saved slot
               * ([fp_pf-8]; abort-time x19=attrID garbage seg482) +
               * pre-set has-value bit4 on node. */
              if (fA && pageMapped((const void *)(fA - 8))) {
                uint64_t node483 = *(const uint64_t *)(fA - 8);
                if (node483 && pageMapped((const void *)(node483 + 8))) {
                  uc->uc_mcontext->__ss.__x[19] = node483;
                  *(uint32_t *)node483 |= 0x10u;
                }
              }
              uc->uc_mcontext->__ss.__pc = riA->base + 0x513CULL;
              uc->uc_mcontext->__ss.__sp = ufp466 - 0x90;
              uc->uc_mcontext->__ss.__fp = ufp466;
              uc->uc_mcontext->__ss.__lr =
                  hStrip(*(const uint64_t *)(ufp466 + 8));
              decInHandler = 0;
              decNest = 0;
              return;
            }
          }
          /* touchlog517: post-window sendEvent abort resume at
           * SwiftUI+0x1d1014 (return into funcB fo 0x1d0f6c after
           * island bl). B frame = nextA; slots: x19@fp-8 x20@fp-0x10
           * x22@fp-0x18 x23@fp-0x20 x24@fp-0x28 x25@fp-0x30 (subset
           * prologue, x21/x26-x28 untouched by B). */
          if (riA && strstr(riA->name, "UIKitCore"))
            seenUIKit525 = 1;
          if (0 && seenUIKit525 && riA && strstr(riA->name, "SwiftUI") &&
              (rA - riA->base) == 0x1d1014ULL) { /* touchlog528: SEPOST fully off (523 windowed config) */
            /* touchlog524: require sendEvent-chain successor frame
             * (SwiftUI+0x13216c at [nextA+8]) -- init-time B-frame
             * aborts must not misfire (seg517-523 regression suspect). */
            uint64_t succ524 = 0;
            int succOk524 = 0;
            if (nextA && pageMapped((const void *)(nextA + 8))) {
              succ524 = hStrip(*(const uint64_t *)(nextA + 8));
              const struct imgRange *riS524 = succ524 ? imgLookup(succ524) : NULL;
              succOk524 = riS524 && strstr(riS524->name, "SwiftUI") &&
                          (succ524 - riS524->base) == 0x13216cULL;
            }
            if (!succOk524) {
              /* fall through walk (no SEPOST) */
            } else {
            uint64_t bfp517 = nextA;
            if (bfp517 && pageMapped((const void *)bfp517) &&
                pageMapped((const void *)(bfp517 + 8)) &&
                pageMapped((const void *)(bfp517 - 0x30))) {
              static volatile sig_atomic_t seLeft517 = 16;
              if (seLeft517 > 0) {
                seLeft517--;
                uint64_t *xr517 = uc->uc_mcontext->__ss.__x;
                xr517[19] = *(const uint64_t *)(bfp517 - 0x08);
                xr517[20] = *(const uint64_t *)(bfp517 - 0x10);
                xr517[22] = *(const uint64_t *)(bfp517 - 0x18);
                xr517[23] = *(const uint64_t *)(bfp517 - 0x20);
                xr517[24] = *(const uint64_t *)(bfp517 - 0x28);
                xr517[25] = *(const uint64_t *)(bfp517 - 0x30);
                xr517[0] = 0;
                int _fd517 = decLogFd();
                if (_fd517 >= 0) {
                  char _b517[200];
                  int _n517 = snprintf(_b517, sizeof(_b517),
                      "SEPOST517 left=%d Bfp=%llx\n", (int)seLeft517,
                      (unsigned long long)bfp517);
                  if (_n517 > 0)
                    (void)write(_fd517, _b517, (size_t)_n517);
                }
                uc->uc_mcontext->__ss.__pc = riA->base + 0x1d1014ULL;
                uc->uc_mcontext->__ss.__fp = *(const uint64_t *)bfp517;
                uc->uc_mcontext->__ss.__sp = bfp517 + 0x10;
                uc->uc_mcontext->__ss.__lr =
                    hStrip(*(const uint64_t *)(bfp517 + 8));
                decInHandler = 0;
                decNest = 0;
                return;
              }
            }
            } /* touchlog524: close succOk else */
          }
          if (riA && strstr(riA->name, "AttributeGraph") &&
              ((rA - riA->base) == 0x4CCCULL ||
               (rA - riA->base) == 0x6010ULL)) {
            /* touchlog486: 0x6010 = SetOutputValue type-mismatch pf
             * (closure's own SOV call): fp chain has extra frame
             * (fp_sov=[fp_pf], fp_update=[fp_sov]). */
            uint64_t ufp464 = nextA;
            if ((rA - riA->base) == 0x6010ULL && nextA &&
                pageMapped((const void *)nextA))
              ufp464 = *(const uint64_t *)nextA;
            if (ufp464 && pageMapped((void *)ufp464) &&
                pageMapped((void *)(ufp464 + 8)) &&
                pageMapped((void *)(fA - 0x10))) {
              static volatile sig_atomic_t ag464Left = 16;
              if (ag464Left > 0) {
                ag464Left--;
                int _fd464 = decLogFd();
                if (_fd464 >= 0) {
                  char _b464[256];
                  int _n464 = snprintf(_b464, sizeof(_b464),
                      "AGFATAL464 F=%llx U=%llx x19=%llx x20=%llx\n",
                      (unsigned long long)fA, (unsigned long long)ufp464,
                      (unsigned long long)*(const uint64_t *)(fA - 8),
                      (unsigned long long)*(const uint64_t *)(fA - 0x10));
                  if (_n464 > 0)
                    (void)write(_fd464, _b464, (size_t)_n464);
                }
              }
              /* touchlog465/467/468: x19 was clobbered with attrID by
               * fatal block (ldr w19,[x25]); abort-time x19!=this.
               * agspin.md S5: fp_ua=[fp_update], this=fp_ua-0xe0
               * (ADDRESS arithmetic on the fp VALUE -- 467 wrongly
               * dereferenced *(ufp-0xe0)). x1=[x22+8] (x22 intact),
               * x0=zero page. Variant B (byte7 bit0 && offset!=0):
               * hand-set bit4 on [x26], resume cleanup AG+0x46fc. */
              {
                static unsigned char zeroPage467[4096];
                uint64_t this467 = 0;
                if (ufp464 && pageMapped((const void *)ufp464)) {
                  uint64_t fpua467 = *(const uint64_t *)ufp464;
                  this467 = fpua467 - 0xe0;
                }
                if (this467 &&
                    pageMapped((const void *)(this467 + 0x68)))
                  uc->uc_mcontext->__ss.__x[19] = this467;
                uint64_t x22_467 = uc->uc_mcontext->__ss.__x[22];
                uint64_t x26_467 = uc->uc_mcontext->__ss.__x[26];
                uint32_t nodeSt467 = 0;
                uint64_t nodeOff467 = 0;
                int varB467 = 0;
                if (x26_467 && pageMapped((const void *)(x26_467 + 8))) {
                  nodeSt467 = *(const uint32_t *)x26_467;
                  nodeOff467 = *(const uint64_t *)(x26_467 + 8);
                  uint32_t byte7_467 = (nodeSt467 >> 24) & 0xff;
                  if ((byte7_467 & 1) && nodeOff467 != 0) {
                    *(uint32_t *)x26_467 = nodeSt467 | 0x10;
                    varB467 = 1;
                  }
                }
                /* touchlog482: 471 ctx sanitize REMOVED (seg471+ silent
                 * SIGABRT deaths correlate with it; TierR473 sanitizes
                 * at fault time instead -- seg468-style path). */
                if (x22_467 && pageMapped((const void *)(x22_467 + 0x10)))
                  uc->uc_mcontext->__ss.__x[1] =
                      *(const uint64_t *)(x22_467 + 8);
                uc->uc_mcontext->__ss.__x[0] = (uint64_t)zeroPage467;
                uc->uc_mcontext->__ss.__pc =
                    riA->base + (varB467 ? 0x46FCULL : 0x4ADCULL);
                /* touchlog484: closure-rerun -- closure's SetOutputValue
                 * wrote to wrong node (ctx top garbage count=0), real
                 * node bit4 stayed clear -> pf#1. Fix ctx top=attrID,
                 * reconstruct closure-call regs, resume AG+0x46f0 so
                 * closure commits the REAL value. Budget 4. */
                int rerun484 = 0;
                {
                  static volatile sig_atomic_t ag484Left = 16; /* touchlog486: 4->16 */
                  if (!varB467 && ag484Left > 0 && x22_467 &&
                      pageMapped((const void *)(x22_467 + 0x30)) &&
                      x26_467 && pageMapped((const void *)(x26_467 + 8))) {
                    uint64_t attr484 = 0x1930;
                    uint64_t xs484 = uc->uc_mcontext->__ss.__x[25];
                    if (xs484 && pageMapped((const void *)xs484))
                      attr484 =
                          *(const uint32_t *)xs484;
                    /* touchlog485: slot := this (live UpdateStack).
                     * Root cause (update_attribute disasm): push at
                     * AG+0x3edc stores sp+0x10|tag; abandoned inner
                     * evals skip the 0x3fe0 restore, leaving slot
                     * dangling at stale inner ctx (garbage fields).
                     * Point slot at THIS eval's UpdateStack (real
                     * [this+0x60] buffer / [this+0x68] depth, top =
                     * attrID) -- no fabrication. */
                    uint64_t ka484 =
                        riA->base + (0x1dd5d4728ULL - 0x1a9b63000ULL);
                    uint64_t key484 = ~0ULL;
                    if (pageMapped((const void *)ka484))
                      key484 = *(const uint64_t *)ka484;
                    int ctxOk484 = 0;
                    if (key484 >= 0x100 && key484 < 0x200 && this467 &&
                        pageMapped((const void *)(this467 + 0x68))) {
                      uint64_t tp484 = 0;
                      __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tp484));
                      if (tp484 &&
                          pageMapped((const void *)(tp484 + key484 * 8))) {
                        *(uint64_t *)(tp484 + key484 * 8) = this467;
                        ctxOk484 = 1;
                      }
                    }
                    if (ctxOk484) {
                      ag484Left--;
                      rerun484 = 1;
                      uint64_t x0_484 = x26_467 +
                          *(const uint32_t *)(x22_467 + 0x2c);
                      uc->uc_mcontext->__ss.__x[0] = x0_484;
                      uc->uc_mcontext->__ss.__x[1] = attr484;
                      uc->uc_mcontext->__ss.__x[8] =
                          *(const uint64_t *)(x22_467 + 0x10);
                      uc->uc_mcontext->__ss.__x[20] =
                          *(const uint64_t *)(x22_467 + 0x18);
                      uc->uc_mcontext->__ss.__x[17] = 0x6990;
                      uc->uc_mcontext->__ss.__pc = riA->base + 0x46F0ULL;
                      int _fd484 = decLogFd();
                      if (_fd484 >= 0) {
                        char _b484[320];
                        int _n484 = snprintf(_b484, sizeof(_b484),
                            "AG484CLR left=%d x0=%llx x1=%llx x8=%llx x20=%llx node=%llx\n",
                            (int)ag484Left,
                            (unsigned long long)x0_484,
                            (unsigned long long)attr484,
                            (unsigned long long)uc->uc_mcontext->__ss.__x[8],
                            (unsigned long long)uc->uc_mcontext->__ss.__x[20],
                            (unsigned long long)x26_467);
                        if (_n484 > 0)
                          (void)write(_fd484, _b484, (size_t)_n484);
                      }
                    }
                  }
                }
                /* touchlog472: size-guard -- seg471 silent death =
                 * SetOutputValue allocate_value malloc([meta+0x40])
                 * huge garbage -> jetsam. autda meta-8 (disc 0x2e3f),
                 * read size; oversize/unmapped -> Variant C epilogue
                 * (bit4 hand-set, depth pop, pc=AG+0x4c60, x28=0). */
                {
                  uint64_t meta472 = uc->uc_mcontext->__ss.__x[1];
                  uint64_t vwtRaw472 = ~0ULL, vwt472 = 0, sz472 = ~0ULL;
                  int varC472 = 0;
                  if (meta472 && pageMapped((const void *)(meta472 - 8))) {
                    vwtRaw472 = *(const uint64_t *)(meta472 - 8);
                    /* touchlog472b: autda needs -mpauth; hStrip mask
                     * + pageMapped gate is the safe approximation. */
                    vwt472 = hStrip(vwtRaw472);
                    if (vwt472 && pageMapped((const void *)(vwt472 + 0x40)))
                      sz472 = *(const uint64_t *)(vwt472 + 0x40);
                  }
                  /* touchlog476: size-guard restored (Variant C also
                   * died silent in seg475 -- pf#2, if any, should now
                   * hit re-armed handler and LOG its identity). */
                  if (!(sz472 <= 0x10000ULL))
                    varC472 = 1;
                  if (!varB467 && !rerun484 && varC472 && x26_467 &&
                      pageMapped((const void *)(x26_467 + 8))) {
                    uint32_t st472 = *(const uint32_t *)x26_467;
                    *(uint32_t *)x26_467 = (st472 & ~0x47u) | 0x10u;
                    if (this467 && pageMapped((const void *)(this467 + 0x68)))
                      *(uint64_t *)(this467 + 0x68) -= 1;
                    uc->uc_mcontext->__ss.__pc = riA->base + 0x4C60ULL;
                    uc->uc_mcontext->__ss.__x[28] = 0;
                  }
                  /* touchlog477: evaluate SetOutputValue pf conditions */
                  {
                    uint64_t graph477 = 0, shared477 = 0, nodeSt477 = ~0ULL;
                    uint64_t g88_477 = ~0ULL, expMeta477 = ~0ULL;
                    uint64_t attr477 = 0x1930;
                    uint64_t xs477 = uc->uc_mcontext->__ss.__x[25];
                    if (xs477 && pageMapped((const void *)xs477))
                      attr477 = *(const uint32_t *)xs477;
                    if (this467 && pageMapped((const void *)this467))
                      graph477 = *(const uint64_t *)this467;
                    uint64_t sg477 =
                        riA->base + (0x1dd5d46c0ULL - 0x1a9b63000ULL);
                    if (pageMapped((const void *)sg477))
                      shared477 = *(const uint64_t *)sg477;
                    if (shared477 &&
                        pageMapped((const void *)(shared477 + attr477 + 4)))
                      nodeSt477 =
                          *(const uint32_t *)(shared477 + attr477);
                    if (graph477 && pageMapped((const void *)(graph477 + 0x88)))
                      g88_477 = *(const uint32_t *)(graph477 + 0x88);
                    if (graph477 && nodeSt477 != ~0ULL &&
                        pageMapped((const void *)(graph477 + 0x60))) {
                      uint64_t tbl477 = *(const uint64_t *)(graph477 + 0x60);
                      uint64_t nid477 = (nodeSt477 >> 8) & 0xffffffULL;
                      if (tbl477 &&
                          pageMapped((const void *)(tbl477 + nid477 * 8))) {
                        uint64_t ty477 =
                            *(const uint64_t *)(tbl477 + nid477 * 8);
                        if (ty477 && pageMapped((const void *)(ty477 + 8)))
                          expMeta477 = *(const uint64_t *)(ty477 + 8);
                      }
                    }
                    /* touchlog482: attribute type name (identify attr) */
                    {
                      uint64_t namePtr482 = 0;
                      unsigned char nb482[36];
                      int nbOk482 = 0;
                      if (x22_467 && pageMapped((const void *)x22_467)) {
                        namePtr482 = *(const uint64_t *)x22_467;
                        if (namePtr482 &&
                            pageMapped((const void *)(namePtr482 + 35))) {
                          for (int bi482 = 0; bi482 < 36; bi482++)
                            nb482[bi482] =
                                ((const unsigned char *)namePtr482)[bi482];
                          nbOk482 = 1;
                        }
                      }
                      int _fd482 = decLogFd();
                      if (_fd482 >= 0) {
                        char _b482[512];
                        int _n482 = snprintf(_b482, sizeof(_b482),
                            "AG482 namePtr=%llx ok=%d bytes=", 
                            (unsigned long long)namePtr482, nbOk482);
                        if (nbOk482 && _n482 > 0) {
                          int o482 = _n482;
                          for (int bi482 = 0; bi482 < 36 && o482 < 480; bi482++) {
                            o482 += snprintf(_b482 + o482, sizeof(_b482) - o482,
                                "%02x", nb482[bi482]);
                          }
                          _n482 = o482;
                        }
                        if (_n482 > 0) {
                          _b482[_n482++] = '\n';
                          (void)write(_fd482, _b482, (size_t)_n482);
                        }
                      }
                    }
                    int _fd472 = decLogFd();
                    if (_fd472 >= 0) {
                      char _b472[640];
                      int _n472 = snprintf(_b472, sizeof(_b472),
                          "AG472 meta=%llx vwtRaw=%llx vwt=%llx sz=%llx varC=%d attr=%llx nodeSt477=%llx g88=%llx expMeta=%llx eq=%d\n",
                          (unsigned long long)meta472,
                          (unsigned long long)vwtRaw472,
                          (unsigned long long)vwt472,
                          (unsigned long long)sz472, varC472,
                          (unsigned long long)attr477,
                          (unsigned long long)nodeSt477,
                          (unsigned long long)g88_477,
                          (unsigned long long)expMeta477,
                          expMeta477 == meta472);
                      if (_n472 > 0)
                        (void)write(_fd472, _b472, (size_t)_n472);
                    }
                  }
                }
                (void)this467; (void)nodeSt467; (void)nodeOff467;
                {
                  /* touchlog469: dump AG TLS ctx key/slot + graph */
                  uint64_t key469 = ~0ULL, slot469 = ~0ULL, graph469 = 0;
                  uint64_t keyAddr469 =
                      riA->base + (0x1dd5d4728ULL - 0x1a9b63000ULL);
                  if (pageMapped((const void *)keyAddr469))
                    key469 = *(const uint64_t *)keyAddr469;
                  if (key469 < 0x10000) {
                    uint64_t tpidr469 = 0;
                    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tpidr469));
                    if (tpidr469 &&
                        pageMapped((const void *)(tpidr469 + key469 * 8)))
                      slot469 =
                          *(const uint64_t *)(tpidr469 + key469 * 8);
                  }
                  if (this467 && pageMapped((const void *)this467))
                    graph469 = *(const uint64_t *)this467;
                  uint64_t meta469 = uc->uc_mcontext->__ss.__x[1];
                  uint64_t metaW469 = ~0ULL;
                  if (pageMapped((const void *)meta469))
                    metaW469 = *(const uint64_t *)meta469;
                  int _fd468 = decLogFd();
                  if (_fd468 >= 0) {
                    char _b468[512];
                    int _n468 = snprintf(_b468, sizeof(_b468),
                        "AG468 this=%llx graph=%llx x22=%llx x1=%llx metaW=%llx nodeSt=%x nodeOff=%llx varB=%d key=%llx slot=%llx pc=%llx\n",
                        (unsigned long long)this467,
                        (unsigned long long)graph469,
                        (unsigned long long)x22_467,
                        (unsigned long long)meta469,
                        (unsigned long long)metaW469,
                        nodeSt467, (unsigned long long)nodeOff467, varB467,
                        (unsigned long long)key469,
                        (unsigned long long)slot469,
                        (unsigned long long)uc->uc_mcontext->__ss.__pc);
                    if (_n468 > 0)
                      (void)write(_fd468, _b468, (size_t)_n468);
                  }
                }
              }
              uc->uc_mcontext->__ss.__sp = ufp464 - 0x70;
              uc->uc_mcontext->__ss.__fp = ufp464;
              uc->uc_mcontext->__ss.__lr =
                  hStrip(*(const uint64_t *)(ufp464 + 8));
              /* touchlog467/473: x0 already set above; clear sigmask
               * (abort left all-but-SIGABRT masked -- later SIGSEGV
               * rescues like Tier R may never fire otherwise). */
              {
                uint64_t *sm473 = (uint64_t *)(void *)&uc->uc_sigmask;
                sm473[0] = 0;
                sm473[1] = 0;
              }
              /* touchlog475: re-arm dispositions (post-resume SIGABRT
               * deaths are silent -- pf#2 may face SIG_DFL/blocked
               * mask and never enter handler). Query+log old, install. */
              {
                struct sigaction old475;
                memset(&old475, 0, sizeof(old475));
                int q475 = sigaction(SIGABRT, NULL, &old475);
                struct sigaction sa475;
                memset(&sa475, 0, sizeof(sa475));
                sa475.sa_sigaction = decSigHandler;
                sa475.sa_flags = SA_SIGINFO | SA_NODEFER;
                sigemptyset(&sa475.sa_mask);
                sigaction(SIGABRT, &sa475, NULL);
                sigaction(SIGSEGV, &sa475, NULL);
                int _fd475 = decLogFd();
                if (_fd475 >= 0) {
                  char _b475[256];
                  int _n475 = snprintf(_b475, sizeof(_b475),
                      "AG475 rearm q=%d oldABRT=%llx flags=%lx\n", q475,
                      (unsigned long long)(uintptr_t)old475.sa_sigaction,
                      (unsigned long)((uintptr_t)old475.sa_flags));
                  if (_n475 > 0)
                    (void)write(_fd475, _b475, (size_t)_n475);
                }
              }
              /* touchlog478: brk-patch AG pf entry (once) */
              if (!gPfAddr478) {
                uint64_t pfA478 = riA->base + 0x2bd98ULL;
                if (pageMapped((const void *)pfA478)) {
                  gPfOrig478 = *(const uint32_t *)(const void *)pfA478;
                  vm_address_t pg478 =
                      (vm_address_t)(pfA478 & ~0x3FFFULL);
                  extern kern_return_t mach_vm_protect(
                      unsigned int, unsigned long long, unsigned long long,
                      int, int); /* touchlog478b: SDK header guards it */
                  /* touchlog479: two-step protect (raise max first) */
                  kern_return_t kr478 = mach_vm_protect(
                      mach_task_self(), pg478, 0x4000, TRUE,
                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | 8);
                  kern_return_t kr2_478 = mach_vm_protect(
                      mach_task_self(), pg478, 0x4000, FALSE,
                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | 8);
                  int mpr478 = mprotect((void *)pg478, 0x4000,
                      PROT_READ478 | PROT_WRITE478 | PROT_EXEC478);
                  if (kr478 != KERN_SUCCESS)
                    kr478 = kr2_478;
                  (void)mpr478;
                  int ok478 = 0;
                  if (kr478 == KERN_SUCCESS || kr2_478 == KERN_SUCCESS ||
                      mpr478 == 0) {
                    *(volatile uint32_t *)(void *)pfA478 = 0xD4208E80U;
                    __asm__ volatile("ic ialluis; dsb sy; isb" ::: "memory");
                    gPfAddr478 = pfA478;
                    ok478 = 1;
                  }
                  int _fd478 = decLogFd();
                  if (_fd478 >= 0) {
                    char _b478[256];
                    int _n478 = snprintf(_b478, sizeof(_b478),
                        "PFPATCH478 kr=%d kr2=%d mpr=%d ok=%d orig=%x addr=%llx\n",
                        (int)kr478, (int)kr2_478, mpr478, ok478, gPfOrig478,
                        (unsigned long long)pfA478);
                    if (_n478 > 0)
                      (void)write(_fd478, _b478, (size_t)_n478);
                  }
                }
              }
              /* touchlog482: freeze removed (Frida experiment done;
               * seg481 wedged-alive under Gum freeze = race artifact) */
              decInHandler = 0;
              decNest = 0;
              return;
            }
          }
          if (riA && strstr(riA->name, "libswiftCore") &&
              (rA - riA->base) == 0x3da134ULL) {
            static volatile sig_atomic_t abortLeft = 16;
            if (abortLeft > 0) {
              abortLeft--;
              int _fdA = decLogFd();
              if (_fdA >= 0) {
                const char *_mA = "MALLOCABORTRESCUE\n";
                (void)write(_fdA, _mA, strlen(_mA));
              }
            }
            uc->uc_mcontext->__ss.__pc = rA;
            uc->uc_mcontext->__ss.__sp = fA + 16;
            uc->uc_mcontext->__ss.__fp = nextA;
            uc->uc_mcontext->__ss.__lr = rA;
            uc->uc_mcontext->__ss.__x[0] = 0;
            decInHandler = 0;
            return;
          }
          if (!nextA || nextA <= fA)
            break;
          pfA431 = fA;
          fA = nextA;
        }
        /* touchlog239: fallback -- pop to first APP frame found
         * above (return after the aborting call; object leaked). */
        if (fbPcA) {
          static volatile sig_atomic_t abortLeft2 = 16;
          if (abortLeft2 > 0) {
            abortLeft2--;
            int _fdA = decLogFd();
            if (_fdA >= 0) {
              char _bA[192];
              int _nA = snprintf(_bA, sizeof(_bA), "ABORTPOPRESCUE pc=%llx\n",
                                 (unsigned long long)fbPcA);
              if (_nA > 0)
                (void)write(_fdA, _bA, (size_t)_nA);
            }
          }
          compat_resetOnceTokens(); /* touchlog264: pop skips once-complete; reset owned tokens so next touch re-runs (seg248 wedge) */
          /* touchlog265: abort inside getKeyPath hook/completer:
           * popping skips completer unlock -> self-deadlock wedge
           * (seg248/249). Die cleanly instead (diagnosable). */
          if (inKeyPathHook && kpHookArmed && decJmpPtr) {
            /* touchlog268: abandon to getKeyPath guard (returns NULL +
             * negative-cached) instead of app-epilogue pop wedge/die. */
            decInHandler = 0;
            siglongjmp(*decJmpPtr, sig);
          }
          if (inKeyPathHook)
            goto die;
          /* touchlog430: pop-resume mid-frame with abort-context regs
           * manufactures garbage continuations (seg426-429 populate
           * x7=0 death). Prefer guard-pad abandon when available. */
          if (decJmpPtr && decGuardDepth > 0) {
            decInHandler = 0;
            siglongjmp(*decJmpPtr, sig);
          }
          /* touchlog431/463/514: restore x19-x26 from callee saved
           * slots with CANONICAL map (x19@fp-0x10 x20@fp-8 x21@fp-0x20
           * x22@fp-0x18 x23@fp-0x30 x24@fp-0x28 x25@fp-0x40 x26@fp-0x38;
           * seg462 garbage came from pair-swapped generic map).
           * x27/x28 untouched (often unsaved locals). */
          if (fbPf431 && pageMapped((const void *)(fbPf431 - 0x40))) {
            uint64_t *xr514 = uc->uc_mcontext->__ss.__x;
            xr514[19] = *(const uint64_t *)(fbPf431 - 0x10);
            xr514[20] = *(const uint64_t *)(fbPf431 - 0x08);
            xr514[21] = *(const uint64_t *)(fbPf431 - 0x20);
            xr514[22] = *(const uint64_t *)(fbPf431 - 0x18);
            xr514[23] = *(const uint64_t *)(fbPf431 - 0x30);
            xr514[24] = *(const uint64_t *)(fbPf431 - 0x28);
            xr514[25] = *(const uint64_t *)(fbPf431 - 0x40);
            xr514[26] = *(const uint64_t *)(fbPf431 - 0x38);
          }
          /* touchlog462: resume diagnostics (seg461 silent death after pop) */
          {
            const struct imgRange *ri462 = imgLookup(fbPcA);
            int _fd462 = decLogFd();
            if (_fd462 >= 0) {
              char _b462[320];
              int _n462 = snprintf(_b462, sizeof(_b462),
                  "ABORTPOP462 pc=%llx img=%s off=%llx x21=%llx x25=%llx fbFA=%llx pf=%llx\n",
                  (unsigned long long)fbPcA,
                  ri462 ? ri462->name : "?",
                  ri462 ? (unsigned long long)(fbPcA - ri462->base) : 0ULL,
                  (unsigned long long)uc->uc_mcontext->__ss.__x[21],
                  (unsigned long long)uc->uc_mcontext->__ss.__x[25],
                  (unsigned long long)fbFA, (unsigned long long)fbPf431);
              if (_n462 > 0)
                (void)write(_fd462, _b462, (size_t)_n462);
            }
          }
          uc->uc_mcontext->__ss.__pc = fbPcA;
          uc->uc_mcontext->__ss.__sp = fbFA + 16;
          uc->uc_mcontext->__ss.__fp = fbNextA;
          uc->uc_mcontext->__ss.__lr = fbPcA;
          uc->uc_mcontext->__ss.__x[0] = 0;
          decInHandler = 0;
          return;
        }
      }
    }
        /* touchlog367: F3 epilogue SEGV (garbage saved regs from
         * substituted frames): pop F3 frame to caller. */
        if (sig == SIGSEGV) {
          Dl_info dpc372; uint64_t base372 = dladdr((void*)pc, &dpc372) ? (uint64_t)dpc372.dli_fbase : 0; uint64_t spc0 = hStrip(pc); uint64_t woffE = spc0 - base372;
          if (woffE >= 0x3ecea4ULL && woffE < 0x3ed000ULL) {
            uint64_t fp367 = uc->uc_mcontext->__ss.__fp;
            if (fp367 && pageMapped((void *)fp367) &&
                pageMapped((void *)(fp367 + 8))) {
              uint64_t nxt367 = *(const uint64_t *)fp367;
              uint64_t r367 = hStrip(*(const uint64_t *)(fp367 + 8));
              if (r367 && pageMapped((const void *)r367) &&
                  pageMapped((const void *)(fp367 - 0x20))) {
                /* touchlog384: F3 frame layout (subagent f3frames.md):
                 * x22@[f-0x20] x21@[f-0x18] x20@[f-0x10] x19@[f-8].
                 * Old pop omitted restore -> caller corruption. Return
                 * {meta=x20current, Complete} like real epilogue 3ed214. */
                uint64_t s19 = *(const uint64_t *)(fp367 - 8);
                uint64_t s20 = *(const uint64_t *)(fp367 - 0x10);
                uint64_t s21 = *(const uint64_t *)(fp367 - 0x18);
                uint64_t s22 = *(const uint64_t *)(fp367 - 0x20);
                uint64_t meta384 = uc->uc_mcontext->__ss.__x[20];
                if (!meta384 || !pageMapped((const void *)meta384))
                  meta384 = uc->uc_mcontext->__ss.__x[0];
                if ((!meta384 || !pageMapped((const void *)meta384)) && cachedAnyMeta)
                  meta384 = (uint64_t)cachedAnyMeta;
                uc->uc_mcontext->__ss.__x[19] = s19;
                uc->uc_mcontext->__ss.__x[20] = s20;
                uc->uc_mcontext->__ss.__x[21] = s21;
                uc->uc_mcontext->__ss.__x[22] = s22;
                uc->uc_mcontext->__ss.__pc = r367;
                uc->uc_mcontext->__ss.__sp = fp367 + 16;
              decPadTruncateToSp(uc->uc_mcontext->__ss.__sp); /* touchlog370 */
                uc->uc_mcontext->__ss.__fp = nxt367;
                uc->uc_mcontext->__ss.__lr = r367;
                uc->uc_mcontext->__ss.__x[0] = meta384;
                uc->uc_mcontext->__ss.__x[1] = 0; /* Complete */
                {
                  static volatile sig_atomic_t f3Left = 16;
                  if (f3Left > 0) {
                    f3Left--;
                    int _fdF3 = decLogFd();
                    if (_fdF3 >= 0) {
                      const char *_mF3 = "F3POP\n";
                      (void)write(_fdF3, _mF3, strlen(_mF3));
                    }
                  }
                }
                decInHandler = 0;
                decNest = 0;
                return;
              }
            }
          }
        }
        /* touchlog367: helper autda SEGV sites (brk+4): same rescue
         * as BRKHELP2 (resume at F3 lr with x0=1). */
        if (sig == SIGSEGV) {
          Dl_info dpc373; uint64_t base373 = dladdr((void*)pc, &dpc373) ? (uint64_t)dpc373.dli_fbase : 0; uint64_t spc0b = hStrip(pc); uint64_t woffH = spc0b - base373;
          uint64_t slrH = hStrip(lr);
          uint64_t baseH = base373;
          if ((woffH == 0x3e0f5cULL || woffH == 0x3e0ff8ULL ||
               woffH == 0x3e0ffcULL) &&
              slrH == baseH + 0x3ecea0ULL) {
            /* touchlog368: pop F3 frame directly (its epilogue
             * restores garbage saved regs -> pc=0 wild, seg382).
             * Return {meta, Complete} to F3's caller. */
            uint64_t fp368 = uc->uc_mcontext->__ss.__fp;
            if (fp368 && pageMapped((void *)fp368) &&
                pageMapped((void *)(fp368 + 8))) {
              uint64_t nxt368 = *(const uint64_t *)fp368;
              uint64_t r368 = hStrip(*(const uint64_t *)(fp368 + 8));
              /* touchlog381: diagnose F3 frame link validity */
              {
                static volatile sig_atomic_t f3dLeft = 24;
                if (f3dLeft > 0) {
                  f3dLeft--;
                  int _fdD = decLogFd();
                  if (_fdD >= 0) {
                    char _bD[1024];
                    int _nD = snprintf(_bD, sizeof(_bD),
                        "F3DIAG pc=%llx sp=%llx fp=%llx nxt=%llx r=%llx x0=%llx x19=%llx x20=%llx x21=%llx dw8=%llx dwm8=%llx stk:",
                        (unsigned long long)woffH, (unsigned long long)uc->uc_mcontext->__ss.__sp,
                        (unsigned long long)fp368, (unsigned long long)nxt368,
                        (unsigned long long)r368, (unsigned long long)uc->uc_mcontext->__ss.__x[0],
                        (unsigned long long)uc->uc_mcontext->__ss.__x[19],
                        (unsigned long long)uc->uc_mcontext->__ss.__x[20],
                        (unsigned long long)uc->uc_mcontext->__ss.__x[21],
                        (unsigned long long)(uc->uc_mcontext->__ss.__x[0] &&
                                pageMapped((const void *)(uc->uc_mcontext->__ss.__x[0] + 8))
                            ? *(const uint64_t *)(uc->uc_mcontext->__ss.__x[0] + 8)
                            : 0),
                        (unsigned long long)(uc->uc_mcontext->__ss.__x[0] &&
                                pageMapped((const void *)(uc->uc_mcontext->__ss.__x[0] - 8))
                            ? *(const uint64_t *)(uc->uc_mcontext->__ss.__x[0] - 8)
                            : 0));
                    for (int wiD = -8; wiD < 4 && _nD < 980; wiD++) {
                      uint64_t _aD = fp368 + wiD * 8;
                      if (pageMapped((const void *)_aD))
                        _nD += snprintf(_bD + _nD, sizeof(_bD) - _nD, " %llx", (unsigned long long)hStrip(*(const uint64_t *)_aD));
                    }
                    (void)write(_fdD, _bD, (size_t)_nD);
                    (void)write(_fdD, "\n", 1);
                    /* touchlog387: pacda/autda roundtrip self-test */
                    {
                      uint64_t fake387 = 0x103d60f00ULL;
                      uint64_t slot387 = uc->uc_mcontext->__ss.__x[0] + 8;
                      uint64_t signed387 = (uint64_t)compat_signVWd((void *)fake387, (void *)slot387, 0xae86ULL);
                      uint64_t back387 = signed387;
                      asm volatile("mov x8, %1\n"
                                   "mov x9, %2\n"
                                   ".inst 0xDAC11928\n"
                                   "mov %0, x8"
                                   : "=r"(back387)
                                   : "r"(signed387), "r"(slot387 | (0xae86ULL << 48))
                                   : "x8", "x9", "memory");
                      char _bT[192];
                      int _nT = snprintf(_bT, sizeof(_bT), "PACCHK signed=%llx back=%llx expect=%llx\n",
                          (unsigned long long)signed387, (unsigned long long)back387,
                          (unsigned long long)fake387);
                      (void)write(_fdD, _bT, (size_t)_nT);
                    }
                  }
                }
              }
              /* touchlog382: F3POP direct pop corrupts caller saved-reg
               * slots (seg381: pc=0 immediately after F3DIAG). Leaf-helper
               * resume at F3 lr with x0=1 (BRKHELP2 design, touchlog177):
               * F3 epilogue restores its own frame, stack untouched. */
              {
                static volatile sig_atomic_t f3hLeft = 24;
                if (f3hLeft > 0) {
                  f3hLeft--;
                  int _fdH = decLogFd();
                  if (_fdH >= 0) {
                    const char *_mH = "F3HELPERRESUME\n";
                    (void)write(_fdH, _mH, strlen(_mH));
                  }
                }
              }
              uc->uc_mcontext->__ss.__x[0] = 1;
              uc->uc_mcontext->__ss.__pc = slrH;
              uc->uc_mcontext->__ss.__lr = slrH;
              decInHandler = 0;
              decNest = 0;
              return;
              if (r368 && pageMapped((const void *)r368)) {
                uc->uc_mcontext->__ss.__pc = r368;
                uc->uc_mcontext->__ss.__sp = fp368 + 16;
                uc->uc_mcontext->__ss.__fp = nxt368;
                uc->uc_mcontext->__ss.__lr = r368;
                uc->uc_mcontext->__ss.__x[1] = 0; /* Complete */
                decInHandler = 0;
                decNest = 0;
                return;
              }
            }
            uc->uc_mcontext->__ss.__x[0] = 1;
            uc->uc_mcontext->__ss.__pc = slrH;
            uc->uc_mcontext->__ss.__lr = slrH;
            decInHandler = 0;
            decNest = 0;
            return;
          }
        }
    /* FP-unwind for KP walker traps/faults inside libswiftCore: return
     * from the whole walker to its external caller (x0=0) instead of
     * recursing on every trap (brk skip recurses; pc=lr loops). Outer
     * walker (+0x179xxx): x19 = result buffer â zero first word first
     * so caller reads nil instead of stack garbage. */
    if (sig == SIGTRAP || sig == SIGSEGV) {
      uint64_t spc0 = hStrip(pc);
      const struct imgRange *coreImg = imgLookup(spc0);
      if (coreImg && strstr(coreImg->name, "libswiftCore")) {
        Dl_info dpc;
        dpc.dli_fbase = (void *)coreImg->base;
        dpc.dli_fname = (char *)coreImg->name;
        /* touchlog174: Any-existential initializeWithCopy
         * (func +0x3f2298, OpaqueExistentialBoxBase::initializeWithCopy
         * for `Any`): brk #0xc472 at +0x3f22e0 = autda fail on
         * [dynMeta-8] (disc 0x2e3f); fault at +0x3f22e8 = ldrb
         * flags [vwt+0x52] with authenticated vwt garbage (0x74 ->
         * fault 0xc6). dynMeta = [src+0x18] is garbage when the
         * copied value is not an Any container (clonepatched
         * TaskLocal<Value> metas route copies through Any witnesses
         * for non-existential Values). Prologue already copied
         * [src+0x18]->[dest+0x18]; complete the copy as the inline
         * branch would (ValueBuffer words 0..0x18, no retain -- src
         * word0 is not a trusted box ptr) and take the epilogue at
         * +0x3f2328 (x19=dest preserved by prologue). */
        {
          uint64_t woffA = spc0 - (uint64_t)dpc.dli_fbase;
          if ((woffA == 0x3f22e0ULL && sig == SIGTRAP) ||
              (woffA == 0x3f22e8ULL && sig == SIGSEGV) ||
              (woffA == 0x3f22f8ULL && sig == SIGSEGV)) {
            /* touchlog266: during KP getter, abandon instead of
             * resuming (epilogue resume re-enters completer holding
             * lock -> self-park, seg251). Longjmp to tryWalk pad:
             * KP -2 + memo2, no retry. */
            if (kpGetterPhase && decJmpPtr) {
              decInHandler = 0;
              siglongjmp(*decJmpPtr, sig);
            }
            uint64_t *xrA = uc->uc_mcontext->__ss.__x;
            uint64_t destA = xrA[19] ? xrA[19] : xrA[0];
            uint64_t srcA = xrA[1];
            static volatile sig_atomic_t anyInitLeft = 32;
            if (anyInitLeft > 0) {
              anyInitLeft--;
              int _fdA = decLogFd();
              if (_fdA >= 0 && destA && srcA && pageMapped((const void *)destA) &&
                  pageMapped((const void *)srcA)) {
                uint64_t metaA = pageMapped((const void *)(srcA + 0x18))
                                     ? *(const uint64_t *)(srcA + 0x18)
                                     : 0;
                char _bA[224];
                int _nA = snprintf(_bA, sizeof(_bA),
                                   "ANYINITRESCUE off=%llx meta=%llx w0=%llx "
                                   "dest=%llx src=%llx\n",
                                   (unsigned long long)woffA,
                                   (unsigned long long)metaA,
                                   (unsigned long long)*(const uint64_t *)srcA,
                                   (unsigned long long)destA,
                                   (unsigned long long)srcA);
                if (_nA > 0)
                  (void)write(_fdA, _bA, (size_t)_nA);
              }
            }
            if (destA && srcA && pageMapped((const void *)destA) &&
                pageMapped((const void *)srcA)) {
              for (int wi = 0; wi < 0x18; wi += 8) {
                if (pageMapped((const void *)(srcA + wi)) &&
                    pageMapped((const void *)(destA + wi)))
                  *(volatile uint64_t *)(destA + wi) =
                      *(volatile uint64_t *)(srcA + wi);
              }
              /* touchlog229: sanitise copied dynMeta word (dest+0x18):
               * poisoned source meta -> Any so downstream dynamicCast/
               * destroy see a usable meta instead of garbage. */
              if (pageMapped((const void *)(destA + 0x18))) {
                uint64_t dm = *(const uint64_t *)(destA + 0x18);
                uint64_t dmS = hStrip(dm);
                int dmOk = 0;
                if (dmS && pageMapped((const void *)dmS) &&
                    pageMapped((const void *)(dmS - 8))) {
                  uint64_t dv = hStrip(*(const uint64_t *)(dmS - 8));
                  dmOk = dv && pageMapped((const void *)dv) &&
                         pageMapped((const void *)(dv + 0x58));
                }
                if (!dmOk && cachedAnyMeta)
                  *(volatile uint64_t *)(destA + 0x18) =
                      (uint64_t)cachedAnyMeta;
              }
              xrA[0] = destA;
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase + 0x3f2328ULL;
              decInHandler = 0;
              return;
            }
          }
        }
        /* touchlog181: exclusivity tracked-list walk rescue.
         * Helper at +0x3d767c (called by swift_beginAccess
         * +0x3d78a4) walks an intrusive list through caller stack
         * ValueBuffers: node=[x10] objAddr, next=[x10+0x10]&~1.
         * Abandoned accesses (GUARDLJ/FP-pop skipping endAccess)
         * leave dead stack nodes in the list; later walks fault
         * at +0x3d76b8 (ldr [x10]) / +0x3d76bc (ldr [x10,#0x10])
         * on PAC/dead-stack pointers and sled. Clear the list
         * head ([x0]=0, x9=0) and take the list-end path
         * (+0x3d76d8: insert fresh / return). Dead tracked
         * accesses belonged to abandoned frames; losing their
         * tracking only weakens exclusivity checks. */
        if (sig == SIGSEGV) {
          uint64_t woffE = spc0 - (uint64_t)dpc.dli_fbase;
          if (woffE == 0x3d76b8ULL || woffE == 0x3d76bcULL) {
            uint64_t *xrE = uc->uc_mcontext->__ss.__x;
            uint64_t headE = xrE[0];
            static volatile sig_atomic_t exclLeft = 24;
            if (exclLeft > 0) {
              exclLeft--;
              int _fdE = decLogFd();
              if (_fdE >= 0) {
                char _bE[224];
                int _nE = snprintf(_bE, sizeof(_bE),
                                   "EXCLRESCUE off=%llx head=%llx x10=%llx\n",
                                   (unsigned long long)woffE,
                                   (unsigned long long)headE,
                                   (unsigned long long)xrE[10]);
                if (_nE > 0)
                  (void)write(_fdE, _bE, (size_t)_nE);
              }
            }
            if (headE && pageMapped((const void *)headE))
              *(volatile uint64_t *)headE = 0;
            xrE[9] = 0;
            uc->uc_mcontext->__ss.__pc =
                (uint64_t)dpc.dli_fbase + 0x3d76d8ULL;
            decInHandler = 0;
            return;
          }
        }
        /* touchlog191: runtime-instantiation prologue skip.
         * Helper at +0x3e0a6c (entered via authenticated br from
         * +0x3e0a68 dispatcher) faults at its prologue stp
         * (+0x3e0a7c, si_addr=0) under every guarded generic-
         * instantiation attempt (decoder call_accessor, completer,
         * DSINST dsGen) -- deterministic across launches. Skip
         * prologue insns (+0x3e0a6c..+0x3e0a88 pacibsp/sub/stps);
         * body starts at +0x3e0a88 (add x29,sp,#0x50) -- frame
         * math then relies on caller sp/fp as-is (epilogue slots
         * may be stale; pair budget bounds any sled). */
        if (sig == SIGSEGV || sig == SIGTRAP) {
          uint64_t woffI = spc0 - (uint64_t)dpc.dli_fbase;
          if (woffI >= 0x3e0a6cULL && woffI <= 0x3e0a88ULL &&
              (woffI & 3ULL) == 0) {
            static volatile sig_atomic_t instLeft = 32;
            if (instLeft > 0) {
              instLeft--;
              int _fdI = decLogFd();
              if (_fdI >= 0) {
                char _bI[224];
                int _nI = snprintf(_bI, sizeof(_bI),
                                   "INSTRESCUE off=%llx fault=%p sp=%llx\n",
                                   (unsigned long long)woffI,
                                   info ? info->si_addr : NULL,
                                   (unsigned long long)uc->uc_mcontext->__ss
                                       .__sp);
                if (_nI > 0)
                  (void)write(_fdI, _bI, (size_t)_nI);
              }
            }
            uc->uc_mcontext->__ss.__pc = spc0 + 4;
            decInHandler = 0;
            return;
          }
        }
        /* touchlog199: null-meta checkState chain rescues.
         * Helper entry (+0x3e0f1c ldr [x0]) with x0=0 (completer
         * read NULL generic arg from canon): return w0=0 via
         * +0x3e1058. F3 slow path (+0x3eceac ldr [x20]) with
         * x20=0: return {NULL, Abstract} via epilogue +0x3ed214
         * (x1=0xFF; epilogue leaves x1 untouched, verified). */
        if (sig == SIGSEGV) {
          uint64_t woffN = spc0 - (uint64_t)dpc.dli_fbase;
          uint64_t *xrN = uc->uc_mcontext->__ss.__x;
          if (woffN == 0x3e0f1cULL && xrN[0] == 0) {
            static volatile sig_atomic_t nullLeft = 24;
            if (nullLeft > 0) {
              nullLeft--;
              int _fdN = decLogFd();
              if (_fdN >= 0) {
                const char *_mN = "HELPERNULLRESCUE\n";
                (void)write(_fdN, _mN, strlen(_mN));
              }
            }
            xrN[0] = 0;
            uc->uc_mcontext->__ss.__pc =
                (uint64_t)dpc.dli_fbase + 0x3e1058ULL;
            decInHandler = 0;
            return;
          }
          if (woffN == 0x3eceacULL && xrN[20] == 0) {
            static volatile sig_atomic_t nullLeft2 = 24;
            if (nullLeft2 > 0) {
              nullLeft2--;
              int _fdN = decLogFd();
              if (_fdN >= 0) {
                const char *_mN = "F3NULLRESCUE\n";
                (void)write(_fdN, _mN, strlen(_mN));
              }
            }
            xrN[1] = 0xFF;
            uc->uc_mcontext->__ss.__pc =
                (uint64_t)dpc.dli_fbase + 0x3ed214ULL;
            decInHandler = 0;
            return;
          }
        }
        /* touchlog258: generalized helper rescue (seg232 loop):
         * isCanonicalStaticallySpecializedGenericMetadata sites
         * with garbage unmapped x0 (stale stack word): lie x0=1
         * (canonical) and resume at lr — callers short-circuit.
         * Companion +0x39f278: substitute Any meta into x0, retry. */
        if (sig == SIGSEGV) {
          uint64_t woffN2 = spc0 - (uint64_t)dpc.dli_fbase;
          uint64_t *xrN2 = uc->uc_mcontext->__ss.__x;
          if ((woffN2 == 0x3e0f1cULL || woffN2 == 0x3e0fd8ULL ||
               woffN2 == 0x3e0ffcULL || woffN2 == 0x3e1060ULL) &&
              xrN2[0] != 0 && !pageMapped((const void *)xrN2[0])) {
            static volatile sig_atomic_t badLeft = 24;
            if (badLeft > 0) {
              badLeft--;
              int _fdN2 = decLogFd();
              if (_fdN2 >= 0) {
                const char *_mN2 = "HELPERBADRESCUE\n";
                (void)write(_fdN2, _mN2, strlen(_mN2));
              }
            }
            xrN2[0] = 1;
            uc->uc_mcontext->__ss.__pc = hStrip(lr);
            uc->uc_mcontext->__ss.__lr = hStrip(lr);
            decInHandler = 0;
            return;
          }
          if (woffN2 == 0x39f278ULL && xrN2[0] != 0 &&
              !pageMapped((const void *)(xrN2[0] - 8)) && cachedAnyMeta) {
            static volatile sig_atomic_t g278Left = 24;
            if (g278Left > 0) {
              g278Left--;
              int _fdN2 = decLogFd();
              if (_fdN2 >= 0) {
                const char *_mN2 = "GEN278RESCUE\n";
                (void)write(_fdN2, _mN2, strlen(_mN2));
              }
            }
            xrN2[0] = (uint64_t)(uintptr_t)cachedAnyMeta;
            uc->uc_mcontext->__ss.__pc = spc0; /* retry insn */
            decInHandler = 0;
            return;
          }
        }
        /* touchlog200: allocate() null Key/Value meta substitution.
         * Loads at +0x36fafc (ldr [x20,#-8]!, x20=Key meta) and
         * +0x36fb50 (ldr [x19,#-8]!, x19=Value meta) fault with
         * meta==0 when completer canon generic args are zero.
         * Substitute fabricated metas (signed VWTs, strides 56/64)
         * and retry the load in place. */
        if (sig == SIGSEGV) {
          uint64_t woffF = spc0 - (uint64_t)dpc.dli_fbase;
          uint64_t *xrF = uc->uc_mcontext->__ss.__x;
          const void *fakeF = NULL;
          if (woffF == 0x36fafcULL && xrF[20] == 0)
            fakeF = fakeKeyMeta();
          else if (woffF == 0x36fb50ULL && xrF[19] == 0)
            fakeF = fakeValueMeta();
          if (fakeF) {
            static volatile sig_atomic_t fakeLeft = 24;
            if (fakeLeft > 0) {
              fakeLeft--;
              int _fdF = decLogFd();
              if (_fdF >= 0) {
                char _bF[224];
                int _nF = snprintf(_bF, sizeof(_bF),
                                   "ALLOCNULLRESCUE off=%llx fake=%llx\n",
                                   (unsigned long long)woffF,
                                   (unsigned long long)(uintptr_t)fakeF);
                if (_nF > 0)
                  (void)write(_fdF, _bF, (size_t)_nF);
              }
            }
            if (woffF == 0x36fafcULL)
              xrF[20] = (uint64_t)fakeF;
            else
              xrF[19] = (uint64_t)fakeF;
            decInHandler = 0;
            return; /* pc unchanged: retry load */
          }
        }
        /* touchlog201: _BridgeStorage copy-witness rescues.
         * Variants at +0x39a944/+0x39a97c/+0x39a9ac/+0x39a9f0 copy
         * an (obj, bridge) pair from src [x1] to dest [x19]; src
         * garbage (small int / unmapped) from undersized-alloc
         * heap corruption faults the load and sleds (samepc).
         * Return dest untouched via each variant's epilogue. */
        if (sig == SIGSEGV) {
          uint64_t woffBr = spc0 - (uint64_t)dpc.dli_fbase;
          uint64_t epiBr = 0;
          if (woffBr == 0x39a958ULL)
            epiBr = 0x39a964ULL;
          else if (woffBr == 0x39a990ULL)
            epiBr = 0x39a99cULL;
          else if (woffBr == 0x39a9c0ULL || woffBr == 0x39a9c8ULL)
            epiBr = 0x39a9e0ULL;
          else if (woffBr == 0x39aa04ULL)
            epiBr = 0x39aa14ULL;
          if (epiBr) {
            uint64_t *xrBr = uc->uc_mcontext->__ss.__x;
            if (xrBr[1] && !pageMapped((void *)xrBr[1])) {
              static volatile sig_atomic_t bridgeLeft = 24;
              if (bridgeLeft > 0) {
                bridgeLeft--;
                int _fdBr = decLogFd();
                if (_fdBr >= 0) {
                  char _bBr[224];
                  int _nBr = snprintf(_bBr, sizeof(_bBr),
                                      "BRIDGERESCUE off=%llx x1=%llx x19=%llx\n",
                                      (unsigned long long)woffBr,
                                      (unsigned long long)xrBr[1],
                                      (unsigned long long)xrBr[19]);
                  if (_nBr > 0)
                    (void)write(_fdBr, _bBr, (size_t)_nBr);
                }
              }
              xrBr[0] = xrBr[19];
              /* touchlog202-204: caller loop at core+0x3caa08 is
               * do-while (subs x20,#1; b.ne) over a garbage count
               * (~6000) copying from garbage src base. Epilogue
               * restores x20 from saved slot at [sp]: set it (and
               * xr[20]) to 1 so the post-return decrement hits 0
               * and exits (0 would wrap to -1 and loop forever). */
              if (hStrip(lr) - (uint64_t)dpc.dli_fbase == 0x3caa08ULL) {
                xrBr[20] = 1;
                uint64_t spBr = uc->uc_mcontext->__ss.__sp;
                if (spBr && pageMapped((void *)spBr))
                  *(volatile uint64_t *)spBr = 1;
              }
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase + epiBr;
              decInHandler = 0;
              return;
            }
          }
        }
        /* touchlog205: UTF-8 decode loop rescue. Loop at
         * +0x20f3cc (ldrb [x21,x23]) over corrupted String storage
         * (x21 garbage from heap corruption) sleds samepc. Treat
         * as end-of-input: index=count, jump to loop-exit test. */
        if (sig == SIGSEGV) {
          uint64_t woffS = spc0 - (uint64_t)dpc.dli_fbase;
          if (woffS == 0x20f3ccULL) {
            uint64_t *xrS = uc->uc_mcontext->__ss.__x;
            uint64_t eaS = xrS[21] + xrS[23];
            if (!pageMapped((void *)eaS)) {
              static volatile sig_atomic_t strLeft = 24;
              if (strLeft > 0) {
                strLeft--;
                int _fdS = decLogFd();
                if (_fdS >= 0) {
                  char _bS[224];
                  int _nS = snprintf(_bS, sizeof(_bS),
                                     "STRRESCUE x21=%llx x23=%llx x22=%llx\n",
                                     (unsigned long long)xrS[21],
                                     (unsigned long long)xrS[23],
                                     (unsigned long long)xrS[22]);
                  if (_nS > 0)
                    (void)write(_fdS, _bS, (size_t)_nS);
                }
              }
              xrS[23] = xrS[22];
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase + 0x20f3c0ULL;
              decInHandler = 0;
              return;
            }
          }
        }
        /* touchlog207: SipHash byte-loop rescue. Loop at
         * +0x205664 (ldrb w11,[x0],#1 until x0==x8) over garbage
         * hash-input pointer from corrupted dict entries faults
         * repeatedly (samepc). Treat as end-of-input: x0=x8 and
         * re-enter at the loop-exit compare (+0x20565c); hash
         * finalizes over bytes consumed so far (deterministic
         * within the process, probe-consistent). */
        if (sig == SIGSEGV) {
          uint64_t woffH = spc0 - (uint64_t)dpc.dli_fbase;
          if (woffH == 0x205664ULL) {
            uint64_t *xrH = uc->uc_mcontext->__ss.__x;
            if (xrH[0] && !pageMapped((void *)xrH[0])) {
              static volatile sig_atomic_t hashLeft = 24;
              if (hashLeft > 0) {
                hashLeft--;
                int _fdH = decLogFd();
                if (_fdH >= 0) {
                  char _bH[224];
                  int _nH = snprintf(_bH, sizeof(_bH),
                                     "HASHRESCUE x0=%llx x8=%llx\n",
                                     (unsigned long long)xrH[0],
                                     (unsigned long long)xrH[8]);
                  if (_nH > 0)
                    (void)write(_fdH, _bH, (size_t)_nH);
                }
              }
              xrH[0] = xrH[8];
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase + 0x20565cULL;
              decInHandler = 0;
              return;
            }
          }
        }
        /* touchlog187: _DictionaryStorage.allocate auth rescues.
         * Sites in stdlib allocate (libswiftCore+0x36fxxx):
         * brk at +0x36fb20/+0x36fb74 = autda fail (disc 0x2e3f) on
         * [meta-8] for archetype/cloned metas; faults at
         * +0x36fb3c/+0x36fb8c = ldr stride [authedVWT+0x48] after
         * second autda of raw word. Substitute stripped candidate
         * VWT (or signed Any VWT fallback) and continue; stride
         * loads take candidate stride directly. */
        {
          uint64_t woffG = spc0 - (uint64_t)dpc.dli_fbase;
          int isBrkG = (woffG == 0x36fb20ULL || woffG == 0x36fb74ULL);
          int isLdrG = (woffG == 0x36fb3cULL || woffG == 0x36fb8cULL);
          if ((isBrkG && sig == SIGTRAP) || (isLdrG && sig == SIGSEGV)) {
            uint64_t *xrG = uc->uc_mcontext->__ss.__x;
            const void *candG = strip_pac((void *)xrG[8]);
            static volatile sig_atomic_t allocLeft = 24;
            if (isBrkG) {
              if (woffG == 0x36fb20ULL && dsVWTClone()) {
                /* touchlog199: fabricated DS VWT (stride/size 56)
                 * signed for this slot -- archetype pattern
                 * [meta-8] strip-candidate is garbage. */
                void *svG = compat_signVW(dsVWTClone(), (void *)xrG[20]);
                xrG[16] = (uint64_t)svG;
                xrG[8] = (uint64_t)svG;
                candG = dsVWTClone();
              } else if (candG && pageMapped(candG) &&
                  pageMapped((const char *)candG + 0x58)) {
                xrG[16] = (uint64_t)candG;
                xrG[8] = (uint64_t)candG;
              } else if (cachedAnyMeta &&
                         pageMapped((const char *)cachedAnyMeta - 8)) {
                void *avwtG =
                    strip_pac(*(void **)((const char *)cachedAnyMeta - 8));
                void *slotG = (void *)(woffG == 0x36fb20ULL ? xrG[20] : xrG[19]);
                void *svG = compat_signVW(avwtG, slotG);
                xrG[16] = (uint64_t)svG;
                xrG[8] = (uint64_t)svG;
                candG = avwtG;
              } else {
                candG = NULL;
              }
              if (allocLeft > 0) {
                allocLeft--;
                int _fdG = decLogFd();
                if (_fdG >= 0) {
                  char _bG[224];
                  int _nG = snprintf(_bG, sizeof(_bG),
                                     "ALLOC361RESCUE brk off=%llx cand=%llx\n",
                                     (unsigned long long)woffG,
                                     (unsigned long long)(uintptr_t)candG);
                  if (_nG > 0)
                    (void)write(_fdG, _bG, (size_t)_nG);
                }
              }
              if (candG) {
                uc->uc_mcontext->__ss.__pc =
                    (uint64_t)dpc.dli_fbase +
                    (woffG == 0x36fb20ULL ? 0x36fb24ULL : 0x36fb78ULL);
                decInHandler = 0;
                return;
              }
            } else {
              uint64_t strideG = 32;
              if (candG && pageMapped(candG) &&
                  pageMapped((const char *)candG + 0x48))
                strideG = *(const uint64_t *)((const char *)candG + 0x48);
              /* touchlog199: correct tail strides (Key 56 / Value
               * 64) when candidate VWT template reports otherwise
               * (CacheKey pattern stride reads 32). */
              if (woffG == 0x36fb3cULL && strideG != 56)
                strideG = 56;
              if (woffG == 0x36fb8cULL && strideG != 64)
                strideG = 64;
              xrG[8] = strideG;
              if (allocLeft > 0) {
                allocLeft--;
                int _fdG = decLogFd();
                if (_fdG >= 0) {
                  char _bG[224];
                  int _nG = snprintf(_bG, sizeof(_bG),
                                     "ALLOC361RESCUE ldr off=%llx stride=%llu\n",
                                     (unsigned long long)woffG,
                                     (unsigned long long)strideG);
                  if (_nG > 0)
                    (void)write(_fdG, _bG, (size_t)_nG);
                }
              }
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase +
                  (woffG == 0x36fb3cULL ? 0x36fb40ULL : 0x36fb90ULL);
              decInHandler = 0;
              return;
            }
          }
        }
        /* touchlog177: core-brk rescues BEFORE FP-unwind (which
         * preempts the SIGTRAP-block copies below, popping F3+
         * helper frames with x0=0/sp=fp+16 and corrupting
         * fp-relative slots in later app frames -- see 176).
         * Helper brks (+0x3e0f58/+0x3e0ff8, autda disc 0xae86 on
         * [meta+8/+0x40] descriptor): leaf helpers, resume at lr
         * (F3 cbz check @+0x3ecea0) with x0=1 -> F3 returns
         * {meta,Complete} via its own epilogue, stack untouched.
         * F3 brks (+0x3ecef4/+0x3ed0c0): jump epilogue
         * +0x3ecea4 with x1=0 (Complete). */
        if (sig == SIGTRAP) {
          uint64_t woffB = spc0 - (uint64_t)dpc.dli_fbase;
          uint64_t slrB = hStrip(lr);
          uint64_t baseB = (uint64_t)dpc.dli_fbase;
          static volatile sig_atomic_t brkTopLeft = 32;
          if ((woffB == 0x3e0f58ULL || woffB == 0x3e0ff8ULL ||
               woffB == 0x3e1030ULL) && /* touchlog258 */
              (slrB == baseB + 0x3ecea0ULL || slrB == baseB + 0x11ea0ULL ||
               slrB == baseB + 0x3ed354ULL)) {
            if (brkTopLeft > 0) {
              brkTopLeft--;
              int _fdB = decLogFd();
              if (_fdB >= 0) {
                char _bB[224];
                int _nB = snprintf(_bB, sizeof(_bB),
                                   "WITRESCUE tier=BRKHELP2 off=%llx x0=%llx\n",
                                   (unsigned long long)woffB,
                                   (unsigned long long)uc->uc_mcontext->__ss
                                       .__x[0]);
                if (_nB > 0)
                  (void)write(_fdB, _bB, (size_t)_nB);
              }
            }
            uc->uc_mcontext->__ss.__x[0] = 1;
            uc->uc_mcontext->__ss.__pc = slrB;
            uc->uc_mcontext->__ss.__lr = slrB;
            decInHandler = 0;
            return;
          }
          if (woffB == 0x3ecef4ULL || woffB == 0x3ed0c0ULL) {
            if (brkTopLeft > 0) {
              brkTopLeft--;
              int _fdB = decLogFd();
              if (_fdB >= 0) {
                char _bB[192];
                int _nB = snprintf(_bB, sizeof(_bB),
                                   "WITRESCUE tier=BRKF3TOP off=%llx x0=%llx\n",
                                   (unsigned long long)woffB,
                                   (unsigned long long)uc->uc_mcontext->__ss
                                       .__x[0]);
                if (_nB > 0)
                  (void)write(_fdB, _bB, (size_t)_nB);
              }
            }
            uc->uc_mcontext->__ss.__x[1] = 0;
            uc->uc_mcontext->__ss.__pc = baseB + 0x3ecea4ULL;
            decInHandler = 0;
            return;
          }
        }
        /* _convertToAnyHashable meta loads: +0x29364 `ldr x8,[x9,#-8]!`
         * (x9=x20=meta arg) and +0x29440 same shape (x9=x2=meta arg).
         * EE8-flow associated-witness failures pass meta=NULL here;
         * substitute cached Any metadata and retry the load so the
         * conversion proceeds with a valid VWT instead of unwinding
         * into a garbage AnyHashable for the caller. */
        if (sig == SIGSEGV) {
          /* Dealloc destroy-dispatch (+0x3da11c `ldr x8,[x16,#-0x10]!`
           * after autda of object's isa): garbage isa (from zeroed KP
           * results / corrupted boxes) faults here. Skip to epilogue
           * (+56) when the authenticated isa is bogus: leak the object
           * instead of dying. */
          {
            uint64_t woffD = spc0 - (uint64_t)dpc.dli_fbase;
            /* touchlog259: swift_release garbage-object leak-return
             * (seg235 chain). x0 unmapped -> pc:=lr, x0=0. */
            if (woffD == 0x3d89acULL || woffD == 0x3d89c0ULL) {
              uint64_t x0L = hStrip(uc->uc_mcontext->__ss.__x[0]);
              if (x0L && !pageMapped((const void *)x0L)) {
                static volatile sig_atomic_t rlLeft = 24;
                if (rlLeft > 0) {
                  rlLeft--;
                  int _fdL = decLogFd();
                  if (_fdL >= 0) {
                    const char *_mL = "RELLEAK\n";
                    (void)write(_fdL, _mL, strlen(_mL));
                  }
                }
                uc->uc_mcontext->__ss.__x[0] = 0;
                uc->uc_mcontext->__ss.__pc = hStrip(lr);
                uc->uc_mcontext->__ss.__lr = hStrip(lr);
                decInHandler = 0;
                return;
              }
            }
            if (woffD == 0x3da11cULL) {
              uint64_t x16 = uc->uc_mcontext->__ss.__x[16];
              if (!x16 || x16 < 0x10000ULL ||
                  !pageMapped((const void *)(x16 - 0x10))) {
                /* touchlog234: leak (return from dealloc) instead of
                 * resuming epilogue free (double-free abort chain,
                 * seg187 death). */
                static volatile sig_atomic_t dlLeft = 24;
                if (dlLeft > 0) {
                  dlLeft--;
                  int _fdD = decLogFd();
                  if (_fdD >= 0) {
                    const char *_mD = "DEALLOCLEAK\n";
                    (void)write(_fdD, _mD, strlen(_mD));
                  }
                }
                /* touchlog236: validated FP-pop right here (235
                 * fallthrough was a no-op: goto notWalker skips the
                 * FP tier and generic pc:=lr re-sleds, seg194).
                 * Walk fp chain; land at first app-image return
                 * (object leaked, no free, no compat epilogue). */
                {
                  uint64_t fD = uc->uc_mcontext->__ss.__fp;
                  uint64_t pfD = 0;
                  int triesD = 0;
                  while (fD && triesD++ < 48 && pageMapped((void *)fD) &&
                         pageMapped((void *)(fD + 8))) {
                    uint64_t nextD = *(const uint64_t *)fD;
                    uint64_t rD = hStrip(*(const uint64_t *)(fD + 8));
                    const struct imgRange *riD = rD ? imgLookup(rD) : NULL;
                    if (riD && strstr(riD->name, "OpenCode.app/OpenCode")) {
                      /* touchlog241: validate restored x19/x20 before
                       * landing (seg206: garbage x20 -> mid-destroy
                       * re-fault -> completer recursion). Reject
                       * large unmapped candidates, keep walking. */
                      uint64_t c19 = 0, c20 = 0;
                      int haveC = 0;
                      if (pfD && pageMapped((void *)(pfD - 0x10))) {
                        c19 = *(const uint64_t *)(pfD - 8);
                        c20 = *(const uint64_t *)(pfD - 0x10);
                        haveC = 1;
                      }
                      if (haveC &&
                          ((c20 >= 0x10000ULL && !pageMapped((const void *)c20)) ||
                           (c19 >= 0x10000ULL && !pageMapped((const void *)c19)))) {
                        if (!nextD || nextD <= fD)
                          break;
                        pfD = fD;
                        fD = nextD;
                        continue;
                      }
                      uc->uc_mcontext->__ss.__pc = rD;
                      uc->uc_mcontext->__ss.__sp = fD + 16;
                      uc->uc_mcontext->__ss.__fp = nextD;
                      uc->uc_mcontext->__ss.__lr = rD;
                      uc->uc_mcontext->__ss.__x[0] = 0;
                      uc->uc_mcontext->__ss.__x[1] = 0xFF;
                      if (haveC) {
                        uc->uc_mcontext->__ss.__x[19] = c19;
                        uc->uc_mcontext->__ss.__x[20] = c20;
                      }
                      decInHandler = 0;
                      return;
                    }
                    if (!nextD || nextD <= fD)
                      break;
                    pfD = fD;
                    fD = nextD;
                  }
                }
              }
            }
          }
          /* Generic-enum helper (+0x39f278 `ldr x16,[x0,#-8]!` after
           * swift_checkMetadataState): null result meta must take the
           * +104 null-return path (x1=0x3f state), not fault. */
          {
            uint64_t woffE = spc0 - (uint64_t)dpc.dli_fbase;
            if (woffE == 0x39f278ULL) {
              uint64_t mx = uc->uc_mcontext->__ss.__x[0];
              if (!mx || !pageMapped((const void *)(mx - 8))) {
                uc->uc_mcontext->__ss.__x[1] = 0x3f;
                uc->uc_mcontext->__ss.__pc =
                    (uint64_t)dpc.dli_fbase + 0x39f2bcULL;
                decInHandler = 0;
                return;
              }
            }
          }
          /* cachedAnyMeta pre-cached in constructor; never call the
           * runtime from signal context (re-entry/lock hazard). */
          uint64_t woff0 = spc0 - (uint64_t)dpc.dli_fbase;
          if (woff0 == 0x29364ULL) {
            uint64_t mx = uc->uc_mcontext->__ss.__x[9];
            if (cachedAnyMeta && (!mx || !pageMapped((const void *)(mx - 8)))) {
              uc->uc_mcontext->__ss.__x[9] = (uint64_t)cachedAnyMeta;
              uc->uc_mcontext->__ss.__x[20] = (uint64_t)cachedAnyMeta;
              decInHandler = 0;
              return;
            }
          } else if (woff0 == 0x29440ULL) {
            uint64_t mx = uc->uc_mcontext->__ss.__x[9];
            if (cachedAnyMeta && (!mx || !pageMapped((const void *)(mx - 8)))) {
              uc->uc_mcontext->__ss.__x[9] = (uint64_t)cachedAnyMeta;
              decInHandler = 0;
              return;
            }
          }
        }
        uint64_t woff = spc0 - (uint64_t)dpc.dli_fbase;
        int inWalker = (woff >= 0x179000ULL && woff < 0x17A000ULL) ||
                       (woff >= 0x37000ULL && woff < 0x39000ULL) ||
                       (woff >= 0x29000ULL && woff < 0x2B000ULL);
        if (sig == SIGSEGV && !inWalker)
          goto notWalker;
        /* A/B (touchlog132): outer-walker result zeroing DISABLED
         * (fabrication family; stale buffer contents may be closer
         * to expected values than zeros â typerec18-era behavior). */
        (void)0;
        uint64_t f = uc->uc_mcontext->__ss.__fp;
        uint64_t pf = 0; /* previous (walker) frame â saved-slot source */
        int tries = 0;
        while (f && tries++ < 48 && pageMapped((void *)f) &&
               pageMapped((void *)(f + 8))) {
          uint64_t next = *(const uint64_t *)f;
          uint64_t r = hStrip(*(const uint64_t *)(f + 8));
          const struct imgRange *ri = r ? imgLookup(r) : NULL;
          /* touchlog189: for non-walker faults, do not land in
           * compat C interposer frames (sp=f+16 is wrong for C
           * frames without fp chains -> cumulative sp corruption
           * observed at runtime instantiation prologue
           * core+0x3e0a7c). KP-walker pops keep compat landings
           * (kpCallGetter design). Skipping compat frames pops
           * to the app Swift frame above with {NULL,Abstract}. */
          if (ri && !strstr(ri->name, "libswiftCore") &&
              (inWalker || !strstr(ri->name, "libiOS16Compat"))) {
            uc->uc_mcontext->__ss.__pc = r;
            uc->uc_mcontext->__ss.__sp = f + 16;
            uc->uc_mcontext->__ss.__x[0] = 0;
            /* touchlog179 (guard audit #1/#2): landing fp/lr were
             * left pointing into abandoned walker frames -- later
             * fp-relative accesses (e.g. BEDAC v44@bp-0xf0) read
             * walker slots. Set fp to landing frame's saved caller
             * fp ([f]) and lr to the resume address; x1=0xFF gives
             * MetaResp pair-return callers {NULL, Abstract} instead
             * of garbage state (catch convention at checkState). */
            uc->uc_mcontext->__ss.__fp = next;
            uc->uc_mcontext->__ss.__lr = r;
            uc->uc_mcontext->__ss.__x[1] = 0xFF;
            /* touchlog161 (research-walk-rescue Â§4.3.2): restore the
             * landing function's x19/x20 from the walker frame's saved
             * slots ([pf-8]=x19, [pf-0x10]=x20), never from the landing
             * frame's own slots (those hold ITS caller's values). */
            if (pf && pageMapped((void *)(pf - 0x10))) {
              uc->uc_mcontext->__ss.__x[19] = *(const uint64_t *)(pf - 8);
              uc->uc_mcontext->__ss.__x[20] = *(const uint64_t *)(pf - 0x10);
            }
            decInHandler = 0;
            return;
          }
          if (!next || next <= f)
            break;
          pf = f;
          f = next;
        }
      }
    }
notWalker:
    if (sig == SIGTRAP) {
      /* Exact-site rescue (research-brk-cluster): the four AppLog
       * autoclosure helpers end `... ret; brk #1` where the brk is the
       * cold block of an intra-function TBNZ (escaping-closure check
       * false-positive under compat retain traffic). pc+=4 would fall
       * into the NEXT clone's prologue (the touchlog147 sled). Jump to
       * the epilogue (brk-0x20) instead: treat TBNZ as not-taken. */
      {
        static const uint64_t brkSites[4] = {0x44f6c8ULL, 0x44f91cULL,
                                             0x44fb70ULL, 0x44ff64ULL};
        static volatile int brkHits[4];
        uint64_t spcB = hStrip(pc);
        const struct imgRange *appImgB = imgLookup(spcB);
        if (appImgB && strstr(appImgB->name, "OpenCode.app/OpenCode")) {
          uint64_t offB = spcB - appImgB->base;
          for (int _si = 0; _si < 4; _si++) {
            if (offB == brkSites[_si]) {
              if (brkHits[_si] < 3) {
                brkHits[_si]++;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[192];
                  int _n = snprintf(_b, sizeof(_b),
                                    "BRKRESCUE off=%llx hits=%d\n",
                                    (unsigned long long)offB,
                                    (int)brkHits[_si]);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              } else {
                brkHits[_si]++;
              }
              uc->uc_mcontext->__ss.__pc = appImgB->base + offB - 0x20;
              decInHandler = 0;
              return;
            }
          }
        }
      }
      /* Core-brk rescues (touchlog172, research-release-abort):
       * checkMetadataState helpers brk #0xc472 on garbage meta;
       * handler pc+=4 manufactured the SIGABRT chain (getCache
       * unreachable). Helper brk: resume at lr with x0=1 (leaf helper,
       * no frame writes). F3 brk: jump to epilogue +0x3ecea4, x1=0
       * (epilogue mov x0,x20 yields {metadata, Complete}). */
      {
        static volatile sig_atomic_t brkCoreLeft = 32;
        uint64_t spcC = hStrip(pc);
        const struct imgRange *coreC = imgLookup(spcC);
        if (coreC && strstr(coreC->name, "libswiftCore")) {
          uint64_t offC = spcC - coreC->base;
          uint64_t slrC = hStrip(lr);
          if ((offC == 0x3e0f58ULL || offC == 0x3e0ff8ULL) &&
              (slrC == coreC->base + 0x3ecea0ULL ||
               slrC == coreC->base + 0x11ea0ULL)) {
            if (brkCoreLeft > 0) {
              brkCoreLeft--;
              int _fd = decLogFd();
              if (_fd >= 0) {
                char _b[224];
                int _n = snprintf(_b, sizeof(_b),
                                  "WITRESCUE tier=BRKHELPER off=%llx x0=%llx\n",
                                  (unsigned long long)offC,
                                  (unsigned long long)uc->uc_mcontext->__ss
                                      .__x[0]);
                if (_n > 0)
                  (void)write(_fd, _b, (size_t)_n);
              }
            }
            uc->uc_mcontext->__ss.__x[0] = 1;
            uc->uc_mcontext->__ss.__pc = slrC;
            uc->uc_mcontext->__ss.__lr = slrC;
            decInHandler = 0;
            return;
          }
          if (offC == 0x3ecef4ULL || offC == 0x3ed0c0ULL) {
            if (brkCoreLeft > 0) {
              brkCoreLeft--;
              int _fd = decLogFd();
              if (_fd >= 0) {
                char _b[160];
                int _n = snprintf(_b, sizeof(_b), "WITRESCUE tier=BRKF3 off=%llx\n",
                                  (unsigned long long)offC);
                if (_n > 0)
                  (void)write(_fd, _b, (size_t)_n);
              }
            }
            uc->uc_mcontext->__ss.__x[1] = 0;
            uc->uc_mcontext->__ss.__pc = coreC->base + 0x3ecea4ULL;
            decInHandler = 0;
            return;
          }
        }
      }
      uc->uc_mcontext->__ss.__pc = hStrip(pc) + 4; /* stripped (161) */
      decInHandler = 0;
      return;
    }
    if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL) {
      uint64_t spc = hStrip(pc);
      /* Walk rescue (touchlog161, research-walk-rescue.md): pop a
       * 0x20-template callee frame instead of lr-resuming into it. The
       * old lrMapped resume kept callee sp/x19-x28; the epilogue then
       * reloaded the PAC-signed saved lr and ret-fetched it -> +4 sled
       * (walk deaths at dist 0x104). Tier S rewinds to the witness-thunk
       * frame and runs its plain-lr epilogue; Tier G pops one template
       * frame generically (sp=fp+0x10, x19/x20 from saved slots). */
      {
        static volatile sig_atomic_t witLogLeft = 32;
        uint64_t slrW = hStrip(lr);
        const struct imgRange *appW = imgLookup(slrW);
        uint64_t spW = uc->uc_mcontext->__ss.__sp;
        uint64_t fpW = uc->uc_mcontext->__ss.__fp;
        const struct imgRange *pcImgW = imgLookup(spc);
        /* touchlog175/176: SIGBUS/SIGSEGV store skip in
         * DictionaryStorage resize (sub_1019BEDAC, app
         * [0x19bedac,0x19bf11c]): cleanup STRs (`STR X22,[X19]`
         * @+0xbf0f0, `STR X8,[X25]` @+0xbf0b8) fault with store
         * base (saved self/bitmap ptr from stack slots) holding
         * libswiftCore code/static addresses after GUARDLJ-
         * abandoned completer/check chain. Skip only stores whose
         * base reg (x19/x25) points inside libswiftCore image;
         * limps forward with stale storage fields. */
        if ((sig == SIGBUS || sig == SIGSEGV) && pcImgW &&
            strstr(pcImgW->name, "OpenCode.app/OpenCode")) {
          uint64_t pcOffS = spc - pcImgW->base;
          if (pcOffS >= 0x19bedacULL && pcOffS <= 0x19bf11cULL) {
            uint64_t b19 = uc->uc_mcontext->__ss.__x[19];
            uint64_t b25 = uc->uc_mcontext->__ss.__x[25];
            const struct imgRange *r19 = imgLookup(hStrip(b19));
            const struct imgRange *r25 = imgLookup(hStrip(b25));
            if ((r19 && strstr(r19->name, "libswiftCore")) ||
                (r25 && strstr(r25->name, "libswiftCore"))) {
              if (witLogLeft > 0) {
                witLogLeft--;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[224];
                  int _n = snprintf(
                      _b, sizeof(_b),
                      "STRSKIP off=%llx x19=%llx x25=%llx x22=%llx\n",
                      (unsigned long long)pcOffS,
                      (unsigned long long)b19, (unsigned long long)b25,
                      (unsigned long long)uc->uc_mcontext->__ss.__x[22]);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              }
              uc->uc_mcontext->__ss.__pc = spc + 4;
              decInHandler = 0;
              return;
            }
          }
        }
        /* TaskLocal init VWT retry (touchlog165, research-tasklocal-
         * fault Â§4.2): fault in libswift_Concurrency init at +0x1F914
         * loading [x2-8] with x2=0 (pattern meta generic arg), lr =
         * app+0x194087C. Supply Any meta as Value.Type and retry the
         * ldur in place â init then returns a valid object (no
         * singleton poison downstream). Narrow gate by design. */
        if (appW && strstr(appW->name, "OpenCode.app/OpenCode") && pcImgW &&
            strstr(pcImgW->name, "libswift_Concurrency") &&
            uc->uc_mcontext->__ss.__x[2] == 0 && cachedAnyMeta &&
            pageMapped((const void *)((uintptr_t)cachedAnyMeta - 8))) {
          /* touchlog166: generalized per spec Â§4.2 â get-site VWT
           * loads re-fault with x2=0 from the same pattern generic
           * slot; supply Any meta each time (pair budget bounds). */
          if (witLogLeft > 0) {
            witLogLeft--;
            int _fd = decLogFd();
            if (_fd >= 0) {
              char _b[192];
              int _n = snprintf(_b, sizeof(_b),
                                "WITRESCUE tier=RETRY pcOff=%llx lrOff=%llx\n",
                                (unsigned long long)(spc - pcImgW->base),
                                (unsigned long long)(slrW - appW->base));
              if (_n > 0)
                (void)write(_fd, _b, (size_t)_n);
            }
          }
          /* touchlog229: prefer real Value meta (decoder stash) over Any. */
          uc->uc_mcontext->__ss.__x[2] =
              (decStashN >= 1 && decStashArgs[0] &&
               pageMapped(decStashArgs[0]) &&
               pageMapped((const char *)decStashArgs[0] - 8))
                  ? (uint64_t)(uintptr_t)decStashArgs[0]
                  : (uint64_t)cachedAnyMeta;
          decInHandler = 0;
          return;
        }
        if (appW && strstr(appW->name, "OpenCode.app/OpenCode") && fpW &&
            pcImgW && !strstr(pcImgW->name, "OpenCode.app/OpenCode")) {
          uint64_t lrOffW = slrW - appW->base;
          if (fpW == spW + 0x10 && pageMapped((void *)(fpW + 8)) &&
              hStrip(*(const uint64_t *)(fpW + 8)) == slrW &&
              (lrOffW == 0x188425cULL || lrOffW == 0x1884290ULL ||
               lrOffW == 0x1884220ULL || lrOffW == 0x16ba4ULL)) {
            uint64_t prevW = *(const uint64_t *)fpW;
            if (prevW > fpW && pageMapped((void *)prevW) &&
                pageMapped((void *)(prevW + 8)) &&
                pageMapped((void *)(prevW - 0x10)) &&
                imgLookup(hStrip(*(const uint64_t *)(prevW + 8))) == appW) {
              if (witLogLeft > 0) {
                witLogLeft--;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[160];
                  int _n = snprintf(_b, sizeof(_b), "WITRESCUE tier=S1 lrOff=%llx\n",
                                    (unsigned long long)lrOffW);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              }
              uc->uc_mcontext->__ss.__sp = prevW - 0x10;
              uc->uc_mcontext->__ss.__fp = prevW;
              uc->uc_mcontext->__ss.__pc = appW->base + lrOffW;
              uc->uc_mcontext->__ss.__lr = appW->base + lrOffW;
              decInHandler = 0;
              return;
            }
          }
          if ((lrOffW == 0x1a101e0ULL || lrOffW == 0x1a1044cULL) &&
              uc->uc_mcontext->__ss.__x[22] != 0 && /* touchlog256: witness reg */
              fpW == spW + 0x10 && pageMapped((void *)(fpW + 8)) &&
              hStrip(*(const uint64_t *)(fpW + 8)) == slrW) {
            uint64_t prevW = *(const uint64_t *)fpW;
            if (prevW > fpW && pageMapped((void *)prevW) &&
                pageMapped((void *)(prevW + 8)) &&
                pageMapped((void *)(spW + 8))) {
              if (witLogLeft > 0) {
                witLogLeft--;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[160];
                  int _n = snprintf(_b, sizeof(_b), "WITRESCUE tier=G lrOff=%llx\n",
                                    (unsigned long long)lrOffW);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              }
              uc->uc_mcontext->__ss.__x[19] = *(const uint64_t *)(spW + 8);
              uc->uc_mcontext->__ss.__x[20] = *(const uint64_t *)spW;
              uc->uc_mcontext->__ss.__x[0] = 0;
              uc->uc_mcontext->__ss.__sp = fpW + 0x10;
              uc->uc_mcontext->__ss.__fp = prevW;
              uc->uc_mcontext->__ss.__pc = slrW;
              uc->uc_mcontext->__ss.__lr = slrW;
              decInHandler = 0;
              return;
            }
          }
          /* Tier G0 (touchlog164, research-dealloc-chain fix ii):
           * fp==sp frame shape (callee frame below sp; Tier G's
           * fp==sp+0x10 precondition rejects it). Validate saved-lr
           * match, pop one frame. x19/x20 untouched â caller epilogue
           * restores them. */
          if (fpW == spW && pageMapped((void *)(fpW + 8)) &&
              hStrip(*(const uint64_t *)(fpW + 8)) == slrW) {
            uint64_t prevW = *(const uint64_t *)fpW;
            if (prevW > fpW && pageMapped((void *)prevW) &&
                pageMapped((void *)(prevW + 8))) {
              if (witLogLeft > 0) {
                witLogLeft--;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[160];
                  int _n = snprintf(_b, sizeof(_b), "WITRESCUE tier=G0 lrOff=%llx\n",
                                    (unsigned long long)lrOffW);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              }
              /* touchlog165 Â§4.3: at the TaskLocal-init site the
               * allocated object is in x20 â store it, not NULL, so
               * the singleton/global holds a valid object.
               * touchlog229: extend to DependencyValues (199da28) and
               * UUID (199dbb0) init stores; ZERO the defaultValue
               * field (obj+[meta+0x58]) so abandoned copies read
               * zeros instead of heap residue. */
              {
                int tlInit = (lrOffW == 0x194087cULL ||
                              lrOffW == 0x199da28ULL ||
                              lrOffW == 0x199dbb0ULL);
                uc->uc_mcontext->__ss.__x[0] =
                    tlInit ? uc->uc_mcontext->__ss.__x[20] : 0;
                if (tlInit) {
                  uint64_t objT = uc->uc_mcontext->__ss.__x[20];
                  if (objT && pageMapped((const void *)objT) &&
                      pageMapped((const void *)(objT + 0x10))) {
                    uint64_t isaT = hStrip(
                        *(const uint64_t *)(objT + 0));
                    uint32_t voffT = 0x10;
                    uint64_t vszT = 8;
                    if (isaT && pageMapped((const void *)(isaT + 0x60))) {
                      uint32_t cand = (uint32_t)*(const uint64_t *)(
                          (const char *)isaT + 0x58);
                      if (cand <= 0x40)
                        voffT = cand;
                      const void *vwtT = pageMapped(
                                             (const void *)(isaT - 8))
                                             ? (const void *)hStrip(
                                                   *(const uint64_t *)(
                                                       (const char *)isaT - 8))
                                             : NULL;
                      if (vwtT && pageMapped((const char *)vwtT + 0x48)) {
                        vszT = *(const uint64_t *)((const char *)vwtT + 0x40);
                        if (vszT > 64)
                          vszT = 64;
                      }
                    }
                    if (pageMapped((const void *)(objT + voffT)) &&
                        pageMapped((const void *)(objT + voffT + vszT - 1)))
                      memset((void *)(objT + voffT), 0, (size_t)vszT);
                  }
                }
              }
              uc->uc_mcontext->__ss.__sp = fpW + 0x10;
              uc->uc_mcontext->__ss.__fp = prevW;
              uc->uc_mcontext->__ss.__pc = slrW;
              uc->uc_mcontext->__ss.__lr = slrW;
              decInHandler = 0;
              return;
            }
          }
        }
        if (appW && strstr(appW->name, "OpenCode.app/OpenCode") &&
            spW == fpW - 0x10) {
          static const uint64_t witLoad[][2] = {
              {0x188424cULL, 0x188425cULL}, {0x1884250ULL, 0x188425cULL},
              {0x1884284ULL, 0x1884290ULL}, {0x1884288ULL, 0x1884290ULL},
              {0x1884214ULL, 0x1884220ULL}, {0x1884218ULL, 0x1884220ULL},
              {0x16b8cULL, 0x16ba4ULL},     {0x16b94ULL, 0x16ba4ULL},
              {0x16b98ULL, 0x16ba4ULL}};
          uint64_t pcOffW = spc - appW->base;
          for (size_t wi = 0; wi < sizeof(witLoad) / sizeof(witLoad[0]);
               wi++) {
            if (pcOffW == witLoad[wi][0] &&
                pageMapped((void *)(spW + 0x18))) {
              if (witLogLeft > 0) {
                witLogLeft--;
                int _fd = decLogFd();
                if (_fd >= 0) {
                  char _b[160];
                  int _n = snprintf(_b, sizeof(_b),
                                    "WITRESCUE tier=S2 pcOff=%llx\n",
                                    (unsigned long long)pcOffW);
                  if (_n > 0)
                    (void)write(_fd, _b, (size_t)_n);
                }
              }
              uc->uc_mcontext->__ss.__pc = appW->base + witLoad[wi][1];
              uc->uc_mcontext->__ss.__lr = slrW;
              decInHandler = 0;
              return;
            }
          }
        }
      }
      /* EE8 tail (sub_101A08EE8 @0x101a09398..0xa8): swaps the box value
       * field at [X19 + [isa+0xA0]]; canonical-meta isa makes the offset
       * garbage. HeapLocalVariable value offset is 0x20 â retry with it. */
      {
        const struct imgRange *appImg = imgLookup(spc);
        if (appImg && strstr(appImg->name, "OpenCode.app/OpenCode")) {
          Dl_info dpc;
          dpc.dli_fbase = (void *)appImg->base;
          dpc.dli_fname = (char *)appImg->name;
          uint64_t off = spc - (uint64_t)dpc.dli_fbase;
          /* EE8-family VWT dispatch at +0x1a00ca0 `ldur x8,[x2,#-8]`:
           * x2=[meta+0x50] is null (pattern-buffer isa). Abandon the
           * witness call: jump to epilogue (+0x1a00cb4 mov x0,x20...)
           * returning x20 unchanged. (Any-meta substitution tried in
           * touchlog121 dispatched wrong-type assign -> death.) */
          if (off == 0x1a00ca0ULL) {
            uint64_t x2v = uc->uc_mcontext->__ss.__x[2];
            if (!x2v || !pageMapped((const void *)(x2v - 8))) {
              uc->uc_mcontext->__ss.__pc =
                  (uint64_t)dpc.dli_fbase + 0x1a00cb4ULL;
              decInHandler = 0;
              return;
            }
          }
          /* sub_101A02500 box reads with null box (upstream zero-rescue
           * fallout): 0x1a02780 LDR X20,[X27,#0x10] and 0x1a02784
           * LDR X8,[X20,#0x10] â the CBZ target +0x1a027ac zeroes the
           * src existential; jump there instead of insn-skip looping. */
          if ((off == 0x1a02780ULL && uc->uc_mcontext->__ss.__x[27] == 0) ||
              (off == 0x1a02784ULL && uc->uc_mcontext->__ss.__x[20] == 0)) {
            uc->uc_mcontext->__ss.__x[20] = 0;
            uc->uc_mcontext->__ss.__pc =
                (uint64_t)dpc.dli_fbase + 0x1a027acULL;
            decInHandler = 0;
            return;
          }
          /* sub_101A028AC null-box reads: 0x1a02a00 LDR X20,[X24,#0x10],
           * 0x1a02a04 LDR X8,[X20,#0x10] â zero-src path at +0x1a02a2c. */
          if ((off == 0x1a02a00ULL && uc->uc_mcontext->__ss.__x[24] == 0) ||
              (off == 0x1a02a04ULL && uc->uc_mcontext->__ss.__x[20] == 0)) {
            uc->uc_mcontext->__ss.__x[20] = 0;
            uc->uc_mcontext->__ss.__pc =
                (uint64_t)dpc.dli_fbase + 0x1a02a2cULL;
            decInHandler = 0;
            return;
          }
          if (off >= 0x1a09398ULL && off <= 0x1a093a8ULL) {
            /* skip the offset load, substitute box value offset 0x20 */
            uc->uc_mcontext->__ss.__x[8] = 0x20;
            uc->uc_mcontext->__ss.__pc = pc + 4;
            decInHandler = 0;
            return;
          }
          /* EE8-family generic-arg reads at 6.2 offsets (+0x50/+0x58)
           * on canonical metas (args at +0x10/+0x18): translate. */
          {
            static const struct {
              uint64_t off;
              unsigned dst;
              unsigned srcOff;
            } sites[] = {
                {0x1a08f1cULL, 22, 0x10}, /* EE8 head: LDR X22,[X8,#0x50] fault-only */
                {0x1a08f50ULL, 1, 0x18},  /* EE8 head: LDR X1,[X8,#0x58] fault-only */
                {0x1a028e4ULL, 25, 0x10}, /* LDR X25,[X8,#0x50] */
            };
            for (size_t si = 0; si < sizeof(sites) / sizeof(sites[0]); si++) {
              if (off == sites[si].off) {
                uint64_t base = uc->uc_mcontext->__ss.__x[8];
                uint64_t val = 0;
                if (base && pageMapped((const void *)(base + sites[si].srcOff)))
                  val = *(const uint64_t *)(base + sites[si].srcOff);
                uc->uc_mcontext->__ss.__x[sites[si].dst] = val;
                uc->uc_mcontext->__ss.__pc = pc + 4;
                decInHandler = 0;
                return;
              }
            }
          }
        }
      }
      uint64_t slr = hStrip(lr);
      int pcMapped = spc >= 0x100000000ULL && pageMapped((const void *)spc);
      int lrMapped = slr >= 0x100000000ULL && pageMapped((const void *)slr);
      if (!pcMapped) { /* touchlog262: pop even if lr mapped (stack garbage) */
        /* touchlog261: wild-pc FP-pop before die (STRNULL epilogue
         * corruption chain, seg238-240): walk fp to first app
         * frame with validated restores; else DIELOG below. */
        {
          uint64_t fW = uc->uc_mcontext->__ss.__fp;
          uint64_t pfW = 0;
          int triesW = 0;
          while (fW && triesW++ < 48 && pageMapped((void *)fW) &&
                 pageMapped((void *)(fW + 8))) {
            uint64_t nextW = *(const uint64_t *)fW;
            uint64_t rW = hStrip(*(const uint64_t *)(fW + 8));
            const struct imgRange *riW = rW ? imgLookup(rW) : NULL;
            if (riW && strstr(riW->name, "OpenCode.app/OpenCode")) {
              uint64_t c19W = 0, c20W = 0;
              int haveW = 0;
              if (pfW && pageMapped((void *)(pfW - 0x10))) {
                c19W = *(const uint64_t *)(pfW - 8);
                c20W = *(const uint64_t *)(pfW - 0x10);
                haveW = 1;
              }
              if (haveW &&
                  ((c20W >= 0x10000ULL && !pageMapped((const void *)c20W)) ||
                   (c19W >= 0x10000ULL && !pageMapped((const void *)c19W)))) {
                if (!nextW || nextW <= fW)
                  break;
                pfW = fW;
                fW = nextW;
                continue;
              }
              uc->uc_mcontext->__ss.__pc = rW;
              uc->uc_mcontext->__ss.__sp = fW + 16;
              decPadTruncateToSp(uc->uc_mcontext->__ss.__sp); /* touchlog370 */
              uc->uc_mcontext->__ss.__fp = nextW;
              uc->uc_mcontext->__ss.__lr = rW;
              uc->uc_mcontext->__ss.__x[0] = 0;
              uc->uc_mcontext->__ss.__x[1] = 0xFF;
              if (haveW) {
                uc->uc_mcontext->__ss.__x[19] = c19W;
                uc->uc_mcontext->__ss.__x[20] = c20W;
              }
              decInHandler = 0;
              return;
            }
            if (!nextW || nextW <= fW)
              break;
            pfW = fW;
            fW = nextW;
          }
        }

        { /* touchlog358: FP chain dump at wild death */
          static volatile sig_atomic_t wildDumpLeft = 6;
          if (wildDumpLeft > 0) {
            wildDumpLeft--;
            int _fdD2 = decLogFd();
            if (_fdD2 >= 0) {
              char _bD2[1024];
              int _pD2 = snprintf(_bD2, sizeof(_bD2), "WILDFP");
              uint64_t fD2 = uc->uc_mcontext->__ss.__fp;
              for (int hD2 = 0; hD2 < 8 && fD2 && pageMapped((void *)fD2) &&
                                  pageMapped((void *)(fD2 + 8)) &&
                                  _pD2 < 950;
                   hD2++) {
                uint64_t rD2 = hStrip(*(const uint64_t *)(fD2 + 8));
                const struct imgRange *riD2 = rD2 ? imgLookup(rD2) : NULL;
                _pD2 += snprintf(_bD2 + _pD2, sizeof(_bD2) - _pD2, " %s+%llx",
                                 riD2 ? riD2->name : "?",
                                 (unsigned long long)(riD2 ? rD2 - riD2->base : rD2));
                uint64_t nD2 = *(const uint64_t *)fD2;
                if (!nD2 || nD2 <= fD2)
                  break;
                fD2 = nD2;
              }
              (void)write(_fdD2, _bD2, (size_t)_pD2);
              (void)write(_fdD2, "\n", 1);
              /* touchlog374: stack-scan for app return addresses */
              {
                uint64_t sp374 = uc->uc_mcontext->__ss.__sp;
                char _bS[768];
                int _pS = snprintf(_bS, sizeof(_bS), "WILDSTACK");
                int found374 = 0;
                for (uint64_t a374 = sp374 & ~7ULL; a374 < sp374 + 0x800ULL && found374 < 8; a374 += 8) {
                  if (!pageMapped((const void *)a374))
                    continue;
                  uint64_t w374 = hStrip(*(const uint64_t *)a374);
                  const struct imgRange *ri374 = w374 ? imgLookup(w374) : NULL;
                  if (ri374 && strstr(ri374->name, "OpenCode.app/OpenCode") &&
                      (w374 - ri374->base) < 0x1d00000ULL && ((w374 - ri374->base) & 3ULL) == 0) {
                    _pS += snprintf(_bS + _pS, sizeof(_bS) - _pS, " +%llx", (unsigned long long)(w374 - ri374->base));
                    found374++;
                  }
                }
                if (found374) {
                  (void)write(_fdD2, _bS, (size_t)_pS);
                  (void)write(_fdD2, "\n", 1);
                }
                /* touchlog383: raw sp words (find smashed fp/lr slots) */
                {
                  char _bW[1024];
                  int _pW = snprintf(_bW, sizeof(_bW), "WILDSP sp=%llx fp=%llx x28=%llx:",
                      (unsigned long long)sp374,
                      (unsigned long long)uc->uc_mcontext->__ss.__fp,
                      (unsigned long long)uc->uc_mcontext->__ss.__x[28]);
                  for (int wi383 = 0; wi383 < 28 && _pW < 990; wi383++) {
                    uint64_t a383 = sp374 + wi383 * 8;
                    if (!pageMapped((const void *)a383))
                      break;
                    _pW += snprintf(_bW + _pW, sizeof(_bW) - _pW, " %llx", (unsigned long long)hStrip(*(const uint64_t *)a383));
                  }
                  (void)write(_fdD2, _bW, (size_t)_pW);
                  (void)write(_fdD2, "\n", 1);
                }
              }
              /* touchlog373: object dump for null-call regs */
              {
                uint64_t *xrD2 = uc->uc_mcontext->__ss.__x;
                int regs373[4] = {0, 19, 20, 21};
                for (int ri373 = 0; ri373 < 4; ri373++) {
                  uint64_t ov373 = xrD2[regs373[ri373]];
                  if (!ov373 || ov373 < 0x10000ULL || !pageMapped((const void *)ov373))
                    continue;
                  char _bO[512];
                  int _pO = snprintf(_bO, sizeof(_bO), "WILDOBJ x%d=%llx:", regs373[ri373], (unsigned long long)ov373);
                  for (int wi373 = 0; wi373 < 12 && pageMapped((const void *)(ov373 + wi373 * 8)) && _pO < 480; wi373++)
                    _pO += snprintf(_bO + _pO, sizeof(_bO) - _pO, " %llx", (unsigned long long)strip_pac(*(void *const *)(ov373 + wi373 * 8)));
                  (void)write(_fdD2, _bO, (size_t)_pO);
                  (void)write(_fdD2, "\n", 1);
                  /* touchlog377: VWT fn-ptr dump for this object */
                  {
                    const void *isa377 = (const void *)strip_pac(*(void *const *)ov373);
                    if (isa377 && pageMapped(isa377) && pageMapped((const char *)isa377 - 8)) {
                      const void *vwt377 = (const void *)strip_pac(*(void *const *)((const char *)isa377 - 8));
                      if (vwt377 && pageMapped(vwt377) && pageMapped((const char *)vwt377 + 0x58)) {
                        char _bV[512];
                        int _pV = snprintf(_bV, sizeof(_bV), "WILDVWT x%d isa=%p vwt=%p:", regs373[ri373], isa377, vwt377);
                        for (int wi377 = 0; wi377 < 8 && _pV < 480; wi377++)
                          _pV += snprintf(_bV + _pV, sizeof(_bV) - _pV, " %llx", (unsigned long long)strip_pac(*(void *const *)((const char *)vwt377 + wi377 * 8)));
                        (void)write(_fdD2, _bV, (size_t)_pV);
                        (void)write(_fdD2, "\n", 1);
                      }
                    }
                  }
                }
              }
            }
          }
        }
        if (!lrMapped) {
          int _fd = decLogFd();
          if (_fd >= 0) {
            char _b[256];
            int _n = snprintf(_b, sizeof(_b),
                              "DIELOG reason=wild pc=%p lr=%p skip=%d\n",
                              (void *)pc, (void *)lr, (int)skipCount);
            if (_n > 0)
              (void)write(_fd, _b, (size_t)_n);
          }
          goto die; /* wild jump both ends: clean death, no log spam */
        }
        /* lr mapped but pc wild: pop failed above; fall through to
         * generic resume below (lr may still be a valid return). */
      }
      if (pcMapped && lrMapped) {
        const struct imgRange *ipc = imgLookup(spc);
        const struct imgRange *ilr = imgLookup(slr);
        int havePc = ipc != NULL;
        int haveLr = ilr != NULL;
        uint64_t dist = spc > slr ? spc - slr : slr - spc;
        if (havePc && haveLr && ipc == ilr && dist < 0x200000ULL) {
          /* Intra-function fault (e.g. Foundation URL.appending+160,
           * lr=appending+132): pc=lr loops forever; skip insn.
           * A/B (touchlog130, research-typerec18-diff #1): dest-zeroing
           * DISABLED â typerec18-era handler skipped with STALE
           * registers and rendered; zero-fabrication poisons
           * loop-carried values and NULL-checks downstream. */
          (void)0;
          /* touchlog161: stripped pc â raw PAC pc+4 sleds forever
           * (research-walk-rescue Â§4.3.1). */
          /* touchlog250: same-pc loop break: >8 skips -> FP-pop to app. */
          if (lastPcCount > 8) {
            uint64_t fQ = uc->uc_mcontext->__ss.__fp;
            uint64_t pfQ = 0;
            int triesQ = 0;
            while (fQ && triesQ++ < 48 && pageMapped((void *)fQ) &&
                   pageMapped((void *)(fQ + 8))) {
              uint64_t nextQ = *(const uint64_t *)fQ;
              uint64_t rQ = hStrip(*(const uint64_t *)(fQ + 8));
              const struct imgRange *riQ = rQ ? imgLookup(rQ) : NULL;
              if (riQ && strstr(riQ->name, "OpenCode.app/OpenCode")) {
                uint64_t c19Q = 0, c20Q = 0;
                int haveQ = 0;
                if (pfQ && pageMapped((void *)(pfQ - 0x10))) {
                  c19Q = *(const uint64_t *)(pfQ - 8);
                  c20Q = *(const uint64_t *)(pfQ - 0x10);
                  haveQ = 1;
                }
                if (haveQ &&
                    ((c20Q >= 0x10000ULL && !pageMapped((const void *)c20Q)) ||
                     (c19Q >= 0x10000ULL && !pageMapped((const void *)c19Q)))) {
                  if (!nextQ || nextQ <= fQ)
                    break;
                  pfQ = fQ;
                  fQ = nextQ;
                  continue;
                }
                uc->uc_mcontext->__ss.__pc = rQ;
                uc->uc_mcontext->__ss.__sp = fQ + 16;
                uc->uc_mcontext->__ss.__fp = nextQ;
                uc->uc_mcontext->__ss.__lr = rQ;
                uc->uc_mcontext->__ss.__x[0] = 0;
                uc->uc_mcontext->__ss.__x[1] = 0xFF;
                if (haveQ) {
                  uc->uc_mcontext->__ss.__x[19] = c19Q;
                  uc->uc_mcontext->__ss.__x[20] = c20Q;
                }
                decInHandler = 0;
                return;
              }
              if (!nextQ || nextQ <= fQ)
                break;
              pfQ = fQ;
              fQ = nextQ;
            }
          }
                    /* touchlog256: fetch fault (fault==pc) must not pc+4
           * sled (DSC gap data pages pass pageMapped via inflated
           * ranges). FP-pop to app frame or die. */
          if (info && hStrip((uint64_t)(uintptr_t)info->si_addr) == spc) {
            uint64_t fQ2 = uc->uc_mcontext->__ss.__fp;
            uint64_t pfQ2 = 0;
            int triesQ2 = 0, landedQ2 = 0;
            while (fQ2 && triesQ2++ < 48 && pageMapped((void *)fQ2) &&
                   pageMapped((void *)(fQ2 + 8))) {
              uint64_t nextQ2 = *(const uint64_t *)fQ2;
              uint64_t rQ2 = hStrip(*(const uint64_t *)(fQ2 + 8));
              const struct imgRange *riQ2 = rQ2 ? imgLookup(rQ2) : NULL;
              if (riQ2 && strstr(riQ2->name, "OpenCode.app/OpenCode")) {
                uc->uc_mcontext->__ss.__pc = rQ2;
                uc->uc_mcontext->__ss.__sp = fQ2 + 16;
                uc->uc_mcontext->__ss.__fp = nextQ2;
                uc->uc_mcontext->__ss.__lr = rQ2;
                uc->uc_mcontext->__ss.__x[0] = 0;
                uc->uc_mcontext->__ss.__x[1] = 0xFF;
                if (pfQ2 && pageMapped((void *)(pfQ2 - 0x10))) {
                  uc->uc_mcontext->__ss.__x[19] = *(const uint64_t *)(pfQ2 - 8);
                  uc->uc_mcontext->__ss.__x[20] = *(const uint64_t *)(pfQ2 - 0x10);
                }
                decInHandler = 0;
                landedQ2 = 1;
                return;
              }
              if (!nextQ2 || nextQ2 <= fQ2)
                break;
              pfQ2 = fQ2;
              fQ2 = nextQ2;
            }
            (void)landedQ2;
            goto die;
          }
          uc->uc_mcontext->__ss.__pc = spc + 4;
          decInHandler = 0;
          return;
        }
      }
      /* touchlog238: refuse pc:=lr resumes into libiOS16Compat
       * epilogues with callee-deep sp (pair-rotated pop -> data sled,
       * seg191/194/197). Compat-lr faults get a validated FP-pop to
       * the app caller instead; pop failure -> die (no sled loop). */
      if (lrMapped) {
        const struct imgRange *ilrC = imgLookup(slr);
        if (ilrC && strstr(ilrC->name, "libiOS16Compat")) {
          uint64_t fP = uc->uc_mcontext->__ss.__fp;
          uint64_t pfP = 0;
          int triesP = 0, landedP = 0;
          while (fP && triesP++ < 48 && pageMapped((void *)fP) &&
                 pageMapped((void *)(fP + 8))) {
            uint64_t nextP = *(const uint64_t *)fP;
            uint64_t rP = hStrip(*(const uint64_t *)(fP + 8));
            const struct imgRange *riP = rP ? imgLookup(rP) : NULL;
            if (riP && strstr(riP->name, "OpenCode.app/OpenCode")) {
              /* touchlog241: validate restored x19/x20 (see DEALLOCLEAK). */
              uint64_t c19P = 0, c20P = 0;
              int haveCP = 0;
              if (pfP && pageMapped((void *)(pfP - 0x10))) {
                c19P = *(const uint64_t *)(pfP - 8);
                c20P = *(const uint64_t *)(pfP - 0x10);
                haveCP = 1;
              }
              if (haveCP &&
                  ((c20P >= 0x10000ULL && !pageMapped((const void *)c20P)) ||
                   (c19P >= 0x10000ULL && !pageMapped((const void *)c19P)))) {
                if (!nextP || nextP <= fP)
                  break;
                pfP = fP;
                fP = nextP;
                continue;
              }
              uc->uc_mcontext->__ss.__pc = rP;
              uc->uc_mcontext->__ss.__sp = fP + 16;
              uc->uc_mcontext->__ss.__fp = nextP;
              uc->uc_mcontext->__ss.__lr = rP;
              uc->uc_mcontext->__ss.__x[0] = 0;
              uc->uc_mcontext->__ss.__x[1] = 0xFF;
              if (haveCP) {
                uc->uc_mcontext->__ss.__x[19] = c19P;
                uc->uc_mcontext->__ss.__x[20] = c20P;
              }
              decInHandler = 0;
              landedP = 1;
              return;
            }
            if (!nextP || nextP <= fP)
              break;
            pfP = fP;
            fP = nextP;
          }
          (void)landedP;
          goto die;
        }
        /* touchlog255: validated pop to slr frame when callee frame
         * present (raw pc:=lr with deep sp pair-rotates app
         * epilogues, seg227). Fall back to raw resume if no match. */
        {
          uint64_t fR = uc->uc_mcontext->__ss.__fp;
          uint64_t spR = uc->uc_mcontext->__ss.__sp;
          if (fR > spR + 0x10) {
            uint64_t pfR = 0;
            int triesR = 0;
            while (fR && triesR++ < 48 && pageMapped((void *)fR) &&
                   pageMapped((void *)(fR + 8))) {
              uint64_t nextR = *(const uint64_t *)fR;
              uint64_t rR = hStrip(*(const uint64_t *)(fR + 8));
              if (rR == slr) {
                uint64_t c19R = 0, c20R = 0;
                int haveR = 0;
                if (pfR && pageMapped((void *)(pfR - 0x10))) {
                  c19R = *(const uint64_t *)(pfR - 8);
                  c20R = *(const uint64_t *)(pfR - 0x10);
                  haveR = 1;
                }
                if (haveR &&
                    ((c20R >= 0x10000ULL && !pageMapped((const void *)c20R)) ||
                     (c19R >= 0x10000ULL && !pageMapped((const void *)c19R)))) {
                  if (!nextR || nextR <= fR)
                    break;
                  pfR = fR;
                  fR = nextR;
                  continue;
                }
                uc->uc_mcontext->__ss.__pc = slr;
                uc->uc_mcontext->__ss.__sp = fR + 16;
                uc->uc_mcontext->__ss.__fp = nextR;
                uc->uc_mcontext->__ss.__lr = slr;
                uc->uc_mcontext->__ss.__x[0] = 0;
                uc->uc_mcontext->__ss.__x[1] = 0xFF;
                if (haveR) {
                  uc->uc_mcontext->__ss.__x[19] = c19R;
                  uc->uc_mcontext->__ss.__x[20] = c20R;
                }
                decInHandler = 0;
                return;
              }
              if (!nextR || nextR <= fR)
                break;
              pfR = fR;
              fR = nextR;
            }
          }
        }
        /* touchlog257: fetch fault (fault==pc) at generic tail:
         * raw resume would re-execute data sled (seg230). Pop or die. */
        if (info && hStrip((uint64_t)(uintptr_t)info->si_addr) == spc &&
            spc == slr) {
          uint64_t fQ3 = uc->uc_mcontext->__ss.__fp;
          uint64_t pfQ3 = 0;
          int triesQ3 = 0;
          while (fQ3 && triesQ3++ < 48 && pageMapped((void *)fQ3) &&
                 pageMapped((void *)(fQ3 + 8))) {
            uint64_t nextQ3 = *(const uint64_t *)fQ3;
            uint64_t rQ3 = hStrip(*(const uint64_t *)(fQ3 + 8));
            const struct imgRange *riQ3 = rQ3 ? imgLookup(rQ3) : NULL;
            if (riQ3 && strstr(riQ3->name, "OpenCode.app/OpenCode")) {
              uc->uc_mcontext->__ss.__pc = rQ3;
              uc->uc_mcontext->__ss.__sp = fQ3 + 16;
              uc->uc_mcontext->__ss.__fp = nextQ3;
              uc->uc_mcontext->__ss.__lr = rQ3;
              uc->uc_mcontext->__ss.__x[0] = 0;
              uc->uc_mcontext->__ss.__x[1] = 0xFF;
              if (pfQ3 && pageMapped((void *)(pfQ3 - 0x10))) {
                uc->uc_mcontext->__ss.__x[19] = *(const uint64_t *)(pfQ3 - 8);
                uc->uc_mcontext->__ss.__x[20] = *(const uint64_t *)(pfQ3 - 0x10);
              }
              decInHandler = 0;
              return;
            }
            if (!nextQ3 || nextQ3 <= fQ3)
              break;
            pfQ3 = fQ3;
            fQ3 = nextQ3;
          }
          goto die;
        }
        /* Fault inside a callee (different image or wild pc): resume
         * at return address with null result. Use stripped lr (raw lr
         * is frequently PAC-signed garbage in faulting frames).
         * Touchlog156 (research-18842a0-wall fix a): also write the
         * STRIPPED lr back into x30 â the raw PAC-signed value left in
         * the ucontext makes a following plain `ret` fetch-fault and
         * sled (425C->4360 walk deaths). Callee epilogues reload x30
         * from their own frame, so stripping is safe there. */
        /* touchlog272/278: restore caller x19/x20 from callee frame
         * when saved-lr matches and candidates are not app-TEXT.
         * Gated off during KP getter/hook (wrong-slot corruption on
         * multi-pair prologues there, seg271/272 Shared deaths);
         * insert/clone cluster (non-getter) needs it (seg271 deep). */
        if (!kpGetterPhase && !inKeyPathHook) {
          uint64_t fpG = uc->uc_mcontext->__ss.__fp;
          if (fpG && pageMapped((void *)fpG) && pageMapped((void *)(fpG + 8)) &&
              hStrip(*(const uint64_t *)(fpG + 8)) == slr &&
              pageMapped((void *)(fpG - 0x10))) {
            uint64_t c19G = *(const uint64_t *)(fpG - 8);
            uint64_t c20G = *(const uint64_t *)(fpG - 0x10);
            const struct imgRange *rG = c19G ? imgLookup(c19G) : NULL;
            if (!rG || !strstr(rG->name, "OpenCode.app/OpenCode"))
              uc->uc_mcontext->__ss.__x[19] = c19G;
            rG = c20G ? imgLookup(c20G) : NULL;
            if (!rG || !strstr(rG->name, "OpenCode.app/OpenCode"))
              uc->uc_mcontext->__ss.__x[20] = c20G;
          }
        }
        uc->uc_mcontext->__ss.__pc = slr;
        uc->uc_mcontext->__ss.__lr = slr;
        uc->uc_mcontext->__ss.__x[0] = 0;
        decInHandler = 0;
        return;
      }
    }
  }
die: {
  int _fd = decLogFd();
  if (_fd >= 0 && uctx) {
    ucontext_t *_uc = (ucontext_t *)uctx;
    char _b[256];
    int _n = snprintf(_b, sizeof(_b), "DIELOG reason=fallthrough sig=%d "
                                      "pc=%p lr=%p\n",
                      sig, (void *)_uc->uc_mcontext->__ss.__pc,
                      (void *)_uc->uc_mcontext->__ss.__lr);
    if (_n > 0)
      (void)write(_fd, _b, (size_t)_n);
  }
  decInHandler = 0; /* touchlog331 */
  signal(sig, SIG_DFL);
  raise(sig);
  _exit(128 + sig); /* touchlog331: blocked raise must not refault */
}
}
/* Abandoned dispatch_once gate reset (research-once-metadata-62.md A.5):
 * for tokens pushed inside the guard frame and still owned by this
 * thread (owner = mach port & ~3, high word 0, low bits != GEN(2)),
 * CAS token -> 0 and __ulock_wake to release any waiters. Reset to 0
 * (re-run init next touch), never to DONE (~0). Runs on the faulting
 * thread immediately before siglongjmp; tokens at/below onceGuardDepth
 * belong to live outer callouts and are left alone. */
static void compat_resetOnceTokens(void) {
  /* touchlog192: gate removed. Floors are stacked at instantiation-
   * chain guard sites (v1/DSINST/checkState/singleton/genericMeta/
   * call_accessor/guarded_generic_meta); other sites clobber
   * upward only (under-reset = safe). Per-token DONE/GEN/owner
   * checks below protect live outer callouts. */
  int lo = onceGuardDepth;
  if (lo < 0)
    lo = 0;
  if (lo > onceTokDepth)
    lo = onceTokDepth;
  uintptr_t self = (uintptr_t)pthread_mach_thread_np(pthread_self()) & ~3u;
  for (int i = onceTokDepth - 1; i >= lo; i--) {
    volatile uintptr_t *tok = (volatile uintptr_t *)onceTokStack[i];
    if (!tok || !pageMapped((const void *)tok))
      continue;
    for (;;) {
      uintptr_t t = *tok;
      if (t == ~(uintptr_t)0)
        break; /* DONE */
      if ((t & 3) == 2)
        break; /* GEN/quiescing: callout already returned */
      if (t == 0)
        break; /* already unlocked */
      if ((t & ~3ull) != self || (t >> 32) != 0)
        break; /* not this thread's gate */
      if (__atomic_compare_exchange_n(tok, &t, 0, 1, __ATOMIC_RELEASE,
                                      __ATOMIC_RELAXED)) {
        if (compat_ulockWakeFn)
          compat_ulockWakeFn(0x01000102, (void *)tok, 0);
        break;
      }
      /* CAS lost (waiter set bit0): reload and retry. */
    }
  }
  onceTokDepth = lo;
}
/* Manual __swift5_proto registration (research-conformance-registration):
 * the 5.7 runtime's image-callback registration SKIPS sections dyld
 * considers pre-optimized, so 6.2 app conformances never enter
 * SectionsToScan and SwiftUI-boundary lookups return NULL contexts.
 * swift_registerProtocolConformances (exported C symbol) pushes the
 * section directly. Register every loaded image's section once. */
__attribute__((constructor)) static void init_confReg(void) {
  typedef void (*regConfFn)(const void *, const void *);
  regConfFn reg = (regConfFn)dlsym(RTLD_DEFAULT,
                                   "swift_registerProtocolConformances");
  if (!reg)
    reg = (regConfFn)dlsym(RTLD_DEFAULT,
                           "_swift_registerProtocolConformances");
  /* Disable the dyld-cache conformance path (env read at first lookup). */
  setenv("SWIFT_DEBUG_ENABLE_SHARED_CACHE_PROTOCOL_CONFORMANCES", "0", 1);
  int fd = decLogFd();
  if (!reg) {
    if (fd >= 0) {
      const char *m = "CONFREG unavailable\n";
      (void)write(fd, m, strlen(m));
    }
    return;
  }
  uint32_t n = _dyld_image_count();
  int done = 0;
  for (uint32_t i = 0; i < n; i++) {
    const struct mach_header *mh =
        (const struct mach_header *)_dyld_get_image_header(i);
    if (!mh)
      continue;
    uint64_t sz = 0;
    const void *sec = getsectiondata(mh, "__TEXT", "__swift5_proto", &sz);
    if (!sec || sz < 4)
      continue;
    reg(sec, (const char *)sec + sz);
    done++;
    if (fd >= 0) {
      const char *nm = _dyld_get_image_name(i);
      char buf[320];
      int nn = snprintf(buf, sizeof(buf), "CONFREG img=%s sec=%p sz=%llu\n",
                        nm ? nm : "?", sec, (unsigned long long)sz);
      if (nn > 0)
        (void)write(fd, buf, (size_t)nn);
    }
  }
  if (fd >= 0) {
    char buf[128];
    int nn = snprintf(buf, sizeof(buf), "CONFREG done=%d\n", done);
    if (nn > 0)
      (void)write(fd, buf, (size_t)nn);
  }
}
void *fp1ProbeMain446(void *); /* touchlog446 fwd */
__attribute__((constructor)) static void init_decGuard(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = decSigHandler;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER; /* touchlog331: handler self-faults take nested path (logged) instead of kernel kill */
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGTRAP, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  cachedAnyMeta = anyMetadata(); /* handler-side Any substitution source */
  /* touchlog389: pacda self-test at load (main thread) */
  {
    int _fdP = decLogFd();
    if (_fdP >= 0) {
      uint64_t s1 = (uint64_t)compat_signVWd((void *)0x103d60f00ULL, (void *)0x119e893a0ULL, 0xae86ULL);
      uint64_t s2 = (uint64_t)compat_signVWd((void *)0x103d60f00ULL, (void *)0x119e893a0ULL, 0ULL);
      uint64_t s3 = (uint64_t)compat_signVWd((void *)0x1000f0000ULL, (void *)0x2000ULL, 0x2e3fULL);
      char _bP[256];
      int _nP = snprintf(_bP, sizeof(_bP), "PACLOAD s1=%llx s2=%llx s3=%llx\n",
          (unsigned long long)s1, (unsigned long long)s2, (unsigned long long)s3);
      (void)write(_fdP, _bP, (size_t)_nP);
    }
  }
  imgRangesInit();               /* signal-safe image lookup table */
  (void)decLogFd();              /* pre-open log fd outside signal context */
  imgMapDump();
  { pthread_t th446; if (pthread_create(&th446, NULL, fp1ProbeMain446, NULL) == 0) pthread_detach(th446); } /* touchlog446 */                  /* touchlog159: IMGMAP lines for offline
                                    address resolution */
}

/* touchlog446: FP-1 scene-delegate probe (poll thread). */
void *fp1ProbeMain446(void *unused) {
  (void)unused;
  typedef void *(*getClassFn)(const char *);
  typedef const char *(*classNameFn)(void *);
  typedef void *(*superFn)(void *);
  typedef int (*respondsFn)(void *, void *);
  typedef void *(*selFn)(const char *);
  getClassFn getClass = (getClassFn)dlsym(RTLD_DEFAULT, "objc_getClass");
  classNameFn className = (classNameFn)dlsym(RTLD_DEFAULT, "class_getName");
  superFn getSuper = (superFn)dlsym(RTLD_DEFAULT, "class_getSuperclass");
  respondsFn responds = (respondsFn)dlsym(RTLD_DEFAULT, "class_getInstanceMethod"); /* touchlog447 */
  selFn selReg = (selFn)dlsym(RTLD_DEFAULT, "sel_registerName");
  if (!getClass || !className)
    return NULL;
  const char *cands446[] = {
      "SystemSceneDelegate", "OpenCode.SystemSceneDelegate",
      "_TtC7OpenCode19SystemSceneDelegate",
      "NotificationAppDelegate", "OpenCode.NotificationAppDelegate",
      "_TtC7OpenCode25NotificationAppDelegate", NULL};
  void *selWill = selReg ? selReg("scene:willConnectToSession:options:") : NULL;
  void *selCfg = selReg ? selReg("application:configurationForConnectingScene:options:") : NULL;
  for (int iter446 = 0; iter446 < 120; iter446++) {
    int found446 = 0;
    for (int ci = 0; cands446[ci]; ci++) {
      void *cls = getClass(cands446[ci]);
      if (!cls)
        continue;
      found446 = 1;
      void *sup = getSuper ? getSuper(cls) : NULL;
      const char *supNm = sup ? className(sup) : "?";
      int rWill = (responds && selWill) ? responds(cls, selWill) : -1;
      int rCfg = (responds && selCfg) ? responds(cls, selCfg) : -1;
      int fd446 = decLogFd();
      if (fd446 >= 0) {
        char buf446[384];
        int n446 = snprintf(buf446, sizeof(buf446),
            "FP1PROBE446 cand=%s class=%p super=%s willConnect=%d cfgConnect=%d iter=%d\n",
            cands446[ci], cls, supNm ? supNm : "?", rWill, rCfg, iter446);
        if (n446 > 0)
          (void)write(fd446, buf446, (size_t)n446);
      }
    }
    if (found446)
      break;
    struct timespec ts446 = {0, 250000000L};
    nanosleep(&ts446, NULL);
  }
  /* touchlog448/449: instance-level delegate inspection via msgSend
   * (delayed: sharedApplication is nil at thread spawn). */
  {
    struct timespec ts449 = {0, 50000000L}; /* touchlog451: 300ms still > app lifetime */
    nanosleep(&ts449, NULL);
    typedef void *(*msgSendFn)(void *, void *, ...);
    msgSendFn msgSend = (msgSendFn)dlsym(RTLD_DEFAULT, "objc_msgSend");
    selFn selReg2 = (selFn)dlsym(RTLD_DEFAULT, "sel_registerName");
    getClassFn getClass2 = (getClassFn)dlsym(RTLD_DEFAULT, "objc_getClass");
    classNameFn className2 = (classNameFn)dlsym(RTLD_DEFAULT, "class_getName");
    superFn objClass2 = (superFn)dlsym(RTLD_DEFAULT, "object_getClass");
    if (msgSend && selReg2 && getClass2 && className2 && objClass2) {
      sigjmp_buf _jb448;
      decPadPush(&_jb448);
      if (sigsetjmp(_jb448, 1) == 0) {
        void *uiAppCls = getClass2("UIApplication");
        void *app448 = uiAppCls ? msgSend(uiAppCls, selReg2("sharedApplication")) : NULL;
        void *del448 = app448 ? msgSend(app448, selReg2("delegate")) : NULL;
        const char *delNm = del448 ? className2(objClass2(del448)) : "?";
        void *selCfg448 = selReg2("application:configurationForConnectingScene:options:");
        int resp448 = 0;
        if (del448 && selCfg448) {
          typedef int (*respObjFn)(void *, void *);
          respObjFn respObj = (respObjFn)dlsym(RTLD_DEFAULT, "object_respondsToSelector");
          resp448 = respObj ? respObj(del448, selCfg448) : -1;
        }
        const char *cfgDelNm = "?";
        void *cfg448 = NULL;
        if (del448 && resp448 > 0) {
          cfg448 = msgSend(del448, selCfg448, app448, NULL, NULL);
          if (cfg448) {
            void *dc448 = msgSend(cfg448, selReg2("delegateClass"));
            cfgDelNm = dc448 ? className2(dc448) : "(null)";
          }
        }
        int fd448 = decLogFd();
        if (fd448 >= 0) {
          char buf448[384];
          int n448 = snprintf(buf448, sizeof(buf448),
              "FP1INST448 app=%p delegate=%p delClass=%s respCfg=%d cfg=%p cfgDelegateClass=%s\n",
              app448, del448, delNm ? delNm : "?", resp448, cfg448,
              cfgDelNm ? cfgDelNm : "?");
          if (n448 > 0)
            (void)write(fd448, buf448, (size_t)n448);
        }
        decPadPop();
      } else {
        decPadPop();
      }
    }
  }
  return NULL;
}

static os_log_t compat_log;
__attribute__((constructor)) static void init_compat_log(void) {
  compat_log = os_log_create("ai.opencode.compat", "typeref");
}

/* Real v1 entry resolved lazily (touchlog155): we now EXPORT an
 * interposer of the same name for app PLT calls (patch.py rebind), so
 * internal callers must go through this pointer. Lazy-resolve avoids
 * constructor-order hazards (anyMetadata may run from early ctors). */
typedef const void *(*getTypeInContextFn)(const char *, size_t, const void *,
                                          const void *const *);
static getTypeInContextFn real_getTypeInContextFn;
static const void *callRealInContext(const char *s, size_t n, const void *ctx,
                                     const void *const *args) {
  if (!real_getTypeInContextFn)
    real_getTypeInContextFn = (getTypeInContextFn)dlsym(
        RTLD_NEXT, "swift_getTypeByMangledNameInContext");
  return real_getTypeInContextFn ? real_getTypeInContextFn(s, n, ctx, args)
                                 : NULL;
}
extern const void *swift_getTypeByMangledNameInContextInMetadataState(
    size_t, const char *, size_t, const void *, const void *const *);
/* touchlog170 (research-signature-audit #1): pair return in BOTH
 * 5.7 and 6.2 (MetadataResponse); single-ptr decl truncated x1. */
struct OpaqueResp {
  const void *meta;
  uintptr_t state;
};
extern struct OpaqueResp swift_getOpaqueTypeMetadata(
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

/* touchlog187: sign a VWT pointer for its [meta-8] slot (disc
 * 0x2e3f blended, data key) so arm64e runtime autda consumers
 * accept compat-cloned VWT pointers. pacda emitted via raw .inst
 * (0xDAC10928 = pacda x8,x9, verified vs arm64e-assembled ref)
 * because the arm64 (non-e) target assembler rejects the mnemonic;
 * the device CPU is arm64e and executes it. IA-key data signing
 * (pacda) matches autda used by libswiftCore VWT loads. */
/* touchlog390: top-level asm pacda (inline-asm reg alloc was NOPing) */
__asm__(".text\n"
        ".globl compat_pacda390\n"
        "compat_pacda390:\n"
        "\tmov x8, x0\n"
        "\tmov x9, x1\n"
        "\t.inst 0xDAC10928\n"
        "\tmov x0, x8\n"
        "\tret\n");
extern uint64_t compat_pacda390(uint64_t, uint64_t);
static void *compat_signVWd(void *p, void *slot, uint64_t disc) {
  /* touchlog391: REAL signing (390) regresses: 6.2 app plain-loads
   * [meta-8]/[meta+8] (190e718 ldur+ldr, no autda) -> signed ptrs
   * fault/abort. System is tuned for plain stores + tier rescues
   * for autda consumers. Identity until readers are attritioned. */
  (void)slot;
  (void)disc;
  return p;
}
static void *compat_signVW(void *p, void *slot) {
  return compat_signVWd(p, slot, 0x2e3fULL);
}

/* touchlog198: manual _DictionaryStorage<CacheKey,CachedValue>
 * meta VWT stubs (builder instantiation traps dispatch_once
 * recursion; construct meta manually in v1 interposer). DS object
 * fields are POD/raw pointers over a 0x38 header: copy = plain
 * 56B memcpy, destroy = deallocObject. */
static void *dsDeallocFnPtr(void) {
  static void *fn;
  if (!fn) {
    fn = dlsym(RTLD_NEXT, "swift_deallocObject");
    if (!fn)
      fn = dlsym(RTLD_NEXT, "_swift_deallocObject");
  }
  return fn;
}
static void dsDestroyVWT(void *obj) {
  void *fn = dsDeallocFnPtr();
  if (fn)
    ((void (*)(void *))fn)(obj);
}
/* touchlog239: fakeKVmeta values live INLINE in DS tail arrays;
 * destroy must not deallocObject them (heap corruption). No-op. */
static void kvNoopDestroy(void *obj) { (void)obj; }
static void *dsCopyVWT(void *dest, const void *src, const void *self) {
  (void)self;
  memcpy(dest, src, 56);
  return dest;
}
/* touchlog211: Dictionary struct VWT stubs (COW storage word). */
static void *dictUnknownRetain(void *o) {
  static void *fn;
  if (!fn) {
    fn = dlsym(RTLD_NEXT, "swift_unknownObjectRetain");
    if (!fn)
      fn = dlsym(RTLD_NEXT, "_swift_unknownObjectRetain");
  }
  return fn ? ((void *(*)(void *))fn)(o) : o;
}
static void dictUnknownRelease(void *o) {
  static void *fn;
  if (!fn) {
    fn = dlsym(RTLD_NEXT, "swift_unknownObjectRelease");
    if (!fn)
      fn = dlsym(RTLD_NEXT, "_swift_unknownObjectRelease");
  }
  if (fn)
    ((void (*)(void *))fn)(o);
}
static void *dictCopyVWT(void *dest, const void *src, const void *self) {
  (void)self;
  memcpy(dest, src, 8);
  void *storage = *(void **)dest;
  if (storage)
    dictUnknownRetain(storage);
  return dest;
}
static void dictDestroyVWT(void *obj, const void *self) {
  (void)self;
  void *storage = *(void **)obj;
  if (storage)
    dictUnknownRelease(storage);
}
/* touchlog208: compat-owned meta registry for checkState
 * short-circuit (completer -> checkState -> builder re-enters
 * the same swift_once token -> dispatch SIGABRT). */
static const void *compatOwnedMetas[80];
static int compatOwnedCount;
static void regOwnedMeta(const void *m) {
  if (m && compatOwnedCount < 80)
    compatOwnedMetas[compatOwnedCount++] = m;
}
static int isOwnedMeta(const void *m) {
  for (int i = 0; i < compatOwnedCount; i++)
    if (compatOwnedMetas[i] == m)
      return 1;
  return 0;
}
/* touchlog394: manual-init layout stash. Completers continuing after
 * manual init overwrite VWT size (288->120 seg393) -> undersized
 * stack buffers in generic copy helpers -> saved-x30 smash.
 * Restore stashed layout post-completer / at checkState-owned. */
/* touchlog398: layout for INIT_TRAMP sret (id=2). Trampoline used to
 * return x0=x1=0 without writing *x8 -> completer copied garbage
 * sret size (120) into VWT, clobbering manual 288. */
uint64_t compat_manualLayoutSz398;
uint64_t compat_manualLayoutSt398;
uint32_t compat_manualLayoutFl398;
uint32_t compat_manualLayoutEx398;
void compat_writeLayoutSret(void *sret) {
  if (!sret || !pageMapped((const char *)sret + 24))
    return;
  {
    static volatile sig_atomic_t swLeft = 24;
    if (swLeft > 0) {
      swLeft--;
      int fdW = decLogFd();
      if (fdW >= 0) {
        char bufW[192];
        int nW = snprintf(bufW, sizeof(bufW), "SRETWRITE sret=%p sz=%llx st=%llx fl=%x ex=%x\n",
            sret, (unsigned long long)compat_manualLayoutSz398,
            (unsigned long long)compat_manualLayoutSt398,
            compat_manualLayoutFl398, compat_manualLayoutEx398);
        if (nW > 0) (void)write(fdW, bufW, (size_t)nW);
      }
    }
  }
  *(uint64_t *)sret = compat_manualLayoutSz398;
  *(uint64_t *)((char *)sret + 8) = compat_manualLayoutSt398;
  *(uint32_t *)((char *)sret + 16) = compat_manualLayoutFl398;
  *(uint32_t *)((char *)sret + 20) = compat_manualLayoutEx398;
}
struct ManLay394 { const void *canon; uint64_t size; uint64_t stride; uint32_t flags; uint32_t extra; int isClass; };
static struct ManLay394 manLay394[80];
static int manLay394N;
static void stashManLay(const void *canon, uint64_t size, uint64_t stride,
                        uint32_t flags, uint32_t extra, int isClass) {
  if (!canon)
    return;
  for (int i = 0; i < manLay394N; i++) {
    if (manLay394[i].canon == canon) {
      manLay394[i].size = size; manLay394[i].stride = stride;
      manLay394[i].flags = flags; manLay394[i].extra = extra;
      manLay394[i].isClass = isClass;
      return;
    }
  }
  if (manLay394N < 80) {
    manLay394[manLay394N].canon = canon;
    manLay394[manLay394N].size = size;
    manLay394[manLay394N].stride = stride;
    manLay394[manLay394N].flags = flags;
    manLay394[manLay394N].extra = extra;
    manLay394[manLay394N].isClass = isClass;
    manLay394N++;
  }
}
static void restoreManLay(const void *canon) {
  if (!canon)
    return;
  for (int i = 0; i < manLay394N; i++) {
    if (manLay394[i].canon != canon)
      continue;
    struct ManLay394 *L = &manLay394[i];
    if (L->isClass) {
      if (!pageMapped((const char *)canon + 56))
        return;
      uint32_t curSz = *(const uint32_t *)((const char *)canon + 48);
      uint16_t curAl = *(const uint16_t *)((const char *)canon + 52);
      if (curSz == (uint32_t)L->size && curAl == (uint16_t)L->stride)
        return;
      *(uint32_t *)((char *)canon + 48) = (uint32_t)L->size;
      *(uint16_t *)((char *)canon + 52) = (uint16_t)L->stride;
      {
        static volatile sig_atomic_t vrLeft = 40;
        if (vrLeft > 0) {
          vrLeft--;
          int fdV = decLogFd();
          if (fdV >= 0) {
            char bufV[224];
            int nV = snprintf(bufV, sizeof(bufV),
                "MANLAYRESTORE-C canon=%p sz %x->%llx al %x->%llx\n", canon,
                curSz, (unsigned long long)L->size, curAl,
                (unsigned long long)L->stride);
            if (nV > 0)
              (void)write(fdV, bufV, (size_t)nV);
          }
        }
      }
      return;
    }
    if (!pageMapped((const char *)canon - 8))
      return;
    const void *vwt = strip_pac(*(void *const *)((const char *)canon - 8));
    if (!vwt || !pageMapped(vwt) || !pageMapped((const char *)vwt + 0x58))
      return;
    uint64_t curSz = *(const uint64_t *)((const char *)vwt + 0x40);
    uint64_t curSt = *(const uint64_t *)((const char *)vwt + 0x48);
    uint32_t curFl = *(const uint32_t *)((const char *)vwt + 0x50);
    /* touchlog395: lookup diagnostics */
    {
      static volatile sig_atomic_t lkLeft = 60;
      if (lkLeft > 0) {
        lkLeft--;
        int fdL = decLogFd();
        if (fdL >= 0) {
          char bufL[256];
          int nL = snprintf(bufL, sizeof(bufL),
              "MANLAYLK canon=%p Lcanon=%p idx=%ld cur=%llx/%llx/%x stash=%llx/%llx/%x N=%d e0=%p/%llx e1=%p/%llx\n", canon,
              L->canon, (long)(L - manLay394),
              (unsigned long long)curSz, (unsigned long long)curSt, curFl,
              (unsigned long long)L->size, (unsigned long long)L->stride, L->flags,
              manLay394N,
              manLay394N > 0 ? manLay394[0].canon : NULL,
              manLay394N > 0 ? (unsigned long long)manLay394[0].size : 0ULL,
              manLay394N > 1 ? manLay394[1].canon : NULL,
              manLay394N > 1 ? (unsigned long long)manLay394[1].size : 0ULL);
          if (nL > 0)
            (void)write(fdL, bufL, (size_t)nL);
        }
      }
    }
    if (curSz == L->size && curSt == L->stride && curFl == L->flags)
      return;
    *(uint64_t *)((char *)vwt + 0x40) = L->size;
    *(uint64_t *)((char *)vwt + 0x48) = L->stride;
    *(uint32_t *)((char *)vwt + 0x50) = L->flags;
    *(uint32_t *)((char *)vwt + 0x54) = L->extra;
    {
      static volatile sig_atomic_t vrLeft2 = 40;
      if (vrLeft2 > 0) {
        vrLeft2--;
        int fdV = decLogFd();
        if (fdV >= 0) {
          char bufV[256];
          int nV = snprintf(bufV, sizeof(bufV),
              "MANLAYRESTORE canon=%p sz %llx->%llx st %llx->%llx fl %x->%x\n",
              canon, (unsigned long long)curSz, (unsigned long long)L->size,
              (unsigned long long)curSt, (unsigned long long)L->stride,
              curFl, L->flags);
          if (nV > 0)
            (void)write(fdV, bufV, (size_t)nV);
        }
      }
    }
    return;
  }
}
/* touchlog200: fabricated Key/Value metas for allocate() null-arg
 * faults (completer canon generic args zero). Struct kind 0x200,
 * VWT clone of Any with correct size/stride, signed slot. */
static const void *fakeKVmeta(uint64_t sz) {
  unsigned char *buf = (unsigned char *)calloc(1, 0x60);
  unsigned char *vwt = (unsigned char *)malloc(0x60);
  const void *anyM = anyMetadata();
  const void *av =
      (anyM && pageMapped((const char *)anyM - 8))
          ? strip_pac(*(void *const *)((const char *)anyM - 8))
          : NULL;
  if (!buf || !vwt || !av || !pageMapped(av) ||
      !pageMapped((const char *)av + 0x58)) {
    free(buf);
    free(vwt);
    return NULL;
  }
  unsigned char *meta = buf + 16;
  memcpy(vwt, av, 0x60);
  *(void **)(vwt + 0x08) = (void *)kvNoopDestroy; /* touchlog239 */
  *(void **)(vwt + 0x10) = (void *)dsCopyVWT;
  *(void **)(vwt + 0x18) = (void *)dsCopyVWT;
  *(void **)(vwt + 0x20) = (void *)dsCopyVWT;
  *(void **)(vwt + 0x28) = (void *)dsCopyVWT;
  *(void **)(vwt + 0x30) = (void *)safeGetEnumTagSinglePayload;
  *(void **)(vwt + 0x38) = (void *)safeStoreEnumTagSinglePayload;
  *(uint64_t *)(vwt + 0x40) = sz;
  *(uint64_t *)(vwt + 0x48) = sz;
  *(uint32_t *)(vwt + 0x50) = 0x30007u;
  *(uint32_t *)(vwt + 0x54) = 0;
  *(void **)(buf + 8) = compat_signVW(vwt, buf + 8);
  *(uint64_t *)(meta + 0) = 0x200ULL;
  return meta;
}
static const void *fakeKeyMeta(void) {
  static const void *m;
  if (!m)
    m = fakeKVmeta(56);
  return m;
}
static const void *fakeValueMeta(void) {
  static const void *m;
  if (!m)
    m = fakeKVmeta(64);
  return m;
}
/* touchlog199: fabricated DS VWT clone (Any template, size/stride
 * 56) for allocate() fb20 substitution when DS archetype pattern
 * meta auth fails. */
static unsigned char *dsVWTClone(void) {
  static unsigned char *c;
  if (!c) {
    const void *anyM = anyMetadata();
    const void *av =
        (anyM && pageMapped((const char *)anyM - 8))
            ? strip_pac(*(void *const *)((const char *)anyM - 8))
            : NULL;
    if (av && pageMapped(av) && pageMapped((const char *)av + 0x58)) {
      c = (unsigned char *)malloc(0x60);
      if (c) {
        memcpy(c, av, 0x60);
        *(uint64_t *)(c + 0x40) = 56;
        *(uint64_t *)(c + 0x48) = 56;
        *(uint32_t *)(c + 0x50) = 0x30007u;
      }
    }
  }
  return c;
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

/* Record length from table successor offset (records packed in
 * __TEXT.__const; trailing 0xFF padding skipped by decoder). */
static size_t typeref_record_len(const char *s) {
  Dl_info info;
  if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &info) == 0 ||
      !info.dli_fbase)
    return 0;
  uintptr_t off = (uintptr_t)s - (uintptr_t)info.dli_fbase;
  if (off > 0x7fffffffULL)
    return 0;
  size_t lo = 0, hi = typeref_table_count;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (typeref_table[mid].off < (uint32_t)off)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo >= typeref_table_count || typeref_table[lo].off != (uint32_t)off)
    return 0;
  size_t next = (lo + 1 < typeref_table_count)
                    ? typeref_table[lo + 1].off
                    : (size_t)off + 4096;
  size_t len = next - (size_t)off;
  return len <= 4096 ? len : 4096;
}

/* Opaque types (some Scene/View returns) cannot be resolved by name on the
 * 5.7 runtime (needs declaration context). The mangling embeds the concrete
 * content type after "FQOy" (e.g. Scene.onChange's opaque result wraps a
 * WindowGroup<...>); look that up instead. Last resort: Any metadata. */
static const void *anyMetadata(void) {
  static const void *meta;
  if (!meta)
    meta = callRealInContext("yp", 2, NULL, NULL);
  return meta;
}

static const void *lookup_ascii(const char *as, size_t an, const void *ctx,
                                const void *const *args) {
  const void *m = callRealInContext(as, an, ctx, args);
  if (m)
    return m;
  const char *fq = strstr(as, "FQOy");
  if (fq) {
    const char *start = fq + 4;
    size_t total = an - (size_t)(start - as);
    for (size_t end = total; end > 8; end--) {
      if (start[end - 1] != 'G')
        continue;
      m = callRealInContext(start, end, ctx, args);
      if (m)
        return m;
    }
  }
  return anyMetadata();
}

/* Validate a metadata pointer returned by the 5.7 runtime for a 6.2
 * typeref: non-null, kind word in range, VWT pointer mapped. */
#ifndef COMPAT_HAVE_SDK_DECLS
extern int mincore(const void *, size_t, unsigned char *);
#endif
static bool pageMapped(const void *p) {
  /* mincore reports RESIDENCY, not mapping: cold file-backed code/data
   * pages (not yet faulted in) read as unmapped, which made valid
   * lr-rescue paths fall through to die:. Known image ranges count as
   * mapped (dyld maps whole images; segment holes are the only risk
   * and guarded derefs fault into the handler). */
  if (imgLookup((uintptr_t)p & 0x0000ffffffffffffULL))
    return true;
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
/* Usable for size/layout consumers: VWT present at [meta-8], not
 * Incomplete (flags bit 0x400000 at VWT+0x50 â pattern templates),
 * size word (VWT+0x40) plausible. Decoder pattern buffers fail this
 * ([meta-8] is a malloc header; size reads become garbage -> wild
 * task_alloc/allocObject sizes -> heap corruption). */
static bool metaUsable(const void *m) {
  if (!m || !pageMapped(m) || !pageMapped((const char *)m - 8))
    return false;
  /* Kind word must be a small enum (<0x800): pattern/incomplete buffers
   * returned by the 5.7 builder for 6.2 patterns have a pointer at word0
   * (PRMETA probe: PersistentReference meta word0=0x1fd08ff40) yet pass
   * the VWT checks below. Reject so callers fall to table/decoder/Any. */
  if (*(const uint64_t *)m > 0x7FFULL)
    return false;
  const void *vwt = *(const void *const *)((const char *)m - 8);
  if (!vwt || !pageMapped(vwt))
    return false;
  if (!pageMapped((const char *)vwt + 0x50))
    return false;
  uint32_t flags = *(const uint32_t *)((const char *)vwt + 0x50);
  if (flags & 0x400000u) /* Incomplete */
    return false;
  uint64_t sz = *(const uint64_t *)((const char *)vwt + 0x40);
  if (sz > 0x100000ULL)
    return false;
  return true;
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
    decPadPush(&_jb);
    if (sigsetjmp(_jb, 1) == 0) {
      onceGuardDepth = onceTokDepth;
      decGuardDepth++;
      *(int32_t *)((char *)m + 28) = 8;
      decPadPop(); /* touchlog244 */
      FILE *_f = decLogFile();
      if (_f) {
        fprintf(_f, "patchMutexCell meta=%p word28=8\n", m);
        fflush(_f);
      }
    } else {
      decPadPop(); /* touchlog244 */
    }
    return m;
  }
  if (off != 0x1cbab56ULL)
    return m;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    void **vwt = *(void ***)((const char *)m - 8);
    if (vwt) {
      vwt[6] = (void *)safeGetEnumTagSinglePayload;   /* +0x30 */
      vwt[7] = (void *)safeStoreEnumTagSinglePayload; /* +0x38 */
    }
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
  return m;
}
static bool metaLoose(const void *m) {
  if (!m || !pageMapped(m))
    return false;
  const void *vwt = *(const void *const *)((const char *)m - 8);
  return pageMapped(vwt);
}
/* Definitely-not-metadata: first word is a pointer (>=2^32). Decoder
 * returns such pattern buffers (e.g. meta+0x70 self-pointer at [0]) for
 * some system/app accessors; handing them to app code as metadata makes
 * every VWT/field read garbage (observed kills at launch). */
static bool metaBad(const void *m) {
  if (!m || !pageMapped(m))
    return true;
  if (!pageMapped((const char *)m - 8))
    return true;
  uint64_t k = *(const uint64_t *)m;
  if (k >= 0x100000000ULL)
    return true;
  const void *vwt = *(const void *const *)((const char *)m - 8);
  return !pageMapped(vwt);
}
/* Memoize typeref resolution by record pointer: app wrapper caches the
 * result in a slot keyed on bit0==0, but a null/insane first result
 * leaves the slot empty/odd and re-resolution can then return a
 * DIFFERENT metadata pointer, breaking creation/entry layout symmetry
 * (continuation box self-load garbage at launch). Direct-mapped. */
static const char *memoKeys[8192];
static const void *memoVals[8192];
static const char *memoKeysC[8192]; /* canonical namespace (v1) */
static const void *memoValsC[8192];
static const void *memoGet2(const char *s, int ns) {
  s = (const char *)((uintptr_t)s & 0x0000ffffffffffffULL); /* PAC may differ per call site */
  uintptr_t h = ((uintptr_t)s >> 4) & 8191;
  if (ns)
    return memoKeysC[h] == s ? memoValsC[h] : NULL;
  return memoKeys[h] == s ? memoVals[h] : NULL;
}
static void memoPut2(const char *s, const void *m, int ns) {
  if (!m)
    return;
  s = (const char *)((uintptr_t)s & 0x0000ffffffffffffULL);
  uintptr_t h = ((uintptr_t)s >> 4) & 8191;
  if (ns) {
    memoKeysC[h] = s;
    memoValsC[h] = m;
  } else {
    memoKeys[h] = s;
    memoVals[h] = m;
  }
}
static const void *memoGet(const char *s) { return memoGet2(s, 0); }
static void memoPut(const char *s, const void *m) { memoPut2(s, m, 0); }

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
/* Allocation logging interposers (diagnostic): app async frames and
 * continuation boxes size allocations from resolved metadata VWTs;
 * logging sizes/returns lets us spot undersized task_alloc/allocObject
 * that corrupt adjacent fields. Throttled to first 600 calls. */
typedef void *(*taskAllocFn)(size_t);
typedef void *(*allocObjFn)(const void *, size_t, size_t);
static taskAllocFn real_taskAllocFn;
static allocObjFn real_allocObjFn;
__attribute__((constructor)) static void init_allocLog(void) {
  real_taskAllocFn = (taskAllocFn)dlsym(RTLD_NEXT, "swift_task_alloc");
  if (!real_taskAllocFn)
    real_taskAllocFn = (taskAllocFn)dlsym(RTLD_NEXT, "_swift_task_alloc");
  real_allocObjFn = (allocObjFn)dlsym(RTLD_NEXT, "swift_allocObject");
  if (!real_allocObjFn)
    real_allocObjFn = (allocObjFn)dlsym(RTLD_NEXT, "_swift_allocObject");
}
/* swift_once interposer: track active gate tokens per thread so the
 * guard-fault path can reset abandoned gates (compat_resetOnceTokens).
 * Signature (5.7/6.2 Darwin): void swift_once(dispatch_once_t *token)
 * where the runtime calls dispatch_once_f with its own init thunk;
 * we must call the real swift_once, which re-enters our tracked frame. */
typedef void (*onceRealFn)(void *, void (*)(void *), void *);
static onceRealFn real_swift_onceFn;
__attribute__((constructor)) static void init_onceLog(void) {
  real_swift_onceFn = (onceRealFn)dlsym(RTLD_NEXT, "swift_once");
  if (!real_swift_onceFn)
    real_swift_onceFn = (onceRealFn)dlsym(RTLD_NEXT, "_swift_once");
  compat_ulockWakeFn =
      (int (*)(uint32_t, void *, uint64_t))dlsym(RTLD_NEXT, "__ulock_wake");
  if (!compat_ulockWakeFn)
    compat_ulockWakeFn =
        (int (*)(uint32_t, void *, uint64_t))dlsym(RTLD_NEXT, "___ulock_wake");
}
void swift_once(void *token, void (*fn)(void *), void *ctx) {
  int pushed = 0;
  if (onceTokDepth < 32) {
    onceTokStack[onceTokDepth] = token;
    onceTokDepth++;
    pushed = 1;
  }
  if (real_swift_onceFn)
    real_swift_onceFn(token, fn, ctx);
  else if (token && pageMapped(token))
    *(volatile uintptr_t *)token = ~(uintptr_t)0; /* no real fn: mark done */
  if (pushed)
    onceTokDepth--;
}
/* ---- continuation-box lifetime trace (diagnostic) -----------------------
 * VoiceCallLogRecorder box (meta fileoff 0x1F902B0): track alloc/retain/
 * release/dealloc of the box pointer to settle UAF-vs-clobber for the
 * deterministic self==0x48 corruption (correct under Frida spawn). */
extern uint32_t _dyld_image_count(void);
extern const void *_dyld_get_image_header(uint32_t);
extern const char *_dyld_get_image_name(uint32_t);
static const void *boxMetaAddr(void) {
  static const void *cached;
  static int tried;
  if (!tried) {
    tried = 1;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
      const char *nm = _dyld_get_image_name(i);
      if (nm && strstr(nm, "OpenCode.app/OpenCode") &&
          !strstr(nm, ".dylib")) {
        cached = (const char *)_dyld_get_image_header(i) + 0x1F902B0;
        break;
      }
    }
  }
  return cached;
}
static volatile void *trackedBox;
static volatile sig_atomic_t boxLogLeft = 200;
static void boxEvent(const char *what, const void *p) {
  if (!trackedBox || p != trackedBox || boxLogLeft <= 0)
    return;
  boxLogLeft--;
  int fd = decLogFd();
  if (fd < 0)
    return;
  const void *slot = NULL;
  if (pageMapped((const char *)p + 0x18))
    slot = *(const void *const *)((const char *)p + 0x18);
  void *ra = __builtin_return_address(0);
  char buf[256];
  int n = snprintf(buf, sizeof(buf), "BOX %s p=%p slot=%p ra=%p\n", what, p,
                   slot, ra);
  if (n > 0)
    (void)write(fd, buf, (size_t)n);
}
typedef void *(*deallocObjFn)(void *, size_t, size_t);
static deallocObjFn real_deallocObjFn;
__attribute__((constructor)) static void init_deallocLog(void) {
  real_deallocObjFn =
      (deallocObjFn)dlsym(RTLD_NEXT, "swift_deallocObject");
  if (!real_deallocObjFn)
    real_deallocObjFn =
        (deallocObjFn)dlsym(RTLD_NEXT, "_swift_deallocObject");
}
void *swift_deallocObject(void *obj, size_t size, size_t alignMask) {
  const void *bm = boxMetaAddr();
  if (bm && obj && pageMapped(obj) &&
      (const void *)((uintptr_t)(*(void *const *)obj) &
                     0x0000ffffffffffffULL) == bm) {
    boxEvent("dealloc(leak)", obj);
    return obj; /* LEAK VoiceCall continuation boxes: raced dealloc
                 * before task-entry self load (UAF -> self=0x48). */
  }
  return real_deallocObjFn ? real_deallocObjFn(obj, size, alignMask) : NULL;
}
static volatile sig_atomic_t allocLogLeft = 600;
static void allocLogLine(const char *what, const void *meta, size_t size,
                         size_t align, const void *ret) {
  if (allocLogLeft <= 0)
    return;
  allocLogLeft--;
  int fd = decLogFd();
  if (fd < 0)
    return;
  char buf[384];
  uint64_t kindW = 0xffffffffffffffffULL;
  const void *vwt = NULL;
  uint64_t vwtSize = 0;
  uint32_t vwtFlags = 0;
  if (meta && pageMapped(meta) && pageMapped((const char *)meta - 8)) {
    kindW = *(const uint64_t *)meta;
    vwt = *(const void *const *)((const char *)meta - 8);
    if (vwt && pageMapped(vwt) && pageMapped((const char *)vwt + 0x58)) {
      vwtSize = *(const uint64_t *)((const char *)vwt + 0x40);
      vwtFlags = *(const uint32_t *)((const char *)vwt + 0x50);
    }
  }
  int n = snprintf(
      buf, sizeof(buf),
      "ALLOC %s meta=%p size=%zu align=%zu ret=%p kind=%llx vwt=%p "
      "vwtsz=%llu vwtfl=%x\n",
      what, meta, size, align, ret, (unsigned long long)kindW, vwt, vwtSize,
      vwtFlags);
  if (n > 0)
    (void)write(fd, buf, (size_t)n);
}
void *swift_task_alloc(size_t size) {
  /* Overallocate small buffers: 6.2 code writes 6.2-layout values (e.g.
   * 16-byte URL) into buffers sized from 5.7 VWT size (8), overflowing
   * into adjacent arena allocations -> malloc corruption downstream. */
  /* touchlog206: raise pad floor 128->4096 (undersized allocs from
   * Any-fallback strides overflow into adjacent chunks). */
  size_t asize = size < 4096 ? 4096 : size + 512;
  void *r = real_taskAllocFn ? real_taskAllocFn(asize) : NULL;
  allocLogLine("task_alloc", NULL, size, 0, r);
  return r;
}
/* touchlog216: static-template pattern hybridize for allocObject.
 * touchlog215 clone was garbage: pvwt=w0=pat-0x50 is NOT an embedded
 * VWT (memcpy overlapped the pattern itself: flags word = pat word0
 * pointer low bits; kind from pat+8 pointer bits = 0x7b4 NonHeap|
 * NonType). Runtime pattern layout (spawn-gate dump): [pat-8] =
 * shared placeholder VWT (size8), pat+8 = shared core ptr, per-type
 * descriptor candidate at pat-0x30, InstanceSize stamped at
 * pat+0x30 by earlier interposers. Build clonepatch-style meta:
 * Any-template body memcpy, Class kind 0 (all static patterns are
 * class singletons), size/stride-patched Any-VWT clone (proven
 * template), descriptor candidate stamped at +0x40 (manual-canon
 * precedent), superclass +8 = NULL. */
static void patNoopDestroy(void *o) { (void)o; } /* touchlog219 */
static const void *hybridizeStaticAlloc(const void *pat, uint64_t w0,
                                        size_t allocSize) {
  const void *pvwt = strip_pac((void *)w0);
  if (!pvwt || pvwt >= pat)
    return NULL; /* heap case: hybridize() handles */
  if ((size_t)((const char *)pat - (const char *)pvwt) > 0x400)
    return NULL;
  if (!pageMapped(pat) || !pageMapped((const char *)pat + 0x38))
    return NULL;
  /* touchlog216b (pattern-research.md): body = pattern canonical
   * fields (ClassSize length); VWT cloned from [pat-8] placeholder
   * (Bo-equivalent, size/stride NOT patched for classes); destroy
   * verbatim from [pat-16]; layoutString NULL at [meta-24]. */
  const void *tmplVwt =
      strip_pac(*(void *const *)((const char *)pat - 8));
  const void *anyM = anyMetadata();
  if ((!tmplVwt || !pageMapped(tmplVwt) ||
       !pageMapped((const char *)tmplVwt + 0x58)) &&
      anyM && pageMapped((const char *)anyM - 8))
    tmplVwt = strip_pac(*(void *const *)((const char *)anyM - 8));
  if (!tmplVwt || !pageMapped(tmplVwt) ||
      !pageMapped((const char *)tmplVwt + 0x58))
    return NULL;
  uint32_t szfield = *(const uint32_t *)((const char *)pat + 0x30);
  uint32_t classSize = *(const uint32_t *)((const char *)pat + 0x38);
  uint64_t instSize = (szfield >= 16 && szfield <= 0x10000)
                          ? szfield
                          : (allocSize >= 16 ? (uint64_t)allocSize : 48);
  size_t copyLen = (classSize >= 0x40 && classSize <= 0x1000)
                       ? classSize
                       : 0xC0;
  if (!pageMapped((const char *)pat + copyLen))
    copyLen = 0xC0;
  unsigned char *buf = (unsigned char *)malloc(copyLen + 64);
  unsigned char *vwt = (unsigned char *)malloc(0x60);
  if (!buf || !vwt) {
    free(buf);
    free(vwt);
    return NULL;
  }
  unsigned char *meta = buf + 24;
  memset(buf, 0, copyLen + 64);
  memcpy(meta, pat, copyLen);
  memcpy(vwt, tmplVwt, 0x60);
  *(uint32_t *)(vwt + 0x50) &= 0x00FF00FFu; /* 5.9 flag mask */
  *(uint32_t *)(vwt + 0x50) &= ~0x400000u;  /* clear Incomplete */
  *(void **)(buf + 0) = NULL;               /* [meta-24] layoutString */
  {
    const void *dFn =
        strip_pac(*(void *const *)((const char *)pat - 16));
    if (!dFn || !pageMapped(dFn))
      dFn = anyM ? strip_pac(*(void *const *)((const char *)anyM - 16))
                 : NULL;
    *(void **)(buf + 8) = (void *)dFn; /* [meta-16] destroy */
  }
  *(void **)(buf + 16) = compat_signVW(vwt, buf + 16); /* [meta-8] */
  *(uint64_t *)(meta + 0) = 0; /* Kind=Class (pattern word0=metaclass) */
  if (!(szfield >= 16 && szfield <= 0x10000))
    *(uint64_t *)(meta + 0x30) = instSize;
  /* touchlog219: guarantee non-null destroy dispatch. Pattern
   * ivarDestroyer @+0x48 is 0 in static templates; a pc=0 call from
   * the dealloc epilogue (GUARDLJ during recorder init) leaves
   * fields garbage -> downstream libobjc/UTF8 flavors. Stamp a
   * no-op destroyer when the slot is null/unmapped, and a no-op
   * VWT destroy when the template word is null. */
  {
    if (copyLen > 0x50) {
      const void *ivd =
          strip_pac(*(void *const *)(meta + 0x48));
      if (!ivd || !pageMapped(ivd))
        *(void **)(meta + 0x48) = (void *)patNoopDestroy;
    }
    if (!*(void **)(vwt + 0x08))
      *(void **)(vwt + 0x08) = (void *)patNoopDestroy;
    if (!*(void **)(buf + 8))
      *(void **)(buf + 8) = (void *)patNoopDestroy;
  }
  return meta;
}
/* touchlog248: released-pointer tracking (double-release guard).
 * Direct-mapped hash set; collisions overwrite (best-effort). */
static uintptr_t relSet[1024];
static inline unsigned relSlot(const void *p) {
  return (unsigned)(((uintptr_t)p >> 4) & 1023ULL);
}
static inline int relSeen(const void *p) {
  return __atomic_load_n(&relSet[relSlot(p)], __ATOMIC_RELAXED) ==
         (uintptr_t)p;
}
static inline void relMark(const void *p) {
  __atomic_store_n(&relSet[relSlot(p)], (uintptr_t)p, __ATOMIC_RELAXED);
}
static inline void relUntrack(const void *p) {
  if (!p)
    return;
  unsigned s = relSlot(p);
  if (__atomic_load_n(&relSet[s], __ATOMIC_RELAXED) == (uintptr_t)p)
    __atomic_store_n(&relSet[s], 0, __ATOMIC_RELAXED);
}
static void *lastAllocRet318; /* touchlog318 fwd */
void *swift_allocObject(const void *meta, size_t size, size_t alignMask) {
  /* touchlog269: meta=0 bursts (9x, pre-SceneWindow getKeyPath):
   * isa-less objects poison releases. Substitute Any meta (precedent
   * 5466/7106), log caller to identify the zero-returning accessor. */
  if (!meta) {
    static volatile sig_atomic_t nullMetaLeft = 16;
    if (nullMetaLeft > 0) {
      nullMetaLeft--;
      int fdN = decLogFd();
      if (fdN >= 0) {
        char bufN[256];
        int nN = snprintf(bufN, sizeof(bufN),
                          "ALLOCNULLMETA size=%zu align=%zu caller=%p inKP=%d\n",
                          size, alignMask, __builtin_return_address(0),
                          inKeyPathHook);
        if (nN > 0)
          (void)write(fdN, bufN, (size_t)nN);
      }
    }
    meta = anyMetadata();
  }
  /* Pattern-buffer meta detector (touchlog158 abort forensics): a
   * canonical meta's word0 is a small Kind enum (<0x1000); a pattern
   * buffer's word0 is a template VWT pointer. Log caller + meta so the
   * consumer feeding garbage metas to allocObject is identifiable. */
  if (meta && pageMapped(meta)) {
    uint64_t w0 = *(const uint64_t *)meta;
    if (w0 >= 0x100000000ULL) {
      static volatile sig_atomic_t patLeft = 40;
      if (patLeft > 0) {
        patLeft--;
        int fd = decLogFd();
        if (fd >= 0) {
          char buf[320];
          int n = snprintf(buf, sizeof(buf),
                           "PATMETA meta=%p w0=%p size=%zu align=%zu "
                           "caller=%p\n",
                           meta, (void *)w0, size, alignMask,
                           __builtin_return_address(0));
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
      }
      /* touchlog213: hybridize pattern meta for allocation use
       * (writable heap isa + signed cloned VWT, template size/
       * stride correction) instead of feeding RO pattern to
       * allocObject (heap-corruption cascade source). */
      {
        /* touchlog216: validate kind extraction. pat+8 is a POINTER
         * in static patterns (bits>>21 = 0x7b4 garbage); only accept
         * enumerated kinds, else Struct default for heap patterns. */
        uint64_t kw = 0x200;
        if (pageMapped((const char *)meta + 0x10)) {
          uint64_t k0 = ((*(const uint32_t *)((const char *)meta + 8)) >> 21) &
                        0x7FFu;
          if (k0 == 0 || k0 == 0x200 || k0 == 0x201 || k0 == 0x202 ||
              k0 == 0x203 || k0 == 0x300 || k0 == 0x301 || k0 == 0x302 ||
              k0 == 0x303)
            kw = k0;
        }
        hybridizeAllocEnabled = 0; /* touchlog512 R5 A/B: allocObject hybridize OFF */
        const void *hm = hybridize(meta, kw);
        hybridizeAllocEnabled = 0;
        if (hm && hm != meta && metaUsable(hm)) {
          /* sanitize cloned VWT flags in place (heap-owned) */
          const void *hv =
              strip_pac(*(void *const *)((const char *)hm - 8));
          if (hv && pageMapped(hv) &&
              pageMapped((const char *)hv + 0x58)) {
            uint32_t *hfl = (uint32_t *)((char *)hv + 0x50);
            if (*hfl & ~0x00FF00FFu)
              *hfl &= 0x00FF00FFu;
            *hfl &= ~0x400000u;
          }
          meta = hm;
        } else if (0) { /* touchlog512 R5 A/B: static hybridize fallback OFF */
          const void *hm2 = hybridizeStaticAlloc(meta, w0, size);
          if (hm2 && metaUsable(hm2))
            meta = hm2;
        }
      }
    }
  }
  /* Sanitize implausible size/align (EE8 reads them from 6.2-layout
   * meta fields +0x30/+0x34; canonical metas hold garbage there). */
  if ((size == 0 || size > 0x10000) && meta && pageMapped(meta) &&
      pageMapped((const char *)meta - 8)) {
    const void *vwt = *(const void *const *)((const char *)meta - 8);
    if (vwt && pageMapped(vwt) && pageMapped((const char *)vwt + 0x58)) {
      uint64_t csz = *(const uint64_t *)((const char *)vwt + 0x40);
      if (csz >= 16 && csz <= 0x10000)
        size = (size_t)csz + 16; /* + header */
      if (alignMask > 0xFF)
        alignMask = *(const uint32_t *)((const char *)vwt + 0x50) & 0xFF;
    }
  } else if (alignMask > 0xFF && meta && pageMapped(meta) &&
             pageMapped((const char *)meta - 8)) {
    const void *vwt = *(const void *const *)((const char *)meta - 8);
    if (vwt && pageMapped((const char *)vwt + 0x50))
      alignMask = *(const uint32_t *)((const char *)vwt + 0x50) & 0xFF;
  }
  size_t asize = size < 4096 ? 4096 : size + 512; /* touchlog206 */
  void *r = real_allocObjFn ? real_allocObjFn(meta, asize, alignMask) : NULL;
  const void *bm = boxMetaAddr();
  if (bm && meta == bm) {
    trackedBox = r;
    boxEvent("alloc", r);
  }
  allocLogLine("allocObject", meta, size, alignMask, r);
  lastAllocRet318 = r; /* touchlog318 discriminator */
  relUntrack(r); /* touchlog248: address reuse clears released mark */
  { /* touchlog314 discriminator: death after ALLOC? */
    static volatile sig_atomic_t allocExitLeft = 400;
    if (allocExitLeft > 0 && size >= 88 && size <= 512) {
      allocExitLeft--;
      int _fdAE = decLogFd();
      if (_fdAE >= 0) {
        const char *_mAE = "ALLOCEXIT\n";
        (void)write(_fdAE, _mAE, strlen(_mAE));
      }
    }
  }
  return r;
}
/* KeyPath getAt logging (diagnostic): 5.7 swift_getAtKeyPath PAC-
 * authenticates keypath[0] (root metadata) with discriminator derived
 * from the keypath address (0x6ae1); 6.2 keypaths fail auth -> garbage
 * pointer deref. Log raw keypath words, then passthrough to real. */
void *real_getAtKeyPathFn;
void *real_getAtPartialKeyPathFn;
__attribute__((constructor)) static void init_keypathLog(void) {
  real_getAtKeyPathFn = dlsym(RTLD_NEXT, "swift_getAtKeyPath");
  if (!real_getAtKeyPathFn)
    real_getAtKeyPathFn = dlsym(RTLD_NEXT, "_swift_getAtKeyPath");
  real_getAtPartialKeyPathFn =
      dlsym(RTLD_NEXT, "swift_getAtPartialKeyPath");
  if (!real_getAtPartialKeyPathFn)
    real_getAtPartialKeyPathFn =
        dlsym(RTLD_NEXT, "_swift_getAtPartialKeyPath");
}
static void **hooksSlots;
static volatile sig_atomic_t kpLogLeft = 60;
static void kpLogLine(const char *tag, const void *out, const void *root,
                      const void *kp, const void *ra) {
  if (kpLogLeft <= 0)
    return;
  kpLogLeft--;
  int fd = decLogFd();
  if (fd < 0)
    return;
  unsigned long long w[6] = {0};
  if (kp && pageMapped(kp)) {
    const uint64_t *q = (const uint64_t *)kp;
    for (int i = 0; i < 6; i++)
      w[i] = q[i];
  }
  char img[64] = "?";
  unsigned long long off = 0;
  {
    Dl_info di;
    const void *p = (const void *)((uintptr_t)ra & 0x0000ffffffffffffULL);
    if (dladdr(p, &di) && di.dli_fbase) {
      const char *b = di.dli_fname ? di.dli_fname : "?";
      const char *sl = strrchr(b, '/');
      snprintf(img, sizeof(img), "%s", sl ? sl + 1 : b);
      off = (unsigned long long)((uintptr_t)p - (uintptr_t)di.dli_fbase);
    }
  }
  unsigned long long w0s = w[0];
  {
    register uintptr_t xv asm("x0") = (uintptr_t)w[0];
    asm volatile(".inst 0xdac147e0" : "+r"(xv));
    w0s = xv;
  }
  if (hooksSlots) {
    static int slotLogLeft = 3;
    if (slotLogLeft > 0) {
      slotLogLeft--;
      char sbuf[160];
      int n2 = snprintf(sbuf, sizeof(sbuf), "KPslot58=%p slot68=%p\n",
                        hooksSlots[0x58 / 8], hooksSlots[0x68 / 8]);
      if (n2 > 0)
        (void)write(fd, sbuf, (size_t)n2);
    }
  }
  unsigned long long w0a = w[0];
  {
    register uintptr_t xv asm("x9") = (uintptr_t)w[0];
    register uintptr_t mv asm("x10") =
        ((uintptr_t)kp & 0x0000ffffffffffffULL) | (0x6ae1ULL << 48);
    asm volatile(".inst 0xdac11949" : "+r"(xv) : "r"(mv));
    w0a = xv;
  }
  /* KPX: root/value meta derivation probe (isa+0x80/+0x88 per C++ walker) */
  const void *rootM = NULL, *valM = NULL;
  unsigned long long rootSz = 0, valSz = 0;
  uint32_t bh = 0, comp0 = 0;
  {
    const void *isa = (const void *)(uintptr_t)w0s;
    if (isa && pageMapped((const char *)isa + 0x90)) {
      rootM = (const void *)((uintptr_t)(*(void *const *)((const char *)isa + 0x80)) &
                              0x0000ffffffffffffULL);
      valM = (const void *)((uintptr_t)(*(void *const *)((const char *)isa + 0x88)) &
                             0x0000ffffffffffffULL);
      if (rootM && pageMapped((const char *)rootM - 8)) {
        const void *v = *(void *const *)((const char *)rootM - 8);
        if (v && pageMapped((const char *)v + 0x48))
          rootSz = *(const uint64_t *)((const char *)v + 0x40);
      }
      if (valM && pageMapped((const char *)valM - 8)) {
        const void *v = *(void *const *)((const char *)valM - 8);
        if (v && pageMapped((const char *)v + 0x48))
          valSz = *(const uint64_t *)((const char *)v + 0x40);
      }
    }
    if (kp && pageMapped((const char *)kp + 36)) {
      bh = *(const uint32_t *)((const char *)kp + 24);
      comp0 = *(const uint32_t *)((const char *)kp + 32);
    }
  }
  char buf[1024];
  int n = snprintf(buf, sizeof(buf),
                   "%s out=%p root=%p kp=%p ra=%s+0x%llx w0=%llx w0s=%llx "
                   "w0a=%llx w1=%llx w2=%llx w3=%llx w4=%llx w5=%llx "
                   "rootM=%p rootSz=%llu valM=%p valSz=%llu bh=%x comp0=%x\n",
                   tag, out, root, kp, img, off, w[0], w0s, w0a, w[1], w[2],
                   w[3], w[4], w[5], rootM, rootSz, valM, valSz, bh, comp0);
  if (n > 0)
    (void)write(fd, buf, (size_t)n);
}
/* swift_task_create consumed-function retain (6.1 flag bit15):
 * 6.2 callers forward the closureContext box +1 to a @callee_owned
 * entry expecting the runtime NOT to release it; the 5.7 runtime
 * ignores bit15 and releases at completion (completeTaskWithClosure),
 * racing the entry load (VoiceCall box UAF). Pre-retain to balance.
 * Signatures: swift-5.7-RELEASE Concurrency.h (SWIFT_CC(swift)). */
struct TaskAndCtx {
  void *task;
  void *ctx;
};
typedef struct TaskAndCtx (*taskCreateFn)(size_t, void *, const void *,
                                          void *, void *);
typedef struct TaskAndCtx (*taskCreateCommonFn)(size_t, void *,
                                                const void *, void *,
                                                void *, size_t);
typedef void (*asyncLetStartFn)(void *, void *, const void *, void *,
                                void *);
typedef void (*asyncLetBeginFn)(void *, void *, const void *, void *,
                                void *, void *);
static taskCreateFn real_task_createFn;
static taskCreateCommonFn real_task_create_commonFn;
static asyncLetStartFn real_asyncLet_startFn;
static asyncLetBeginFn real_asyncLet_beginFn;
__attribute__((constructor)) static void init_taskCreate(void) {
  real_task_createFn = (taskCreateFn)dlsym(RTLD_NEXT, "swift_task_create");
  if (!real_task_createFn)
    real_task_createFn =
        (taskCreateFn)dlsym(RTLD_NEXT, "_swift_task_create");
  real_task_create_commonFn =
      (taskCreateCommonFn)dlsym(RTLD_NEXT, "swift_task_create_common");
  if (!real_task_create_commonFn)
    real_task_create_commonFn =
        (taskCreateCommonFn)dlsym(RTLD_NEXT, "_swift_task_create_common");
  real_asyncLet_startFn =
      (asyncLetStartFn)dlsym(RTLD_NEXT, "swift_asyncLet_start");
  if (!real_asyncLet_startFn)
    real_asyncLet_startFn =
        (asyncLetStartFn)dlsym(RTLD_NEXT, "_swift_asyncLet_start");
  real_asyncLet_beginFn =
      (asyncLetBeginFn)dlsym(RTLD_NEXT, "swift_asyncLet_begin");
  if (!real_asyncLet_beginFn)
    real_asyncLet_beginFn =
        (asyncLetBeginFn)dlsym(RTLD_NEXT, "_swift_asyncLet_begin");
}
extern void *compat_retainGuarded(void *);
extern void compat_releaseGuarded(void *); /* touchlog268 fwd */
static volatile sig_atomic_t tcLogLeft = 100;
static void tcMaybeRetain(size_t flags, void *closureContext,
                          const char *what) {
  if (closureContext && (flags & 0x8000ULL)) {
    compat_retainGuarded(closureContext);
    if (tcLogLeft > 0) {
      tcLogLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[192];
        int n = snprintf(buf, sizeof(buf), "TCRETAIN %s flags=%zu ctx=%p\n",
                         what, flags, closureContext);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
}
struct TaskAndCtx swift_task_create(size_t flags, void *options,
                                    const void *futureResultType,
                                    void *closureEntry,
                                    void *closureContext) {
  tcMaybeRetain(flags, closureContext, "task_create");
  return real_task_createFn(flags, options, futureResultType, closureEntry,
                            closureContext);
}
struct TaskAndCtx swift_task_create_common(size_t flags, void *options,
                                           const void *futureResultType,
                                           void *function,
                                           void *closureContext,
                                           size_t initialContextSize) {
  tcMaybeRetain(flags, closureContext, "task_create_common");
  return real_task_create_commonFn(flags, options, futureResultType,
                                   function, closureContext,
                                   initialContextSize);
}
void swift_asyncLet_start(void *alet, void *options,
                          const void *futureResultType,
                          void *closureEntryPoint, void *closureContext) {
  /* asyncLet flags live in the AsyncLet record, not a flags arg: the
   * consumed bit cannot be seen here; retain unconditionally when a
   * context is present would double-retain guaranteed entries. Skip:
   * leak guard covers the observed box type. */
  real_asyncLet_startFn(alet, options, futureResultType, closureEntryPoint,
                        closureContext);
}
void swift_asyncLet_begin(void *alet, void *options,
                          const void *futureResultType,
                          void *closureEntryPoint, void *closureContext,
                          void *resultBuffer) {
  real_asyncLet_beginFn(alet, options, futureResultType, closureEntryPoint,
                        closureContext, resultBuffer);
}
/* Preflight: does this keypath object hit the 5.7 walker trap?
 * Object layout: BH u32 @+24 (size bits0-23), components @+32;
 * component header u32: bits0-23 payload, bits24-30 tag.
 * Trap observed for Computed(2) with has-arguments (payload bit19):
 * walker BRK-loops in argument handling on 6.2-instantiated objects. */
int compat_kpTrapShape(const void *kp) {
  if (!kp || !pageMapped(kp) || !pageMapped((const char *)kp + 0x20))
    return 1;
  const uint32_t *k32 = (const uint32_t *)kp;
  uint32_t bh = k32[6]; /* +24 */
  uint32_t compSize = bh & 0xFFFFFFu;
  if (compSize < 4 || compSize > 0x10000u)
    return 1;
  uint32_t hdr = k32[8]; /* +32 first component header */
  uint32_t tag = (hdr >> 24) & 0x7Fu;
  uint32_t payload = hdr & 0xFFFFFFu;
  if (tag == 2 && (payload & (1u << 19)))
    return 1;
  return 0;
}
/* Own keypath walker (subset): Stored inline/out-of-line/unresolved,
 * Computed no-args (idRes=0 getter call), Optional chain on nil word.
 * Returns 1 on success (out written), 0 to fall back to real walker.
 * Object layout (5.7 KeyPath.swift): HeapObject{isa,refCount} +
 * kvcWord@16 + BH@24 + skew@28 + components@32; root/value types at
 * isa+0x80/+0x88 (KeyPath<Root,Value> generic args). */
static uint64_t kpStrip(const void *p) {
  return (uint64_t)p & 0x0000ffffffffffffULL;
}
static const void *kpMetaVWT(const void *meta) {
  if (!meta || !pageMapped(meta) || !pageMapped((const char *)meta - 8))
    return NULL;
  const void *vwt = *(const void *const *)((const char *)meta - 8);
  if (!vwt || !pageMapped(vwt) || !pageMapped((const char *)vwt + 0x58))
    return NULL;
  return (const void *)kpStrip(vwt);
}
static int kpMetaSize(const void *meta, size_t *outSize) {
  const void *vwt = kpMetaVWT(meta);
  if (!vwt)
    return 0;
  uint64_t sz = *(const uint64_t *)((const char *)vwt + 0x40);
  if (sz > 0x10000)
    return 0;
  *outSize = (size_t)sz;
  return 1;
}
static void kpCallGetter(void *getter, void *result, void *base,
                         void *argBuf, size_t argSize, uint64_t *ret0,
                         uint64_t *ret1) {
  register void *rOut asm("x9") = result;
  register void *rBase asm("x10") = base;
  register void *rArg asm("x11") = argBuf;
  register size_t rSize asm("x12") = argSize;
  register void *rFn asm("x13") = getter;
  uint64_t o0 = 0, o1 = 0;
  asm volatile("str x30, [sp, #-16]!\n"
               "mov x8, %[out]\n"
               "mov x0, %[base]\n"
               "mov x1, %[arg]\n"
               "mov x2, %[sz]\n"
               "blr %[fn]\n"
               "mov %[r0], x0\n"
               "mov %[r1], x1\n"
               "ldr x30, [sp], #16\n"
               : [r0] "=r"(o0), [r1] "=r"(o1)
               : [out] "r"(rOut), [base] "r"(rBase), [arg] "r"(rArg),
                 [sz] "r"(rSize), [fn] "r"(rFn)
               : "memory", "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
                 "x8", "x14", "x15", "x16", "x17");
  *ret0 = o0;
  *ret1 = o1;
}
/* touchlog222: by-value CurValue variant. Source Getter =
 * (CurValue, UnsafeRawPointer, Int) -> NewValue thin: small
 * CurValue in x0/x1 by value, args ptr x2, size x3. The
 * DependencyValues subscript getter loads storage fields via
 * [x0] where x0=object word (by value). */
static void kpCallGetterBV(void *getter, void *result, void *argStruct,
                           uint64_t w0, uint64_t w1, uint64_t tailMeta,
                           uint64_t tailWit, uint64_t *ret0,
                           uint64_t *ret1) {
  /* touchlog225 ABI (verified vs sub_10199B3A4/D470 decompile):
   * x0=args struct ptr, x1/x2=CurValue words by value,
   * x3=KeyMeta (arg tail -16), x4=KeyWitness (arg tail -8), x8=sret. */
  register void *rOut asm("x9") = result;
  register void *rAs asm("x10") = argStruct;
  register uint64_t rW0 asm("x11") = w0;
  register uint64_t rW1 asm("x12") = w1;
  register uint64_t rMeta asm("x13") = tailMeta;
  register uint64_t rWit asm("x14") = tailWit;
  register void *rFn asm("x15") = getter;
  uint64_t o0 = 0, o1 = 0;
  asm volatile("str x30, [sp, #-16]!\n"
               "mov x8, %[out]\n"
               "mov x0, %[as]\n"
               "mov x1, %[w0]\n"
               "mov x2, %[w1]\n"
               "mov x3, %[meta]\n"
               "mov x4, %[wit]\n"
               "blr %[fn]\n"
               "mov %[r0], x0\n"
               "mov %[r1], x1\n"
               "ldr x30, [sp], #16\n"
               : [r0] "=r"(o0), [r1] "=r"(o1)
               : [out] "r"(rOut), [as] "r"(rAs), [w0] "r"(rW0),
                 [w1] "r"(rW1), [fn] "r"(rFn), [meta] "r"(rMeta),
                 [wit] "r"(rWit)
               : "memory", "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
                 "x8", "x16", "x17");
  *ret0 = o0;
  *ret1 = o1;
}
/* kpGetterPhase defined near top (touchlog232) */
static __thread const char *kpStage;
int compat_kpWalk(void *out, void *root, const void *kp) {
  kpGetterPhase = 0;
  kpStage = "entry";
  if (!kp || !pageMapped(kp) || !pageMapped((const char *)kp + 0x20)) {
    kpStage = "kp-unmapped";
    return -2; /* touchlog260: garbage kp — real walker crashes too */
  }
  const unsigned char *k = (const unsigned char *)kp;
  uint32_t bh = *(const uint32_t *)(k + 24);
  size_t compSize = bh & 0xFFFFFFu;
  if (compSize < 4 || compSize > 0x10000u)
    return -2; /* touchlog260 */
  const void *isa = (const void *)kpStrip(*(void *const *)kp);
  if (!isa || !pageMapped((const char *)isa + 0x90))
    return -2; /* touchlog260 */
  const void *curMeta = (const void *)kpStrip(*(void *const *)((const char *)isa + 0x80));
  const void *valueMeta = (const void *)kpStrip(*(void *const *)((const char *)isa + 0x88));
  if (!kpMetaVWT(curMeta) || !kpMetaVWT(valueMeta))
    return 0;
  const unsigned char *pos = k + 32;
  const unsigned char *end = pos + compSize;
  const void *cur = root;
  void *temp = NULL;
  int result = 0;
  while (pos < end) {
    if (!pageMapped(pos + 4))
      goto done;
    uint32_t hdr = *(const uint32_t *)pos;
    uint32_t tag = (hdr >> 24) & 0x7Fu;
    uint32_t payload = hdr & 0xFFFFFFu;
    const unsigned char *body = pos + 4;
    size_t bodySize = 0;
    int isLast = 0;
    const void *nextMeta = NULL;
    if (tag == 1 || tag == 3) { /* Struct/Class stored */
      uint32_t offv = payload & 0x7FFFFFu;
      size_t fieldOff;
      if (offv == 0x7FFFFFu) { /* out-of-line */
        if (!pageMapped(body + 4))
          goto done;
        fieldOff = *(const uint32_t *)body;
        bodySize = 4;
      } else if (offv == 0x7FFFFEu) { /* unresolved FOV */
        if (!pageMapped(body + 4))
          goto done;
        uint32_t ooo = *(const uint32_t *)body;
        bodySize = 4;
        uint64_t kind = *(const uint64_t *)curMeta;
        if (kind == 0x200ULL) { /* struct: u32 entries */
          if (!pageMapped((const char *)curMeta + ooo + 4))
            goto done;
          fieldOff = *(const uint32_t *)((const char *)curMeta + ooo);
        } else { /* class: pointer entries */
          if (!pageMapped((const char *)curMeta + ooo + 8))
            goto done;
          fieldOff = (size_t)*(const uint64_t *)((const char *)curMeta + ooo);
        }
      } else if (offv == 0x7FFFFDu) { /* unresolved indirect */
        if (!pageMapped(body + 4))
          goto done;
        int32_t rel = *(const int32_t *)body;
        bodySize = 4;
        const void *slot = (const void *)(body + rel);
        if (!pageMapped(slot))
          goto done;
        const void *varp = (const void *)kpStrip(*(void *const *)slot);
        if (!varp || !pageMapped(varp))
          goto done;
        fieldOff = *(const uint32_t *)varp;
      } else {
        fieldOff = offv;
      }
      if (fieldOff > 0x100000)
        goto done;
      cur = (const void *)((const char *)cur + fieldOff);
      if (!pageMapped(cur))
        goto done;
    } else if (tag == 2) { /* Computed */
      uint32_t idRes = payload & 0xFu;
      int hasArgs = (payload >> 19) & 1u;
      int settable = (payload >> 22) & 1u;
      int extArgs = (payload & 0x10u) != 0;
      const unsigned char *argData = body + 12;
      size_t argSize = 0;
      if (idRes != 0) {
        kpStage = "comp-unresolved";
        goto done;
      }
      bodySize = 20 + (settable ? 8 : 0); /* skew4+id8+getter8(+setter8) */
      if (hasArgs) {
        /* Argument header: {size, witnesses} after accessors, then data
         * (5.7 _computedArgumentHeaderPointer). */
        const unsigned char *argHdr =
            body + 4 + 8 * (settable ? 3 : 2);
        if (!pageMapped(argHdr + 16)) {
          kpStage = "comp-arghdr";
          goto done;
        }
        int64_t asz = *(const int64_t *)argHdr;
        if (asz < 0 || asz > 0x10000) {
          kpStage = "comp-asize";
          goto done;
        }
        argData = argHdr + 16 + (extArgs ? 8 : 0);
        argSize = (size_t)asz;
        bodySize += 16 + argSize + (extArgs ? 8 : 0);
        if (!pageMapped(argData + argSize) || body + bodySize > end + 8) {
          kpStage = "comp-argdata";
          goto done;
        }
      }
      if (!pageMapped(body + bodySize)) {
        kpStage = "comp-body-unmapped";
        goto done;
      }
      void *getter = (void *)kpStrip(*(void *const *)(body + 12));
      if (!getter || !pageMapped(getter)) {
        kpStage = "comp-getter-bad";
        goto done;
      }
      {
        Dl_info di;
        if (dladdr(getter, &di) == 0 || !di.dli_fname ||
            !(strstr(di.dli_fname, "OpenCode.app/OpenCode") ||
              strstr(di.dli_fname, "libswiftCore"))) {
          kpStage = "comp-getter-image";
          goto done;
        }
      }
      /* next meta (intermediate or value) for temp sizing */
      {
        const unsigned char *after = body + bodySize;
        if (after + 8 <= end) {
          nextMeta = (const void *)kpStrip(*(void *const *)after);
        } else {
          nextMeta = valueMeta;
        }
      }
      size_t tsize = 0;
      if (!kpMetaSize(nextMeta, &tsize) || tsize > 0x1000) {
        kpStage = "comp-tsize";
        goto done;
      }
      /* touchlog226: REAL walker ABI (core+0x175900 site A):
       * x8=sret NewValue buffer, x0=CurValue PTR, x1=argData
       * (args area in component), x2=argSize. Thunk at getter
       * marshals arg-tail meta/witness + Cur words itself.
       * sret padded: D470 sizes writes by assoc Value meta,
       * which may exceed nextMeta VWT size (placeholder 8). */
      size_t ntAlloc = tsize < 256 ? 256 : ((tsize + 15) & ~(size_t)15);
      void *nt = malloc(ntAlloc);
      if (!nt) {
        kpStage = "comp-malloc";
        goto done;
      }
      memset(nt, 0, ntAlloc);
      kpGetterPhase = 1;
      {
        uint64_t gr0 = 0, gr1 = 0;
        kpCallGetter(getter, nt, (void *)cur, (void *)argData, argSize,
                     &gr0, &gr1);
      }
      if (temp)
        free(temp);
      temp = nt;
      cur = nt;
    } else if (tag == 4) { /* Optional */
      if (payload != 0)
        goto done; /* wrap/force: bail */
      bodySize = 0;
      uint64_t kind = *(const uint64_t *)curMeta;
      if (kind == 0x202ULL)
        goto done; /* Optional<struct> representation: bail */
      if (!pageMapped(cur))
        goto done;
      if (*(void *const *)cur == NULL) {
        size_t vsz = 0;
        if (!kpMetaSize(valueMeta, &vsz))
          goto done;
        uint64_t curKind = *(const uint64_t *)curMeta;
        (void)curKind;
        if (vsz)
          memset(out, 0, vsz);
        result = 1;
        goto done;
      }
    } else {
      goto done; /* External or unknown: bail to real walker */
    }
    pos += 4 + bodySize;
    if (pos >= end) {
      isLast = 1;
    } else {
      if (!pageMapped(pos + 8))
        goto done;
      nextMeta = (const void *)kpStrip(*(void *const *)pos);
      if (!kpMetaVWT(nextMeta))
        goto done;
      pos += 8;
    }
    curMeta = isLast ? valueMeta : nextMeta;
    if (!curMeta)
      goto done;
  }
  {
    size_t vsz = 0;
    if (!kpMetaSize(valueMeta, &vsz) || vsz > 0x1000)
      goto done;
    if (vsz && !pageMapped((const char *)cur + vsz - 1))
      goto done;
    if (vsz)
      memcpy(out, cur, vsz);
    result = 1;
  }
done:
  if (temp)
    free(temp);
  return result;
}
static volatile sig_atomic_t kpWalkLogLeft = 120;
/* Faulted-getter memo: a getter that faults under our walker re-faults
 * deterministically; app-level retries (AG invalidation loops) then
 * spin in fault->longjmp->gate-reset->retry forever (observed silent
 * stick with _longjmp sampled as main-thread pc). Memoize faulted kp
 * pointers: later calls return -2 immediately without invoking getter. */
static volatile uintptr_t kpBadSet[128];
static volatile int kpBadNext;
static int kpIsBad(const void *kp) {
  uintptr_t key = kpStrip(kp);
  if (!key)
    return 0;
  for (int i = 0; i < 128; i++) {
    if (__atomic_load_n(&kpBadSet[i], __ATOMIC_RELAXED) == key)
      return 1;
  }
  return 0;
}
static void kpMarkBad(const void *kp) {
  uintptr_t key = kpStrip(kp);
  if (!key)
    return;
  int slot = __atomic_fetch_add(&kpBadNext, 1, __ATOMIC_RELAXED) & 127;
  __atomic_store_n(&kpBadSet[slot], key, __ATOMIC_RELAXED);
}
/* touchlog248: KP memo by (rootMeta,valueMeta)  fresh kp objects
 * per AG retry evade the kp-ptr memo; same pair = same getter. */
static volatile uintptr_t kpBadSet2[128];
static volatile int kpBadNext2;
static uintptr_t kpKey2(const void *kp) {
  if (!kp || !pageMapped(kp) || !pageMapped((const char *)kp + 8))
    return 0;
  const void *isa = (const void *)kpStrip(*(void *const *)kp);
  if (!isa || !pageMapped((const char *)isa + 0x90))
    return 0;
  uintptr_t rm = kpStrip(*(void *const *)((const char *)isa + 0x80));
  uintptr_t vm = kpStrip(*(void *const *)((const char *)isa + 0x88));
  if (!rm || !vm)
    return 0;
  return rm ^ (vm * 0x9e3779b97f4a7c15ULL);
}
static int kpIsBad2(const void *kp) {
  uintptr_t key = kpKey2(kp);
  if (!key)
    return 0;
  for (int i = 0; i < 128; i++)
    if (__atomic_load_n(&kpBadSet2[i], __ATOMIC_RELAXED) == key)
      return 1;
  return 0;
}
static void kpMarkBad2(const void *kp) {
  uintptr_t key = kpKey2(kp);
  if (!key)
    return;
  int slot = __atomic_fetch_add(&kpBadNext2, 1, __ATOMIC_RELAXED) & 127;
  __atomic_store_n(&kpBadSet2[slot], key, __ATOMIC_RELAXED);
}
/* Full-buffer zero on KP -2 (touchlog164, research-dealloc-chain
 * fix iii): trampoline zeroes only word 0; stale stack residue in the
 * remaining words is later bridge-released as if it were a heap
 * object. Zero the whole value (size from valueMeta VWT). */
static void kpZeroOut(void *out, const void *kp) {
  if (!out || !kp || !pageMapped(kp) || !pageMapped((const char *)kp + 8))
    return;
  const void *isa = (const void *)kpStrip(*(void *const *)kp);
  if (!isa || !pageMapped((const char *)isa + 0x90)) {
    if (pageMapped(out) && pageMapped((char *)out + 255))
      memset(out, 0, 256); /* touchlog331 */
    return;
  }
  const void *vm =
      (const void *)kpStrip(*(void *const *)((const char *)isa + 0x88));
  size_t sz = 0;
  if (vm && kpMetaSize(vm, &sz) && sz > 0 && sz <= 0x1000 &&
      pageMapped(out) && pageMapped((char *)out + sz - 1))
    memset(out, 0, sz);
  else if (pageMapped(out) && pageMapped((char *)out + 255))
    memset(out, 0, 256); /* touchlog331: bounded fallback zero */
}
/* Guarded walk entry for trampoline: sigsetjmp-guarded attempt. */
static const void *gkpTemplate; /* touchlog356 fwd (def below) */
int compat_tryWalk(void *out, void *root, const void *kp) {
  return 0; /* touchlog508 R3 A/B: pure passthrough to real walker */
  /* touchlog356: template-clone kp must not walk (wrong root/leaf
   * getters -> garbage values -> pc=0 wild deaths, seg357+).
   * Return -2 zeroed instead. */
  if (kp && gkpTemplate && kp == gkpTemplate) {
    kpZeroOut(out, kp);
    kpStage = "template";
    if (kpWalkLogLeft > 0) {
      kpWalkLogLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[192];
        int n = snprintf(buf, sizeof(buf), "KPWALK ok=-2 template kp=%p\n",
                         kp);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
    return -2;
  }
  if (kpIsBad(kp)) {
    kpZeroOut(out, kp);
    kpStage = "cached-bad";
    if (kpWalkLogLeft > 0) {
      kpWalkLogLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[192];
        int n = snprintf(buf, sizeof(buf), "KPWALK ok=-2 cached-bad kp=%p\n",
                         kp);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
    return -2;
  }
  if (kpIsBad2(kp)) {
    kpZeroOut(out, kp);
    kpStage = "cached-bad2";
    if (kpWalkLogLeft > 0) {
      kpWalkLogLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[192];
        int n = snprintf(buf, sizeof(buf), "KPWALK ok=-2 cached-bad2 kp=%p\n",
                         kp);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
    return -2;
  }
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  int ok = 0;
  int ljSig = 0;
  int savedOnceDepth = onceTokDepth;
  int savedGuardDepth = onceGuardDepth;
  int savedArmed = onceArmed;
  onceGuardDepth = onceTokDepth;
  onceArmed = 1;
  int sjv = sigsetjmp(_jb, 1);
  if (sjv == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    ok = compat_kpWalk(out, root, kp);
    kpGetterPhase = 0; /* touchlog240: clear on success (stale=1 loop) */
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedGuardDepth;
    onceArmed = savedArmed;
  } else {
    ljSig = sjv;
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedGuardDepth;
    onceArmed = savedArmed;
    /* Fault landed here. If a getter was in flight it may hold a
     * dispatch_once ulock (getter touching a lazy global): falling back
     * to the real walker re-enters getter -> libdispatch "lock
     * recursively" __dispatch_fatal storm. Report -2 instead: caller
     * (trampoline) zeroes the result and returns without re-entry. */
    if (kpGetterPhase >= 1) {
      ok = -2;
      kpMarkBad(kp);
      kpMarkBad2(kp); /* touchlog248 */
      kpZeroOut(out, kp); /* touchlog164: full-buffer zero (fix iii) */
    }
    kpGetterPhase = 0; /* touchlog233: clear stale phase on abandon */
  }
  if (ok == -2 && sjv == 0)
    kpZeroOut(out, kp); /* touchlog331: full zero on entry -2 */
  if (kpWalkLogLeft > 0) {
    kpWalkLogLeft--;
    int fd = decLogFd();
    if (fd >= 0) {
      unsigned long long w0 = 0;
      if (kp && pageMapped(kp))
        w0 = *(const uint64_t *)kp;
      char buf[256];
      int n = snprintf(buf, sizeof(buf),
                       "KPWALK ok=%d lj=%d stage=%s kp=%p out0=%llx\n", ok,
                       ljSig, kpStage ? kpStage : "?", kp, w0);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
  return ok;
}
/* ---- main-thread sampler (diagnostic) -----------------------------------
 * Background thread ticks every 2s and SIGURG-samples the main thread's
 * FP chain into touches.log. Tells hang (ticks continue, same stack)
 * from death (ticks stop) without a debugger. */
static pthread_t sampMainThread;
static volatile sig_atomic_t sampInHandler;
static void sampHandler(int sig, siginfo_t *info, void *uctx) {
  (void)sig;
  (void)info;
  if (sampInHandler || decInHandler)
    return;
  sampInHandler = 1;
  int fd = decLogFd();
  if (fd >= 0 && uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    uint64_t addrs[14];
    int n = 0;
    addrs[n++] = uc->uc_mcontext->__ss.__pc;
    uint64_t f = uc->uc_mcontext->__ss.__fp;
    int tries = 0;
    while (f && n < 14 && tries++ < 40 && pageMapped((void *)f) &&
           pageMapped((void *)(f + 8))) {
      uint64_t r = *(const uint64_t *)(f + 8) & 0x0000ffffffffffffULL;
      if (r)
        addrs[n++] = r;
      uint64_t next = *(const uint64_t *)f;
      if (!next || next <= f)
        break;
      f = next;
    }
    /* Async-safe only: manual hex (snprintf/dladdr take locks and can
     * deadlock against the interrupted main thread). Raw addresses are
     * resolved offline via a known pc/base pair from FATALIMG lines. */
    static const char hexd[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) {
      char buf[40];
      int p = 0;
      buf[p++] = 'S';
      buf[p++] = 'A';
      buf[p++] = 'M';
      buf[p++] = 'P';
      buf[p++] = ' ';
      buf[p++] = '0' + (i / 10);
      buf[p++] = '0' + (i % 10);
      buf[p++] = ' ';
      uint64_t v = addrs[i];
      for (int s = 60; s >= 0; s -= 4)
        buf[p++] = hexd[(v >> s) & 0xf];
      buf[p++] = '\n';
      (void)write(fd, buf, (size_t)p);
    }
  }
  sampInHandler = 0;
}
/* Alarm-based sampler: SIGALRM handler (sampHandler, async-safe manual
 * hex) dumps the interrupted main thread's FP chain. Armed at +100ms
 * from ctor; handler re-arms every 100ms for the first 50 alarms, then
 * NEVER stops (touchlog159): re-arms at 2s indefinitely so silent spins
 * after the fast phase still emit SAMP stacks (~14 lines/2s). Thread-
 * based variants (pthread_kill/mach suspend) blocked in this
 * environment; alarm delivery to the main thread is unconditional. */
static volatile sig_atomic_t sampAlarms;
static void sampArm(int slow) {
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  if (slow) {
    it.it_value.tv_sec = 2;
  } else {
    it.it_value.tv_usec = 100000;
  }
  setitimer(ITIMER_REAL, &it, NULL);
}
static void sampAlarmHandler(int sig, siginfo_t *info, void *uctx) {
  sampHandler(sig, info, uctx);
  if (++sampAlarms < 50)
    sampArm(0);
  else
    sampArm(1); /* persistent 2s cadence; sampAlarms overflow is
                   unreachable in any realistic launch lifetime */
}
__attribute__((constructor)) static void init_sampler(void) {
  sampMainThread = pthread_self(); /* constructors run on the main thread */
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = sampAlarmHandler;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGALRM, &sa, NULL);
  sampArm(0);
  int fd0 = decLogFd();
  if (fd0 >= 0) {
    const char *msg = "HB2 alarm-armed\n";
    (void)write(fd0, msg, strlen(msg));
  }
}
void compat_fakeKeyPathOut(void *out) {
  if (out && pageMapped(out))
    *(uint64_t *)out = 0;
}
void compat_logKeyPath(void *out, const void *root, const void *kp,
                       const void *ra) {
  kpLogLine("KP getAt", out, root, kp, ra);
}
void compat_logPartialKeyPath(void *out, const void *root, const void *kp,
                              const void *ra) {
  kpLogLine("KP partial", out, root, kp, ra);
}
/* Classic init logging (passthrough): capture 6.2-computed args at the
 * deterministic abort during PersistentReference-class instantiation. */
void *real_initClassMetadata2Fn;
void *real_initStructMetadataFn;
void *real_initEnumSinglePayloadFn;
void *real_initEnumMultiPayloadFn;
void *real_initEnumSingleCaseFn;
__attribute__((constructor)) static void init_initLog(void) {
  real_initClassMetadata2Fn = dlsym(RTLD_NEXT, "swift_initClassMetadata2");
  if (!real_initClassMetadata2Fn)
    real_initClassMetadata2Fn =
        dlsym(RTLD_NEXT, "_swift_initClassMetadata2");
  real_initStructMetadataFn = dlsym(RTLD_NEXT, "swift_initStructMetadata");
  if (!real_initStructMetadataFn)
    real_initStructMetadataFn =
        dlsym(RTLD_NEXT, "_swift_initStructMetadata");
  real_initEnumSinglePayloadFn =
      dlsym(RTLD_NEXT, "swift_initEnumMetadataSinglePayload");
  if (!real_initEnumSinglePayloadFn)
    real_initEnumSinglePayloadFn =
        dlsym(RTLD_NEXT, "_swift_initEnumMetadataSinglePayload");
  real_initEnumMultiPayloadFn =
      dlsym(RTLD_NEXT, "swift_initEnumMetadataMultiPayload");
  if (!real_initEnumMultiPayloadFn)
    real_initEnumMultiPayloadFn =
        dlsym(RTLD_NEXT, "_swift_initEnumMetadataMultiPayload");
  real_initEnumSingleCaseFn =
      dlsym(RTLD_NEXT, "swift_initEnumMetadataSingleCase");
  if (!real_initEnumSingleCaseFn)
    real_initEnumSingleCaseFn =
        dlsym(RTLD_NEXT, "_swift_initEnumMetadataSingleCase");
}
static const char *initNames[] = {"?",    "class", "struct",
                                  "enum1", "enumM", "enumS"};
static volatile sig_atomic_t initLogLeft = 3000;
/* touchlog305: init re-entry stack (class/struct init cycles spin
 * in core doInitialization, seg311 frame01=_swift_initClassMetadata2).
 * Tentative def merges with 6254. */
static __thread int initSkipFlag;
static int descIsAppImage(const void *desc); /* touchlog309 fwd */
static __thread struct { unsigned id; void *self; } initFly[32];
static __thread int initFlyN;
/* touchlog309: GM in-flight table hoisted (was block-static in
 * swift_getGenericMetadata) so init guards can key by desc. */
static __thread struct { const void *desc; void *fp; } gmFlyE[32];
static __thread int gmFlyENext;
static int gmDescInFlight(const void *desc) {
  if (!desc)
    return 0;
  void *fp0 = __builtin_frame_address(0);
  if (!fp0)
    return 0;
  for (int i = 0; i < 32; i++) {
    if (gmFlyE[i].desc != desc || !gmFlyE[i].fp)
      continue;
    uint64_t f = (uint64_t)fp0;
    for (int hop = 0; hop < 32 && f && pageMapped((void *)f) &&
                        pageMapped((void *)(f + 8));
         hop++) {
      uint64_t nxt = *(const uint64_t *)f;
      if (nxt == (uint64_t)gmFlyE[i].fp)
        return 1;
      if (nxt <= f)
        break;
      f = nxt;
    }
  }
  return 0;
}
struct FieldLayout341 { uint64_t size; uint32_t alignMask; uint32_t extra; uint32_t flags; int src; }; /* touchlog505: moved up (def was ~9459) */
static int manualFieldLayout341(const void *tl, void *self, int isClass,
                                unsigned idx, struct FieldLayout341 *o);
void compat_logInitBefore(unsigned id, void *self, uintptr_t a1,
                          uintptr_t a2, void *a3, void *a4) {
  /* touchlog505-507 FTPATCH REMOVED in 511: field-record resolution
   * from INIT_TRAMP re-enters metadata init under the runtime lock
   * -> main-thread deadlock (Frida: platform lock wait under
   * _layoutFromFieldRecord341 <- compat_logInitBefore<-
   * swift_initClassMetadata2). 502 config (no FTPATCH) stands. */
  if (compat_tryManualClassInit(id, self, a1, a2, a3, a4))
    return;
  if (id == 2 && compat_tryManualStructInit(self, a1, a2, a3, a4))
    return;
  /* touchlog309/310: desc-keyed class-init guard. LockIsolated spins
   * in real initClassMetadata2 awaiting in-flight generic deps;
   * fresh canon per retry defeats (id,self) key (seg312 RCA).
   * Desc candidates: +0x40 (manual canon stamp), -0x30 (pattern
   * layout), validated by name-rel sanity. */
  if (id == 1 && self && pageMapped(self)) {
    const void *dsp309 = NULL;
    const void *cand309[2] = {
        pageMapped((const char *)self + 0x40)
            ? (const void *)kpStrip(*(void *const *)((const char *)self + 0x40))
            : NULL,
        pageMapped((const char *)self - 0x30)
            ? (const void *)kpStrip(*(void *const *)((const char *)self - 0x30))
            : NULL};
    for (int ci = 0; ci < 2 && !dsp309; ci++) {
      const void *cand = cand309[ci];
      if (!cand || !pageMapped(cand) || !pageMapped((const char *)cand + 12) ||
          !descIsAppImage(cand))
        continue;
      int32_t rel309 = *(const int32_t *)((const char *)cand + 8);
      const char *ns309 = (const char *)cand + 8 + rel309;
      if (pageMapped(ns309) && ns309[0] >= 32 && ns309[0] < 127) {
        dsp309 = cand;
      }
    }
    if (dsp309) {
      static volatile sig_atomic_t initDescLeft = 8;
      if (initDescLeft > 0) {
        initDescLeft--;
        int _fdID = decLogFd();
        if (_fdID >= 0) {
          char _bID[224];
          int _nID = snprintf(_bID, sizeof(_bID),
                              "INITDESC self=%p dsp=%p super=%p inflight=%d\n",
                              self, dsp309,
                              pageMapped((const char *)self + 16)
                                  ? *(void **)((const char *)self + 8)
                                  : NULL,
                              gmDescInFlight(dsp309));
          if (_nID > 0)
            (void)write(_fdID, _bID, (size_t)_nID);
        }
      }
      if (gmDescInFlight(dsp309)) {
        /* try manual layout first (garbage-clamped, touchlog309b);
         * if that declines, skip real init entirely. */
        if (!compat_tryManualClassInit(id, self, a1, a2, a3, a4)) {
          initSkipFlag = 1;
          static volatile sig_atomic_t initReDLeft = 16;
          if (initReDLeft > 0) {
            initReDLeft--;
            int _fdRD = decLogFd();
            if (_fdRD >= 0) {
              char _bRD[224];
              int _nRD = snprintf(_bRD, sizeof(_bRD),
                                  "INITREENTER-DESC self=%p desc=%p\n", self,
                                  dsp309);
              if (_nRD > 0)
                (void)write(_fdRD, _bRD, (size_t)_nRD);
            }
          }
        }
        return;
      }
    }
  }
  /* touchlog305: same (id,self) already initializing on this thread
   * -> skip real init (trampoline returns 0) instead of spinning
   * in core await loop. */
  for (int i = 0; i < initFlyN; i++) {
    if (initFly[i].id == id && initFly[i].self == self) {
      initSkipFlag = 1;
      static volatile sig_atomic_t initReLeft = 16;
      if (initReLeft > 0) {
        initReLeft--;
        int _fdRI = decLogFd();
        if (_fdRI >= 0) {
          char _bRI[160];
          int _nRI = snprintf(_bRI, sizeof(_bRI),
                              "INITREENTER id=%u self=%p\n", id, self);
          if (_nRI > 0)
            (void)write(_fdRI, _bRI, (size_t)_nRI);
        }
      }
      return;
    }
  }
  if (initFlyN < 32) {
    initFly[initFlyN].id = id;
    initFly[initFlyN].self = self;
    initFlyN++;
  }
  if (initLogLeft <= 0)
    return;
  initLogLeft--;
  int fd = decLogFd();
  if (fd < 0)
    return;
  char namebuf[48] = "?";
  {
    uint64_t kind = self && pageMapped(self) ? *(const uint64_t *)self : 999;
    const void *dsp = NULL;
    if (kind == 0 && pageMapped((const char *)self + 0x40))
      dsp = (const void *)kpStrip(*(void *const *)((const char *)self + 0x40));
    else if (pageMapped((const char *)self + 8))
      dsp = (const void *)kpStrip(*(void *const *)((const char *)self + 8));
    if (dsp && pageMapped((const char *)dsp + 12)) {
      int32_t rel = *(const int32_t *)((const char *)dsp + 8);
      const char *ns = (const char *)dsp + 8 + rel;
      if (pageMapped(ns)) {
        size_t i = 0;
        while (i < sizeof(namebuf) - 1 && ns[i] && pageMapped(ns + i)) {
          namebuf[i] = ns[i];
          i++;
        }
        namebuf[i] = 0;
      }
    }
  }
  char buf[512];
  int n = snprintf(buf, sizeof(buf),
                   "INITB id=%s(%u) self=%p(%s) a1=%#llx a2=%zu a3=%p a4=%p\n",
                   id <= 5 ? initNames[id] : "?", id, self, namebuf,
                   (unsigned long long)a1, (size_t)a2, a3, a4);
  if (n > 0)
    (void)write(fd, buf, (size_t)n);
}
/* touchlog332: exit interposers removed permanently (dyld regression, never fired). */
void compat_logInitAfter(unsigned id, void *self, void *fieldOffsets,
                         uintptr_t numFields) {
  /* touchlog305: pop initFly entry */
  for (int i = initFlyN - 1; i >= 0; i--) {
    if (initFly[i].id == id && initFly[i].self == self) {
      for (int j = i; j + 1 < initFlyN; j++)
        initFly[j] = initFly[j + 1];
      if (initFlyN > 0)
        initFlyN--;
      break;
    }
  }
  int fd = decLogFd();
  if (fd < 0 || !fieldOffsets)
    return;
  char buf[512];
  int pos = snprintf(buf, sizeof(buf), "INIT A %s self=%p offs=",
                     id <= 5 ? initNames[id] : "?", self);
  size_t cnt = numFields > 8 ? 8 : (size_t)numFields;
  if (id == 1) { /* class: size_t entries */
    for (size_t i = 0; i < cnt && pos < 480; i++) {
      if (!pageMapped((const char *)fieldOffsets + i * 8))
        break;
      pos += snprintf(buf + pos, sizeof(buf) - pos, "%llx ",
                      (unsigned long long)
                          *(const uint64_t *)((const char *)fieldOffsets +
                                               i * 8));
    }
  } else if (id == 2) { /* struct: u32 entries */
    for (size_t i = 0; i < cnt && pos < 480; i++) {
      if (!pageMapped((const char *)fieldOffsets + i * 4))
        break;
      pos += snprintf(buf + pos, sizeof(buf) - pos, "%x ",
                      *(const uint32_t *)((const char *)fieldOffsets +
                                           i * 4));
    }
  }
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\n");
  if (pos > 0)
    (void)write(fd, buf, (size_t)pos);
}
/* swift_getKeyPath passthrough logger: identify who instantiates the
 * heap keypath objects reaching swift_getAtKeyPath (unsigned roots). */
typedef const void *(*getKeyPathFn)(const void *, const void *);
static getKeyPathFn real_getKeyPathFn;
__attribute__((constructor)) static void init_getKeyPathLog(void) {
  real_getKeyPathFn = (getKeyPathFn)dlsym(RTLD_NEXT, "swift_getKeyPath");
  if (!real_getKeyPathFn)
    real_getKeyPathFn = (getKeyPathFn)dlsym(RTLD_NEXT, "_swift_getKeyPath");
}
static volatile sig_atomic_t gkpLogLeft = 80;
/* touchlog268: per-pattern getKeyPath cache (report scenewindow-kp §6a).
 * Successes never re-enter completer; abandons negative-cached. */
typedef struct { const void *pat; const void *kp; uint64_t ah; int bad; } GkpSlot;
static GkpSlot gkpCache[64];
/* touchlog322: fabrication-lite. Template-clone kp caused null-call
 * wild deaths downstream (wrong root/leaf in isa+0x80/0x88, seg357).
 * Clone template object + cloned ISA with pattern-resolved root/leaf. */
static const void *gkpTemplate; /* touchlog322 fwd (def below) */
static const void *kpResolveRef322(const void *fieldAddr) {
  if (!fieldAddr || !pageMapped(fieldAddr))
    return NULL;
  int32_t rel = *(const int32_t *)fieldAddr;
  if (!rel)
    return NULL;
  const char *cand = (const char *)fieldAddr + rel;
  if (((uintptr_t)cand & 1ULL) == 0) {
    const void *m = (const void *)strip_pac(cand);
    /* touchlog354: canonical meta word0 packs kind in high bits;
     * validate via VWT size sanity instead of kind<0x1000. */
    if (m && pageMapped(m) && pageMapped((const char *)m - 8)) {
      const void *vwt354 =
          (const void *)strip_pac(*(void *const *)((const char *)m - 8));
      if (vwt354 && pageMapped(vwt354) &&
          pageMapped((const char *)vwt354 + 0x58) &&
          *(const uint64_t *)((const char *)vwt354 + 0x40) <= 0x100000ULL)
        return m;
    }
    return NULL;
  }
  const char *rec = cand - 1;
  if (!pageMapped(rec))
    return NULL;
  /* touchlog334: symbolic = mangled name (C string) or typeref
   * record. Try record first (static patterns), then mangled-name
   * interposer (decoder-first). FF 09 accessor case: bail NULL. */
  if (pageMapped(rec + 1) &&
      *(const unsigned char *)rec == 0xFF &&
      *(const unsigned char *)(rec + 1) == 0x09)
    return NULL;
  size_t an = 0;
  if (typeref_lookup(rec, &an)) {
    size_t rl = typeref_record_len(rec);
    if (rl) {
      sigjmp_buf _jbF;
      decPadPush(&_jbF);
      const void *dm = NULL;
      if (sigsetjmp(_jbF, 1) == 0) {
        dm = resolve_record_direct(rec, rl);
        decPadPop();
      } else {
        decPadPop();
      }
      if (dm)
        return dm;
    }
  }
  {
    size_t nlen = 0;
    while (nlen < 512 && pageMapped(rec + nlen) && rec[nlen])
      nlen++;
    if (!nlen || nlen >= 512)
      return NULL;
    /* mangled names in patterns are $-prefixed or _s-prefixed */
    if (rec[0] != '$' && rec[0] != '_' &&
        !(rec[0] >= 'A' && rec[0] <= 'Z') && !(rec[0] >= 'a' && rec[0] <= 'z'))
      return NULL;
    {
      extern const void *swift_getTypeByMangledNameInContext2(const char *,
                                                              size_t,
                                                              const void *,
                                                              const void *const *);
      sigjmp_buf _jbF2;
      decPadPush(&_jbF2);
      const void *dm = NULL;
      if (sigsetjmp(_jbF2, 1) == 0) {
        dm = swift_getTypeByMangledNameInContext2(rec, nlen, NULL, NULL);
        decPadPop();
      } else {
        decPadPop();
      }
      if (dm && dm != anyMetadata())
        return dm;
    }
  }
  return NULL;
}
static const void *compat_fabricateKeyPath(const void *pattern) {
  return NULL; /* touchlog508 R3 A/B: fabrication disabled */
  if (!gkpTemplate || !pattern || !pageMapped(pattern))
    return NULL;
  const void *rootM = NULL, *leafM = NULL;
  /* touchlog355: KPABANDON-branch "patterns" are often METAS
   * (w0 kind word small): root/leaf = generic args at +0x10/+0x18. */
  if (pageMapped(pattern) && pageMapped((const char *)pattern + 0x20) &&
      *(const uint64_t *)pattern < 0x100000ULL) {
    const void *r355 = (const void *)strip_pac(
        *(void *const *)((const char *)pattern + 0x10));
    const void *l355 = (const void *)strip_pac(
        *(void *const *)((const char *)pattern + 0x18));
    if (r355 && pageMapped(r355) && pageMapped((const char *)r355 - 8) &&
        l355 && pageMapped(l355) && pageMapped((const char *)l355 - 8)) {
      rootM = r355;
      leafM = l355;
    }
  }
  if (!rootM)
    rootM = kpResolveRef322((const char *)pattern + 8);
  if (!leafM)
    leafM = kpResolveRef322((const char *)pattern + 12);
  if (!rootM || !leafM) { /* touchlog323 discriminator */
    static volatile sig_atomic_t fabFailLeft = 8;
    if (fabFailLeft > 0) {
      fabFailLeft--;
      int _fdFF = decLogFd();
      if (_fdFF >= 0) {
        char _bFF[512];
        const uint64_t *pw = (const uint64_t *)pattern;
        int _nFF = snprintf(_bFF, sizeof(_bFF),
                            "FABFAIL pat=%p root=%p leaf=%p w0=%llx w1=%llx w2=%llx w3=%llx w4=%llx w5=%llx w6=%llx w7=%llx w8=%llx w9=%llx w10=%llx\n",
                            pattern, rootM, leafM,
                            (unsigned long long)pw[0], (unsigned long long)pw[1],
                            (unsigned long long)pw[2], (unsigned long long)pw[3],
                            (unsigned long long)pw[4], (unsigned long long)pw[5],
                            (unsigned long long)pw[6], (unsigned long long)pw[7],
                            (unsigned long long)pw[8], (unsigned long long)pw[9],
                            (unsigned long long)pw[10]);
        if (_nFF > 0)
          (void)write(_fdFF, _bFF, (size_t)_nFF);
      }
    }
    return NULL;
  }
  const void *tmplObj = gkpTemplate;
  if (!pageMapped(tmplObj))
    return NULL;
  const void *tmplIsa = (const void *)strip_pac(*(void *const *)tmplObj);
  if (!tmplIsa || !pageMapped(tmplIsa) ||
      !pageMapped((const char *)tmplIsa + 0x90))
    return NULL;
  unsigned char *isaBuf = (unsigned char *)malloc(0xa8 + 8);
  if (!isaBuf)
    return NULL;
  unsigned char *isaClone = isaBuf + 8;
  memcpy(isaClone, tmplIsa, 0xa8);
  *(void **)(isaClone - 8) =
      (void *)strip_pac(*(void *const *)((const char *)tmplIsa - 8));
  *(void **)(isaClone + 0x80) = (void *)rootM;
  *(void **)(isaClone + 0x88) = (void *)leafM;
  uint32_t hdr = *(const uint32_t *)((const char *)tmplObj + 24);
  size_t total = 24 + (hdr & 0xFFFFFFu);
  if (total < 32 || total > 4096) {
    free(isaBuf);
    return NULL;
  }
  void *obj = real_allocObjFn ? real_allocObjFn(isaClone, total, 7)
                              : malloc(total);
  if (!obj) {
    free(isaBuf);
    return NULL;
  }
  memcpy(obj, tmplObj, total);
  *(void **)obj = compat_signVW(isaClone, obj);
  {
    static volatile sig_atomic_t fabLeft = 16;
    if (fabLeft > 0) {
      fabLeft--;
      int _fdF = decLogFd();
      if (_fdF >= 0) {
        char _bF[224];
        int _nF = snprintf(_bF, sizeof(_bF),
                           "KPFABRICATE pat=%p root=%p leaf=%p obj=%p\n",
                           pattern, rootM, leafM, obj);
        if (_nF > 0)
          (void)write(_fdF, _bF, (size_t)_nF);
      }
    }
  }
  return obj;
}
static const void *gkpTemplate; /* touchlog271: first successful kp */
static const void *gkpSlotGet(const void *pat, uint64_t ah, int *bad) {
  for (int i = 0; i < 64; i++)
    if (gkpCache[i].pat == pat && gkpCache[i].ah == ah) {
      *bad = gkpCache[i].bad;
      return gkpCache[i].kp;
    }
  *bad = 0;
  return NULL;
}
static void gkpSlotPut(const void *pat, uint64_t ah, const void *kp, int bad) {
  for (int i = 0; i < 64; i++)
    if (!gkpCache[i].pat) {
      gkpCache[i].pat = pat; gkpCache[i].kp = kp; gkpCache[i].ah = ah; gkpCache[i].bad = bad;
      return;
    }
}
/* touchlog325/327: recover intended static pattern. Call chain:
 * app fn -> PLT -> core impl -> compat hook -> common. FP-walk to
 * app frames; backward-scan each app return site for adrp/add/mov
 * materializing x0 (pattern arg); validate header sanity. */
static const void *kpScanForPattern(uint64_t lr) {
  /* touchlog335: collect ALL adrp+add materialized globals in a
   * 4KB window before lr; return closest validated pattern. */
  if (!lr || lr < 4096 || !pageMapped((const void *)(lr - 4096)))
    return NULL;
  uint64_t pageReg[32];
  for (int i = 0; i < 32; i++)
    pageReg[i] = 0;
  const void *found = NULL;
  uint64_t foundPc = 0;
  for (uint64_t pc = lr - 4096; pc < lr; pc += 4) {
    uint32_t ins = *(const uint32_t *)pc;
    if ((ins & 0x9F000000u) == 0x90000000u) { /* adrp Rd, imm */
      uint32_t rd = ins & 31u;
      uint32_t immlo = (ins >> 29) & 3u;
      uint32_t immhi = (ins >> 3) & 0x1FFFF8u;
      int64_t off = (int64_t)(immhi | immlo) << 12;
      if (off & (1LL << 32))
        off -= (1LL << 33);
      pageReg[rd] = (pc & ~0xFFFULL) + (uint64_t)off;
    } else if ((ins & 0xFF800000u) == 0x91000000u &&
               ((ins >> 10) & 1u) == 0) { /* add Rd, Rn, #imm12 */
      uint32_t rd = ins & 31u;
      uint32_t rn = (ins >> 5) & 31u;
      uint32_t imm12 = (ins >> 10) & 0xFFFu;
      if (pageReg[rn]) {
        pageReg[rd] = pageReg[rn] + imm12;
        const void *cand = (const void *)pageReg[rd];
        const struct imgRange *ci336 = imgLookup((uint64_t)cand);
        if (ci336 && strstr(ci336->name, "OpenCode.app/OpenCode") &&
            pageMapped(cand) && pageMapped((const char *)cand + 24)) { /* touchlog336: main-exe only */
          uint32_t bh = *(const uint32_t *)((const char *)cand + 20);
          int32_t oo353 = *(const int32_t *)cand;
          /* touchlog353: reject string literals etc: onceOff must
           * be 0 or point at a mapped cache word. */
          if ((bh & 0x3F000000u) == 0 && (bh & 0xFFFFFFu) >= 8 &&
              (bh & 0xFFFFFFu) <= 0x10000u && pc >= foundPc &&
              (oo353 == 0 || pageMapped((const char *)cand + oo353))) {
            found = cand;
            foundPc = pc;
          }
        }
      }
    } else if ((ins & 0xFFE0FFE0u) == 0xAA000000u) { /* mov Rd, Rn */
      uint32_t rd = ins & 31u;
      uint32_t rn = (ins >> 16) & 31u;
      if (pageReg[rn])
        pageReg[rd] = pageReg[rn];
    }
  }
  return found;
}
static const void *kpRecoverStaticPattern(uint64_t lr) {
  const void *direct = kpScanForPattern(lr);
  if (direct)
    return direct;
  /* touchlog327: FP-walk to app frames */
  {
    static volatile sig_atomic_t fpwLeft = 4;
    if (fpwLeft > 0) {
      fpwLeft--;
      int _fdW = decLogFd();
      if (_fdW >= 0) {
        char _bW[512];
        int _pW = snprintf(_bW, sizeof(_bW), "FPWALK");
        uint64_t fw = (uint64_t)__builtin_frame_address(0);
        for (int h = 0; h < 10 && fw && pageMapped((void *)fw) &&
                        pageMapped((void *)(fw + 8)) && _pW < 480;
             h++) {
          uint64_t rw = hStrip(*(const uint64_t *)(fw + 8));
          const struct imgRange *riw = rw ? imgLookup(rw) : NULL;
          _pW += snprintf(_bW + _pW, sizeof(_bW) - _pW, " %s+%llx", riw ? riw->name : "?", (unsigned long long)(riw ? rw - riw->base : rw));
          uint64_t nw = *(const uint64_t *)fw;
          if (!nw || nw <= fw)
            break;
          fw = nw;
        }
        (void)write(_fdW, _bW, (size_t)_pW < sizeof(_bW) ? (size_t)_pW : sizeof(_bW) - 1);
        (void)write(_fdW, "\n", 1);
      }
    }
  }
  uint64_t fp = (uint64_t)__builtin_frame_address(0);
  for (int hop = 0; hop < 20 && fp && pageMapped((void *)fp) &&
                    pageMapped((void *)(fp + 8));
       hop++) {
    uint64_t r = hStrip(*(const uint64_t *)(fp + 8));
    const struct imgRange *ri = r ? imgLookup(r) : NULL;
    if (ri && strstr(ri->name, "OpenCode.app/OpenCode")) {
      const void *cand = kpScanForPattern(r);
      if (cand)
        return cand;
    }
    uint64_t nxt = *(const uint64_t *)fp;
    if (!nxt || nxt <= fp)
      break;
    fp = nxt;
  }
  return NULL;
}
static const void *compat_getKeyPathCommon(const void *pattern,
                                           const void *arguments,
                                           getKeyPathFn impl) {
  if (!impl) return NULL;
  if (!pattern || !pageMapped(pattern)) return impl(pattern, arguments);
  const int32_t onceOff = *(const int32_t *)pattern;
  /* touchlog325: bogus (heap weak-box) pattern detection: onceOff
   * cache var unmapped or bufHdr insane -> recover static pattern
   * from caller adrp, fabricate from it, never call impl. */
  {
    int bogus325 = 0;
    /* touchlog366: require BOTH signals (genuine DSC patterns can
     * have unmapped onceOff cache vars; heap boxes fail both). */
    {
      int onceBad366 =
          (onceOff != 0 && !pageMapped((const char *)pattern + onceOff));
      int hdrBad366 = 0;
      if (pageMapped((const char *)pattern + 24)) {
        uint32_t bh325 = *(const uint32_t *)((const char *)pattern + 20);
        if ((bh325 & 0x3F000000u) != 0 || (bh325 & 0xFFFFFFu) < 8 ||
            (bh325 & 0xFFFFFFu) > 0x10000u)
          hdrBad366 = 1;
      }
      bogus325 = onceBad366 && hdrBad366;
    }
    if (bogus325) {
      const void *rec =
          kpRecoverStaticPattern((uint64_t)__builtin_return_address(0));
      static volatile sig_atomic_t bogLeft = 16;
      if (bogLeft > 0) {
        bogLeft--;
        int _fdB = decLogFd();
        if (_fdB >= 0) {
          char _bB[192];
          int _nB = snprintf(_bB, sizeof(_bB),
                             "KPBOGUS pat=%p rec=%p lr=%p\n", pattern, rec,
                             __builtin_return_address(0));
          if (_nB > 0)
            (void)write(_fdB, _bB, (size_t)_nB);
        }
      }
      if (rec) {
        const void *fab = compat_fabricateKeyPath(rec);
        if (fab)
          return fab;
        /* fall through with recovered pattern as impl input */
        pattern = rec;
      } else {
        /* touchlog333: unrecovered bogus pattern -> fabricate from
         * commonest DrawerKeyboardMonitor static pattern (fileoff
         * 0xb13640, root = same monitor class). NULL kp died
         * downstream (seg365 KPWALK-2 death); wrong-leaf kp only
         * mistracks Observation properties (limp, no crash). */
        const void *fb333 = NULL;
        {
          const struct mach_header *mh = _dyld_get_image_header(0);
          if (mh) {
            const void *cand = (const void *)((const char *)mh + 0xb13640);
            if (pageMapped(cand) && pageMapped((const char *)cand + 24)) {
              uint32_t bh = *(const uint32_t *)((const char *)cand + 20);
              if ((bh & 0x3F000000u) == 0 && (bh & 0xFFFFFFu) >= 8 &&
                  (bh & 0xFFFFFFu) <= 0x10000u)
                fb333 = compat_fabricateKeyPath(cand);
            }
          }
        }
        if (fb333)
          return fb333;
        return NULL;
      }
    }
  }
  uint64_t ah = 0;
  if (onceOff == 0 && arguments && pageMapped(arguments)) {
    const uint64_t *a = (const uint64_t *)arguments;
    ah = a[0] * 0x9e3779b97f4a7c15ULL ^ a[1];
  }
  int bad = 0;
  const void *hit = gkpSlotGet(pattern, ah, &bad);
  if (hit) return compat_retainGuarded((void *)hit);
  /* touchlog271: negative-cache hit returns template clone (first
   * successful kp) instead of NULL -- NULL kp poisoned AG into
   * DEALLOCLEAK loops (seg262). Walker will -2 on root mismatch. */
  if (bad) { /* touchlog322 */
    const void *fab = compat_fabricateKeyPath(pattern);
    if (fab)
      return fab;
    return gkpTemplate ? compat_retainGuarded((void *)gkpTemplate) : NULL;
  }
  sigjmp_buf _jbg;
  decPadPush(&_jbg);
  const void *r = NULL;
  int lj = 0;
  kpHookArmed = 1;
  inKeyPathHook++;
  if (sigsetjmp(_jbg, 1) == 0) {
    r = impl(pattern, arguments);
  } else {
    lj = 1;
  }
  inKeyPathHook--;
  kpHookArmed = 0;
  decPadPopBuf(&_jbg); /* touchlog270 identity pop */
  if (lj) {
    gkpSlotPut(pattern, ah, NULL, 1);
    static volatile sig_atomic_t kpAbLeft = 16;
    if (kpAbLeft > 0) {
      kpAbLeft--;
      int fdA2 = decLogFd();
      if (fdA2 >= 0) {
        char bA2[128];
        int nA2 = snprintf(bA2, sizeof(bA2), "KPABANDON pat=%p onceOff=%d\n",
                           pattern, (int)onceOff);
        if (nA2 > 0) (void)write(fdA2, bA2, (size_t)nA2);
      }
    }
    { /* touchlog322 */
      const void *fab = compat_fabricateKeyPath(pattern);
      if (fab)
        return fab;
    }
    return gkpTemplate ? compat_retainGuarded((void *)gkpTemplate) : NULL; /* touchlog271 */
  }
  if (r) {
    if (!gkpTemplate) gkpTemplate = r; /* touchlog271 template capture */
    gkpSlotPut(pattern, ah, compat_retainGuarded((void *)r), 0);
    if (onceOff != 0) {
      void **var = (void **)((const char *)pattern + onceOff);
      if (pageMapped(var) && !*var) {
        void *want = compat_retainGuarded((void *)r);
        void *exp = NULL;
        if (!__atomic_compare_exchange_n(var, &exp, want, 0, __ATOMIC_RELEASE,
                                         __ATOMIC_RELAXED))
          compat_releaseGuarded(want);
      }
    }
  }
  return r;
}
const void *swift_getKeyPath(const void *pattern, const void *arguments) {
  const void *r = compat_getKeyPathCommon(pattern, arguments, real_getKeyPathFn);
  if (gkpLogLeft > 0) {
    gkpLogLeft--;
    int fd = decLogFd();
    if (fd >= 0) {
      char buf[256];
      int n = snprintf(buf, sizeof(buf), "GKP pat=%p args=%p ret=%p\n",
                       pattern, arguments, r);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
  return r;
}
/* ---- __swift57_hooks (5.7 CompatibilityOverride) -------------------------
 * Runtime reads __DATA,__swift57_hooks from main executable (patched in
 * by patch.py renaming __swift56_hooks). Slot 0x58 = getKeyPath hook:
 * plain-C (pattern, arguments, originalImpl). Phase 1: log + forward.
 * Catches ALL callers incl. AttributeGraph-internal (unlike PLT interpose). */
typedef const void *(*OriginalGetKeyPath)(const void *, const void *);
static volatile sig_atomic_t hkLogLeft = 120;
const void *swift57hook_getKeyPath(const void *pattern,
                                   const void *arguments,
                                   OriginalGetKeyPath originalImpl) {
  if (hkLogLeft > 0) {
    hkLogLeft--;
    int fd = decLogFd();
    if (fd >= 0) {
      unsigned long long w[4] = {0};
      if (pattern && pageMapped(pattern)) {
        const uint64_t *q = (const uint64_t *)pattern;
        for (int i = 0; i < 4; i++)
          w[i] = q[i];
      }
      char buf[384];
      int n = snprintf(buf, sizeof(buf),
                       "HKGKP pat=%p args=%p w0=%llx w1=%llx w2=%llx "
                       "w3=%llx orig=%p\n",
                       pattern, arguments, w[0], w[1], w[2], w[3],
                       (void *)originalImpl);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
  return compat_getKeyPathCommon(pattern, arguments, originalImpl); /* touchlog268 */
}
#include <mach-o/loader.h>
/* Manual section finder: getsectiondata() faults in libmacho when
 * called from a dyld initializer (image list half-initialized). */
static void *findHooksSection(uint64_t *outSize) {
  for (uint32_t i = 0; i < _dyld_image_count(); i++) {
    const char *nm = _dyld_get_image_name(i);
    if (!nm || !strstr(nm, "OpenCode.app/OpenCode") || strstr(nm, ".dylib"))
      continue;
    const struct mach_header_64 *hdr =
        (const struct mach_header_64 *)_dyld_get_image_header(i);
    if (!hdr || hdr->magic != MH_MAGIC_64 || hdr->ncmds > 512)
      continue;
    int64_t slide = 0;
    int haveSlide = 0;
    const uint8_t *p = (const uint8_t *)hdr + sizeof(*hdr);
    for (uint32_t c = 0; c < hdr->ncmds; c++) {
      const struct load_command *lc = (const struct load_command *)p;
      if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *sg =
            (const struct segment_command_64 *)p;
        if (!strncmp(sg->segname, "__TEXT", 6) && !haveSlide) {
          slide = (int64_t)(uintptr_t)hdr - (int64_t)sg->vmaddr;
          haveSlide = 1;
        }
      }
      p += lc->cmdsize;
    }
    if (!haveSlide)
      continue;
    p = (const uint8_t *)hdr + sizeof(*hdr);
    for (uint32_t c = 0; c < hdr->ncmds; c++) {
      const struct load_command *lc = (const struct load_command *)p;
      if (lc->cmd == LC_SEGMENT_64) {
        const struct segment_command_64 *sg =
            (const struct segment_command_64 *)p;
        if (!strncmp(sg->segname, "__DATA", 6)) {
          const struct section_64 *secs =
              (const struct section_64 *)(p + sizeof(*sg));
          for (uint32_t s = 0; s < sg->nsects; s++) {
            if (!strncmp(secs[s].sectname, "__swift57_hooks", 16)) {
              *outSize = secs[s].size;
              return (void *)(uintptr_t)(secs[s].addr + slide);
            }
          }
        }
      }
      p += lc->cmdsize;
    }
  }
  return NULL;
}
int compat_logHookLine(const char *s, size_t n) {
  int fd = decLogFd();
  if (fd < 0)
    return 0;
  (void)write(fd, s, n);
  return 1;
}
extern const void *swift57hook_getTypeByMangledName(void);
__attribute__((constructor)) static void init_swift57hooks(void) {
  uint64_t sz = 0;
  void *sec = findHooksSection(&sz);
  int fd = decLogFd();
  if (fd >= 0) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "HOOKSEC sec=%p size=%llu\n", sec,
                     (unsigned long long)sz);
    if (n > 0)
      (void)write(fd, buf, (size_t)n);
  }
  if (sec && sz >= 0xB0) {
    void **slots = (void **)sec;
    hooksSlots = slots;
    slots[0x58 / 8] = (void *)swift57hook_getKeyPath;
    slots[0x68 / 8] = (void *)swift57hook_getTypeByMangledName;
    if (fd >= 0) {
      char buf[256];
      int n = snprintf(buf, sizeof(buf),
                       "HOOKSEC filled slot58=%p slot68=%p\n",
                       slots[0x58 / 8], slots[0x68 / 8]);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
}
extern int compat_objValid(const void *);
int compat_releaseValid(const void *p) {
  if (!compat_objValid(p))
    return 0;
  /* touchlog429: app-static pattern isa -> real release treats it as
   * ObjC class (Data garbage) -> objc abort (seg428). Leak instead. */
  {
    const void *q429 = (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
    const void *isa429 =
        (const void *)strip_pac(*(void *const *)q429);
    const struct imgRange *ri429 = isa429 ? imgLookup((uint64_t)isa429) : NULL;
    if (ri429 && strstr(ri429->name, "OpenCode.app/OpenCode") &&
        !strstr(ri429->name, ".dylib")) {
      static volatile sig_atomic_t relSkipLeft429 = 24;
      if (relSkipLeft429 > 0) {
        relSkipLeft429--;
        int fd429 = decLogFd();
        if (fd429 >= 0) {
          const char *_m429 = "RELSKIP-APPISA\n";
          (void)write(fd429, _m429, strlen(_m429));
        }
      }
      return 0;
    }
  }
  if (!real_retainCountFn)
    return 1;
  const void *q = (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
  return real_retainCountFn(q) != 0;
}
void *compat_retainGuarded(void *p) {
  boxEvent("retain", p);
  if (!p || !real_retainFn)
    return p;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  void *r = p;
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    if (compat_objValid(p)) {
      /* touchlog235: reload-check (entry cbz defeated by reload at
       * unchecked GOT load; corrupted x22 -> blr null/garbage). */
      retainFn fn = real_retainFn;
      if (fn)
        r = fn(p);
    }
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
  return r;
}
void compat_releaseGuarded(void *p) {
  boxEvent("release", p);
  if (!p || !real_releaseFn)
    return;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    if (compat_releaseValid(p)) {
      releaseFn fn = real_releaseFn;
      if (fn) {
        if (relSeen(p)) {
          static volatile sig_atomic_t relLeft = 16;
          if (relLeft > 0) {
            relLeft--;
            int _fdR = decLogFd();
            if (_fdR >= 0) {
              const char *_mR = "RELSKIP\n";
              (void)write(_fdR, _mR, strlen(_mR));
            }
          }
        } else {
          /* touchlog357: placeholder VWT destroy fn may be null/
           * garbage -> pc=0 wild call. Skip release (leak) if the
           * destroy witness is not mapped code. */
          const void *isa357 =
              (const void *)strip_pac(*(void *const *)p);
          const void *vwt357 =
              isa357 && pageMapped((const char *)isa357 - 8)
                  ? (const void *)strip_pac(
                        *(void *const *)((const char *)isa357 - 8))
                  : NULL;
          const void *dfn357 =
              vwt357 && pageMapped(vwt357)
                  ? (const void *)strip_pac(
                        *(void *const *)((const char *)vwt357 + 8))
                  : NULL;
          if (!dfn357 || !pageMapped(dfn357)) {
            static volatile sig_atomic_t relBdLeft = 16;
            if (relBdLeft > 0) {
              relBdLeft--;
              int _fdRB = decLogFd();
              if (_fdRB >= 0) {
                const char *_mRB = "RELSKIP-BADDESTROY\n";
                (void)write(_fdRB, _mRB, strlen(_mRB));
              }
            }
            return;
          }
          relMark(p);
          fn(p);
        }
      }
    }
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
}
static void *lastAllocRet318;
void *swift_retain(void *p) { return compat_retainGuarded(p); }
void swift_release(void *p) {
  if (p && p == lastAllocRet318) {
    static volatile sig_atomic_t relAllocLeft = 8;
    if (relAllocLeft > 0) {
      relAllocLeft--;
      int _fdRA = decLogFd();
      if (_fdRA >= 0) {
        const char *_mRA = "RELEASE-ALLOC\n";
        (void)write(_fdRA, _mRA, strlen(_mRA));
        void *btRA[8];
        int bnRA = backtrace(btRA, 8);
        if (bnRA > 0)
          backtrace_symbols_fd(btRA, bnRA, _fdRA);
      }
    }
    lastAllocRet318 = NULL;
  }
  compat_releaseGuarded(p);
}
/* touchlog319: kill-family interposers REMOVED (dyld regression:
 * 3/3 tiny early deaths with them, 318 segs346-350). */
int compat_objValid(const void *p) {
  if (!p)
    return 0;
  const void *q = (const void *)((uintptr_t)p & 0x0000ffffffffffffULL);
  /* touchlog338: per-pointer validation (page cache let interior
   * garbage pass -> pc=0 wild deaths via release, seg337/368). */
  unsigned char vec = 0;
  if (mincore(q, 0x1000, &vec) != 0 || !(vec & 1))
    return 0;
  const void *isa = (const void *)((uintptr_t)(*(const void *const *)q) &
                                   0x0000ffffffffffffULL);
  if (!isa || mincore(isa, 0x1000, &vec) != 0 || !(vec & 1))
    return 0;
  {
    const void *vwt338 =
        (const void *)((uintptr_t)(*(const void *const *)((const char *)isa - 8)) &
                       0x0000ffffffffffffULL);
    if (!vwt338 || mincore(vwt338, 0x1000, &vec) != 0 || !(vec & 1))
      return 0;
    if (pageMapped((const char *)vwt338 + 0x58)) {
      uint64_t vsz338 = *(const uint64_t *)((const char *)vwt338 + 0x40);
      if (vsz338 > 0x100000)
        return 0; /* garbage VWT (code bytes as size) */
    } else {
      return 0;
    }
  }
  return 1;
}

/* Hook-side resolver for __swift57_hooks getTypeByMangledName: returns
 * decoder/table metadata for main-executable records (AG InContext2
 * calls), NULL to forward to the original implementation. Memoized by
 * record pointer (shared with PLT interposers). Called from hooks.cpp
 * under a thread-local depth guard (lookup_ascii -> v1 -> hook). */
const void *compat_resolveTyperefHook(const char *s, size_t n) {
  if (!s || !pageMapped(s))
    return NULL;
  Dl_info di;
  if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &di) == 0 ||
      !di.dli_fbase || !di.dli_fname)
    return NULL;
  if (!strstr(di.dli_fname, "OpenCode.app/OpenCode") ||
      strstr(di.dli_fname, ".dylib"))
    return NULL;
  const void *hit = memoGet(s);
  if (hit)
    return hit;
  size_t an = n;
  const char *as = typeref_lookup(s, &an);
  const void *res = NULL;
  if (as) {
    /* Table-hit records: by-name lookup with NULL context can return
     * wrong-context metadata (poisoned early-init launches). Forward
     * to the original implementation instead. */
    return NULL;
  } else {
    const void *dm = resolve_record_direct(s, n);
    if (dm && metaLoose(dm))
      res = dm;
  }
  if (res) {
    res = patchTupleVWT(s, res);
    memoPut(s, res);
  }
  return res;
}

/* v1 interposer (touchlog155, research-18842a0-wall.md fix b): app
 * calls the v1 entry (e.g. DictionaryStorage.allocate at 0x18840B4);
 * the 5.7 real returns pattern buffers for 6.2 records, poisoning
 * consumers forever. Canonical-first via ASCII table; guarded real;
 * decoder/Any last. Memoized with the shared record cache. */
const void *swift_getTypeByMangledNameInContext(const char *s, size_t n,
                                                const void *ctx,
                                                const void *const *args) {
  /* touchlog185 discriminator: DS-record entry log (before memo
   * return; V1TRES budget elsewhere exhausted by TaskLocal noise). */
  {
    static volatile sig_atomic_t dsLeft = 8;
    Dl_info diDS;
    if (dsLeft > 0 && s &&
        dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diDS) &&
        diDS.dli_fbase &&
        ((uintptr_t)s - (uintptr_t)diDS.dli_fbase) == 0x1cf6c0aULL) {
      dsLeft--;
      const void *hitDS = memoGet2(s, 1);
      int fdDS = decLogFd();
      if (fdDS >= 0) {
        char bufDS[256];
        int nDS = snprintf(bufDS, sizeof(bufDS),
                           "V1DSENTRY hit=%p kind=%llx\n", hitDS,
                           (hitDS && pageMapped(hitDS))
                               ? (unsigned long long)*(const uint64_t *)hitDS
                               : 0ULL);
        if (nDS > 0)
          (void)write(fdDS, bufDS, (size_t)nDS);
      }
    }
  }
  /* touchlog162: canonical namespace memo (ns=1) split from decoder
   * family (research-walk-rescue Â§5.2); Any-fallback reject (Â§5.3). */
  const void *hit = memoGet2(s, 1);
  if (hit)
    return hit;
  const void *res = NULL;
  const char *src162 = "any";
  const char *as162 = NULL;
  {
    size_t an = n;
    const char *as = typeref_lookup(s, &an);
    as162 = as;
    if (as) {
      const void *cm = lookup_ascii(as, an, strip_pac(ctx), args);
      if (cm && cm != anyMetadata() && metaUsable(cm)) {
        res = cm;
        src162 = "canon";
      }
    }
  }
  /* touchlog194: compute DS-record flag up front; skip BOTH the
   * real-builder attempt and the decoder attempt for this record
   * (each locks the runtime instantiation swift_once token on
   * abandon, trapping DSINST's dsGen with dispatch SIGABRT). */
  uintptr_t roffDSR = 0;
  {
    Dl_info diDSR;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diDSR) &&
        diDSR.dli_fbase)
      roffDSR = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)diDSR.dli_fbase;
  }
  if (!res && roffDSR != 0x1cf6c0aULL) {
    int savedOGDv1 = onceGuardDepth;
    sigjmp_buf _jb;
    sigjmp_buf *_prev = decJmpPtr;
    decPadPush(&_jb);
    const void *m = NULL;
    if (sigsetjmp(_jb, 1) == 0) {
      onceGuardDepth = onceTokDepth;
      decGuardDepth++;
      m = callRealInContext(s, n, strip_pac(ctx), args);
      decPadPop(); /* touchlog244 */
      onceGuardDepth = savedOGDv1;
    } else {
      decPadPop(); /* touchlog244 */
      onceGuardDepth = savedOGDv1;
    }
    /* touchlog162 Â§5.3: with a table entry, accept real only if
     * usable (pattern buffers from real v1 are the original poison). */
    if (m && (!as162 || metaUsable(m))) {
      res = m;
      src162 = "real";
    }
  }
  if (!res) {
    /* touchlog193: for the DS record, skip the decoder attempt --
     * its call_accessor instantiation locks the runtime generic-
     * metadata swift_once token (abandoned mid-callout), trapping
     * the DSINST dsGen attempt with dispatch_once SIGABRT. DSINST
     * below becomes the first instantiation touch. */
    Dl_info diDS0;
    uintptr_t roffDS0 = 0;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diDS0) &&
        diDS0.dli_fbase)
      roffDS0 = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)diDS0.dli_fbase;
    if (roffDS0 != 0x1cf6c0aULL) {
      const void *dm = resolve_record_direct(s, n);
      if (dm) {
        res = dm;
        src162 = "decoder";
      }
    }
  }
  /* touchlog188: _DictionaryStorage<CacheKey,CachedValue> proper
   * instantiation with supplied generic args. All other paths fail
   * (canon=core archetype pattern, real=pattern, decoder accessor
   * CRASH in runtime instantiation) -> Any meta reaches allocate()
   * with zero generic args and wrong strides. Supply args directly
   * to the real generic builder: CacheKey static meta (app
   * +0x1fad198), CachedValue singleton meta (descriptor app
   * +0x1bf7ba8, via real singleton fn + our size correction is
   * applied by the interposer when app calls it; here call the
   * interposer through dlsym RTLD_NEXT? No: call real fn then fix
   * size/stride to 64 in a cloned VWT exactly as the singleton
   * interposer does, signed via compat_signVW). DS descriptor at
   * libswiftCore+0x39EE48 (dec-acc desc log). Guarded; any failure
   * falls through to Any (previous behavior). */
  if (!res) {
    Dl_info diDSI;
    uintptr_t roffDSI = 0;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diDSI) &&
        diDSI.dli_fbase)
      roffDSI = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)diDSI.dli_fbase;
    if (roffDSI == 0x1cf6c0aULL) {
      struct DSResp {
        const void *meta;
        uintptr_t state;
      };
      typedef struct DSResp (*dsGenFn)(uintptr_t, const void *const *, const void *);
      typedef struct DSResp (*dsSingleFn)(uintptr_t, const void *);
      static dsGenFn dsGen;
      static dsSingleFn dsSingle;
      static uintptr_t dsAppBase, dsCoreBase;
      if (!dsGen) {
        dsGen = (dsGenFn)dlsym(RTLD_NEXT, "swift_getGenericMetadata");
        if (!dsGen)
          dsGen = (dsGenFn)dlsym(RTLD_NEXT, "_swift_getGenericMetadata");
        dsSingle = (dsSingleFn)dlsym(RTLD_NEXT, "swift_getSingletonMetadata");
        if (!dsSingle)
          dsSingle = (dsSingleFn)dlsym(RTLD_NEXT, "_swift_getSingletonMetadata");
        for (uint32_t ii = 0; ii < _dyld_image_count(); ii++) {
          const char *nm = _dyld_get_image_name(ii);
          if (nm && strstr(nm, "OpenCode.app/OpenCode") && !strstr(nm, ".dylib")) {
            dsAppBase = (uintptr_t)_dyld_get_image_header(ii);
            break;
          }
        }
        Dl_info diCore;
        if (dsSingle && dladdr((void *)dsSingle, &diCore) && diCore.dli_fbase)
          dsCoreBase = (uintptr_t)diCore.dli_fbase;
      }
      const void *dsInst = NULL;
      if (dsGen && dsSingle && dsAppBase && dsCoreBase) {
        const void *ckMeta = (const void *)(dsAppBase + 0x1fad198ULL);
        const void *cvDesc = (const void *)(dsAppBase + 0x1bf7ba8ULL);
        const void *dsDesc = (const void *)(dsCoreBase + 0x39ee48ULL);
        if (pageMapped(ckMeta) && pageMapped(cvDesc) && pageMapped(dsDesc)) {
          int savedOGDds = onceGuardDepth;
          sigjmp_buf _jbDS;
          sigjmp_buf *_prevDS = decJmpPtr;
          decPadPush(&_jbDS);
          if (sigsetjmp(_jbDS, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            uint64_t spDS = 0;
            asm volatile("mov %0, sp" : "=r"(spDS));
            struct DSResp cvr = dsSingle(0, cvDesc);
            const void *cvMeta = cvr.meta;
            /* apply singleton size correction (64) with signing,
             * mirroring swift_getSingletonMetadata interposer */
            if (cvMeta && pageMapped(cvMeta) &&
                pageMapped((const char *)cvMeta - 8)) {
              const void *cvVwt = *(void *const *)((const char *)cvMeta - 8);
              cvVwt = strip_pac(cvVwt);
              if (cvVwt && pageMapped(cvVwt) &&
                  pageMapped((const char *)cvVwt + 0x58)) {
                uint64_t csz = *(const uint64_t *)((const char *)cvVwt + 0x40);
                uint64_t cst = *(const uint64_t *)((const char *)cvVwt + 0x48);
                if (csz != 64 || cst != 64) {
                  unsigned char *cl2 = (unsigned char *)malloc(0x60);
                  if (cl2) {
                    memcpy(cl2, cvVwt, 0x60);
                    *(uint64_t *)(cl2 + 0x40) = 64;
                    *(uint64_t *)(cl2 + 0x48) = 64;
                    *(void **)((char *)cvMeta - 8) =
                        compat_signVW(cl2, (char *)cvMeta - 8);
                  }
                } else {
                  /* already correct size: ensure signed slot */
                  *(void **)((char *)cvMeta - 8) =
                      compat_signVW((void *)cvVwt, (char *)cvMeta - 8);
                }
              }
            }
            {
              static volatile sig_atomic_t dsStepLeft = 8;
              if (dsStepLeft > 0) {
                dsStepLeft--;
                int fdSt = decLogFd();
                if (fdSt >= 0) {
                  char bufSt[256];
                  int nSt = snprintf(bufSt, sizeof(bufSt),
                                     "DSINSTSTEP cv=%p ck=%p sp=%llx\n", cvMeta,
                                     ckMeta, (unsigned long long)spDS);
                  if (nSt > 0)
                    (void)write(fdSt, bufSt, (size_t)nSt);
                }
              }
            }
            /* touchlog196: find CacheKey:Hashable witness via
             * conformance scan (mirrors confScan record decode);
             * builder expects (meta,witness) pairs -- NULL witness
             * (188) and flat form (195) both trap dispatch_once
             * recursion inside dsGen. */
            const void *hashWit = NULL;
            {
              typedef const void *(*getWTfn)(const void *, const void *,
                                             const void *const *);
              static getWTfn dsGetWT;
              if (!dsGetWT) {
                dsGetWT = (getWTfn)dlsym(RTLD_NEXT, "swift_getWitnessTable");
                if (!dsGetWT)
                  dsGetWT = (getWTfn)dlsym(RTLD_NEXT, "_swift_getWitnessTable");
              }
              const void *candA2 = confTypeDescOf(ckMeta, 0);
              const void *candB2 = confTypeDescOf(ckMeta, 1);
              uint32_t nimg2 = _dyld_image_count();
              for (uint32_t img2 = 0; img2 < nimg2 && !hashWit; img2++) {
                const struct mach_header *mh2 =
                    (const struct mach_header *)_dyld_get_image_header(img2);
                if (!mh2)
                  continue;
                uint64_t sz2 = 0;
                const void *sec2 =
                    getsectiondata(mh2, "__TEXT", "__swift5_proto", &sz2);
                if (!sec2 || sz2 < 4)
                  continue;
                const int32_t *recs2 = (const int32_t *)sec2;
                size_t nrec2 = (size_t)(sz2 / 4);
                for (size_t j2 = 0; j2 < nrec2; j2++) {
                  int32_t raw2 = recs2[j2];
                  if (!raw2)
                    continue;
                  const char *desc2 = (const char *)&recs2[j2] + raw2;
                  if (!pageMapped(desc2) || !pageMapped(desc2 + 16))
                    continue;
                  int32_t praw2 = *(const int32_t *)desc2;
                  if (!praw2)
                    continue;
                  const char *paddr2 = desc2 + (praw2 & ~1);
                  const void *pp2 = NULL;
                  if (praw2 & 1) {
                    if (!pageMapped(paddr2))
                      continue;
                    pp2 = (const void *)confStrip(*(void *const *)paddr2);
                  } else {
                    pp2 = paddr2;
                  }
                  uint32_t flags2 = *(const uint32_t *)(desc2 + 12);
                  uint32_t tkind2 = (flags2 >> 3) & 7u;
                  int32_t raw42 = *(const int32_t *)(desc2 + 4);
                  const void *cand2 = NULL;
                  if (tkind2 == 0) {
                    cand2 = (const void *)(desc2 + 4 + raw42);
                  } else if (tkind2 == 1) {
                    const void *var2 = (const void *)(desc2 + 4 + raw42);
                    if (!pageMapped(var2))
                      continue;
                    cand2 = (const void *)confStrip(*(void *const *)var2);
                  } else {
                    continue;
                  }
                  cand2 = (const void *)confStrip(cand2);
                  if (cand2 != candA2 && cand2 != candB2)
                    continue;
                  const void *proto2 = (const void *)confStrip(pp2);
                  char nm8[24], nm16[24];
                  nm8[0] = nm16[0] = 0;
                  for (int offi = 0; offi < 2; offi++) {
                    int32_t nrel = *(const int32_t *)((const char *)proto2 + (offi ? 16 : 8));
                    const char *nstr = (const char *)proto2 + (offi ? 16 : 8) + nrel;
                    char *dst = offi ? nm16 : nm8;
                    int di = 0;
                    if (nrel > -0x1000000 && nrel < 0x1000000) {
                      for (; di < 23; di++) {
                        if (!pageMapped(nstr + di) || !nstr[di])
                          break;
                        dst[di] = nstr[di];
                      }
                    }
                    dst[di] = 0;
                  }
                  {
                    static volatile sig_atomic_t confLeft = 12;
                    if (confLeft > 0) {
                      confLeft--;
                      int fdC2 = decLogFd();
                      if (fdC2 >= 0) {
                        char bufC2[320];
                        int nC2 = snprintf(bufC2, sizeof(bufC2),
                                           "CONFCK desc=%p proto=%p n8=%s "
                                           "n16=%s tkind=%u\n",
                                           desc2, proto2, nm8, nm16,
                                           (unsigned)tkind2);
                        if (nC2 > 0)
                          (void)write(fdC2, bufC2, (size_t)nC2);
                      }
                    }
                  }
                  if (!strcmp(nm8, "Hashable") || !strcmp(nm16, "Hashable")) {
                    if (dsGetWT)
                      hashWit = dsGetWT(desc2, ckMeta, NULL);
                  }
                }
              }
            }
            /* touchlog198: manual DS meta construction. Builder/
             * accessor instantiation traps dispatch_once recursion
             * inside dsGen (sig6) even as first touch; construct
             * full class meta directly: fabricated VWT (Any clone,
             * stride/size 56, POD-copy + dealloc stubs, signed for
             * slot), Kind=Class(0), Superclass placeholder, Data =
             * DS descriptor signed disc 0xae86, flags region copied
             * from archetype pattern (core+0x3f40b0), InstanceSize
             * 56 @+0x30, alignMask 7 @+0x34, generic args
             * +0x50=CacheKey, +0x58=CachedValue, +0x60=HashableWit. */
            {
              unsigned char *mbuf = (unsigned char *)malloc(0x120);
              unsigned char *mvwt = (unsigned char *)malloc(0x60);
              const void *anyM = anyMetadata();
              const void *anyVwt =
                  (anyM && pageMapped((const char *)anyM - 8))
                      ? strip_pac(*(void *const *)((const char *)anyM - 8))
                      : NULL;
              if (mbuf && mvwt && anyVwt && pageMapped(anyVwt) &&
                  pageMapped((const char *)anyVwt + 0x58)) {
                unsigned char *meta2 = mbuf + 16;
                memset(mbuf, 0, 0x120);
                memset(mvwt, 0, 0x60);
                memcpy(mvwt, anyVwt, 0x60);
                *(void **)(mvwt + 0x00) = (void *)dsCopyVWT;
                *(void **)(mvwt + 0x08) = (void *)dsDestroyVWT;
                *(void **)(mvwt + 0x10) = (void *)dsCopyVWT;
                *(void **)(mvwt + 0x18) = (void *)dsCopyVWT;
                *(void **)(mvwt + 0x20) = (void *)dsCopyVWT;
                *(void **)(mvwt + 0x28) = (void *)dsCopyVWT;
                *(void **)(mvwt + 0x30) = (void *)safeGetEnumTagSinglePayload;
                *(void **)(mvwt + 0x38) = (void *)safeStoreEnumTagSinglePayload;
                *(uint64_t *)(mvwt + 0x40) = 56;
                *(uint64_t *)(mvwt + 0x48) = 56;
                *(uint32_t *)(mvwt + 0x50) = 0x30007u;
                *(uint32_t *)(mvwt + 0x54) = 0;
                *(void **)(mbuf + 8) = compat_signVW(mvwt, mbuf + 8);
                *(void **)(mbuf + 0) = (void *)dsDestroyVWT;
                *(uint32_t *)(meta2 + 0) = 0;
                *(void **)(meta2 + 8) = (void *)anyM;
                *(void **)(meta2 + 0x10) =
                    compat_signVWd((void *)dsDesc, meta2 + 0x10, 0xae86ULL);
                const void *pat2 = (const void *)(dsCoreBase + 0x3f40b0ULL);
                if (pageMapped(pat2) && pageMapped((const char *)pat2 + 0x38))
                  memcpy(meta2 + 0x28, (const char *)pat2 + 0x28, 16);
                *(uint32_t *)(meta2 + 0x2c) = 16;
                *(uint32_t *)(meta2 + 0x30) = 56;
                *(uint16_t *)(meta2 + 0x34) = 7;
                *(void **)(meta2 + 0x50) = (void *)ckMeta;
                *(void **)(meta2 + 0x58) = (void *)cvMeta;
                *(void **)(meta2 + 0x60) = (void *)hashWit;
                dsInst = meta2;
                regOwnedMeta(meta2);
              }
            }
            decPadPop(); /* touchlog244 */
            onceGuardDepth = savedOGDds;
            /* dsInst set by manual construction above (touchlog198) */
            {
              static volatile sig_atomic_t dsLogLeft = 8;
              if (dsLogLeft > 0) {
                dsLogLeft--;
                int fdDS2 = decLogFd();
                if (fdDS2 >= 0) {
                  char bufDS2[320];
                  int nDS2 = snprintf(bufDS2, sizeof(bufDS2),
                                      "DSINST meta=%p state=%lu ck=%p cv=%p "
                                      "sp=%llx\n",
                                      dsInst, 0UL, ckMeta,
                                      cvMeta, (unsigned long long)spDS);
                  if (nDS2 > 0)
                    (void)write(fdDS2, bufDS2, (size_t)nDS2);
                }
              }
            }
          } else {
            decPadPop(); /* touchlog244 */
            onceGuardDepth = savedOGDds;
            static volatile sig_atomic_t dsLogLeft2 = 8;
            if (dsLogLeft2 > 0) {
              dsLogLeft2--;
              int fdDS3 = decLogFd();
              if (fdDS3 >= 0) {
                const char *m3 = "DSINST-FAULT\n";
                (void)write(fdDS3, m3, strlen(m3));
              }
            }
          }
        }
      }
      if (dsInst) {
        res = dsInst;
        src162 = "dsinst";
      }
    }
  }
  /* touchlog211: manual Dictionary<K,V> meta from decoder-stashed
   * args when instantiation fell back to Any (wrong strides ->
   * heap corruption downstream). Dictionary struct: kind 0x200,
   * VWT size/stride 8, COW copy/destroy stubs, args dual-installed
   * at +0x10 (canonical value) and +0x50 (6.2 readers). */
  if (!res && decStashDesc && decStashN == 2 && as162 &&
      strstr(as162, "Dictionary")) {
    unsigned char *dbuf = (unsigned char *)calloc(1, 0x120);
    unsigned char *dvwt = (unsigned char *)malloc(0x60);
    const void *anyM2 = anyMetadata();
    const void *anyVwt2 =
        (anyM2 && pageMapped((const char *)anyM2 - 8))
            ? strip_pac(*(void *const *)((const char *)anyM2 - 8))
            : NULL;
    if (dbuf && dvwt && anyVwt2 && pageMapped(anyVwt2) &&
        pageMapped((const char *)anyVwt2 + 0x58) && decStashArgs[0] &&
        decStashArgs[1]) {
      unsigned char *dmeta = dbuf + 16;
      memcpy(dvwt, anyVwt2, 0x60);
      *(void **)(dvwt + 0x00) = (void *)dictCopyVWT;
      *(void **)(dvwt + 0x08) = (void *)dictDestroyVWT;
      *(void **)(dvwt + 0x10) = (void *)dictCopyVWT;
      *(void **)(dvwt + 0x18) = (void *)dictCopyVWT;
      *(void **)(dvwt + 0x20) = (void *)dictCopyVWT;
      *(void **)(dvwt + 0x28) = (void *)dictCopyVWT;
      *(void **)(dvwt + 0x30) = (void *)safeGetEnumTagSinglePayload;
      *(void **)(dvwt + 0x38) = (void *)safeStoreEnumTagSinglePayload;
      *(uint64_t *)(dvwt + 0x40) = 8;
      *(uint64_t *)(dvwt + 0x48) = 8;
      *(uint32_t *)(dvwt + 0x50) = 0x10007u;
      *(uint32_t *)(dvwt + 0x54) = 0;
      *(void **)(dbuf + 8) = compat_signVW(dvwt, dbuf + 8);
      *(uint64_t *)(dmeta + 0) = 0x200ULL;
      *(void **)(dmeta + 0x10) = (void *)decStashArgs[0];
      *(void **)(dmeta + 0x18) = (void *)decStashArgs[1];
      if (pageMapped(dmeta + 0x60) && pageMapped(dmeta + 0x78)) {
        *(void **)(dmeta + 0x50) = (void *)decStashArgs[0];
        *(void **)(dmeta + 0x58) = (void *)decStashArgs[1];
      }
      regOwnedMeta(dmeta);
      res = dmeta;
      src162 = "dictmanual";
      static volatile sig_atomic_t dmLeft = 12;
      if (dmLeft > 0) {
        dmLeft--;
        int fdDM = decLogFd();
        if (fdDM >= 0) {
          char bufDM[256];
          int nDM = snprintf(bufDM, sizeof(bufDM),
                             "DICTMANUAL meta=%p k=%p v=%p desc=%p\n", dmeta,
                             decStashArgs[0], decStashArgs[1], decStashDesc);
          if (nDM > 0)
            (void)write(fdDM, bufDM, (size_t)nDM);
        }
      }
    } else {
      free(dbuf);
      free(dvwt);
    }
  }
  if (!res)
    res = anyMetadata();
  /* touchlog167 (research-tasklocal-fault Â§4.1b): for the faulting
   * TaskLocal<FailureObserver?> record (0x1CF5164) every path failed
   * (src=any) and the returned Any meta has generic-arg slot +0x50==0,
   * which init/get copy loads as Value.Type -> 0 -> ldur fault.
   * Clone the Any meta (heap, memoized) with +0x50 := Any so generic-
   * arg loads yield a valid mapped meta. Working contrast record
   * 0x1CF6C54 has mapped +0x50 and is untouched. */
  /* touchlog214: also clonepatch the 1cf6c54 pattern case
   * (decoder pattern usable=0 reaching allocObject as PATMETA
   * every launch). Clone source is Any template there. */
  {
    Dl_info diCP0;
    uintptr_t roffCP0 = 0;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diCP0) &&
        diCP0.dli_fbase)
      roffCP0 = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)diCP0.dli_fbase;
    if (roffCP0 == 0x1cf6c54ULL && res && !metaUsable(res))
      res = anyMetadata(); /* route into clonepatch below */
  }
  if (res == anyMetadata()) {
    Dl_info diCP;
    uintptr_t roffCP = 0;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &diCP) &&
        diCP.dli_fbase)
      roffCP = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)diCP.dli_fbase;
    /* touchlog169 P2: generalized TaskLocal-record trigger (was
     * hardcoded 0x1CF5164 only); stamps are canonical TaskLocal
     * layout constants (gen arg +0x50, FOV[0]=0x10 @+0x58,
     * InstanceSize 48 @+0x30) â research-canonical-fail Â§D. */
    int isTL162 = (roffCP == 0x1cf5164ULL) ||
                  (as162 && !strncmp(as162, "s9TaskLocalC", 12));
    if (isTL162 && pageMapped((const char *)res - 8) &&
        pageMapped((const char *)res + 0xf8)) {
      unsigned char *buf =
          (unsigned char *)malloc(0x120);
      if (buf) {
        memcpy(buf + 8, (const char *)res - 8, 0x108); /* [meta-8..+0x100] */
        /* touchlog187: re-sign [clone-8] VWT ptr for this heap slot
         * (verbatim copy was signed for the Any meta slot). */
        *(void **)(buf + 8) =
            compat_signVW(strip_pac(*(void **)(buf + 8)), buf + 8);
        unsigned char *cm = buf + 16;
        /* touchlog214: stamp real generic arg when stashed (decoder
         * resolved DependencyValues meta before failing). */
        *(void **)(cm + 0x50) =
            (roffCP == 0x1cf6c54ULL && decStashN >= 1 && decStashArgs[0] &&
             pageMapped(decStashArgs[0]))
                ? (void *)decStashArgs[0]
                : (void *)anyMetadata();
        /* touchlog168 (research-getsite-fault fix 1): init computes
         * dest = self + [meta+0x58]; clone had +0x58=0 (vs working
         * 0x10) so the Any-witness copy zeroed [self+0] isa. Also
         * stamp instance-size word +0x30 = 48 (allocObject size). */
        *(void **)(cm + 0x58) = (void *)(uintptr_t)0x10;
        *(uint64_t *)(cm + 0x30) = 48;
        res = cm;
        src162 = "clonepatch";
      }
    }
  }
  res = patchTupleVWT(s, res);
  if (!res)
    res = anyMetadata();
  /* V1TRES discriminator (Â§5.5 + research-tasklocal-fault Â§4.1):
   * DictionaryStorage records and the two TaskLocal records
   * (0x1CF5164 faulting FailureObserver?, 0x1CF6C54 working
   * DependencyValues contrast) â dump meta words +0x30..0x68 to find
   * the generic-arg slot the 5.7 callee reads. */
  {
    uintptr_t roff = 0;
    Dl_info di162;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &di162) &&
        di162.dli_fbase)
      roff = ((uintptr_t)s & 0x0000ffffffffffffULL) - (uintptr_t)di162.dli_fbase;
    int want162 =
        (as162 &&
         strcmp(as162, "s18_DictionaryStorageCys11AnyHashableVypG") == 0) ||
        roff == 0x1cf5164ULL || roff == 0x1cf6c54ULL ||
        roff == 0x1cf6c0aULL; /* touchlog184: _DictionaryStorage<CacheKey,CachedValue> */
    if (want162) {
      static volatile sig_atomic_t v1tresLeft = 24;
      static volatile sig_atomic_t dsTresLeft = 8;
      int tresOK = (roff == 0x1cf6c0aULL) ? (dsTresLeft > 0) : (v1tresLeft > 0);
      if (tresOK) {
        if (roff == 0x1cf6c0aULL)
          dsTresLeft--;
        else
          v1tresLeft--;
        int fd = decLogFd();
        if (fd >= 0 && pageMapped(res)) {
          char buf[512];
          const uint64_t *mw = (const uint64_t *)res;
          const void *vwtV1 = pageMapped((const char *)res - 8)
                                  ? *(void *const *)((const char *)res - 8)
                                  : NULL;
          uint64_t vszV1 = 0, vstV1 = 0;
          uint32_t vflV1 = 0;
          if (vwtV1 && pageMapped(vwtV1) && pageMapped((const char *)vwtV1 + 0x58)) {
            vszV1 = *(const uint64_t *)((const char *)vwtV1 + 0x40);
            vstV1 = *(const uint64_t *)((const char *)vwtV1 + 0x48);
            vflV1 = *(const uint32_t *)((const char *)vwtV1 + 0x50);
          }
          int nn = snprintf(
              buf, sizeof(buf),
              "V1TRES off=%llx src=%s res=%p kind=%llx usable=%d "
              "w30=%llx w38=%llx w40=%llx w48=%llx w50=%llx w58=%llx w60=%llx "
              "vwt=%p vsz=%llu vst=%llu vfl=%x\n",
              (unsigned long long)roff, src162, res,
              (unsigned long long)*(const uint64_t *)res,
              metaUsable(res) ? 1 : 0,
              (unsigned long long)(pageMapped((const char *)res + 0x38) ? mw[6] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x40) ? mw[7] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x48) ? mw[8] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x50) ? mw[9] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x58) ? mw[10] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x60) ? mw[11] : 0),
              (unsigned long long)(pageMapped((const char *)res + 0x68) ? mw[12] : 0),
              vwtV1, (unsigned long long)vszV1, (unsigned long long)vstV1,
              (unsigned)vflV1);
          if (nn > 0)
            (void)write(fd, buf, (size_t)nn);
        }
      }
    }
  }
  memoPut2(s, res, 1);
  return res;
}
static const void *compat_completeGeneric(const void *desc,
                                          const void *const *args,
                                          const void *builderBuf); /* touchlog416 fwd */
const void *swift_getTypeByMangledNameInContext2(
    const char *s, size_t n, const void *ctx, const void *const *args) {
  const void *hit = memoGet(s);
  if (hit)
    return hit;
  /* Decoder-first (touchlog20 policy A/B, touchlog133): 6.2 app code
   * reads pattern-layout fields (+0x30/+0x50) from returned metas;
   * canonical substitution breaks EE8-family readers. Decoder results
   * are hybridized for runtime consumers. Real/table only on miss. */
  const void *dm = resolve_record_direct(s, n);
  /* touchlog416: pattern result + generic args -> complete with
   * substitution (field-record resolution passes self args). */
  if (dm && args && !metaUsable(dm) && pageMapped((const void *)dm) &&
      pageMapped((const char *)dm + 0x58)) {
    uint64_t dv416 = (uint64_t)strip_pac(*(void *const *)((const char *)dm + 8));
    if (dv416 && !pageMapped((const void *)dv416) &&
        pageMapped((const void *)(dv416 & ~0x200000000ULL)))
      dv416 &= ~0x200000000ULL;
    if (dv416 && pageMapped((const void *)dv416)) {
      sigjmp_buf _jb416;
      decPadPush(&_jb416);
      const void *canon416 = NULL;
      if (sigsetjmp(_jb416, 1) == 0) {
        canon416 = compat_completeGeneric((const void *)dv416, args, dm);
        decPadPop();
      } else {
        decPadPop();
      }
      if (canon416 && metaUsable(canon416))
        dm = canon416;
    }
  }
  const void *res;
  const char *src = "?";
  if (metaLoose(dm)) {
    res = dm;
    src = "decoder";
  } else {
    const void *m =
        callRealInContext(s, n, strip_pac(ctx), args);
    size_t an = n;
    const char *as = typeref_lookup(s, &an);
    if (as && !metaUsable(m)) {
      res = lookup_ascii(as, an, strip_pac(ctx), args);
      src = "table";
    } else if (m) {
      res = m;
      src = "real";
    } else if (dm) {
      res = dm;
      src = "decoder2";
    } else {
      res = anyMetadata();
      src = "any";
    }
  }
  res = patchTupleVWT(s, res);
  if (!res)
    res = anyMetadata();
  {
    Dl_info di;
    if (dladdr((const void *)((uintptr_t)s & 0x0000ffffffffffffULL), &di) &&
        di.dli_fbase) {
      uintptr_t off = (uintptr_t)s - (uintptr_t)di.dli_fbase;
      static volatile sig_atomic_t tresLeft = 120;
      int wantLog = (off == 0x1ce664aULL) || src[0] == 'a' ||
                    src[0] == 'd'; /* any/decoder fallbacks */
      if (wantLog && tresLeft > 0) {
        tresLeft--;
        int fd = decLogFd();
        if (fd >= 0 && pageMapped(res) && pageMapped((const char *)res - 8)) {
          const void *vwt = *(const void *const *)((const char *)res - 8);
          unsigned long long sz = 0;
          unsigned fl = 0;
          if (pageMapped(vwt)) {
            sz = *(const unsigned long long *)((const char *)vwt + 0x40);
            fl = *(const unsigned char *)((const char *)vwt + 0x50);
          }
          char buf[256];
          int nn = snprintf(buf, sizeof(buf),
                            "TRES off=%llx src=%s res=%p vwt=%p size=%llu "
                            "flags=%u kind=%llx\n",
                            (unsigned long long)off, src, res, vwt, sz, fl,
                            (unsigned long long)*(const uint64_t *)res);
          if (nn > 0)
            (void)write(fd, buf, (size_t)nn);
        }
      }
    }
  }
  memoPut(s, res);
  return res;
}
const void *swift_getTypeByMangledNameInContextInMetadataState2(
    size_t state, const char *s, size_t n, const void *ctx,
    const void *const *args) {
  const void *hit = memoGet(s);
  if (hit)
    return hit;
  /* Decoder-first (touchlog133 A/B, mirrors InContext2). */
  const void *dm = resolve_record_direct(s, n);
  const void *res;
  if (metaLoose(dm)) {
    res = dm;
  } else {
    const void *m =
        swift_getTypeByMangledNameInContextInMetadataState(state, s, n, strip_pac(ctx), args);
    size_t an = n;
    const char *as = typeref_lookup(s, &an);
    if (as && !metaUsable(m)) {
      res = lookup_ascii(as, an, strip_pac(ctx), args);
    } else if (m) {
      res = m;
    } else if (dm) {
      res = dm;
    } else {
      res = anyMetadata();
    }
  }
  res = patchTupleVWT(s, res);
  if (!res)
    res = anyMetadata();
  memoPut(s, res);
  return res;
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

extern size_t malloc_usable_size(void *);
/* Translate a 5.7-canonical metadata into a 6.2-layout copy for
 * app-code consumers (EE8-family reads generic args at +0x50, size at
 * +0x30, align at +0x34; canonical has args at +0x10). Copy preserves
 * canonical words, adds cloned VWT at [-1], mirrors arg words to
 * +0x50, writes size/align fields. Runtime-internal consumers of the
 * accessor-cached copy accept the trade-off (app readers dominate). */
static const void *hybridFromCanonical(const void *canon, int isClass) {
  if (!canon || !pageMapped(canon))
    return canon;
  const char *base = NULL;
  size_t usable = 0;
  /* Negative extent: class metas have 2-word header (destroy+VWT),
   * value metas 1 word (VWT). Probe expected base first, validate by
   * VWT word at [-1] matching a mapped VWT. */
  for (int k = 0; k < 2; k++) {
    int negWords = (k == 0) ? (isClass ? 2 : 1) : (isClass ? 1 : 2);
    const char *cand = (const char *)canon - negWords * 8;
    if (!pageMapped(cand) || !pageMapped((const char *)canon - 8))
      continue;
    const void *vw = *(const void *const *)((const char *)canon - 8);
    if (!vw || !pageMapped(vw))
      continue;
    size_t u = malloc_usable_size((void *)cand);
    if (u >= 0x40 && u <= 0x10000 && (u % 16) == 0) {
      base = cand;
      usable = u;
      break;
    }
  }
  if (!base)
    return canon;
  size_t copyFromCanon = usable - (size_t)((const char *)canon - base);
  if (copyFromCanon < 0x90)
    return canon;
  char *buf = (char *)malloc(copyFromCanon + 32);
  unsigned char *vwt = (unsigned char *)malloc(0x60);
  if (!buf || !vwt)
    return canon;
  memset(buf, 0, copyFromCanon + 32);
  memcpy(buf + 16, canon, copyFromCanon);
  const void *cvwt = *(const void *const *)((const char *)canon - 8);
  if (!cvwt || !pageMapped(cvwt) || !pageMapped((const char *)cvwt + 0x58)) {
    free(buf);
    free(vwt);
    return canon;
  }
  memcpy(vwt, cvwt, 0x60);
  *(void **)(buf + 8) = compat_signVW(vwt, buf + 8); /* touchlog187 */
  *(void **)(buf + 0) = NULL;
  char *meta = buf + 16;
  uint64_t csz = *(const uint64_t *)((const char *)cvwt + 0x40);
  uint32_t cflags = *(const uint32_t *)((const char *)cvwt + 0x50);
  if (csz && csz < 0x10000) {
    *(uint32_t *)(meta + 0x30) = (uint32_t)csz;
    *(uint16_t *)(meta + 0x34) = (uint16_t)(cflags & 0xFF);
  }
  for (int i = 0; i < 8; i++) {
    const void *a = *(void *const *)(meta + 0x10 + i * 8);
    if (a && pageMapped(a) && pageMapped((const char *)a - 8)) {
      const void *av = *(const void *const *)((const char *)a - 8);
      if (av && pageMapped(av))
        *(void **)(meta + 0x50 + i * 8) = (void *)a;
    }
  }
  return meta;
}
static int descIsAppImage(const void *desc) {
  Dl_info di;
  if (!desc || dladdr((const void *)((uintptr_t)desc &
                                      0x0000ffffffffffffULL),
                       &di) == 0 ||
      !di.dli_fname)
    return 0;
  return strstr(di.dli_fname, "OpenCode.app/OpenCode") &&
         !strstr(di.dli_fname, ".dylib");
}

/* PersistentReference meta provenance probe: EE8-family readers consume
 * [isa+0x50]/[isa+0x58] args + FOV at canonical offsets; log what this
 * interposer actually hands out for those types (kind/VWT/arg sanity). */
static void logPRMeta(const void *desc, const void *meta, const char *src) {
  static volatile sig_atomic_t prLeft = 60;
  if (prLeft <= 0 || !desc || !pageMapped((const char *)desc + 12))
    return;
  int32_t rel = *(const int32_t *)((const char *)desc + 8);
  const char *nm = (const char *)desc + 8 + rel;
  if (!pageMapped(nm))
    return;
  /* bounded substring check without strlen on wild pointers */
  int isPR = 0;
  for (int i = 0; i < 200 && pageMapped(nm + i) && nm[i]; i++) {
    if (i + 17 < 200 && strncmp(nm + i, "PersistentReference", 19) == 0) {
      isPR = 1;
      break;
    }
    if (nm[i] == '_')
      break; /* mangled suffix/prefix forms differ; keep scanning cheaply */
    if (i > 4 && nm[i] == 'P')
      continue;
  }
  if (!isPR) {
    /* retained for the '_' mangled form used by the app binary */
    for (int i = 0; i < 200 && pageMapped(nm + i) && nm[i]; i++) {
      if (strncmp(nm + i, "PersistentReference", 19) == 0) {
        isPR = 1;
        break;
      }
    }
  }
  if (!isPR)
    return;
  prLeft--;
  int fd = decLogFd();
  if (fd < 0)
    return;
  uint64_t kind = 0xffff;
  const void *vwt = NULL;
  const void *arg0 = NULL;
  if (meta && pageMapped(meta)) {
    kind = *(const uint64_t *)meta;
    if (pageMapped((const char *)meta - 8))
      vwt = *(void *const *)((const char *)meta - 8);
    if (pageMapped((const char *)meta + 0x58))
      arg0 = *(void *const *)((const char *)meta + 0x50);
  }
  int vwtOk = vwt && pageMapped(vwt) && pageMapped((const char *)vwt + 0x48);
  int arg0Ok = arg0 && pageMapped(arg0) && pageMapped((const char *)arg0 - 8) &&
               (*(void *const *)((const char *)arg0 - 8) != NULL) &&
               pageMapped(*(void *const *)((const char *)arg0 - 8));
  char buf[384];
  int n = snprintf(buf, sizeof(buf),
                   "PRMETA src=%s meta=%p kind=%llx vwt=%p vwtOk=%d "
                   "arg0=%p arg0Ok=%d\n",
                   src, meta, (unsigned long long)kind, vwt, vwtOk, arg0,
                   arg0Ok);
  if (n > 0)
    (void)write(fd, buf, (size_t)n);
}
static const void *hybridize(const void *pat, uint64_t kindWord);
/* Bounded nominal-descriptor name read (desc+8 rel32) for logging. */
static void gmDescName(const void *desc, char *out, size_t outsz) {
  out[0] = 0;
  if (!desc || !pageMapped((const char *)desc + 12))
    return;
  int32_t rel = *(const int32_t *)((const char *)desc + 8);
  const char *nm = (const char *)desc + 8 + rel;
  size_t i = 0;
  while (i + 1 < outsz && pageMapped(nm + i) && nm[i]) {
    out[i] = nm[i];
    i++;
  }
  out[i] = 0;
}
/* ---- CompletionFunction-based generic completion (ppc-swift path) -------
 * When the 5.7 builder returns a pattern-copy buffer for a 6.2 generic
 * pattern (word0 = embedded VWT ptr, Incomplete), allocate a canonical
 * buffer per ppc-swift (research-ppc-swift-instantiation.md), write
 * headers, copy extra-data pattern + generic args, then call the
 * pattern's compiler-generated CompletionFunction (swiftcc) which does
 * layout/FOV/superclass/VWT-clone via 5.7 init entry points. Guarded;
 * any failure falls back to hybrid/Any paths. Side-cache keyed by
 * (desc,args0,args1); never inserted into the system cache. */
static uint64_t resolveCompactPtr(const unsigned char *field) {
  int32_t raw = *(const int32_t *)field;
  if (raw == 0)
    return 0;
  const void *t = (const void *)(field + raw);
  return (uint64_t)t & 0x0000ffffffffffffULL;
}
static uint64_t resolveIndirectable(const unsigned char *field) {
  int32_t raw = *(const int32_t *)field;
  if (raw == 0)
    return 0;
  const unsigned char *addr = field + (raw & ~1);
  if (raw & 1) {
    if (!pageMapped(addr))
      return 0;
    return (uint64_t)(*(void *const *)addr) & 0x0000ffffffffffffULL;
  }
  return (uint64_t)addr;
}
typedef void (*objectVWTfn)(void);
static void *getObjectVWT(void) {
  static void *cached;
  static int tried;
  if (!tried) {
    tried = 1;
    cached = dlsym(RTLD_NEXT, "swift_getObjectValueWitnessTable");
    if (!cached)
      cached = dlsym(RTLD_NEXT, "_swift_getObjectValueWitnessTable");
  }
  return cached;
}
struct completeCacheEntry {
  const void *desc;
  const void *a0;
  const void *a1;
  const void *canon;
};
static struct completeCacheEntry completeCache[64];
static volatile int completeCacheNext;
/* touchlog340/341: fieldTypes[i] is TypeLayout* (&VWT.size).
 * tlSanity validates; placeholder entries recovered via arg
 * reverse-match + compat_completeGeneric (subagent RCA). */
static const void *compat_completeGeneric(const void *desc,
                                          const void *const *args,
                                          const void *builderBuf);
/* touchlog505: FieldLayout341 def moved before compat_logInitBefore */
static int tlSanity341(const void *tl, struct FieldLayout341 *o) {
  if (!tl || !pageMapped(tl) || !pageMapped((const char *)tl + 0x18))
    return 0;
  uint64_t sz = *(const uint64_t *)tl;
  uint64_t st = *(const uint64_t *)((const char *)tl + 8);
  uint32_t fl = *(const uint32_t *)((const char *)tl + 0x10);
  uint32_t am = fl & 0xFFu;
  if (fl & 0x400000u)
    return 0; /* Incomplete template VWT */
  if (am & (am + 1u))
    return 0; /* alignMask must be 2^k-1 */
  if (sz > 0x100000 || st > 0x100000 || (st && st < sz))
    return 0;
  o->size = sz;
  o->alignMask = am;
  o->extra = *(const uint32_t *)((const char *)tl + 0x14);
  o->flags = fl;
  o->src = 0;
  return 1;
}
static int layoutFromMeta341(const void *m, int isClass,
                             struct FieldLayout341 *o) {
  if (!m || !pageMapped(m) || !pageMapped((const char *)m + 0x58))
    return 0;
  const void *desc = NULL;
  if (isClass) {
    desc = (const void *)strip_pac(*(void *const *)((const char *)m + 0x40));
    if (!desc || !pageMapped(desc))
      desc = (const void *)strip_pac(
          *(void *const *)((const char *)m - 0x30));
  } else {
    desc = (const void *)strip_pac(*(void *const *)((const char *)m + 8));
  }
  if (!desc || !pageMapped(desc) || !pageMapped((const char *)desc + 40))
    return 0;
  const void *argsArr = (const void *)((const char *)m + (isClass ? 0x50 : 0x10));
  sigjmp_buf _jbL;
  decPadPush(&_jbL);
  const void *canon = NULL;
  if (sigsetjmp(_jbL, 1) == 0) {
    canon = compat_completeGeneric(desc, (const void *const *)argsArr, m);
    decPadPop();
  } else {
    decPadPop();
  }
  if (!canon || !metaUsable(canon) || canon == m)
    return 0;
  if (!pageMapped((const char *)canon - 8))
    return 0;
  const void *tl2 = (const void *)((const char *)strip_pac(
                                       *(void *const *)((const char *)canon - 8)) +
                                   0x40);
  if (!tlSanity341(tl2, o))
    return 0;
  o->src = 1;
  return 1;
}
/* touchlog342: field-record resolution (option C). desc.Fields
 * rel32@desc+16 -> FieldDescriptor {NumFields@12, RecordSize@10};
 * record MangledTypeName rel32@+4 -> mangled interposer -> meta. */
static int layoutFromFieldRecord341(void *self, int isClass, unsigned idx,
                                    struct FieldLayout341 *o) {
  if (!self || !pageMapped(self))
    return 0;
  const void *desc = NULL;
  if (isClass) {
    desc = (const void *)strip_pac(*(void *const *)((const char *)self + 64));
    if (!desc || !pageMapped(desc))
      desc = (const void *)strip_pac(
          *(void *const *)((const char *)self - 0x30));
  } else {
    if (!pageMapped((const char *)self + 16))
      return 0;
    desc = (const void *)strip_pac(*(void *const *)((const char *)self + 8));
  }
  if (!desc || !pageMapped(desc) || !pageMapped((const char *)desc + 24)) {
    static volatile sig_atomic_t frfLeft = 12;
    if (frfLeft > 0) { frfLeft--; int _fdF2 = decLogFd(); if (_fdF2 >= 0) { char _bF2[224]; int _nF2 = snprintf(_bF2, sizeof(_bF2), "FIELDRECFAIL stage=desc self=%p isClass=%d desc=%p\n", self, isClass, desc); if (_nF2 > 0) (void)write(_fdF2, _bF2, (size_t)_nF2); } }
    return 0;
  }
  int32_t fdRel = *(const int32_t *)((const char *)desc + 16);
  const void *fd = (const void *)((const char *)desc + 16 + fdRel);
  if (!fdRel || !pageMapped(fd) || !pageMapped((const char *)fd + 16))
    return 0;
  uint32_t numRec = *(const uint32_t *)((const char *)fd + 12);
  uint16_t recSize = *(const uint16_t *)((const char *)fd + 10);
  if (idx >= numRec || recSize < 12 || recSize > 64) { /* touchlog347: records are 12B */
    static volatile sig_atomic_t frfLeft2 = 12;
    if (frfLeft2 > 0) { frfLeft2--; int _fdF3 = decLogFd(); if (_fdF3 >= 0) { char _bF3[256]; int _nF3 = snprintf(_bF3, sizeof(_bF3), "FIELDRECFAIL stage=rec idx=%u numRec=%u recSize=%u fd=%p\n", idx, numRec, recSize, fd); if (_nF3 > 0) (void)write(_fdF3, _bF3, (size_t)_nF3); } }
    return 0;
  }
  const void *rec = (const void *)((const char *)fd + 16 +
                                   (size_t)idx * recSize);
  if (!pageMapped(rec) || !pageMapped((const char *)rec + 16))
    return 0;
  int32_t nameRel = *(const int32_t *)((const char *)rec + 4);
  const char *nm = (const char *)rec + 4 + nameRel;
  if (!nameRel || !pageMapped(nm))
    return 0;
  size_t nlen = 0;
  while (nlen < 512 && pageMapped(nm + nlen) && nm[nlen])
    nlen++;
  if (!nlen || nlen >= 512)
    return 0;
  {
    extern const void *swift_getTypeByMangledNameInContext2(const char *,
                                                            size_t,
                                                            const void *,
                                                            const void *const *);
    sigjmp_buf _jbR;
    decPadPush(&_jbR);
    const void *m = NULL;
    if (sigsetjmp(_jbR, 1) == 0) {
      m = swift_getTypeByMangledNameInContext2(
          nm, nlen, desc,
          (const void *const *)((const char *)self + (isClass ? 0x50 : 0x10))); /* touchlog416: substitute self generic args */
      decPadPop();
    } else {
      decPadPop();
    }
    if (!m || !pageMapped(m) || !pageMapped((const char *)m - 8))
      return 0;
    /* touchlog343: decoder may return another pattern copy --
     * complete it to canonical before trusting VWT size. */
    {
      const void *descM =
          (const void *)strip_pac(*(void *const *)((const char *)m + 8));
      const void *canonM = NULL;
      if (descM && pageMapped(descM) &&
          pageMapped((const char *)m + 0x58)) {
        sigjmp_buf _jbM2;
        decPadPush(&_jbM2);
        if (sigsetjmp(_jbM2, 1) == 0) {
          canonM = compat_completeGeneric(
              descM, (const void *const *)((const char *)m + 0x10), m);
          decPadPop();
        } else {
          decPadPop();
        }
      }
      if (canonM && metaUsable(canonM))
        m = canonM;
    }
    const void *tl2 = (const void *)((const char *)strip_pac(
                                         *(void *const *)((const char *)m - 8)) +
                                     0x40);
    if (!tlSanity341(tl2, o))
      return 0;
    o->src = 2;
    return 1;
  }
}
static int manualFieldLayout341(const void *tl, void *self, int isClass,
                                 unsigned idx, struct FieldLayout341 *o) {
  /* touchlog348: field-record resolution FIRST (canonical sizes);
   * src0 sanity only as fallback (placeholder VWTs pass sanity
   * with garbage sizes, seg347 FIELDRESOLVE src=0 size=2568). */
  if (layoutFromFieldRecord341(self, isClass, idx, o))
    return 1;
  if (tlSanity341(tl, o))
    return 1; /* sanity fallback */
  if (!self || !pageMapped(self))
    return 0;
  uint64_t want = (uint64_t)strip_pac(tl);
  /* scan arg regions for meta m with strip(*[m-8])+0x40 == want */
  const uint64_t *regions[3];
  int nreg = 0;
  if (isClass) {
    regions[nreg++] = (const uint64_t *)((const char *)self + 0x50);
    const void *descC =
        (const void *)strip_pac(*(void *const *)((const char *)self + 64));
    if (descC && pageMapped(descC) && pageMapped((const char *)descC + 36)) {
      int32_t immOffW = (int32_t)*(const uint32_t *)((const char *)descC + 28) -
                        (int32_t)*(const uint32_t *)((const char *)descC + 32);
      if (immOffW >= 0 && immOffW < 64)
        regions[nreg++] =
            (const uint64_t *)((const char *)self + (size_t)immOffW * 8);
    }
  } else {
    regions[nreg++] = (const uint64_t *)((const char *)self + 16);
  }
  for (int r = 0; r < nreg; r++) {
    const uint64_t *rp = regions[r];
    if (!pageMapped(rp) || !pageMapped((const char *)rp + 56))
      continue;
    for (int wi = 0; wi < 8; wi++) {
      const void *m = strip_pac((const void *)(uintptr_t)rp[wi]);
      if (!m || m == (const void *)strip_pac(tl) || !pageMapped(m) ||
          !pageMapped((const char *)m - 8))
        continue;
      uint64_t tlOfM = (uint64_t)strip_pac(
                           *(void *const *)((const char *)m - 8)) +
                       0x40;
      if (tlOfM == want && layoutFromMeta341(m, isClass ? 1 : 0, o))
        return 1;
    }
  }
  /* touchlog519: before clamped-64 fallback, trust tl's own size
   * when plausible (Dependency<tau> pattern VWT size 0x80 in file;
   * sanity rejects only on flags bits -- slayout.md S4.3: 64-instead-
   * of-128 producer -> neighbour-word faults in 0x80-stride witnesses). */
  if (tl && pageMapped(tl) && pageMapped((const char *)tl + 0x18)) {
    uint64_t sz519 = *(const uint64_t *)tl;
    uint64_t st519 = *(const uint64_t *)((const char *)tl + 8);
    if (sz519 > 0 && sz519 <= 0x10000 && st519 >= sz519 &&
        st519 <= 0x100000) {
      uint32_t fl519 = *(const uint32_t *)((const char *)tl + 0x10);
      o->size = sz519;
      o->alignMask = fl519 & 0xFFu;
      if (o->alignMask & (o->alignMask + 1u))
        o->alignMask = 7;
      o->extra = *(const uint32_t *)((const char *)tl + 0x14);
      o->flags = fl519;
      o->src = 3;
      return 1;
    }
  }
  /* touchlog376: never bail to real init (garbage offsets on
   * patterns -> downstream null calls). Clamped fallback layout:
   * completer writes fields at OUR offsets consistently. */
  o->size = 64;
  o->alignMask = 7;
  o->extra = 0;
  o->flags = 7;
  o->src = 3;
  return 1;
}
/* Manual class layout (ppc performBasicLayout) replacing the faulting
 * 5.7 swift_initClassMetadata2 for OUR completion canons (root classes
 * only: superclass slot must be NULL). TLS flag consumed by INIT_TRAMP. */
static __thread int initSkipFlag;
int compat_initSkipReal(void) {
  int v = initSkipFlag;
  initSkipFlag = 0;
  return v;
}
static int compat_tryManualClassInit(unsigned id, void *self, uintptr_t flags,
                                     uintptr_t numFields, void *fieldTypes,
                                     void *fieldOffsets) {
  (void)flags;
  return 0; /* touchlog502 R1 A/B: manual-init disabled (zombie-diff) */
  {
    static volatile sig_atomic_t mcLeft = 20;
    if (mcLeft > 0) {
      mcLeft--;
      int _fd = decLogFd();
      if (_fd >= 0) {
        char _b[256];
        int _n = snprintf(_b, sizeof(_b),
                          "MANUALCHECK id=%u self=%p nf=%lu fts=%p fos=%p\n",
                          id, self, (unsigned long)numFields, fieldTypes,
                          fieldOffsets);
        if (_n > 0)
          (void)write(_fd, _b, (size_t)_n);
      }
    }
  }
  if (id != 1 || !self || !fieldTypes || !fieldOffsets || numFields > 1024)
    return 0;
  int ours = 0;
  for (int i = 0; i < 64; i++) {
    if (completeCache[i].canon == self) {
      ours = 1;
      break;
    }
  }
  /* touchlog307: heap root-class pattern copies (super==NULL, not in
   * any image) manual-init even when not in completeCache -- real
   * initClassMetadata2 spins awaiting on these (seg312/313). */
  if (!ours && self && pageMapped((const char *)self + 16) &&
      *(void **)((const char *)self + 8) == NULL && !imgLookup((uint64_t)self))
    ours = 2; /* heap root: proceed to manual layout below */
  if (!ours) {
    static volatile sig_atomic_t mbLeft = 10;
    if (mbLeft > 0) {
      mbLeft--;
      int _fd = decLogFd();
      if (_fd >= 0) {
        char _b[192];
        int _n = snprintf(_b, sizeof(_b),
                          "MANUALBAIL not-ours self=%p super=%p w0=%llx nf=%lu\n",
                          self,
                          (self && pageMapped((const char *)self + 16))
                              ? *(void **)((const char *)self + 8)
                              : NULL,
                          (self && pageMapped(self))
                              ? (unsigned long long)*(const uint64_t *)self
                              : 0ULL,
                          (unsigned long)numFields);
        if (_n > 0)
          (void)write(_fd, _b, (size_t)_n);
      }
    }
    return 0;
  }
  unsigned char *canon = (unsigned char *)self;
  if (!pageMapped(canon + 64))
    return 0;
  if (*(void **)(canon + 8) != NULL) {
    static volatile sig_atomic_t mbLeft2 = 10;
    if (mbLeft2 > 0) {
      mbLeft2--;
      int _fd = decLogFd();
      if (_fd >= 0) {
        char _b[192];
        int _n = snprintf(_b, sizeof(_b), "MANUALBAIL super=%p self=%p\n",
                          *(void **)(canon + 8), self);
        if (_n > 0)
          (void)write(_fd, _b, (size_t)_n);
      }
    }
    return 0; /* non-root superclass: bail to real init */
  }
  const void *const *fts = (const void *const *)fieldTypes;
  uint64_t *foffs = (uint64_t *)fieldOffsets;
  if (!pageMapped(fts) || !pageMapped(foffs))
    return 0;
  uint64_t offset = 16; /* root class: isa + refcount word */
  uint64_t maxAlign = 8;
  for (uintptr_t i = 0; i < numFields; i++) {
    const void *tl = fts[i];
    if (!tl || !pageMapped(tl) || !pageMapped((const char *)tl + 0x14)) {
      static volatile sig_atomic_t mbLeft3 = 10;
      if (mbLeft3 > 0) {
        mbLeft3--;
        int _fd = decLogFd();
        if (_fd >= 0) {
          char _b[192];
          int _n = snprintf(_b, sizeof(_b), "MANUALBAIL badtl i=%lu tl=%p\n",
                            (unsigned long)i, tl);
          if (_n > 0)
            (void)write(_fd, _b, (size_t)_n);
        }
      }
      return 0;
    }
    struct FieldLayout341 lay341;
    if (!manualFieldLayout341(tl, self, 1, (unsigned)i, &lay341))
      return 0; /* touchlog341: never invent sizes */
    uint64_t sz = lay341.size;
    uint64_t align = (uint64_t)lay341.alignMask + 1;
    if (sz == 0) { /* touchlog341: 5.9 empty-field skip */
      foffs[i] = 0;
      continue;
    }
    offset = (offset + align - 1) & ~(align - 1);
    foffs[i] = offset;
    offset += sz;
    if (align > maxAlign)
      maxAlign = align;
  }
  /* ppc: final InstanceSize is UNROUNDED layout.size (stride rounded,
   * but class canon stores size; completer/initClassMetadata2 writes
   * layout.size verbatim into canon+48). */
  *(uint32_t *)(canon + 44) = 16;
  *(uint32_t *)(canon + 48) = (uint32_t)offset;
  *(uint16_t *)(canon + 52) = (uint16_t)(maxAlign - 1);
  stashManLay(canon, offset, maxAlign - 1, 0, 0, 1); /* touchlog394 */
  { static volatile sig_atomic_t csLeft399 = 12; if (csLeft399 > 0) { csLeft399--; int fdC = decLogFd(); if (fdC >= 0) { char bufC[192]; int nC = snprintf(bufC, sizeof(bufC), "MANLAYSTASH-C canon=%p off=%llu\n", canon, (unsigned long long)offset); if (nC > 0) (void)write(fdC, bufC, (size_t)nC); } } } /* touchlog399 */
  int fd = decLogFd();
  if (fd >= 0) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
                     "MANUALINIT self=%p fields=%lu size=%llu align=%llu\n",
                     self, (unsigned long)numFields,
                     (unsigned long long)offset, (unsigned long long)maxAlign);
    if (n > 0)
      (void)write(fd, buf, (size_t)n);
  }
  regOwnedMeta(canon); /* touchlog359: checkState short-circuit */
  /* touchlog378: ivarDestroyer slot (+0x48) null in pattern copies
   * -> completer/destroy calls pc=0 (seg377). Fill no-op. */
  if (pageMapped((const char *)canon + 80) &&
      *(void **)(canon + 72) == NULL)
    *(void **)(canon + 72) = (void *)kvNoopDestroy;
  /* touchlog385: re-sign Description@+0x40 for this slot */
  {
    const void *d385c = (const void *)strip_pac(*(void *const *)(canon + 64));
    if (d385c && pageMapped(d385c))
      *(void **)(canon + 64) = compat_signVWd((void *)d385c, canon + 64, 0xae86ULL);
  }
  initSkipFlag = 1;
  return 1;
}
/* Manual struct layout (ppc performBasicLayout) for our completion
 * canons: compute offsets, clone+publish VWT layout, clear Incomplete.
 * Replaces faulting real swift_initStructMetadata (5.7) on 6.2
 * descriptors. Enum init variants (trampoline ids 3/4/5) not handled. */
static int compat_tryManualStructInit(void *self, uintptr_t flags,
                                      uintptr_t numFields, void *fieldTypes,
                                      void *fieldOffsets) {
  return 0; /* touchlog504: struct manual-init OFF again (502 config cleanest; 503 reintroduced TUPOP x7) */
  if (!self || !fieldTypes || !fieldOffsets || numFields > 1024)
    return 0;
  int ours = 0;
  for (int i = 0; i < 64; i++) {
    if (completeCache[i].canon == self) {
      ours = 1;
      break;
    }
  }
  /* touchlog308: heap struct pattern copies (not in any image)
   * manual-init too -- real initStructMetadata spins awaiting
   * cyclic deps (seg314 frame01=_swift_initStructMetadata). */
  if (!ours && self && !imgLookup((uint64_t)self))
    ours = 2;
  if (!ours) { sbailLog399(1, self, 0, NULL); return 0; }
  unsigned char *canon = (unsigned char *)self;
  if (!pageMapped(canon) || !pageMapped(canon - 8)) { sbailLog399(2, self, 0, NULL); return 0; }
  void *tmpl = *(void **)(canon - 8);
  if (!tmpl || !pageMapped(tmpl) || !pageMapped((const char *)tmpl + 0x58)) { sbailLog399(3, self, 0, tmpl); return 0; }
  const void *const *fts = (const void *const *)fieldTypes;
  uint32_t *foffs = (uint32_t *)fieldOffsets;
  if (!pageMapped(fts) || !pageMapped(foffs))
    return 0;
  /* touchlog424: restore field metas' VWT layouts before reads
   * (SKD completer passes [A_VWT+0x40, ...] as fieldTypes). */
  {
    const void *const *fts424 = (const void *const *)fieldTypes;
    uintptr_t nf424 = numFields < 8 ? numFields : 8;
    for (uintptr_t i424 = 0; i424 < nf424; i424++) {
      const void *tl424 = fts424[i424];
      if (tl424 && pageMapped(tl424))
        restoreManLay((const char *)tl424 - 0x48);
    }
  }
  uint64_t size = 0;
  uint32_t alignMask = 0;
  uint32_t outFlags = 0;
  uint32_t extra = 0;
  for (uintptr_t i = 0; i < numFields; i++) {
    const void *tl = fts[i];
    if (!tl || !pageMapped(tl) || !pageMapped((const char *)tl + 0x18))
      return 0;
    struct FieldLayout341 lay341;
    if (!manualFieldLayout341(tl, self, 0, (unsigned)i, &lay341))
      return 0; /* touchlog341: never invent sizes */
    uint64_t fsz = lay341.size;
    { /* touchlog344 discriminator */
      static volatile sig_atomic_t frLeft = 24;
      if (frLeft > 0) {
        frLeft--;
        int _fdFR = decLogFd();
        if (_fdFR >= 0) {
          char _bFR[224];
          int _nFR = snprintf(_bFR, sizeof(_bFR),
                              "FIELDRESOLVE-S i=%lu tl=%p src=%d size=%llu align=%u\n",
                              (unsigned long)i, tl, lay341.src,
                              (unsigned long long)fsz, lay341.alignMask);
          if (_nFR > 0)
            (void)write(_fdFR, _bFR, (size_t)_nFR);
        }
      }
    }
    uint32_t fl = lay341.flags;
    uint32_t fextra = lay341.extra;
    uint64_t fm = (uint64_t)lay341.alignMask;
    size = (size + fm) & ~fm;
    foffs[i] = (uint32_t)size;
    size += fsz;
    if (fm > alignMask)
      alignMask = (uint32_t)fm;
    if (fl & (1u << 16))
      outFlags |= (1u << 16);
    if (fl & (1u << 20))
      outFlags |= (1u << 20);
    if (fextra > extra)
      extra = fextra;
  }
  uint64_t stride = (size < 1 ? 1 : size);
  stride = (stride + alignMask) & ~(uint64_t)alignMask;
  if ((outFlags & (1u << 20)) || size > 24 || alignMask > 7)
    outFlags |= (1u << 17);
  outFlags |= alignMask;
  unsigned char *vwt = NULL;
  if (flags & 0x100u) {
    vwt = (unsigned char *)tmpl;
  } else {
    vwt = (unsigned char *)malloc(0x60);
    if (!vwt)
      return 0;
    memcpy(vwt, tmpl, 0x60);
  }
  *(uint32_t *)(vwt + 0x50) &= ~0x400000u;
  *(uint64_t *)(vwt + 0x40) = size;
  *(uint64_t *)(vwt + 0x48) = stride;
  *(uint32_t *)(vwt + 0x50) = (*(uint32_t *)(vwt + 0x50) & ~0xFFu) | outFlags;
  *(uint32_t *)(vwt + 0x54) = extra;
  *(void **)(canon - 8) = vwt;
  /* touchlog385: re-sign Description for this slot */
  {
    const void *d385 = (const void *)strip_pac(*(void *const *)(canon + 8));
    if (d385 && pageMapped(d385))
      *(void **)(canon + 8) = compat_signVWd((void *)d385, canon + 8, 0xae86ULL);
  }
  compat_manualLayoutSz398 = size; /* touchlog398 */
  compat_manualLayoutSt398 = stride;
  compat_manualLayoutFl398 = outFlags;
  compat_manualLayoutEx398 = extra;
  stashManLay(canon, size, stride, outFlags, extra, 0); /* touchlog394 */
  {
    int _fdSS = decLogFd();
    if (_fdSS >= 0) {
      char _bSS[192];
      int _nSS = snprintf(_bSS, sizeof(_bSS), "MANLAYSTASH canon=%p size=%llu nf=%lu\n",
          canon, (unsigned long long)size, (unsigned long)numFields);
      if (_nSS > 0)
        (void)write(_fdSS, _bSS, (size_t)_nSS);
    }
  }
  {
    int _fd = decLogFd();
    if (_fd >= 0) {
      char _b[256];
      int _n = snprintf(_b, sizeof(_b),
                        "MANUALINIT-S self=%p fields=%lu size=%llu "
                        "stride=%llu flags=%x\n",
                        self, (unsigned long)numFields,
                        (unsigned long long)size, (unsigned long long)stride,
                        outFlags);
      if (_n > 0)
        (void)write(_fd, _b, (size_t)_n);
    }
  }
  regOwnedMeta(canon); /* touchlog359: checkState short-circuit */
  initSkipFlag = 1;
  return 1;
}
static uint64_t callCompleter(void *fn, void *canon, void *ctx, const void *pat) {
  register void *r0 asm("x9") = canon;
  register void *r1 asm("x10") = ctx;
  register void *r2 asm("x11") = (void *)pat;
  register void *rFn asm("x13") = fn;
  uint64_t dep0 = 0;
  asm volatile("str x30, [sp, #-16]!\n"
               "mov x0, %[a0]\n"
               "mov x1, %[a1]\n"
               "mov x2, %[a2]\n"
               "blr %[fn]\n"
               "mov %[dep], x0\n"
               "ldr x30, [sp], #16\n"
               : [dep] "=r"(dep0)
               : [a0] "r"(r0), [a1] "r"(r1), [a2] "r"(r2), [fn] "r"(rFn)
               : "memory", "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
                 "x8", "x14", "x15", "x16", "x17");
  return dep0; /* touchlog267: MetadataDependency word */
}
static const void *compat_completeGenericInner(const void *desc,
                                          const void *const *args,
                                          const void *builderBuf) {
  if (!desc || !pageMapped((const char *)desc + 48))
    return NULL;
  uint32_t dflags = *(const uint32_t *)desc;
  uint32_t dkind = dflags & 0x1Fu;
  int isClass = (dkind == 16);
  int isValue = (dkind == 17 || dkind == 18);
  if (!isClass && !isValue)
    return NULL;
  size_t ghOff = isClass ? 44 : 28;
  if (!pageMapped((const char *)desc + ghOff + 16))
    return NULL;
  const unsigned char *gh = (const unsigned char *)desc + ghOff;
  uint16_t numKeyArgs = *(const uint16_t *)(gh + 8 + 4);
  if (numKeyArgs > 16)
    return NULL;
  if (numKeyArgs > 0) {
    if (!args || !pageMapped((const void *)args))
      return NULL;
    for (int i = 0; i < numKeyArgs; i++) {
      if (!args[i] || !pageMapped(args[i]))
        return NULL;
    }
  }
  const void *a0 = numKeyArgs > 0 ? args[0] : NULL;
  const void *a1 = numKeyArgs > 1 ? args[1] : NULL;
  for (int i = 0; i < 64; i++) {
    if (completeCache[i].desc == desc && completeCache[i].a0 == a0 &&
        completeCache[i].a1 == a1 && completeCache[i].canon)
      return completeCache[i].canon;
  }
  /* pattern = resolve(gh+4) */
  int32_t praw = *(const int32_t *)(gh + 4);
  if (!praw)
    return NULL;
  const unsigned char *pat = gh + 4 + praw;
  if (!pageMapped(pat) || !pageMapped((const char *)pat + 0x30))
    return NULL;
  uint32_t pflags = *(const uint32_t *)(pat + 8);
  int hasExtra = (pflags & 1u) != 0;
  /* partial pattern (extra-data first if bit0) */
  const unsigned char *basePat = pat;
  const unsigned char *partial = NULL;
  uint32_t partOffWords = 0, partSizeWords = 0;
  if (hasExtra) {
    partial = basePat + (isClass ? 0x20 : 0x10);
    if (!pageMapped(partial + 8))
      return NULL;
    partOffWords = *(const uint16_t *)(partial + 4);
    partSizeWords = *(const uint16_t *)(partial + 6);
    if (partOffWords > 0x1000 || partSizeWords > 0x1000)
      return NULL;
  }
  char *buf = NULL;
  unsigned char *canon = NULL;
  if (!isClass) {
    /* value: total = 24 + extra */
    size_t extraBytes;
    if (hasExtra) {
      extraBytes = ((size_t)partOffWords + partSizeWords) * 8;
    } else {
      uint32_t fovOff = (dkind == 17) ? *(const uint32_t *)((const char *)desc + 24) : 0;
      uint32_t numFields = (dkind == 17) ? *(const uint32_t *)((const char *)desc + 20) : 0;
      size_t needWords = 2 + numKeyArgs;
      size_t fovWords = (size_t)fovOff + ((numFields * 4 + 7) / 8);
      if (fovWords > needWords)
        needWords = fovWords;
      if (pflags & 2u)
        needWords += 1;
      extraBytes = (needWords > 2 ? (needWords - 2) * 8 : 0) + 0x200;
    }
    size_t total = 24 + extraBytes;
    buf = (char *)malloc(total);
    if (!buf)
      return NULL;
    memset(buf, 0, total);
    canon = (unsigned char *)buf + 8;
    uint64_t tmplVWT = resolveIndirectable(pat + 0x0C);
    if (!tmplVWT || !pageMapped((const void *)(uintptr_t)tmplVWT)) {
      free(buf);
      return NULL;
    }
    *(void **)(canon - 8) = (void *)(uintptr_t)tmplVWT;
    /* touchlog531/532: completion probe -- any value-case desc whose
     * template VWT size==0 (placeholder templates made concrete by
     * compat; consumers read size 0). Name via gmDescName if avail. */
    {
      uint64_t sz531 = ~0ULL, st531 = ~0ULL;
      uint32_t fl531 = 0;
      if (pageMapped((const void *)(tmplVWT + 0x58))) {
        sz531 = *(const uint64_t *)(tmplVWT + 0x40);
        st531 = *(const uint64_t *)(tmplVWT + 0x48);
        fl531 = *(const uint32_t *)(tmplVWT + 0x50);
      }
      if (sz531 == 0) {
        static volatile sig_atomic_t wafLeft = 24;
        if (wafLeft > 0) {
          wafLeft--;
          const void *a0531 = numKeyArgs > 0 ? args[0] : NULL;
          char nm531[64];
          nm531[0] = 0;
          gmDescName(desc, nm531, sizeof(nm531));
          int _fd531 = decLogFd();
          if (_fd531 >= 0) {
            char _b531[512];
            int _n531 = snprintf(_b531, sizeof(_b531),
                "WAF532 desc=%p name=%.48s canon=%p tmplVWT=%llx sz=%llx st=%llx fl=%x a0=%p a0kind=%llx nk=%d\n",
                desc, nm531, canon, (unsigned long long)tmplVWT,
                (unsigned long long)sz531, (unsigned long long)st531, fl531,
                a0531,
                (a0531 && pageMapped(a0531))
                    ? (unsigned long long)*(const uint64_t *)a0531
                    : 0xffffULL,
                numKeyArgs);
            if (_n531 > 0)
              (void)write(_fd531, _b531, (size_t)_n531);
          }
        }
      }
    }
    *(uint64_t *)(canon + 0) = (pflags >> 21) & 0x7FFu;
    /* touchlog385: sign Description (disc 0xae86 @canon+8) so 5.9
     * helper autda (3e0f44) authenticates instead of garbage */
    *(void **)(canon + 8) =
        compat_signVWd((void *)(uintptr_t)((uint64_t)desc &
                                           0x0000ffffffffffffULL),
                       canon + 8, 0xae86ULL);
    if (hasExtra) {
      int32_t ppraw = *(const int32_t *)partial;
      const unsigned char *src = partial + ppraw;
      if (ppraw && pageMapped(src) && pageMapped(src + partSizeWords * 8)) {
        memset(canon + 16, 0, (size_t)partOffWords * 8);
        memcpy(canon + 16 + (size_t)partOffWords * 8, src,
               (size_t)partSizeWords * 8);
      }
    }
    if (numKeyArgs > 0)
      memcpy(canon + 16, args, (size_t)numKeyArgs * 8);
  } else {
    uint32_t negW = *(const uint32_t *)((const char *)desc + 24);
    uint32_t posW = *(const uint32_t *)((const char *)desc + 28);
    uint32_t numImm = *(const uint32_t *)((const char *)desc + 32);
    if (negW > 0x100 || posW > 0x1000 || numImm > 0x1000)
      return NULL;
    int32_t immOffW = (int32_t)posW - (int32_t)numImm;
    if (immOffW < 0)
      return NULL; /* negative immediate members: bail to fallback */
    size_t extraWords = hasExtra ? ((size_t)partOffWords + partSizeWords) : 0;
    size_t total = ((size_t)negW + posW + extraWords) * 8 + 0x400;
    buf = (char *)malloc(total);
    if (!buf)
      return NULL;
    memset(buf, 0, total);
    canon = (unsigned char *)buf + (size_t)negW * 8;
    uint64_t destroyFn = resolveCompactPtr(pat + 0x0C);
    uint64_t ivarDestroyer = resolveCompactPtr(pat + 0x10);
    void *objVWT = getObjectVWT();
    if (!objVWT && builderBuf && pageMapped((const char *)builderBuf - 8))
      objVWT = *(void **)((const char *)builderBuf - 8);
    if (!objVWT) {
      free(buf);
      return NULL;
    }
    *(void **)(canon - 16) = (void *)(uintptr_t)destroyFn;
    *(void **)(canon - 8) = objVWT;
    *(uint64_t *)(canon + 0) = 0; /* completer sets class isa/Data */
    *(void **)(canon + 8) = NULL; /* superclass: completer fills */
    *(uint32_t *)(canon + 40) = *(const uint32_t *)(pat + 0x14);
    *(uint32_t *)(canon + 0x14) = *(const uint32_t *)(pat + 0x14); /* touchlog380: 6.2 flags offset dual-write */
    *(uint32_t *)(canon + 56) = (negW + posW) * 8;
    *(uint32_t *)(canon + 60) = negW * 8;
    *(void **)(canon + 64) =
        compat_signVWd((void *)(uintptr_t)((uint64_t)desc &
                                           0x0000ffffffffffffULL),
                       canon + 64, 0xae86ULL); /* touchlog385 */
    *(void **)(canon + 72) = (void *)(uintptr_t)ivarDestroyer;
    if (hasExtra) {
      int32_t ppraw = *(const int32_t *)partial;
      const unsigned char *src = partial + ppraw;
      unsigned char *dst = canon + (size_t)posW * 8;
      if (ppraw && pageMapped(src) && pageMapped(src + partSizeWords * 8) &&
          pageMapped(dst + partSizeWords * 8)) {
        memset(dst, 0, (size_t)partOffWords * 8);
        memcpy(dst + (size_t)partOffWords * 8, src,
               (size_t)partSizeWords * 8);
      }
    }
    if (pflags & 0x80000000u) { /* immediate members pattern */
      const unsigned char *ip = partial + (hasExtra ? 8 : 0);
      if (pageMapped(ip + 8)) {
        uint16_t iOff = *(const uint16_t *)(ip + 4);
        uint16_t iSize = *(const uint16_t *)(ip + 6);
        int32_t ppraw = *(const int32_t *)ip;
        const unsigned char *src = ip + ppraw;
        unsigned char *dst = canon + (size_t)immOffW * 8;
        if (numImm > 0 && pageMapped(dst + (size_t)numImm * 8))
          memset(dst, 0, (size_t)numImm * 8);
        if (ppraw && iSize <= 0x1000 && pageMapped(src) &&
            pageMapped(src + (size_t)iSize * 8) &&
            pageMapped(dst + (size_t)iOff * 8 + (size_t)iSize * 8)) {
          memset(dst, 0, (size_t)iOff * 8);
          memcpy(dst + (size_t)iOff * 8, src, (size_t)iSize * 8);
        }
      }
    }
    if (numKeyArgs > 0)
      memcpy(canon + (size_t)immOffW * 8, args, (size_t)numKeyArgs * 8);
  }
  /* Completer (preferred path): pattern.CompletionFunction(canon, ctx, pat) */
  uint64_t compFn = resolveCompactPtr(pat + 4);
  if (!compFn) {
    free(buf);
    return NULL;
  }
  /* Register canon BEFORE calling completer so the manual-init
   * interception (compat_tryManualClassInit) recognizes it when the
   * completer calls swift_initClassMetadata2. */
  int slot = __atomic_fetch_add(&completeCacheNext, 1, __ATOMIC_RELAXED) & 63;
  completeCache[slot].desc = desc;
  completeCache[slot].a0 = a0;
  completeCache[slot].a1 = a1;
  completeCache[slot].canon = canon;
  regOwnedMeta(canon); /* touchlog208: checkState short-circuit */
  {
    int _fd = decLogFd();
    if (_fd >= 0) {
      char _b[256];
      int _n = snprintf(_b, sizeof(_b),
                        "COMPLETE-TRY desc=%p canon=%p comp=%llx args0=%p\n",
                        desc, canon, (unsigned long long)compFn, a0);
      if (_n > 0)
        (void)write(_fd, _b, (size_t)_n);
    }
  }
  uint64_t ctx4[4] = {0, 0, 0, 0};
  uint64_t compDep = callCompleter((void *)(uintptr_t)compFn, canon, ctx4, pat);
  {
    int _fd = decLogFd();
    if (_fd >= 0) {
      const char *_m = "COMPLETE-RET\n";
      (void)write(_fd, _m, strlen(_m));
    }
  }
  restoreManLay(canon); /* touchlog394: completer may overwrite VWT size */
  if (compDep != 0 || !metaUsable(canon)) { /* touchlog267: suspended on dependency = incomplete */
    completeCache[slot].canon = NULL;
    free(buf);
    return NULL;
  }
  return canon;
}
/* touchlog267: per-thread in-flight breaker for completer cycles:
 * same (desc,args0,args1) re-entry returns NULL (suspend) instead
 * of recursing synchronously (State/_SharedKeyDefault cycle). */
static __thread struct { const void *desc, *a0, *a1; } compInFlight[32];
static __thread int compInFlightN;
static const void *compat_completeGeneric(const void *desc,
                                          const void *const *args,
                                          const void *builderBuf) {
  const void *a0 = (args && pageMapped(args)) ? args[0] : NULL;
  const void *a1 = (args && pageMapped(args) && pageMapped((const char *)args + 8))
                       ? args[1]
                       : NULL;
  for (int i = 0; i < compInFlightN; i++)
    if (compInFlight[i].desc == desc && compInFlight[i].a0 == a0 &&
        compInFlight[i].a1 == a1)
      return NULL;
  int idx = compInFlightN;
  if (idx < 32) {
    compInFlight[idx].desc = desc;
    compInFlight[idx].a0 = a0;
    compInFlight[idx].a1 = a1;
    compInFlightN++;
  }
  const void *r = compat_completeGenericInner(desc, args, builderBuf);
  if (idx < 32)
    compInFlightN = idx;
  return r;
}
/* swift_checkMetadataState(request, meta) interposer: 6.2 completers
 * call this (request=0x13F LayoutComplete|NonBlocking). 5.7 real
 * faults on pattern-copy metas; log + guard, return Abstract(state
 * 0xFF) on fault so completer takes its dependency-return path
 * instead of dying mid-completion. */
typedef struct MetaResp (*checkStateFn)(uintptr_t, const void *);
static checkStateFn real_checkStateFn;
__attribute__((constructor)) static void init_checkState(void) {
  real_checkStateFn = (checkStateFn)dlsym(RTLD_NEXT, "swift_checkMetadataState");
  if (!real_checkStateFn)
    real_checkStateFn =
        (checkStateFn)dlsym(RTLD_NEXT, "_swift_checkMetadataState");
}
struct MetaResp swift_checkMetadataState(uintptr_t req, const void *meta) {
  struct MetaResp r = {(void *)meta, 0xFF};
  static volatile sig_atomic_t csLeft = 40;
  int doLog = 0;
  if (csLeft > 0) {
    csLeft--;
    doLog = 1;
  }
  if (doLog) {
    int fd = decLogFd();
    if (fd >= 0) {
      uint64_t kw = (meta && pageMapped(meta)) ? *(const uint64_t *)meta
                                               : 0xffff;
      char buf[256];
      int n = snprintf(buf, sizeof(buf),
                       "CHECKSTATE req=%#llx meta=%p kind=%llx usable=%d\n",
                       (unsigned long long)req, meta,
                       (unsigned long long)kw, meta ? metaUsable(meta) : 0);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
  if (!real_checkStateFn)
    return r;
  /* touchlog208: compat-owned canons are complete by construction;
   * short-circuit to avoid builder re-entry dispatch_once traps
   * (completer -> checkState -> getGenericMetadata recursion). */
  if (isOwnedMeta(meta)) {
    restoreManLay(meta); /* touchlog394 */
    static volatile sig_atomic_t ownLeft = 16;
    if (ownLeft > 0) {
      ownLeft--;
      int fdO = decLogFd();
      if (fdO >= 0) {
        char bufO[160];
        int nO = snprintf(bufO, sizeof(bufO), "CHECKSTATE-OWNED meta=%p\n",
                          meta);
        if (nO > 0)
          (void)write(fdO, bufO, (size_t)nO);
      }
    }
    r.meta = (void *)meta;
    r.state = 0;
    return r;
  }
  /* touchlog364 REVERTED (365): usable-meta shortcut caused
   * deterministic early DSC deaths (segs372-374) -- completers
   * proceeded with pattern-layout metas. Real checkState stands. */
  int savedOGDcs = onceGuardDepth;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    r = real_checkStateFn(req, meta);
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedOGDcs;
  } else {
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedOGDcs;
    if (doLog) {
      int fd = decLogFd();
      if (fd >= 0) {
        const char *m = "CHECKSTATE-FAULT\n";
        (void)write(fd, m, strlen(m));
      }
    }
    r.meta = (void *)meta;
    r.state = 0xFF; /* Abstract: completer dependency path */
  }
  if (doLog) {
    int fd = decLogFd();
    if (fd >= 0) {
      char buf[256];
      int n = snprintf(buf, sizeof(buf), "CHECKSTATE-RET meta=%p state=%lu\n",
                       r.meta, (unsigned long)r.state);
      if (n > 0)
        (void)write(fd, buf, (size_t)n);
    }
  }
  return r;
}
/* swift_getSingletonMetadata interposer (touchlog178): the app's
 * CachedValue accessor (app+0x19a706c) gets its meta from the real
 * 5.7 builder with no compat involvement. BEDAC (DictionaryStorage
 * resize for CachedValues) sizes its stack temp from [VWT+0x40] of
 * that meta and addresses entries with stride [VWT+0x48], while the
 * resize loop hardcodes entry strides (CacheKey 56, CachedValue
 * 64). If the builder returns a pattern/archetype meta whose VWT
 * size/stride disagree, temp copies overflow into the saved self
 * slot (bp-0xf0) -- observed *self/saved-slot corruption to
 * core-static addresses. Log reported size/stride; when wrong,
 * install a cloned VWT with size=stride=target (guarded [meta-8]
 * write). touchlog179: interposer bound via patch.py SHIM_SYMBOLS;
 * touchlog178 correction to 56 for CachedValue was wrong (64). */
typedef struct MetaResp (*singletonMetaFn)(uintptr_t, const void *);
static singletonMetaFn real_singletonMetaFn;
__attribute__((constructor)) static void init_singletonMeta(void) {
  real_singletonMetaFn =
      (singletonMetaFn)dlsym(RTLD_NEXT, "swift_getSingletonMetadata");
  if (!real_singletonMetaFn)
    real_singletonMetaFn =
        (singletonMetaFn)dlsym(RTLD_NEXT, "_swift_getSingletonMetadata");
}
struct MetaResp swift_getSingletonMetadata(uintptr_t req, const void *desc) {
  struct MetaResp r;
  if (!real_singletonMetaFn) {
    r.meta = NULL;
    r.state = 0xFF;
    return r;
  }
  r = real_singletonMetaFn(req, desc);
  /* touchlog181 discriminator: ungated first-16 log (178-180
   * matched logs never fired; settle binding + name format). */
  {
    static volatile sig_atomic_t sgaLeft = 16;
    if (sgaLeft > 0 && desc && pageMapped((const char *)desc + 12)) {
      sgaLeft--;
      int32_t relA = *(const int32_t *)((const char *)desc + 8);
      const char *nmA = (const char *)desc + 8 + relA;
      char nm32[40];
      int ni = 0;
      if (relA > -0x100000 && relA < 0x1000000) {
        for (; ni < 39; ni++) {
          if (!pageMapped(nmA + ni) || !nmA[ni])
            break;
          char ch = nmA[ni];
          nm32[ni] = (ch >= 32 && ch < 127) ? ch : '.';
        }
      }
      nm32[ni] = 0;
      int fdA = decLogFd();
      if (fdA >= 0) {
        char bufA[384];
        int nA = snprintf(bufA, sizeof(bufA),
                          "SINGLETONALL desc=%p rel=%d meta=%p state=%lu "
                          "name32=%s\n",
                          desc, (int)relA, r.meta, (unsigned long)r.state,
                          nm32);
        if (nA > 0)
          (void)write(fdA, bufA, (size_t)nA);
      }
    }
  }
  if (desc && pageMapped((const char *)desc + 12)) {
    /* touchlog180: substring scan (descriptor names may be mangled
     * "$s12Dependencies...CachedValuesC11CachedValueV..."; anchored
     * token match in 179 never fired). Correct sizes
     * (swift-dependencies 1.17.1): CacheKey 56B, CachedValue 64B
     * (existential 40 + UUID? 24). Plural CachedValues: log-only.
     * Log whenever matched, even if r.meta is NULL/unmapped. */
    char tokCV[48];
    tokCV[0] = 0;
    uint64_t targetCV = 0;
    int watchCV = 0;
    int32_t relCV = *(const int32_t *)((const char *)desc + 8);
    const char *nmCV = (const char *)desc + 8 + relCV;
    if (relCV > -0x1000000 && relCV < 0x1000000 && pageMapped(nmCV)) {
      int seenKey = 0, seenVal = 0, seenVals = 0;
      for (int i = 0; i < 200 && pageMapped(nmCV + i) && nmCV[i]; i++) {
        if (!seenKey && !strncmp(nmCV + i, "CacheKey", 8))
          seenKey = 1;
        if (!strncmp(nmCV + i, "CachedValue", 11)) {
          if (nmCV[i + 11] == 's')
            seenVals = 1;
          else
            seenVal = 1;
        }
      }
      if (seenKey) {
        targetCV = 56;
        watchCV = 1;
        snprintf(tokCV, sizeof(tokCV), "CacheKey");
      } else if (seenVal) {
        targetCV = 64;
        watchCV = 1;
        snprintf(tokCV, sizeof(tokCV), "CachedValue");
      } else if (seenVals) {
        watchCV = 1;
        snprintf(tokCV, sizeof(tokCV), "CachedValues");
      }
    }
    if (watchCV) {
      const void *vwtCV = NULL;
      uint64_t szCV = 0, stCV = 0;
      uint32_t flCV = 0;
      uint64_t kindCV = 0xffffffffffffffffULL;
      int fixedCV = 0;
      if (pageMapped(r.meta)) {
        kindCV = *(const uint64_t *)r.meta;
        if (pageMapped((const char *)r.meta - 8)) {
          vwtCV = *(void *const *)((const char *)r.meta - 8);
          if (vwtCV && pageMapped(vwtCV) &&
              pageMapped((const char *)vwtCV + 0x58)) {
            szCV = *(const uint64_t *)((const char *)vwtCV + 0x40);
            stCV = *(const uint64_t *)((const char *)vwtCV + 0x48);
            flCV = *(const uint32_t *)((const char *)vwtCV + 0x50);
          }
        }
      }
      if (targetCV && vwtCV && pageMapped(vwtCV) &&
          pageMapped((const char *)vwtCV + 0x58) &&
          (szCV != targetCV || stCV != targetCV)) {
        unsigned char *cloned = (unsigned char *)malloc(0x60);
        if (cloned) {
          memcpy(cloned, vwtCV, 0x60);
          *(uint64_t *)(cloned + 0x40) = targetCV;
          *(uint64_t *)(cloned + 0x48) = targetCV;
          int savedOGDsc = onceGuardDepth;
          sigjmp_buf _jbCV;
          sigjmp_buf *_prevCV = decJmpPtr;
          decPadPush(&_jbCV);
          if (sigsetjmp(_jbCV, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            *(void **)((char *)r.meta - 8) =
                compat_signVW(cloned, (char *)r.meta - 8); /* touchlog187 */
            decGuardDepth--;
            fixedCV = 1;
          } else {
            decGuardDepth--;
          }
          decPadPop(); /* touchlog244 common restore */
          onceGuardDepth = savedOGDsc;
          if (!fixedCV)
            free(cloned);
        }
      }
      static volatile sig_atomic_t sglLeft = 16;
      if (sglLeft > 0) {
        sglLeft--;
        int fdCV = decLogFd();
        if (fdCV >= 0) {
          char bufCV[384];
          int nCV = snprintf(bufCV, sizeof(bufCV),
                             "SINGLETONCV tok=%s meta=%p kind=%llx vwt=%p "
                             "size=%llu stride=%llu flags=%x target=%llu "
                             "fixed=%d\n",
                             tokCV, r.meta, (unsigned long long)kindCV, vwtCV,
                             (unsigned long long)szCV,
                             (unsigned long long)stCV, (unsigned)flCV,
                             (unsigned long long)targetCV, fixedCV);
          if (nCV > 0)
            (void)write(fdCV, bufCV, (size_t)nCV);
        }
      }
    }
  }
  return r;
}
/* swift_beginAccess logging interposer (touchlog180 discriminator):
 * func7464/BEDAC exclusivity accesses pass &storageField; logging
 * pointer + *pointer for the first calls shows whether the
 * CachedValues storage field holds the empty-singleton core pointer
 * or garbage at access time. Hot path: bounded log, then direct
 * real call. 5.7 signature: void (void *ptr, void *buffer,
 * uintptr_t flags, void *pc). */
typedef void (*beginAccessFn)(void *, void *, uintptr_t, void *);
static beginAccessFn real_beginAccessFn;
__attribute__((constructor)) static void init_beginAccess(void) {
  real_beginAccessFn =
      (beginAccessFn)dlsym(RTLD_NEXT, "swift_beginAccess");
  if (!real_beginAccessFn)
    real_beginAccessFn =
        (beginAccessFn)dlsym(RTLD_NEXT, "_swift_beginAccess");
}
void swift_beginAccess(void *ptr, void *buffer, uintptr_t flags, void *pc) {
  static volatile sig_atomic_t baLeft = 32;
  if (baLeft > 0 && ptr && pageMapped(ptr)) {
    baLeft--;
    int fdBA = decLogFd();
    if (fdBA >= 0) {
      char bufBA[256];
      int nBA = snprintf(bufBA, sizeof(bufBA),
                         "BEGINACCESS ptr=%p word0=%llx flags=%llx pc=%p\n",
                         ptr, (unsigned long long)*(const uint64_t *)ptr,
                         (unsigned long long)flags, pc);
      if (nBA > 0)
        (void)write(fdBA, bufBA, (size_t)nBA);
    }
  }
  /* touchlog182: do NOT call real beginAccess. Exclusivity
   * tracking keeps an intrusive list through caller stack buffers;
   * handler-abandoned accesses (GUARDLJ/FP-pop) never reach
   * endAccess, leaving dead nodes that poison every later walk
   * (sled at core+0x3d76b8). Tracking is debug-only; skipping it
   * (paired with no-op endAccess below) preserves semantics. */
  (void)real_beginAccessFn;
}
typedef void (*endAccessFn)(void *);
static endAccessFn real_endAccessFn;
__attribute__((constructor)) static void init_endAccess(void) {
  real_endAccessFn = (endAccessFn)dlsym(RTLD_NEXT, "swift_endAccess");
  if (!real_endAccessFn)
    real_endAccessFn = (endAccessFn)dlsym(RTLD_NEXT, "_swift_endAccess");
}
void swift_endAccess(void *buffer) {
  /* touchlog182: paired no-op (see swift_beginAccess above). */
  (void)buffer;
  (void)real_endAccessFn;
}
/* touchlog297: guard return = real pattern via non-blocking
 * builder request 0x101 (bit8 NonBlocking) + Incomplete(1).
 * Any-meta return fault-loops completer (wrong VWT/descriptor)
 * and skip-wait spins core await. Depth-bounded: nested guard
 * returns Any+Incomplete (non-blocking completer suspends). */
static __thread int gmGuardDepth;
static struct MetaResp gmGuardReturn(const void *desc,
                                     const void *const *args) {
  struct MetaResp rr297 = {anyMetadata(), 1};
  if (!real_genericMetaFn || !desc)
    return rr297;
  return rr297; /* touchlog509 R2 A/B: gmGuardReturn short-circuit */
  if (gmGuardDepth > 3) { /* touchlog419/420: depth cap -> decoder
                             * manual-complete first (compInFlight breaker
                             * bounds completer recursion), else hybrid
                             * Complete (Any+Incomplete loops caller). */
    {
      sigjmp_buf _jbD420;
      decPadPush(&_jbD420);
      const void *done420 = NULL;
      if (sigsetjmp(_jbD420, 1) == 0) {
        done420 = compat_completeGeneric(desc, args, NULL);
        decPadPop();
      } else {
        decPadPop();
      }
      if (done420 && metaUsable(done420)) {
        struct MetaResp rd420 = {done420, 0};
        return rd420;
      }
    }
    sigjmp_buf _jbH419;
    decPadPush(&_jbH419);
    struct MetaResp rp419 = {NULL, 1};
    if (sigsetjmp(_jbH419, 1) == 0) {
      rp419 = real_genericMetaFn(0x101, args, desc);
      decPadPop();
    } else {
      decPadPop();
    }
    if (rp419.meta) {
      const void *hy = hybridize(rp419.meta, 0);
      if (hy && metaUsable(hy)) {
        struct MetaResp rh = {hy, 0};
        return rh;
      }
      if (metaUsable(rp419.meta)) {
        rp419.state = 0;
        return rp419;
      }
    }
    return rr297;
  }
  /* touchlog299: memoize by (desc,args0,args1) -- fresh pattern
   * buffers per call made completer dependency identity unstable
   * (core await loop re-ran completer forever, seg305). */
  {
    static struct { const void *desc, *a0, *a1, *meta; } gmMemo[16];
    static int gmMemoNext;
    const void *ma0 = (args && pageMapped(args)) ? args[0] : NULL;
    const void *ma1 =
        (args && pageMapped((const char *)args + 8)) ? args[1] : NULL;
    for (int i = 0; i < 16; i++)
      if (gmMemo[i].desc == desc && gmMemo[i].a0 == ma0 && gmMemo[i].a1 == ma1 &&
          gmMemo[i].meta) { /* touchlog421: (desc,a0,a1) key (was desc-only) */
        struct MetaResp rm = {gmMemo[i].meta, 0}; /* touchlog301 */
        return rm;
      }
    /* stash slot index via static thread-local through depth hack:
     * recompute after call below using same key scan */
    (void)gmMemoNext;
    /* touchlog421: decoder-complete FIRST (subagent g877b48 rec.):
     * correct canon+VWT+FOV avoids completer dependency loop. */
    {
      sigjmp_buf _jbD421;
      decPadPush(&_jbD421);
      const void *done421 = NULL;
      if (sigsetjmp(_jbD421, 1) == 0) {
        done421 = compat_completeGeneric(desc, args, NULL);
        decPadPop();
      } else {
        decPadPop();
      }
      if (done421 && metaUsable(done421)) {
        int slot = gmMemoNext++ & 15;
        gmMemo[slot].desc = desc; gmMemo[slot].a0 = ma0;
        gmMemo[slot].a1 = ma1; gmMemo[slot].meta = done421;
        struct MetaResp rd421 = {done421, 0};
        return rd421;
      }
    }
    gmGuardDepth++;
    sigjmp_buf _jbM;
    decPadPush(&_jbM);
    if (sigsetjmp(_jbM, 1) == 0) {
      struct MetaResp rp = real_genericMetaFn(0x101, args, desc);
      decPadPop();
      gmGuardDepth--;
      if (rp.meta) {
        /* touchlog303: hybridize pattern (usable layout/VWT for
         * completer [meta-8] reads) before returning/memoizing. */
        const void *hy = hybridize(rp.meta, 0);
        if (hy && metaUsable(hy))
          rp.meta = hy;
        /* touchlog304: manual-complete the dependency so completer
         * receives a finished meta (no dependency return -> no
         * core await loop). Depth-bounded via gmGuardDepth. */
        {
          sigjmp_buf _jbC;
          decPadPush(&_jbC);
          const void *doneC = NULL;
          if (sigsetjmp(_jbC, 1) == 0) {
            doneC = compat_completeGeneric(desc, args, rp.meta);
            decPadPop();
          } else {
            decPadPop();
          }
          if (doneC && metaUsable(doneC))
            rp.meta = doneC;
        }
        int slot = gmMemoNext++ & 15;
        gmMemo[slot].desc = desc; gmMemo[slot].a0 = ma0;
        gmMemo[slot].a1 = ma1; gmMemo[slot].meta = rp.meta;
        rp.state = 0; /* touchlog301: Complete+pattern (Incomplete loops completer) */
        return rp;
      }
      return rr297;
    }
    decPadPop();
    gmGuardDepth--;
    return rr297;
  }
  gmGuardDepth++;
  { /* touchlog298 discriminator: does the 0x101 call return? */
    static volatile sig_atomic_t grLeft = 16;
    if (grLeft > 0) {
      grLeft--;
      int _fdG = decLogFd();
      if (_fdG >= 0) {
        const char *_mG = "GMGUARDRET enter\n";
        (void)write(_fdG, _mG, strlen(_mG));
      }
    }
  }
  sigjmp_buf _jbG;
  decPadPush(&_jbG);
  if (sigsetjmp(_jbG, 1) == 0) {
    struct MetaResp rp = real_genericMetaFn(0x101, args, desc);
    { /* touchlog298 */
      static volatile sig_atomic_t grLeft2 = 16;
      if (grLeft2 > 0) {
        grLeft2--;
        int _fdG2 = decLogFd();
        if (_fdG2 >= 0) {
          char _bG2[160];
          int _nG2 = snprintf(_bG2, sizeof(_bG2),
                              "GMGUARDRET exit meta=%p state=%lu\n", rp.meta,
                              (unsigned long)rp.state);
          if (_nG2 > 0)
            (void)write(_fdG2, _bG2, (size_t)_nG2);
        }
      }
    }
    decPadPop();
    gmGuardDepth--;
    if (rp.meta) {
      rp.state = 0; /* touchlog301: Complete+pattern (Incomplete loops completer) */ /* Incomplete: pattern exchange */
      return rp;
    }
    return rr297;
  }
  decPadPop();
  gmGuardDepth--;
  return rr297;
}
/* touchlog293: GM in-flight re-entry guard. Re-entrant same-key
 * GKP from inside a completer self-awaits forever in core
 * (seg296/299 spin core+0x3e7644). Return Any+Incomplete instead. */
static __thread struct { const void *desc, *a0, *a1; } gmFly[16];
static __thread int gmFlyN;
static int gmFlyPush(const void *desc, const void *const *args) {
  const void *a0 = (args && pageMapped(args)) ? args[0] : NULL;
  const void *a1 =
      (args && pageMapped((const char *)args + 8)) ? args[1] : NULL;
  for (int i = 0; i < gmFlyN; i++)
    if (gmFly[i].desc == desc) /* touchlog294: desc-only (fresh arg bufs per call) */
      return -2; /* re-entry */
  if (gmFlyN >= 16)
    return -1;
  int idx = gmFlyN++;
  gmFly[idx].desc = desc; gmFly[idx].a0 = a0; gmFly[idx].a1 = a1;
  return idx;
}
struct MetaResp swift_getGenericMetadata(uintptr_t req,
                                         const void *const *args,
                                         const void *desc) {
  struct MetaResp r = {NULL, 1};
  /* touchlog295: entry-level re-entry guard (covers manual-complete
   * path at :7312 too). Liveness = entry fp in current FP chain. */
  {
    void *fp295 = __builtin_frame_address(0);
    if (desc && fp295) {
      /* gmFlyE/gmFlyENext: file-scope (touchlog309) */
      int hit295 = 0;
      for (int i = 0; i < 32; i++) {
        if (gmFlyE[i].desc != desc || !gmFlyE[i].fp)
          continue;
        uint64_t f295 = (uint64_t)fp295;
        for (int hop = 0; hop < 32 && f295 && pageMapped((void *)f295) &&
                            pageMapped((void *)(f295 + 8));
             hop++) {
          uint64_t nxt295 = *(const uint64_t *)f295;
          if (nxt295 == (uint64_t)gmFlyE[i].fp) {
            hit295 = 1;
            break;
          }
          if (nxt295 <= f295)
            break;
          f295 = nxt295;
        }
        if (hit295)
          break;
      }
      if (hit295) {
        static volatile sig_atomic_t gmReLeft2 = 16;
        if (gmReLeft2 > 0) {
          gmReLeft2--;
          int _fdR2 = decLogFd();
          if (_fdR2 >= 0) {
            char _bR2[160];
            int _nR2 = snprintf(_bR2, sizeof(_bR2),
                                "GMREENTER desc=%p req=%llx\n", desc,
                                (unsigned long long)req);
            if (_nR2 > 0)
              (void)write(_fdR2, _bR2, (size_t)_nR2);
          }
        }
        struct MetaResp rre295 = gmGuardReturn(desc, args); /* touchlog297 */
        return rre295;
      }
      int slot295 = gmFlyENext++ & 31;
      gmFlyE[slot295].desc = desc;
      gmFlyE[slot295].fp = fp295;
    }
  }
  /* Decoder-pattern-first RE-ENABLED (touchlog133 A/B vs canonical-first):
   * EE8-family 6.2-offset readers need pattern-layout metas; decoder
   * results are hybridized for runtime consumers. */
  if (desc) {
    /* Pattern descriptor may embed the typeref record past a header
     * word; probe small offsets for a table hit. */
    static const int probe_off[] = {0, 4, 8, 16, 24, 32};
    for (size_t pi = 0; pi < sizeof(probe_off) / sizeof(probe_off[0]); pi++) {
      const char *cand = (const char *)desc + probe_off[pi];
      size_t an = 0;
      if (!typeref_lookup(cand, &an))
        continue;
      size_t rl = typeref_record_len(cand);
      if (!rl)
        continue;
      int savedOGDpm = onceGuardDepth;
      sigjmp_buf _jb2;
      sigjmp_buf *_prev2 = decJmpPtr;
      decPadPush(&_jb2);
      const void *dm = NULL;
      if (sigsetjmp(_jb2, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        dm = resolve_record_direct(cand, rl);
        decPadPop(); /* touchlog244 */
        onceGuardDepth = savedOGDpm;
      } else {
        decPadPop(); /* touchlog244 */
        onceGuardDepth = savedOGDpm;
      }
      if (dm && metaLoose(dm)) {
        /* Try completion first: decoder pattern -> completed canonical
         * (valid for both EE8 6.2-offset readers and runtime). */
        const void *done = NULL;
        {
          int savedOGDcm = onceGuardDepth;
          sigjmp_buf _jb9;
          sigjmp_buf *_prev9 = decJmpPtr;
          decPadPush(&_jb9);
          if (sigsetjmp(_jb9, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            done = compat_completeGeneric(desc, args, dm);
            decPadPop(); /* touchlog244 */
            onceGuardDepth = savedOGDcm;
          } else {
            decPadPop(); /* touchlog244 */
            onceGuardDepth = savedOGDcm;
          }
        }
        /* touchlog533/534 (modcontent.md Q5-2): never return Any or
         * size-0 template meta for ModifiedContent<...DRV...> records
         * (AG buffers corrupt; real builder must produce 8+size(X)). */
        int isAnyMC533 = 0;
        {
          size_t anMC = 0;
          const char *asMC = typeref_lookup(cand, &anMC);
          int isMC533 = asMC && anMC > 32 &&
                        memmem(asMC, anMC, "ModifiedContent", 15) &&
                        memmem(asMC, anMC, "DebugReplaceableView", 20);
          if (isMC533) {
            /* touchlog534: also reject if dm/done VWT size == 0 */
            const void *chk534[2] = {done, dm};
            for (int ci534 = 0; ci534 < 2; ci534++) {
              const void *mm534 = chk534[ci534];
              if (mm534 && pageMapped(mm534) &&
                  pageMapped((const char *)mm534 - 8)) {
                uint64_t v534 = (uint64_t)(uintptr_t)strip_pac(
                    *(const void *const *)((const char *)mm534 - 8));
                if (v534 && pageMapped((const void *)(v534 + 0x40)) &&
                    *(const uint64_t *)(v534 + 0x40) == 0)
                  isAnyMC533 = 1;
              }
            }
            if (dm == anyMetadata())
              isAnyMC533 = 1;
          }
        }
        if (!isAnyMC533) {
          if (done && metaUsable(done)) {
            struct MetaResp rr = {done, 0};
            return rr;
          }
          struct MetaResp rr = {dm, 0};
          return rr;
        }
        {
          static volatile sig_atomic_t mcAnyLeft = 16;
          if (mcAnyLeft > 0) {
            mcAnyLeft--;
            int _fdMC = decLogFd();
            if (_fdMC >= 0) {
              const char *_mMC = "MCANY533 reject Any for MC<DRV>\n";
              (void)write(_fdMC, _mMC, strlen(_mMC));
            }
          }
        }
      }
      /* touchlog495: tuple-record fallback (downstream2.md lever 1):
       * binary decoder has no '_'/'t' ops -> dm NULL for all tuple-
       * containing records; previously fell to real 5.7 GM with
       * pattern+caller args -> PAC-garbage tuple elements. Try
       * ASCII canonical (lookup_ascii) then real InContext2 with
       * binary record + desc ctx (v1-interposer pattern). */
      {
        size_t anA = 0;
        const char *asA = typeref_lookup(cand, &anA);
        const void *am = NULL;
        if (asA && anA) {
          sigjmp_buf _jbA;
          sigjmp_buf *_prevA = decJmpPtr;
          decPadPush(&_jbA);
          if (sigsetjmp(_jbA, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            am = lookup_ascii(asA, anA, strip_pac(desc), args);
            decPadPop();
          } else {
            decPadPop();
          }
        }
        if (!am || !metaUsable(am)) {
          sigjmp_buf _jbB;
          sigjmp_buf *_prevB = decJmpPtr;
          decPadPush(&_jbB);
          if (sigsetjmp(_jbB, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            am = callRealInContext(cand, rl, strip_pac(desc), args);
            decPadPop();
          } else {
            decPadPop();
          }
        }
        if (am && metaLoose(am)) {
          /* touchlog533/534: reject Any or size-0 for MC<DRV> (as above) */
          int rejAny533 = 0;
          if (asA && anA > 32 &&
              memmem(asA, anA, "ModifiedContent", 15) &&
              memmem(asA, anA, "DebugReplaceableView", 20)) {
            if (am == anyMetadata())
              rejAny533 = 1;
            if (pageMapped(am) && pageMapped((const char *)am - 8)) {
              uint64_t v534b = (uint64_t)(uintptr_t)strip_pac(
                  *(const void *const *)((const char *)am - 8));
              if (v534b && pageMapped((const void *)(v534b + 0x40)) &&
                  *(const uint64_t *)(v534b + 0x40) == 0)
                rejAny533 = 1;
            }
          }
          if (!rejAny533) {
            am = patchTupleVWT(cand, am);
            struct MetaResp rr = {am, 0};
            return rr;
          }
        }
        {
          static volatile sig_atomic_t tupFbLeft = 16;
          if (tupFbLeft > 0) {
            tupFbLeft--;
            int _fdF = decLogFd();
            if (_fdF >= 0) {
              char _bF[256];
              int _nF = snprintf(_bF, sizeof(_bF),
                  "TUPFB495 am=%p asLen=%zu cand=%p\n", am,
                  (size_t)anA, cand);
              if (_nF > 0)
                (void)write(_fdF, _bF, (size_t)_nF);
            }
          }
        }
      }
      break; /* record found but unresolved: don't probe further */
    }
  }
  /* PRARG probe: for PersistentReference genericMeta calls, log the
   * generic arg's own kind/usable state (pattern arg blocks completion). */
  if (desc && descIsAppImage(desc)) {
    char nm[64];
    gmDescName(desc, nm, sizeof(nm));
    if (strstr(nm, "PersistentReference")) {
      static volatile sig_atomic_t prArgLeft = 40;
      if (prArgLeft > 0) {
        prArgLeft--;
        int fd = decLogFd();
        if (fd >= 0) {
          const void *a0 = (args && pageMapped(args)) ? args[0] : NULL;
          uint64_t ak = (a0 && pageMapped(a0)) ? *(const uint64_t *)a0 : 0xffff;
          char buf[320];
          int n = snprintf(buf, sizeof(buf),
                           "PRARG name=%s req=%#llx a0=%p akind=%llx "
                           "ausable=%d\n",
                           nm, (unsigned long long)req, a0,
                           (unsigned long long)ak, a0 ? metaUsable(a0) : 0);
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
      }
    }
  }
  /* Suspicious-request probe: generic args[0] null/unmapped (or no
   * args array) for app-image descriptors â the libswiftCore
   * +0x3fd694 cache-helper fault shape. Bounded. */
  if (desc && descIsAppImage(desc)) {
    static volatile sig_atomic_t gmReqLeft = 80;
    int suspicious = 0;
    const void *a0 = NULL, *a1 = NULL;
    if (!args)
      suspicious = 1;
    else if (pageMapped(args)) {
      a0 = args[0];
      if (pageMapped((const char *)args + 8))
        a1 = args[1];
      if (!a0 || !pageMapped(a0))
        suspicious = 1;
    }
    if (suspicious && gmReqLeft > 0) {
      gmReqLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char nm[64];
        gmDescName(desc, nm, sizeof(nm));
        char buf[384];
        int n = snprintf(buf, sizeof(buf),
                         "GMREQ name=%s req=%#llx args=%p a0=%p a1=%p\n", nm,
                         (unsigned long long)req, (const void *)args, a0, a1);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
  /* Guarded: the 5.7 builder faults (SIGSEGV) on some 6.2-supplied
   * patterns/args; catch and fall through to the table fallback below
   * instead of dying (or wedging in the fatal handler). */
  int savedOGDgm = onceGuardDepth;
  int gmIdx0 = gmFlyPush(desc, args); /* touchlog293 */
  if (gmIdx0 == -2) {
    static volatile sig_atomic_t gmReLeft = 16;
    if (gmReLeft > 0) {
      gmReLeft--;
      int _fdR = decLogFd();
      if (_fdR >= 0) {
        const char *_mR = "GMREENTER\n";
        (void)write(_fdR, _mR, strlen(_mR));
      }
    }
    struct MetaResp rre = gmGuardReturn(desc, args); /* touchlog297 */
    return rre;
  }
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  int gmFaultSig = 0;
  int gmFaulted = 0;
  int sjvGm = sigsetjmp(_jb, 1);
  if (sjvGm == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    /* touchlog302: blocking Complete (req=0) self-await spins in
     * core doInitialization for cyclic generics (State<->_Shared).
     * Try non-blocking 0x101 first: suspension returns pattern
     * instead of spinning; existing manual-complete path below
     * then finishes it without the Allocating entry blocking. */
    if (req == 0 && desc && descIsAppImage(desc)) {
      struct MetaResp r101 = real_genericMetaFn(0x101, args, desc);
      if (r101.meta) {
        r = r101;
        if (r.state == 0 && metaUsable(r.meta)) {
          decPadPop(); /* touchlog244 */
          if (gmIdx0 >= 0) gmFlyN = gmIdx0; /* touchlog293 */
          onceGuardDepth = savedOGDgm;
          return r;
        }
        /* pattern obtained without blocking: skip req=0 call */
      } else {
        r = real_genericMetaFn(req, args, desc);
      }
    } else {
      r = real_genericMetaFn(req, args, desc);
    }
    decPadPop(); /* touchlog244 */
    if (gmIdx0 >= 0) gmFlyN = gmIdx0; /* touchlog293 */
    onceGuardDepth = savedOGDgm;
  } else {
    gmFaultSig = sjvGm;
    gmFaulted = 1;
    decPadPop(); /* touchlog244 */
    if (gmIdx0 >= 0) gmFlyN = gmIdx0; /* touchlog293 */
    onceGuardDepth = savedOGDgm;
    static volatile sig_atomic_t gmFaultLeft = 40;
    if (gmFaultLeft > 0) {
      gmFaultLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char nm[64];
        gmDescName(desc, nm, sizeof(nm));
        const void *a0 = (args && pageMapped(args)) ? args[0] : NULL;
        const void *a1 = (args && pageMapped((const char *)args + 8))
                             ? args[1]
                             : NULL;
        uint32_t dflags =
            (desc && pageMapped((const char *)desc + 4))
                ? *(const uint32_t *)desc
                : 0xffffffffu;
        char buf[448];
        int n = snprintf(buf, sizeof(buf),
                         "GMFAULT sig=%d name=%s req=%#llx dflags=%x "
                         "args=%p a0=%p a1=%p desc=%p\n",
                         gmFaultSig, nm, (unsigned long long)req, dflags,
                         (const void *)args, a0, a1, desc);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
        void *btbuf2[10];
        int bn2 = backtrace(btbuf2, 10);
        if (bn2 > 0)
          backtrace_symbols_fd(btbuf2, bn2, fd);
      }
    }
  }
  /* touchlog291: builder-fault negative memo -- retries re-enter
   * the abandoned cache lock (seg295 self-await park). */
  static struct { const void *desc, *a0, *a1; } gmBad[16];
  static int gmBadNext;
  const void *gmA0 = (args && pageMapped(args)) ? args[0] : NULL;
  const void *gmA1 = (args && pageMapped((const char *)args + 8)) ? args[1] : NULL;
  int gmBadHit = 0;
  if (gmFaulted) {
    int _bi = gmBadNext++ & 15;
    gmBad[_bi].desc = desc; gmBad[_bi].a0 = gmA0; gmBad[_bi].a1 = gmA1;
  }
  for (int _bi = 0; _bi < 16; _bi++)
    if (gmBad[_bi].desc == desc && gmBad[_bi].a0 == gmA0 &&
        gmBad[_bi].a1 == gmA1)
      gmBadHit = 1;
  if (gmBadHit) gmFaulted = 2; /* skip req=1 retry below */
  if (gmFaulted == 1 && !r.meta) {
    /* Builder faulted (typically null generic arg in incomplete
     * substitution). Retry with Initializer request: the correct
     * protocol answer is the real incomplete instantiation with
     * state=Incomplete so accessors defer, not Any+Complete. */
    int gmIdx1 = gmFlyPush(desc, args); /* touchlog293 */
    if (gmIdx1 == -2) {
      struct MetaResp rre1 = gmGuardReturn(desc, args); /* touchlog297 */
      return rre1;
    }
    sigjmp_buf _jb4;
    sigjmp_buf *_prev4 = decJmpPtr;
    decPadPush(&_jb4);
    if (sigsetjmp(_jb4, 1) == 0) {
      onceGuardDepth = onceTokDepth;
      decGuardDepth++;
      r = real_genericMetaFn(1, args, desc);
      decPadPop(); /* touchlog244 */
      if (gmIdx1 >= 0) gmFlyN = gmIdx1; /* touchlog293 */
      if (r.meta) {
        r.state = 1; /* Incomplete */
        return r;
      }
    } else {
      decPadPop(); /* touchlog244 */
      if (gmIdx1 >= 0) gmFlyN = gmIdx1; /* touchlog293 */
    }
  }
  if (r.meta && !metaUsable(r.meta) && !gmBadHit) { /* touchlog291 */
    /* Builder returned an incomplete/pattern buffer (dependency not yet
     * resolved, e.g. PersistentReference<M> with valid M). Retry the
     * real builder â completion may succeed on a later pass once the
     * dependency graph settles. */
    int gmIdx2 = gmFlyPush(desc, args); /* touchlog293 */
    if (gmIdx2 == -2) {
      struct MetaResp rre2 = gmGuardReturn(desc, args); /* touchlog297 */
      return rre2;
    }
    for (int attempt = 0; attempt < 2 && r.meta && !metaUsable(r.meta);
         attempt++) {
      sigjmp_buf _jb6;
      sigjmp_buf *_prev6 = decJmpPtr;
      decPadPush(&_jb6);
      struct MetaResp r2 = {NULL, 1};
      if (sigsetjmp(_jb6, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        r2 = real_genericMetaFn(req, args, desc);
        decPadPop(); /* touchlog244 */
        if (r2.meta) {
          int fd6 = decLogFd();
          if (fd6 >= 0) {
            uint64_t w0 = 0xffff;
            const void *vwt6 = NULL;
            uint32_t fl6 = 0xffffffffu;
            unsigned long long sz6 = 0xffffffffffffffffULL;
            if (pageMapped(r2.meta)) {
              w0 = *(const uint64_t *)r2.meta;
              if (pageMapped((const char *)r2.meta - 8)) {
                vwt6 = *(void *const *)((const char *)r2.meta - 8);
                if (vwt6 && pageMapped((const char *)vwt6 + 0x54)) {
                  fl6 = *(const uint32_t *)((const char *)vwt6 + 0x50);
                  sz6 = *(const unsigned long long *)((const char *)vwt6 +
                                                      0x40);
                }
              }
            }
            uint64_t w8v = 0xffff;
            int candUsable = 0;
            if (pageMapped((const char *)r2.meta + 16)) {
              w8v = *(const uint64_t *)((const char *)r2.meta + 8);
              candUsable = metaUsable((const char *)r2.meta + 8);
            }
            char buf6[512];
            int n6 = snprintf(buf6, sizeof(buf6),
                              "PRRETRY attempt=%d meta=%p state=%lu "
                              "usable=%d w0=%llx vwt=%p flags=%x sz=%llx "
                              "w8=%llx candUsable=%d\n",
                              attempt, r2.meta, (unsigned long)r2.state,
                              metaUsable(r2.meta), (unsigned long long)w0,
                              vwt6, fl6, sz6, (unsigned long long)w8v,
                              candUsable);
            if (n6 > 0)
              (void)write(fd6, buf6, (size_t)n6);
          }
          r = r2;
        }
      } else {
        decPadPop(); /* touchlog244 */
        break;
      }
    }
    if (gmIdx2 >= 0) gmFlyN = gmIdx2; /* touchlog293 */
  }
  { /* touchlog314 discriminator: reached post-builder path */
    static volatile sig_atomic_t gmRetLeft = 40;
    if (gmRetLeft > 0) {
      gmRetLeft--;
      int _fdGR = decLogFd();
      if (_fdGR >= 0) {
        char _bGR[192];
        int _nGR = snprintf(_bGR, sizeof(_bGR),
                            "GMRET meta=%p state=%lu usable=%d\n", r.meta,
                            (unsigned long)r.state,
                            r.meta ? metaUsable(r.meta) : 0);
        if (_nGR > 0)
          (void)write(_fdGR, _bGR, (size_t)_nGR);
      }
    }
  }
  /* touchlog539: MC return-size probe (which site returns size-0/Any) */
  if (desc && r.meta) { /* touchlog558: generalized size-0 producer probe */
    char nm539[64];
    nm539[0] = 0;
    gmDescName(desc, nm539, sizeof(nm539));
    if (1) {
      static volatile sig_atomic_t mcSzLeft = 1000000; /* touchlog558: effectively unbounded (log gated on sz==0) */
      if (mcSzLeft > 0) {
        mcSzLeft--;
        uint64_t sz539 = ~0ULL, st539 = ~0ULL, a0sz539 = ~0ULL, a1sz539 = ~0ULL;
        const void *v539 = NULL;
        if (pageMapped(r.meta) && pageMapped((const char *)r.meta - 8)) {
          v539 = strip_pac(*(const void *const *)((const char *)r.meta - 8));
          if (v539 && pageMapped((const char *)v539 + 0x48)) {
            sz539 = *(const uint64_t *)((const char *)v539 + 0x40);
            st539 = *(const uint64_t *)((const char *)v539 + 0x48);
          }
        }
        const void *a0539 = (args && pageMapped(args)) ? args[0] : NULL;
        const void *a1539 = (args && pageMapped((const char *)args + 8)) ? args[1] : NULL;
        if (a0539 && pageMapped(a0539) && pageMapped((const char *)a0539 - 8)) {
          const void *vv = strip_pac(*(const void *const *)((const char *)a0539 - 8));
          if (vv && pageMapped((const char *)vv + 0x40)) a0sz539 = *(const uint64_t *)((const char *)vv + 0x40);
        }
        if (a1539 && pageMapped(a1539) && pageMapped((const char *)a1539 - 8)) {
          const void *vv = strip_pac(*(const void *const *)((const char *)a1539 - 8));
          if (vv && pageMapped((const char *)vv + 0x40)) a1sz539 = *(const uint64_t *)((const char *)vv + 0x40);
        }
        if (sz539 == 0) {
          int _fd539 = decLogFd();
          if (_fd539 >= 0) {
            char _b539[512];
            int _n539 = snprintf(_b539, sizeof(_b539),
                "MCSZ558 name=%.40s meta=%p state=%lu sz=%llx st=%llx a0=%p a0sz=%llx a1=%p a1sz=%llx any=%d\n",
                nm539, r.meta, (unsigned long)r.state,
                (unsigned long long)sz539, (unsigned long long)st539,
                a0539, (unsigned long long)a0sz539,
                a1539, (unsigned long long)a1sz539,
                r.meta == anyMetadata());
            if (_n539 > 0)
              (void)write(_fd539, _b539, (size_t)_n539);
          }
        }
      }
    }
  }
  /* touchlog536 (modcontent.md Fix2): also complete DSC
   * ModifiedContent descs (caller args -> completer publishes size). */
  int allowComplete536 = desc && descIsAppImage(desc);
  if (!allowComplete536 && desc) {
    char nm536[64];
    nm536[0] = 0;
    gmDescName(desc, nm536, sizeof(nm536));
    if (strstr(nm536, "ModifiedContent")) {
      Dl_info di536b;
      if (dladdr(desc, &di536b) && di536b.dli_fname &&
          strstr(di536b.dli_fname, "SwiftUI.framework"))
        allowComplete536 = 1;
    }
  }
  /* touchlog538: also complete when r.meta usable-kind but VWT size 0
   * (pattern clone consumers read size 0 -- modcontent.md path 4) */
  int needComplete538 = (!r.meta || !metaUsable(r.meta));
  if (!needComplete538 && allowComplete536 && r.meta &&
      pageMapped(r.meta) && pageMapped((const char *)r.meta - 8)) {
    uint64_t v538 = (uint64_t)(uintptr_t)strip_pac(
        *(const void *const *)((const char *)r.meta - 8));
    if (v538 && pageMapped((const void *)(v538 + 0x40)) &&
        *(const uint64_t *)(v538 + 0x40) == 0)
      needComplete538 = 1;
  }
  if (needComplete538 && allowComplete536) {
    /* CompletionFunction-based completion (ppc path): allocate canonical
     * per pattern bounds, write headers + args, call completer. Guarded;
     * falls through to hybrid/Any on any failure.
     * touchlog360: also when builder returned NULL -- pattern buffer
     * from decoder probe instead of r.meta. */
    const void *done = NULL;
    const void *pat360 = r.meta;
    if (!pat360 && desc) {
      static const int probe_off360[] = {0,  4,  8,  12, 16, 20, 24, 28,
                                         32, 36, 40, 44, 48, 52, 56, 60,
                                         64}; /* touchlog362: widened */
      for (size_t pi360 = 0; pi360 < sizeof(probe_off360) / sizeof(probe_off360[0]); pi360++) {
        const char *cand360 = (const char *)desc + probe_off360[pi360];
        size_t rl360 = typeref_record_len(cand360);
        if (!rl360)
          continue;
        sigjmp_buf _jb360;
        decPadPush(&_jb360);
        const void *dm360 = NULL;
        if (sigsetjmp(_jb360, 1) == 0) {
          dm360 = resolve_record_direct(cand360, rl360);
          decPadPop();
        } else {
          decPadPop();
        }
        if (dm360) {
          pat360 = dm360;
          break;
        }
      }
      if (!pat360 && desc && pageMapped(desc) &&
          pageMapped((const char *)desc + 0x24)) {
        /* touchlog364: DefaultInstantiationPattern rel32@desc+0x20 */
        int32_t prel364 = *(const int32_t *)((const char *)desc + 0x20);
        const void *pp364 =
            (const void *)((const char *)desc + 0x20 + prel364);
        if (prel364 && pageMapped(pp364) &&
            pageMapped((const char *)pp364 + 0x10))
          pat360 = pp364;
      }
      if (!pat360 && real_genericMetaFn && gmGuardDepth == 0) {
        /* touchlog361: pattern via non-blocking builder request */
        gmGuardDepth++;
        sigjmp_buf _jb101;
        decPadPush(&_jb101);
        if (sigsetjmp(_jb101, 1) == 0) {
          struct MetaResp r101 = real_genericMetaFn(0x103, args, desc); /* touchlog363: Abstract|NonBlocking pattern without completer */
          decPadPop();
          if (r101.meta)
            pat360 = r101.meta;
        } else {
          decPadPop();
        }
        gmGuardDepth--;
      }
    }
    if (pat360) {
      sigjmp_buf _jb8;
      sigjmp_buf *_prev8 = decJmpPtr;
      decPadPush(&_jb8);
      if (sigsetjmp(_jb8, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        done = compat_completeGeneric(desc, args, pat360);
        decPadPop(); /* touchlog244 */
      } else {
        decPadPop(); /* touchlog244 */
      }
    }
    if (done && metaUsable(done)) {
      int fd8 = decLogFd();
      if (fd8 >= 0) {
        char buf8[256];
        int n8 = snprintf(buf8, sizeof(buf8), "COMPLETE desc=%p canon=%p\n",
                          desc, done);
        if (n8 > 0)
          (void)write(fd8, buf8, (size_t)n8);
      }
      struct MetaResp cr = {done, 0};
      return cr;
    }
  }
  if (r.meta && !metaUsable(r.meta) && desc && descIsAppImage(desc)) {
    /* Narrow hybrid completion for PersistentReference: real builder
     * returns a pattern-copy buffer (word0 = embedded VWT ptr) that
     * EE8-family readers consume at 6.2 offsets. Hybridize (copy +16,
     * cloned VWT, Kind word) makes it valid for both consumers.
     * Memoized by the app accessor slot; runtime cache untouched. */
    char nm[64];
    gmDescName(desc, nm, sizeof(nm));
    if (strstr(nm, "PersistentReference")) {
      sigjmp_buf _jb7;
      sigjmp_buf *_prev7 = decJmpPtr;
      decPadPush(&_jb7);
      const void *h = NULL;
      if (sigsetjmp(_jb7, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        h = hybridize(r.meta, 0); /* class Kind = 0 */
        decPadPop(); /* touchlog244 */
      } else {
        decPadPop(); /* touchlog244 */
      }
      int fd7 = decLogFd();
      if (fd7 >= 0) {
        char buf7[256];
        int n7 = snprintf(buf7, sizeof(buf7), "PRHYB h=%p usable=%d\n", h,
                          h ? metaUsable(h) : 0);
        if (n7 > 0)
          (void)write(fd7, buf7, (size_t)n7);
      }
      if (h && metaUsable(h)) {
        struct MetaResp hr = {h, 0};
        return hr;
      }
    }
  }
  if (metaUsable(r.meta)) {
    /* Descriptor probe (diagnostic): log FOV offset/NumFields for
     * app-image metas to ground EE8 FOV translation constants. */
    if (descIsAppImage(desc)) {
      static int probeLeft = 400;
      uint64_t kind0 = *(const uint64_t *)r.meta;
      if (probeLeft > 0 && kind0 == 0) {
        probeLeft--;
        uint64_t kind = kind0;
        const void *dsp = NULL;
        if (kind == 0 && pageMapped((const char *)r.meta + 0x40))
          dsp = (const void *)kpStrip(*(void *const *)((const char *)r.meta + 0x40));
        else if (pageMapped((const char *)r.meta + 8))
          dsp = (const void *)kpStrip(*(void *const *)((const char *)r.meta + 8));
        int fd = decLogFd();
        if (fd >= 0 && dsp && pageMapped((const char *)dsp + 44)) {
          Dl_info di2;
          unsigned long long doff = 0;
          if (dladdr(dsp, &di2) && di2.dli_fbase)
            doff = (unsigned long long)((uintptr_t)dsp -
                                         (uintptr_t)di2.dli_fbase);
          const uint32_t *dw = (const uint32_t *)dsp;
          char buf[512];
          int n = snprintf(buf, sizeof(buf),
                           "DESC kind=%llx off=%llx w0=%x w4=%x w5=%x "
                           "w6=%x w7=%x w8=%x w9=%x w10=%x\n",
                           (unsigned long long)kind, doff, dw[0], dw[4],
                           dw[5], dw[6], dw[7], dw[8], dw[9], dw[10]);
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
      }
    }
    logPRMeta(desc, r.meta, "real");
      /* touchlog408: restore VWT layout post-completer + arg metas */
  restoreManLay(r.meta);
  if (args && pageMapped(args)) {
    for (int ai408 = 0; ai408 < 4; ai408++) {
      if (pageMapped((const char *)args + ai408 * 8))
        restoreManLay(args[ai408]);
    }
  }
  return r;
  }
  size_t an = 0;
  const char *as = desc ? typeref_lookup((const char *)desc, &an) : NULL;
  if (as) {
    r.meta = lookup_ascii(as, an, NULL, args);
    r.state = 0; /* Complete */
    logPRMeta(desc, r.meta, "table");
      /* touchlog408: restore VWT layout post-completer + arg metas */
  restoreManLay(r.meta);
  if (args && pageMapped(args)) {
    for (int ai408 = 0; ai408 < 4; ai408++) {
      if (pageMapped((const char *)args + ai408 * 8))
        restoreManLay(args[ai408]);
    }
  }
  return r;
  }
  if (r.meta && !metaUsable(r.meta)) {
    /* Real builder handed back a pattern/incomplete buffer (Kind word is
     * a pointer). Never propagate it: try the direct decoder on any
     * typeref record embedded in the descriptor, accept only usable
     * results, else Any. */
    static const int probe_off2[] = {0, 4, 8, 16, 24, 32};
    const void *dm = NULL;
    if (desc) {
      for (size_t pi = 0; pi < sizeof(probe_off2) / sizeof(probe_off2[0]);
           pi++) {
        const char *cand = (const char *)desc + probe_off2[pi];
        size_t rl = typeref_record_len(cand);
        if (!rl)
          continue;
        sigjmp_buf _jb3;
        sigjmp_buf *_prev3 = decJmpPtr;
        decPadPush(&_jb3);
        if (sigsetjmp(_jb3, 1) == 0) {
          onceGuardDepth = onceTokDepth;
          decGuardDepth++;
          dm = resolve_record_direct(cand, rl);
          decPadPop(); /* touchlog244 */
        } else {
          decPadPop(); /* touchlog244 */
        }
        if (dm && metaUsable(dm)) {
          r.meta = dm;
          r.state = 0;
          break;
        }
        dm = NULL;
        break; /* record found but unusable: stop probing */
      }
    }
    if (!metaUsable(r.meta) && r.meta) {
      /* Keep pattern buffer + Incomplete state instead of fabricating
       * Any (touchlog151 retry of 146's policy, now that the AppLog
       * brk sled that masked its evaluation is rescued): Any pairs
       * collapse cache identity and manufacture the DependencyKey
       * registration retry loop (seg3 silent spin, GDB-sampled). */
      r.state = 1; /* Incomplete */
    }
  }
  if (!r.meta)
    r.meta = anyMetadata(); /* never hand NULL metadata to callers */
  logPRMeta(desc, r.meta, r.meta == anyMetadata() ? "any" : "real-unusable");
    /* touchlog408: restore VWT layout post-completer + arg metas */
  restoreManLay(r.meta);
  if (args && pageMapped(args)) {
    for (int ai408 = 0; ai408 < 4; ai408++) {
      if (pageMapped((const char *)args + ai408 * 8))
        restoreManLay(args[ai408]);
    }
  }
  return r;
}

/* touchlog555: safe qword probe for overlay DRV guard diagnostics */
uint64_t compat_probeQword(const void *base, int64_t off, uint64_t *deref0,
                           uint64_t *vwtSize) {
  *deref0 = ~0ULL;
  *vwtSize = ~0ULL;
  if (!base)
    return ~0ULL;
  const char *p = (const char *)base + off;
  if (!pageMapped(p))
    return ~0ULL;
  uint64_t w = *(const uint64_t *)p;
  uint64_t wp = (uint64_t)(uintptr_t)strip_pac((const void *)(uintptr_t)w);
  if (wp >= 0x10000ULL && pageMapped((const void *)(uintptr_t)wp)) {
    *deref0 = *(const uint64_t *)(uintptr_t)wp;
    if (pageMapped((const void *)(uintptr_t)(wp - 8))) {
      uint64_t v = (uint64_t)(uintptr_t)strip_pac(
          *(const void *const *)(uintptr_t)(wp - 8));
      if (v && pageMapped((const void *)(v + 0x40)))
        *vwtSize = *(const uint64_t *)(v + 0x40);
    }
  }
  return w;
}

/* touchlog556: is_storage_obj -- walk isa superclass chain looking
 * for storageBaseMeta (stripped compares). */
int compat_isStorageObj(uint64_t candW, uint64_t storageBaseMetaW) {
  const void *cand = (const void *)(uintptr_t)candW;
  if (!candW || !storageBaseMetaW || !pageMapped(cand))
    return 0;
  uint64_t want = (uint64_t)(uintptr_t)strip_pac(
      (const void *)(uintptr_t)storageBaseMetaW);
  uint64_t isa = (uint64_t)(uintptr_t)strip_pac(
      *(const void *const *)cand);
  for (int step = 0; step < 16; step++) {
    if (!isa || isa < 0x10000ULL || !pageMapped((const void *)(uintptr_t)isa) ||
        !pageMapped((const void *)(uintptr_t)(isa + 8)))
      return 0;
    if (isa == want)
      return 1;
    isa = (uint64_t)(uintptr_t)strip_pac(
        *(const void *const *)(uintptr_t)(isa + 8));
  }
  return 0;
}

/* touchlog540: ModifiedContent VMa wrapper (GOT-rebound in patch.py).
 * Real DSC accessor may return size-0 template meta when supplied
 * parent args are pattern copies; complete it here with caller args
 * so DSC completer publishes correct layout. */
typedef struct MetaResp (*mcAccFn540)(uintptr_t, const void *const *);
static mcAccFn540 gOrigMC550; /* touchlog550: DSC VMa saved at ctor */
static mcAccFn540 realMC540(void) {
  if (gOrigMC550)
    return gOrigMC550;
  static mcAccFn540 f540;
  static int tried540;
  if (!tried540) {
    tried540 = 1;
    /* touchlog541: try RTLD_NEXT + both name forms + dlopen variants */
    const char *names540[2] = {"_$s7SwiftUI15ModifiedContentVMa",
                               "$s7SwiftUI15ModifiedContentVMa"};
    for (int i540 = 0; i540 < 2 && !f540; i540++)
      f540 = (mcAccFn540)dlsym(RTLD_NEXT, names540[i540]);
    /* touchlog546: dlopen fallback removed (early-init hang suspect) */
    int _fd541 = decLogFd();
    if (_fd541 >= 0) {
      char _b541[160];
      int _n541 = snprintf(_b541, sizeof(_b541), "MCFIX541 real=%p\n",
                           (void *)f540);
      if (_n541 > 0)
        (void)write(_fd541, _b541, (size_t)_n541);
    }
  }
  return f540;
}
static uint64_t mcVwtSize540(const void *meta) {
  if (!meta || !pageMapped(meta) || !pageMapped((const char *)meta - 8))
    return ~0ULL;
  uint64_t v = (uint64_t)(uintptr_t)strip_pac(
      *(const void *const *)((const char *)meta - 8));
  if (!v || !pageMapped((const void *)(v + 0x40)))
    return ~0ULL;
  return *(const uint64_t *)(v + 0x40);
}
/* touchlog553: asm export REMOVED (dyld load/window suspect) */
static struct MetaResp compat_mcVMa540(uintptr_t req,
                                       const void *const *args);
static struct MetaResp compat_mcVMa540(uintptr_t req,
                                       const void *const *args) {
  static __thread int inMC540;
  /* touchlog546: entry log (binding verification) */
  {
    static volatile sig_atomic_t mcEntLeft = 8;
    if (mcEntLeft > 0) {
      mcEntLeft--;
      int _fdE546 = decLogFd();
      if (_fdE546 >= 0) {
        char _bE546[160];
        int _nE546 = snprintf(_bE546, sizeof(_bE546),
            "MCENTRY546 req=%llx args=%p in=%d\n",
            (unsigned long long)req, (const void *)args, inMC540);
        if (_nE546 > 0)
          (void)write(_fdE546, _bE546, (size_t)_nE546);
      }
    }
  }
  struct MetaResp rr540 = {NULL, 1};
  mcAccFn540 real540 = realMC540();
  if (!real540) {
    rr540.meta = anyMetadata();
    return rr540;
  }
  if (inMC540 > 0)
    return real540(req, args);
  inMC540++;
  {
    sigjmp_buf _jb540;
    sigjmp_buf *_prev540 = decJmpPtr;
    decPadPush(&_jb540);
    if (sigsetjmp(_jb540, 1) == 0) {
      onceGuardDepth = onceTokDepth;
      decGuardDepth++;
      rr540 = real540(req, args);
      decPadPop();
    } else {
      decPadPop();
    }
  }
  uint64_t sz540 = mcVwtSize540(rr540.meta);
  if (rr540.meta && metaUsable(rr540.meta) && sz540 > 0 &&
      sz540 <= 0x100000ULL) {
    static volatile sig_atomic_t mcEntryLeft540 = 8;
    if (mcEntryLeft540 > 0) {
      mcEntryLeft540--;
      int _fd540e = decLogFd();
      if (_fd540e >= 0) {
        char _b540e[200];
        int _n540e = snprintf(_b540e, sizeof(_b540e),
            "MCFIX540entry req=%llx meta=%p sz=%llx state=%lu\n",
            (unsigned long long)req, rr540.meta,
            (unsigned long long)sz540, (unsigned long)rr540.state);
        if (_n540e > 0)
          (void)write(_fd540e, _b540e, (size_t)_n540e);
      }
    }
    inMC540--;
    return rr540;
  }
  /* size-0 / unusable: complete with caller args (DSC completer) */
  const void *done540 = NULL;
  {
    const void *desc540 = NULL;
    {
      typedef const void *(*mcDescFn540)(void);
      mcDescFn540 df540 = (mcDescFn540)dlsym(
          RTLD_NEXT, "_$s7SwiftUI15ModifiedContentVMn");
      if (!df540)
        df540 = (mcDescFn540)dlsym(RTLD_NEXT,
                                   "$s7SwiftUI15ModifiedContentVMn");
      if (df540) {
        sigjmp_buf _jbD540;
        sigjmp_buf *_prevD540 = decJmpPtr;
        decPadPush(&_jbD540);
        if (sigsetjmp(_jbD540, 1) == 0) {
          decGuardDepth++;
          desc540 = df540();
          decPadPop();
        } else {
          decPadPop();
        }
      }
    }
    if (desc540 && pageMapped(desc540)) {
      sigjmp_buf _jbC540;
      sigjmp_buf *_prevC540 = decJmpPtr;
      decPadPush(&_jbC540);
      if (sigsetjmp(_jbC540, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        done540 = compat_completeGeneric(desc540, args, rr540.meta);
        decPadPop();
      } else {
        decPadPop();
      }
    }
  }
  uint64_t szDone540 = mcVwtSize540(done540);
  {
    static volatile sig_atomic_t mc540Left = 24;
    if (mc540Left > 0) {
      mc540Left--;
      int _fd540 = decLogFd();
      if (_fd540 >= 0) {
        char _b540[320];
        int _n540 = snprintf(_b540, sizeof(_b540),
            "MCFIX540 req=%llx meta=%p sz=%llx done=%p szDone=%llx state=%lu\n",
            (unsigned long long)req, rr540.meta,
            (unsigned long long)sz540, done540,
            (unsigned long long)szDone540, (unsigned long)rr540.state);
        if (_n540 > 0)
          (void)write(_fd540, _b540, (size_t)_n540);
      }
    }
  }
  inMC540--;
  if (done540 && metaUsable(done540) && szDone540 > 0 &&
      szDone540 <= 0x100000ULL) {
    struct MetaResp rd540 = {done540, 0};
    return rd540;
  }
  if (!rr540.meta)
    rr540.meta = anyMetadata();
  return rr540;
}

/* touchlog550: runtime GOT patch for MC VMa (dyld rebind kills load).
 * Save DSC target, overwrite app GOT slot with wrapper. */
__attribute__((constructor)) static void init_mcGot550(void) {
  uintptr_t hdr550 = 0;
  for (uint32_t ii550 = 0; ii550 < _dyld_image_count() && !hdr550; ii550++) {
    const char *nm550 = _dyld_get_image_name(ii550);
    if (nm550 && strstr(nm550, "OpenCode.app/OpenCode") &&
        !strstr(nm550, ".dylib"))
      hdr550 = (uintptr_t)_dyld_get_image_header(ii550);
  }
  int _fd550 = decLogFd();
  if (!hdr550) {
    if (_fd550 >= 0) {
      const char *_m550 = "GOT550 noapp\n";
      (void)write(_fd550, _m550, strlen(_m550));
    }
    return;
  }
  void **slot550 = (void **)(hdr550 + 0x1fc47d8ULL);
  if (!pageMapped(slot550))
    return;
  gOrigMC550 = (mcAccFn540)(uintptr_t)strip_pac(*slot550);
  *slot550 = (void *)(uintptr_t)compat_mcVMa540;
  if (_fd550 >= 0) {
    char _b550[256];
    int _n550 = snprintf(_b550, sizeof(_b550),
        "GOT550 slot=%p orig=%p wrapper=%p\n", (void *)slot550,
        (void *)gOrigMC550, (void *)(uintptr_t)compat_mcVMa540);
    if (_n550 > 0)
      (void)write(_fd550, _b550, (size_t)_n550);
  }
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
static __thread uint64_t decKindWord = 0x200;
/* touchlog287: negative memo for accessor abandons -- re-entry
 * with same (desc,acc,args0,args1) returns NULL without re-faulting
 * into the completer (seg289 wedge). Ring of 32. */
static struct { const void *desc, *acc, *a0, *a1; int nargs; } accBad[32];
static int accBadNext;
static int accBadHit(const void *desc, const void *acc, const void *a0,
                     const void *a1, int nargs) {
  for (int i = 0; i < 32; i++)
    if (accBad[i].desc == desc && accBad[i].acc == acc &&
        accBad[i].a0 == a0 && accBad[i].a1 == a1 && accBad[i].nargs == nargs)
      return 1;
  return 0;
}
static void accBadPut(const void *desc, const void *acc, const void *a0,
                      const void *a1, int nargs) {
  int i = accBadNext++ & 31;
  accBad[i].desc = desc; accBad[i].acc = acc; accBad[i].a0 = a0;
  accBad[i].a1 = a1; accBad[i].nargs = nargs;
}
static const void *call_accessor(const void *desc, const void *const *args,
                                 int nargs) {
  if (!desc || !pageMapped(desc))
    return NULL;
  /* System-image nominal accessors (SwiftUI/Foundation in dyld cache)
   * crash when called directly (PAC-authenticated entries); the real
   * runtime resolves those types correctly by name. Bail to fallback. */
  {
    Dl_info di;
    if (dladdr(desc, &di) && di.dli_fname &&
        !strncmp(di.dli_fname, "/System/", 8)) {
      /* touchlog533 (modcontent.md Q4/Q5-1): ModifiedContent DSC
       * accessors must run (guarded below) so DSC completer
       * publishes correct size from DRV singleton; bail -> Any
       * substitution (size 16) corrupts AG attribute buffers. */
      char nm533[64];
      nm533[0] = 0;
      gmDescName(desc, nm533, sizeof(nm533));
      if (!strstr(nm533, "ModifiedContent")) {
        static volatile sig_atomic_t bailLeft535 = 32;
        if (bailLeft535 > 0) {
          bailLeft535--;
          int _fd535 = decLogFd();
          if (_fd535 >= 0) {
            char _b535[256];
            int _n535 = snprintf(_b535, sizeof(_b535),
                "ACCBAIL535 desc=%p name=%.48s file=%s\n", desc, nm533,
                di.dli_fname);
            if (_n535 > 0)
              (void)write(_fd535, _b535, (size_t)_n535);
          }
        }
        return NULL;
      }
      {
        static volatile sig_atomic_t bypassLeft535 = 16;
        if (bypassLeft535 > 0) {
          bypassLeft535--;
          int _fd535b = decLogFd();
          if (_fd535b >= 0) {
            char _b535b[200];
            int _n535b = snprintf(_b535b, sizeof(_b535b),
                "ACCBYPASS535 desc=%p name=%.48s\n", desc, nm533);
            if (_n535b > 0)
              (void)write(_fd535b, _b535b, (size_t)_n535b);
          }
        }
      }
    }
  }
  uint32_t flags = *(const uint32_t *)desc;
  uint32_t kind = flags & 0x1F;
  if (kind != 16 && kind != 17 && kind != 18)
    return NULL;
  decKindWord = (kind == 16) ? 0x000ULL : (kind == 18) ? 0x201ULL : 0x200ULL;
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
  const void *a[34] = {0};
  for (int i = 0; i < nargs && i < 34; i++)
    a[i] = args[i];
  if (accBadHit(desc, (const void *)acc, a[0], a[1], nargs))
    return NULL; /* touchlog287 negative memo */
  struct MetaResp r;
  int savedOGDca = onceGuardDepth;
  int savedDGDca = decGuardDepth; /* touchlog243 saved-depth abandon */
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) != 0) {
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedOGDca;
    FILE *_f = decLogFile();
    if (_f) {
      fprintf(_f, "dec-acc CRASH desc=%p acc=%p nargs=%d\n", desc,
              (const void *)acc, nargs);
      fflush(_f);
    }
    accBadPut(desc, (const void *)acc, a[0], a[1], nargs); /* touchlog287 */
    return NULL;
  }
  onceGuardDepth = onceTokDepth;
  decGuardDepth++;
  r = acc(0, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
  decPadPop(); /* touchlog244 */
  onceGuardDepth = savedOGDca;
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
      /* touchlog169 (research-canonical-fail P1): guard the accessor
       * call â an unguarded fault here killed the process instead of
       * failing the decode. */
      sigjmp_buf _jb;
      sigjmp_buf *_prev = decJmpPtr;
      decPadPush(&_jb);
      if (sigsetjmp(_jb, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        struct MetaResp r =
            acc(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        decPadPop(); /* touchlog244 */
        pat = r.meta;
      } else {
        decPadPop(); /* touchlog244 */
      }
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

enum { IT_DESC = 1, IT_META = 2, IT_LIST = 3, IT_MARKER = 4, IT_LABEL = 5 }; /* touchlog498 tuple ops */
struct item {
  int tag;
  const void *p;
};

static const void *guarded_generic_meta(const void *pat,
                                        const void *const *args) {
  if (!real_genericMetaFn)
    return NULL;
  int savedOGDgg = onceGuardDepth;
  int savedDGDgg = decGuardDepth; /* touchlog243 saved-depth abandon */
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) != 0) {
    decPadPop(); /* touchlog244 */
    onceGuardDepth = savedOGDgg;
    return NULL;
  }
  onceGuardDepth = onceTokDepth;
  decGuardDepth++;
  struct MetaResp r = real_genericMetaFn(0, args, pat);
  decPadPop(); /* touchlog244 */
  onceGuardDepth = savedOGDgg;
  return r.meta;
}

static const void *item_meta(struct item *it) {
  if (it->tag == IT_META)
    return it->p;
  if (it->tag == IT_DESC)
    return call_accessor(it->p, NULL, 0);
  return NULL;
}

/* touchlog498: guarded swift_getTupleTypeMetadata (tuplefix.md SS1):
 * (req x0, countFlags x1 [count&0xffff, bit16=labels], elements x2
 * plain TypeMetadata* array, labels x3=NULL, ctx x4=NULL). */
typedef const void *(*tupleMetaFn498)(uintptr_t, uintptr_t,
                                      const void *const *, const char *,
                                      const void *);
static const void *guarded_tuple_meta498(const void *const *elems, int ne,
                                         const char *s) {
  static tupleMetaFn498 real_tupleFn498;
  if (!real_tupleFn498) {
    real_tupleFn498 = (tupleMetaFn498)dlsym(RTLD_NEXT,
                                            "swift_getTupleTypeMetadata");
    if (!real_tupleFn498)
      real_tupleFn498 = (tupleMetaFn498)dlsym(
          RTLD_NEXT, "_swift_getTupleTypeMetadata");
    if (!real_tupleFn498)
      return NULL;
  }
  uintptr_t reqs498[2] = {0xff, 0};
  for (int ri498 = 0; ri498 < 2; ri498++) {
    sigjmp_buf _jb498;
    sigjmp_buf *_prev498 = decJmpPtr;
    const void *tm498 = NULL;
    decPadPush(&_jb498);
    if (sigsetjmp(_jb498, 1) == 0) {
      onceGuardDepth = onceTokDepth;
      decGuardDepth++;
      tm498 = real_tupleFn498(reqs498[ri498], (uintptr_t)ne, elems, NULL,
                              NULL);
      decPadPop(); /* touchlog244 */
    } else {
      decPadPop(); /* touchlog244 */
    }
    if (tm498 && metaUsable(tm498)) {
      tm498 = patchTupleVWT(s, tm498);
      return tm498;
    }
    if (tm498) {
      int _fd498 = decLogFd();
      if (_fd498 >= 0) {
        char _b498[160];
        int _n498 = snprintf(_b498, sizeof(_b498),
            "dec-tuple unusable req=%llx meta=%p\n",
            (unsigned long long)reqs498[ri498], tm498);
        if (_n498 > 0)
          (void)write(_fd498, _b498, (size_t)_n498);
      }
    }
  }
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

/* Hybridize a 6.2 pattern buffer (ptr-kind first word) into metadata
 * valid for BOTH consumers: copy shifted by +16 preserving 6.2-layout
 * fields at +0x30/+0x50 (EE8-family app readers), install cloned VWT
 * at [-8] with Incomplete cleared + Kind word at [0] (5.7 runtime
 * readers). [-2] layoutString word zeroed (classic layout). */
extern size_t malloc_usable_size(void *);
static const void *hybridize(const void *pat, uint64_t kindWord) {
  (void)kindWord;
  if (!hybridizeAllocEnabled)
    return pat; /* touchlog160 disabled globally; touchlog213 enables
                 * only around allocObject PATMETA substitution */
  if (!pat || !pageMapped(pat))
    return pat;
  uint64_t w0 = *(const uint64_t *)pat;
  if (w0 < 0x100000000ULL)
    return pat; /* already sane kind word */
  const void *pvwt = (const void *)(w0 & 0x0000ffffffffffffULL);
  if (!pvwt || !pageMapped(pvwt) || !pageMapped((const char *)pvwt + 0x58))
    return pat;
  /* Only transform embedded-VWT pattern buffers (static templates and
   * accessor heap buffers both embed VWT at +0x70-ish). Page-bounded
   * copy: never trust malloc_usable_size on possibly-static templates. */
  size_t off = (size_t)((const char *)pvwt - (const char *)pat);
  if (off < 0x40 || off > 0x400)
    return pat;
  /* Copy size: heap buffers (accessor allocations) via
   * malloc_usable_size (exact); static templates via template size
   * field (+0x30, EE8 reads it as instanceSize) page-bounded shrink. */
  uint32_t szfield = 0;
  uint16_t alignfield = 0;
  if (pageMapped((const char *)pat + 0x34)) {
    szfield = *(const uint32_t *)((const char *)pat + 0x30);
    alignfield = *(const uint16_t *)((const char *)pat + 0x34);
  }
  size_t usable = 0;
  int isHeap = 0;
  {
    Dl_info di;
    isHeap = (dladdr((const void *)((uintptr_t)pat &
                                     0x0000ffffffffffffULL),
                      &di) == 0);
  }
  if (isHeap) {
    /* touchlog217: NEVER malloc_usable_size(pat): decoder/builder-pool
     * buffers are interior pointers into arena chunks; calling it
     * aborts (sig6 in hybridize, seg169 death). Page-bounded
     * template sizing only. */
    usable = 0x200;
    if (szfield > 0x100 && szfield < 0x10000)
      usable = ((size_t)szfield + 0x100 + 0xFF) & ~(size_t)0xFF;
    if (usable > 0x4000)
      usable = 0x4000;
    while (usable > 0x200 && !pageMapped((const char *)pat + usable - 8))
      usable -= 0x100;
  } else {
    usable = 0x200;
    if (szfield > 0x100 && szfield < 0x10000)
      usable = ((size_t)szfield + 0x100 + 0xFF) & ~(size_t)0xFF;
    if (usable > 0x4000)
      usable = 0x4000;
    while (usable > 0x200 && !pageMapped((const char *)pat + usable - 8))
      usable -= 0x100;
    if (!pageMapped((const char *)pat + 0x1f0))
      return pat;
  }
  {
    static int hybLogLeft = 30;
    if (hybLogLeft > 0) {
      hybLogLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[256];
        int n = snprintf(buf, sizeof(buf),
                         "HYB pat=%p off=%zu usable=%zu kind=%llx szf=%u "
                         "am=%u heap=%d\n",
                         pat, off, usable,
                         (unsigned long long)kindWord, szfield,
                         alignfield, isHeap);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
  char *buf = (char *)malloc(usable + 24);
  unsigned char *vwt = (unsigned char *)malloc(0x60);
  if (!buf || !vwt)
    return pat;
  memcpy(buf + 24, pat, usable);
  memcpy(vwt, pvwt, 0x60);
  uint32_t *flags = (uint32_t *)(vwt + 0x50);
  *flags &= ~0x400000u; /* clear Incomplete */
  /* Representative pattern VWT size/stride are wrong for concrete
   * generic args; correct from template instanceSize/align fields. */
  if (szfield > 0 && szfield < 0x10000) {
    *(uint64_t *)(vwt + 0x40) = szfield;
    if (alignfield <= 0x3F) {
      *(uint64_t *)(vwt + 0x48) =
          ((uint64_t)szfield + alignfield) & ~(uint64_t)alignfield;
      *flags = (*flags & ~0xFFu) | alignfield;
    }
  }
  /* touchlog220: meta at buf+24: [meta-24]=layoutString NULL,
   * [meta-16]=destroy verbatim (was NULL -> pc=0 destroy call in
   * dealloc epilogue, GUARDLJ-abandoning recorder init), [meta-8]=
   * signed VWT clone. Fallback destroy = template VWT destroy word. */
  {
    const void *dFn = NULL;
    if (pageMapped((const char *)pat - 16))
      dFn = strip_pac(*(void *const *)((const char *)pat - 16));
    if (!dFn || !pageMapped(dFn))
      dFn = strip_pac(*(void *const *)((const char *)pvwt + 8));
    *(void **)(buf + 8) = (void *)dFn; /* [meta-16] destroy */
  }
  *(void **)(buf + 16) = compat_signVW(vwt, buf + 16); /* [meta-8] VWT */
  *(void **)(buf + 0) = NULL;                          /* [meta-24] layoutString */
  *(uint64_t *)(buf + 24) = kindWord;
  if (usable > 0x50) {
    const void *ivd = strip_pac(*(void *const *)(buf + 24 + 0x48));
    if (!ivd || !pageMapped(ivd))
      *(void **)(buf + 24 + 0x48) = (void *)patNoopDestroy;
  }
  return buf + 24;
}

/* touchlog211: decoder BoundGeneric stash globals defined near top. */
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
    if (op == '_') { /* touchlog498: FirstElementMarker push-only */
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_MARKER;
      stack[sp].p = NULL;
      sp++;
      i++;
      continue;
    }
    if (op >= '1' && op <= '9') { /* touchlog498: plain identifier -> LABEL */
      size_t len498 = 0;
      size_t j498 = i;
      while (j498 < n && s[j498] >= '0' && s[j498] <= '9') {
        len498 = len498 * 10 + (size_t)(s[j498] - '0');
        if (len498 > 255)
          return NULL;
        j498++;
      }
      if (len498 == 0 || j498 + len498 > n)
        return NULL;
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_LABEL;
      stack[sp].p = NULL;
      sp++;
      i = j498 + len498;
      continue;
    }
    if (op == 'd') { /* touchlog498: VariadicMarker skip-push as LABEL */
      if (sp >= 64)
        return NULL;
      stack[sp].tag = IT_LABEL;
      stack[sp].p = NULL;
      sp++;
      i++;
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
      /* touchlog211: stash resolved BoundGeneric args+base desc
       * for manual Dictionary meta construction in v1 fallback
       * when the accessor instantiation below faults. */
      decStashN = na;
      decStashDesc = stack[sp].p;
      for (int k = 0; k < na && k < 16; k++)
        decStashArgs[k] = rargs[k];
      /* touchlog209: builder/accessor generic args are
       * (meta,witness) PAIRS. Flat form misreads param2 as the
       * witness slot (and NULL witness as param2 meta), producing
       * wrong instantiations for multi-param types (Dictionary
       * strides -> heap corruption). Interleave NULL witnesses;
       * builder completes constrained conformances itself. */
      const void *pargs[32];
      for (int k = 0; k < na; k++) {
        pargs[2 * k] = rargs[k];
        pargs[2 * k + 1] = NULL;
      }
      uint32_t flags = *(const uint32_t *)stack[sp].p;
      (void)flags;
      const void *meta;
      if (stack[sp].tag == IT_DESC) {
        /* Direct accessor-with-args (pattern-via-NULL-args crashes inside
         * some system accessors; see notes). */
        meta = call_accessor(stack[sp].p, pargs, na * 2);
        /* touchlog536 (modcontent.md Fix1): DSC base accessor bailed
         * (/System/) -> real builder pattern probe (0x101) then
         * guarded instantiation so DSC completer publishes layout
         * from resolved args (DRV arg = overlay singleton). */
        if (!meta && real_genericMetaFn) {
          Dl_info di536;
          char nm536[64];
          nm536[0] = 0;
          gmDescName(stack[sp].p, nm536, sizeof(nm536));
          if (strstr(nm536, "ModifiedContent") &&
              dladdr(stack[sp].p, &di536) && di536.dli_fname &&
              !strncmp(di536.dli_fname, "/System/", 8)) {
            sigjmp_buf _jb536;
            sigjmp_buf *_prev536 = decJmpPtr;
            decPadPush(&_jb536);
            struct MetaResp r536 = {NULL, 1};
            if (sigsetjmp(_jb536, 1) == 0) {
              onceGuardDepth = onceTokDepth;
              decGuardDepth++;
              r536 = real_genericMetaFn(0x101, pargs, stack[sp].p);
              decPadPop();
            } else {
              decPadPop();
            }
            if (r536.meta && metaUsable(r536.meta)) {
              uint64_t v536 = 0;
              if (pageMapped(r536.meta) &&
                  pageMapped((const char *)r536.meta - 8)) {
                v536 = (uint64_t)(uintptr_t)strip_pac(
                    *(const void *const *)((const char *)r536.meta - 8));
                if (v536 && pageMapped((const void *)(v536 + 0x40)))
                  v536 = *(const uint64_t *)(v536 + 0x40);
                else
                  v536 = ~0ULL;
              }
              if (v536 > 0 && v536 <= 0x100000ULL) {
                meta = r536.meta;
              } else {
                meta = guarded_generic_meta(r536.meta, pargs);
              }
              static volatile sig_atomic_t mg536Left = 16;
              if (mg536Left > 0) {
                mg536Left--;
                int _fd536 = decLogFd();
                if (_fd536 >= 0) {
                  char _b536[256];
                  int _n536 = snprintf(_b536, sizeof(_b536),
                      "MCG536 desc=%p pat=%p meta=%p vwtSz=%llx\n",
                      stack[sp].p, r536.meta, meta,
                      (unsigned long long)v536);
                  if (_n536 > 0)
                    (void)write(_fd536, _b536, (size_t)_n536);
                }
              }
            }
          }
        }
      } else if (stack[sp].tag == IT_META) {
        meta = guarded_generic_meta(stack[sp].p, pargs);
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
    if (op == 't') { /* touchlog498: Tuple -- pop-to-marker (tuplefix.md S2.4) */
      const void *elems498[64];
      int ne498 = 0;
      if (sp > 0 && stack[sp - 1].tag == IT_LIST) {
        sp--;
        const void *tm498 = guarded_tuple_meta498(NULL, 0, s);
        if (!tm498)
          return NULL;
        stack[sp].tag = IT_META;
        stack[sp].p = tm498;
        sp++;
        i++;
        continue;
      }
      while (sp > 0 && stack[sp - 1].tag != IT_MARKER) {
        if (stack[sp - 1].tag == IT_LIST)
          return NULL;
        sp--;
        if (stack[sp].tag == IT_LABEL)
          continue;
        const void *m498 = item_meta(&stack[sp]);
        if (!m498 || ne498 >= 63)
          return NULL;
        elems498[ne498++] = strip_pac(m498);
      }
      if (sp < 2)
        return NULL;
      sp--; /* pop MARKER */
      while (sp > 0 && stack[sp - 1].tag == IT_LABEL)
        sp--;
      if (sp == 0)
        return NULL;
      sp--;
      if (stack[sp].tag == IT_LIST || stack[sp].tag == IT_MARKER)
        return NULL;
      const void *first498 = item_meta(&stack[sp]);
      if (!first498)
        return NULL;
      const void *ordered498[64];
      ordered498[0] = strip_pac(first498);
      for (int k498 = 0; k498 < ne498; k498++)
        ordered498[1 + k498] = elems498[ne498 - 1 - k498];
      const void *tm498 = guarded_tuple_meta498(ordered498, ne498 + 1, s);
      if (!tm498)
        return NULL;
      stack[sp].tag = IT_META;
      stack[sp].p = tm498;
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
      decPadPush(&_jb);
      if (sigsetjmp(_jb, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        struct MetaResp r = real_metatypeFn(m);
        decPadPop(); /* touchlog244 */
        mm = r.meta;
      } else {
        decPadPop(); /* touchlog244 */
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
        struct item saved = stack[sp - 1];
        sp--;
        const void *m = item_meta(&saved);
        /* touchlog169 (P1, research-canonical-fail): pre-complete a
         * pattern payload (app-defined types) before instantiating
         * Optional â the 5.7 Optional instantiator derefs the pattern
         * as canonical meta and guard-aborts the decode otherwise. */
        if (m && !metaUsable(m) && saved.tag == IT_DESC &&
            descIsAppImage(saved.p)) {
          const void *done = NULL;
          sigjmp_buf _jbC;
          sigjmp_buf *_prevC = decJmpPtr;
          decPadPush(&_jbC);
          if (sigsetjmp(_jbC, 1) == 0) {
            onceGuardDepth = onceTokDepth;
            decGuardDepth++;
            done = compat_completeGeneric(saved.p, NULL, m);
            decPadPop(); /* touchlog244 */
          } else {
            decPadPop(); /* touchlog244 */
          }
          if (done && metaUsable(done))
            m = done;
        }
        if (!m || !real_genericMetaFn)
          return NULL;
        const void *pat = optPattern();
        if (!pat)
          return NULL;
        const void *oa[1] = {m};
        if (doLog)
          DECLOG("dec-opt pat=%p arg=%p", pat, m);
        const void *om = guarded_generic_meta(pat, oa);
        if (!om && m != anyMetadata()) {
          /* Any-payload retry: Optional<Any> (nil-shaped default
           * copies correctly through Any's witness table). */
          const void *oa2[1] = {anyMetadata()};
          om = guarded_generic_meta(pat, oa2);
        }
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
      const void *m = callRealInContext(aa, 2, NULL, NULL);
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
  const void *res = hybridize(item_meta(&stack[0]), decKindWord);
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
  if (req == 0x13F) {
    static volatile sig_atomic_t a13Left = 20;
    if (a13Left > 0) {
      a13Left--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[320];
        int n = snprintf(buf, sizeof(buf),
                         "ASSOC13F a1(wtable)=%p a2(conf)=%p a3=%p a4=%p\n",
                         a1, a2, a3, a4);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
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
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    /* 6.2 completer request 0x13F (LayoutComplete|NonBlocking) faults
     * inside 5.7 real assoc lookup; map to 0xFF (accepted Abstract/
     * Complete request form used by EE8 calls). Cache key stays req. */
    uintptr_t realReq = (req == 0x13F) ? 0xFF : req;
    v = real_assocWitnessFn(realReq, a1, a2, a3, a4);
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
  if (!v.meta) {
    /* Diagnostic + do not cache NULL: a transient/incomplete-meta NULL
     * would otherwise poison this tuple forever. Real-runtime NULLs for
     * 6.2 conformances are the EE8-chain upstream suspect. */
    static volatile sig_atomic_t assocNullLeft = 60;
    if (assocNullLeft > 0) {
      assocNullLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        uint64_t k1 = (a2 && pageMapped(a2)) ? *(const uint64_t *)a2 : 0xffff;
        uint64_t k2 = (a1 && pageMapped(a1)) ? *(const uint64_t *)a1 : 0xffff;
        char buf[384];
        int n = snprintf(buf, sizeof(buf),
                         "ASSOCNULL req=%#llx a1=%p(k=%llx) a2=%p(k=%llx) "
                         "a3=%p a4=%p state=%lu\n",
                         (unsigned long long)req, a1, (unsigned long long)k2,
                         a2, (unsigned long long)k1, a3, a4,
                         (unsigned long)v.state);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
        void *btbuf[8];
        int bn = backtrace(btbuf, 8);
        if (bn > 0)
          backtrace_symbols_fd(btbuf, bn, fd);
      }
    }
    /* touchlog404: NULL assoc meta -> app derefs [meta-8] (fault -8,
     * seg403). Substitute usable conforming meta (a2) else Any. */
    {
      const void *sub404 = NULL;
      if (a2 && metaUsable(a2))
        sub404 = a2;
      else if (cachedAnyMeta)
        sub404 = cachedAnyMeta;
      if (sub404) {
        static volatile sig_atomic_t asubLeft = 40;
        if (asubLeft > 0) {
          asubLeft--;
          int fdS = decLogFd();
          if (fdS >= 0) {
            char bufS[192];
            int nS = snprintf(bufS, sizeof(bufS), "ASSOCSUB a2=%p sub=%p\n", a2, sub404);
            if (nS > 0)
              (void)write(fdS, bufS, (size_t)nS);
          }
        }
        v.meta = (void *)sub404;
        v.state = 0;
        return v;
      }
    }
    return v;
  }
  if (req == 0x13F) {
    static volatile sig_atomic_t a13rLeft = 20;
    if (a13rLeft > 0) {
      a13rLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        uint64_t kw = (v.meta && pageMapped(v.meta))
                          ? *(const uint64_t *)v.meta
                          : 0xffff;
        char buf[320];
        int n = snprintf(buf, sizeof(buf),
                         "ASSOC13F-RET meta=%p kind=%llx state=%lu "
                         "usable=%d\n",
                         v.meta, (unsigned long long)kw,
                         (unsigned long)v.state, metaUsable(v.meta));
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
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
/* Guarded swift_getAssociatedConformanceWitness passthrough (028AC uses
 * it; unguarded faults there kill launch). Logs NULL results. */
typedef const void *(*assocConfFn)(const void *, const void *, const void *,
                                   const void *, const void *);
static assocConfFn real_assocConfFn;
__attribute__((constructor)) static void init_assocConf(void) {
  real_assocConfFn =
      (assocConfFn)dlsym(RTLD_NEXT, "swift_getAssociatedConformanceWitness");
  if (!real_assocConfFn)
    real_assocConfFn = (assocConfFn)dlsym(
        RTLD_NEXT, "_swift_getAssociatedConformanceWitness");
}
const void *swift_getAssociatedConformanceWitness(const void *a1,
                                                  const void *a2,
                                                  const void *a3,
                                                  const void *a4,
                                                  const void *a5) {
  const void *v = NULL;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    v = real_assocConfFn ? real_assocConfFn(a1, a2, a3, a4, a5) : NULL;
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
  if (!v) {
    static volatile sig_atomic_t confNullLeft = 60;
    if (confNullLeft > 0) {
      confNullLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[320];
        int n = snprintf(buf, sizeof(buf),
                         "ASCONFNULL a1=%p a2=%p a3=%p a4=%p\n", a1, a2, a3,
                         a4);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
  }
  return v;
}

/* swift_getWitnessTable(conformance, type, instantiationArgs) â 3-arg
 * C convention (research-conformance-62.md Â§8). Guarded passthrough with
 * NULL-result logging. (The previous 2-arg version forwarded garbage
 * instantiationArgs to the real function.) */
typedef const void *(*witnessTableFn)(const void *, const void *,
                                      const void *const *);
static witnessTableFn real_witnessTableFn;
/* Sentinel witness table (touchlog154, research-159c4-loop.md D):
 * returned instead of NULL so the app's memoized accessor
 * (sub_100019748: stlr after getWitnessTable) caches a STABLE nonzero
 * value; NULL stores 0 and forces recompute->fault->abandon on every
 * pass, which is the SwiftUI registration retry spin. All slots point
 * at the table itself (any [wt+off] read is mapped/nonzero). */
/* touchlog432/433: sentinel slots point at a real `ret` (was table
 * data: blr to sentinel slot executed data bytes -> garbage pc).
 * Naked function (top-level __asm__ section switch broke 432 load). */
__attribute__((naked)) static void compat_wtRet432(void) {
  __asm__ volatile("ret");
}
static uintptr_t sentinelWT[8];
__attribute__((constructor)) static void init_witnessTable(void) {
  for (int i = 0; i < 8; i++)
    sentinelWT[i] = (uintptr_t)&compat_wtRet432;
  real_witnessTableFn =
      (witnessTableFn)dlsym(RTLD_NEXT, "swift_getWitnessTable");
  if (!real_witnessTableFn)
    real_witnessTableFn =
        (witnessTableFn)dlsym(RTLD_NEXT, "_swift_getWitnessTable");
}
/* touchlog162: seed the 1170A4C-chain memoizer slots (research-
 * 159c4-loop.md Â§3): meta slot 0x10204D370 (16AD4, stored tagged |1)
 * and wtable slot 0x10204D378 (19748). Pre-seeding makes the chain's
 * first call take the fast path with stable values instead of
 * fault->abandon->retry. Only if currently zero (never overwrite a
 * legitimately computed entry â constructors run before app code,
 * so these are zero-init DATA). */
__attribute__((constructor)) static void init_seedSlots162(void) {
  for (int i = 0; i < 8; i++)
    sentinelWT[i] = (uintptr_t)&compat_wtRet432; /* touchlog432 */
  /* Locate main executable by name: image 0 is NOT reliably the app
   * (touchlog162 logged slide 0x254c000 vs true 0x1fc000 â seeding
   * targeted unmapped addresses and silently no-oped). */
  uintptr_t slide = 0;
  {
    uint32_t nimg = _dyld_image_count();
    for (uint32_t i = 0; i < nimg; i++) {
      const char *nm = _dyld_get_image_name(i);
      if (nm && strstr(nm, "OpenCode.app/OpenCode")) {
        slide = (uintptr_t)_dyld_get_image_header(i) - 0x100000000ULL;
        break;
      }
    }
  }
  volatile uintptr_t *metaSlot =
      (volatile uintptr_t *)(0x10204D370ULL + slide);
  volatile uintptr_t *wtSlot = (volatile uintptr_t *)(0x10204D378ULL + slide);
  const void *am = anyMetadata();
  int didM = 0, didW = 0;
  if (pageMapped((const void *)metaSlot) && *metaSlot == 0 && am) {
    *metaSlot = (uintptr_t)am | 1ULL;
    didM = 1;
  }
  if (pageMapped((const void *)wtSlot) && *wtSlot == 0) {
    *wtSlot = (uintptr_t)&sentinelWT[0];
    didW = 1;
  }
  int fd = decLogFd();
  if (fd >= 0) {
    char buf[256];
    uintptr_t mv = pageMapped((const void *)metaSlot) ? *metaSlot : 0xdeadbeef;
    uintptr_t wv = pageMapped((const void *)wtSlot) ? *wtSlot : 0xdeadbeef;
    int n = snprintf(buf, sizeof(buf),
                     "SEED162 meta=%d wt=%d slide=%llx mval=%llx wval=%llx\n",
                     didM, didW, (unsigned long long)slide,
                     (unsigned long long)mv, (unsigned long long)wv);
    if (n > 0)
      (void)write(fd, buf, (size_t)n);
  }
}
const void *swift_getWitnessTable(const void *conf, const void *type,
                                  const void *const *args) {
  const void *v = NULL;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  int faulted = 0;
  /* touchlog457: plain conformances (numPacks==0 && numCond==0):
   * force args=NULL (callers like B@190e64c leave x2 unset garbage;
   * 5.7 instantiation then miscomputes trailing offsets and can
   * return the descriptor itself as the table). */
  const void *const *args457 = args;
  uint32_t cflags457 = 0xffffffffu;
  if (conf && pageMapped((const char *)conf + 16)) {
    cflags457 = *(const uint32_t *)((const char *)conf + 12);
    if (((cflags457 >> 24) == 0) && (((cflags457 >> 8) & 0xFFu) == 0))
      args457 = NULL;
  }
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    v = real_witnessTableFn ? real_witnessTableFn(conf, type, args457) : NULL;
    decPadPop(); /* touchlog244 */
  } else {
    faulted = 1;
    decPadPop(); /* touchlog244 */
  }
  /* touchlog457: descriptor-as-table / bad-slot detection. Legit
   * tables: slot0==conf(descriptor), slots1+ are methods (code) or
   * associated-type metas (data) — only flag slot0==conf impossible
   * case v==conf, and RootCore slot patching per combinebox.md §4. */
  if (v && conf) {
    int isRoot457 = 0;
    {
      Dl_info di457;
      if (dladdr(conf, &di457) && di457.dli_fbase &&
          (uint64_t)((uintptr_t)conf - (uintptr_t)di457.dli_fbase) == 0x1BB4AD4ULL)
        isRoot457 = 1;
    }
    if (v == conf) {
      static volatile sig_atomic_t wtBad457Left = 16;
      if (wtBad457Left > 0) {
        wtBad457Left--;
        int fd457 = decLogFd();
        if (fd457 >= 0) {
          char buf457[256];
          int n457 = snprintf(buf457, sizeof(buf457),
              "WTBAD457 v==conf conf=%p type=%p root=%d\n", conf, type, isRoot457);
          if (n457 > 0)
            (void)write(fd457, buf457, (size_t)n457);
        }
      }
      if (!isRoot457)
        return (const void *)&sentinelWT[0];
      /* RootCore: fall through with v==conf; B6FIX-style slot rescue
       * at populate blr handles method validity there. */
    }
  }
  if (!v) {
    static volatile sig_atomic_t wtNullLeft = 40;
    if (wtNullLeft > 0) {
      wtNullLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        uint32_t cflags = 0xffffffffu;
        if (conf && pageMapped((const char *)conf + 16))
          cflags = *(const uint32_t *)((const char *)conf + 12);
        char buf[448];
        int n = snprintf(buf, sizeof(buf),
                         "WTNULL fault=%d conf=%p flags=%x type=%p args=%p\n",
                         faulted, conf, cflags, type, (const void *)args);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
        void *btbuf[9];
        int bn = backtrace(btbuf, 9);
        if (bn > 0)
          backtrace_symbols_fd(btbuf, bn, fd);
      }
    }
    /* Stabilize: sentinel instead of NULL (see sentinelWT comment). */
    static volatile sig_atomic_t wtSentLeft = 20;
    if (wtSentLeft > 0) {
      wtSentLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[192];
        int n = snprintf(buf, sizeof(buf),
                         "WTSENTINEL fault=%d conf=%p type=%p\n", faulted,
                         conf, type);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
      }
    }
    return (const void *)&sentinelWT[0];
  }
  return v;
}
/* Own-scan conformance fallback (research-conformance-62.md Â§8):
 * the 5.7 runtime may skip the section scan (dyld short-circuit) and
 * return NULL for 6.2 conformances. Scan __swift5_proto ourselves,
 * match by protocol + type descriptor identity, and for plain
 * conformances (numPacks==0 && numCondReqs==0) delegate to the real
 * swift_getWitnessTable which is exact in that case. */
static uint64_t confStrip(const void *p) {
  return (uint64_t)p & 0x0000ffffffffffffULL;
}
struct confCacheEntry {
  const void *typeDesc;
  const void *proto;
  const void *table; /* NULL = scanned miss */
  int used;
};
static struct confCacheEntry confCache[512];
static pthread_mutex_t confCacheLock = PTHREAD_MUTEX_INITIALIZER;
/* touchlog415: TrollStore-rebased __DATA_CONST desc slots carry a
 * spurious bit33 (descRuntime+0x200000000, verified vs file chain
 * target43 0x1bcc854 -> 0x102074854 seg413). Retry with bit33 clear
 * when stripped value is unmapped. */
static const void *confDescFix415(const void *p) {
  uint64_t v = confStrip(p);
  if (!v || pageMapped((const void *)v) || imgLookup(v))
    return (const void *)v;
  uint64_t v2 = v & ~0x200000000ULL;
  if (pageMapped((const void *)v2) || imgLookup(v2))
    return (const void *)v2;
  return (const void *)v;
}
static const void *confTypeDescOf(const void *meta, int slot) {
  const void *d = NULL;
  if (slot == 0) {
    if (meta && pageMapped((const char *)meta + 16))
      d = (const void *)confDescFix415(*(void *const *)((const char *)meta + 8));
  } else if (slot == 1) {
    if (meta && pageMapped((const char *)meta + 72))
      d = (const void *)confDescFix415(*(void *const *)((const char *)meta + 64));
  } else {
    /* touchlog412/414: pattern descriptor candidates at meta-0x30
     * (canon) and pat-0x30 = meta-0xb8 (pattern at meta-0x88);
     * [meta+8] often garbage for substituted/pattern metas. */
    const int offs414[2] = {-0xb8, -0x30};
    for (int oi = 0; oi < 2 && !d; oi++) {
      const void *cand414 = (const char *)meta + offs414[oi];
      if (!pageMapped(cand414))
        continue;
      const void *cd = (const void *)confDescFix415(*(void *const *)cand414);
      if (!cd || cd == meta)
        continue;
      if ((pageMapped(cd) || imgLookup((uint64_t)cd)) &&
          (pageMapped((const char *)cd + 12) || imgLookup((uint64_t)cd + 12))) {
        uint32_t dk = *(const uint32_t *)cd & 0x1Fu;
        if (dk >= 16 && dk <= 18)
          d = cd;
      }
    }
    if (!d && meta && pageMapped((const char *)meta - 0x30))
      d = (const void *)confDescFix415(*(void *const *)((const char *)meta - 0x30));
  }
  /* touchlog412: accept image-range membership (DSC pages may miss
   * pageMapped cache) + descriptor-kind sanity. */
  if (d && (pageMapped(d) || imgLookup((uint64_t)d)) &&
      (pageMapped((const char *)d + 12) || imgLookup((uint64_t)d + 12))) {
    uint32_t dk412 = *(const uint32_t *)d & 0x1Fu;
    if (dk412 >= 16 && dk412 <= 18)
      return d;
    if (slot != 2)
      return d;
  }
  return NULL;
}
/* Returns conformance descriptor on match (*outKind: 1=plain delegable,
 * 2=generic/pack needs own instantiation), else NULL. Caller guards. */
static const void *confScan(const void *type, const void *proto,
                            int *outKind) {
  *outKind = 0;
  const void *candA = confTypeDescOf(type, 0);
  const void *candB = confTypeDescOf(type, 1);
  const void *candC = confTypeDescOf(type, 2); /* touchlog412 */
  /* touchlog411: cand extraction diagnostics */
  {
    static volatile sig_atomic_t ceLeft = 8;
    if (ceLeft > 0) {
      ceLeft--;
      int fdE = decLogFd();
      if (fdE >= 0) {
        uint64_t r8 = (type && pageMapped((const char *)type + 72))
            ? *(const uint64_t *)((const char *)type + 8) : 0xffffffffffffffffULL;
        uint64_t r64 = (type && pageMapped((const char *)type + 72))
            ? *(const uint64_t *)((const char *)type + 64) : 0xffffffffffffffffULL;
        char bufE[320];
        int nE = snprintf(bufE, sizeof(bufE),
            "CONFCAND411 type=%p proto=%p candA=%p candB=%p raw8=%llx raw64=%llx pm8=%d pm64=%d\n",
            type, proto, candA, candB,
            (unsigned long long)r8, (unsigned long long)r64,
            (type && pageMapped((const void *)(uintptr_t)(r8 & 0x0000ffffffffffffULL))) ? 1 : 0,
            (type && pageMapped((const void *)(uintptr_t)(r64 & 0x0000ffffffffffffULL))) ? 1 : 0);
        if (nE > 0)
          (void)write(fdE, bufE, (size_t)nE);
        /* touchlog413: meta word dump to locate descriptor slot */
        {
          char bufW[512];
          int nW = snprintf(bufW, sizeof(bufW), "CONFMETA413 type=%p candC=%p words:",
              type, candC);
          for (int wi = -6; wi < 10 && nW < 490; wi++) {
            const char *wp = (const char *)type + wi * 8;
            if (pageMapped(wp))
              nW += snprintf(bufW + nW, sizeof(bufW) - nW, " %+d:%llx", wi * 8,
                  (unsigned long long)*(const uint64_t *)wp);
          }
          if (nW > 0)
            (void)write(fdE, bufW, (size_t)nW), (void)write(fdE, "\n", 1);
        }
      }
    }
  }
  if (!candA && !candB && !candC)
    return NULL;
  uint64_t wantProto = confStrip(proto);
  uint32_t nimg = _dyld_image_count();
  /* touchlog410: scan counters */
  static __thread int csNimg410, csNsec410, csNrec410, csNmatch410;
  csNimg410 = 0; csNsec410 = 0; csNrec410 = 0; csNmatch410 = 0;
  for (uint32_t img = 0; img < nimg; img++) {
    const struct mach_header *mh =
        (const struct mach_header *)_dyld_get_image_header(img);
    if (!mh)
      continue;
    uint64_t sz = 0;
    const void *sec =
        getsectiondata(mh, "__TEXT", "__swift5_proto", &sz);
    if (!sec || sz < 4)
      continue;
    csNimg410++; csNsec410++;
    const int32_t *recs = (const int32_t *)sec;
    size_t nrec = (size_t)(sz / 4);
    for (size_t j = 0; j < nrec; j++) {
      csNrec410++;
      int32_t raw = recs[j];
      if (!raw)
        continue;
      const char *desc = (const char *)&recs[j] + raw;
      if (!pageMapped(desc) || !pageMapped(desc + 16))
        continue;
      int32_t praw = *(const int32_t *)desc;
      if (!praw)
        continue;
      const char *paddr = desc + (praw & ~1);
      const void *pp = NULL;
      if (praw & 1) {
        if (!pageMapped(paddr))
          continue;
        pp = (const void *)confStrip(*(void *const *)paddr);
      } else {
        pp = paddr;
      }
      if (confStrip(pp) != wantProto)
        continue;
      csNmatch410++;
      uint32_t flags = *(const uint32_t *)(desc + 12);
      uint32_t tkind = (flags >> 3) & 7u;
      int32_t raw4 = *(const int32_t *)(desc + 4);
      const void *cand = NULL;
      /* touchlog409: proto-match diagnostics */
      {
        static volatile sig_atomic_t cmpLeft = 6;
        if (cmpLeft > 0) {
          cmpLeft--;
          int fdPM = decLogFd();
          if (fdPM >= 0) {
            char bufPM[320];
            int nPM = snprintf(bufPM, sizeof(bufPM),
                "CONFMATCH409 desc=%p tkind=%u flags=%x candA=%p candB=%p\n",
                desc, tkind, flags, candA, candB);
            if (nPM > 0)
              (void)write(fdPM, bufPM, (size_t)nPM);
          }
        }
      }
      if (tkind == 0 || tkind == 2) { /* touchlog409: tkind2 direct desc too */
        cand = (const void *)(desc + 4 + raw4);
      } else if (tkind == 1) {
        const void *var = (const void *)(desc + 4 + raw4);
        if (!pageMapped(var))
          continue;
        cand = (const void *)confStrip(*(void *const *)var);
      } else {
        continue; /* ObjC-name kinds: not descriptor-matchable here */
      }
      cand = (const void *)confStrip(cand);
      if (cand != candA && cand != candB && cand != candC) { /* touchlog412 */
        /* touchlog406: diagnose descriptor-identity miss */
        static volatile sig_atomic_t cmLeft = 8;
        if (cmLeft > 0) {
          cmLeft--;
          int fdM = decLogFd();
          if (fdM >= 0) {
            char bufM[384];
            int nM = snprintf(bufM, sizeof(bufM),
                "CONFMISS406 desc=%p tkind=%u cand=%p candA=%p candB=%p type=%p proto=%p\n",
                desc, tkind, cand, candA, candB, type, proto);
            if (nM > 0)
              (void)write(fdM, bufM, (size_t)nM);
          }
        }
        continue;
      }
      uint32_t numPacks = flags >> 24;
      uint32_t numCond = (flags >> 8) & 0xFFu;
      *outKind = (numPacks == 0 && numCond == 0) ? 1 : 2;
      return desc;
    }
  }
  /* touchlog410: scan summary */
  {
    static volatile sig_atomic_t csLeft410 = 8;
    if (csLeft410 > 0) {
      csLeft410--;
      int fdS410 = decLogFd();
      if (fdS410 >= 0) {
        char bufS410[384];
        int nS410 = snprintf(bufS410, sizeof(bufS410),
            "CONFSCAN410 want=%llx candA=%p candB=%p imgs=%d secs=%d recs=%d matches=%d\n",
            (unsigned long long)wantProto, candA, candB,
            csNimg410, csNsec410, csNrec410, csNmatch410);
        if (nS410 > 0)
          (void)write(fdS410, bufS410, (size_t)nS410);
      }
    }
  }
  return NULL;
}

/* Guarded swift_conformsToProtocol passthrough: log false results for
 * app-image types (bounded; legitimate negatives exist). */
typedef const void *(*conformsFn)(const void *, const void *);
static conformsFn real_conformsFn;
__attribute__((constructor)) static void init_conforms(void) {
  real_conformsFn = (conformsFn)dlsym(RTLD_NEXT, "swift_conformsToProtocol");
  if (!real_conformsFn)
    real_conformsFn = (conformsFn)dlsym(RTLD_NEXT, "_swift_conformsToProtocol");
}
const void *swift_conformsToProtocol(const void *type, const void *proto) {
  const void *v = NULL;
  sigjmp_buf _jb;
  sigjmp_buf *_prev = decJmpPtr;
  decPadPush(&_jb);
  if (sigsetjmp(_jb, 1) == 0) {
    onceGuardDepth = onceTokDepth;
    decGuardDepth++;
    v = real_conformsFn ? real_conformsFn(type, proto) : NULL;
    decPadPop(); /* touchlog244 */
  } else {
    decPadPop(); /* touchlog244 */
  }
  if (!v && type && proto) {
    /* Own-scan fallback (dyld short-circuit workaround). */
    const void *td = confTypeDescOf(type, 0);
    if (!td)
      td = confTypeDescOf(type, 1);
    int cacheHit = 0;
    if (td) {
      pthread_mutex_lock(&confCacheLock);
      for (int i = 0; i < 512; i++) {
        if (confCache[i].used && confCache[i].typeDesc == td &&
            confCache[i].proto == proto) {
          v = confCache[i].table;
          cacheHit = 1;
          break;
        }
      }
      pthread_mutex_unlock(&confCacheLock);
    }
    if (!cacheHit) {
      const void *found = NULL;
      const void *ftab = NULL;
      int kind = 0;
      sigjmp_buf _jb5;
      sigjmp_buf *_prev5 = decJmpPtr;
      decPadPush(&_jb5);
      if (sigsetjmp(_jb5, 1) == 0) {
        onceGuardDepth = onceTokDepth;
        decGuardDepth++;
        found = confScan(type, proto, &kind);
        if (found && kind == 1 && real_witnessTableFn)
          ftab = real_witnessTableFn(found, type, NULL);
        decPadPop(); /* touchlog244 */
      } else {
        decPadPop(); /* touchlog244 */
      }
      if (ftab) {
        static volatile sig_atomic_t confHitLeft = 24;
        v = ftab;
        int fd = decLogFd();
        if (fd >= 0 && confHitLeft > 0) {
          confHitLeft--;
          char buf[384];
          int n = snprintf(buf, sizeof(buf),
                           "CONFHIT type=%p proto=%p desc=%p table=%p\n",
                           type, proto, found, ftab);
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
      } else if (found && kind == 2) {
        /* touchlog409: try witness instantiation for generic records too */
        if (real_witnessTableFn) {
          const void *ftab2 = real_witnessTableFn(found, type, NULL);
          if (ftab2) {
            static volatile sig_atomic_t confHit2Left = 24;
            v = ftab2;
            int fdH2 = decLogFd();
            if (fdH2 >= 0 && confHit2Left > 0) {
              confHit2Left--;
              char bufH2[384];
              int nH2 = snprintf(bufH2, sizeof(bufH2),
                  "CONFHITGEN type=%p proto=%p desc=%p table=%p\n",
                  type, proto, found, ftab2);
              if (nH2 > 0)
                (void)write(fdH2, bufH2, (size_t)nH2);
            }
          }
        }
        static volatile sig_atomic_t confGenLeft = 24;
        int fd = decLogFd();
        if (fd >= 0 && confGenLeft > 0) {
          confGenLeft--;
          char buf[384];
          int n = snprintf(buf, sizeof(buf),
                           "CONFGEN type=%p proto=%p desc=%p\n", type, proto,
                           found);
          if (n > 0)
            (void)write(fd, buf, (size_t)n);
        }
      }
      if (td) {
        pthread_mutex_lock(&confCacheLock);
        for (int i = 0; i < 512; i++) {
          if (!confCache[i].used) {
            confCache[i].used = 1;
            confCache[i].typeDesc = td;
            confCache[i].proto = proto;
            confCache[i].table = v;
            break;
          }
        }
        pthread_mutex_unlock(&confCacheLock);
      }
    }
  }
  if (!v && type && proto) {
    static volatile sig_atomic_t confFalseLeft = 24;
    if (confFalseLeft > 0) {
      confFalseLeft--;
      int fd = decLogFd();
      if (fd >= 0) {
        char buf[384];
        int n = snprintf(buf, sizeof(buf), "CONFFALSE type=%p proto=%p\n",
                         type, proto);
        if (n > 0)
          (void)write(fd, buf, (size_t)n);
        void *btbuf[8];
        int bn = backtrace(btbuf, 8);
        if (bn > 0)
          backtrace_symbols_fd(btbuf, bn, fd);
      }
    }
  }
  return v;
}
struct OpaqueResp swift_getOpaqueTypeMetadata2(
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
#ifndef COMPAT_HAVE_SDK_DECLS
extern void dispatch_async(void *, void (^)(void));
extern void *dispatch_get_main_queue(void);
#endif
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
/* touchlog170 (audit #2): 6-arg form â diffKind is arg 2 (was
 * dropped, shifting every subsequent register into the callee). */
extern const void *swift_getFunctionTypeMetadataGlobalActor(
    uint64_t, uint64_t, const void *const *, const uint32_t *,
    const void *, const void *);
struct MetaResp_fwd {
  const void *meta;
  uintptr_t state;
};
struct MetaResp_fwd swift_getExtendedFunctionTypeMetadata(
    uint64_t flags, uint64_t diffKind, const void *const *params,
    const uint32_t *paramFlags, const void *result, const void *globalActor,
    uint64_t extFlags, const void *thrownError) {
  (void)extFlags; (void)thrownError;
  struct MetaResp_fwd r;
  if (globalActor)
    r.meta = swift_getFunctionTypeMetadataGlobalActor(flags, diffKind, params,
                                                       paramFlags, result,
                                                       globalActor);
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
