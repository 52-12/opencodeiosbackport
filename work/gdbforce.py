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
    r = cmd(s, ("M%x,%x:" % (addr, len(data))).encode() + binascii.hexlify(data))
    return r

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    print("main thread:", main_th)
    cmd(s, b"Hg" + main_th)
    g = cmd(s, b"g")
    raw = bytearray(binascii.unhexlify(g.strip()))
    regs = [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]
    fp = regs[29]
    print(f"start pc={regs[32]:#x} fp={fp:#x}")
    # walk frames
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
    print("compatBase:", hex(compatBase) if compatBase else None)
    for i, (a, n, ret) in enumerate(frames[:16]):
        print(f"f{i} fp={a:#x} ret={ret:#x}")
    if compatBase is None:
        print("FAIL no compat base"); return
    def inCompat(x):
        return compatBase <= x < compatBase + 0x400000
    def inApp(x):
        return 0x104000000 <= x < 0x108000000 and not inCompat(x)
    # find original-fault sigtramp: last frame before first app-ret frame
    sigIdx = None
    for i in range(2, len(frames)):
        if inApp(frames[i][2]) and not inApp(frames[i-1][2]):
            sigIdx = i - 1
            break
    print("sigtramp idx:", sigIdx, "appframe:", frames[sigIdx+1] if sigIdx is not None else None)
    if sigIdx is None:
        print("FAIL no sigtramp"); return
    sigfp = frames[sigIdx][0]
    appfp = frames[sigIdx+1][0]
    # Original handler frame is frames[sigIdx-1] (decSigHandler below sigtramp);
    # its saved x21 (uctx arg) is at [fp-0x18] (stp x22,x21,[sp,#0x70], sp=fp-0x90).
    hfp = frames[sigIdx-1][0]
    hm = readmem(s, hfp - 0x18, 8)
    uctxPtr = strip(int.from_bytes(hm[0:8], "little")) if hm else 0
    print(f"handler fp={hfp:#x} uctxPtr={uctxPtr:#x}")
    if uctxPtr:
        um = readmem(s, uctxPtr, 0x160)
        if um:
            for off in range(0x100, 0x150, 8):
                v = strip(int.from_bytes(um[off:off+8], "little"))
                print(f"  uctx+{off:#x} = {v:#x}")
    # dump stack below sigfp, find [sp,pc] pair with fp-slot == appfp at pc-24
    start = sigfp - 0x300
    mem = readmem(s, start, 0x340)
    if not mem:
        print("FAIL dump"); return
    def qword_at(a):
        off = a - start
        if off < 0 or off + 8 > len(mem):
            return None
        return strip(int.from_bytes(mem[off:off+8], "little"))
    cand = None
    for off in range(0, len(mem) - 16, 8):
        spv = qword_at(start + off)
        pcv = qword_at(start + off + 8)
        if spv is None or pcv is None:
            continue
        fpv = qword_at(start + off + 8 - 24)
        lrv = qword_at(start + off + 8 - 16)
        if 0x16b000000 <= spv <= 0x16cffffff and 0x100000000 <= pcv < 0x200000000:
            print(f"pair@{start+off:#x} sp={spv:#x} pc={pcv:#x} fp={fpv:#x} lr={lrv:#x} (appfp={appfp:#x})")
        if fpv == appfp and (0x104000000 <= pcv < 0x108000000 or 0x1a0000000 <= pcv < 0x1c0000000):
            cand = (start + off, spv, pcv)
            print(f"ctx candidate sp@{start+off:#x} sp={spv:#x} pc={pcv:#x}")
            break
    if not cand:
        print("FAIL no ctx candidate"); return
    spAddr, savedSp, savedPc = cand
    ssStart = spAddr - 248
    def ssq(off):
        return qword_at(ssStart + off)
    print(f"ssStart={ssStart:#x} savedPc={savedPc:#x} savedSp={savedSp:#x}")
    print(f"savedfp={ssq(232):#x} savedlr={ssq(240):#x} x0={ssq(0):#x}")
    # 1) patch decSigHandler entry -> ret
    haddr = compatBase + 0x4604
    r = writemem(s, haddr, bytes.fromhex("c0035fd6"))
    print("handler ret patch:", r, "@", hex(haddr))
    # 2) build restored register set from saved context
    newraw = bytearray(raw)
    def setreg(idx, val):
        newraw[idx*8:idx*8+8] = (val & ((1<<64)-1)).to_bytes(8, "little")
    for i in range(29):
        v = ssq(i*8)
        if v is not None:
            setreg(i, v)
    if ssq(232) is not None: setreg(29, ssq(232))
    if ssq(240) is not None: setreg(30, ssq(240))
    setreg(31, savedSp)
    setreg(32, savedPc + 4)
    r = cmd(s, b"G" + binascii.hexlify(bytes(newraw)))
    print("G write:", r)
    # 3) continue, interrupt after 3s, report pc
    cmd(s, b"Hc" + main_th)
    send_pkt(s, b"c")
    time.sleep(3)
    try:
        s.sendall(b"\x03")
    except Exception as e:
        print("interrupt send err", e)
    try:
        r = recv_pkt(s, timeout=10)
        print("stop after interrupt:", r[:120])
    except Exception as e:
        print("no stop reply:", e)
    # read regs again
    try:
        cmd(s, b"Hg" + main_th)
        g2 = cmd(s, b"g")
        raw2 = binascii.unhexlify(g2.strip())
        regs2 = [strip(int.from_bytes(raw2[i*8:i*8+8], "little")) for i in range(len(raw2)//8)]
        print(f"after: pc={regs2[32]:#x} sp={regs2[31]:#x} fp={regs2[29]:#x} lr={regs2[30]:#x} x0={regs2[0]:#x}")
        insn = readmem(s, regs2[32], 16)
        print("insn@pc:", insn.hex() if insn else None)
    except Exception as e:
        print("reread err", e)
    s.close()

if __name__ == "__main__":
    main()
