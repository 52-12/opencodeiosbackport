# OpenCode iOS — subsystem risk map for iOS 16.1 backport

Date: 2026-12-10. Research/mapping only — no code changed, no device used.
Sources: official source sparse checkout `C:\Users\BL\AppData\Local\Temp\opencode\opencode-mobile-ios\ios\`
(884 Swift files under `OpenCode/`; there is **no `Features/` directory** — top-level dirs are
`App Server Composer Drawer Session Transcript Media Voice Settings System Core Diagnostics Tuning Browser`),
research notes in `E:\opencodeiosbackport\work\notes\` (first-frame-path, pairing-networking-gaps,
hid-161-audit, canonical-fail, tasklocal-fault, backport-patterns, pattern-layout, status-touchlog104),
compat inventories `work/patch.py`, `compat/compat.c|compat.m|thunks.S|SwiftUIOverlay.swift|Observation.swift|AsyncStreamCompat.swift|Synchronization.swift`,
on-device censuses `work/missing.json` / `work/overlay_found.json`.

Risk legend: **OK** = present on 16.1 (exact signature). **Limping via compat** = rebound/shimmed but
semantically degraded or layout-fragile. **Missing shim** = imported symbol absent on 16.1, not rebound
(weak-import → jump-to-0 crash on first call). **Unknown** = cannot decide from static evidence; needs a launch.

## 0. Snapshot (why most risks below are still hypothetical)

- Latest status (touchlog240, `status-touchlog104.md:1166-1176`): KP computed walker **solved**
  (`KPWALK ok=1`, touchlog234 `:1064-1065`), TaskLocal clonepatch v2 + decoder `Sg` P1 fix landed
  (touchlog169 `:446-457`), manual `_DictionaryStorage<CacheKey,CachedValue>` meta works (touchlog198-200
  `:862-885`), FP-2/FP-3 overlay tokens nm-verified and rebound (touchlog171 `:429-434`), and
  `TaskLocal.withValue(isolation:)` forwarder shipped (touchlog170 `:427-428`).
- But **no launch yet has produced a window**: `windowWithContextId ctx` = 0 and `runtimer fired` = 0 in
  every recorded segment (`status-touchlog104.md:311-314`, `:919`); deaths still rotate through
  GUARDLJ heap-corruption sleds downstream of registration. Everything past first frame is therefore
  **unproven on device** even where the shim table looks complete. The two research notes that predate
  touchlog170/171 (first-frame §4 FP-2/FP-3, pairing §4 row 1) are superseded on those rows — see §11.

## 1. App launch / scene / window

Purpose: `@main` App → system SwiftUI scene graph → `UIWindow` hosting `AppView` per window.

- **Risk: Unknown (blocker).** `App.main`, `UIApplicationDelegateAdaptor`, `WindowGroup(for:)` are
  present on 16.1 (`research-first-frame-path.md:179-180`), but window creation depends on 16.1
  system-SwiftUI honouring `configuration.delegateClass = SystemSceneDelegate.self`
  (`OpenCode/System/Notifications/SessionNotifications.swift:525`, class at
  `OpenCode/System/Intents/QuickActions.swift:82` implements only the shortcut action, **no**
  `scene:willConnectToSession:`). Two hypotheses (SwiftUI restores its own delegate vs custom class
  wins and no window is ever made) are undecidable statically (`research-first-frame-path.md:257-290`, FP-1).
- Evidence: `OpenCode/App/OpenCodeApp.swift:15` (adaptor), `:163` (`WindowGroup(for: SessionWindowTarget.self)`),
  `:183-187` (Scene-level `onChange(of: scenePhase)`); scene manifest has no `UISceneConfigurations`
  (`OpenCode/Info.plist:139-143`, `research-first-frame-path.md:37`); `WindowRoot`/`WindowSceneProbe`
  at `OpenCode/App/SceneWindows.swift:385-464` (probe's `didMoveToWindow` is the first app-side proof a window exists).
- **Missing shim (multi-window only):** `UIWindowSceneStandardPlacement()` at
  `OpenCode/App/SceneWindows.swift:210` — 3 symbols missing in UIKit census, **not** in any
  `patch.py` rebind set (`research-first-frame-path.md:198,381-386`: site is in the
  `requestSceneSessionActivation:` helper, not first-window creation).
- Breaks if unaddressed: FP-1 → launch screen forever, no crash, indistinguishable from pre-window
  death. Placement → crash on “open new window” (iPad multi-window), not at launch.

## 2. SwiftUI rendering

Purpose: all UI — views, state wrappers, environment, lists, text input, glass/symbol chrome.

- **Risk: Limping via compat (structural).** Core wrappers are rebound to overlay tokens, not real
  16.1 implementations:
  - `LazyState` (9 syms, `patch.py:264-271`): overlay is a plain box with **no AttributeGraph signal**;
    pre-materialisation setter drops writes, getter re-evaluates the thunk, parent recreation resets
    (`compat/SwiftUIOverlay.swift:158-199`; `research-first-frame-path.md:183`). App root pattern uses it
    (`WindowRoot.__window` per first-frame §1.7; source `@State private var window = WindowStore()` at
    `OpenCode/App/SceneWindows.swift:389` compiles to it in the 6.2 binary).
  - `Bindable` (7 syms, `patch.py:257-263`) + no-op Observation registrar (`compat/Observation.swift:18-55`,
    9/9 rebound `patch.py:72-82`): `@Bindable var store` (`OpenCode/App/AppView.swift:12`) gets/sets work,
    but `@Observable` mutations never invalidate AG (`research-first-frame-path.md:184`). 588 Lazy/Bindable/
    Observable hits in source (121 files).
  - `DebugReplaceableView` (434 sites): cached-`AnyView` box freezes the first child value per storage
    (`compat/SwiftUIOverlay.swift:80-116`; first-frame §2).
  - `View.onChange(of:initial:)` (147 sites): rebound via 16.1 1-param `onChange` + `@State previous`
    (`compat/SwiftUIOverlay.swift:286-355`); pre-`onAppear` changes swallowed, `initial:true` fires late.
    `Scene.onChange` is an **identity** shim (`:312-332`) — scenePhase background work
    (`OpenCodeApp.swift:183-187`) silently never fires from the Scene level. View-level
    `onChange(of: scenePhase)` exists too (`OpenCode/App/AppView.swift:125`), partially mitigating.
  - `_Task{Value}Modifier2` (8 syms): overlay written but `#if compiler(>=6.0)` compiled out on device
    swiftc 5.9.2 and **absent from `patch.py`** (`compat/SwiftUIOverlay.swift:369-484`). The two root-path
    sites are behind `isOSVersionAtLeast(2,26,4)` and dead on 16.1 (first-frame §5.1), but the other
    ~18 sites are uncensused — any ungated live site crashes.
  - Glass: `glassEffect*` (28 missing syms) rebound to a **no-op modifier**
    (`compat/SwiftUIOverlay.swift:611-629`, syms `patch.py:223-230,249-254`); `UIGlassEffect` ObjC class
    stub-rebound (`patch.py:164`). Visual only.
  - Symbols: `SymbolEffect` family (15 syms) rebound to token defs (`compat/Symbols.swift:9-57`,
    `patch.py:43-58`); used via `.contentTransition(.symbolEffect(.replace))`
    (`OpenCode/App/AppView.swift:822`). Limping (no animation), not a crash risk if binding holds.
  - `TextRenderer`/`_TextRendererViewModifier` (8 syms): now token-shimmed (touchlog171,
    `patch.py:233-240`, `compat/SwiftUIOverlay.swift:855-902`) — identity modifier, plain text. Was FP-3.
  - `ContentUnavailableView` convenience inits: now rebound incl. `@_silgen_name` forged generic
    (`patch.py:231-232`, `compat/SwiftUIOverlay.swift:846-853`) — was FP-2 (zero-servers first screen).
