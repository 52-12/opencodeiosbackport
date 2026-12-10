#import <UIKit/UIKit.h>
#import <dispatch/dispatch.h>
#import <CoreFoundation/CoreFoundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <mach-o/dyld.h> /* touchlog529: S-meta dump */
extern int mincore(const void *, size_t, unsigned char *);
static int sd529_mapped(const void *p) {
  if (!p || ((uintptr_t)p & 7)) return 0;
  unsigned char v = 0;
  return mincore(p, 4096, &v) == 0 && v;
}

// ---- raw touch logging (diagnostic): swizzle UIApplication.sendEvent: and
// UIWindow.hitTest:withEvent: to record delivery + hit results to
// tmp/touches.log (persistent, timing-proof unlike frida/syslog probes).
static FILE *touchLogFile(void) {
  static FILE *f;
  static int tried;
  if (!f && !tried) {
    tried = 1;
    char p[512];
    const char *td = getenv("TMPDIR");
    if (td) {
      snprintf(p, sizeof(p), "%s/touches.log", td);
      f = fopen(p, "a");
    }
    if (!f) {
      NSString *dir = NSTemporaryDirectory();
      if (dir) {
        snprintf(p, sizeof(p), "%s/touches.log", [dir UTF8String]);
        f = fopen(p, "a");
      }
    }
  }
  return f;
}
static IMP origSendEvent;
static IMP origHitTest;
static void sw_sendEvent(id self, SEL _cmd, UIEvent *event) {
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "sendEvent type=%lu touches=", (unsigned long)[event type]);
    for (UITouch *t in [event allTouches]) {
      CGPoint (*locFn)(id, SEL) =
          (CGPoint (*)(id, SEL))[t methodForSelector:@selector(locationInWindow)];
      CGPoint pt = locFn(t, @selector(locationInWindow));
      fprintf(f, " [ph=%lu @%.0f,%.0f view=%s]", (unsigned long)[t phase],
              pt.x, pt.y,
              [t view] ? object_getClassName([t view]) : "(nil)");
    }
    fputc('\n', f);
    fflush(f);
  }
  ((void (*)(id, SEL, UIEvent *))origSendEvent)(self, _cmd, event);
}
static id sw_hitTest(id self, SEL _cmd, CGPoint point, UIEvent *event) {
  id res = ((id (*)(id, SEL, CGPoint, UIEvent *))origHitTest)(self, _cmd,
                                                               point, event);
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "hitTest @%.0f,%.0f -> %s\n", point.x, point.y,
            res ? object_getClassName(res) : "(nil)");
    fflush(f);
  }
  return res;
}
// ---- hook ladder (research: raw-touch-logging.md): find where touches die
// between HID arrival and sendEvent:. _enqueueHIDEvent: (UIApplication
// private) → +[UIWindow _windowWithContextId:] (nil ⇒ event dropped).
static IMP origEnqueueHID;
static void sw_enqueueHID(id self, SEL _cmd, void *event) {
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "enqueueHID event=%p\n", event);
    fflush(f);
  }
  ((void (*)(id, SEL, void *))origEnqueueHID)(self, _cmd, event);
}
static IMP origWindowWithContextId;
/* touchlog544: recursive hierarchy dump (class + subcount + hidden) */
static void hvDump544(FILE *f, UIView *v, int depth, int *left) {
  if (!v || depth > 6 || *left <= 0) return;
  (*left)--;
  fprintf(f, " HVTREE d=%d %s subs=%lu hidden=%d\n", depth,
          object_getClassName(v), (unsigned long)[v.subviews count],
          [v isHidden]);
  fflush(f);
  for (UIView *sv in v.subviews) hvDump544(f, sv, depth + 1, left);
}
static id sw_windowWithContextId(id self, SEL _cmd, uint32_t ctxId) {
  id res = ((id (*)(id, SEL, uint32_t))origWindowWithContextId)(self, _cmd,
                                                               ctxId);
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "windowWithContextId ctx=%u -> %s\n", ctxId,
            res ? object_getClassName(res) : "(nil)");
    static int dumped;
    if (!dumped) {
      dumped = 1;
      NSArray *wins = [[UIApplication sharedApplication] windows];
      fprintf(f, "windowsNow: %lu\n", (unsigned long)[wins count]);
      for (UIWindow *w in wins) {
        uint32_t c = 0;
        SEL csel = NSSelectorFromString(@"_contextId");
        if ([w respondsToSelector:csel]) {
          typedef uint32_t (*ctxFn)(id, SEL);
          c = ((ctxFn)[w methodForSelector:csel])(w, csel);
        }
        fprintf(f, " win %s ctx=%u key=%d hidden=%d %.0fx%.0f\n",
                object_getClassName(w), c, [w isKeyWindow], [w isHidden],
                w.frame.size.width, w.frame.size.height);
        int hvLeft544 = 40;
        hvDump544(f, w, 0, &hvLeft544);
      }
      /* touchlog529: dump AppFeature singleton meta/VWT/FOV (slayout) */
      {
        uintptr_t hdr = 0;
        for (uint32_t ii = 0; ii < _dyld_image_count() && !hdr; ii++) {
          const char *nm = _dyld_get_image_name(ii);
          if (nm && strstr(nm, "OpenCode.app/OpenCode") &&
              !strstr(nm, ".dylib"))
            hdr = (uintptr_t)_dyld_get_image_header(ii);
        }
        if (hdr) {
          const char *sm = (const char *)hdr + 0x1ee9f20;
          if (sd529_mapped(sm)) {
            uint64_t kindW = *(const uint64_t *)sm;
            uint64_t vwtRaw = *(const uint64_t *)(sm - 8);
            uint64_t vwt = vwtRaw & 0x0000ffffffffffffULL;
            if (vwt > 0x7fffffffffULL) vwt &= 0x7fffffffffULL;
            fprintf(f, " Sdump hdr=%llx kind=%llx vwtRaw=%llx vwt=%llx\n",
                    (unsigned long long)hdr, (unsigned long long)kindW,
                    (unsigned long long)vwtRaw, (unsigned long long)vwt);
            if (sd529_mapped((const void *)(vwt + 0x40)) &&
                sd529_mapped((const void *)(vwt + 0x58))) {
              fprintf(f, " Svwt size=%llu stride=%llu flags=%x\n",
                      (unsigned long long)*(const uint64_t *)(vwt + 0x40),
                      (unsigned long long)*(const uint64_t *)(vwt + 0x48),
                      *(const uint32_t *)(vwt + 0x50));
            }
            const char *fov = (const char *)hdr + 0x1ee9f30;
            if (sd529_mapped(fov)) {
              fprintf(f, " Sfov %llx %llx %llx %llx %llx %llx\n",
                      (unsigned long long)*(const uint64_t *)(fov),
                      (unsigned long long)*(const uint64_t *)(fov + 8),
                      (unsigned long long)*(const uint64_t *)(fov + 16),
                      (unsigned long long)*(const uint64_t *)(fov + 24),
                      (unsigned long long)*(const uint64_t *)(fov + 32),
                      (unsigned long long)*(const uint64_t *)(fov + 40));
            }
          }
        }
      }
    }
    fflush(f);
  }
  return res;
}
static void swizzleSel(Class cls, SEL sel, IMP impl, IMP *orig, const char *label) {
  Method m = class_getInstanceMethod(cls, sel);
  if (m) {
    *orig = method_getImplementation(m);
    method_setImplementation(m, impl);
    FILE *f = touchLogFile();
    if (f) {
      fprintf(f, "swizzled %s orig=%p\n", label, *orig);
      fflush(f);
    }
  } else {
    FILE *f = touchLogFile();
    if (f) {
      fprintf(f, "NOSUCH %s\n", label);
      fflush(f);
    }
  }
}

