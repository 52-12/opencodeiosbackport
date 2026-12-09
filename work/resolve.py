#!/usr/bin/env python3
"""resolve.py -- resolve raw addresses in a touches.log segment to image+offset.

Usage:
    python work/resolve.py <touches.log> [--seg N]

Segments are split on 'touchlog installed' lines. Segment 0 is any preamble
before the first marker (when present); --seg N is 0-based over that list.
Default is the last segment. '--seg last' / '--seg first' also work.

Per segment this prints:
  * the image base map: from IMGMAP lines when present
    (`IMGMAP <idx> <base> <size> <name>`, base/size hex), otherwise inferred
    from FATALIMG pc/lr pairs (each FATAL line is followed by two FATALIMG
    lines; base = strip_pac(addr) - off, last pair per image wins);
  * the last SAMP stack (14 frames) resolved per frame;
  * the last FATALFP chain and last ABSCAN chain (already image+off in the
    log; absolute VA is appended when the image base is known);
  * every PATMETA caller= address, deduped with counts, resolved as
    app+off when the app base is known;
  * DIELOG reasons present in the segment.

PAC stripping (same rule the sampler uses): mask to 48 bits, then to 39
bits when the result is still > 0x7fffffffff. SAMP values are already
48-bit masked in the log; re-applying is harmless. Applied to SAMP,
FATAL pc/lr and PATMETA caller= before any lookup.

Caveats:
  * Without IMGMAP there are no image sizes, so an address can only be
    attributed when its offset from a known base is plausible (see
    bound_for()). Frame addrs in images with no inferred base (most
    shared-cache system libs) print as ?0x<addr>. With IMGMAP, lookup is
    exact-range based and an offset >= image size is flagged with '?'
    (imgLookup misattribution: the FATALIMG image name may be wrong).
  * Inferred bases use last-pair-wins per spec; when several distinct
    bases were seen for one image that is called out (possible
    misattribution), and OpenCode attribution wins inside the app range.

Stdlib only.
"""

import argparse
import os
import re
import struct
import sys
from collections import Counter, defaultdict

MARKER = "touchlog installed"
APP_NAME = "OpenCode"
# Fallback app VM span when the IPA binary cannot be found to measure.
# Measured value (segments in work/ipa/.../OpenCode): 0x2364000.
APP_SPAN_FALLBACK = 0x2400000


def strip_pac(v):
    v &= (1 << 48) - 1
    if v > 0x7FFFFFFF:
        v &= (1 << 39) - 1
    return v


def parse_hex(s):
    s = s.strip()
    if s.lower().startswith("0x"):
        return int(s, 16)
    return int(s, 16)  # log convention: bare values are hex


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


def basename(name):
    return name.strip().strip("/").split("/")[-1]


def app_vm_span():
    """Measure the app binary VM span from its Mach-O, if readable."""
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = [
        os.path.join(here, "ipa", "Payload", "OpenCode.app", "OpenCode"),
        os.path.join(os.getcwd(), "work", "ipa", "Payload", "OpenCode.app", "OpenCode"),
        os.path.join(os.getcwd(), "ipa", "Payload", "OpenCode.app", "OpenCode"),
    ]
    for path in candidates:
        try:
            with open(path, "rb") as fh:
                head = fh.read(262144)
            if len(head) < 32 or struct.unpack_from("<I", head, 0)[0] != 0xFEEDFACF:
                continue
            ncmds = struct.unpack_from("<I", head, 16)[0]
            off = 32
            lo = hi = None
            for _ in range(ncmds):
                cmd, cmdsize = struct.unpack_from("<II", head, off)
                if cmd == 0x19:  # LC_SEGMENT_64
                    segname = head[off + 8:off + 24].rstrip(b"\0").decode("utf-8", "replace")
                    vmaddr, vmsize = struct.unpack_from("<QQ", head, off + 24)
                    if segname != "__PAGEZERO" and vmsize:
                        lo = vmaddr if lo is None else min(lo, vmaddr)
                        hi = vmaddr + vmsize if hi is None else max(hi, vmaddr + vmsize)
                off += cmdsize
            if lo is not None and hi is not None and hi > lo:
                return hi - lo, path
        except Exception:
            continue
    return APP_SPAN_FALLBACK, None


FATALIMG_RE = re.compile(r"^FATALIMG\s+(pc|lr)=(\S+)\s+off=0x([0-9a-fA-F]+)")
CHAIN_RE = re.compile(r"^(FATALFP|ABSCAN)\s+(\d+)\s+(\S+)\s+off=0x([0-9a-fA-F]+)")
SAMP_RE = re.compile(r"^SAMP\s+(\d+)\s+0*([0-9a-fA-F]+)\s*$")
KV_RE = re.compile(r"(\w+)=0x([0-9a-fA-F]+)")
IMGMAP_RE = re.compile(r"^IMGMAP\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)")


