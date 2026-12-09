# typerec18-era vs HEAD compat.c — behavior-changing policy diff

Commits compared
- THEN: `5b24aa2` "Launch fault-chain work: handler same-image skip, interposer
  memoize, box UAF leak guard" (compat.c = 1374 lines). Its parent `c35d25f`
  "Touch ladder logging, typeref direct decoder, guarded runtime interposers"
  (1108 lines) is the other candidate named in the task; both contain
  `resolve_record_direct` + `decSigHandler`. `5b24aa2` is used as primary
  (tip of the typerec18 era, immediately before the hooks/KP-trampoline commit
  `f9abba5`); c35-vs-5b deltas are flagged where they matter (§1, §5).
- NOW: HEAD `b22dc15` (compat.c = 3878 lines), plus `compat/thunks.S` /
  `compat/hooks.cpp` where the KP trampoline / hook behavior actually lives.
- Scratch extracts: `work/diff/compat-{5b24aa2,c35d25f,HEAD}.c`.

Chronology caveat (load-bearing): the window was already lost before the
committed history resumes. `73ca5ce` notes touchlog47/48 (~233 lines) was the
best-known modern behavior and "Typerec18 remains only rendering build", and
`f9abba5` (the first committed change after `5b24aa2`) already reports
winctx=0 at ~280 lines with "#1 pattern-first restored". So the toggle(s) that
actually killed the render most likely sit in the *uncommitted* touchlog21–47
working-tree iterations between `5b24aa2` and `f9abba5`, not in any single
committed THEN→HEAD delta. The ranking in §6 is therefore a mechanistic
ranking over the committed diff, discounted where the repo's own A/B commit
messages measured a toggle neutral (§6).

## 1. swift_getTypeByMangledNameInContext2 / InMetadataState2 — order inverted

Gate predicates (THEN `compat-5b24aa2.c:276,364`; HEAD `compat-HEAD.c:791,805,906`):
- THEN has only `metaSane` (mapped, word0 ≤ 0x7FF, [m−8] mapped) and
  `metaLoose` ([m−8] mapped — pattern buffers PASS).
- HEAD adds `metaUsable` (805): additionally word0 ≤ 0x7FF, [m−8]→VWT mapped,
  VWT+0x50 flags WITHOUT Incomplete (0x400000), VWT+0x40 size ≤ 0x100000.
  Pattern/incomplete buffers fail it.

Table-hit branch (`as != NULL`): real-first in both, gate tightened
sane→usable (THEN:625 `metaSane(m) ? m : lookup_ascii(...)`; HEAD:2195
`metaUsable(m) ? m : lookup_ascii(...)`). A sane-but-Incomplete real result
that THEN returned now falls to the by-name table/Any path.