// ---- L0: process-global HID tap (research raw-touch-logging.md §3.2) ----
static void bkshidCb(void *event, void *ctx) {
  (void)ctx;
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "BKSHID event=%p\n", event);
    fflush(f);
  }
}
typedef void (*bkshidCbFn)(void *, void *);
static void registerBKSHID(void) {
  void *h = dlopen("/System/Library/PrivateFrameworks/BackBoardServices.framework/BackBoardServices",
                   RTLD_NOW);
  FILE *f = touchLogFile();
  if (!h) {
    if (f) { fprintf(f, "BKSHID dlopen failed\n"); fflush(f); }
    return;
  }
  void *sym = dlsym(h, "BKSHIDEventRegisterEventCallback");
  if (!sym) {
    if (f) { fprintf(f, "BKSHID dlsym failed\n"); fflush(f); }
    return;
  }
  ((void (*)(bkshidCbFn, void *))sym)(bkshidCb, NULL);
  if (f) { fprintf(f, "BKSHID registered\n"); fflush(f); }
}

// ---- L2/L4 swizzles ----
static IMP origReceiveHID, origIngestHID, origSetHIDEvent;
static void sw_receiveHID(id self, SEL _cmd, void *event) {
  FILE *f = touchLogFile();
  if (f) { fprintf(f, "fetcherReceive event=%p\n", event); fflush(f); }
  ((void (*)(id, SEL, void *))origReceiveHID)(self, _cmd, event);
}
static void sw_ingestHID(id self, SEL _cmd, void *event) {
  FILE *f = touchLogFile();
  if (f) { fprintf(f, "fetcherIngest event=%p\n", event); fflush(f); }
  ((void (*)(id, SEL, void *))origIngestHID)(self, _cmd, event);
}
static void sw_setHIDEvent(id self, SEL _cmd, void *event) {
  FILE *f = touchLogFile();
  if (f) { fprintf(f, "setHIDEvent self=%p event=%p\n", self, event); fflush(f); }
  ((void (*)(id, SEL, void *))origSetHIDEvent)(self, _cmd, event);
}

