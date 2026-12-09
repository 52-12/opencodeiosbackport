# Debug tools — touchlog159 (IMGMAP + persistent sampler + gdbsnap)

Logging/diagnostic changes only. No handler rescue logic, interposer
policies, or patch.py BIN_PATCHES were touched (verified in diff).

## 1. Module-map dump (compat.c)

`imgRangesInit()` now also records, per image, the original dyld index
(`origIndex`, surviving the base-sort) and the mach-header segment span
(`segSize`, computed by new `imgSegSize()`: max(vmaddr+vmsize) −
min(vmaddr) over non-__PAGEZERO LC_SEGMENT_64s; slide/shared-cache
independent because it is vmaddr-relative). The handler's lookup ranges
(`base`..`end`, next-image-base delta) are unchanged — `segSize` is
log-only.

Immediately after `imgRangesInit()` fills the table, the
`init_decGuard` constructor calls new `imgMapDump()`, which writes one
line per captured image to touches.log via the existing `decLogFd()`:

```
IMGMAP <dyld_index> <base_hex> <size_hex> <name>
```

Size is the segment span when parsable, else (end − base). Bounded by
the existing 160-entry table (observed: exactly 160 lines/launch, i.e.
the cap is hit; images beyond the cap at ctor time are not dumped).
Images loaded after the constructor are not in the map.

Resolve a raw address offline: find the IMGMAP line with
base ≤ addr < base+size; offset = addr − base. (FATALIMG/FATALFP
attribution uses the next-base lookup ranges and can misattribute
addresses in inter-image gaps — see caveat under Test evidence.)

## 2. Sampler persistence (compat.c)

`sampArm()` now takes a `slow` flag. `sampAlarmHandler` re-arms every
100 ms for the first 50 alarms (unchanged fast phase), then re-arms at
2 s indefinitely instead of stopping. `sampHandler`'s async-signal-safe
manual-hex SAMP writing is unchanged. Expected steady-state volume
when alive: ~14 SAMP lines / 2 s. `sampAlarms` (sig_atomic_t) keeps
counting; the slow branch is taken for every alarm after the 50th.

## 3. work/gdbsnap.py — all-thread read-only GDB-RSP snapshot

On-device Python client patterned after gdbwalk2.py. debugserver must
run on-device (it is IP-bound); the client also runs on-device:

```
# on device (background):  debugserver_azj15 192.168.50.30:12345 --attach=<pid>
# on device:               /var/jb/usr/bin/python3 /var/mobile/gdbsnap.py
# optional overrides:      gdbsnap.py [host] [port]   (default 192.168.50.30 12345)
```

Per thread it enumerates via qfThreadInfo/qsThreadInfo, selects with
Hg, reads registers with g (arm64 layout x29=fp, x30=lr, x31=sp,
x32=pc), then FP-walks up to 20 frames via m packets, PAC-stripping
exactly as gdbwalk2 (mask 48-bit, then if > 0x7fffffffff mask 39-bit).
One JSON object per line:

```
{"tid": "1", "pc": "0x...", "lr": "0x...", "sp": "0x...", "fp": "0x...",
 "frames": [{"fp": "0x...", "next": "0x...", "ret": "0x..."}, ...]}
```

Read-only by construction: only ?, qfThreadInfo, qsThreadInfo, Hg, g,
m are ever sent — never continue/step/write/detach. The socket is
closed in a finally block. Per-thread failures emit an entry with an
"error" field and the walk continues with the next thread.

Local validation: exercised against a mock RSP server (2 threads,
canned registers/frames). Output parsed correctly; PAC strip verified
(lr 0xc91b050103b007dc → 0x103b007dc); captured client packets were
only ?, qfThreadInfo, qsThreadInfo, Hg, g, m… (no c/s/M/G/D/X/v).

On-device test: **pending** — see Device blocker below. gdbsnap.py was
uploaded to /var/mobile/gdbsnap.py via upload_file before the outage.

## Build (touchlog159)

The clang one-liner is not actually recorded in
notes/status-touchlog104.md (searched); reconstructed from build.sh +
device artifacts (/var/mobile sources, prebuilt hooks.o), all resident
on device except compat.c, uploaded as in previous rounds:

```
curl -H "X-Filename: compat.c" --data-binary @compat/compat.c \
  http://192.168.50.30:8090/upload_file
cp /var/mobile/Library/Caches/ios-mcp-uploads/<uuid>-compat.c /var/mobile/compat.c
cd /var/mobile && SDK=/var/jb/usr/share/SDKs/iPhoneOS.sdk && \
clang -target arm64-apple-ios16.0 -O2 -dynamiclib \
  -install_name @executable_path/Frameworks/libiOS16Compat.dylib \
  -Wl,-undefined,dynamic_lookup -framework UIKit -framework Foundation \
  $SDK/usr/lib/swift/libswiftCore.tbd $SDK/usr/lib/swift/libswift_Concurrency.tbd \
  $SDK/usr/lib/libc++.tbd \
  -o libiOS16Compat159.dylib \
  compat.c compat.m chkstk.S rr.S thunks3.S ts5_newbuffer.c typeref_table.c hooks.o \
  obs/libswiftSwiftUI.dylib libswiftSymbolsCompat.dylib libswiftUIKitCompat.dylib
ldid -S libiOS16Compat159.dylib
```

