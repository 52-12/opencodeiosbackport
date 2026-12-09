import socket, binascii, sys

HOST, PORT = "192.168.50.30", 12345

def strip(v):
    v &= (1 << 48) - 1
    if v > 0x7fffffffff:
        v &= (1 << 39) - 1
    return v

def cksum(data: bytes) -> int:
    return sum(data) & 0xFF

def send_pkt(s, data: bytes):
    s.sendall(b"$" + data + b"#" + ("%02x" % cksum(data)).encode())

def recv_pkt(s, timeout=15):
    s.settimeout(timeout)
    while True:
        ch = s.recv(1)
        if not ch:
            raise EOFError("closed")
        if ch == b"$":
            break
    data = b""
    while True:
        ch = s.recv(1)
        if ch == b"#":
            break
        data += ch
    s.recv(2)
    s.sendall(b"+")
    return data

def cmd(s, data: bytes, timeout=15):
    send_pkt(s, data)
    return recv_pkt(s, timeout)

def readmem(s, addr, n):
    r = cmd(s, ("m%x,%x" % (addr, n)).encode())
    try:
        return binascii.unhexlify(r.strip())
    except Exception:
        return None

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    cmd(s, b"Hg" + main_th)
    g = cmd(s, b"g")
    raw = binascii.unhexlify(g.strip())
    regs = [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]
    fp = regs[29]
    print(f"start fp={fp:#x} pc={regs[32]:#x}")
    frames = []
    addr = fp
    for i in range(64):
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        frames.append((addr, nxt, ret))
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    for i, (a, n, ret) in enumerate(frames):
        print(f"f{i} fp={a:#x} next={n:#x} ret={ret:#x}")
    # find sigtramp frames: ret near 0x1f39c3a90 pattern (libsystem_platform sigtramp)
    # dump stack below each sigtramp frame
    for i, (a, n, ret) in enumerate(frames):
        if 0x1f39c0000 <= ret <= 0x1f39dffff or (ret & 0xfff0000) == 0x1f39c0000:
            start = a - 0x200
            mem = readmem(s, start, 0x300)
            if not mem:
                continue
            print(f"-- dump under sigtramp f{i} fp={a:#x} region {start:#x}..{start+len(mem):#x}")
            for off in range(0, len(mem) - 8, 8):
                v = strip(int.from_bytes(mem[off:off+8], "little"))
                # look for sp,pc adjacent pair: sp in stack range, pc in code ranges
                if 0x16b000000 <= v <= 0x16cffffff:
                    v2 = strip(int.from_bytes(mem[off+8:off+16], "little")) if off + 16 <= len(mem) else 0
                    if (0x104000000 <= v2 <= 0x107000000) or (0x1a0000000 <= v2 <= 0x1b0000000) or (0x1e0000000 <= v2 <= 0x200000000):
                        print(f"  pair@{start+off:#x} sp={v:#x} pc={v2:#x} (rel to sigfp {start+off-a:+#x})")
    s.close()

if __name__ == "__main__":
    main()