// ---- L0b: IOHIDEventSystemClient hardware tap (ioscpy-style) ----
typedef void *IOHIDEventRefX;
static void iohidCb(void *target, void *refcon, void *queue, void *event) {
  (void)target; (void)refcon; (void)queue;
  FILE *f = touchLogFile();
  if (f) {
    uint32_t type = 0;
    uint64_t sender = 0;
    void *h = dlopen("/usr/lib/libIOKit.dylib", RTLD_NOW);
    if (!h) h = dlopen("/System/Library/PrivateFrameworks/IOHIDFamily.framework/IOHIDFamily", RTLD_NOW);
    if (h) {
      uint32_t (*getType)(void *) = (uint32_t (*)(void *))dlsym(h, "IOHIDEventGetType");
      uint64_t (*getSender)(void *) = (uint64_t (*)(void *))dlsym(h, "IOHIDEventGetSenderID");
      if (getType) type = getType(event);
      if (getSender) sender = getSender(event);
    }
    fprintf(f, "IOHIDTAP type=%u sender=0x%llx event=%p\n", type,
            (unsigned long long)sender, event);
    fflush(f);
  }
}
static void *dlopenFirst(const char *const *paths, int n, const char *label) {
  for (int i = 0; i < n; i++) {
    void *h = dlopen(paths[i], RTLD_LAZY);
    if (h) return h;
  }
  FILE *f = touchLogFile();
  if (f) {
    const char *e = dlerror();
    fprintf(f, "dlopenFirst %s failed: %s\n", label, e ? e : "(null)");
    fflush(f);
  }
  return NULL;
}
static void registerIOHIDTap(void) {
  void *h = RTLD_DEFAULT;
  if (!dlsym(h, "IOHIDEventSystemClientCreate")) {
    static const char *const paths[] = {
        "/usr/lib/libIOKit.dylib",
        "/System/Library/PrivateFrameworks/IOHIDFamily.framework/IOHIDFamily",
        "/System/Library/PrivateFrameworks/IOHIDFamily.framework/Versions/A/IOHIDFamily",
    };
    h = dlopenFirst(paths, 3, "IOHID");
    if (!h) h = RTLD_DEFAULT;
  }
  FILE *f = touchLogFile();
  if (!h) {
    if (f) { fprintf(f, "IOHID dlopen failed\n"); fflush(f); }
    return;
  }
  void *(*createFn)(void *) = (void *(*)(void *))dlsym(h, "IOHIDEventSystemClientCreate");
  void (*regFn)(void *, void *, void *, void *) =
      (void (*)(void *, void *, void *, void *))dlsym(h, "IOHIDEventSystemClientRegisterEventCallback");
  void (*schedFn)(void *, void *, void *) =
      (void (*)(void *, void *, void *))dlsym(h, "IOHIDEventSystemClientScheduleWithRunLoop");
  if (!createFn || !regFn) {
    if (f) { fprintf(f, "IOHID dlsym failed create=%p reg=%p\n", createFn, regFn); fflush(f); }
    return;
  }
  void *client = createFn(NULL);
  if (!client) {
    if (f) { fprintf(f, "IOHID client create failed\n"); fflush(f); }
    return;
  }
  regFn(client, (void *)iohidCb, NULL, NULL);
  if (schedFn) {
    // Schedule on main runloop (called from constructor off-main is wrong;
    // dispatch to main queue)
    dispatch_async(dispatch_get_main_queue(), ^{
      extern CFRunLoopRef CFRunLoopGetMain(void);
      extern const CFStringRef kCFRunLoopDefaultMode;
      schedFn(client, CFRunLoopGetMain(), (void *)kCFRunLoopDefaultMode);
    });
  }
  if (f) { fprintf(f, "IOHID tap registered client=%p\n", client); fflush(f); }
}