- **Risk: Missing shim / Unknown (list & text paths).**
  - `ForEach.create` ×2 + `Section.create` (`research-backport-patterns.md:324-343`): **not** in
    `SWIFTUI_SYMS`. Whether ordinary `ForEach(data, id:)` (`OpenCode/App/AppView.swift:433`) lowers to
    `create` in the 6.2 binary is unverified — first list screen is the test.
  - `DragGesture(minimumDistance:coordinateSpace:)` init is in the SwiftUI missing set; app uses
    `DragGesture` widely (e.g. `OpenCode/Composer/AttachmentMenu.swift:472`). Which overloads the binary
    imports is unknown.
  - `TextField`/`Text`: `Text.foregroundStyle` rebound (112 sites, degrades non-`Color` styles to
    `.primary`, `compat/SwiftUIOverlay.swift:495-502`); raw `Text`/`TextField`/`SecureField` are iOS 13-15
    APIs — present. `List` section-spacing keys (`listSectionSpacing`, `UITraitBridgedEnvironmentKey`):
    missing, not rebound (first-frame §2) — crash on first use, usage unconfirmed.
  - `DynamicProperty._propertyStorageSize` (2 syms): missing; expected never queried by 16.1 AG
    (first-frame §2, FF-13) — cheap insurance, low risk.
- Breaks if unaddressed: frozen first frame (buttons/toggles fire, nothing re-renders), dropped
  scenePhase persistence, `.task(id:)` work never starting (SSE reconnect, cache prefetch), crash on
  first `ForEach.create`/section-spacing call.

## 3. Dependencies / DI

Purpose: TCA `DependencyValues` + `@Dependency` + `Sharing` `@Shared` boxes — the app's service locator.

