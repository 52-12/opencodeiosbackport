import socket, binascii, sys, time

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

def writemem(s, addr, data: bytes):
    return cmd(s, ("M%x,%x:" % (addr, len(data))).encode() + binascii.hexlify(data))

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    cmd(s, b"Hg" + main_th)
    g = cmd(s, b"g")
    raw = bytearray(binascii.unhexlify(g.strip()))
    regs = [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]
    fp = regs[29]
    frames = []
    addr = fp
    compatBase = None
    for i in range(64):
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        frames.append((addr, nxt, ret))
        if compatBase is None and (ret & 0xfff) == 0x654 and 0x104000000 <= ret <= 0x108000000:
            compatBase = ret - 0x4654
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    def inCompat(x):
        return compatBase is not None and compatBase <= x < compatBase + 0x400000
    def inApp(x):
        return 0x104000000 <= x < 0x108000000 and not inCompat(x)
    sigIdx = None
    for i in range(2, len(frames)):
        if inApp(frames[i][2]) and not inApp(frames[i-1][2]):
            sigIdx = i - 1
            break
    print("compatBase:", hex(compatBase) if compatBase else None, "sigIdx:", sigIdx)
    if compatBase is None or sigIdx is None:
        print("FAIL locate"); return
    hfp = frames[sigIdx-1][0]
    hm = readmem(s, hfp - 0x18, 8)
    uctx = strip(int.from_bytes(hm[0:8], "little"))
    print(f"handler fp={hfp:#x} uctx={uctx:#x}")
    um = readmem(s, uctx, 0x160)
    if not um:
        print("FAIL uctx read"); return
    def uq(off):
        return strip(int.from_bytes(um[off:off+8], "little"))
    savedPc = uq(0x148)
    print(f"savedPc={savedPc:#x} savedSp={uq(0x140):#x} savedFp={uq(0x130):#x} savedLr={uq(0x138):#x}")
    # 1) handler entry -> ret
    haddr = compatBase + 0x4604
    r = writemem(s, haddr, bytes.fromhex("c0035fd6"))
    print("handler->ret:", r)
    # 2) restore regs from ucontext (__ss at uctx+0x48)
    newraw = bytearray(raw)
    def setreg(idx, val):
        newraw[idx*8:idx*8+8] = (val & ((1 << 64) - 1)).to_bytes(8, "little")
    for i in range(29):
        setreg(i, uq(0x48 + i * 8))
    setreg(8, 0)  # dest of skipped load
    setreg(29, uq(0x130))
    setreg(30, uq(0x138))
    setreg(31, uq(0x140))
    setreg(32, savedPc + 4)
    r = cmd(s, b"G" + binascii.hexlify(bytes(newraw)))
    print("G write:", r)
    # 3) continue briefly, interrupt, report pc
    cmd(s, b"Hc" + main_th)
    send_pkt(s, b"c")
    time.sleep(2)
    try:
        s.sendall(b"\x03")
    except Exception as e:
        print("intr err", e)
    try:
        r = recv_pkt(s, timeout=10)
        print("stop:", r[:100])
    except Exception as e:
        print("no stop:", e)
    try:
        cmd(s, b"Hg" + main_th)
        g2 = cmd(s, b"g")
        raw2 = binascii.unhexlify(g2.strip())
        regs2 = [strip(int.from_bytes(raw2[i*8:i*8+8], "little")) for i in range(len(raw2)//8)]
        print(f"after pc={regs2[32]:#x} sp={regs2[31]:#x} fp={regs2[29]:#x} lr={regs2[30]:#x} x0={regs2[0]:#x} x8={regs2[8]:#x}")
        insn = readmem(s, regs2[32], 16)
        print("insn@pc:", insn.hex() if insn else None)
    except Exception as e:
        print("reread err", e)
    s.close()

if __name__ == "__main__":
    main()