The resulting LC_LOAD_DYLIB list matches touchlog158's dylib exactly
(same 11 deps, same order — the three .tbd inputs were positioned to
reproduce libswiftCore/libswift_Concurrency/libc++ placement).
Packaged with work/patch.py → OpenCode-1.0.2-ios16.1-touchlog159.ipa
(contained dylib verified to carry the IMGMAP format string), served
from the PC on :8000 and installed via TrollStore
(apple-magnifier://install?url=http://192.168.50.108:8000/…ipa — sheet
confirmed by screenshot, Install tapped; no "Install Error 171"
dialog appeared; install completed back to the TrollStore Apps list).
Installed bundle dylib verified post-install to contain IMGMAP
(TrollStore re-sign changes its size/hash). ios-mcp install_app was
NOT used, per instructions.

Note on inputs: device-resident sources were used for everything
except compat.c, as in previous rounds. One discrepancy found:
device ts5_newbuffer.c hashes to the older 9ef6a55 version, while repo
HEAD is 42ea65b ("Ts5 dlsym underscore fix"). touchlog159 therefore
matches the touchlog158 device build inputs; aligning the device copy
is a separate decision, not made here.

## Test evidence (5 launches via uiopen --bundleid ai.opencode.mobilecode)

Data container …/BDA0CCDF-6BA8-4B71-B931-A21301465B55, log tmp/touches.log
(pre-launch baseline: 8440 lines). Launches 1–4 segments retrieved and
counted; launch 5 segment measured on-device (+648 lines) but not
retrieved (see blocker).

- IMGMAP: 160 lines in every retrieved launch segment. Samples (launch 1):
  ```
  IMGMAP 1 0x100638000 0x22d0000 …/OpenCode.app/OpenCode
  IMGMAP 3 0x103050000 0x42c000 …/OpenCode.app/Frameworks/libiOS16Compat.dylib
  IMGMAP 99 0x18a1b9000 0x569000 /usr/lib/swift/libswiftCore.dylib
  IMGMAP 55 0x197946000 0x47000 /usr/lib/system/libdispatch.dylib
  ```
  Segment sizes are sane (e.g. libdispatch 0x47000), unlike next-base
  deltas across shared-cache gaps.
- Behavior unchanged vs touchlog158: all 5 launches hit the SIGABRT
  fallthrough regime (DIELOG reason=fallthrough sig=6), segment sizes
  645–658 lines including the 160 IMGMAP lines (≈485 ex-IMGMAP, matching
  158's ~460–484-line abort segments), winctx=0 in all. No spin-regime
  launch occurred in 5 tries (158 log: 3 of 13 launches spun), so the
  sampler's new >6 s slow phase was NOT observed on device this round:
  abort-regime launches die before/at the first 100 ms alarm (0–2 SAMP
  groups, as in 158). Persistence proof requires one spin-regime launch
  held >7 s (expect >50 SAMP groups: 50 fast + slow every 2 s).
- Caveat demonstrated live: launch-1 FATALIMG attributes pc to
  libswiftUIKitCompat+0x123ebc (next-base gap misattribution, known
  from touchlog157). With IMGMAP, pc−OpenCodeBase = 0x2383ebc — the
  same beyond-__LINKEDIT wild-branch offset recorded for touchlog158.
  Handler lookup ranges were deliberately not changed.

## Device blocker (exact state at end of round)

After launch 5's on-device `wc` (which succeeded), the ios-mcp server
on the device died: MCP bridge ECONNREFUSED on every tools.ios.* call
and direct TCP to 192.168.50.30:8090 connection-refused (device still
pings; SSH port 22 open but default creds rejected, not brute-forced).
Frida enumeration (no injection) shows OpenCode not running and no
identifiable ios-mcp app/process to relaunch remotely; the server
appears to have been jetsam-killed under launch load. Consequence:
launch-5 log segment, the SAMP-after-6s proof, and the on-device
gdbsnap run could not be retrieved/completed. NOTE: download attempts
during the outage returned stale local files (curl -s failed silently)
— the "+648 lines" launch-5 figure is from the on-device wc in the
launch command itself, not from a download.

To finish the two pending checks after reviving the ios-mcp server on
the device: (1) launch (uiopen) repeatedly until a spin launch is
alive at >7 s, then confirm >50 `SAMP 00` groups in that segment;
(2) on that live pid, start `debugserver_azj15 192.168.50.30:12345
--attach=<pid>` in background via run_command, run
`/var/jb/usr/bin/python3 /var/mobile/gdbsnap.py`, capture output, then
kill debugserver and the app.