- **Risk: Limping via compat (current wall, deepest layer reached but not passed).**
  - `DependencyValues` subscript is `TaskLocal`-backed: records
    `TaskLocal<DependencyValues>` (`0x1CF6C54`) and `TaskLocal<IssueReporting.IssueContext?>`
    (`0x1CF5164`) fail canonical lookup because 5.7's builder propagates 6.2 Abstract **pattern**
    pointers (`research-canonical-fail.md:21-38`); decoder dies at the `Sg` (Optional) step
    (`:270-288`). Current mitigation: generalized clonepatch (stamps `+0x50:=Any`, `+0x58:=0x10`,
    `+0x30:=48`) + P1 `Sg` pre-complete (touchlog169, `status-touchlog104.md:446-457`).
  - Registration chain `sub_101A159C4 → sub_101A02500` (SharedKey) still spins/dies downstream:
    Patch-A `ret` + Patch-B `nop cbz` in `work/patch.py:326-339`; GUARDLJ abandons leave locks held /
    stack corrupted (status touchlog224 `:974-988`, 229 `:1017-1034`).
  - `@Dependency(\.voiceCallLog)` at `OpenCode/App/OpenCodeApp.swift:17`; `DependencyKey` extensions are
    pervasively `TaskLocal`-registered (832 DI/Shared hits, 209 files).
  - `@Shared` boxes (`SharedKeys.swift:545-555` savedServer/savedServers are **Keychain** keys;
    `OpenCode/App/AppFeature.swift:55-56` `@Shared(.savedServer/.savedServers)`): `_PersistentReference`
    pattern metas are the PATMETA/hybridize population (`research-pattern-layout.md:33-168` — the
    `(pat+8>>21)` kind extraction bug produced metaclass-clone VWTs, fixed touchlog216
    `status-touchlog104.md:936-941`); `CachedValues`/`DictionaryStorage` needed a **manual meta**
    (touchlog198, `status-touchlog104.md:862-867`) and other dictionary types still allocate with
    Any-fallback strides → heap corruption sleds (`:910-916`, `:198-204` at `:1152-1160`).
  - `Environment<Observable>` (3 syms): missing, not rebound (`research-first-frame-path.md:190`);
    Perception-style recipe exists but unimplemented (`research-backport-patterns.md:305-322`).
    Root store is param-injected so likely moot at root — unknown for nested views.