// ---- injection self-test (SimRun-style): proves downstream fetcher→
// hitTest→gesture pipeline works even if backboardd routing (H1) is dead.
typedef void *HIDEventRef;
static HIDEventRef (*pCreateDigitizer)(void *, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, double, double, double, double, double, int, int, uint32_t);
static HIDEventRef (*pCreateFinger)(void *, uint64_t, uint32_t, uint32_t, uint32_t, double, double, double, double, double, int, int, uint32_t);
static void (*pAppendEvent)(HIDEventRef, HIDEventRef, uint32_t);
static void (*pSetIntVal)(HIDEventRef, uint32_t, long);
static void (*pSetFloatVal)(HIDEventRef, uint32_t, double);
static void (*pSetSender)(HIDEventRef, uint64_t);
static void (*pSetDigitizerInfo)(HIDEventRef, uint32_t, int, int, void *, double, double);
static void resolveHIDSymbols(void) {
  static int done;
  if (done) return;
  done = 1;
  void *h = RTLD_DEFAULT;
  if (!dlsym(h, "IOHIDEventCreateDigitizerEvent")) {
    static const char *const hpaths[] = {
        "/usr/lib/libIOKit.dylib",
        "/System/Library/PrivateFrameworks/IOHIDFamily.framework/IOHIDFamily",
        "/System/Library/PrivateFrameworks/IOHIDFamily.framework/Versions/A/IOHIDFamily",
    };
    h = dlopenFirst(hpaths, 3, "IOHIDsym");
    if (!h) h = RTLD_DEFAULT;
  }
  void *b = dlopen("/System/Library/PrivateFrameworks/BackBoardServices.framework/BackBoardServices", RTLD_LAZY);
  if (h) {
    pCreateDigitizer = (void *)dlsym(h, "IOHIDEventCreateDigitizerEvent");
    pCreateFinger = (void *)dlsym(h, "IOHIDEventCreateDigitizerFingerEvent");
    pAppendEvent = (void *)dlsym(h, "IOHIDEventAppendEvent");
    pSetIntVal = (void *)dlsym(h, "IOHIDEventSetIntegerValue");
    pSetFloatVal = (void *)dlsym(h, "IOHIDEventSetFloatValue");
    pSetSender = (void *)dlsym(h, "IOHIDEventSetSenderID");
  }
  if (b) pSetDigitizerInfo = (void *)dlsym(b, "BKSHIDEventSetDigitizerInfo");
}
static uint32_t windowContextId(UIWindow *w) {
  SEL s = NSSelectorFromString(@"_contextId");
  if (![w respondsToSelector:s]) return 0;
  typedef uint32_t (*ctxFn)(id, SEL);
  return ((ctxFn)[w methodForSelector:s])(w, s);
}
static void injectTouch(UIWindow *win, float x, float y, int phase) {
  // phase: 1 began, 4 ended (SRHID_TOUCH_* values from SimRun)
  resolveHIDSymbols();
  FILE *f = touchLogFile();
  if (!pCreateDigitizer || !pCreateDigitizer || !pSetDigitizerInfo) {
    if (f) { fprintf(f, "inject: symbols missing dig=%p fing=%p info=%p\n", pCreateDigitizer, pCreateFinger, pSetDigitizerInfo); fflush(f); }
    return;
  }
  uint32_t ctx = windowContextId(win);
  uint64_t ts = 0;
  extern uint64_t mach_absolute_time(void);
  ts = mach_absolute_time();
  int ending = (phase == 4);
  uint32_t mask = 0x23; // Range|Touch|Identity
  int touching = ending ? 0 : 1;
  HIDEventRef hand = pCreateDigitizer(NULL, ts, 3, 0, 0, mask, 0, x, y, 0, 0, 0, touching, touching, 0);
  if (!hand) return;
  if (pSetIntVal) pSetIntVal(hand, (11 << 16) | 25, 1);
  HIDEventRef child = pCreateFinger(NULL, ts, 1, 0xA11CE, mask, x, y, 0, touching ? 1 : 0, 0, touching, touching, 0);
  if (child) {
    if (pSetFloatVal) {
      pSetFloatVal(child, (11 << 16) | 20, 5.0);
      pSetFloatVal(child, (11 << 16) | 21, 5.0);
    }
    pAppendEvent(hand, child, 0);
    CFRelease(child);
  }
  if (pSetSender) pSetSender(hand, 0x000000010000AB1DULL);
  pSetDigitizerInfo(hand, ctx, 0, 0, NULL, 0, 0);
  if (f) { fprintf(f, "inject phase=%d ctx=%u x=%.0f y=%.0f hand=%p\n", phase, ctx, x, y, hand); fflush(f); }
  UIApplication *app = [UIApplication sharedApplication];
  SEL enq = NSSelectorFromString(@"_enqueueHIDEvent:");
  typedef void (*enqFn)(id, SEL, void *);
  ((enqFn)[app methodForSelector:enq])(app, enq, hand);
  CFRelease(hand);
}
static void doInjectTest(void) {
  UIWindow *win = [UIApplication sharedApplication].keyWindow;
  if (!win) win = [[UIApplication sharedApplication] windows].firstObject;
  FILE *f = touchLogFile();
  if (f) { fprintf(f, "injectTest win=%s ctx=%u\n", win ? object_getClassName(win) : "(nil)", win ? windowContextId(win) : 0); fflush(f); }
  if (!win) return;
  injectTouch(win, 279, 606, 1);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.12 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
    injectTouch(win, 279, 606, 4);
  });
}
static void timerCb(CFRunLoopTimerRef t, void *info) {
  (void)t; (void)info;
  FILE *f = touchLogFile();
  if (f) { fprintf(f, "runtimer fired\n"); fflush(f); }
  doInjectTest();
}
static void scheduleInjectionTest(void) {
  FILE *f0 = touchLogFile();
  if (f0) { fprintf(f0, "inject scheduled\n"); fflush(f0); }
  // Background-thread heartbeat (proves threads run regardless of main queue)
  NSThread *th = [[NSThread alloc] initWithBlock:^{
    for (int i = 1; i <= 8; i++) {
      [NSThread sleepForTimeInterval:2.0];
      FILE *f = touchLogFile();
      if (f) { fprintf(f, "bgbeat %d\n", i); fflush(f); }
    }
  }];
  th.name = @"touchlog-bg";
  [th start];
  // CFRunLoopTimer on main runloop (fires during runloop processing)
  CFRunLoopTimerContext tctx = {0, NULL, NULL, NULL, NULL};
  CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 4.0,
                                                 0, 0, 0, timerCb, &tctx);
  if (timer) {
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    if (f0) { fprintf(f0, "runtimer scheduled\n"); fflush(f0); }
  }
  const double beats[] = {1.0, 2.0, 4.0, 8.0, 15.0};
  for (int i = 0; i < 5; i++) {
    double delay = beats[i];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
      FILE *f = touchLogFile();
      if (f) { fprintf(f, "heartbeat at %.0fs\n", delay); fflush(f); }
    });
  }
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(4.0 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
    UIWindow *win = [UIApplication sharedApplication].keyWindow;
    if (!win) win = [[UIApplication sharedApplication] windows].firstObject;
    FILE *f = touchLogFile();
    if (f) { fprintf(f, "injectTest win=%s ctx=%u\n", win ? object_getClassName(win) : "(nil)", win ? windowContextId(win) : 0); fflush(f); }
    if (!win) return;
    injectTouch(win, 279, 606, 1);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.12 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
      injectTouch(win, 279, 606, 4);
    });
  });
}

