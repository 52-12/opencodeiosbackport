#!/usr/bin/env python3
"""dis.py -- capstone disassembly at a file offset, and offset->symbol lookup.

Usage:
    python work/dis.py <fileoff_hex> [len_hex] [--file PATH] [--vmbase HEX]
    python work/dis.py --nm <dylib> <off1,off2,...>

Disassembly mode (default file work/ipa/Payload/OpenCode.app/OpenCode,
VA = fileoff + 0x100000000):
    python work/dis.py 0x44f6a0 0x40
Branch targets (B/BL/B.cond/CBZ/TBZ...) are annotated with their fileoff
(target VA - vmbase). Lines landing on known app-binary rescue sites are
marked '<<< RESCUE ...' (sites from notes/research-downstream-hazards.md
sec.1b, the compat.c fatal-handler site rescues; only applied when the
file looks like the app binary). Capstone skipdata is on, so starting
mid-instruction degrades to .byte lines instead of aborting.

Symbol mode (--nm): resolve image-relative offsets (the image+off form
used in touches.log) to the nearest preceding symbol. Pure-python Mach-O
LC_SYMTAB parse (thin 64-bit; fat binaries pick the arm64 slice), so no
llvm-nm dependency. Symbol names are printed mangled as stored.

Stdlib + capstone only.
"""

import os
import sys

# This file is named dis.py, which shadows the stdlib `dis` module that
# capstone pulls in via inspect. Scrub our own directory from sys.path and
# pre-load the real stdlib dis before capstone is ever imported.
_script_dir = os.path.dirname(os.path.abspath(__file__))
sys.path = [p for p in sys.path
            if os.path.realpath(p or os.getcwd()) != _script_dir]
import dis as _stdlib_dis  # noqa: F401  (cached in sys.modules for capstone)

import argparse
import bisect
import re
import struct

DEFAULT_FILE = os.path.join("work", "ipa", "Payload", "OpenCode.app", "OpenCode")
DEFAULT_VMBASE = 0x100000000

# App-binary fileoff ranges with a compat fatal-handler site rescue.
# (start, end_inclusive, label) -- notes/research-downstream-hazards.md 1b.
RESCUE_SITES = [
    (0x44F6C8, 0x44F6C8, "AppLog brk clone 1 (BRKRESCUE off=44f6c8)"),
    (0x44F91C, 0x44F91C, "AppLog brk clone 2"),
    (0x44FB70, 0x44FB70, "AppLog brk clone 3"),
    (0x44FF64, 0x44FF64, "AppLog brk clone 4"),
    (0x1A00CA0, 0x1A00CA0, "EE8 VWT dispatch rescue"),
    (0x1A02780, 0x1A02784, "EE8 02500 null-box rescue"),
    (0x1A02A00, 0x1A02A04, "EE8 028AC null-box rescue"),
    (0x1A09398, 0x1A093A8, "EE8 tail rescue"),
    (0x1A08F1C, 0x1A08F1C, "EE8 arg-translation rescue"),
    (0x1A08F50, 0x1A08F50, "EE8 arg-translation rescue"),
    (0x1A028E4, 0x1A028E4, "EE8 arg-translation rescue"),
    (0x1A159C4, 0x1A159C4, "P159C4 probe"),
]


def parse_hex(s):
    s = s.strip()
    return int(s, 16)  # accepts optional 0x prefix


def rescue_label(fileoff):
    for lo, hi, label in RESCUE_SITES:
        if lo <= fileoff <= hi:
            return label
    return None


def disassemble(path, fileoff, length, vmbase):
    try:
        from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM, CS_MODE_LITTLE_ENDIAN
        from capstone.arm64 import ARM64_OP_IMM
    except ImportError:
        print("error: capstone not importable (pip install capstone)", file=sys.stderr)
        return 2

    try:
        data = open(path, "rb").read()
    except OSError as exc:
        print("error: cannot read %s: %s" % (path, exc), file=sys.stderr)
        return 2
    if fileoff >= len(data):
        print("error: fileoff 0x%x beyond EOF (file is 0x%x bytes)" % (fileoff, len(data)),
              file=sys.stderr)
        return 2
    end = min(len(data), fileoff + length)
    code = data[fileoff:end]

    is_app = os.path.basename(path) == "OpenCode"
    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM | CS_MODE_LITTLE_ENDIAN)
    md.detail = True
    md.skipdata = True

    print("%s fileoff=0x%x len=0x%x vmbase=0x%x va=0x%x%s" %
          (path, fileoff, end - fileoff, vmbase, fileoff + vmbase,
           "" if is_app else "  (rescue-site marks are app-binary only; skipped)"))
    branch_re = re.compile(r"^(b($|\.|l\b)|cbz|cbnz|tbz|tbnz)")

    for insn in md.disasm(code, fileoff + vmbase):
        fo = insn.address - vmbase
        annotation = ""
        if insn.id != 0:  # not skipdata
            # Branch target is the LAST immediate operand (tbz/tbnz carry a
            # bit-position immediate before the target).
            imms = [op.imm for op in insn.operands if op.type == ARM64_OP_IMM]
            if imms and branch_re.match(insn.mnemonic):
                target = imms[-1]
                target_fo = target - vmbase
                if target_fo >= 0:
                    annotation += " ; -> fileoff 0x%x" % target_fo
                    lbl = rescue_label(target_fo) if is_app else None
                    if lbl:
                        annotation += " <<< RESCUE target: %s" % lbl
                else:
                    annotation += " ; -> 0x%x (outside image)" % target
        text = insn.op_str
        if insn.id == 0:  # skipdata
            text = ".byte " + " ".join("%02x" % b for b in insn.bytes)
        line = "0x%08x  %-8s %s" % (fo, insn.mnemonic if insn.id else "", text)
        lbl = rescue_label(fo) if is_app else None
        if lbl:
            line += "  <<< RESCUE: %s" % lbl
        print(line + annotation)
    return 0


