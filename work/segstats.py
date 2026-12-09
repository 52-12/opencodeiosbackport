#!/usr/bin/env python3
"""segstats.py -- per-launch-segment statistics for a touches.log.

Usage:
    python work/segstats.py <touches.log>

Segments are split on 'touchlog installed' lines. Segment 0 is any
preamble before the first marker (when present). For each segment this
prints: line range/count, winctx count (lines containing
'windowWithContextId' -- the 'windowWithContextId ctx' form when present,
else the 'swizzled windowWithContextId orig=' install line), runtimer
count (lines containing 'runtimer', e.g. 'runtimer scheduled'), FATAL
grouped by (sig, pc) top-5, DIELOG reasons, PATMETA count, BRKRESCUE
count, SAMP stack count, and first/last timestamps when the log carries
any (none in touches157/158 -- prints '-').

Replaces the ad-hoc inline-python counting used every launch.
Stdlib only.
"""

import argparse
import re
import sys
from collections import Counter

MARKER = "touchlog installed"
TS_RES = [
    re.compile(r"\[(\d{1,2}:\d{2}:\d{2}(?:\.\d+)?)\]"),
    re.compile(r"(?:^|\s)(\d{1,2}:\d{2}:\d{2}(?:\.\d+)?)(?:\s|$)"),
    re.compile(r"\bts=([0-9][0-9:.]*)"),
]
FATAL_RE = re.compile(r"^FATAL\s+sig=(\S+).*?\bpc=0x([0-9a-fA-F]+)")
SAMP_RE = re.compile(r"^SAMP\s+(\d+)\s")


def split_segments(lines):
    """Return list of (start_line_index_0based, [lines])."""
    segs = []
    cur = []
    start = 0
    for i, line in enumerate(lines):
        if MARKER in line:
            if cur:
                segs.append((start, cur))
            cur = [line]
            start = i
        else:
            if not cur:
                start = i
            cur.append(line)
    if cur:
        segs.append((start, cur))
    return segs


def find_timestamp(line):
    for rx in TS_RES:
        m = rx.search(line)
        if m:
            return m.group(1)
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log", help="touches.log path")
    args = ap.parse_args(argv)

    try:
        with open(args.log, "r", errors="replace") as fh:
            lines = fh.read().splitlines()
    except OSError as exc:
        print("error: cannot read %s: %s" % (args.log, exc), file=sys.stderr)
        return 2

    segs = split_segments(lines)
    print("%s: %d lines, %d segments" % (args.log, len(lines), len(segs)))

    for idx, (start, seg) in enumerate(segs):
        winctx = sum(1 for l in seg if "windowWithContextId" in l)
        runtimer = sum(1 for l in seg if "runtimer" in l)
        patmeta = sum(1 for l in seg if l.startswith("PATMETA"))
        brkrescue = sum(1 for l in seg if l.startswith("BRKRESCUE"))
        samp_lines = sum(1 for l in seg if SAMP_RE.match(l))
        samp_stacks = sum(1 for l in seg if SAMP_RE.match(l) and int(SAMP_RE.match(l).group(1)) == 0)

        fatal_pairs = Counter()
        fatal_total = 0
        for l in seg:
            m = FATAL_RE.match(l)
            if m:
                fatal_total += 1
                fatal_pairs[(m.group(1), "0x" + m.group(2).lower())] += 1

        dielog = Counter()
        for l in seg:
            if l.startswith("DIELOG"):
                m = re.search(r"reason=(\S+)", l)
                dielog[m.group(1) if m else "?"] += 1

        stamps = [t for t in (find_timestamp(l) for l in seg) if t]

        print("seg %d lines %d-%d (%d lines):" % (idx, start + 1, start + len(seg), len(seg)))
        print("  winctx: %d" % winctx)
        print("  runtimer: %d" % runtimer)
        if fatal_pairs:
            top = "; ".join("sig=%s pc=%s x%d" % (sig, pc, c)
                            for (sig, pc), c in fatal_pairs.most_common(5))
            print("  FATAL: %d total; top: %s" % (fatal_total, top))
        else:
            print("  FATAL: 0")
        if dielog:
            print("  DIELOG: " + ", ".join("%sx%d" % (r, c) for r, c in dielog.most_common()))
        else:
            print("  DIELOG: (none)")
        print("  PATMETA: %d" % patmeta)
        print("  BRKRESCUE: %d" % brkrescue)
        print("  SAMP: %d lines / %d stacks" % (samp_lines, samp_stacks))
        print("  ts: %s .. %s" % (stamps[0] if stamps else "-", stamps[-1] if stamps else "-"))

    return 0


if __name__ == "__main__":
    sys.exit(main())