__attribute__((constructor)) static void installTouchLog(void) {
  registerIOHIDTap();
  scheduleInjectionTest();
  registerBKSHID();
  Class fetcherCls = objc_getClass("UIEventFetcher");
  if (!fetcherCls) fetcherCls = objc_getClass("_UIEventFetcher");
  if (fetcherCls) {
    swizzleSel(fetcherCls, NSSelectorFromString(@"_receiveHIDEvent:"),
               (IMP)sw_receiveHID, &origReceiveHID, "fetcherReceive");
    swizzleSel(fetcherCls, NSSelectorFromString(@"ingestHIDEvent:"),
               (IMP)sw_ingestHID, &origIngestHID, "fetcherIngest");
  } else {
    FILE *f = touchLogFile();
    if (f) { fprintf(f, "NOSUCH UIEventFetcher class\n"); fflush(f); }
  }
  Class touchesCls = objc_getClass("UITouchesEvent");
  if (touchesCls) {
    swizzleSel(touchesCls, NSSelectorFromString(@"_setHIDEvent:"),
               (IMP)sw_setHIDEvent, &origSetHIDEvent, "setHIDEvent");
  } else {
    FILE *f = touchLogFile();
    if (f) { fprintf(f, "NOSUCH UITouchesEvent class\n"); fflush(f); }
  }
  swizzleSel([UIApplication class], NSSelectorFromString(@"_enqueueHIDEvent:"),
             (IMP)sw_enqueueHID, &origEnqueueHID, "enqueueHID");
  Class winCls = [UIWindow class];
  swizzleSel(object_getClass(winCls),
             NSSelectorFromString(@"_windowWithContextId:"),
             (IMP)sw_windowWithContextId, &origWindowWithContextId,
             "windowWithContextId");
  Method m1 = class_getInstanceMethod([UIApplication class],
                                      @selector(sendEvent:));
  if (m1) {
    origSendEvent = method_getImplementation(m1);
    method_setImplementation(m1, (IMP)sw_sendEvent);
  }
  Method m2 = class_getInstanceMethod([UIWindow class],
                                      @selector(hitTest:withEvent:));
  if (m2) {
    origHitTest = method_getImplementation(m2);
    method_setImplementation(m2, (IMP)sw_hitTest);
  }
  FILE *f = touchLogFile();
  if (f) {
    fprintf(f, "touchlog installed send=%p hit=%p\n", origSendEvent,
            origHitTest);
    fflush(f);
  }
  // Dump current windows + contextIds (constructor runs before scene
  // connects, so this may be empty; also log lazily on first enqueue via
  // the swizzle above comparing ctxId arg to live windows is overkill).
  if (f) {
    NSArray *wins = [[UIApplication sharedApplication] windows];
    fprintf(f, "windows at install: %lu\n", (unsigned long)[wins count]);
    for (UIWindow *w in wins) {
      uint32_t ctx = 0;
      if ([w respondsToSelector:NSSelectorFromString(@"_contextId")]) {
        typedef uint32_t (*ctxFn)(id, SEL);
        ctx = ((ctxFn)[w methodForSelector:NSSelectorFromString(@"_contextId")])(w, NSSelectorFromString(@"_contextId"));
      }
      fprintf(f, " win %s ctx=%u key=%d hidden=%d frame=%.0fx%.0f\n",
              object_getClassName(w), ctx, [w isKeyWindow], [w isHidden],
              w.frame.size.width, w.frame.size.height);
    }
    fflush(f);
  }
}