Table-miss branch — the inversion. THEN (612–654, comment: "prefer decoder
metadata (6.2 pattern buffers are what 6.2-compiled app code reads layout
fields from…; Any/canonical substitution breaks +0x30-size/+0x50-pair readers
— touchlog21 regression"):
```
dm = resolve_record_direct(s,n);
if (metaLoose(dm))        res = dm;        // decoder pattern FIRST
else if (metaSane(m))     res = m;         // "real2"
else if (dm)              res = dm;
else if (m)               res = m;
else                      res = anyMetadata();
```
HEAD (2182–2226, comment: "Canonical-first (unified source): usable
real-builder metas win… Prevents EE8 arg metas being patterns"):
```
if (metaUsable(m))        res = m;         // usable real FIRST ("real2")
else { dm = resolve_record_direct(s,n);
  if (metaLoose(dm))      res = dm;
  else if (m)             res = m;
  else if (dm)            res = dm;
  else                    res = anyMetadata(); }
```
Net effect: whenever the real builder returns a *usable* canonical meta, THEN
handed app code the decoder's raw 6.2 pattern buffer (metaLoose≈always true
for accessor results) and HEAD hands it the canonical meta. The two agree only
when real is unusable/insane. `…InMetadataState2` is the same swap
(THEN:688–713 vs HEAD:2264–2294). Memoization by record ptr exists in both
(added in 5b24aa2; c35d25f had none and could return NULL/`dm?dm:m` insane
pairs — HEAD/5b both end `res ? res : anyMetadata()` then `memoPut`).

Second-order change inside the decoder itself: THEN `resolve_record_direct`
returns `item_meta(&stack[0])` raw (THEN:1144). HEAD returns
`hybridize(item_meta(&stack[0]), decKindWord)` (HEAD:3298; hybridize at
3002–3098: malloc'd copy shifted +16, cloned VWT at [−8] with Incomplete
cleared and size/align rewritten from template fields, Kind word forced into
[0], [−2] zeroed). So even when the decoder wins in HEAD, the pointer/identity
and word0/VWT differ from the raw pattern THEN memoized and returned.
`decKindWord` (2833,2851) is set per-accessor kind in `call_accessor`; THEN
has no such state.

Cross-cutting: HEAD `pageMapped` (779–790) accepts any address inside a
precomputed dyld image range (`imgLookup`) before mincore; THEN (271–275) is
pure mincore-residency. This flips sane/usable/loose decisions for
cold-but-mapped descriptor/VWT pages in both interposers above and in §2.

## 2. swift_getGenericMetadata — pass-through (THEN) vs usable-gated substitution ladder (HEAD)

THEN (739–770): guarded real builder once (sigsetjmp); if `metaSane(r.meta)`
return verbatim (builder state untouched); else table fallback
`lookup_ascii(as, an, NULL, NULL)` with state forced Complete (0); else if
`r.meta == NULL` substitute Any (state stays 1=Incomplete from init
`{NULL,1}`); otherwise — table miss with an insane/non-null builder buffer —
return the insane pattern buffer as-is. No decoder attempt in this interposer
at all.

HEAD (2469–2818): decoder-first block exists but is dead (`if (0 && desc)`,
2476 — disabled touchlog80, commit `e1d3c29` measured it neutral). Live path:
probes (PRARG/GMREQ logging only) → guarded real builder → on guard fault,
retry real with req=1 (Initializer) and return state=Incomplete (2613–2634);
if result `!metaUsable`, retry real builder twice more (PRRETRY, 2635–2695);
narrow hybridize only for app-image PersistentReference descriptors
(2696–2731, returns hybridized copy, state=0); if `metaUsable` return;
else table fallback now `lookup_ascii(as, an, NULL, args)` (args passed;
THEN passed NULL) state=0; else if still unusable, probe descriptor offsets
{0,4,8,16,24,32} with the direct decoder accepting only `metaUsable(dm)`,
else replace with Any (2776–2813); NULL → Any (2814). So pattern/incomplete
buffers that THEN propagated to accessors (deferral-friendly) are in HEAD
replaced by Any/retry/hybrid results, frequently with state=Complete for a
meta the builder never completed.

## 3. KP trampoline — absent (THEN) vs own walker v1→v3 + −2 zeroing (HEAD)

THEN: no `swift_getAtKeyPath`/`swift_getAtPartialKeyPath` interposer anywhere
in compat.c or thunks.S (grep empty at 5b24aa2). The 5.7 real walker runs
directly; its faults meet only the generic fatal handler (§4: insn-skip or
pc=lr,x0=0).

HEAD: thunks.S:316–354 wraps `swift_getAtKeyPath` (partial stays
log+passthrough, thunks.S:314): log → `compat_tryWalk` (compat.c:1665) →
ok=1 return; ok=−2 → `str xzr,[x16]` zero first result word and return,
explicitly NEVER falling back to the real walker; ok=0 → tail-jump real
walker. `compat_kpWalk` (1418) is an own subset walker (stored
inline/out-of-line/unresolved-indirect, computed incl. hasArgs arg
header/data parsing in v3, optional-nil) that sizes temps/results from
`[isa+0x80/+0x88]` metas via VWT+0x40 and calls getters through an asm shim
(`kpCallGetter`). Getter-phase guard faults return −2 and memoize the kp ptr
(128-entry `kpBadSet`, 1640–1663,1710–1713) so retries return −2/zero without
re-invoking the getter. History in commits: walker v1 smashed caller buffers
via wrong final-copy sizes → reverted to passthrough (`71c9ae3`, touchlog63);
v3 (`5aebb2f`) re-enabled own-walk + −2 no-fallback to avoid libdispatch
recursive-lock storms from re-entering a getter that abandoned a
dispatch_once ulock. Also HEAD-only: `swift_getKeyPath` passthrough logger
(1943–1956) and __swift57_hooks slot 0x58 getKeyPath hook → originalImpl
(1965–1989) — both pure passthrough + logging.

## 4. Fatal handler (decSigHandler) — minimal limp (THEN) vs rescue zoo (HEAD)

Common skeleton both eras: guard-frame siglongjmp first (decJmpPtr), re-entry
_exit(42), FATAL/FATALIMG logging, bounded skip budget, same-pc/walk guards,
die via raise. Differences:

THEN (42–160): budget `skipCount ≤ 2000` (106); `lastPcCount` NOT reset when
pc changes (only `walkCount=0`, 117 — monotonic, dies sooner); SIGTRAP → pc+=4
(121); SIGSEGV/SIGBUS only: wild (both unmapped) → die; intra-image
(pc,lr same image, dist<2MB, via dladdr in handler) → pc+=4 (stale regs kept);
else pc=lr, x0=0 (147–154). SIGABRT and SIGILL: no rescue, fall to die.
decLogFd lazily opened inside handler. No FP walk, no _Unwind (comment
49–51: the old unwinding handler was the zombie wedge). Design intent stated
97–100: "skipping lets launch limp through with a live runloop instead of
dying".

HEAD (113–597) additions on the same skeleton:
- Guard abandon now calls `compat_resetOnceTokens()` before siglongjmp (118;
  defined 605–638, gated on `onceArmed` which only `compat_tryWalk` sets).
- Budget 2000 → 1,000,000 (293); `lastPcCount=0` reset on pc change (329);
  SIGILL joins the SEGV/BUS rescue group (444).
- Image lookup via precomputed `imgRanges` (no dladdr in signal ctx,
  72–112, filled in ctor §5); intra-image skip now zeroes the destination
  register of a faulting LDR (553–565, pre-index mask per `73cc0d5`) instead
  of leaving the stale value; lr-resume uses PAC-stripped lr (575).
- FP-unwind rescue (338–437): SIGTRAP/SIGSEGV inside libswiftCore walker
  windows (0x179000–0x17A000, 0x37000–0x39000, 0x29000–0x2B000) abandons the
  whole walker: walks FP chain to the first non-libswiftCore frame, resumes
  there with x0=0 (and *x19=0 for the outer walker, 413–417) instead of
  insn-skipping. SIGSEGV outside windows goes to `notWalker`.
- Site-specific rescues, none in THEN: dealloc destroy-dispatch skip
  libswiftCore+0x3da11c → epilogue +0x3da134 on bogus isa (357–369);
  generic-enum helper +0x39f278 null-return path x1=0x3f → +0x39f2bc
  (373–385); Any-meta substitution at _convertToAnyHashable loads
  +0x29364/+0x29440 (x9/x20/x2 ← cachedAnyMeta, retry load; 388–405 — note
  the sibling Any-subst at app +0x1a00ca0 was tried in `dde818c`, regressed,
  and replaced by epilogue-abandon in `415365c`); app EE8-family sites:
  +0x1a00ca0 abandon → +0x1a00cb4 (461–469), null-box jumps
  0x1a02780/84 → 0x1a027ac (474–481) and 0x1a02a00/04 → 0x1a02a2c (484–491),
  EE8 tail 0x1a09398–a8 substitute box offset 0x20 (492–498), EE8-head
  arg translations 0x1a08f1c/f50 + 0x1a028e4 dst←[x8+0x10/+0x18] (501–523);
  P159C4 brk-probe emulation (127–194). Head comments concede the null-box
  sites exist because of "upstream zero-rescue fallout" (470–473).
- DIELOG diagnostics on samepc/walk/wild/fallthrough dies (299–325, 530–539,
  582–596); FP-chain logging for SIGABRT/EE8-region (256–282).

Net: HEAD rescues strictly more faults, but its rescues increasingly
*invent* values (zeroed load dests, zeroed walker results, Any metas,
epilogue returns) where THEN skipped the insn with stale registers intact or
resumed at lr with x0=0 only for cross-image faults.

## 5. Constructors / registration

THEN constructors (8): init_decGuard (sigaction ×5 only), init_compat_log,
init_rrGuard, init_allocLog, init_deallocLog, init_genericMeta,
init_assocWitness, init_dynamicCast. (5b24aa2 also added the boxMeta
dealloc leak-guard inside the already-existing dealloc/alloc interposers,
503–540 — retained in HEAD.) c35d25f lacked init_allocLog/init_deallocLog.

HEAD adds, behavior-relevant first:
- init_onceLog (1000): interposes `swift_once`, per-thread token stack;
  paired with handler `compat_resetOnceTokens` (§4). THEN: no swift_once
  interposer — abandoning a locked gate mid-callout left it owned; HEAD
  CAS-resets to 0 + ulock_wake. Should help, not hurt.
- init_keypathLog (1145) + init_getKeyPathLog (1937): dlsym real KP fns for
  thunks.S trampolines / passthrough logger (§3).
- init_taskCreate (1268): interposes swift_task_create{,_common}, pre-retains
  closureContext when 6.1 consumed-flag bit15 set (1245–1322). Extra retain =
  leak-direction only. Absent THEN.
- init_swift57hooks (2049): manual Mach-O walk at ctor time fills
  __swift57_hooks slots 0x58 (getKeyPath) and 0x68 (getTypeByMangledName).
  getTypeByMangledName hook is currently passthrough (hooks.cpp:184–185,
  Phase2 decoder resolution disabled per `f1899b5` "poisons walker";
  compat_resolveTyperefHook compat.c:2149 exists but is dead while Phase2 is
  off, though it shares the §1 memo). Requires patcher-side section rename +
  static bind splice that did not exist THEN.
- init_assocConf (3416), init_witnessTable (3466), init_conforms (3618):
  guarded passthrough interposers returning NULL on guard fault (THEN had only
  assocWitness memoized + conforms2 passthrough). A fault that THEN would
  have been handler-skipped to some live frame now returns NULL witness/
  conformance to the caller.
- init_sampler (1803): SIGALRM handler + setitimer 100 ms ×50 from ctor;
  FP-walks the interrupted thread and writes to the log. Perturbation only.
- init_initLog (1837): dlsym classic-init fns for thunks.S logging
  trampolines (passthrough, behavior-neutral).
- init_decGuard HEAD extras (650–652): `cachedAnyMeta = anyMetadata()`
  (runtime lookup during dyld init), `imgRangesInit()`, pre-opened log fd.
  Plus the §1 pageMapped image-range acceptance that depends on it.

## 6. Ranked judgment — what most plausibly explains render→die-before-window

Discount applied: `2ffdb61` measured canonical-first *increasing* log lines
(224→462–714, still winctx=0) and `e1d3c29` measured genericMeta
decoder-first-off neutral; per §0 chronology the window was already gone by
the first post-typerec18 commit. So no single committed toggle below is
proven; ranking is by mechanism + repo's own error comments.

1. §4+§3 zero/substitute-injection family (handler dest-zero, FP-unwind
   walker abandonment with x0=0/*x19=0, Any-subst, epilogue abandons, KP −2
   zeroed results). THEN's dumb skip/lr-resume preserved stale registers and
   let launch limp to a first frame (its stated design goal); HEAD's rescues
   fabricate zeros/Any/epilogue returns mid-evaluation, and HEAD's own
   comments trace the 0x1a02780/0x1a02a00 null-box cascade to "upstream
   zero-rescue fallout". Fabricated null boxes/existentials during early
   AttributeGraph evaluation of the pairing screen are the most direct
   mechanism for dying (not sticking) at 91–1091 lines before any window.
2. §1 canonical-first + metaUsable gate (+ §2's Any-for-pattern substitution
   and §1's hybridize-in-decoder). Every table-miss generic type in the
   pairing-screen views now gets a canonical (or hybridized-copy) meta where
   THEN app code — compiled for 6.2 offsets (+0x30 size, +0x50 args) — got
   the raw pattern buffer. `f9abba5` itself records "canonical substitution
   breaks EE8-family 6.2-layout readers"; the entire HEAD EE8 handler site
   table (§4) is scar tissue from exactly this mismatch. Ranked below #1
   only because A/B measurements showed canonical-first extending (not
   shortening) launches — consistent with it being necessary-but-not-
   sufficient in combination with #1's fabricated zeros.
3. §3 own KP walker v3 (independent of #1's zeroing): wrong-size copies from
   pattern-meta VWTs corrupted buffers historically (v1 reverted for stack
   corruption, `71c9ae3`); TaskLocal/helper KP reads run during early init
   (+0x199b6fc caller). Mitigated by ok=0 fallback to the real walker for
   most shapes, so below #1/#2.
4. §2 genericMeta ladder specifics beyond #2's policy: PRRETRY re-invoking
   the builder on unusable results, Initializer-retry returning Incomplete,
   table fallback now passing args. Plausible accessor-cache poisoning, but
   largely the same pattern-vs-canonical policy as #2.
5. §5 constructors/hooks: swift57hooks Phase2 is disabled (passthrough) and
   swift_once reset/task_create retain/sampler are leak-or-perturbation
   only; the one cross-cutting risk is ctor-time `imgRangesInit` +
   image-range `pageMapped` acceptance flipping §1/§2 gates for cold pages
   (the highest image's range end is guessed as base+0x4000000, 97–98).
   Least plausible as the render-killer.