def parse_imgmap(seg_lines):
    images = {}  # name -> {base, size}
    for line in seg_lines:
        m = IMGMAP_RE.match(line)
        if not m:
            continue
        _idx, base_s, size_s, name_s = m.groups()
        try:
            base, size = parse_hex(base_s), parse_hex(size_s)
        except ValueError:
            continue
        images[basename(name_s)] = {"base": base, "size": size}
    return images


def observed_max_offs(seg_lines):
    obs = defaultdict(int)
    for line in seg_lines:
        m = FATALIMG_RE.match(line) or CHAIN_RE.match(line)
        if m:
            name = m.group(2) if m.re is FATALIMG_RE else m.group(3)
            off_s = m.group(3) if m.re is FATALIMG_RE else m.group(4)
            obs[basename(name)] = max(obs[basename(name)], int(off_s, 16))
    return obs


def infer_bases(seg_lines):
    """Last FATALIMG pair per image wins. Returns (bases, distinct_counts)."""
    bases = {}
    distinct = defaultdict(set)
    for i, line in enumerate(seg_lines):
        if not line.startswith("FATAL "):
            continue
        kv = dict(KV_RE.findall(line))
        for role, img_line in (("pc", i + 1), ("lr", i + 2)):
            if img_line >= len(seg_lines) or role not in kv:
                continue
            m = FATALIMG_RE.match(seg_lines[img_line])
            if not m or m.group(1) != role:
                continue
            name = basename(m.group(2))
            try:
                base = strip_pac(int(kv[role], 16)) - int(m.group(3), 16)
            except ValueError:
                continue
            if base >= 0:
                bases[name] = base
                distinct[name].add(base)
    return bases, distinct


class Resolver:
    def __init__(self, seg_lines):
        self.imgmap = parse_imgmap(seg_lines)
        self.observed = observed_max_offs(seg_lines)
        self.app_span, self.app_span_src = app_vm_span()
        if self.imgmap:
            self.mode = "IMGMAP"
            self.images = self.imgmap  # name -> {base,size}
            self.distinct = {}
        else:
            self.mode = "inferred"
            bases, self.distinct = infer_bases(seg_lines)
            self.images = {
                name: {"base": base, "size": None} for name, base in bases.items()
            }

    def bound_for(self, name):
        """Plausible offset ceiling for an image with no known size."""
        if name == APP_NAME:
            return self.app_span
        obs = self.observed.get(name, 0)
        return max(0x100000, 2 * obs)

    def resolve(self, addr):
        """Return 'image+0xoff', 'image+0xoff?' (off>=size, IMGMAP only),
        or '?0xaddr' when unattributable."""
        masked = strip_pac(addr)
        if self.mode == "IMGMAP":
            below = [(img["base"], name, img) for name, img in self.images.items()
                     if img["base"] <= masked]
            if not below:
                return "?0x%x" % masked
            base, name, img = max(below)
            off = masked - base
            if img["size"] is not None and off >= img["size"]:
                return "%s+0x%x?" % (name, off)
            return "%s+0x%x" % (name, off)
        # Inferred mode: app attribution wins inside the app span (guards
        # against imgLookup naming a compat dylib for an app pc), else the
        # deepest base whose plausible bound contains the offset.
        app = self.images.get(APP_NAME)
        if app is not None:
            off = masked - app["base"]
            if 0 <= off < self.bound_for(APP_NAME):
                return "%s+0x%x" % (APP_NAME, off)
        cands = []
        for name, img in self.images.items():
            off = masked - img["base"]
            if 0 <= off < self.bound_for(name):
                cands.append((img["base"], name, off))
        if not cands:
            return "?0x%x" % masked
        _base, name, off = max(cands)
        return "%s+0x%x" % (name, off)

    def base_of(self, name):
        img = self.images.get(basename(name))
        return img["base"] if img else None


def group_lines(seg_lines, regex, key_is_frame=True):
    """Group consecutive matching lines; for SAMP a frame index of 0 (or a
    non-matching line) starts a new group. Returns list of match tuples."""
    groups = []
    cur = []
    for line in seg_lines:
        m = regex.match(line)
        if m:
            if key_is_frame and int(m.group(1)) == 0 and cur:
                groups.append(cur)
                cur = []
            cur.append(m)
        elif cur:
            groups.append(cur)
            cur = []
    if cur:
        groups.append(cur)
    return groups


