#!/usr/bin/env python3
"""patch_minos.py <mach-o> <minos e.g. 16.1>

Rewrite the minimum-OS fields of a Mach-O executable in place:
  LC_BUILD_VERSION (0x32)              -> minos field
  LC_VERSION_MIN_* (0x24/0x25/0x2f/0x30) -> version field
Handles thin 32/64-bit little-endian and fat binaries. Used by
build-probe.sh when compiling against a newer SDK default target
(e.g. ios18.5) but shipping an iOS 16.1 binary. Run BEFORE signing.
"""
import struct
import sys

MH_MAGIC = 0xFEEDFACE      # 32-bit, native byte order in file
MH_MAGIC_64 = 0xFEEDFA16   # (struct values as read little-endian below)
LC_REQ_DYLD = 0x80000000
LC_BUILD_VERSION = 0x32
LC_VERSION_MIN = {0x24, 0x25, 0x2F, 0x30}  # macos, iphoneos, tvos, watchos
FAT_MAGIC = 0xCAFEBABE


def encode(ver):
    parts = [int(p) for p in ver.split('.')]
    parts += [0] * (3 - len(parts))
    return (parts[0] << 16) | (parts[1] << 8) | parts[2]


def patch_thin(buf, off, size, enc, label):
    """Patch one thin Mach-O slice starting at off; return #fields patched."""
    magic_le, = struct.unpack_from('<I', buf, off)
    # Arm64/x86_64 executables store the magic little-endian:
    # MH_MAGIC_64 (0xfeedfacf) appears as bytes CF FA ED FE, which
    # unpack '<I' reads back as 0xFEEDFACF (likewise 0xFEEDFACE/32-bit).
    if magic_le == 0xFEEDFACF:      # 64-bit
        hdr = 32
        is64 = True
    elif magic_le == 0xFEEDFACE:    # 32-bit
        hdr = 28
        is64 = False
    else:
        raise ValueError('%s: not a thin Mach-O (magic %#010x)' % (label, magic_le))
    ncmds, sizeofcmds = struct.unpack_from('<II', buf, off + 16)
    cmd_off = off + hdr
    cmd_end = min(off + size, cmd_off + sizeofcmds)
    patched = 0
    while cmd_off + 8 <= cmd_end:
        cmd, cmdsize = struct.unpack_from('<II', buf, cmd_off)
        if cmdsize < 8:
            break
        base = cmd & ~LC_REQ_DYLD
        if base == LC_BUILD_VERSION and cmdsize >= 24:
            struct.pack_into('<I', buf, cmd_off + 12, enc)  # minos
            patched += 1
        elif base in LC_VERSION_MIN and cmdsize >= 12:
            struct.pack_into('<I', buf, cmd_off + 8, enc)   # version
            patched += 1
        cmd_off += cmdsize
    return patched


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: patch_minos.py <mach-o> <minos e.g. 16.1>')
    path, ver = sys.argv[1], sys.argv[2]
    enc = encode(ver)
    with open(path, 'r+b') as f:
        buf = bytearray(f.read())
    magic_be, = struct.unpack_from('>I', buf, 0)
    total = 0
    if magic_be == FAT_MAGIC:  # fat: arch entries are big-endian
        narch, = struct.unpack_from('>I', buf, 4)
        for i in range(narch):
            off, size = struct.unpack_from('>II', buf, 8 + i * 20 + 8)
            total += patch_thin(buf, off, size, enc, '%s fat[%d]' % (path, i))
    else:
        total += patch_thin(buf, 0, len(buf), enc, path)
    if total == 0:
        sys.exit('error: no LC_BUILD_VERSION/LC_VERSION_MIN_* found in %s' % path)
    with open(path, 'r+b') as f:
        f.write(buf)
    print('patch_minos: %s -> minos %s (%d field(s) rewritten, %#010x)'
          % (path, ver, total, enc))


if __name__ == '__main__':
    main()
