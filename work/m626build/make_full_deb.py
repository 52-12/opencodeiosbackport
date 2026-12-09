import tarfile, io, lzma, gzip, glob

deb_path = glob.glob(r"E:\opencodeiosbackport\work\iosmcp-upstream\*.deb")[0]
deb = open(deb_path, "rb").read()
off = 8
members = {}
while off < len(deb):
    name = deb[off:off + 16].decode().strip().rstrip("/")
    size = int(deb[off + 48:off + 58].decode().strip())
    members[name] = deb[off + 60:off + 60 + size]
    off += 60 + size + (size % 2)

# control: bump version
ctf = tarfile.open(fileobj=io.BytesIO(gzip.decompress(members["control.tar.gz"])))
ctrl = {}
for m in ctf.getmembers():
    ctrl[m.name] = (m, ctf.extractfile(m).read() if m.isfile() else None)
cm, cdata = ctrl["./control"]
ctext = cdata.decode()
lines = []
for ln in ctext.splitlines():
    if ln.startswith("Version:"):
        ln = "Version: 1.2.8+fork1"
    elif ln.startswith("Maintainer:"):
        ln = "Maintainer: 52-12 (fork)"
    lines.append(ln)
newctrl = ("\n".join(lines) + "\n").encode()

def targz(entries):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w") as tf:
        for ti, data in entries:
            if data is not None:
                ti.size = len(data)
            tf.addfile(ti, io.BytesIO(data) if data is not None else None)
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode="wb", mtime=0) as gz:
        gz.write(raw.getvalue())
    return out.getvalue()

ctrl_entries = []
for name, (m, data) in ctrl.items():
    if name == "./control":
        data = newctrl
    ctrl_entries.append((m, data))
ct = targz(ctrl_entries)

fork_dylib = open(r"E:\opencodeiosbackport\work\iosmcp-fork-signed.dylib", "rb").read()
dtf = tarfile.open(fileobj=io.BytesIO(lzma.decompress(members["data.tar.lzma"])))
data_entries = []
for m in dtf.getmembers():
    data = dtf.extractfile(m).read() if m.isfile() else None
    if m.name.endswith("ios-mcp.dylib") and "appsync" not in m.name:
        print("replacing", m.name, len(data), "->", len(fork_dylib))
        data = fork_dylib
        m.size = len(data)
    data_entries.append((m, data))
dt = targz(data_entries)

def ar_member(name, data):
    hdr = "%-16s%-12d%-6d%-6d%-8s%-10d`\n" % (name, 0, 0, 0, "100644", len(data))
    pad = b"\n" if len(data) % 2 else b""
    return hdr.encode() + data + pad

out = b"!<arch>\n" + ar_member("debian-binary/", b"2.0\n") + ar_member("control.tar.gz/", ct) + ar_member("data.tar.gz/", dt)
open(r"E:\opencodeiosbackport\work\ios-mcp-fork-full.deb", "wb").write(out)
print("full deb bytes", len(out))
