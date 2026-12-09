import tarfile, io, gzip

def targz(entries):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w") as tf:
        for name, data, mode in entries:
            ti = tarfile.TarInfo(name)
            ti.size = len(data); ti.mode = mode; ti.mtime = 0
            ti.uid = ti.gid = 0; ti.uname = ti.gname = "root"
            tf.addfile(ti, io.BytesIO(data))
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode="wb", mtime=0) as gz:
        gz.write(raw.getvalue())
    return out.getvalue()

control = b"""Package: com.witchan.ios-mcp
Version: 1.2.8+fork1
Architecture: iphoneos-arm64
Maintainer: 52-12 (fork)
Section: Tweaks
Depends: mobilesubstrate, preferenceloader
Description: ios-mcp fork with TrollStore install coexistence fix (52f3072+f206884)
"""

dylib = open(r"E:\opencodeiosbackport\work\iosmcp-artifact\ios-mcp.dylib", "rb").read()
ct = targz([("./control", control, 0o644)])
dt = targz([("./var/jb/Library/MobileSubstrate/DynamicLibraries/ios-mcp.dylib", dylib, 0o755)])

def ar_member(name, data):
    hdr = "%-16s%-12d%-6d%-6d%-8s%-10d`\n" % (name, 0, 0, 0, "100644", len(data))
    pad = b"\n" if len(data) % 2 else b""
    return hdr.encode() + data + pad

deb = b"!<arch>\n" + ar_member("debian-binary/", b"2.0\n") + ar_member("control.tar.gz/", ct) + ar_member("data.tar.gz/", dt)
open(r"E:\opencodeiosbackport\work\ios-mcp-fork.deb", "wb").write(deb)
print("deb bytes", len(deb))
print("first header:", deb[:70])
