# PC log-analysis tools: resolve.py, segstats.py, dis.py

Date: 2026-12-08. PC-only, stdlib (+ capstone for dis.py). They replace the
per-launch dance of hunting slides from FATALIMG pairs, counting with ad-hoc
inline python, and hand-rolled capstone snippets.

## Shared conventions

- **Segments** split on `touchlog installed` lines. Segment 0 is any
  preamble before the first marker (in touches157/158 the first 100 lines:
  HKGT/CONFREG/install-time swizzles of launch 1 — install-time lines
  therefore land at the tail of the *previous* segment; inherent to the
  marker). `--seg N` is 0-based over that list; line ranges printed are
  1-based global.
- **PAC stripping** (same rule as the sampler): mask to 48 bits, then to
  39 bits if still `> 0x7fffffffff`. Applied to SAMP addrs (already
  48-bit in the log; re-applying is harmless), FATAL pc/lr, and PATMETA
  `caller=`. FATALFP/ABSCAN lines carry image+off already, no stripping.

## 1. work/resolve.py

```
python work/resolve.py <touches.log> [--seg N]     # default: last segment
```

Per segment prints: image base map, last SAMP stack resolved per frame,
last FATALFP chain, last ABSCAN chain (absolute VA appended when the base
is known), all PATMETA callers deduped with counts as app+off, DIELOG
reasons, and the last FATAL with its FATALIMG resolution.

Base map, two modes:

- **IMGMAP** (`IMGMAP <idx> <base> <size> <name>`, hex; being added by the
  compat agent): exact range lookup. An address whose offset from the
  deepest base is `>= size` prints as `image+0xoff?` — the imgLookup
  misattribution flag.
- **Inferred** (no IMGMAP in segment): every `FATAL ` line is followed by
  `FATALIMG pc=…` / `FATALIMG lr=…` (verified 415/415 in touches158);
  `base = strip_pac(addr) - off`, **last pair per image wins**. Segments
  where several distinct bases appear for one image are called out
  (possible misattribution). Without sizes an address is only attributed
  when its offset is plausible: app `< 0x2364000` (Mach-O VM span measured
  from the IPA binary at runtime; `0x2400000` fallback), other images
  `< max(0x100000, 2×max observed off in segment)`. App attribution wins
  inside the app span. Anything else prints `?0x<addr>` — in inferred
  mode most shared-cache SAMP frames stay unresolved (no base known);
  IMGMAP logs fix that. Segments with no FATAL degrade gracefully
  (`images: (none …)`, raw addrs).

Example — touches158 last segment (PATMETA + SAMP regime):

```
$ python work/resolve.py work/touches158.log --seg 13
work/touches158.log seg 13/14 lines 7479-8440 (962 lines)
images (inferred from FATALIMG pairs, last pair wins):
  OpenCode base=0x104514000 bound<0x2364000 (from app binary)
  libsystem_platform.dylib base=0x20ca92000
last SAMP stack (14 frames, of 50 stacks in segment):
  00 0x20ca943bc -> libsystem_platform.dylib+0x23bc
  01 0x1c70e30c8 -> ?0x1c70e30c8
  …
  04 0x1070339a4 -> ?0x1070339a4
  …
  13 0x105684d14 -> OpenCode+0x1170d14
PATMETA callers (13 lines, 13 distinct):
  0x10464a3e8 -> OpenCode+0x1363e8 (x1)
  0x1049a29e8 -> OpenCode+0x48e9e8 (x1)
  …
  0x105eb19ac -> OpenCode+0x199d9ac (x1)
  …
  0x105f17030 -> OpenCode+0x1a03030 (x1)
last FATAL: sig=11 pc=0x20ca9298c lr=0x20ca92898 [pc=libsystem_platform.dylib+0x98c; lr=libsystem_platform.dylib+0x898]
```

Example — touches158 seg 10 (FATALFP + ABSCAN chains):

```
$ python work/resolve.py work/touches158.log --seg 10
images (inferred from FATALIMG pairs, last pair wins):
  OpenCode base=0x102bfc000 bound<0x2364000 (from app binary)
  libswiftSwiftUI.dylib base=0x104ff0000
last FATALFP chain (14 frames, of 1 chains in segment):
  0 libswiftSwiftUI.dylib+0xd1668 (=0x1050c1668)
  1 libswiftSwiftUI.dylib+0x756b4 (=0x1050656b4)
  …
  6 OpenCode+0x16b14 (=0x102c12b14)
  …
last ABSCAN chain (10 frames, of 1 chains in segment):
  57 libswiftCore.dylib+0x3e2b1c
  …
  157 OpenCode+0x1c01888 (=0x1047fd888)
  …
  286 OpenCode+0x22d1d60 (=0x104ecdd60)
DIELOG reasons: fallthroughx1
```

Verified edge cases (synthetic logs): IMGMAP mode with off>=size flagged
`OpenCode+0x2400000?`; PAC'd FATAL pc `0xa8e23b82152ebbb0` infers
libsystem_platform base `0x2152e6000` (masked `0x2152ebbb0` − off
`0x5bb0`); no-FATAL segment resolves nothing and exits 0; `--seg` out of
range exits 2.

## 2. work/segstats.py

```
python work/segstats.py <touches.log>
```

