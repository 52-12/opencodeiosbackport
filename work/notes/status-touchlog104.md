# Status touchlog104 (HEAD after 01752ed + metaUsable Kind gate)

## Verified wins this round
- KP walker v3: computed-with-arguments KPs walk OK (KPWALK ok=1);
  getter-phase faults return -2 (no fallback re-entry).
- libdispatch __dispatch_fatal storms root-caused (LLDB disasm):
  guarded walker abandoned dispatch_once ulock -> fallback recursive
  lock fatal. Fixed: swift_once interposer (TLS token stack) +
  abandoned-gate reset (CAS->0 + __ulock_wake 0x01000102) on guard
  longjmp, tryWalk-armed only.
- _convertToAnyHashable NULL-meta loads (libswiftCore+0x29364/
  +0x29440, LLDB-verified) substitute cached Any meta (lazy init).
- metaUsable now requires Kind word <= 0x7FF. PRMETA probe showed
  PersistentReference metas from real builder have a POINTER at word0
  (0x1fd08ff40), i.e. pattern/incomplete buffers passing VWT checks.
  genericMeta falls back to usable-only decoder, else Any.
- Research subagents x3: work/notes/research-{backports,
  keypath-62-vs-57,once-metadata-62}.md. No public equivalent;
  canonical-relative metadata layout identical 5.7<->6.2 except
  layoutString front word; keypath ABI unchanged (bit29 single-comp).

## Current wall (upstream zero cascade)
- ASSOCNULL/ASCONFNULL: EE8 flow (sub_101A02500) receives literal
  NULL conforming (X4) and wtable (X5). Hot caller sub_101A159C4
  (SharedKey.swift): conforming = its X5 arg; wtable = *(X6+8).
  Both zeroed upstream (prior rescue-zeros in dependency context).
- Frida spawn-gate hook on 02500/028AC: installed OK but process
  dies before reaching EE8 flow under Frida too (no hits; READY
  logged to frida02500.log). Deaths now often earlier:
  libswiftCore retain-range faults (+0x3fd694) / KP getter wedges.
- Launches: 147-402 lines, winctx=0, runtimer=0 always. No live
  runloop since typerec18 zombie. Death typically <1s.

## Device notes
- Phone had safe-mode scare (transient; SpringBoard PID unchanged,
  jailbreak + ios-mcp verified OK after). Keep launches gentle;
  prefer file logs over debugger attach (Frida attach perturbs).

## Next steps (ranked)
1. Joint Frida file-logging: hook swift_getAtKeyPath returns +
   02500 entry in ONE spawn-gated session to catch first zero.
2. PRMETA word0 anomaly: dump returned meta words/metaUsable state
   per PR call; check r.state (Incomplete?) handling in genericMeta.
3. Assoc witness: when a1/a2 NULL, 02500 still calls lookup ->
   NULL meta -> _convertToAnyHashable. Any-substitution lets it
   limp; correct fix is upstream context values, see (1).
4. Once winctx>0: touch ladder retest, LazyState _makeProperty,
   pairing end-to-end (see summary Next Move).

## Builds
touchlog99 swift_once reset; 100 PRMETA; 101 Any-sub; 102 assoc logs;
103 lazy Any; 104 metaUsable Kind gate. All committed/pushed.
Device currently: touchlog104 installed.

## touchlog105 follow-ups
- Joint spawn-gated Frida session (swift_getAtKeyPath body +
  swift_getAssociatedTypeWitness + 02500 entry, file-logged):
  hooks resolved (core base 0x1a083d000) but ZERO hits — process
  dies before any fallback walk/EE8 entry under Frida too
  (libswiftCore+0x3fd694 fault=0).
- LLDB disasm libswiftCore+0x3fd694: generic-cache helper switch;
  case for (w1==1 && w3==0) sets x2=0 then `ldr w8,[x2]` faults.
  Generic insn-skip (w8=0) would return NULL gracefully — but
  handler FP-unwind/skip paths get there only sometimes.
- Handler skip budget 2000 -> 1M (touchlog105): launches still
  ~230 lines, winctx=0. Budget was not the (only) killer.
- Static: 02500 hot caller sub_101A159C4 (SharedKey.swift):
  conforming=arg X5, wtable=*(argX6+8). Both NULL upstream.
  FATALFP chain SwiftUI+0x11b4ac -> app thunks (+0x13653c is a
  tail-call thunk, uninformative).

## touchlog106-108 follow-ups
- GMREQ/GMFAULT in-process logging at genericMeta entry: deterministic
  sequence ASSOCNULL(req=0xff,a1=a2=NULL) -> GMREQ LoadContext
  (a0=NULL) -> GMFAULT sig11 (cache-helper +0x3fd694 shape) ->
  EE8 head fault at +0x1a08fdc ([null-8], FATALFP 0x1a09410 EE8 ->
  0x1a02630 02500 -> 0x1a15aa4 159C4 -> 0x1a15b80 -> 0x1a14dac ->
  0x1170c40 -> SwiftUI+0x11b4ac).
- backtrace_symbols_fd in ASSOCNULL/GMFAULT logs confirms chain:
  genericMeta <- accessor thunk OpenCode+0x403d8 <- EE8+0x1a08f84
  <- EE8+0x1a09410 <- 02500+0x1a02630 <- 159C4 <- 14E4C <- +0x1170c40
  <- system SwiftUI. Nulls enter at SwiftUI<->app dependency
  boundary: 5.7-runtime conformance resolution for 6.2 app types
  (DependencyKey etc.) returning null context slots.
- genericMeta fault retry req=1 -> Incomplete state (touchlog107):
  no material change (still ~250 lines, winctx=0).
- Real fix candidate: reimplement 6.2 conformance resolution in
  swift_getAssociatedTypeWitness/swift_getAssociatedConformance-
  Witness against 6.2 descriptors (parse TargetProtocolConformance-
  Descriptor 6.2 layout), instead of passing nulls to real 5.7.

## touchlog111-112 follow-ups
- swift_getWitnessTable fixed to 3-arg (conformance,type,args);
  own-scan __swift5_proto fallback in swift_conformsToProtocol
  (kind1 plain -> real delegate; kind2 generic/pack -> CONFGEN log).
  CONFHIT verified once. CONFGEN never fired in any launch ->
  pack own-instantiation NOT implemented (unevidenced, risky).
- Static trace of NULLorigin: sub_101A14E4C has ~40 call sites in
  per-DependencyKey registration thunks (0x10001F004, 0x10001F940,
  0x1006E8728, 0x1007A3864, +0x1170C40 chain...). Pattern per site:
  meta via sub_100016AD4 (InContext2 PLT), existential pair via
  sub_100019748 at ctx+off, then 14E4C(X2=meta, X3=ctx+off);
  159C4 wtable = *(ctx+off+8) (pair word 1). Nulls enter via the
  existential pair's witness word or SwiftUI-side context.
- TRES generalized logging (touchlog112): ZERO any/decoder
  fallbacks in a 254-line launch -> InContext2 resolutions all
  real/table. PRMETA src=any is via genericMeta path instead.
- ASSOCNULL persists every launch (159C4 entry nulls). Next lever:
  BIN_PATCH entry-log trampoline at 159C4 (X5/X6 + bt) in patch.py,
  or log inside sub_100019748-equivalent PLT... (app-internal, needs
  binary patch). Pack instantiation only if CONFGEN ever fires.

## touchlog113-118 follow-ups
- BIN_PATCH brk probe at 159C4 (patch.py + handler emulation):
  first call has VALID x5/x6/w6 — nulls are born INSIDE EE8 from
  the PR pattern-buffer isa, not at 159C4 entry.
- PRARG: generic arg M valid (kind=0x200, usable) yet builder
  returns pattern buffer (state=0 Complete, word0=VWT-ptr,
  sz=8 template VWT) -> metaUsable Kind-gate rejects -> Any.
- Narrow hybridize revival (touchlog118): for PersistentReference
  descriptors only, hybridize(pattern, Kind=0) when real unusable;
  heap-size fallback to template sizing (builder pool != malloc).
  PRHYB usable=1 verified; ASSOCNULL eliminated in PR-reaching
  launches (262 lines, deaths moved to EE8 null-box faults
  0x1a0258c/0x1a02780 + libswiftCore null derefs).
- Other launches die earlier (~91 lines): KP getter guard-fault
  (ok=-2 zero result) -> caller derefs null+0x2c in libswiftCore
  +0x3da11c. Race decides which wall hits first.
- genericMeta table fallback now passes generic args (was NULL).