// iOS 17 UIView method messaged by Theme code after applying trait
// overrides; missing on 16.1 (unrecognized selector abort). No-op:
// trait overrides are inert in our shim anyway.
@interface UIView (IOS16CompatTraits)
- (void)updateTraitsIfNeeded;
@end

@implementation UIView (IOS16CompatTraits)
- (void)updateTraitsIfNeeded {}
@end

// Empty stub classes for iOS 18/26 UIKit classes that do not exist on
// iOS 16.1. The app force-weak-imports _OBJC_CLASS_$_<name>, so these
// exports keep it from binding null.
//
// UITab, UITextLoupeSession, UITextSelectionDisplayInteraction and
// UIViewControllerTransition are already declared by the iOS 18.5 SDK
// headers used on the macOS runner; attempting to redeclare them there is
// a hard error (duplicate interface). Only stub them when building
// against a pre-18 SDK (the on-device iPhoneOS.sdk). Runner builds
// against 18.5+ therefore omit those four exports (weak imports bind
// null, which the app already tolerates at load time).

@interface UIGlassEffect : UIVisualEffect @end
@implementation UIGlassEffect @end

@interface UIScrollEdgeEffectStyle : NSObject @end
@implementation UIScrollEdgeEffectStyle @end

@interface UIScrollEdgeElementContainerInteraction : NSObject @end
@implementation UIScrollEdgeElementContainerInteraction @end

#if __IPHONE_OS_VERSION_MAX_ALLOWED < 180000
@interface UITab : NSObject @end
@implementation UITab @end

@interface UITextLoupeSession : NSObject @end
@implementation UITextLoupeSession @end

@interface UITextSelectionDisplayInteraction : NSObject @end
@implementation UITextSelectionDisplayInteraction @end

@interface UIViewControllerTransition : NSObject @end
@implementation UIViewControllerTransition @end
#endif