Per segment: lines, winctx count (lines containing `windowWithContextId`;
fixtures have the `swizzled windowWithContextId orig=…` form, a
`windowWithContextId ctx…` form would count too), runtimer count
(`runtimer scheduled` in fixtures), FATAL by (sig,pc) top-5, DIELOG
reasons, PATMETA count, BRKRESCUE count, SAMP lines/stacks, first/last
timestamps when present (`-` in touches157/158/153b — no timestamps).

```
$ python work/segstats.py work/touches158.log
work/touches158.log: 8440 lines, 14 segments
seg 1 lines 101-584 (484 lines):
  winctx: 1
  runtimer: 1
  FATAL: 2 total; top: sig=5 pc=0x104a5b6c8 x1; sig=6 pc=0x106b4febc x1
  DIELOG: fallthroughx1
  PATMETA: 0
  BRKRESCUE: 1
  SAMP: 28 lines / 2 stacks
  ts: - .. -
seg 12 lines 6503-7478 (976 lines):
  …
  FATAL: 234 total; top: sig=11 pc=0x20ca92af0 x202; sig=11 pc=0x20ca9298c x6; …
  DIELOG: samepcx1, fallthroughx1
  PATMETA: 13
  …
```

## 3. work/dis.py

```
python work/dis.py <fileoff_hex> [len_hex] [--file PATH] [--vmbase HEX]
python work/dis.py --nm <dylib> <off1,off2,...>
```

Disasm mode defaults to `work/ipa/Payload/OpenCode.app/OpenCode`,
`VA = fileoff + 0x100000000`, len default `0x100`, capstone skipdata on.
Branch targets (B/BL/B.cond/CBZ/TBZ/TBNZ — target is the *last* immediate
operand) are annotated `-> fileoff 0x…`. Lines on known app rescue sites
(notes/research-downstream-hazards.md §1b: AppLog brk clones
`0x44f6c8/44f91c/44fb70/44ff64`, EE8 sites `0x1a00ca0`, `0x1a02780`,
`0x1a02a00`, `0x1a09398–0xa8`, `0x1a08f1c/0x1a08f50/0x1a028e4`, P159C4 probe
`0x1a159c4`) are marked `<<< RESCUE …` (app binary only).

```
$ python work/dis.py 0x44f6a0 0x40
work\ipa\Payload\OpenCode.app\OpenCode fileoff=0x44f6a0 len=0x40 vmbase=0x100000000 va=0x10044f6a0
0x0044f6a0  bl       #0x101ac96a0 ; -> fileoff 0x1ac96a0
0x0044f6a4  tbnz     w20, #0, #0x10044f6c8 ; -> fileoff 0x44f6c8 <<< RESCUE target: AppLog brk clone 1 (BRKRESCUE off=44f6c8)
0x0044f6a8  ldp      x29, x30, [sp, #0xb0]
  …
0x0044f6c4  ret
0x0044f6c8  brk      #1  <<< RESCUE: AppLog brk clone 1 (BRKRESCUE off=44f6c8)
0x0044f6cc  sub      sp, sp, #0xc0
```

`--nm` mode resolves image-relative offsets to the nearest preceding
defined symbol via a pure-python Mach-O LC_SYMTAB parse (thin arm64; fat
picks the arm64 slice) — cross-checked identical to llvm-nm
(`C:\Users\BL\scoop\apps\llvm\current\bin\llvm-nm.exe`) on
libiOS16Compat.dylib. Names print mangled (use work/demangle.py for
Swift). The app binary is stripped (only `__mh_execute_header` defined),
so --nm is mainly for the compat dylibs. **PowerShell:** quote the offset
list (`"0xf258,0x12ffc"`) or PS evaluates the hex/commas itself.

```
$ python work/dis.py --nm work/libiOS16Compat.dylib "0xf258,0x12ffc,0x100"
work/libiOS16Compat.dylib: 429 symbols, __TEXT vmaddr=0x0
  0xf258 -> _swift_getTypeByMangledNameInContext +0x1b8 (sym 0xf0a0)
  0x12ffc -> _hybridize +0x4a8 (sym 0x12b54)
  0x100 -> (before first symbol 0x6f54 _init_confReg)
```

Gotcha handled in-script: the file is named `dis.py`, which shadows
stdlib `dis` for capstone's `import inspect` chain — dis.py scrubs its own
directory from `sys.path` and pre-loads stdlib `dis` at startup. Mid-
instruction starts degrade to `.byte` skipdata lines (expected).

## Test log (2026-12-08)

- `resolve.py` on touches158 (default/seg10/seg13/seg0), touches157
  (default = last FATALFP+ABSCAN segment, seg2 SAMP with
  libsystem_platform frames + `OpenCode+0x1170d14` frame 13), touches153b
  via segstats; synthetic IMGMAP / PAC / no-FATAL / bad-seg cases above.
- `segstats.py` on touches158 (14 segs), touches157 (12), touches153b (3),
  plus a synthetic timestamped log (`ts: 12:03:04.123 .. 23.5`).
- `dis.py` at `0x44f6a0` (rescue marks + branch fileoffs), mid-instruction
  skipdata at `0x44f6a2`, `--file work/libiOS16Compat.dylib --vmbase 0x0`,
  `--nm` cross-checked vs llvm-nm, EOF/missing-file/no-args errors exit 2,
  and running from inside `work/` works.