- Breaks if unaddressed: process dies/spins in `OpenCodeApp.init` before any window (today's state);
  even past that, a wrong-stride `Dictionary` allocation anywhere in DI corrupts the heap silently.

## 4. Networking / pairing

Purpose: `GET /auth/connect/<code>` redemption race, SSE `/api/event`, REST transport, reachability.

- **Risk: OK at the wire level; limping in the retry/concurrency wrapper.**
  - `URLSession.data/bytes/upload/download(for:delegate:)` (+FTu), `AsyncBytes`/`AsyncLineSequence`
    machinery, non-isolation `AsyncIteratorProtocol.next` FTj: **present, exact-signature** on 16.1
    (Foundation missing set is only 7 syms, none networking) — `research-pairing-networking-gaps.md:38-43,87-98`.
    Source: SSE `bytes(for:)` + `for try await line in bytes.lines`
    (`OpenCode/Server/OpenCodeClient+Events.swift:615,634`), redemption race
    `withTaskGroup` + `GET /auth/connect/<code>` `.once`/15 s (`OpenCode/Server/OpenCodeClient+Connection.swift:38,52`),
    transport `data(for:)` (`OpenCode/Server/OpenCodeClient+Transport.swift:395-399`).
  - `NWPathMonitor`: all 19 Network syms rebound via `libswiftNetwork` overlay
    (`overlay_found.json` 19/19; `OpenCode/Server/NetworkPath.swift:162,199`). `NWConnection` TCP probe
    (`OpenCode/Server/ConnectionDoctor.swift:417`) rides the same overlay. `URLSessionWebSocketTask`
    (`OpenCode/System/ClientTools/ClientToolsClient.swift:428`) is iOS 13+ — present; voice-only.
  - **Was** top risk, now shimmed: `TaskLocal.withValue(isolation:)` (13 of 14 sites in
    `NetworkRetry.swift` — source `OpenCode/Server/NetworkRetry.swift:633-635,647-651` uses
    `isolation: #isolation`) — asm forwarder + Tu{128} shipped touchlog170
    (`compat/thunks.S:238-248`, `work/patch.py:88-89`). Caveat stands: generic/self slots were to be
    verified at two sites (§1.3 of pairing note) and it has never run past the launch wall.
  - `withTaskGroup/withThrowingTaskGroup(isolation:)` + concrete `Iterator.next(isolation:)`: forwarded,
    isolation pair dropped (`compat/thunks.S:179-236`; callers zero it today, so semantics preserved —
    a future non-nil executor would silently resume on the current executor; failure shape is hang).
  - Non-throwing `AsyncStream.makeStream` (18 sites incl. pairing monitor
    `OpenCode/Server/NetworkPath.swift:199`): shimmed (`compat/AsyncStreamCompat.swift:12-21`,
    `patch.py:68-70`). **Throwing** `AsyncThrowingStream.makeStream` (6 binary sites; source e.g.
    `OpenCode/Composer/LiveDictation.swift:180`): **missing shim**, Swift shim designed but not built
    (`research-pairing-networking-gaps.md:120,458-478` row 3). No pairing-region sites.
  - `AsyncIteratorProtocol.next(isolation:)` FTj dispatch (6 sites, dictation/clock): deliberately
    unshimmed, derivation contradicted by live capture (`compat/thunks.S:189-193`). SSE loop does
    **not** use it (uses present non-iso FTj) — residual SSE risk is witness completion through the
    compat interposers + weak-null `Failure` assoc accessors (`research-pairing-networking-gaps.md:423-463`).
  - `String.data(using:allowLossyConversion:)` (1 binary site, unattributed): missing exact mangling;
    conceivably the Basic-auth token encoding — site region argues against (`:280-291`). Cheap
    forwarder catalogued, not yet built.
- Breaks if unaddressed: crash/hang mid-redemption **burns the single-use code** (server spends on GET
  arrival; `RetryPolicy.once` never resends — `OpenCodePairingLink.swift:20-26` even avoids preview
  prefetch for this reason). Post-pairing: “paired, then frozen” SSE.

## 5. Concurrency

Purpose: Tasks/actors everywhere (940 hits, 282 files); app compiled Swift 6, `defaultIsolation=.mainActor`
(`Project.swift:166`).

- **Risk: Limping via compat.**
  - `@MainActor`, actors, `Task`/`Task.detached`: 5.5-5.7 APIs, present. `CheckedContinuation`/
    `withCheckedContinuation` used in source (e.g. `OpenCode/Composer/ComposerFileImport.swift:94`,
    `OpenCode/Core/CancellableTaskGate.swift:23`) — C continuation runtime present on 5.7
    (`research-pairing-networking-gaps.md:133-138`); note the binary census found zero `withChecked*`
    imports, so source/binary skew here is itself worth one nm check.
  - `Synchronization.Mutex/_Cell/Atomic` (236 source hits; `import Synchronization` e.g.
    `OpenCode/Composer/ComposerPersistence.swift:269`): framework is iOS 18+, all 5 metadata syms
    rebound (`patch.py:60-66`) to layout-mirror structs (`compat/Synchronization.swift:10-24`).
    Locking is compiler-inlined at fixed offsets — divergence = silent corruption
    (`research-pairing-networking-gaps.md:258-278`).
  - `swift_task_deinitOnExecutor` (44 sites): shimmed to run on main queue regardless of executor
    (`compat/compat.c:7509`); `swift_task_isCancelledWithFlags`: flags ignored (`:7557`).
  - `TaskLocal` init/get/withValue core paths: present symbols, limping **metadata** (see §3).
  - `@isolated(any)`/`sending` action types (`_TaskModifier2`): need Swift 6 compiler — see §2.
  - GlobalActor/TaskExecutor descriptor: signature audit fixed `diffKind` forwarding
    (touchlog170, `status-touchlog104.md:423-428`); non-nil executor preference would deref a
    descriptor whose presence on device is unverified (`research-backport-patterns.md:77-78`).
- Breaks if unaddressed: redemption-race hangs, Mutex-layout corruption surfacing anywhere
  (incl. mid-pairing), deinit starvation if main queue wedges.

## 6. Persistence / storage

Purpose: servers/credentials (Keychain), preferences (`@Shared` over defaults/file), caches, Codable JSON.

- **Risk: OK (APIs) / limping (`@Shared` machinery).**
  - No SwiftData/CoreData anywhere (0 hits). `SecItem*` present (Security census 0 missing):
    `OpenCode/Core/KeychainStorage.swift:35,51`, Keychain `SharedKey` at
    `OpenCode/Core/Keychain.swift:16` + `OpenCode/Core/SharedKeys.swift:545-555`.
  - `UserDefaults`, `FileManager`, `JSONEncoder/Decoder`, `Codable`: Foundation present except 7 syms —
    `AttributedString.CharacterView` ×4, `Date >=`/`<=` ×2, `String.data(using:allowLossyConversion:)`
    (`work/missing.json` Foundation). Markdown/date paths touching those crash.
  - `@AppStorage`/`@SceneStorage`: 0 missing SwiftUI syms; no stored field on root types
    (first-frame §2). Actual path is in-binary `Sharing` over defaults/keychain/files — correctness
    rides §3's metadata machinery (`SharedKey` registration is the current wall).
  - File-backed caches (transcript cache prefetch `OpenCode/App/OpenCodeApp.swift:51-53`,
    `VoiceCallLogRecorder` directory `OpenCode/Voice/VoiceCallLog.swift:215-216`): plain Foundation IO.
- Breaks if unaddressed: lost session tokens (re-pair required), corrupted cache on wrong-stride
  dictionary writes, crash if a `Date >=` comparison executes.

## 7. Input (touch / gestures / keyboard)

Purpose: finger → buttons; drawer/composer gestures; hardware-keyboard tracking.

- **Risk: Unknown (never exercised — no window has ever existed in a modern launch).**
  - App source has **zero** IOHID/BKSHID references (verified 0 hits): all HID handling is compat-side
    diagnostics/injection (`compat/compat.m:385-451` ladder: BKSHID callback `:133-148`, IOHID tap
    `:202-243`, `_enqueueHIDEvent:` `:408`, `_windowWithContextId:` `:411`, synthetic `injectTouch` `:286-321`).
  - 7/8 ladder rungs exist on 16.1; `-[UIEventFetcher ingestHIDEvent:]` does **not** (SimRun iOS 27.1
    name; 16.1 filters live inside `_receiveHIDEvent:`) — `research-hid-161-audit.md:14-43,57-67`.
    Correct post-filter rung `eventFetcherDidReceiveEvents:` is unhooked.
  - Ranked silent eaters once UI renders: wedged main runloop → `ctx==0` window → backboardd Gate-1
    misrouting → fetcher filter (unobservable gap) → window-server hit-test / stale-AG absorption
    (`research-hid-161-audit.md:185-200`). The last is the SwiftUI-shim symptom: delivery proven,
    button dead.
- **Keyboard: Limping.** `DrawerKeyboardMonitor` (`OpenCode/Drawer/DrawerPeek.swift:171-230`) observes
  `keyboardWillShow/WillChangeFrame/DidChangeFrame/DidHide` (iOS 14 APIs, present) and is forced at
  launch (`OpenCode/App/OpenCodeApp.swift:72`) — but it is `@MainActor @Observable`, so with the no-op
  registrar its `isKeyboardOnScreen` changes won't redraw the drawer. Gesture recognizers
  (`UITapGestureRecognizer` etc.) are plain UIKit — present, subject to the HID gates above.
- Breaks if unaddressed: visually-rendered app that ignores fingers (worst case) or a drawer that
  misplaces itself over/under the keyboard.

## 8. Media (voice / dictation / photos / camera)

Purpose: voice calls (WebRTC/WebSocket), on-device dictation, photo/camera attachments.

- **Risk: Missing shim (dictation, location-adjacent) / Unknown (WebRTC).**
  - **Dictation — missing shim.** On-device engine is iOS 26 `SpeechAnalyzer`/`SpeechTranscriber`
    (`OpenCode/Composer/DictationClient.swift:8,368,370`; `AnalyzerInput` stream `:324`).
    Speech census: **49/49 missing, 0 found in overlay** — no `SFSpeechRecognizer` fallback in source.
    First mic press → jump-to-0 crash. (`NSSpeechRecognitionUsageDescription` present,
    `OpenCode/Info.plist:114-115`, but 16.1 has no such engine.)
  - **Voice audio — mostly OK.** `AVAudioSession`/`AVAudioEngine` are iOS ≤16 APIs
    (`OpenCode/Voice/VoiceAudioEngine.swift:181`, `OpenCode/Composer/DictationAudio.swift:690`);
    AVFAudio missing only `AVAudioApplication` class (1). `VoiceCallLogRecorder` itself is pure
    Swift + `Mutex` + `DispatchQueue` + files (`OpenCode/Voice/VoiceCallLog.swift:152,186-212`) —
    limps only via §3/§5.
  - **WebRTC — Unknown.** Package `stasel/WebRTC 154.0.0` (`Project.swift:41`), `import WebRTC`
    (`OpenCode/Voice/LiveRTC.swift:6`), first choice in `LiveClient` (`OpenCode/Voice/LiveClient.swift:19-31`).
    `patch.py:660-662` rebinds the WebRTC framework binary with **no overlays** and only plist
    `MinimumOSVersion` is rewritten (`:624-627`) — Mach-O minos / iOS-26 API use inside WebRTC is
    unexamined. Fallback is WebSocket (`URLSessionWebSocketTask`, present).
  - **Photos/camera — OK/limping.** `PhotosUI` 5 missing, 5/5 found in `libswiftPhotosUI` overlay;
    `PHPhotoLibrary` present. Camera `AVCaptureSession`/`AVCaptureDevice.requestAccess`
    (`OpenCode/Settings/PairingScanner.swift:78`, `OpenCode/Composer/AttachmentCameraView.swift:432-435`)
    present; sole AVFoundation gap is `AVCaptureDeviceRotationCoordinator` class (iOS 17) — crash
    only if imported on a live path (unconfirmed).
  - Throwing `AsyncStream.makeStream` (dictation/voice streams) — missing, see §4.
- Breaks if unaddressed: dictation crash on first press; voice calls either crash in dyld/WebRTC
  init or silently fall back to WebSocket; camera rotation-coordinator null-class crash (if used).

## 9. System integration

Purpose: notifications, deep links/QR pairing, pasteboard/share, Live Activities, intents, permissions.

- **Risk: Mixed — several missing shims, extensions stripped by construction.**
  - **Extensions do not ship in the patched IPA:** `work/patch.py:633` deletes `PlugIns/` (Share,
    NotificationService, Widgets targets defined at `Project.swift:52-129`). Consequences: share-sheet
    *into* the app is dead (main-app share *sending* via `System/Share/*` + URLSession still rides §4);
    encrypted-notification decryption (`OpenCodeNotifications/NotificationService.swift`) never runs;
    Live Activity UI (widget bundle) absent even if ActivityKit calls succeeded.
  - **Live Activities — missing shim.** ActivityKit missing 6 (`Activity.request/update/end` FTjTu,
    `Content` staleDate) with no overlay entry; source clients at
    `OpenCode/System/LiveActivity/*LiveActivityClient.swift`. Also `NSSupportsLiveActivities`
    (`OpenCode/Info.plist:112-113`) is fine on 16.1, but the calls themselves are weak-null.
  - **AppIntents — missing/unknown.** 29 AppIntents syms missing (newer `AppIntent` requirements,
    `LiveActivityIntentMp`, `IndexedEntity`), no overlay. `AppShortcutsProvider` itself is iOS 16 —
    whether registration at launch touches a missing requirement is unknown.
  - **WidgetKit controls — missing shim.** 3 syms (`ControlCenter`, iOS 18);
    `OpenCode/System/Intents/SystemIntegrationClient.swift:272` calls `ControlCenter.shared.reloadControls`.
    Crash if that path runs.
  - **Location share — missing shim.** `CLLocationUpdate.liveUpdates()` + `CLServiceSession`
    (`OpenCode/Composer/SharedLocation.swift:197,228`): CoreLocation 18/18 missing, `_LocationEssentials`
    3 ObjC classes missing, no shim. Crash on first location share.
  - **Notifications (main app) — OK APIs, limping routing.** `UNUserNotificationCenter` present
    (UserNotifications 0 missing); delegate at `OpenCode/System/Notifications/SessionNotifications.swift:503-567`;
    delivery into stores rides §3 DI + `SystemActionInbox`. APNs entitlement (`aps-environment`,
    `OpenCode/OpenCode.entitlements:11-12`) under TrollStore fake-signing is **unknown** (push may
    simply never arrive — silent, acceptable for pairing tests).
  - **Deep links / QR / pasteboard — OK APIs.** URL schemes `opencode`/`opencode-ios`
    (`OpenCode/Info.plist:147-158`), `.onOpenURL` (`OpenCode/App/AppView.swift:129`), pairing decode
    (QR JSON, deep-link, `opencode.ai/pair` fragment) at `OpenCode/Server/OpenCodePairingLink.swift:97-158`,
    QR scan via `AVCaptureDevice` (`OpenCode/Settings/PairingScanner.swift:49,78`), `UIPasteboard`
    pairing paste (`OpenCode/App/AppFeature+Servers.swift:62`). All Foundation/UIKit iOS ≤16 surface;
    failure mode is routing (§3), not symbol absence. `AssociatedDomans applinks:opencode.ai`
    (`OpenCode.entitlements:5-8`) — universal-link verification under sideload signing unknown.
  - **Background modes — OK, narrow.** `UIBackgroundModes=[audio]` only (`OpenCode/Info.plist:116-119`);
    **zero** `BGTaskScheduler` registrations in source. Long work uses
    `UIApplication.beginBackgroundTask` assertions (`OpenCode/Core/BackgroundTaskClient.swift:32`,
    `OpenCode/Composer/PromptOutbox.swift:901`) — present iOS 4+ APIs.
  - **Local Network permission — OK.** Prompt string present (`OpenCode/Info.plist:110-111`, iOS 14+);
    ATS local-networking exceptions (`:46-97`) use keys 16.1 ATS understands. Callout remains
    operational: on first `NWPathMonitor`/LAN connect the 16.1 prompt appears exactly as on 26.
  - **Entitlements — Unknown under sideload.** Keychain groups + app group
    (`OpenCode/OpenCode.entitlements:13-22`) with TrollStore/AppSync signing: keychain access-group
    mismatch would make `SecItem*` return `errSecMissingEntitlement` → saved servers read as empty
    (silent re-pairing loop), not a crash. Needs one on-device probe.
- Breaks if unaddressed: dead Live Activities/share-in/push-decrypt, crashes on location share and
  control reloads, possible silent credential loss from keychain groups.

## 10. Diagnostics / logging

Purpose: `AppLog` (os.Logger), MetricKit payload store, diagnostics journal/traces, problem reports.

- **Risk: OK (`AppLog`) / Unknown (`MetricKit`).**
  - `AppLog` wraps `os.Logger` (`OpenCode/Core/AppLog.swift:25-29`, subsystem `ai.opencode.mobilecode`);
    OSLog/libswiftOSLog censuses are 0-missing. 412 diagnostic hits app-wide. Caveat: the
    autoclosure-log helper is the `0x44f6c8` brk cluster repeatedly rescued by the handler
    (touchlog149-151, `status-touchlog104.md:260-280`) — logging itself is a fault source only via
    corrupt incoming state, not API absence.
  - **MetricKit — unknown.** 47 syms missing, 0 in overlay. `MetricKitClient.liveValue.start()` runs at
    launch (`OpenCode/App/OpenCodeApp.swift:76`). The modern `MetricManager` async streams are gated
    `#if compiler(>=6.4)` + `#available(iOS 27.0)` with legacy `MXMetricManager.shared.add(self)`
    fallback (`OpenCode/Diagnostics/MetricKitClient.swift:312-346`) — if the availability check is
    honoured at runtime, 16.1 takes the present legacy path; if descriptor completion eagerly
    materializes the new-API types, launch crashes. Static evidence cannot decide.
  - `MetricKitStore` persistence (Application Support files, JSON `Codable`,
    `OpenCode/Diagnostics/MetricKitClient.swift:67-127`) is plain Foundation — OK once started.
  - Charts (6 missing syms): **zero usage** in app source — irrelevant unless a dependency imports it.
- Breaks if unaddressed: launch-time crash from MetricKit registration (worst case), or silently
  empty diagnostics (acceptable).

## 11. Compat shim inventory (what "limping" is made of)

| Mechanism | Where | Covers |
|---|---|---|
| Load-command overlays (system `libswift*` found on device) | `patch.py:400-412,604-609`; `overlay_found.json` | UIKit 101/173, CoreGraphics 23/23, Network 19/19, PhotosUI 5/5, WebKit 5/5 |
| Hand rebind sets | `patch.py:21-66` (TRAITS/SYMBOLS/SYNC), `:68-82` (CONCURRENCY/OBS), `:85-171` (SHIM_SYMBOLS), `:175-272` (SWIFTUI_SYMS) | traits 20, symbols-effect 15, synchronization 5, observation 9, SwiftUI ~97, runtime interposers ~45 |
| Swift overlay dylibs | `compat/SwiftUIOverlay.swift` (958 lines), `Observation.swift`, `Synchronization.swift`, `Symbols.swift`, `UIKitTraits.swift`, `AsyncStreamCompat.swift` | token types + no-op/identity behaviors cited above |
| Asm trampolines | `compat/thunks.S` (425 lines): Array reserveCapacity family `:28-94`, isolation `next()` `:179-236`, `TaskLocal.withValue` `:243-248`, Tu records `:261-303` | 6.2→5.7 ABI adapters |
| C interposers + handler | `compat/compat.c` (7633 lines): metadata/keypath/witness interposers (`swift_once:2820`, `swift_checkMetadataState:5631`, `swift_getSingletonMetadata:5734`, `swift_beginAccess:5896`, `swift_task_deinitOnExecutor:7509`, …), clonepatch `Sg` fix, GUARDLJ/handler rescues | the 5.7↔6.2 metadata bridge (§3) |
| ObjC swizzles/injection | `compat/compat.m:385-451` (touch ladder + SimRun injection), `:286-321` | input diagnostics (§7) |
| Binary patches | `patch.py:319-345` (159C4 BRK probe, 02500 `ret`, `cbz` nop, BEDAC BRK), `:633` PlugIns removal, `:624-627` minos→16.1 plist | registration loop-break (§1,§3,§9) |
| Force-weak imports | `patch.py:611-622` (all unresolved missing → weak) | everything not above resolves NULL — first call jumps to 0 |

Censuses (`work/missing.json` totals): SwiftUI 398 missing/2170, UIKit 173/398, libswiftCore 75,
MetricKit 47/55, Speech 49/49, Concurrency 33/207, AppIntents 29/200, CoreGraphics 23/113,
CoreLocation 18/18, Network 19/19, Symbols 15 (dylib absent), Observation 9 (absent),
Synchronization 5 (absent), Foundation 7/847, Charts 6, ActivityKit 6, WebKit 5, PhotosUI 5,
WidgetKit 3, `_LocationEssentials` 3, plus singles (AVFoundation rotation coordinator, CryptoKit
P256 agreement, MapKit reverse-geocode request, `MADimFlashingLightsEnabled`).

Deliberately **not** shimmed (weak-null, crash-if-called): throwing `makeStream` (6 sites),
iso `AsyncIteratorProtocol.next` FTj/FTq + ext default (7), `Failure` Tn/Tl + `Scs.Continuation` Mc
data syms, `TaskLocal.withValueImpl(isolation:)` (1, IssueReporting only), `_Task{Value}Modifier2`
(8, root sites gated), `UIWindowSceneStandardPlacement` (3), `registerForTraitChanges` (2 of the
44 UIKit trait syms not in TRAITS_SYMS), `ForEach.create`/`Section.create`,
`Environment<Observable>` (3), `listSectionSpacing`/`UITraitBridgedEnvironmentKey` (7),
Speech (49), CoreLocation (18), MetricKit modern types (47), AppIntents newer reqs (29),
ActivityKit (6), WidgetKit ControlCenter (3), `String.data(using:allowLossyConversion:)` (1),
`Date >=`/`<=` (2), `AttributedString.CharacterView` (4).

## 12. Top-10 unknown risks (ranked: blast radius × uncertainty)

1. **FP-1 `delegateClass = SystemSceneDelegate` on 16.1 SwiftUI** (§1). If 16.1 honours the custom
   delegate class, no window is ever created — total failure, no crash, no log. Decider: one
   `compat.m` swizzle logging `configuration.delegateClass` + `SystemSceneDelegate.init` on next launch
   (`research-first-frame-path.md:280-288`).
2. **DI/TaskLocal registration completion past touchlog240** (§3). Clonepatch + `Sg` P1 + KP-solved got
   deepest yet, but `winctx` is still 0 and deaths rotate through GUARDLJ corruption. Unknown whether
   the next wall is another metadata shape or the first-frame FP set. Everything below is gated on this.
3. **`ForEach.create` / `Section.create` lowering** (§2). If the binary's ordinary `ForEach` inits
   import the missing `create` statics, the first list (zero-servers screen) crashes despite FP-2/FP-3
   fixes. One `nm`/stub check settles it; recipe ready (`research-backport-patterns.md:334-343`).
4. **HID Gate-1/Gate-3 + stale-AG button death** (§7). Even with a window, real fingers may route to
   SpringBoard or drop on `ctx==0`, and synthetic injection shares the ctx/runloop prerequisites.
   The ladder has never fired; `ingestHIDEvent:` rung is void on 16.1. First render-capable launch is
   the first real test (`research-hid-161-audit.md:33-38,195-200`).
5. **MetricKit launch path** (§10). `start()` runs during `OpenCodeApp.init`; 47 missing syms with an
   `#available(iOS 27)` gate that has never been exercised on 16.1. Cheap to neutralize (stub
   `MetricKitClient.liveValue.start`) if it bites.
6. **WebRTC framework minos/API surface** (§8). `patch.py:660` patches it with no overlays and only
   plist minos rewritten. Voice call start may dyld-fail or crash; the WebSocket fallback path's
   robustness to that failure timing is unknown.
7. **`registerForTraitChanges` + trait-bridge keys** (§2). Used at
   `OpenCode/Composer/AutocompleteViews.swift:567`; 2 syms missing, unshimmed — crash on first
   appearance of that view, post-window. Theme registration is the surrounding watchlist
   (first-frame §2 tail).
8. **SSE witness completion** (§4). `bytes.lines` iteration needs a generic conformance the 5.7
   runtime may refuse to instantiate through the interposers, plus weak-null `Failure` accessors.
   Presents as paired-then-frozen — could be misread as a server/network fault.
9. **AppIntents registration touching missing requirements** (§9). 29 syms missing; if
   `AppShortcutsProvider` registration eagerly completes `LiveActivityIntent`/`IndexedEntity`
   conformances, launch or first shortcut refresh crashes. Static call-graph does not decide.
10. **`String.data(using:allowLossyConversion:)` site ownership** (§4/§6). One unattributed binary
    site (`0x4ddec0`); if it is Basic-auth/token encoding, the first redemption crashes *after* the
    server may have spent the code. Region argues against; exclusion forwarder is one line.

Runners-up (known-missing, certain-crash-if-called, lower blast radius because feature-scoped):
SpeechAnalyzer dictation (49), `CLLocationUpdate` location share (18), ActivityKit Live Activities (6),
`UIWindowSceneStandardPlacement` multi-window (3), `ControlCenter.reloadControls` (3),
throwing `AsyncStream.makeStream` (6), `Environment<Observable>` (3, root probably moot),
`DragGesture(coordinateSpace:)` overload, `Date >=`/`<=` + `AttributedString.CharacterView` in
markdown rendering.