## touchlog119-120 follow-ups
- Handler: dealloc destroy-dispatch skip at libswiftCore+0x3da11c
  (bogus autda'd isa -> epilogue leak) + generic-enum helper
  null-return at +0x39f278 (jump +104, state=0x3f). Both LLDB-verified.
  Launches still 126-276 lines, winctx=0; next death rotates
  (retain garbage +0x3d8e20...). Handler-rescue returns diminishing.
- Alternative lever: typerec18 IPA (renders pairing screen, zombie
  wedge in old handler) + modern minimal handler. Wedge masked
  faults; modern handler may let it survive+render, then compat.m
  SimRun injection (dispatch_after harness already present) could
  drive buttons/pairing. Experiment: rebuild typerec18-era compat
  with only decSigHandler modernized, launch, check render+inject.

## touchlog113-120 + zombie dynamic analysis
- BIN_PATCH brk probe at 159C4: first call VALID args; nulls born
  inside EE8 from PR pattern-buffer isa. PRARG: arg valid yet
  builder returns pattern buffer (state=0, word0=VWTptr, sz=8).
- Narrow hybridize for PersistentReference (Kind=0, usable-gated):
  PRHYB usable=1; ASSOCNULL eliminated in PR-reaching launches.
  Deaths moved: EE8 null-box (0x1a0258c/02780) + libswiftCore
  null derefs; handler sites added: dealloc skip +0x3da11c ->
  epilogue, enum-helper null-return +0x39f278 -> +104.
- typerec18 IPA reinstalled (renders, zombie). Dynamic analysis:
  Frida thread snapshot shows BOTH running threads cycling
  decSigHandler -> _sigtramp -> UnwindCursor::step ->
  _Unwind_Backtrace (handler faults inside its own walk on
  corrupt Swift frames, re-enters forever; stack grows ~0xB00/
  cycle). LLDB attaches (stops threads) but batch cmds stall on
  unwind. Stub-patch _Unwind_Backtrace (mov x0,xzr;ret) does NOT
  break in-flight cursor loop (no new signals; handler replace
  via Frida registered but never invoked). Specimen left intact
  (typerec18 installed, Frida detached). Next dynamic step if
  pursued: patch libunwind step() entry or LLDB register-rewrite
  to force-return the in-flight unwind, then replace handler
  with skip-logic in memory and walk faults interactively.
- Attempted: Frida detach restores patchCode (stub/step patches lost
  between sessions; stub adrp left as nop -> threads fault-looped on
  br x16). Restored adrp + step()->retab + handler-entry->ret in one
  session: threads froze at stub+4 with no logging/signaling
  (likely stdio-lock deadlock from fault-interrupted fprintf in
  handler). Frida context reads may also be stale for these threads.
  Next dynamic step needs LLDB register-rewrite on stopped threads
  (LLDB attach stops them cleanly; batch cmds stall on unwind).
  Specimen left installed/alive (typerec18, GUI up).
- GDB route (debugserver_azj15 + on-device python RSP client):
  works read-only (threads/regs/fp-walk). Saved ucontext located via
  handler-frame x21 slot: __ss at uctx+0x48, pc at +0x148 =
  libswiftCore+0x3da11c (dealloc dispatch, garbage isa).
  Force-return (restore ctx, pc+4) -> process died on resume.
  debugserver is one-shot + IP-bound (192.168.50.30:12345, client
  must run on-device); kill -9 of tracer can kill inferior.
- Frida unwedge attempt (single session): stub->ret0, step()->false,
  decSigHandler->JS skip(pc@uctx+0x148 verified). Result: in-flight
  _Unwind_Backtrace (inlined step) loop persists; JS handler never
  fires (signals blocked inside old handler invocation, sa_mask=all);
  old handler manual-walk cycles slowly (typerec.log +957 lines).
  Tap on Paste: no UI change. Specimen still wedged; patches from
  patchCode persist in memory after detach (stub/step), hooks restored.
- GDB force-return (gdbforce*.py): saved uctx verified (__ss@uctx+0x48,
  pc@+0x148 = libswiftCore+0x3da11c dealloc dispatch). Handler
  trampoline (pc+=4) patches OK via M, G-write OK, but continue after
  G-write consistently crashes the inferior (3 attempts). debugserver
  is one-shot + IP-bound (192.168.50.30:12345, client on-device);
  kill -9 of tracer can kill inferior. Specimen unwedge via resume =
  dead end for now; touchlog120 lineage remains active path.

## touchlog123-129
- Handler re-entry audit: precomputed imgRanges (no dladdr in signal
  ctx), FP-walk f+8 checks, pre-opened log fd, no lazy anyMetadata().
- DIELOG diagnostics: fallthrough deaths traced to pageMapped()
  mincore RESIDENCY bug (cold code pages read unmapped -> lrMapped
  false -> die). Fixed: pageMapped accepts imgRanges hits.
- hStrip: PAC bits in 39-47 on some frames broke lr stripping;
  handler pc/lr now 39-bit-aware strip. Launches: 443/461 lines.
- CONFREG (touchlog129): swift_registerProtocolConformances for all
  images (app 28308B/7077 conformances) + dyld-cache env off.
  ASSOCNULL=0 consistently; launches 519/538/937 lines.
- New silent-stick: main thread guard-longjmp loop inside
  159C4/14E4C registration (Frida stack: _longjmp <- sigtramp x3 <-
  159C4 <- 14E4C <- +0x1170c40 <- libdispatch). No FATAL/GMFAULT/
  KPWALK logs during spin (internal walker trap + FP-unwind retry).
  KP getter faults memoized (cached-bad) in touchlog124.
- Subagents: research-typerec18-source (186e0af-region compat.c:
  minimal handler + decoder-first policy; typerec18 IPA fingerprint
  match pending its return), research-typerec18-diff (render->die
  ranked: zero/Any fabrication family #1, canonical-first #2, KP
  walker #3), research-conformance-registration (manual register API).

## touchlog121-122 (post-hybrid downstream)
- Recurring deaths: +0x1a00ca0 (EE8 VWT dispatch, x2=[meta+0x50]=0):
  Any-substitution regressed (wrong-type assign); epilogue-jump
  abandon (touchlog122) is current fix.
- Then +0x1a0c7a4/+0x1a0c7e0 (x21=[x20]=0 loads): generic skip+zero
  should rescue both (7e0: x8=0 -> cbz to +0x1a0c9d4), yet process
  dies silently right after 7e0 FATAL log (suspect handler re-entry
  _exit(42) during FATAL logging/dladdr). Launches ~366-370 lines,
  fatal=20, winctx=0. Outlier runs reached runtimer-scheduled
  (860-1091 lines, silent stick after swizzles, no runtimer fired).
- Next: audit handler logging for re-entry safety (dladdr/snprintf
  in signal context); consider pc-only logging + raw offsets.

## touchlog123-133
- Handler audit landed: imgRanges table (no dladdr in signal ctx),
  FP-walk f+8 checks, pre-opened log fd, no lazy anyMetadata().
- DIELOG instrumentation found two systemic handler bugs, both fixed:
  pageMapped mincore-residency (cold pages read unmapped -> valid
  lr-rescues fell through to die) and 39-bit PAC strip for lr/pc.
- Dest-zero OFF (stale regs): 666/685 vs ~351-370 — better.
  Walk-guard raise FAILED (100k garbage loop) -> restored 64.
  FP-unwind x19 zeroing OFF: neutral.
- Decoder-first policy A/B (133): 671/1017 lines, same spin-then-die
  (DIELOG samepc). Policy flip is not the lever.
- Relative witness tables: NONE (823/823 classic; DependencyKey 232
  classic flags=0). Dyld SDK spoof: ruled out (no-op here).
- ppc-swift: preferred completion = call pattern CompletionFunction
  on properly allocated canonical buffer (research-ppc-swift-
  instantiation.md) — generalize PR hybrid completion if needed.
- Next candidates: (a) break 159C4 registration retry loop at app
  level (memoize thunk results), (b) CompletionFunction-based
  completion for generic types returning pattern copies.

## touchlog148 (walk budget + log suppression)
- Cumulative per-lr +4-step budget (die at 300) + FATAL log
  suppression after 500 entries: sleds now die bounded (~2574
  lines) instead of 5.7M-line explosions. winctx still 0.
- Sled site app+0x44f6c8 = brk cluster (panic/trap stubs walking);
  execution reaches it via garbage flow downstream of rescues.
  Subagents pending: fault-containment patterns, brk-cluster ID.

## touchlog149-151 (brk epilogue rescue + Incomplete retry)
- 0x44f6c8 identified: last insn of AppLog autoclosure-log helper
  (sub_10044F478); cold block of TBNZ after
  swift_isEscapingClosureAtFileLocation (false-positive under compat
  retain traffic). 4 clones (brk 44f6c8/44f91c/44fb70/44ff64), each
  `ret; brk #1`, epilogue = brk-0x20. Handler pc+=4 fell into next
  clone = the sled. Fix: exact-site rescue pc=base+off-0x20.
  Verified: brk faults/run 250 -> 1 (BRKRESCUE hits=1).
- Cumulative per-(pc,lr) pair budget (die >1000) added as backstop.
- Silent-spin main thread sampled via on-device GDB-RSP (gdbwalk2):
  pc libdispatch <- SwiftUI <- app 0x1170c40 thunk <- 14E4C <-
  159C4 <- 02500 <- libswiftCore walker. Registration retry loop.
- touchlog151: genericMeta returns Incomplete pattern (state=1)
  instead of fabricated Any when real builder unusable (146 retry,
  now unmasked). 3 launches: deterministic death ~750 lines,
  DIELOG walk pc=app+0x1884360 lr=app+0x188425c skip=92 walk=65,
  winctx=0 runtimer=0. Incomplete policy neutral on this wall.
- New wall: array-append slow path around 0x18842a0 — witness
  dispatch via GOT meta helpers (1884230/188426c/1884200) garbage;
  handler +4-walks 65 loads then dies at b.ne 1884360. Subagent
  pending on 159C4 loop break point (research-159c4-loop.md).

## touchlog152-156 (159C4 patches A+B, WT sentinel, v1 interposer, lr strip)
- Patch A (152): BIN_PATCH sub_101A02500 -> ret. Real-install
  verified (first TrollStore install silently failed; user spotted
  it — always verify installed bytes). Death moved: 159C4 cbz-arm
  SIGABRT in libswiftCore (FATALFP ...15afc/15b80/14dac/1170c40).
- Patch B (153): nop cbz x25 @0x1A15AB4 (force entry-triple return).
  Result: crash -> alive silent spin (registration loop persists,
  GDB/SAMP: pc libdispatch-loop <- thunk 1170A4C). winctx=0.
- WT sentinel (154): swift_getWitnessTable returns sentinelWT
  instead of NULL so app memoizer (sub_100019748 stlr) stabilizes.
  Never fired in sampled launches (deaths moved upstream).
- v1 interposer (155): swift_getTypeByMangledNameInContext now
  rebound to compat, canonical-first (18842a0 note fix b; the
  DictionaryStorage.allocate pattern-buffer poisoning path).
- lr strip (156): handler resume-at-lr also writes stripped slr
  into x30 (18842a0 note fix a; PAC-signed lr ret fetch sled).
  3 launches: 1 alive-spin (1045 lines), 2x SIGABRT ~460 lines at
  pc VA-off 0x2383ebc (beyond __LINKEDIT end — wild branch in
  WindowRoot-init garbage flow; FP frames stale). winctx=0 all.
- INSTALL: ios-mcp install_app works ONLY while registration is
  ios-mcp-clean; switching TrollStore<->ios-mcp breaks LS open
  (openApplicationWithBundleID: NO) deterministically; TrollStore
  Force Installation (Error 171 dialog) repairs. Fake-signing NOT
  needed (AppSync hooks in ios-mcp; main binary Apple CMS intact —
  notes/fakesign-direct-install.md, work/direct_install.py).
  Currently TrollStore-registered; probing via TrollStore.
  Subagent tasked: fork witchan/ios-mcp + fix install_app LS bug
  vs TrollStore code + survey its 128 forks for prior fixes
  (notes/ios-mcp-fork-fix.md pending).
- NOTE segstats winctx metric counts substring
  "windowWithContextId" (swizzle-install line) — real
  `windowWithContextId ctx` = 0 in ALL segments (grep-verified
  touches160.log). runtimer fired = 0 everywhere (scheduled=26).

## touchlog160 (hybridize OFF A/B)
- hybridize() early-return pat. Death flavor changes ABRT ->
  SEGV walk (DIELOG walk skip=79 walk=65, pc/lr dist 0x104 —
  same DictionaryStorage witness-thunk family, lr ~0x188425C
  pattern). Segments longer (944-1714 vs ~460) but winctx=0,
  runtimer fired=0 in 3/3 launches. Hybridize was implicated
  in ABRT chain but is NOT the sole gate; keep OFF pending
  walk-rescue research (subagent: research-walk-rescue.md).
- ABSCAN libswiftCore offs resolved via Frida DebugSymbol in
  SpringBoard: 0x3ece70=swift_checkMetadataState,
  0x404c9c=swift_getTypeByMangledNode, others redacted
  (0x3efc50 search-loop mid-function).
- ios-mcp fork stability: server died twice after resprings
  following Frida/LLDB attaches to SpringBoard; passive
  health-checks stable 2min+. AVOID attaching debuggers to
  SpringBoard; Frida spawn-sh (child process) is safe.

## touchlog161 (walk rescue Tier S/G implemented)
- Tier G frame-pop VERIFIED FIRING at spec site (WITRESCUE
  tier=G lrOff=1a101e0 x2/launch). Walk sled GONE (no walk
  DIELOG in 161 segs). Deaths moved: (a) samepc loop
  libswiftCore+0x39a990 x202 (redacted static, near
  swift_arrayInitWithCopy), (b) alive-stuck: gdbsnap at +3s
  shows NO thread spinning in app code — 8 threads in kernel
  waits (mach_msg), one bg thread blocked on malloc lock
  (libsystem_platform+0x23bc <- libsystem_c <- CFNetwork).
  Suggests wait-deadlock (dispatch_once/semaphore) regime,
  not CPU spin, in alive launches. SAMP seg30: same malloc-
  lock stack x53 samples.
- libswiftCore symbols resolved (Frida DebugSymbol in SB):
  0x3ece70=swift_checkMetadataState, 0x404c9c/0x400ec8=
  getTypeByMangledNode/InContext, 0x400a7c=getTypeByMangledName,
  0x3caa08~=swift_arrayInitWithCopy. Cache bases per-process.
- Decompile subagent done: 32 IDA renames (OC_ prefixes),
  8 exports in notes/decompiled/, index hot-functions.md.
  Memoized accessors are hottest (16AD4: 47,564 BL sites).
- Next: gdbsnap+IMGMAP same-launch capture (poll log for
  IMGMAP then snapshot) to name main thread wait site;
  registration slot-seeding; memo split + Any-guard (§5
  walk-rescue note) as touchlog162 candidates.

## touchlog162-163 (memo split + SEED162 + slide fix)
- Memo split (ns C for v1) + v1 Any-guard/usable-gate + V1TRES
  discriminator implemented. SEED162 initially no-oped:
  _dyld_get_image_header(0) slide wrong (0x254c000 vs true
  0x1fc000) — fixed by locating main image by name (163:
  SEED162 meta=1 wt=1 verified, slots seeded Any|1 +
  sentinelWT). V1TRES never fired in sampled launches.
- Death (3/3 deterministic, ~835 lines): root sig11 at
  libswiftCore+0x3da11c (dealloc dispatch, x20=0, lr=app+
  0xa39cf4) -> existing dealloc-skip rescue jumps epilogue ->
  pc=0 -> garbage concurrency frame (x19=DATA ptr) -> SIGBUS
  fetch-walk through __DATA app+0x206b980..0x206ba84 (65
  skips) -> DIELOG walk. Tier G does NOT fire here (frame
  shape mismatch at root). winctx=0, runtimer fired=0.
- gdbsnap same-launch capture attempts: app dies <1-2s;
  freeze-at-exec snapshots pre-IMGMAP (too early). Snap at
  +3s (161) showed all threads kernel-blocked (mach_msg),
  one bg thread malloc-lock-blocked (matches SAMP x53).
- Subagent tracing dealloc-chain provenance
  (research-dealloc-chain.md): candidates = fix/disable
  dealloc-skip rescue vs upstream object-creation fix.

## touchlog164 (KP zero + Tier G0)
- research-dealloc-chain.md: root = KP -2 zeroes only out[0];
  cleanup bridge-releases stale stack word -> dealloc dispatch
  fault (skip rescue itself frame-safe, KEEP). Death = third
  fault (unguarded TaskLocal getter recurrence, fp==sp) ->
  lrMapped corrupts fp/lr with predicate ptr -> DATA sled.
  Brief's app+0xa39cf4 was WRONG (real site 0x135cf0
  _swift_bridgeObjectRelease in sub_100135A40 OpenCodeApp init).
- Implemented: kpZeroOut full-buffer zero on KP -2 (both
  branches, size via kpMetaSize(valueMeta)); Tier G0 fp==sp
  pop after Tier G. VERIFIED: G0 fires at lrOff=0x194087c
  (exact spec site) 3/3 launches, walk sled gone, segments
  ~635 lines. New death: DIELOG wild pc=0x6 lr=0x6 right
  after G0 (caller continuation at 0x194087c stores x0=0
  singleton at 0x102157020 and rets; wild branch is in ITS
  caller). winctx=0 runtimer=0 still.
- Subagent tracing TaskLocal getter fault root
  (Concurrency+0x1f914) + pc=6 provenance
  (research-tasklocal-fault.md).

## touchlog165-168 (TaskLocal init/get fixes)
- research-tasklocal-fault.md: init fault = pattern meta
  generic slot 0 (record 0x1CF5164); pc=6 = ret via poisoned
  singleton. KP walker innocent.
- 165: narrow RETRY (Any VWT @fault pc) + G0 x0=x20 + V1TRES
  TaskLocal discriminator (1cf5164 src=any w50=0; 1cf6c54
  src=decoder w50=ptr). RETRY works for init; get re-faults.
- 166: generalized RETRY gate (Concurrency+x2=0): still misses
  get-site (x2!=0 shape).
- 167: clone-patch v1 for 0x1CF5164 (Any clone +0x50:=Any).
  Init fixed (RETRY=0), death at get Concurrency+0x1fea4.
- research-getsite-fault.md: clone missed +0x58 field offset
  (clone 0 vs working 0x10) -> init copy zeroes [self+0] isa;
  withValue faults ldr [x16+0x50] x16=0. Canonical fails:
  builder ctx=0 can't resolve IssueContext by name; decoder
  dies at Sg step.
- 168: clonepatch v2 (+0x58=0x10, +0x30=48). Init now limps
  via RETRY at OTHER TaskLocal inits (199dbb0/19a783c —
  memo-split changed sources; pattern generic slots zero),
  then wild garbage death ~635 lines, no DIELOG walk.
  winctx=0. Subagent tracing lookup_ascii canonical failure
  root (research-canonical-fail.md).

## touchlog170-171 (signature fixes + FP-2/FP-3 tokens)
- Signature audit (research-signature-audit.md): #1
  swift_getOpaqueTypeMetadata2 pair-return truncation FIXED
  (OpaqueResp pair both eras); #2 GlobalActor diffKind drop
  FIXED (6-arg forward). Everything else matches.
- withValue(isolation:) forwarder + Tu{128} shipped (170)
  per research-pairing-networking-gaps §1.3 design.
- FP-2/FP-3 (171): ContentUnavailableView convenience inits
  (Text? decl fix + silgen forged generic-D init), TextRenderer
  token protocol + _TextRendererViewModifier (VMa/VMn/Mc) +
  silgen Tq forwarders for extension-mangled requirements,
  glassEffectUnion decl constraint fix. ALL 14 target symbols
  nm-verified exact in built overlay; SWIFTUI_SYMS rebound.
- Launches throttled to ONE per build (user direction; app
  auto-relaunches multiply processes). 171 death unchanged:
  libswiftCore+0x3f22e0 lr=app+0x19a783c (registration/init
  garbage flow, upstream of FP points). winctx=0.
- Research delivered: first-frame map (FP-1 delegateClass
  watch, FP-2/FP-3 above), HID audit (7/8 ladder rungs OK on
  16.1; ingestHIDEvent absent — SimRun name), networking gaps
  (withValue #1 blocker now shimmed; makeStream throwing
  shim design ready), backport patterns (TaskModifier2 via
  Swift6 runner build; LazyState tick-box recipe).

## touchlog169 (decoder Sg fix + generalized clonepatch)
- research-canonical-fail.md: canonical fails because 5.7
  builder propagates app accessors' Abstract PATTERN ptrs
  (rejected by metaUsable); decoder dies at Sg (Optional
  instantiator derefs pattern as canonical). Layout confirmed:
  TaskLocal generic arg +0x50, FOV[0]=0x10 @+0x58, size @+0x30.
- Implemented P1 (Sg pre-complete via compat_completeGeneric
  guarded + Optional<Any> retry + guarded optPattern) and P2
  (clonepatch trigger generalized to s9TaskLocalC* records).
  VERIFIED: V1TRES 1cf5164 src=clonepatch w30=30 w58=10;
  init RETRY no longer fires for that site.
- Death moves downstream: run1 wild pc=0x0, run2 SIGABRT
  (libswiftCore redacted statics 0x3e88c0/0x3e2724/0x3ecfa8
  near release paths; ABSCAN 0x48cexx = _DictionaryStorage
  descriptor DATA ptrs, false positives), run3 silent.
  ~635-690 lines, winctx=0. Subagent identifying the three
  statics via OpenCode-process LLDB (NOT SpringBoard —
  attach hang caused watchdog reboot this session).

## touchlog170-173 (signature fixes, FP tokens, brk rescues, ranges)
- 170: withValue(isolation:) asm forwarder + Tu{128} + patch.py
  symbols; swift_getOpaqueTypeMetadata2 pair-return fix;
  GlobalActor diffKind forward fix (research-signature-audit #1/#2).
- 171: FP-2/FP-3 overlay tokens (CUV convenience inits x2 incl
  silgen forged generic, TextRenderer protocol + modifier +
  silgen Tq forwarders, glassEffectUnion decl fix) — all 14
  symbols nm-verified exact in built overlay.
- 172: core-brk rescues (helper brk -> x0=1 resume at lr; F3 brk
  -> epilogue +0x3ecea4 x1=0) per research-release-abort.md.
  Did not fire in sampled launch (wild flavor instead).
- 173: imgRanges end = segSize span (was next-base partition;
  FATALIMG offs now TRUE offs — note 172-era spec offs were
  handler-convention under buggy ranges; re-verify gates) +
  helper lr gate widened {0x3ecea0, 0x11ea0}. Single launch:
  death at NEW brk site libswiftCore+0x3f22e0 (sig5, lr=app+
  0x19a783c TaskLocal init) after clone alloc, then silent
  exit (suspected handler re-entry _exit). winctx=0.
- Launches throttled to ONE per build (user direction).
  Subagent identifying +0x3f22e0 (research-brk3f22e0.md).

## touchlog165-167 (TaskLocal init retry + clone-patch)
- research-tasklocal-fault.md: init fault = pattern meta
  (record 0x1CF5164 TaskLocal<FailureObserver?>) generic-arg
  slot reads 0 at 5.7 baked offset; pc=6 = ret with x30=6
  downstream of G0 x0=0 singleton poison. KP walker innocent.
- 165: narrow RETRY (Any VWT at fault pc) + G0 x0=x20 + V1TRES
  TaskLocal discriminator. V1TRES: 1cf5164 src=any (all paths
  fail), 1cf6c54 src=decoder usable=0. Word diff: faulting
  meta w50=0 vs working w50=mapped ptr -> generic slot +0x50.
- 166: generalized RETRY gate (Concurrency+x2=0): init fixed,
  get-site re-faults (different shape, gate misses).
- 167: clone-patch in v1 for 0x1CF5164 (Any clone, +0x50:=Any,
  memoized nsC). VERIFIED src=clonepatch, RETRY no longer
  needed for init. Death moves to get-site: Concurrency+
  0x1fea4 fault=0x50 (x19=0, x20=tagged int, self=clone obj)
  after KPWALK ok=0 -> wild pc=6. 2/2 launches ~635 lines.
- Subagent tracing +0x1fea4 insn + canonical-meta failure
  (research-getsite-fault.md).

## touchlog157-158 (abort forensics)
- SIGABRT stack-scan (ABSCAN) + ALLOC kind/vwt fields: abort pc
  attributed to libswiftSymbolsCompat by imgLookup is WRONG
  (75KB dylib; ranges overlap — forensics caveat). ABSCAN real
  chain: libswiftCore offs 0x3efc50/3e2b1c/40c4d8/3ece70/4050e0/
  404c9c/405824 <- app (string-pointer false positives beyond).
  Preceding ALLOCs: pattern-buffer meta (kind=ptr, vwtsz=8,
  size=113) then class meta kind=0.
- PATMETA (158): pattern-like metas reach swift_allocObject from
  26 distinct app callers — ubiquitous tolerated regime under
  decoder-first policy, not a unique abort cause. Callers incl.
  registration wrapper 0x116f5b0.
- Regimes rotate per launch (race): (i) alive silent spin in
  registration thunk 1170A4C chain (SAMP: libdispatch loop pc,
  outermost app frame thunk-end 0x1170d14), (ii) SIGABRT ~460
  lines in WindowRoot-init garbage flow, (iii) walk death.
  winctx=0/runtimer=0 always. Next candidates: constructor-seed
  the 1170A4C-chain cache slots (16AD4 meta slot + 19748 wtable
  slot, VAs 0x10204D370/378 per research-159c4-loop) to stabilize
  the spin triple; identify libswiftCore abort offs via LLDB
  image lookup during a spin run.

## ios-mcp fork deployed (touchlog159 era)
- Fork 52-12/ios-mcp-build branch fix-trollstore-install-
  coexistence (52f3072 + __block fix f206884): CI green
  (run 48227164947), artifact ios-mcp-dylib only.
- DEPLOY LESSON: first fork deb contained ONLY the dylib ->
  dpkg wiped ios-mcp.plist/roothelper/appsync files -> server
  dead (not safe mode; ElleKit had no plist to inject from).
  ldid -S fat dylib was actually FINE (earlier unloadable
  result confounded by missing plist).
- Recovery without ios-mcp: Frida server still alive -> spawn
  /var/jb/bin/sh as root (dev.spawn) -> python3 urllib fetch
  upstream deb from PC :8000 -> dpkg -i --force-downgrade ->
  respring. Scripts: work/m626build/fridarecover2.py.
- Correct fork deploy: sign fork dylib on-device (ldid -S on
  uploaded copy), download_file back, build FULL deb (upstream
  package contents + fork dylib, Version 1.2.8+fork1,
  work/m626build/make_full_deb.py), install_app. VERIFIED:
  TS->ios-mcp install_app -> launch_app OK without Force
  (twice: 158, 159). Device now on ios-mcp 1.2.8+fork1.
  NO OpenCode restart needed for MCP updates (respring drops
  HTTP ~30s, reconnects same URL).
- Debug tools: IMGMAP dump + persistent sampler + gdbsnap.py
  (subagent, touchlog159, 5b1a999); resolve.py/segstats.py/
  dis.py PC tools (5bf9878). IMGMAP confirms FATALIMG
  misattribution (pc=OpenCode+0x2383ebc is beyond its
  0x22d0000 span — imgRanges overlap bug, cosmetic).

## touchlog147 (revert 146 + MANUALBAIL logs)
- Sledded again (1.78M lines, brk cluster at app+0x44f6c8,
  walkCount never trips due interleaved faults). MANUALCHECK only
  reached id=2 builder inits; PR completion not reached in sled runs.
- Best-known remains touchlog144 config (~732 lines). Sled appears
  nondeterministic per launch (execution reaches brk cluster via
  garbage flow on some runs). Handler walk-guard reset logic lets
  interleaved faults reset the counter indefinitely — candidate fix:
  cumulative walk budget per lr (not just consecutive).

## touchlog146-147 (assoc memo + Incomplete returns)
- Assoc NULL memoization (2-fail threshold) + genericMeta returns
  Incomplete pattern buffers instead of fabricated Any (subagent
  research-dependency-retry verdict). Result: brk-sled regression
  (5.7M log lines, DIELOG fallthrough loop at app+0x44f6c8 after
  skipCount exhaustion). touchlog144 remains best-known config.
- Builder faults research (research-builder-value-faults.md):
  ranked #1 pattern-copy cause = canonical-point shift (-8/-16)
  on buffer reuse — 6.2 EE writes at 6.2 canonical (base+16) into
  5.7-sized allocation (base+8), so Kind reads VWT ptr. Our manual
  allocation uses 5.7 geometry (canon=buf+8 value / negW*8 class
  with 6.2 negW=3) — completer writes are canon-relative so should
  land correctly; faults are in runtime-service calls instead.
  _checkGenericRequirements NOT in builder path (conformance only).
- Manual struct init + probe completion (145): never triggered
  (completer faults pre-init); probe attempts storm faults.

## touchlog141-145
- Manual init WORKS when reached (MANUALINIT size=192 + COMPLETE for
  PR once). Completer usually faults before initClassMetadata2
  (GUARDLJ loop in libswiftCore check/assoc region) -> hybrid PR.
- Manual struct init interception added (id=2, ppc basic layout +
  VWT clone publish) + completion attempt on decoder-probe path:
  never triggered (completer faults pre-init; probe storms).
  406 lines, fatal=210. Enum manual layout specced in
  research-ppc-enum-struct-layout.md (single-payload straightforward;
  multi-payload from upstream 5.7) — not yet implemented.
- Remaining: pinpoint completer pre-init fault insn (GUARDLJ pc in
  libswiftCore check/init region) via stage logging inside completer
  call sequence (check->assoc->init already logged; fault is between
  assoc success and init call, likely LDUR [assocMeta-8] on cached
  assoc result from a DIFFERENT wtable tuple). Assoc interposer
  cache keyed by tuple — completer's wtable=[canon+0x58] is OUR
  copied generic arg (witness), conforming=check result; tuple
  differs per canon allocation -> cache misses -> real assoc calls
  with req mapped 0xFF may return pattern metas -> [x2-8] garbage.

## touchlog141-144
- Manual basic-layout init WORKS when reached (MANUALINIT size=192
  for PR, COMPLETE fires) but completer faults before initClass call
  on most attempts (GUARDLJ same-pc loop -> hybrid fallback).
  Assoc req 0x13F mapped to 0xFF (ASSOC13F-RET usable=1).
- Dest-zero OFF (130): 666/685 lines — keep. FP-unwind x19 zero OFF:
  neutral. Walk-guard raise: FAILED (100k loop) -> restored 64.
- Unconditional once-reset at all guards FAILED (351 lines) ->
  onceArmed gate restored (touchlog144 = best-known config:
  ~666-732 lines, walk-guard death at garbage-code pc 0x1884360).
- Disabling Any-subst + KP -2 zeroing (143): FAILED (brk sled,
  5.7M log lines) -> reverted in 144.
- PR signature clean (Protocol req only); relative WT: none;
  dyld SDK spoof: ruled out. ppc layout algorithm documented.

## touchlog135-136
- CompletionFunction completion implemented (ppc path) but pattern
  layout was wrong: packed 4-byte compact pointers (Inst@+0, Comp@+4,
  Flags@+8, Destroy@+0xC, IVar@+0x10, ClassFlags@+0x14, partials@+0x20
  class/+0x10 value) — verified empirically from PR pattern bytes +
  completer sub_101A03F30 entry shape. Fixed offsets (touchlog136).
- Completer still faults inside runtime services (GUARDLJ sig=11
  same-pc loop in libswiftCore checkMetadataState region) -> guarded
  fallback to hybrid/Any. COMPLETE never fires. 707 lines, winctx=0.
  Completer likely needs 6.2 runtime services (checkMetadataState
  semantics/layout-string) that 5.7 lacks; hybrid PR remains best.

## touchlog137-140
- swift_checkMetadataState interposer: completer calls pass (state=0).
  Assoc req 0x13F faults in 5.7 real lookup; mapped to 0xFF ->
  ASSOC13F-RET usable=1. Completer then faults before/at
  initClassMetadata2 (GUARDLJ loop, same pc) -> guarded fallback.
- Manual ppc basic-layout init (touchlog139/140): intercept
  initClassMetadata2 for completion canons (root classes), compute
  layout from completer fieldTypes, skip real init via TLS flag in
  INIT_TRAMP. Never triggered yet (completer faults earlier / probe
  short-circuits). Cache registration moved before completer call.
- PR signature decoded: _PersistentReference<X: SharedReaderKey>,
  1 Protocol requirement (5.7-known kind), NumKeyArgs=2 — signature
  is NOT why builder returns pattern copies (cause elsewhere: EE
  instantiation/CVW path). Relative witness tables: none (823/823
  classic). Dyld SDK spoof: ruled out (no-op on dyld 16.1).
- Hybrid PR completion remains the working path for PR metas.

## touchlog137-138
- swift_checkMetadataState interposer: logs show completer calls pass
  (req=0x13F LayoutComplete|NonBlocking, state=0 returned, metas usable).
  6.2 completer calls: checkMetadataState + getAssociatedTypeWitness +
  initClassMetadata2 ONLY (IDA sub_101A03F30 audit).
- Assoc req 0x13F faults inside 5.7 real lookup; mapped to 0xFF ->
  ASSOC13F-RET usable meta ✓. Completer then faults inside
  initClassMetadata2 internals (same service the builder fails in).
  Manual completion would need reimplementing initClassMetadata2
  (ppc performBasicLayout + superclass copy-down) — deferred.
- Pattern layout corrected to packed 4-byte compact pointers
  (Inst@+0, Comp@+4, Flags@+8, Destroy@+0xC, IVar@+0x10, ClassFlags
  @+0x14, partials@+0x20 class/+0x10 value) — IDA-verified.

## touchlog135 (CompletionFunction completion attempt)
- Implemented ppc-path completion in genericMeta (allocate per
  pattern bounds, headers, args, call completer swiftcc, side-cache).
  Result: COMPLETE never fires; completer/decoder accessors fault
  repeatedly at same pc (GUARDLJ sig=11 xN, guarded) -> fallback.
  300-line launch, dies/spins. Likely completer calls 6.2-only
  runtime entry points (layout-string allocators/CVW) absent in 5.7.
  Needs completer call-site auditing (which symbols it references)
  before retrying; hybrid PR remains the working narrow path.

## Official source discovered: anomalyco/opencode-mobile (2026-12-09)
- Public repo `anomalyco/opencode-mobile`; default branch `dev`
  at 246428c (also tag `ios/v0.528.1`); inspected branch
  `feat/ios-client-core-rs` at a8f4a00 is only 2 commits ahead
  (optional Rust client-core integration, off unless
  USE_CLIENT_CORE_RS=1) + guarded parity tests.
- Source matches installed app shape: SwiftUI + TCA 1.26.2,
  `OpenCodeApp.store` static with WindowAppFeature(AppFeature),
  `@UIApplicationDelegateAdaptor`, `WindowGroup(for:
  SessionWindowTarget.self)`, TranscriptCachePersistence
  prefetch, DrawerKeyboardMonitor.shared touch in init — same
  registration/init region as binary deaths. Project.swift:
  iOS 26.0 minimum, Swift 6 (defaultIsolation .mainActor,
  opaqueTypeErasure), team 5NZ4Q7NXJ4, bundle
  ai.opencode.mobilecode; installed binary is 1.0.2 build 769
  (DTXcode 27.2), source versioning is generated/TestFlight.
- Pairing exact: OpenCodePairingLink decode (JSON {code,urls,
  name?}, opencode/opencode-ios deep links, opencode.ai/pair
  fragment), redeem races all origins concurrently via
  withTaskGroup GET /auth/connect/<code> (.once, 15s, no
  redirects), token -> Basic password, then /api/info URLs
  merged as alternates. NetworkRetry.$policy.withValue is the
  single retry layer (our isolation forwarder targets it).
- Implication: source is now primary reference for launch/
  pairing/network behavior and tests; a from-source iOS16
  rebuild is NOT trivial (208k lines Swift, iOS26 APIs:
  glassEffect/TextRenderer/ContentUnavailableView/.task(id:)/
  @Observable/@Shared/isolation args; deps pinned new).
  Binary-patch path remains primary; source de-risks mapping
  downstream walls (first frame, pairing, SSE, HID).

## touchlog174 (Any-existential initCopy rescue — PASSED the 173 wall)
- libswiftCore+0x3f2298 identified (IDA+capstone+5.7 source):
  OpaqueExistentialBoxBase::initializeWithCopy for `Any`
  (ExistentialMetadataImpl.h:83-102; copyTypeInto = [src+0x18]->
  [dest+0x18]; autda [dynMeta-8] disc 0x2e3f; flags byte VWT+0x52
  bit1 = IsNonInline 0x20000; inline -> VWT+0x10 initCopy blraa
  disc 0xe3ba; outline -> word0 copy + swift_retain @0x3d8de4).
  Siblings: destroy @0x3f2224, initWithTake memcpy @0x3f2338.
- DynMeta=[src+0x18] garbage because clonepatched TaskLocal<Value>
  metas (compat.c:2908 generalized trigger) route Value copies
  through Any witnesses for non-existential Values: Event2 (brk
  0x3f22e0, lr app+0x19a783c TaskLocal.get in func7464) dynMeta =
  accessor return-address code ptr (uninit box+0x28 word); Event1
  (fault 0x3f22e8, lr Concurrency+0x1ff5c) autda "succeeds" to
  VWT=0x74 (fault 0xc6) after KPWALK ok=0.
- Fix (compat.c handler, top of libswiftCore block): exact gates
  pcOff 0x3f22e0/SIGTRAP + 0x3f22e8/SIGSEGV -> handler memcpy
  ValueBuffer words 0..0x18 src->dest (pageMapped-guarded; prologue
  already copied +0x18 meta word; no retain on untrusted word0),
  x0=dest(x19), pc=epilogue core+0x3f2328. Log ANYINITRESCUE.
- One launch (seg114, 395 lines): BOTH rescues fired (Ev1 meta=
  app-static w0=meta-0x30; Ev2 meta=codeptr w0=0), execution
  passed CachedValue init + AppView/WindowRoot/DiagnosticsEvent/
  Interval/WindowAppFeature inits (previously unreachable), then
  GUARDLJ (core+0x3e0a7c, guarded completer/check abandon), then
  touchlog172 BRKHELPER fired FIRST TIME (brk core+0x3e0ff8,
  lr core+0x3ecea0, x0=1 resume -> F3 returns Complete for meta=
  core+0x3f40b0 static), then NEW death: SIGBUS at app+0x19bf0f0
  `STR X22,[X19]` in sub_1019BEDAC (DictionaryStorage.resize
  cleanup in CachedValues storage; X19=core+0x3f40b4 garbage,
  X22=0) -> DIELOG wild/fallthrough. winctx=0 runtimer=0 still.
- Next candidates: (a) exact SIGBUS skip at app+0x19bf0f0 STR
  (pc+=4, X22=0 store-to-garbage; limp); (b) upstream: why
  checkMetadataState meta=core+0x3f40b0 (VWT-as-meta?) and why
  GUARDLJ abandonment corrupts resize self/X19; (c) clonepatch
  VWT signing ([cm-8] verbatim signed Any VWT ptr fails autda at
  heap clone slots) + POD-VWT for TaskLocal clones.

## touchlog175 (STR-skip + guard logging; whack-a-mole flavor)
- Added: exact SIGBUS skip at app+0x19bf0f0 (`STR X22,[X19]` in
  DictionaryStorage resize cleanup sub_1019BEDAC), GUARDLJ log
  x0/x1/x2, BRKHELPER log x0 (meta).
- One launch (669 lines): ANYINIT rescues fire again; STRSKIP did
  NOT fire — flavor shifted to STR at app+0x19bf0b8 (`STR X8,[X25]`,
  lr=core+0x3ecea0 stale, X25=core+0x399ec4, fault sig10). Handler
  walk-tier rescued bf0b8 somehow, then F3 brk core+0x3ecef4 ->
  BRKF3 rescue -> epilogue returns meta=core+0x3f40b0 -> wild PAC
  jump pc=0x20d5... DIELOG fallthrough sig10.
- GUARDLJ logs show guarded faults also at F2298 nullpath
  core+0x3f22f8 (destroy sibling, x2=app meta) and helper entry
  core+0x3e0f1c (x0=0) — guard abandonment is heavy traffic in
  this region; BEDAC X19/X25 slots end up holding core code/return
  addresses (corruption upstream of the STRs, likely FP-unwind
  pops with x0=0/stale MetaResp + longjmp stack effects).
- CheckMetadataState meta=core+0x3f40b0 (in __text range, no
  export) repeatedly: VWT-as-meta or pattern-as-meta from
  completer/genericMeta chain; helper autda disc 0xae86 on
  [meta+0x40] always fails there.
- 176: generalize STR-skip to BEDAC range [0x19bedac,0x19bf11c]
  gated on store base (x19/x25) inside libswiftCore image.

## touchlog176 (generalized STRSKIP fired; frame corruption deeper)
- One launch (650 lines): ANYINIT x2 fire; STRSKIP fired at
  app+0x19bf0f0 (x19=core+0x3f40b4 x25=core+0x399ec4 x22=0), then
  BEDAC epilogue wild-died pc=0 (saved fp/lr slots garbage;
  fp at STR fault = stale F3 fp 0x...3b0, not BEDAC frame fp).
- Root refinement: BRKHELPER gate (SIGTRAP block ~779) is
  PREEMPTED by FP-unwind loop (~641) for SIGTRAP in libswiftCore:
  loop pops to first non-core frame (compat interposer) with
  x0=0, sp=fp+16 -- abandons F3+helper frames, lands mid-
  interposer with wrong sp; MetaResp {x0=0,x1=stale} propagates;
  later BEDAC fp-relative slots (v44@bp-F0, epilogue saves) hold
  core return addresses -> STR faults at varying pcs.
- 177 fix: move BRKHELPER (x0=1 resume at lr) + BRKF3 (pc=
  +0x3ecea4,x1=0) gates to top of libswiftCore handler block
  (before FP-unwind), mirroring ANYINIT placement. Leaf-helper
  resume preserves stack/fp exactly; F3 epilogue returns
  {meta,Complete} cleanly to interposer/completer.

## touchlog177 (BRKHELP2/F3TOP preempt FP-unwind — deeper, still dies in BEDAC sled)
- Gates moved to top of libswiftCore handler block: helper brks
  0x3e0f58/0x3e0ff8 -> x0=1 resume at lr (log BRKHELP2 x0=meta);
  F3 brks 0x3ecef4/0x3ed0c0 -> pc=+0x3ecea4 x1=0 (BRKF3TOP).
- One launch (966 lines raw / seg117 705): ANYINIT x2 fire;
  BRKHELP2 fired TWICE cleanly (meta core+0x3f40b0, then
  core+0x3f40b4=meta+4) — no FP-unwind pop corruption this time.
  Then FATAL core+0x36fb20 (new), app BEDAC loop STRs at
  +0x19bee54/ee68/ee6c with X19=core+0x3f40b4 (STRSKIP x3,
  generalized gate works in loop body too), then handler sled
  through core+0x36fbxx and core+0x477bxx-4781xx (sig5 every
  0x14B) -> wild pc PAC-garbage DIELOG. winctx=0 runtimer=0.
- BEDAC X19 still core+0x3f40b4 even with clean F3 returns:
  corruption source is earlier (self/v44 slot value itself is
  core-static — caller passes swiftself=*storageField where
  storage field was populated from a meta/VWT-area pointer, or
  v6 stack-buffer overflow from PATMETA entry sizes overwrites
  v44@bp-F0). STRSKIP limps stores but loop reads/writes via
  corrupted v7/v11 pointers sled out in core.
- Next: IDA callers of sub_1019BEDAC + entry-arg audit (swiftself
  origin in func7464 family / CachedValues storage field init);
  consider upstream fix at storage-field population site rather
  than more STR skips. Official source (TCA CachedValues in
  swift-dependencies) is the map for this layer.

## CI restored (2026-12-10, macos.yml manual-only)
- Workflow was disabled in GitHub (439256472) + push-trigger spam
  + build.sh rotted vs device build (missing hooks.o entirely,
  no swift libs, no Symbols/UIKit overlays). Fixed: push trigger
  removed (workflow_dispatch only), build.sh +hooks.o +guarded
  -lswiftCore/-lswift_Concurrency/-lc++ +Symbols/UIKit overlay
  attempts (non-fatal), compat.c COMPAT_HAVE_SDK_DECLS guards
  (mincore/dispatch custom decls conflict with 18.5 SDK headers;
  device 16.1 SDK lacks those decls so device path unchanged).
- Run 48486483660 (probe): source-probe PASSED — runner = macOS
  15.8.2, Xcode 16.4, Swift 6.1.2, iOS SDK 18.5 ONLY, no tuist;
  official repo HEAD 05e79f7, Project.swift iOS 26.0. Source
  build on macos-15 impossible (needs Xcode 27/iOS26 SDK);
  even then output is iOS26 app (won't run on 16.1). Binary
  patching remains the path; source is reference map.
- Run 48486762219 (compat): PASSED in 30s, artifact =
  libiOS16Compat (4,080,608B, hooks+latest strings present) +
  Observation/SymbolsCompat/UIKitCompat. SwiftUI overlay still
  device-only (16.1 SDK). Runner = parallel compile check;
  device build/install/launch remains authoritative.
  Runner 16.5 SDK download wired (Theos iPhoneOS16.5.sdk.tar.xz,
  IPHONEOS_SDK override in build.sh; no COMPAT_HAVE_SDK_DECLS with
  16.x SDK): run 48488229896 PASSED with SDK download (1m23s);
  SwiftUI overlay still skipped on runner even with 16.5 SDK.

## touchlog178-180 (singleton correction unreachable; beginAccess sled)
- 178: singleton interposer added but NOT bound (patch.py lacked
  _swift_getSingletonMetadata in SHIM_SYMBOLS) -> zero logs,
  behavior unchanged (BEDAC STR flavor). Also 56 target was wrong.
- 179: bound via patch.py (rebound 418->419); exact-token match;
  FP-pop fp/lr/x1=0xFF fix; GUARDLJ exact-site exemption +
  re-entrancy guard. Launch: BRKHELP2 fires, execution past
  BEDAC into destroy/beginAccess sled core+0x3d76b8/bc (helper
  between _swift_stdlib_getDefaultErrorCode@0x3d7600 and
  swift_beginAccess@0x3d78a4; lr=beginAccess+0x54), walkbudget
  DIELOG. SINGLETONCV still zero (token/meta gating).
- 180: substring singleton scan + always-log-if-matched;
  swift_beginAccess logging interposer (rebound 420). BEGINACCESS
  fires: storage-field accesses show word0 transitioning
  core-singleton (0x1f7139a20) -> heap ptr normally; only 10
  logs/process before sled. SINGLETONCV STILL zero -> descriptor
  name extraction or r.meta null; 181 = log-all singleton calls.
- TCA research (subagent, verified vs IDA): CachedValues class
  lock@+0x10 cached@+0x18 (Dictionary 1-word); CacheKey 56B,
  CachedValue 64B separate tail arrays (bitmap|keys|values);
  allocate(scale:) sizes tail from Key/Value meta VWT sizes --
  pattern sizes (8/32) truncate allocation + misplace valuesAddr
  (heap corruption primary). Guard audit: decJmpPtr stacking OK;
  onceGuardDepth unstacked at 25/26 sites (only tryWalk saves);
  FP-pop x19/x20 pf-restore verified correct by local analysis
  (audit's f-frame claim wrong); GUARDLJ preempts exact rescues
  (fixed 179 exemption).

## touchlog198-204 (DS meta manual; death moves downstream)
- 187-188: pacda signing proven (.inst 0xDAC10928); signed all
  clone-site VWTs. Builder/accessor DS instantiation traps
  dispatch_once (sig6) even as first touch -> abandoned for
  manual construction.
- 198: manual _DictionaryStorage<CacheKey,CachedValue> meta in
  v1 interposer (kind=0 class, fabricated VWT stride/size 56
  signed, Data=DS desc signed disc ae86, flags copied from core
  archetype pattern, InstanceSize 56, args +0x50/+0x58/+0x60):
  V1TRES src=dsinst, allocate() fb20 auth PASSES. Death moves to
  completer null-arg checkState (HELPERNULL/F3NULL rescues 199).
- 199: HELPERNULL (3e0f1c x0=0 -> w0=0 @3e1058) + F3NULL
  (3eceac x20=0 -> {NULL,Abstract} via epilogue 3ed214) fire;
  fb3c/fb8c stride overrides 56/64.
- 200: ALLOCNULLRESCUE fabricated Key(56)/Value(64) metas at
  allocate entry loads (fafc/fb50) for completer-canon NULL args.
  DS allocate fully clean in seg150. Death: BridgeStorage copy
  sled core+0x39a990 (src garbage from undersized allocs of
  OTHER dict types via Any-fallback strides).
- 201-204: BridgeStorage epilogue rescues (dest untouched);
  loop-exit via saved-slot=1 (do-while post-decrement at
  core+0x3caa08; slot=0 wraps to -1 forever -- 203 lesson).
  Loop exits cleanly in 204; death moves to UTF-8 decode sled
  core+0x20f3cc (corrupted String storage ptr, samepc DIELOG).
- 205: STRRESCUE (index=count -> loop exit @20f3c0).
- 198-205 results: manual DS meta works (allocate auth passes);
  completer null-arg chain rescued (HELPERNULL/F3NULL 199,
  ALLOCNULL fabricated metas 200); DS allocate fully clean.
  BridgeStorage copy loop (201-204: epilogue rescues + saved-slot
  counter=1 exit) and UTF-8 decode sled (205: STRRESCUE exit)
  both from heap corruption by undersized allocations of OTHER
  dict/array types (Any-fallback strides 32). Death in 205 at
  String sled core+0x205664 on packed-garbage storage.
- 206: allocObject/task_alloc pad floor 128 -> 4096.

## touchlog205-213 (downstream sleds; DS solved, corruption persists)
- 205: UTF-8 decode rescue (index=count exit). Death moves to
  SipHash loop core+0x205664 on garbage input ptr.
- 206: alloc padding 4096 (no outcome change; wrong OFFSETS within
  allocations, not just overflow, are the corruption source).
- 207: HASHRESCUE (x0=x8 end-of-input at SipHash loop exit).
- 208: checkState owned-meta short-circuit (no builder re-entry
  for compat canons). Death: malloc-abort sig6 fallthrough.
- 209: ROOT systemic fix -- decoder BoundGeneric now passes
  (meta,witness) pairs (flat form mis-instantiated every
  multi-param generic: Dictionary/Array metas with wrong args ->
  wrong strides -> pervasive heap corruption). dec-acc CRASH
  extinct after; src=any extinct in last 5 segs (subagent audit).
- 210: MALLOCABORTRESCUE (abort -> deallocObject epilogue pop).
- 211: manual Dictionary<K,V> meta from decoder-stashed args in
  v1 fallback (never fired -- decoder pairs fix made it moot;
  DS path still manual via DSINST).
- 212: ABORTPOPRESCUE (fallback pop to first libswiftCore frame).
- 213: hybridize() re-enabled scoped to allocObject PATMETA path
  (flag-gated; HYB logs firing, szf correction applied). Death
  still downstream heap-corruption sleds (ret-to-stack sig10
  samepc in seg167) -- remaining wrong-stride allocations are
  from completer/pattern paths not yet covered (PATMETA
  vwtsz=8 allocs now hybridized but template witnesses/sizes
  still representative-wrong for some concrete types).
- Runner: green every touchlog (~1 min, 16.5 SDK downloaded);
  205 run queued >10min (macOS arm64 capacity), others pass.
- winctx still 0; pairing still downstream. Next: analyze
  remaining PATMETA types (off=1cf6c54 TaskLocal<DependencyValues>
  pattern size32 every launch) -- manual meta for that record
  analogous to DSINST (16B struct, cachedValues+storage fields).

## touchlog214-219 (pattern layout solved; deep init reached)
- 214: clonepatch extended to 1cf6c54 (V1TRES now src=clonepatch
  kind303 usable=1 every launch).
- Spawn-gate Frida dumps (x2, killed suspended): static pattern
  layout ground truth: [pat-8]=shared placeholder VWT (size8),
  pat+8=Superclass signed ptr (NOT flags: (>>21)&0x7FF=0x7b4 =
  addr bits of 0x1f680acc8), pat+0=metaclass ISA ptr (->pat-0x50
  buffer = metaclass object), per-type desc ptr at pat-0x30,
  Description at pat+0x40, Flags@+0x28=2, ClassSize@+0x38.
  Full writeup: work/notes/research-pattern-layout.md.
- 215: static hybridize (memcpy from pvwt) WRONG (pvwt=metaclass,
  flags garbage). Downstream sled persists.
- 216/216b: static hybrid rebuilt per research: meta=buf+24
  (layoutString NULL@-24), body memcpy pattern ClassSize bytes,
  Kind=0 (Class), VWT clone from [pat-8] placeholder UNPATCHED
  (size8; classes use Bo), flags &= 0x00FF00FF, destroy verbatim
  [pat-16], heap-kind extraction validated to enum set else 0x200,
  HYB log prints installed kind. Deaths: 212 FATAL -> ~12.
- 217: hybridize heap branch malloc_usable_size(interior decoder
  buffer) -> sig6 abort (17 historical deaths, DiagnosticsRecorder
  ManagedBuffer<State> pat, caller app+0x4b0024). Removed; page-
  bounded sizing. hybridFromCanonical also uses it (dead code now).
- 218: STRNULLRESCUE: StringObject.getSharedUTF8Start
  (core+0x2236fc ldr [x0,#0x18]) / sharedUTF8 entry (+0x223714)
  on NULL -> empty-string start. (Flavor A: BOX retain GUARDLJ ->
  NULL String; rescue armed, race-dependent firing.)
- 219: destroy-dispatch hardening in static hybrid: noop
  ivarDestroyer @meta+0x48 when pattern word null (pc=0 destroy
  call during recorder init), noop VWT-destroy/[meta-16] fallbacks.
- seg172 (219): PATMETA 34, singletons through OpenCodeSession/
  ClientToolCall/ClientToolsEvent/Delegate/Action; Diagnostics-
  Recorder pat converted kind200 vwtsz256. Death: KP-walker thread
  (sp 0x16f51b) looping core+0x41dxxx/0x47cc8c/libobjc+0x1c20 on
  garbage (x0 = log-text fragments), KP getAt valSz=8. Analysis
  subagent running. winctx still 0.
- Runner green every touchlog (manual dispatch only).

## touchlog220-224 (deep init; KP computed getter + lock spin)
- 220: heap hybridize() layout fixed to buf+24 (destroy verbatim
  [pat-16]/template-VWT fallback; was [meta-16]=NULL -> pc=0
  destroy calls). PC0RESCUE handler backstop (sig11 pc=0 ->
  pc:=lr) + guardExact exemptions (pc0 + STRNULL sites).
  seg173: app ALIVE frontmost ~15-30s (black screen), PATMETA34.
- 221: KP computed getter flattened {base++args} struct as x0.
  Still faults (memoized cached-bad).
- 222: BV ABI per source Getter=(CurValue,args,Int): x0/x1 =
  CurValue words by value, x2=args, x3=size. seg175: process
  alive spinning (52 SAMP stacks, bgbeat), home screen visible.
- 223: BV x4=valueMeta, x5=valueVWT (getter forwards x3/x4 to
  impl D470 as Metadata/Witness-ish stack args). Still faults.
- 224: PC0RESCUE generalized to any mapped lr (app-side null
  fn calls during init, seg176 flavor C). seg177: 1644 lines,
  PATMETA34, then lock-spin (os_unfair_lock ulock loop in
  platform+0x898/0x23bc frames <- dispatch <- app Shared getter
  sub_101A0FFC4/+0x1a14ee8 SharedKey): GUARDLJ abandon inside
  NSLock-held region (objc lock at a11+16 / LDP [x25,#0x18])
  leaves lock held forever. Root fix = computed getter ABI
  (walker call-site hunt subagent running; real walker impl at
  core+0x24e2d4, getter load body+12).
- Getter ground truth: sub_10199B3A4 entry `ldp x9,x10,[x0]`
  unpacks [x0+0..56] (storage-object fields via x0=object word
  by value), forwards x1..x4 to sub_10199D470.
- Death flavors race per launch: A BOX/UTF8, C recorder libobjc
  garbage receiver (same selector x1=0x19be5eca2), KP tail,
  lock spin. All downstream of GUARDLJ abandons in init/KP.

## touchlog225-228 (walker ABI settled; ANYINIT/ASSIGN rescues)
- Walker-ABI subagent (spawn-gate dumps of core+0x24e2d4 chain):
  real chain getAtKeyPath(+0x179770) -> stub +0x3c7a44 ->
  +0x3808f0 -> dispatcher +0x174e78 -> apply +0x175550 call site
  core+0x175900. ABI: x8=sret, x0=CurValue PTR (always ptr),
  x1=argData, x2=argSize, x3-x7 unset. Getter loader disc 0x6f72,
  blraa disc 0x4a7e. Component getter -> thunk app+0x199b40c
  (marshals arg-tail meta/wit + Cur words into B3A4/D470).
- 225 (B3A4-direct ABI) built but DISCARDED uninstalled (wrong
  for thunk entry). 226: walker ABI restored (kpCallGetter
  x0=curPtr) + padded sret (>=256B; D470 sizes writes by assoc
  Value meta, may exceed placeholder VWT size 8) + removed
  gr0 copy-back (result always via x8).
- KP computed still faults: inside D470, initializeWithCopy
  with garbage dynMeta (dict existential words). Fault sites:
  core+0x3f22e8 (ldrb [vwt+0x52], vwt garbage) and +0x3f22f8
  (null-VWT path ldrb [x8], x8=0x52 trap).
- 227: ANYINITRESCUE extended to +0x3f22f8 (+guardExact). Fires.
- 228: ASSIGNRESCUE for assignWithCopy sibling null-VWT trap at
  core+0x3f2274 (pc:=lr skip; src reg overwritten so memcpy
  impossible) + guardExact. Fires 2x in seg181.
- seg180 (227): reached KP tail again (1831 lines) but computed
  KP still ok=-2 x17 -> next fault assign trap (now rescued);
  seg181 (228) died recorder-flavor early (race). GUARDLJ census
  + DependencyValues-pair-garbage subagents running.
- Runner green every touchlog.

## touchlog229 (census batch; seg182 spins alive)
- GUARDLJ census (union touches228, 2345 records): top active =
  BEDAC adac sig5 (INIT x58, CachedValue), core+0x3f2258 (x73
  TAIL), core+0x3da11c (x75, tier existed unguarded), wild sig10.
  Pair-garbage subagent: DependencyValues pair itself VALID
  (empty-dict singleton -> miss path); garbage dynMeta from
  abandoned sibling TaskLocal inits (UUID/FailureObserver) whose
  clonepatch-Any copies poison defaultValue fields.
- 229 batch: BEDAC guardExact pattern (sig5 pc&0xfff=0xdac x0=1
  lr=pc-0x77c) + probe generalized to clone bases; +0x3f2258
  skip-assign rescue (+guardExact); +0x3da11c guardExact (tier
  exists); RETRY substitutes decStash real meta over Any;
  G0 salvage extended to TaskLocal-init lrs 199da28/199dbb0 +
  zero defaultValue field (obj+[meta+0x58], size=VWT clamp 64);
  ANYINITRESCUE sanitises dest dynMeta -> Any when unusable.
- seg182: BEDACENTRY fired, process ALIVE spinning (55 SAMP
  stacks, bgbeat) until killed; spin analysis subagent running.
  KP computed still not ok=1 in sampled launches.

## touchlog230-233 (handler wedge + lock-spin fixes)
- seg182 spin root (subagent): handler wedged in ASSIGN block
  imgLookup/strstr loop on pc=0 (compiler-merged inlined loops),
  before PC0RESCUE. seg183 same wedge elsewhere in handler.
- 230: PC0 block moved FIRST among tiers; pc!=0 guards on
  STRNULL/ASSIGN; fixed ASSIGN condition precedence (null deref).
- 231: imgLookup __attribute__((noinline)) + count clamp [0,160]
  + name pageMapped validation in imgNameContains. Wedge fixed
  (seg184 PC0x7, PATMETA34).
- Lock spin (seg180/184 flavor): GUARDLJ abandon inside Shared
  getter (NSLock held) -> ulock park.
- 232: exempt kpGetterPhase faults from abandon (SEGV/TRAP) so
  unlock executes. REGRESSION: stale kpGetterPhase=1 after abandon
  exempted later sig6 malloc abort -> fallthrough (seg185/186
  early deaths, AppLog swift_release_x20 chain).
- 233: clear kpGetterPhase on tryWalk abandon path + gate
  exemption to SIGSEGV/SIGTRAP. seg187: PATMETA27, KP ok=-2 x9
  still (getter faults analyzed by subagent), no spin.

## touchlog234 (KP computed SOLVED; seg191 deepest)
- seg187 analysis: all 7 KP abandons = SIGBUS at core+0x3d89c0
  (swift_release+0x14, lr Concurrency+0x4d284) during getter;
  exemptions gated SEGV/TRAP only -> abandon. Seg186 same fault
  resumed generically -> ok=1.
- 234: SIGBUS added to guardExact gate + kpGetterPhase
  exemption + exact-list 0x3d89c0; dealloc tier leaks (pc:=lr)
  instead of epilogue-free (double-free abort chain); GUARDLJ
  now logs ph= (kpGetterPhase). DEALLOCLEAK fires.
- seg191 (234): **KPWALK ok=1 x16, ok=-2 x0** — computed KP
  SOLVED. PATMETA 37, singletons through Delegate. Death:
  sig10 ret-to-task_alloc sled (pc=0x102908920) after x32
  sig10 core+0x3d89c0 faults + pc=0 blr-null in
  compat_releaseGuarded (GOT x22 corruption from rescue pops;
  PC0-safe). Tail analysis subagent running.
- Handler wedge (seg182/183): fixed by 230/231 (noinline
  imgLookup). Lock spin: mitigated by 232/233 + SIGBUS resume.

## touchlog235 (dealloc FP-pop leak; seg194 KP ok)
- seg191 tail (subagent): DEALLOCLEAK pc:=lr resumed with deep
  sp -> epilogue pair-rotated pop -> sled (pc=old x21). Correct
  leak = FP-pop fallthrough (pop dealloc frames to app caller).
- 235: dealloc tier logs DEALLOCLEAK then falls through to
  FP-unwind tier; retain/releaseGuarded reload-check fn!=NULL
  before blr (x22 GOT corruption -> blr 0 class).
- seg194 (235 deep sample): PATMETA30, KP ok=1 x9 ok=-2 x0
  (KP still solved), DEALLOCLEAK x1, death sig10 sled
  pc=0x14de8be58 (valid fp variant). Tail subagent running.
  Early-race flavor (PATMETA3 malloc abort) still ~50% of launches.

## touchlog236 (validated FP-pop dealloc; seg196 silent death)
- seg194 tail (subagent): 235 fallthrough was NO-OP (goto
  notWalker skips FP tier; generic pc:=lr re-sleds via compat
  epilogue pair-pop). Same for seg191.
- 236: DEALLOCLEAK tier does its own validated FP-pop (walk
  [fp]/[fp+8], land first OpenCode return, x0=0 x1=0xFF,
  x19/x20 from pf slots) + retain/release fn reload checks.
- seg196 (deep): PATMETA32, KP ok=1 x13 ok=-2 x0, last line
  KPWALK ok=1 then SILENT death (no DIELOG/crash log) —
  suspect handler re-entry _exit(42). Audit subagent running.
- KP computed remains SOLVED across 234-236 deep launches.

## touchlog237 (handler hardening; seg197 deep sled variant)
- Silent-death audit: pre-first-write window at guardExact
  strstr (unvalidated name deref) + global decInHandler
  cross-thread false exits + sampler nesting.
- 237: decInHandler -> __thread + decNest bounded nested
  resume (pc:=lr, cap 8, NESTEDDIE then exit); guardExact uses
  imgNameContains (pageMapped-validated); BEDAC sp1 stores
  pageMapped-guarded; G0 memset range-checked; sampler skips
  while decInHandler. decNest reset on clean entry.
- seg197 (deep): PATMETA37, KP ok=1 x15 ok=-2 x0, NESTEDDIE 0
  (no silent exit), death sig10 sled pc=0x108a44370
  (fp=compat data page). Pop-mechanism subagent running.

## touchlog238 (generic-tail compat-lr refusal)
- seg197 mechanism (subagent): DEALLOCLEAK FP-pop found no app
  frame -> fallthrough -> goto notWalker skips FP tier ->
  generic pc:=lr into compat epilogue (deep sp) -> pair-rotated
  pop -> sled. Second fault core+0x3d8c88 same generic resume.
- 238: generic tail refuses pc:=lr when lr in libiOS16Compat:
  validated FP-pop to app caller instead; pop failure -> die
  (no sled loop). KP remains solved (seg198-200 early samples;
  deep sample pending census).
- Early-flavor deaths (PATMETA<=6, AppLog release/malloc abort)
  now ~50-70% of launches: census subagent running (segs185-200).

## touchlog239 (SIGABRT rescue ungated; seg203 loop flavor)
- Census verdict: sig6 aborts unguarded fall to die: because
  rescue block sat inside `sig != SIGABRT` gate. Flavor (b)
  DEALLOCLEAK pop fails on T2 broken fp chains.
- 239: gate includes SIGABRT; abort fallback lands at first APP
  frame (not first core frame = getCache unreachable wrapper);
  fakeKVmeta destroy -> kvNoopDestroy (inline DS values must not
  swift_deallocObject; manual DS object destroy unchanged).
- Samples seg201-205: early flavors dominate (0/5 deep).
  seg203/205 deterministic loop: sig11 x500 at core+0x3d87xx
  (swift_allocBox region) lr +0x413654, pairbudget DIELOG.
  Loop subagent running (fakeKV interaction suspect).
- Runner: green every touchlog (~1 min, 16.5 SDK downloaded);
  SwiftUI overlay still device-only.

## touchlog198-200 (manual DS meta works; death moves downstream)
- 198: pacda signing verified (__inst 0xDAC10928 = pacda x8,x9,
  ref-assembled arm64e). Signed cloned VWTs at all clone sites.
  Manual _DictionaryStorage<CacheKey,CachedValue> meta built in
  v1 interposer (kind=0, VWT clone stride/size 56 signed, Data =
  DS desc signed disc ae86, flags region copied from core
  archetype pattern, InstanceSize 56 @+0x30, args +0x50/+0x58/
  +0x60): V1TRES src=dsinst, allocate() fb20 auth PASSES first
  time (no brk). Builder/accessor instantiation abandoned
  (dispatch_once recursion trap in dsGen/dsAcc even as first
  touch; decoder/real attempts also trap/lock token).
- 199: HELPERNULLRESCUE (checkState helper x0=0 -> w0=0 @3e1058)
  + F3NULLRESCUE (x20=0 -> {NULL,Abstract} via epilogue 3ed214)
  fire; fb3c/fb8c stride overrides 56/64. Progress to completer
  null-arg allocate faults.
- 200: ALLOCNULLRESCUE substitutes fabricated Key(56)/Value(64)
  metas at allocate entry loads (fafc/fb50) when completer canon
  args are NULL; retries in place. DS allocate fully working
  (no fb20/fb74 brks, no ldr rescues in seg150). Death moved
  downstream: BridgeStorage copy sled at core+0x39a990 family
  (ldp [x1] with x1=small/garbage src from undersized allocations
  of OTHER dictionary types via Any-fallback strides) ->
  samepc DIELOG. Decoder accessors now mostly complete
  (dec-accdone frequent; INSTRESCUE prologue skips helping).
- Runner: manual-only, 16.5 SDK download works, every touchlog
  green (~1 min); SwiftUI overlay still device-only.
- 201: BridgeStorage variant epilogue rescues (39a944/97c/9ac/
  9f0 families: x1 unmapped -> return dest untouched).

## touchlog240 (stale kpGetterPhase loop fixed)
- seg203 root (subagent): kpGetterPhase never cleared on walk
  SUCCESS -> post-walk release fault wrongly GUARDLJ-exempt ->
  FP-pop resume -> conformsToProtocol helpers loop on garbage
  type=0x43000002 via pc+=4 -> pairbudget. fakeKV exonerated;
  sites are core+0x4137xx/4139xx (conforms), not allocBox.
- 240: clear kpGetterPhase on tryWalk success path.
- seg206 (deep): PATMETA30, KP ok=1 x10 ok=-2 x0 (KP intact),
  no pairbudget loop; tail = repeated GUARDLJ platform+0x1930
  ph=0 with sp decreasing (retry recursion) then silent end.
  Tail subagent running.

## touchlog242 (pad validation; seg206/208 dangling pads)
- platform+0x1930 identified (spawn-gate dump): _longjmp+0x48
  `ldr xzr,[x12]` — x12 = decoded sp from sigjmp_buf; fault =
  decJmpPtr dangling at dead stack pad (guard site exited
  without restore / nested abandon skipped outer restores).
  x1=sig (6/11), x4=snprintf residue. Not a lock function.
- 242: pre-longjmp validation (decode buf sp/lr/fp via tpidrro
  key, require mapped sp/fp + compat-image lr + savemask<=1;
  else BADPAD + fall through to tiers). seg208: BADPAD x7
  (pads detected dangling), process wedged early (killed).
- Dangling-pad audit subagent running (~25 guard sites).
- Maps persisted: library-map.md (939 missing symbols, 545
  weak-null), subsystem-map.md, env-map.md.

## touchlog241 (GUARDLJ cap + pop validation)
- seg206 tail root: DEALLOCLEAK pop lands mid-destroy (x20
  restored garbage) -> State/_SharedKeyDefault completer
  recursion x64 (sp -0x1610/level) -> silent cap death.
- 241: per-pc GUARDLJ cap (3 abandons/pc -> fall through to
  FATAL/DIELOG, no silent stack exhaustion); DEALLOCLEAK +
  generic-tail pops validate restored x19/x20 (large-unmapped
  rejected, keep walking).
- seg207 (deep): PATMETA30, KP ok=1 x9; platform+0x1930
  GUARDLJ x3 -> FATAL same pc -> DIELOG fallthrough (visible).
  Platform-fault ID subagent running (spawn-gate dump).
- Maps landed: work/notes/subsystem-map.md (FP-1 delegateClass
  top unknown; DI limping; missing shims Speech/CLLocation/
  ActivityKit/WidgetKit/ForEach.create; PlugIns stripped) +
  env-map.md (SpringBoard-attach watchdog, touch ladder ships
  ungated, 4096 alloc floor jetsam risk, touches.log unbounded).

## touchlog242-254 (pad validation/stack saga)
- 242: pre-longjmp pad validation (decode via tpidrro key).
  platform+0x1930 = _longjmp+0x48 ldr xzr,[x12] on dead pads.
- 243: decline reset + saved-depth abandon (call_accessor/
  guarded_generic_meta inverted sites).
- 244: generation pad-stack all 27 sites + handler truncation
  walk (validate decode, land compat lr).
- 245: BADPAD2 diagnostics (write() spliced out by fix245c,
  restored 253). Fresh pads: spd decode OK, lrd garbage.
- 246: decline -> die (deep launches died at BADPAD early
  stage instead). 247: ABANDON diag. 248: released-ptr
  tracking (RELSKIP fires x16/launch early) + KP (rootM,valM)
  memo. 249: cap only invalid-pad declines (valid landings
  unlimited; BOX-retain accumulations were false-capped).
- 250: same-pc>8 FP-pop break in intra pc+=4 branch
  (conforms retry loop). 251: decline fallthrough restored
  (die-at-decline killed deep launches seg219-223).
- 252: ABANDON diag + utf8 normalize (CRLF accident fixed).
- 253: BADPAD2 write restored. 254: multi-mask lr trial
  (PAC residue bits 36-47). seg227 deep: PATMETA36 KP ok
  x18, death sled pc=stack 0x16b397bfd. Tail subagent.
- Early RCA (248-250 segs): RELSKIP clusters = many distinct
  ptrs each double-released after tier resumes; BADPAD lines
  are declines at compat+0xde34 (retainGuarded) faults.

## touchlog255 (generic validated pop + Tier G whitelist)
- seg227 sled root: generic pc:=lr into APP epilogue (0x18f84)
  with deep sp -> pair-rotated pop -> stack sled. Tier G also
  seeded sled x20 via locals misread as saved regs.
- 255: generic tail validated FP-pop when fp>sp+0x10 (pop to
  slr frame, 241-validated restores; fallback raw resume);
  Tier G restricted to lrOff {1a101e0,1a1044c}.
- seg228 (deep): PATMETA37, KP ok, NO sled � death walk
  DIELOG in caulk-misattributed garbage pc. Caulk subagent.
- 242-254 recap: pad validation (242), decline reset (243),
  pad-stack all sites (244), BADPAD2 diag (245, write() lost
  in splice, restored 253), decline->die (246, reverted 251
  fallthrough: die-at-decline killed deep launches),
  ABANDON diag (252), saved-depth (243), cap-invalid-only
  (249), conforms loop pop-break (250), release tracking +
  KP memo2 (248), SIGABRT ungated + fakeKV noop (239).

## touchlog255-257 (pop validation; seg232 longest)
- seg228 caulk death = handler pc+4 sled on DSC data ptr
  misattributed to caulk inflated slot (segSize==0 fallback).
- 255: generic validated pop (fp>sp) + Tier G lrOff whitelist
  {1a101e0,1a1044c}. 256: fetch-fault FP-pop-or-die (intra
  branch) + TierG x22!=0 + imgSegSize 16MB clamp. 257:
  fetch-fault pop-or-die at generic tail (pc==lr sleds).
- seg232 (257 deep): PATMETA37, KP ok x19, longest seg yet
  (2396 lines); death pairbudget loop at core+0x3a5f1c/
  5fd8/6060 x76ea. Dealloc-loop subagent running.
- CRLF accident (252) normalized; compat.c now UTF-8/LF.

## touchlog258 (helper generalized rescue)
- seg232 loop root: isCanonicalStaticallySpecializedGeneric-\
  Metadata helper faults on garbage x0 (stale stack word from
  TierG pops); handler pc+4 skips -> A/B 2-cycle -> pairbudget.
- 258: HELPERBADRESCUE (x0 unmapped nonzero at helper sites
  f1c/fd8/ffc/1060 -> x0=1 canonical lie, pc:=lr); GEN278
  substitute-Any-retry at +0x39f278; BRKHELP2 gates +3e1030/
  +3ed354. seg233 deep died wild pc=0x3 (witness fn=3).

## touchlog259 (RELLEAK; view-model inits reached)
- seg235 root: DebugReplaceableView._erasing fault on cloned
  meta [meta-8] VWT garbage -> body half-init -> PC0 fabricates
  -> DEALLOCLEAK -> final release fault unrescued. Real view
  construction (AppView/WindowRoot INITB) on main thread.
- 259: RELLEAK at swift_release sites 3d89ac/3d89c0 (x0
  unmapped -> pc:=lr x0=0 leak-return, bounded 24).
- seg236: PATMETA10, INITB ComposerAutocompleteState (27f) +
  SharedLocation � view-model layer reached; died after.
  winctx still 0. Resampling.

## touchlog258-260 (helper rescue; kp-unmapped -2)
- seg232 loop root: isCanonicalStaticallySpecializedGeneric-
  Metadata helper loads on garbage x0 (stale TierG-pop word);
  handler pc+4 skips -> A/B 2-cycle -> pairbudget.
- 258: HELPERBADRESCUE (helper sites f1c/fd8/ffc/1060, x0
  unmapped -> x0=1 canonical lie pc:=lr) + GEN278 substitute-
  retry at 39f278 + BRKHELP2 gates (+3e1030/+3ed354).
- seg235: real view construction (AppView/WindowRoot INITB,
  DebugReplaceableView._erasing fault on cloned meta VWT).
- 259: RELLEAK at swift_release 3d89ac/3d89c0 (x0 unmapped
  -> pc:=lr leak). seg236: view-model INITBs reached
  (ComposerAutocompleteState/SharedLocation). seg237 deep
  died KP-garbage -> real-walker crash chain.
- 260: KP garbage/unmapped/bad-size/isa -> -2 zeroed result
  (no real-walker fallback). seg238-240 mid deaths PATMETA10
  STRNULL -> wild-pc; RCA subagent running.

## touchlog261-266 (pop validation; KP -2 tradeoff)
- 261: wild-pc FP-pop-or-die at DIELOG site. 262: pop even
  when lr mapped (stack garbage). 263: STRNULL FP-pop to app
  (skip corrupted sharedUTF8 epilogue) � seg247 survived
  STRNULL, seg248 longest (2526 lines) wedged at SceneWindow
  getKeyPath ABORTPOP.
- 264: resetOnceTokens on ABORTPOP + inKeyPathHook SIGABRT
  exemption. 265: ABORTPOP in hook -> die (wedge containment).
- 266: ANYINIT during KP getter -> longjmp abandon (KP -2 +
  memo2) instead of epilogue-resume lock-park. Tradeoff:
  subscript KP now -2 (zeroed) not ok=1. seg252 deep reached
  Shared getter wild fault; seg253 mid core+140a5c.
  Wedges converted to clean DIELOGs; deep rate ~1/3.

## touchlog267-284 (pads/KP cache/clone-insert/FFC4)
- 267: pad overflow 256 + completer dep capture + in-flight.
- 268: guarded+cached getKeyPath (SceneWindow abandon). 269:
  allocObject meta=0 -> Any. 270: identity pad pop (deep-rate
  regression fix, verified A/B vs 267). 271: abandon returns
  template kp clone not NULL.
- 272-275: clone-bail epilogue + insert exact sites (generic
  restore wrong-slot, gated off in getter 278) + destroy-tail
  BIN_PATCHES (b->epilogue, nop bls 718/81c/940/950/f60).
- 276-282: INSERTPOP validated pop to insert caller (slot is
  tail-called; mid-insert resume corrupts epilogue sp).
- 283/284: FFC4 Shared-getter: TierG pop + intra-skip stale
  blr x9 (seg276 RCA) -> FFC4SKIP resume at destroy tail
  (pcOff+0x14), frame intact. Verified: seg281 FFC4SKIPx2+
  INSERTPOP deep alive; seg283 deep alive bgbeat-only (main
  parked post-pop, lock suspect). winctx still 0.
- Remaining: main-thread park after INSERTPOP/FFC4SKIP-class
  rescues (once-token/lock held), State completer cycle,
  SceneWindow fabrication (template clone unverified deep).

## touchlog285 (reset-on-pop)
- compat_resetOnceTokens() added to INSERTPOP + FFC4SKIP
  handlers (seg283 SAMP RCA: completer->lookup->checkState
  cycle, Lazy swift_once token left in-progress by pops).
- Seg285: longest segment (2398 lines, PATMETA38,
  FFC4SKIPx2) died walkbudget at platform+0x8cc
  (skip=7302, FATAL budget 500 exhausted). Seg286 deep
  (1268 lines, FFC4SKIPx2+INSERTPOP) died after ABANDON
  top=1 landing. KPABANDON/SceneWindow still unreached
  in 285 samples (deaths upstream). winctx still 0.
- Next: walkbudget/abandon-landing analysis (subagent).

## touchlog286 (PLATSLED + pad sites)
- Platform diag-brk sled (ulock_diag stubs plat+0x6068-6314,
  0x8c8/8cc udf pad) and _longjmp region faults now
  DIELOG-die immediately (PLATSLED) instead of 301-cycle
  pc+4 fallthrough loops (seg285 walkbudget RCA).
  Verified seg290: instant clean death at plat+0x608c.
- DecPad.site (push return addr) logged in ABANDON:
  seg289 depth-1 abandon site = _resolve_record_direct
  (compat+0x125b0, after bl call_accessor) -> silent
  wedge post-landing. Seg290 sites diverse (compat
  0x102af8xxx/0x102b07xxx, app 0x101b97xxx).
- Underlying: metadata-cache os_unfair_lock held by
  abandoned completer frames -> ulock_diag recursive-lock
  sled. Token reset doesn't unlock it. Open problem.
- winctx still 0; KPABANDON/SceneWindow unreached.

## touchlog287-288 (neg memo/cap/PLATSLED regs)
- 287: call_accessor negative memo (desc,acc,a0,a1,nargs
  ring32), per-pc abandon cap made real (cntA<=3 gates
  pad-walk + legacy landing), core+0x3b4ae8
  (UnicodeScalarView Ma) guardExact-exempt.
- 288: PLATSLED log x0/x1/lockword: x0=0x103 diag code,
  x1=0 (lock ptr NOT in x0 at stub brk). Seg292/293
  deep deaths both PLATSLED off=608c lr=plat+0x898.
- Root: metadata-cache os_unfair_lock held across
  completer abandons -> ulock_diag recursive-lock sled.
  Unlock-resume design pending (platform disasm subagent:<br>  wrapper plat+0x780 + stub cluster plat+0x6068 from
  libsystem_platform_7000.bin). winctx still 0.

## touchlog289-290 (PLATUNLOCK)
- 289: recursive-lock diag stub force-acquire (CAS loop
  ->desired) + ulock_wake(0x01000001) + resume plat+0x7cc.
  Seg294 looped 24x (wrapper CAS needs word==0).
- 290: CAS word->0 instead; wrapper CASes itself in.
  Verified seg295/296: PLATUNLOCK x1 each, no loop �
  but completer then parks deterministically acquiring
  a SECOND unfair lock (SAMP: platform+0x23c0 <-
  core+0x3e2b1c <- app+0x403d8 <- completer 0x1a1bf4c).
  Lock-cycle analysis subagent running.
- winctx still 0; SceneWindow unreached (pre-lock deaths).

## touchlog291-296 (completer exemptions + GM guards)
- 291: completer-body PCs + core GM range guardExact-
  exempt; builder-fault negative memo (skip retries).
  Seg298: abandon moved to core+0x3d4ba4.
- 292: core metadata range exempt 0x3d4b80-0x3fda48.
  Seg299: PLATUNLOCK gone, spin at core+0x3e7644.
- 293: GM in-flight guard around builder calls (args key)
  never hit. 294: desc-only key still never hit
  (manual-complete path bypasses wraps).
- 295: entry-level guard + FP-chain liveness: GMREENTER
  fires x5-7 (desc ...a18/...b20 req=0) but spin
  persists. 296: return Complete+Any (was Incomplete):
  still spins core+0x3e7644 (await loop in first real-
  builder call; completer proceeds, _SharedKeyDefault
  INITB follows, then core spins). Subagent analyzing
  0x3e7644 identity + alternatives (req=1 pattern return,
  dependency pre-completion). winctx still 0.

## touchlog297-311 (GM guard -> manual init chain)
- 297: guard returns req=0x101 pattern. 298: exits ok
  (fresh buffers). 299/300: desc memo + depth cap 3.
  301: pattern+Complete. 302: req=0->0x101 first.
  303: hybridized pattern. 304: manual-complete in guard.
  All still spin core+0x3e7644 (doInitialization loop).
- 305: INITREENTER (id,self) guard -- never fires
  (fresh canon per retry). 306: MANUALBAIL diag:
  all not-ours root classes super=NULL.
- 307: manual-init heap root classes (super NULL, heap).
  308: manual-init heap structs. MANUALINIT x14-39.
- 309/310: desc-keyed INITREENTER-DESC guard (desc from
  self+0x40/-0x30): fires for LockIsolated; manual
  layout declines (garbage align) -> skip-real.
- 311: align clamp -> LockIsolated MANUALINIT size=88,
  COMPLETE ok, ALLOC size=88 -- then SILENT death
  (no FATAL/DIELOG/NESTEDDIE; seg317/319 deterministic;
  seg318 early park bgbeat-only; seg320 BADPAD+fetch
  HOOKSEC death). Post-COMPLETE silent death is next.
  Suspects: nested-handler _exit(42) with log write
  faulting, or watchdog. winctx still 0.

## touchlog312-320 (silent death hunt)
- 312: decPadPop clears decInHandler + stale-flag check
  in nested block. 313: NESTRES discriminator (0 hits).
- 314: ALLOCEXIT/GMRET markers: death is after
  ALLOCEXIT returns to app (LockIsolated completer).
- 315/316: CHKSTKCLAMP tier (never fired non-Frida).
- 317: _exit/exit interposers -- never fired; 318:
  kill interposers + RELEASE-ALLOC (349: dyld
  regression 3/3 tiny deaths); 319: kill removed;
  320: exit interposers removed. Seg355 (320):
  RELEASE-ALLOC fires, 2nd LockIsolated cycle ALLOCs
  then silent death (no FATAL/NESTEDDIE/EXITHOOK).
- Frida seg332 caught chkstk fault (1MB frame from
  garbage meta size) once, then death. Handler audit:
  only nested-resume return lacks decInHandler clear
  (intentional). Subagent analyzing post-ALLOCEXIT
  app completer path (0x192d028) + handler audit.
- winctx still 0 (syslog seg331 showed UIWindowScene
  + key window created during a launch!).

## touchlog312-321 (silent death resolved-ish)
- 312: decPadPop clears decInHandler/decNest + stale-
  check. 313: NESTRES (0 hits). 314: ALLOCEXIT/GMRET:
  death after allocObject returns (app completer).
- 315/316: CHKSTKCLAMP (never fired; PAC compare fix).
- 317/318: exit+kill interposers -- never fired,
  dyld regression (tiny deaths); removed 319/320.
- 321: entry marker '!' + CHKSTKMISS disc + State
  VWT size clamp in manual struct (fsz from pattern
  VWT+0x40) + flag hygiene. RESULT: LockIsolated
  completes (MANUALINIT size=88), RELEASE-ALLOC fires,
  KPABANDON x2 (getKeyPath abandons survive via
  template clone), PATMETA 34-40. New death: pc=0
  null-call wild die downstream of template-clone kp
  use (wrong root/leaf in isa+0x80/88). Next:
  fabrication-lite = clone template kp + cloned isa
  with patched root/leaf from pattern decode.
- Syslog seg331: UIWindowScene created + key window
  (scene lifecycle advanced; winctx probes still 0).

## touchlog312-324 summary
- Silent post-COMPLETE death root-caused: chkstk probe
  fault (garbage 1MB frame from State pattern size
  word) + handler flag staleness. Fixed: decPadPop
  clears flags (312), struct VWT size clamp (321).
- LockIsolated (desc ...ab88) now completes via
  manual init (size=88); KPABANDON survivable x2.
- 322 fabrication-lite fails on heap patterns:
  FABFAIL w0=app desc ptr w1=3 w2=heap ptr w3+=0.
  Template-clone kp -> pc=0 wild death at app+0x490e80.
  Heap pattern decode subagent running.
- winctx probes still 0 (syslog showed scene+key window).

## touchlog322-329 (fabrication attempts)
- 322: fabrication-lite (clone template kp + cloned isa,
  root/leaf from pattern rel32 refs). 323/324: FABFAIL
  dumps: heap patterns are 24B weak-ref boxes (w0=isa
  meta 0x400, w1=refcount 3, w2=side-table ptr) --
  NOT patterns. Real getKeyPath faults at oncePtr load.
- 325: bogus-pattern detect (onceOff unmapped / bufHdr
  insane) + caller adrp recovery. 326: widen 512B.
  327: FP-walk to app frame. 328: FPWALK diag: chains
  compat hook -> blocks/runtime -> app; recovery still
  0 (block-capture calls: DrawerKeyboardMonitor).
- 329: unrecovered bogus -> NULL kp. Walker -2 survives
  (seg365 KPWALK ok=-2 with box-as-kp), death right
  after (silent, delta0). Template-clone path (genuine
  pattern abandons) still wild-dies pc=0 downstream.
- Remaining queue: bogus-kp family root cause (why app
  passes boxes as patterns -- likely upstream accessor
  substitution returning box for pattern), genuine
  fabrication for static patterns (root/leaf resolve
  works there in principle, untested KPABANDON=m?0
  since bogus pre-empts), FP-1 window, LazyState.
- winctx probes still 0; syslog showed UIWindowScene
  + key window in one launch (seg331).

## touchlog325-334 (bogus pattern + fabrication)
- 325: bogus-pattern detect (onceOff unmapped/bufHdr
  insane) + caller adrp recovery. Heap patterns are
  24B weak boxes (w0=isa kind0x400, w1=refcount=3,
  w2=side-table ptr) misdirected via slot58 from
  system Observation (app sites all adrp-immediate).
- 326: scan widen 512B. 327: FP-walk recovery.
  328: FPWALK diag (chains via blocks runtime).
  Recovery still 0 for block-capture cases.
- 329: unrecovered bogus -> NULL kp; walker -2s
  survives, death right after KPWALK (seg365).
- 330: exit interposers (never fire). 331: full-sret
  zero on -2 + decLogFd retry + die _exit + SA_NODEFER.
  332: exit interposers removed permanently.
- 333: fabricate from commonest static pattern
  (0xb13640) fallback. 334: symbolic refs via
  mangled-name interposer. FABFAIL: KPABANDON-branch
  patterns are actually METAS (w0=0x200 kind) --
  fabricate inapplicable there; template fallback.
- Deep launches (1400+ lines) now die deterministically
  at KPWALK ok=-2 (kp=code ptr) + silent death.
  Box-origin subagent pending. winctx still 0.

## touchlog325-337 (bogus kp + wrapper death)
- Bogus patterns = weak boxes via slot58 from system
  Observation (app sites all adrp-immediate, Patterns:
  640/670/6a0/6c8/6f0/7c8/7f0 in __TEXT,__const).
  Recovery (FP-walk adrp scan, main-exe only) finds
  candidates sometimes; fabricate still 0 (root/leaf
  resolve fails / KPABANDON-branch pats are metas).
- 337 SUBSCBAIL: Dictionary scan helper 0x199c15c
  faults (garbage storage) -> bail zeroed sret.
  Fires, execution continues to KPWALK-2 (kp=code ptr
  from context+0x38) then silent death in wrapper
  release path (stale [sp] pair). Deep segs ~1450 lines.
- Causal chain: substituted manual metas (layout
  sizes from garbage pattern words) -> context object
  fields at wrong offsets -> kp slot holds fnptr ->
  walker -2 -> wrapper releases stale pair -> death.
  True fix = correct 6.2 field layout in manual init
  (sizes from pattern VWTs at [tl-8]+0x40, clamped)
  and/or context-field translation in wrapper entry.
- winctx still 0. Syslog seg331: UIWindowScene + key
  window created in one launch (scene lifecycle runs).

## touchlog325-339 (bogus kp / walker / lock)
- Heap bogus patterns = weak boxes via slot58 from
  system Observation (all 49 app sites adrp-immediate).
  Recovery FP-walk+4KB scan finds main-exe candidates
  sometimes; fabricate(root/leaf) still 0 (KPABANDON
  branch patterns are metas, not patterns).
- Walker ok=0 path now reached (recovered pattern):
  valSz=1 garbage DSC valM -> bogus lock call at
  plat+0x23bc (x0=0x10) -> LOCKBOGUS skip -> fault
  at DSC lr 0x1a47e637c (SwiftUI) samepc sled die.
- Root cause shifting to manual-meta LAYOUT:
  substituted canons written by 6.2 completers at
  6.2 offsets, read by 5.9 DSC SwiftUI/Observation
  at 5.9 offsets (registrar box lock field garbage).
  Next: compare manual layout field offsets vs real
  builder output for one type (dump fieldOffsets from
  real init vs manual for same desc) and fix manual
  layout computation (field sizes from canonical VWTs).
- Deep segs 1400-2950 lines; winctx still 0.

## touchlog330-340 (exit hooks removed; VWT sizes)
- 330: exit interposers restored for KPWALK trace;
  331: full-sret zero/decLogFd retry/SA_NODEFER;
  332: exit interposers removed permanently (never
  fired; tiny-death regression 317-331 era).
- 333: fabricate from commonest static pattern
  (0xb13640) for unrecovered bogus. 334: symbolic
  refs via mangled interposer. FABFAIL: abandon-branch
  patterns are metas (w0=0x200), not patterns.
- 335/336: recovery scan 4KB all-candidates, main-exe
  only. Recovers sometimes; impl(rec) succeeds but
  downstream wild pc=0 (wrong-leaf kp).
- 337: SUBSCBAIL (Dictionary scan helper bail).
- 338: per-pointer objValid (VWT sanity), drop cache.
- 339: LOCKBOGUS skip plat+0x23bc (resumes into fault).
- 340: manualFieldSize from [tl-8]+0x40 VWT size:
  still garbage (2824/2840) -- pattern VWTs are
  placeholders; correct sizes need canonical metas
  via decoder for field types. MANUALINIT LockIsolated
  size=88 unaffected (clamp path).
- Dominant deaths: (a) KPWALK-2 -> wrapper release
  silent death, (b) DSC samepc sled 0x1a47e637c after
  walker ok=0 + bogus lock. winctx probes still 0.

## touchlog341-352 (field layout + pops)
- 341: tlSanity (TypeLayout* semantics) + arg reverse-
  match recovery. 342: field-record (C) resolution.
  343: complete resolved meta before size read.
  344: FIELDRESOLVE-S. 345: src0 image restriction.
  Result: all MANUALINIT-S sizes sane (src=2), big
  sizes gone except fallback path.
- 346: FIELDRECFAIL stages (recSize=12 legit).
  347: recSize bound 12. 348: C-resolution first.
- 349: LOCKBOGUS FP-pop past DSC caller (works).
- 350: SCANBAIL pop past Dictionary-scan inline copy
  at app+0x19bf180 (works, seg377 3210 lines).
- 351/352: SELFLOOPPOP for pc==lr DSC garbage fetch
  (seg377 death), moved before intra tiers. Fires x1
  seg378, death moved to pc=0 wild later (1129 lines).
- Pattern: every rescue moves death later/narrower.
  Remaining: substituted-object layout mismatches in
  Observation registrar contexts (lock/kp fields),
  FP-1 window, LazyState. winctx still 0.

## touchlog341-354 (layout + fabrication)
- 341: tlSanity+arg reverse-match. 342: field-record
  resolution (desc+16 Fields, recSize=12 bound fix 347).
  343: complete resolved meta. 344: FIELDRESOLVE-S.
  345: src0 image restriction. 348: C-first ordering.
  RESULT: MANUALINIT-S sizes sane (src=2), big gone.
- 349: LOCKBOGUS FP-pop (works). 350: SCANBAIL pop
  past Dictionary-scan inline copy (works, seg377
  3210 lines longest). 351/352: SELFLOOPPOP for
  pc==lr DSC garbage (fires, death moved to pc=0
  wild downstream of template-clone kp).
- 353: pattern candidate onceOff validation (rejects
  string literals). 354: direct-meta VWT validation.
- Fabrication still 0 successes: KPABANDON-branch
  pats are METAS (w0=0x200) or code, bogus-branch
  rec candidates often wrong globals. Root/leaf
  resolve from genuine static patterns unproven.
- Dominant deaths: KPWALK-2 -> wrapper release silent;
  DSC samepc sled; pc=0 wild after SELFLOOPPOP.
  winctx probes still 0. Syslog once showed scene+key.

## touchlog341-355 (layout fixed; fabrication stalled)
- 341-348: field layout resolution (tlSanity + field-
  record C + arg reverse-match B): MANUALINIT-S sizes
  now sane (src=2), big 2824/2840 gone. LockIsolated
  + State complete reliably.
- 349: LOCKBOGUS FP-pop. 350: SCANBAIL. 351/352:
  SELFLOOPPOP (pc==lr DSC garbage). Deep segs now
  1400-3210 lines; deaths: KPWALK-2 wrapper release,
  DSC samepc sled, pc=0 wild after template kp.
- 353: candidate onceOff validation. 354: direct-meta
  VWT validation. 355: meta-arg root/leaf fallback:
  KPABANDON pats are metas/code, args not at fixed
  offsets -> FABFAIL persists. Template clone remains
  fallback; downstream wild pc=0 deaths continue.
- winctx probes still 0 (syslog once: scene+key).
- Next: (1) walker-entry kp sanitization (code-ptr kp
  -> return fabricated-from-pattern kp at getAt entry
  using thunk arg-tail root/leaf metas), (2) FP-1
  window, (3) LazyState/first frame.

## touchlog341-357 (layout/walker hardening)
- 341-348: manual field layout via tlSanity + field-
  record (C) + arg reverse-match (B): all MANUALINIT-S
  sizes sane now (src=2). LockIsolated/State complete.
- 349: LOCKBOGUS FP-pop. 350: SCANBAIL. 351/352:
  SELFLOOPPOP (pc==lr DSC garbage).
- 353: candidate onceOff validation. 354: direct-meta
  VWT validation. 355: meta-arg root/leaf fallback
  (finds nothing: KPABANDON pats are metas/code).
- 356: template kp -> walker -2 (no wrong-getter walk).
- 357: release destroy-fn guard (RELSKIP-BADDESTROY
  never fires; pc=0 deaths are null fn-ptr calls from
  substituted-object fields, fp=heap canon).
- Deep segs 1000-3210 lines; deaths: KPWALK-2 wrapper
  release silent, DSC samepc, pc=0 wild via null call
  from substituted object. winctx still 0.
- Remaining: systematic 6.2<->5.9 layout translation
  for substituted metas (field offsets), FP-1 window,
  LazyState/first frame, pairing.

## touchlog341-361 summary
- Layout: field sizes via field-record (C) + arg-match
  (B) + sanity: MANUALINIT-S sizes sane, LockIsolated
  completes (size=88), RELEASE-ALLOC fires.
- Pops: LOCKBOGUS (plat lock skip+pop), SCANBAIL
  (Dictionary scan), SELFLOOPPOP (pc==lr DSC),
  SUBSCBAIL (scan helper) -- all verified firing.
- Silent deaths root-caused: chkstk garbage frame
  (clamped), stale decInHandler (cleared), release
  destroy-fn guard. Exit/kill interposers: never fired,
  removed (dyld regression).
- KPABANDON survivable; bogus heap patterns detected
  pre-impl (weak boxes via slot58); recovery via
  FP-walk adrp scan inconsistent; fabrication still
  0 successes (KPABANDON pats are metas/code).
- Current deterministic deaths: _DKWR builder abort
  (sig6) -> Any meta -> pc=0 wild; KPWALK-2 wrapper
  release silent death; DSC samepc sled.
- Deep segs 900-3210 lines, PATMETA up to 68.
  winctx probes still 0 (syslog once: scene+key).
- Next: _DKWR pattern source (builder pattern copy
  via req=0x101 returns abort -- need pattern from
  typeref record in desc+offsets beyond probe list),
  FP-1 window, LazyState.

## touchlog341-363 summary
- Layout fixed (field-record resolution): MANUALINIT-S
  sizes sane src=2; LockIsolated/State complete.
- Pops: LOCKBOGUS, SCANBAIL, SELFLOOPPOP, SUBSCBAIL
  all verified firing; deaths keep moving downstream
  (DSC samepc, pc=0 wild, KPWALK-2 release).
- Fabrication: bogus heap patterns detected pre-impl;
  recovery inconsistent; KPABANDON pats are metas.
- _DKWR completer aborts (sig6) even req=0x103:
  pattern source needed from SwiftUI DSC accessor
  (ipsw subagent running). Manual-complete path
  extended to NULL-builder case (360/361/363).
- Deep segs 900-3210 lines. winctx probes still 0.

## touchlog341-367 summary
- Layout: field sizes via field-record (C) resolution;
  MANUALINIT-S sizes sane. LockIsolated/State complete.
- Pops: LOCKBOGUS, SCANBAIL, SUBSCBAIL, SELFLOOPPOP,
  F3POP/helper-SEGV (367, rarely fires).
- Silent deaths: chkstk garbage frame (clamped),
  stale decInHandler (cleared), KPWALK-2 wrapper
  release (objValid strengthened 338).
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon).
- _DKWR completer aborts even Abstract (0x103);
  pattern via desc+0x20 wired (364) but completer
  abort precedes manual path. checkState usable
  shortcut reverted (365 regression).
- Deep segs 900-3210 lines. winctx probes 0.
- Next: pc=0 call-site identification via handler
  entry markers around dispatch (log last-call fn ptr
  source), FP-1 window, LazyState.

## touchlog341-368 summary
- Layout: field-record resolution (C) + arg-match (B) +
  sanity: MANUALINIT-S sizes sane. LockIsolated/State
  complete. Pops: LOCKBOGUS/SCanBAIL/SUBSCBAIL/
  SELFLOOPPOP/F3POP all verified firing.
- Silent deaths: chkstk garbage frame clamped, stale
  decInHandler cleared, release destroy-fn guarded.
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon).
- _DKWR completer aborts even Abstract (0x103);
  pattern via desc+0x20 wired (364) but completer
  abort precedes manual path. checkState usable
  shortcut reverted (365 regression).
- Deep segs 900-3210 lines. winctx probes still 0.
- Next: systematic 6.2<->5.9 layout translation for
  substituted metas, FP-1 window, LazyState.

## touchlog341-371 summary
- Layout fixed (field-record resolution): MANUALINIT-S
  sizes sane. LockIsolated/State complete reliably.
- Pops: LOCKBOGUS/SCANBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP all verified. Pad truncation at FP-pop resumes
  (370, direction fix 371): ABANDON depth leak gone
  (seg378: zero ABANDONs).
- Silent deaths: chkstk garbage frame (clamped),
  stale decInHandler (cleared), release destroy-fn
  guard, objValid per-pointer (338).
- Fabrication: bogus heap patterns detected pre-impl;
  recovery via caller adrp scan inconsistent;
  KPABANDON pats are metas; template clone -> walker
  -2 (356) but downstream pc=0 wild deaths continue
  (null fn-ptr from substituted object fields,
  fp=heap canon, WILDFP single garbage frame).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual path.
  checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines, PATMETA to 68. winctx
  probes still 0 (syslog once: scene+key window).
- Remaining: substituted-object layout mismatches in
  Observation/SwiftUI contexts (each fix moves death
  later), FP-1 window, LazyState, pairing.

## touchlog341-372 summary
- Layout: field-record resolution (C) + arg-match (B):
  MANUALINIT-S sizes sane. LockIsolated/State complete.
- Pops: LOCKBOGUS/SCANBAIL/SUBSCBAIL/SELFLOOPPOP/F3POP
  all verified firing; moved before FP-unwind (372).
- Silent deaths: chkstk clamped, stale decInHandler
  cleared (312), release destroy-fn guard, objValid
  per-pointer (338), pad truncation (370/371).
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery inconsistent; KPABANDON
  pats are metas; template clone -> walker -2 (356)
  but downstream pc=0 wild deaths continue.
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Remaining: substituted-object layout mismatches in
  Observation/SwiftUI contexts (each fix moves death
  later), FP-1 window, LazyState, pairing.

## touchlog341-373 summary
- Layout fixed (field-record resolution): MANUALINIT-S
  sizes sane. LockIsolated/State complete reliably.
- Pops verified: LOCKBOGUS/SCanBAIL/SUBSCBAIL/
  SELFLOOPPOP/F3POP. Pad truncation (370/371).
- Silent deaths: chkstk garbage frame (clamped),
  stale decInHandler (cleared), release destroy-fn
  guard, objValid per-pointer (338).
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon, WILDFP/WILDOBJ dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Next: pc=0 call-site object identification via
  WILDOBJ fields, FP-1 window, LazyState.

## touchlog341-374 summary
- Layout: field-record resolution (C) primary:
  MANUALINIT-S sizes sane. LockIsolated/State complete.
- Pops: LOCKBOGUS/SCanBAIL?/SCANBAIL/SUBSCBAIL/
  SELFLOOPPOP/F3POP/INSERTPOP all verified firing.
- Silent deaths: chkstk clamped, stale decInHandler
  cleared (312), pad truncation (370/371).
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon, WILDFP/WILDOBJ dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Next: pc=0 call-site object identification via
  WILDOBJ fields, FP-1 window, LazyState.

## touchlog341-376 summary
- Layout: field-record resolution (C) primary:
  MANUALINIT-S sizes sane (src=2). LockIsolated/State
  complete reliably.
- Pops: LOCKBOGUS/SCanBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP all verified firing; moved before FP-unwind.
- Silent deaths: chkstk clamped, stale decInHandler
  cleared, pad truncation (370/371), release guards.
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon, WILDFP/WILDOBJ dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Next: pc=0 call-site object identification via
  WILDOBJ fields, FP-1 window, LazyState.

## touchlog341-377 summary
- Layout: field-record resolution (C) primary:
  MANUALINIT-S sizes sane (src=2). LockIsolated/State
  complete reliably.
- Pops: LOCKBOGUS/SCanBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP all verified firing; moved before FP-unwind.
- Silent deaths: chkstk clamped, stale decInHandler
  cleared, pad truncation (370/371), release guards.
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon, WILDFP/WILDOBJ dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Next: pc=0 call-site object identification via
  WILDOBJ fields, FP-1 window, LazyState.

## touchlog341-379 summary
- Layout: field-record resolution (C) primary:
  MANUALINIT-S sizes sane. LockIsolated/State complete.
- Pops: LOCKBOGUS/SCanBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP all verified firing; moved before FP-unwind.
- Silent deaths: chkstk clamped, stale decInHandler
  cleared, pad truncation (370/371), release guards.
- Fabrication: bogus heap patterns (weak boxes via
  slot58) detected; recovery via caller adrp scan
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (null fn-ptr from substituted
  object fields, fp=heap canon, WILDFP/WILDOBJ dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0
  (syslog once: UIWindowScene + key window).
- Next: pc=0 call-site object identification via
  WILDOBJ fields, FP-1 window, LazyState.

## touchlog341-383 summary
- Layout: field-record resolution (C) primary:
  MANUALINIT-S sizes sane. LockIsolated/State complete.
- Pops: LOCKBOGUS/SCanBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP all verified firing; moved before FP-unwind.
- Silent deaths: chkstk clamped, stale decInHandler
  cleared (312), pad truncation (370/371), release
  destroy-fn guard, objValid per-pointer (338).
- Helper SEGV (3e0f5c): F3DIAG shows valid F3 frame
  (nxt=stack, r=core return, x0=checked meta,
  stk contains _DKWR desc 101bf4ed4). Direct F3 pop
  (368) and lr-resume (382) BOTH die pc=0 immediately
  after in app generic-copy helper 190e6b8 chain
  (accessor 18e5380=_DKWR; stack fn-pair 190aad8/0).
- Fabrication: bogus heap patterns detected; recovery
  inconsistent; KPABANDON pats are metas; template
  clone -> walker -2 (356) but downstream pc=0 wild
  deaths continue (WILDOBJ/WILDSP dumps).
- _DKWR completer aborts even Abstract; pattern via
  desc+0x20 wired (364) but abort precedes manual
  path. checkState usable shortcut reverted (365).
- Deep segs 900-3210 lines. winctx probes still 0.
- Next: identify null-call in 190e6b8 subtree
  (subagent), metaUsable class-word0 issue, FP-1.

## touchlog341-405 summary
- Layout: field-record resolution primary; MANUALINIT-S
  sizes sane. LockIsolated/State complete reliably.
- Pops verified: LOCKBOGUS/SCanBAIL/SCANBAIL/SUBSCBAIL/
  SELFLOOPPOP/F3POP(+x19-x22 restore 384).
- Silent deaths: pad truncation, stale decInHandler
  cleared, chkstk clamped, release guards.
- Helper SEGV: resume-at-lr x0=1 correct (382, f3frames).
- PAC: inline pacda NOPs; top-level asm pacda works but
  REAL signing regresses (plain-load readers) -> signVWd
  identity (391). Stores stay plain + tier rescues.
- INIT_TRAMP sret fix (398): write TypeLayout to *x8.
- Completer overwrites VWT size with placeholder-based
  layout (288->64hex40): restoreManLay stash/restore at
  completer-return + checkState-owned + copy-helper
  entry probes (402). Hex misread resolved (0x120=288).
- Copy-site probes (392/393 BIN_PATCH brk): 190e558/
  18e508c copies; SCR403 buf27 scratch redirect (403/405),
  TAKE401 B1 take redirect+copyback, SHADRESTORE400
  lr/fp shadow at 18e508c ret.
- ASSOC NULL -> usable meta substitution (404).
- Seg405: 2023 lines (was ~1200): past 190e6b8 subtree,
  dies CONFFALSE/pc=0 wild at 137xxx frames. winctx 0.
- Next: CONFFALSE conformsToProtocol, FP-1 window,
  LazyState, pairing.

## touchlog341-419 summary
- Layout: field-record resolution primary; LockIsolated/
  State complete reliably. MANUALINIT-S sizes sane.
- Pops: LOCKBOGUS/SCanBAIL/SCANBAIL/SUBSCBAIL/SELFLOOPPOP/
  F3POP(all x19-x22 restore) verified firing.
- Silent deaths: pad truncation, stale decInHandler
  cleared (312), chkstk clamped, objValid per-ptr.
- Helper SEGV: resume-at-lr x0=1 (382, f3frames.md).
- PAC: inline pacda NOP; top-level asm works but REAL
  signing regresses -> signVWd identity (390/391).
- INIT_TRAMP sret TypeLayout write (398). Completer
  overwrites VWT size (288->64): restoreManLay stash/
  restore at completer-return, checkState-owned,
  copy-helper entries, GM exits (394/402/408).
- Copy probes (392/393 BIN_PATCH brk): SCR403 buf27
  scratch redirect, TAKE401 B1 redirect+copyback,
  SHADRESTORE400/407 full x19-x28 shadow at rets.
- ASSOC NULL -> usable meta substitution (404).
- CONFFALSE fixed (415): TrollStore bit33-flip on chained
  desc slots; confDescFix415 clears bit33 retry ->
  CONFHIT ObservableState witness table.
- Loop budgets: total-entry 200k (417), SELFLOOPPOP
  per-target 40 (418). Seg418/419: _SharedKeyDefault
  completer cycle -> GMREENTER/SELFLOOPDIE at 877b48.
- Seg405-415: 2000-2700 lines, past 190e6b8 subtree.
  winctx probes still 0 (probe = touch lookup, not
  creation; window may exist then die in body).
- Next: _SharedKeyDefault completer cycle break,
  FP-1 delegateClass probe, LazyState tick-box,
  pairing (withValue GOT verify, AsyncStream).

## touchlog341-422 summary
- Layout: field-record resolution primary; LockIsolated/
  State complete reliably. MANUALINIT-S sizes sane.
- Pops verified firing (LOCKBOGUS/SCanBAIL/SCANBAIL/
  SUBSCBAIL/SELFLOOPPOP/F3POP+x19-x22 restore).
- Silent deaths: pad truncation, stale decInHandler
  cleared, chkstk clamped, objValid per-pointer.
- Helper SEGV: resume-at-lr x0=1 (382, f3frames).
- PAC: signVWd identity (plain stores; real signing
  regresses plain-load readers, 390/391).
- INIT_TRAMP sret TypeLayout write (398).
- Completer overwrites VWT size (288->64): restoreManLay
  stash/restore at completer-return/checkState/GM exits/
  copy-helper entries (394/402/408). Hex: 0x120=288.
- Copy probes (392/393 brk): SCR403 buf27 redirect,
  SCR422 bufA redirect, TAKE401 B1 take redirect,
  SHADRESTORE400/407 full x19-x28 shadow at rets.
- ASSOC NULL -> usable meta substitution (404).
- CONFFALSE fixed (415): TrollStore bit33-flip on chained
  desc slots; confDescFix415 retry -> CONFHIT
  ObservableState witness (38 records, tkind0).
- _SharedKeyDefault completer cycle: GMREENTER ->
  SELFLOOPPOP loop at G=AgentImageGallery.body
  (876b0c, MainActor assert; pop resumes mid-sequence).
  Fixes: SELFLOOPPOP G-range exclusion, guard memo
  (desc,a0,a1) key, decoder-complete-first in guard,
  depth-cap hybrid Complete (419-421). Loop budgets:
  total-entry 200k (417), SELFLOOPPOP per-target 40 (418).
- Field substitution (416): mangled interposer completes
  pattern results with caller generic args; sizes grew
  (128/160/192) but _DKWR field1 still 32 (DSC meta).
- Seg405-422: 1100-2700 lines/launch (variance), past
  190e6b8 subtree; deaths rotate: C2 completer-subtree
  overflow corrupts caller locals -> 190e558 entry
  garbage args. winctx probes still 0.
- Next: C2 (18f57d0) KeyPath-write mapping (subagent),
  FP-1 delegateClass probe, LazyState tick-box.

## touchlog341-423 addendum
- 415 CONFHIT: bit33-clear desc fix (TrollStore chained
  rebase corruption) -> ObservableState witness FOUND.
- 416 field substitution via self generic args: sizes
  grew (128/160/192/2824) but _DKWR field1 still 32.
- 417/418 loop budgets (total-entry 200k, SELFLOOPPOP
  per-target 40) convert wedges to diagnosable deaths.
- 419-421 GM guard: depth-cap hybrid Complete, decoder-
  complete first, memo (desc,a0,a1); SELFLOOPPOP G-range
  exclusion (876b0c-877c00 AgentImageGallery.body).
- 422 SCR422 bufA redirect; 423 caller-frame snapshot/
  restore at copy-helper entry/ret (undoes subtree stack
  corruption of [fp-0xe8] etc.).
- Seg423: past 190e558 entry, dies in State-copy witness
  (app+b7bb4) reading garbage embedded meta field from
  substituted State value. winctx still 0.
- C2 completer (18f57d0) mapping subagent running.
- Next: C2 redirect sites, FP-1 probe, LazyState.

## touchlog341-425 addendum
- 415 CONFHIT bit33 desc fix; 416 field substitution
  via self generic args (sizes grew); 417/418 loop
  budgets (total-entry, SELFLOOPPOP per-target).
- 419-421 GM guard: decoder-complete-first, memo
  (desc,a0,a1), SELFLOOPPOP G-range exclusion
  (876b0c AgentImageGallery.body MainActor assert).
- 422 SCR422 bufA redirect; 423 caller-frame snapshot/
  restore at copy-helper entry/ret.
- 424 C2 completer (18f57d0) entry probe + struct-init
  field-meta restore (SKD A_VWT). C2probe never fired
  in sampled launches (death earlier at witness).
- 425 B7FIX: State-copy witness embedded-meta garbage
  (0x52) substituted with State meta from 190e608 probe.
  Death moves into populate (190b6d4) rescue churn.
- Seg423-425: 1300-1500 lines. winctx still 0.
- Next: populate 190b57c reads, C2 R2 (174c redirect),
  FP-1 delegate probe, LazyState tick-box.

## touchlog426 addendum
- C2 map (subagent c2map.md): C2=18f57d0 completer,
  20 blind [meta-8]+0x40 allocas, S1=18e508c call
  dest=bufA @18f618c, S2=174c helper blr @18f17a8 x8.
- 424 C2-entry probe never fired in sampled launches
  (death earlier at State-copy witness b7bb8).
- 425 B7FIX425 embedded-meta substitution at b7bb4.
  Death moves to populate (190b6d4) via abort-pop.
- 426 populate entry probe: entered via ABORTPOPRESCUE
  with garbage regs (x22=0 witness) -> [x22+0x30] fault.
  Root chain: heap corruption -> malloc abort -> pop.
- Segs 423-426: 1300-1500 lines. winctx still 0.
- Next: R2 174c redirect, R3 C2 dest redirect.

## touchlog426-428 addendum
- 426 populate (190b57c) entry probe: entered via
  ABORTPOPRESCUE with x7=0 (witness lost) ->
  [x22+0x30] fault at 190b6d4. Malloc abort in A
  conforms path (objc) -> abort-pop resumes populate
  with garbage regs.
- 427 R2 174c disp guard + scratch redirect: never fired
  (C2/174c not reached in sampled launches).
- 428 PROBE392 logs x5-x7: populate x7=0 confirmed
  (B allocObject result lost via abort-pop path).
- Segs 423-428: 1300-2700 lines/launch (variance).
  Deaths rotate among substituted-layout garbage reads
  in copy witnesses/completer/destroy machinery.
  winctx probes still 0; no window reached yet.
- Next: heap-corruption source in A/B path (objc abort),
  FP-1 delegateClass probe when init completes,
  LazyState tick-box, pairing verification.

## touchlog341-431 addendum
- 429 RELSKIP-APPISA (never fired; abort was objc direct).
- 430 ABORTPOP prefer guard-pad abandon (no pad at abort).
- 431 ABORTPOP restore x19-x28 from callee saved slots:
  populate entered properly 2nd time (x7=witness).
  Seg431: 3050 lines (deepest). Death: Combine+0x1584c
  via garbage witness method ptr (eb5800040ad11) from
  populate ObservableState machinery. winctx still 0.
- Next: witness-table method validity (CONFHIT record
  correctness for ObservableState), FP-1, LazyState.

## touchlog429-433 addendum
- 429 RELSKIP-APPISA (never fired). 430 ABORTPOP prefer
  pad abandon. 431 ABORTPOP x19-x28 restore from callee
  slots: populate entered properly (x7=witness).
- 432 top-level asm sentinel BROKE launch (dyld load fail);
  433 naked-function ret sentinel fixes. Seg433: 3132
  lines (deepest), B6FIX didSet thunk executes OK,
  dies Combine+1584c via garbage witness method ptr
  (descriptor-array bytes as code). winctx still 0.
- Next: witness-table slot validation in interposer (R4).

## touchlog341-436 addendum
- 424 C2-entry probe (never fired in samples).
- 425 B7FIX embedded-meta substitution at b7bb4.
- 426 populate probe: entered via ABORTPOP x7=0.
- 427 R2 174c redirect (not reached in samples).
- 428 PROBE x5-x7 logging. 429 RELSKIP-APPISA (unused).
- 430/431 ABORTPOP pad-abandon + x19-x28 restore:
  populate proper entry (x7=witness) seg431 3050 lines.
- 432 sentinel asm BROKE load; 433 naked ret sentinel.
  B6FIX didSet blr validate+skip (ok=1 real thunk runs).
- 434/435 WT slot validation WRONG (legit data slots);
  436 removed. Segs 433-436: 1500-3100 lines variance.
- Deaths: Combine sink garbage witness blrs post-populate.
- Next: SELFLOOPPOP hops, R3 C2 dest redirect.

## touchlog437-438 addendum
- 437 SELFLOOPPOP hops 12->48. 438 any-image TEXT
  resume target (Combine/dispatch chains).
- Segs 437-438: ~1500 lines, same Combine death:
  pc==lr heap-garbage blr in Combine sink chain
  post-populate; FP chain broken (walk breaks).
- Trajectory: 1200 (381) -> 2700 (406) -> 3050 (431)
  lines/launch peaks; variance 1100-3100.
- Next levers: R3 C2 dest-redirect (18f618c),
  Combine subscriber-box layout, FP-1 probe,
  LazyState tick-box, pairing verification.

## touchlog439 addendum
- 439 R3 C2REDIR: never fired (C2 not reached in samples;
  C2-entry probe also 0). Death remains Combine garbage
  blr post-populate (pc==lr heap ptr, FP chain broken).
- Next: stack-scan rescue for broken-FP garbage calls.

## touchlog439-441 addendum
- 439 R3 C2REDIR never fired (C2 unreached in samples).
- 440 STACKSCAN440 stack-scan rescue (broken-FP garbage
  calls): fired x10 seg440, death SIGILL pc==lr.
- 441 SELFLOOPPOP +SIGILL/SIGTRAP. Seg441 died earlier
  (samepc budget, DSC dispatch loop @1a4adf5d4).
- Segs 439-441: 1484-2086 lines, high variance.
  winctx still 0. Next: dispatch samepc loop root.

## touchlog439-444 addendum
- 439 R3 C2REDIR never fired (C2 unreached in samples).
- 440 STACKSCAN440 broken-FP stack-scan rescue: fired
  x10 seg440, x5 seg444; stale-resume chaos follows.
- 441 SELFLOOPPOP +SIGILL/SIGTRAP. 442 same-image DSC
  trigger (missed: imgLookup ranges). 443 scan widened
  0x4000 any-TEXT (still gated inside pop condition).
- 444 trigger on pc/lr proximity alone: STACKSCAN fires,
  divert to abort death (seg444 ABSCAN/sig6).
- Segs 439-444: 1300-2100 lines variance. Deaths:
  Combine garbage blr, DSC dispatch samepc loop
  (1a4adf5d4, tagged work-item ptr 0x200000000000000),
  abort-pop chains. winctx still 0, no window yet.
- Next: dispatch tagged-ptr work item, FP-1 probe,
  LazyState tick-box, pairing verification.

## touchlog439-447 addendum
- 439 R3 C2REDIR never fired. 440 STACKSCAN440 rescue
  (x10). 441 SELFLOOPPOP +ILL/TRAP. 442 trigger widen.
- 443 scan 0x4000. 444 proximity trigger: STACKSCAN
  fires, divert to abort death. 445 scan 0x20000.
- 446 FP1PROBE thread: SystemSceneDelegate (super
  UIResponder) + NotificationAppDelegate found at load;
  willConnect/cfgConnect instance-method checks = 0
  (inconclusive: API/selection doubt). Seg447 same.
- Segs 439-447: 1300-2100 lines variance; deaths:
  Combine garbage blr, DSC dispatch samepc loop,
  sig6 abort-pop chains. winctx still 0.
- Next: C2 R2/R3 when reached, Combine box layout,
  FP-1 (instance-level probe via UIApplication delegate),
  LazyState tick-box.

## touchlog445-451 addendum
- 445 stack-scan 0x20000. Seg445 died sig6 ABSCAN.
- 446-448 FP1 probe thread: SystemSceneDelegate
  (UIResponder) + NotificationAppDelegate found.
- 449 delay 2s: app dies first. 450 delay 300ms: same.
- 451 delay 50ms: FP1INST448 app+delegate present,
  delClass=SwiftUI.AppDelegate (H-a confirmed:
  SwiftUI own delegate; no delegateClass hijack).
  respCfg=-1 (dlsym object_respondsToSelector miss).
- Seg451 death sig6 ABSCAN fallthrough (abort-pop chain).
- Next: LazyState tick-box, C2 when reached, Combine
  subscriber-box layout garbage is current wall.

## touchlog452 addendum
- 452 STACKSCAN440 live-return validation: never fired
  (FP walk finds no matching [fp+8]; dispatch frames
  don't chain). Seg452 death deterministic DSC dispatch
  samepc loop @1a4adf5d4 (tagged work-item ptr).
- Combine subscriber-box subagent running.
- Next: identify DSC dispatch fn @1a4adf5d4 (ipsw),
  FP-1 done (SwiftUI.AppDelegate), LazyState.

## touchlog452-457 addendum
- 452 STACKSCAN live-return validation (never fired;
  FP walk finds no [fp+8] match on dispatch stacks).
- 453 KPJUMP453 SwiftUI KP-read epilogue jump: offset
  const fixed 454 (0xFC85D4). Never fired (imgRanges
  cap 160 excluded DSC SwiftUI).
- 456 imgRanges cap 160->1200 (DSC SwiftUI now mapped).
  KP site still not reached in sampled launches (abort
  path dies earlier) - variance dominates.
- 457 getWitnessTable: args=NULL for plain confs +
  v==conf descriptor-as-table check (never fired).
- Combine subagent: populate=Store.init subscribeToDidSet;
  +0x30=Core.didSet slot6; death in CompactMap destroy
  (15830/1584c); garbage pc=descriptor qword0 bytes.
- Segs 452-457: 1300-1700 lines variance. winctx 0.
- Next: LazyState tick-box; C2 when reached; FP-1 done.


## touchlog453-458 addendum
- 453 KPJUMP453 SwiftUI KP-read epilogue jump (offset
  wrong; 454 fix 0xFC85D4/0xFC8600). Never fired:
  imgRanges cap 160 excluded DSC SwiftUI.
- 455 KPMIX diagnostics (never fired, same reason).
- 456 imgRanges cap 1200 + KPJUMP target nil-path
  0xFC8528. DSC SwiftUI now mapped.
- 457 getWitnessTable args-sanitize + v==conf check
  (never fired). 458 COMBINEFIX458 CompactMap destroy
  skip (Combine+0x1582c blraa / lr+0x15830 -> epilogue
  +0x15844): never fired in sample (variance).
- Segs 453-458: 1300-2756 lines. Deaths rotate:
  sig6 ABSCAN abort-pop chains, Combine garbage blr,
  DSC dispatch samepc loop. winctx still 0.
- Next: LazyState tick-box overlay; keep grinding
  Combine/dispatch garbage-fault rescues.

## touchlog459-460 addendum
- 459 LazyState R2-A tick-box in overlay: @State tick
  subscribed on read, setter bumps synced box tick copy,
  update() syncs handle only (no _tick.update()).
  Device swiftc build needs -l swiftSymbolsCompat.
- 460 seg: overlay loads fine, LazyState never reached
  (0 logs), death sig6 ABSCAN as before. winctx 0.
- Next: C2 when reached, Combine/dispatch garbage.

## touchlog459-461 addendum
- 459 LazyState R2-A tick-box (device swiftc, needs
  -l swiftSymbolsCompat). 460 seg: loads fine,
  LazyState never reached (0 logs), sig6 ABSCAN.
- FP1INST: delegate=SwiftUI.AppDelegate (H-a).
- 461 ABORTPOP walk 48->256: ABORTPOPRESCUE fires
  (seg461, pc=1029f37f4) then silent death (watchdog/
  handler wedge). Seg461: 1378 lines. winctx 0.
- Next: AG abort root (graph inconsistency from
  substituted attribute values), LazyState verify
  when reached, C2 R2/R3 when reached.

## touchlog459-463 addendum
- 459 LazyState R2-A tick-box overlay (device build needs
  -l swiftSymbolsCompat). 460: loads fine, LazyState
  never reached (0 logs), sig6 ABSCAN death.
- FP1: delegate=SwiftUI.AppDelegate (H-a confirmed).
- 461 ABORTPOP walk 256. 462 resume diagnostics:
  pc=app+1377f4, x25 garbage from full-restore.
- 463 ABORTPOP restore x19/x20 only: resume regs sane
  (x21 heap, x25 stack) but silent death right after
  (no handler logs; AG re-abort/nested _exit suspected).
- Segs 459-463: 1300-1700 lines. winctx still 0.
- AG-abort subagent running. Next: AG abort-site rescue
  (resume past AG update call cleanly) or die-at-abort.

## touchlog459-465 addendum
- 459 LazyState R2-A tick-box overlay (device swiftc).
- 460 seg: overlay loads, LazyState unreached, sig6.
- AG subagent (agabort.md): fatal = initial-value
  invariant in UpdateStack::update (AG+0x4ad4 cbnz
  [meta+0x40] -> fatal @4cc8); tiers A/B/C/D.
- 461 ABORTPOP walk 256. 462 resume diagnostics:
  x25 garbage from full x19-x28 restore.
- 463 restore x19/x20 only. 464 AGFATAL464 tier A:
  resume AG+0x4AD8 (SetOutputValue path) % sp=U-0x70.
- 465 keep abort-time x19/x20 (slots are locals):
  seg465 AGFATAL x2 fires, app stays ALIVE wedged
  (bgbeat beats, no logs, home screen - AG spin).
- Segs 459-465: 1300-2700 lines. winctx still 0.
- Next: AG cycle/spin root (attribute cycle from
  substituted values), tier B (+0x5138), LazyState
  verify once init reaches it.

## touchlog464-466 addendum
- AG subagent (agabort.md): fatal=initial-value invariant
  in UpdateStack::update; tier A resume AG+0x4AD8.
- 464 AGFATAL464 tier A in ABORTPOP walk (saved-LR
  AG+0x4CCC detection, sp=Ufp-0x70, x19/x20 restore).
- 465 keep abort-time x19/x20 (slots are locals):
  seg465 AGFATAL x2, app alive wedged (bgbeat).
- 466 tier B has-no-value (AG+0x513C, sp=Ufp-0x90):
  never fired in sample. Seg466: AGFATAL x2, alive
  wedged post-resume (AG spin), killed manually.
- Segs 464-466: 1400-2500 lines. winctx 0, LazyState
  still unreached (0 logs). Next: AG cycle root.

## touchlog467-481 addendum
- AG subagent agspin: fatal = initial-value invariant;
  resume AG+0x4ADC with this=fp_ua-0xe0 (ADDRESS),
  x1=[x22+8], x0=zero page. 464-466 wrong x19.
- 467 this-fix (dereferenced *(ufp-0xe0) WRONG) ->
  468 correct fp_ua-0xe0: resume reaches cleanup,197/198
  faults at AG+0xb668 (reset_update TLS walk).
- 469/470 dumps: slot sane (stack ctx) but ctx fields
  [0x60]/[0x10] PAC garbage, [0x68]=0 -- stale ctx from
  abandoned AG evals (pops skipped by longjmp).
- agtls subagent: key global=Graph::_current_update_key;
  slot=raw UpdateStack* bit0-tagged; cleanup calls
  remove_input AG+0xa484 -> reset_update AG+0xb64c.
  Tier R recommended at 0xb668 + clear uc_sigmask.
- 471 ctx sanitize (count=1,arr[0]=attrID,next=0):
  SetOutputValue proceeds -> SILENT SIGABRT death
  (syslog-confirmed) right after resume, every launch.
- 472 size-guard: sz=0x30 sane (jetsam refuted).
  477: ALL SetOutputValue pf conditions PASS
  (eval bits, g88=0, expMeta==x1) -- pf2 elsewhere.
- 473 TierR(0xb668)+sigmask clear: TierR never fires
  (sanitize path), still silent death. 474 fd-valid+
  VariantC: also silent. 475 rearm: oldABRT already
  ours; silent. 476 Primary+rearm: silent.
- 478 pf-entry brk patch: mach_vm_protect kr=2,
  mprotect=-1 (DSC text protected).
- 480 SIGSTOP freeze: breaks Gum injection.
- 481 thread_suspend freeze + Frida attach WORKS:
  hooks on AG pf/abort/swift preconditionFailure
  installed, main resumed -> NO pf/abort fired in
  10s, process wedged ALIVE (blocked, bgbeat).
  Frida freeze changed race outcome (deadlock vs
  abort). Watchdog kills wedged proc ~20s.
- Segs are auto-relaunch pairs (~1370 lines each).
- Next: identify attr type (name log), try no-
  sanitize + TierR path (seg468-style), frida BT
  on wedged proc via faster sequence.

## touchlog482-485 addendum
- 482 no-sanitize path: TierR fires (reset_update
  resume), TierB fires (inputslow pf2) -> SwiftUI
  getter fault at +0x42c7b4 (garbage slot value).
- 483 TierB x19 restore from pf slot [fp_pf-8] +
  bit4 preset: getter still faults (value garbage).
- Frida live-attach WORKS (Gum patches DSC pf/SOV/
  abort fine; our mach_vm_protect kr=2 unresolved).
  23 SOV pairs clean, no AGpf/abort captured in
  windows (hooks land post-pf1; death downstream).
  Frida ctxTop key read broken -- ignore those.nd
- Root cause of pf1 (disasm update_attribute): push
  AG+0x3edc slot=sp+0x10|tag; abandoned inner evals
  skip restore AG+0x3fe0 -> slot dangles at stale
  inner ctx -> closure SOV writes wrong node.
- 484 closure-rerun + ctx array fabrication: silent
  death (sanitize correlation). 485 slot:=this
  (live UpdateStack) + rerun: AGFATAL464 x4 across
  relaunches, rerun commits (no TierB), death moves
  to generic ABORTPOP (other attrs' pf, LR unmatched).
- 486: AG464 tier extended to pf LR 0x6010
  (SOV type-mismatch inside closure), rerun budget
  4->16. Next: analyze 486 terminus; systemic
  slot repair on abandon is the deeper fix.

## touchlog486-487 addendum
- 486 AG464 tier +pf LR 0x6010, budget 16: generic
  ABORTPOP deaths dominate (app+0x1377f4 landing).
- 487 systemic slot repair at handler entry (fp walk
  for AG+0x3f44 frame -> slot:=this): AGSOT487 fires
  once, AGFATAL464=0 -- pf1 PREVENTED (closure SOV
  reads live ctx, commits). Death moves downstream:
  overlay DebugReplaceableView.body (ov+0x8660) ->
  swift_copyPOD -> swift_retain(0x43 garbage storage)
  fault core+0x3d8e20. LazyState still 0, winctx 0.
- Subagent mapping DebugReplaceableView app metadata
  size/offset + body ABI (6.2 vs 5.9 overlay).
- Frida live-attach works (Gum patches DSC); ctxTop
  key-object measurement was broken -- ignore.
- Seg487: 1350 lines/launch. Next: fix DRV storage
  layout/ABI per subagent, then LazyState verify.

## touchlog487b confirmation
- Repeat launch: 1350 lines, AGSOT487 x1,
  AGFATAL464=0 again (pf1 prevention stable).
- Death: overlay DebugReplaceableView.body
  swift_retain(0x43) core+0x3d8e20 (also via
  swift_copyPOD core+0x3dc724). DRV storage
  garbage in struct instance. Subagent mapping
  app-side DRV metadata size/offset + ABI.

## touchlog488-492 addendum
- 488 DRV body guard (overlay raw-word check ->
  EmptyView) + DRV488 handler probe. Overlay built
  w/ dynamic_lookup (new stdlib ref).
- 489: lazy.log proves [DRV] bogus x1 AND
  [LazyState] update materialize (tick-box FIRST
  reached; _lazyLog writes lazy.log not touches!).
  Death: copy-helper garbage-word retains ->
  swift_getTupleTypeMetadata storm -> DIELOG.
- 490/491 RETSKIP (retain resume at lr / singleton
  subst): bridgeObjectRetain resume goes wild,
  shorter segs. REVERTED in 492.
- 492 = 489 config: DRV bogus x2 total, AGSOT487
  prevents pf1, death at TupleMeta garbage-args
  storm (core+0x3e4e4c marching pc-step) -> DIELOG.
- Next: TupleMeta fault pop tier (493); watch
  lazy.log for LazyState setter activity + winctx.

## touchlog493-494 addendum
- 493 TUPOP tier (TupleMeta garbage pop, Any return):
  storm->single pop; wrong slot restore (pairs swapped,
  helper frame) -> immediate DSC fault.
- 494 TUPOP frame-walk + correct slot map: fires x6
  same site (caller retries instantiation, Any cached)
  -> death sig5 SIGTRAP DSC SwiftUI fallthrough.
- lazy.log: DRV bogus x4 total; LazyState materialize
  x1 (seg489 only). winctx still 0.
- Segs ~1350-2700 lines/launch-pair. Next: holistic
  downstream map subagent (TupleMeta retry loop,
  DRV parent copy origin app+0xaba68/3f9b0 chain).

## touchlog493-497 addendum
- downstream2 subagent: ROOT = compat binary decoder
  has no tuple ops ('_'/'t') -> NULL for 1054 tuple
  records; fallbacks feed pattern-buffer/PAC metas
  as elements to swift_getTupleTypeMetadata.
- 495 GM-interposer ASCII/InContext fallback added
  (TUPFB495 log never fires = fallback succeeds or
  bypassed; direct TupleMeta calls bypass GM).
- 496 SwiftUI brk#1 (fo 0x102a90) pop tier: fires x1,
  death moves to SwiftUI+0xaeacec (pacibsp).
- 497 BRK1POP canonical slot map: brk site unreached
  this launch; death SwiftUI+0x467e0 fault 0x1a8.
- lazy.log: DRV bogus x7, LazyState materialize x1.
  winctx still 0. Segs 1350-2700 lines.
- Next: tuple decoder ops + TupleMeta entry sanitize
  (subagent designs), SwiftUI fault-site map.

## touchlog498 addendum
- tuplefix design implemented: binary decoder '_'/ident/'d'/'t'
  ops + guarded_tuple_meta498 (real swift_getTupleTypeMetadata,
  elems plain array, req 0xff/0, patchTupleVWT). dec-tuple unusable x0.
- SwiftUI tiers: 0x467e0 guard (w8=0 skip), brk#1 redirect to
  fo 0x102938 x0=0 (787 clean return), aeacec redirect to caller
  fallback (AEC498 x1). TUPOP still x8 (direct TupleMeta calls
  bypass decoder/GM interposer). Death: SwiftUI epilogue garbage
  restore (x20=0xc0000000) -> DIELOG fallthrough.
- lazy.log: DRV bogus x9 total, LazyState x1. winctx 0.
- Zombie-diff subagent running (selectively-disableable
  additions vs typerec18 specimen) -- likely shortcut.
- TODO probe: mach_vm_protect VM_PROT_COPY for DSC patching
  (kr=2 failures 478/479; Gum patches DSC fine).

## touchlog502 R1 BREAKTHROUGH
- R1 (manual-init OFF both): MANUALCHECK=0,
  TUPOP493=0, AGFATAL464=0, winctx nz=9!
  windowWithContextId ctx=1110670607 -> UIWindow,
  key window 390x844 hidden=0, runtimer fired,
  HID inject+hitTest -> _UIHostingView<ModifiedContent
  <AnyView,RootModifier>>. Screenshot: black window
  frontmost (DRV EmptyView fallbacks blank body).
- Death: ~28 lines after window: SIGABRT in event
  dispatch (libc++abi/libobjc chain SwiftUI+0x1d1014)
  -> generic ABORTPOP app+0x1377f4 -> death.
- lazy.log 12 lines (DRV bogus x11).
- Next: bisect manual-init (struct-only 503),
  post-window abort tier, DRV copy root (S=0xa08
  field-record layout vs real-init offsets).

## touchlog502-510 addendum
- 502 R1 manual-init OFF: WINDOW (winctx nz=9/launch,
  key 390x844, hitTest hosting view). 503 struct-only
  reintroduces TUPOPx7 -> 504 both OFF restored.
- 505 FTPATCH fieldTypes shrink patch (trusted src).
  506 growth patches suspect (8->32 wrong metas)
  -> 507 shrink-only. Processes now live ~15-20s
  (watchdog) vs 1-3s before; black window frontmost.
- 508 R3 KP passthrough+no fabrication: neutral
  (KPWALK-2=0, no storm, content still empty).
- 509 R2 gmGuardReturn short-circuit: neutral
  (subs still 0). 510 DRV guard stack logging added
  (lazy.log stack= lines pending a bogus hit).
- Frida live (17.18 matched pair; NSArray bridge broken
  -> objc_msgSend pattern): hierarchy UIWindow>
  UITransition>UIDropShadow>_UIHostingView(subs=0).
  Body getter calls all happen <2s (pre-attach).
- DSC patching infeasible in-process (kr=2/4).
- Next: hvrows one-shot -> body box/DRV word live read.

## touchlog511-516 addendum
- 511 FTPATCH REMOVED (deadlock: field-record resolution
  re-enters init under runtime lock; Frida main-thread
  walk: platform lock wait <- layoutFromFieldRecord341
  <- compat_logInitBefore <- initClassMetadata2).
- 512 R5 hybridize off: neutral. 513 SharedKey tier ->
  515 moved before guardExact (GUARDLJ pre-emption).
- 514 ABORTPOP canonical x19-x26 restore (seg462 garbage
  was pair-swapped map).
- 516 dict-cluster tiers (0x19bb700 null-dest skip,
  0x22bb8 thunk pop): SELFLOOPDIE gone, winctx nz=9,
  hitTest x8. ABORTPOP462 x25 now sane stack ptr.
- lazy.log: DRV stack= captured: body <- witness thunk
  <- SwiftUI stub <- func_18a79f4f4+276 (normal eval).
  Bogus DRV word0=0x3b lives in AG storage (S layout).
- Window reliable-ish (Frida nwin=1 captures); content
  still blank (subs=0). Next: S pattern fieldTypes
  offline layout fix in patch.py (subagent).

## touchlog511-518 addendum
- 511 FTPATCH removed (deadlock under init lock).
- 512 R5 hybridize-OFF neutral (kept off).
- 513/515 SharedKey null-x25 tier (pre-guardExact).
- 514 ABORTPOP canonical restore. 516 dict tiers:
  SELFLOOPDIE gone in 516 (winctx nz=9, hitTest x8).
- 517 SEPOST sendEvent tier (unreached variance).
- 518 R4 LazyState plain-box revert: launch died
  pre-window SELFLOOPDIE (variance-inconclusive).
- Window: Frida nwin=1 in most captures; content
  subs=0 (DRV garbage -> EmptyView). DRV bogus
  stack: body<-witness<-SwiftUI+394760/315732/231472.
- S-layout offline subagent running (patch.py table).
- Variance dominates single launches (window ~50%).

## touchlog517-520 addendum
- 517 SEPOST sendEvent tier (unreached, variance).
- 518 R4 LazyState plain-box revert (neutral/var).
- 519 manualFieldLayout fallback: keep plausible tl
  size vs 64 (slayout runtime fix).
- 520 patch.py P1-P3 G template VWT 0xb08: applied,
  sampled launches die SELFLOOPDIE pre-window
  (variance race ~50% window vs SharedKey loop).
- Window launches (502/503/507-510/513/516 Frida):
  nwin=1, hosting subs=0 (DRV garbage), main thread
  stalls (watchdog ~20s) or post-window abort.
- Frida 17.18 matched pair OK; NSArray bridge broken
  (objc_msgSend workaround proven).
- Next: SharedKey cluster determinism (0x19bb700/
  0x22bb8/0x19a7274 chain), content via S layout
  runtime completion audit.

## touchlog517-525 addendum
- 517 SEPOST tier (sendEvent abort resume): gated
  524 successor-frame, 525 UIKitCore-chain. Suspect
  misfires on init B-frame aborts (517-524 deaths).
- 518 R4 plain-box -> 521 tick-box restored (e22832d).
- 519 fallback keeps plausible tl size (dead-ish).
- 520 P1-P3 patch -> 522 reverted (neutral).
- 523 SEPOST-off: WINDOWED (winctx+hitTest, death
  post-window abort generic pop x25 sane).
- 525 sample 3 launches: 1 alive-at-3s, 2 dead
  (SharedKey SELFLOOPDIE race ~66% pre-window).
- Frida: window nwin=1 reliable when alive; hosting
  subs=0; main thread stalls (watchdog ~20s).
- Next: SharedKey chain head 0x19a7274 tier,
  S runtime completion audit, SEPOST keep gated.

## touchlog521-530 addendum
- 521 R4 tick-box restored; 522 P1-P3 reverted;
- 523 SEPOST off: WINDOWED (winctx nz=9).
- 524/525 SEPOST gated (successor+UIKitCore),
  526 entry guard, 527 budget400: window rate
  collapsed (0/~10 sampled, SELFLOOPDIE carousel
  3f22e0<->19bee54<->3d89c0 x36 -> die at 401 too).
- 528 SEPOST fully off + 530 entry-guard off:
  window back (1/4 sampled, winctx nz=9, hitTest x8).
- 529 Sdump in window hook: S singleton CORRECT
  (kind 200, VWT size/stride 0xa08, FOV step 0x80).
  Garbage is downstream (Dependency clones/ModifiedContent).
- Subagent auditing ModifiedContent<DRV> layout path.
- Window rate ~25% (SharedKey carousel race).

## touchlog531-550 addendum
- 531/532 WAF probes: compat value-case completion never
  reached for WindowAppFeature (real completer path).
- 533/534 MC Any/size0 rejections: never fired.
- 535 ACCBAIL: DSC MC accessor never via call_accessor.
- 539 MCSZ probe: never fired (DSC-internal instantiation
  bypasses GM interposer post-builder path).
- 540-541 MC VMa GOT rebind: dyld load death (pre-ctor).
- 542/549 rebind removed: launches restored.
- 544 HVTREE in-process: hosting subs=0 confirmed.
- 547 GOT dladdr block: no log (removed 548).
- 550 runtime GOT patch WORKS (GOT550 orig=0x1a3b57fb8)
  but wrapper never entered in windowed launches:
  root MC metas via DSC-internal accessor, not app GOT.
- Disk was 100% full mid-540s (12GB uploads) - cleaned.
- Next: BRK-patch app size-read sites (0x2fb7c0) w/
  handler size correction; DSC helper 0x70568 unreachable.
- Window rate ~25% (carousel race), bogus +1/windowed.
