# SwiftUI iOS 16.1 probe app

Minimal native SwiftUI app to isolate one question:

> Does **stock** iOS 16.1 DSC SwiftUI render a simple hierarchy
> (NavigationStack > ScrollView > VStack > Text/Button)?

This gives a baseline to compare against the patched OpenCode binary
whose `_UIHostingView` has `subs=0` (no subviews / blank render).

Plain SwiftUI/UIKit only. No external dependencies, no storyboard,
no entitlements, no assets catalog.

## Files

| File | Purpose |
|---|---|
| `ProbeApp.swift` | `@main` App; WindowGroup > ZStack-if/else-on-@State > NavigationStack hierarchy under test |
| `Info.plist` | Bundle id `com.probe.swiftui161`, executable `Probe`, `MinimumOSVersion 16.1`, `APPL`, portrait only |
| `build-probe.sh` | macOS-only build: `swiftc` arm64 iOS 16.1 binary, assembles `Payload/Probe.app`, zips `Probe.ipa`, `ldid -S` if available |

## Build (macOS runner with Xcode / iPhoneOS SDK)

```bash
cd probeapp
chmod +x build-probe.sh

# Default: SDK via xcrun
./build-probe.sh

# Explicit iPhoneOS 16.5 SDK:
IPHONEOS_SDK=/path/to/iPhoneOS16.5.sdk ./build-probe.sh
```

The script runs, in essence:

```bash
swiftc -parse-as-library \
  -target arm64-apple-ios16.1 \
  -sdk "$SDK" \
  ProbeApp.swift \
  -framework SwiftUI -framework UIKit \
  -lswiftCore \
  -o build/Payload/Probe.app/Probe
# + Info.plist, ldid -S (or ad-hoc codesign fallback), zip -> Probe.ipa
```

Requires `swiftc`, `zip`, and optionally `ldid`
(`brew install ldid` on the runner, or place `ldid` on `PATH` / set `LDID=/path/to/ldid`).

## Install on device (pick one)

**TrollStore:** copy `Probe.ipa` to the device (Files / AirDrop / ios-mcp upload),
open it with TrollStore, tap **Install**. Fake-signing is tolerated; the
script's `ldid -S` ad-hoc signature is understood by TrollStore.

**ios-mcp (on the host):** upload the IPA bytes, then install by device path:

```
POST /upload_file  (X-Filename: Probe.ipa, body = Probe.ipa bytes)
-> returns a device path under /var/mobile/Library/Caches/ios-mcp-uploads
install_app(path=<that path>)
```

Then launch `com.probe.swiftui161`.

## What to observe

Launch the app and screenshot it. **Pass** looks like:

- Navigation bar title **"Servers"**.
- Body text: *"Pick up where you left off, or pair another computer."*
- Two buttons: **"Add Server"** and **"Scan Code"**.
- Tapping either button swaps (via the ZStack if/else on `@State`) to a
  "Pairing" screen with a **"Back to Servers"** button; tapping that
  returns to the Servers hierarchy. This proves the conditional branch
  swap renders, not just the first branch.

**Fail** (blank/black window, `_UIHostingView` subs=0-style symptom) on
this stock probe would point at the DSC/SwiftUI runtime itself rather
than at anything OpenCode-specific. A working probe + blank patched
binary isolates the fault to the patch/binary.

## Notes on iOS 16.1 API availability

- `NavigationStack` / `navigationTitle`: iOS 16.0+ — OK on 16.1.
- `Button("...") { }`: title-only initializer, iOS 15.0+ — OK.
- `Color(uiColor: .systemBackground)`: iOS 14.0+ — OK. (The shorthand
  `Color(.systemBackground)` as written in some snippets does not
  type-check against `UIColor`-expecting initializers in all SDKs;
  the explicit `uiColor:` label is the safe 16.x spelling.)
- `@main` / `WindowGroup` modern lifecycle: iOS 13+/14+ — no scene
  manifest or storyboard needed in `Info.plist`.
- Build target `arm64-apple-ios16.1` against the 16.5 SDK: compiling
  with a newer SDK while targeting 16.1 is fine for these APIs; none
  of the APIs above were introduced after 16.1.
