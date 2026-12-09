import tarfile, io, lzma, glob

deb_path = glob.glob(r"E:\opencodeiosbackport\work\iosmcp-upstream\*.deb")[0]
deb = open(deb_path, "rb").read()
assert deb[:8] == b"!<arch>\n"
off = 8
members = {}
while off < len(deb):
    name = deb[off:off + 16].decode().strip().rstrip("/")
    size = int(deb[off + 48:off + 58].decode().strip())
    members[name] = deb[off + 60:off + 60 + size]
    off += 60 + size + (size % 2)
print("members:", list(members))
raw = members["data.tar.lzma"]
data = lzma.decompress(raw)
tf = tarfile.open(fileobj=io.BytesIO(data))
for m in tf.getmembers():
    if m.name.endswith("ios-mcp.dylib") and "appsync" not in m.name:
        print(m.name, m.size)
        open(r"E:\opencodeiosbackport\work\iosmcp-orig.dylib", "wb").write(tf.extractfile(m).read())
print("saved")