# ---------------- Mach-O symbol parsing (--nm) ----------------

def _thin_slice(data):
    """Return (slice_bytes, base_offset) for a thin/fat Mach-O (arm64 for fat)."""
    if len(data) < 4:
        raise ValueError("file too small")
    magic_le = struct.unpack_from("<I", data, 0)[0]
    magic_be = struct.unpack_from(">I", data, 0)[0]
    if magic_le == 0xFEEDFACF:  # thin 64-bit, little-endian
        return data, 0
    if magic_be == 0xCAFEBABE:  # fat, big-endian header
        nfat = struct.unpack_from(">I", data, 4)[0]
        off = 8
        for _ in range(nfat):
            cputype, _sub, offset, _size, _align = struct.unpack_from(">IIIII", data, off)
            if cputype == 0x0100000C:  # arm64
                return data[offset:], offset
            off += 20
        raise ValueError("fat binary has no arm64 slice")
    raise ValueError("unsupported Mach-O magic 0x%08x (want thin/fat arm64)" % magic_le)


def load_symbols(path):
    """Return (text_base, [(off, name), ...] sorted by off)."""
    data = open(path, "rb").read()
    thin, _base = _thin_slice(data)
    if len(thin) < 32:
        raise ValueError("truncated Mach-O header")
    ncmds = struct.unpack_from("<I", thin, 16)[0]
    text_base = None
    symtab = None
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", thin, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = thin[off + 8:off + 24].rstrip(b"\0").decode("utf-8", "replace")
            vmaddr = struct.unpack_from("<Q", thin, off + 24)[0]
            if segname == "__TEXT":
                text_base = vmaddr
        elif cmd == 0x2:  # LC_SYMTAB
            symtab = struct.unpack_from("<IIII", thin, off + 8)
        off += cmdsize
    if text_base is None:
        text_base = 0
    if symtab is None:
        return text_base, []
    symoff, nsyms, stroff, strsize = symtab
    syms = []
    for i in range(nsyms):
        entry = symoff + i * 16
        if entry + 16 > len(thin):
            break
        n_strx, n_type, _n_sect, _n_desc, n_value = struct.unpack_from(
            "<IBBHQ", thin, entry)
        if n_strx == 0 or n_value == 0:
            continue
        if n_type & 0xE0:  # stab debug entries
            continue
        if (n_type & 0x0E) not in (0x0E, 0x02):  # N_SECT, N_ABS only
            continue
        str_off = stroff + n_strx
        if str_off >= stroff + strsize or str_off >= len(thin):
            continue
        end = thin.find(b"\0", str_off)
        name = thin[str_off:end].decode("utf-8", "replace")
        if name:
            syms.append((n_value - text_base, name))
    syms.sort()
    return text_base, syms


def nm_mode(path, offsets_s):
    try:
        text_base, syms = load_symbols(path)
    except (OSError, ValueError, struct.error) as exc:
        print("error: %s: %s" % (path, exc), file=sys.stderr)
        return 2
    if not syms:
        print("%s: no defined symbols (no LC_SYMTAB or stripped)" % path)
        return 1
    offs = [o for o, _n in syms]
    print("%s: %d symbols, __TEXT vmaddr=0x%x" % (path, len(syms), text_base))
    for tok in offsets_s.split(","):
        tok = tok.strip()
        if not tok:
            continue
        try:
            q = parse_hex(tok)
        except ValueError:
            print("  %s: bad offset" % tok)
            continue
        idx = bisect.bisect_right(offs, q) - 1
        if idx < 0:
            print("  0x%x -> (before first symbol 0x%x %s)" % (q, offs[0], syms[0][1]))
        else:
            sym_off, name = syms[idx]
            print("  0x%x -> %s +0x%x (sym 0x%x)" % (q, name, q - sym_off, sym_off))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("positional", nargs="*",
                    help="disasm: <fileoff_hex> [len_hex]; with --nm: <off1,off2,...>")
    ap.add_argument("--file", default=DEFAULT_FILE, help="binary to disassemble (default %(default)s)")
    ap.add_argument("--vmbase", default=None, help="VA base added to fileoff (default 0x100000000)")
    ap.add_argument("--nm", metavar="DYLIB", default=None,
                    help="resolve offsets to nearest preceding symbol in DYLIB")
    args = ap.parse_args(argv)

    if args.nm:
        if len(args.positional) != 1:
            ap.error("--nm requires exactly one offsets argument")
        return nm_mode(args.nm, args.positional[0])

    if not (1 <= len(args.positional) <= 2):
        ap.error("expected <fileoff_hex> [len_hex] (or use --nm)")

    try:
        fileoff = parse_hex(args.positional[0])
        length = parse_hex(args.positional[1]) if len(args.positional) == 2 else 0x100
        vmbase = parse_hex(args.vmbase) if args.vmbase else DEFAULT_VMBASE
    except ValueError as exc:
        print("error: bad hex argument: %s" % exc, file=sys.stderr)
        return 2
    return disassemble(args.file, fileoff, length, vmbase)


if __name__ == "__main__":
    sys.exit(main())