def chain_groups(seg_lines, kind):
    groups = []
    cur = []
    for line in seg_lines:
        m = CHAIN_RE.match(line)
        if m and m.group(1) == kind:
            cur.append(m)
        elif cur:
            groups.append(cur)
            cur = []
    if cur:
        groups.append(cur)
    return groups


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log", help="touches.log path")
    ap.add_argument("--seg", default="last",
                    help="segment index 0-based (0 = preamble before first marker), or last/first; default last")
    args = ap.parse_args(argv)

    try:
        with open(args.log, "r", errors="replace") as fh:
            lines = fh.read().splitlines()
    except OSError as exc:
        print("error: cannot read %s: %s" % (args.log, exc), file=sys.stderr)
        return 2

    segs = split_segments(lines)
    if not segs:
        print("error: no segments (empty log?)", file=sys.stderr)
        return 2
    if args.seg == "last":
        seg_idx = len(segs) - 1
    elif args.seg == "first":
        seg_idx = 0
    else:
        try:
            seg_idx = int(args.seg)
        except ValueError:
            print("error: --seg must be an index, 'last' or 'first'", file=sys.stderr)
            return 2
    if not (0 <= seg_idx < len(segs)):
        print("error: --seg %d out of range (0..%d)" % (seg_idx, len(segs) - 1),
              file=sys.stderr)
        return 2

    start, seg = segs[seg_idx]
    resolver = Resolver(seg)
    print("%s seg %d/%d lines %d-%d (%d lines)" %
          (args.log, seg_idx, len(segs), start + 1, start + len(seg), len(seg)))

    # --- image map ---
    if resolver.mode == "IMGMAP":
        print("images (IMGMAP):")
        for name in sorted(resolver.images):
            img = resolver.images[name]
            print("  %s base=0x%x size=0x%x" % (name, img["base"], img["size"] or 0))
    elif resolver.images:
        print("images (inferred from FATALIMG pairs, last pair wins):")
        for name in sorted(resolver.images):
            img = resolver.images[name]
            note = ""
            n_distinct = len(resolver.distinct.get(name, ()))
            if n_distinct > 1:
                note = " [%d distinct bases seen; last wins -- possible imgLookup misattribution]" % n_distinct
            span_note = ""
            if name == APP_NAME:
                span_note = " bound<0x%x%s" % (resolver.bound_for(name),
                            " (from app binary)" if resolver.app_span_src else " (fallback)")
            print("  %s base=0x%x%s%s" % (name, img["base"], span_note, note))
    else:
        print("images: (none -- no IMGMAP lines and no FATALIMG pairs in segment)")

    # --- last SAMP stack ---
    samp_groups = group_lines(seg, SAMP_RE)
    if samp_groups:
        last = samp_groups[-1]
        print("last SAMP stack (%d frames, of %d stacks in segment):" %
              (len(last), len(samp_groups)))
        for m in last:
            idx = int(m.group(1))
            raw = int(m.group(2), 16)
            masked = strip_pac(raw)
            print("  %02d 0x%x -> %s" % (idx, masked, resolver.resolve(masked)))
    else:
        print("last SAMP stack: (none in segment)")

    # --- last FATALFP / ABSCAN chains (already image+off in the log) ---
    for kind in ("FATALFP", "ABSCAN"):
        groups = chain_groups(seg, kind)
        if not groups:
            print("last %s chain: (none in segment)" % kind)
            continue
        last = groups[-1]
        print("last %s chain (%d frames, of %d chains in segment):" %
              (kind, len(last), len(groups)))
        for m in last:
            idx, name, off = m.group(2), basename(m.group(3)), int(m.group(4), 16)
            text = "%s+0x%x" % (name, off)
            base = resolver.base_of(name)
            if base is not None:
                text += " (=0x%x)" % (base + off)
            print("  %s %s" % (idx, text))

    # --- PATMETA callers ---
    pat = Counter()
    for line in seg:
        m = re.search(r"caller=0x([0-9a-fA-F]+)", line)
        if line.startswith("PATMETA") and m:
            pat[strip_pac(int(m.group(1), 16))] += 1
    if pat:
        print("PATMETA callers (%d lines, %d distinct):" % (sum(pat.values()), len(pat)))
        for addr, count in sorted(pat.items(), key=lambda kv: (-kv[1], kv[0])):
            print("  0x%x -> %s (x%d)" % (addr, resolver.resolve(addr), count))
    else:
        print("PATMETA callers: (none in segment)")

    # --- DIELOG reasons ---
    reasons = Counter()
    for line in seg:
        if line.startswith("DIELOG"):
            m = re.search(r"reason=(\S+)", line)
            reasons[m.group(1) if m else "?"] += 1
    if reasons:
        print("DIELOG reasons: " + ", ".join("%sx%d" % (r, c) for r, c in reasons.most_common()))
    else:
        print("DIELOG reasons: (none in segment)")

    # --- last FATAL (already resolved by its FATALIMG lines) ---
    last_fatal = None
    for i, line in enumerate(seg):
        if line.startswith("FATAL "):
            kv = dict(KV_RE.findall(line))
            sig_m = re.search(r"\bsig=(\S+)", line)
            if sig_m:
                kv["sig"] = sig_m.group(1)
            imgs = []
            for j in (i + 1, i + 2):
                if j < len(seg):
                    m = FATALIMG_RE.match(seg[j])
                    if m:
                        imgs.append("%s=%s+0x%s" % (m.group(1), basename(m.group(2)), m.group(3)))
            last_fatal = (kv.get("sig", "?"), kv.get("pc", "?"), kv.get("lr", "?"), imgs)
    if last_fatal:
        sig, pc, lr, imgs = last_fatal
        print("last FATAL: sig=%s pc=0x%s lr=0x%s [%s]" % (sig, pc, lr, "; ".join(imgs)))
    else:
        print("last FATAL: (none in segment)")

    return 0


if __name__ == "__main__":
    sys.exit(main())
