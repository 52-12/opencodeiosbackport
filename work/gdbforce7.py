import socket, binascii, time, struct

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

def readregs(s, th):
    cmd(s, b"Hg" + th)
    g = cmd(s, b"g")
    raw = bytearray(binascii.unhexlify(g.strip()))
    regs = [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]
    return raw, regs

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    print("threads:", threads)
    raw, regs = readregs(s, main_th)
    fp = regs[29]
    print(f"main pc={regs[32]:#x} fp={fp:#x}")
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
        if compatBase is None and (ret & 0xfff) == 0x654 and 0x100000000 <= ret <= 0x108000000:
            compatBase = ret - 0x4654
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    print("compatBase:", hex(compatBase) if compatBase else None)
    def inCompat(x):
        return compatBase is not None and compatBase <= x < compatBase + 0x400000
    def inApp(x):
        return 0x100000000 <= x < 0x108000000 and not inCompat(x)
    sigIdx = None
    for i in range(2, len(frames)):
        if inApp(frames[i][2]) and not inApp(frames[i-1][2]):
            sigIdx = i - 1
            break
    print("sigIdx:", sigIdx)
    if compatBase is None or sigIdx is None:
        print("FAIL locate"); return
    hfp = frames[sigIdx-1][0]
    hm = readmem(s, hfp - 0x18, 8)
    uctx = strip(int.from_bytes(hm[0:8], "little"))
    um = readmem(s, uctx, 0x160)
    def uq(off):
        return strip(int.from_bytes(um[off:off+8], "little"))
    savedPc = uq(0x148)
    print(f"uctx={uctx:#x} savedPc={savedPc:#x} savedSp={uq(0x140):#x} savedFp={uq(0x130):#x} savedLr={uq(0x138):#x}")
    # 1) handler trampoline: ldr x9,[x2,#0x148]; add x9,#4; str x9,[x2,#0x148]; ret
    def ldr_imm(rt, rn, imm):
        return struct.pack("<I", 0xF9400000 | ((imm >> 3) << 10) | (rn << 5) | rt)
    def str_imm(rs, rn, imm):
        return struct.pack("<I", 0xF9000000 | ((imm >> 3) << 10) | (rn << 5) | rs)
    code = ldr_imm(9, 2, 0x148) + struct.pack("<I", 0x91001129) + str_imm(9, 2, 0x148) + struct.pack("<I", 0xD65F03C0)
    r = writemem(s, compatBase + 0x4604, code)
    print("trampoline patch:", r, code.hex())
    # 2) restore saved context, pc+4
    newraw = bytearray(raw)
    def setreg(idx, val):
        newraw[idx*8:idx*8+8] = (val & ((1 << 64) - 1)).to_bytes(8, "little")
    for i in range(29):
        setreg(i, uq(0x48 + i * 8))
    setreg(29, uq(0x130))
    setreg(30, uq(0x138))
    setreg(31, uq(0x140))
    setreg(32, savedPc + 4)
    r = cmd(s, b"G" + binascii.hexlify(bytes(newraw)))
    print("restore G:", r)
    # 3) continue / interrupt / report loop with NOP iteration
    lastPc = None
    for it in range(8):
        cmd(s, b"Hc" + main_th)
        send_pkt(s, b"c")
        time.sleep(3)
        try:
            s.sendall(b"\x03")
        except Exception as e:
            print("intr err", e); break
        try:
            r = recv_pkt(s, timeout=10)
            print(f"iter{it} stop:", r[:60])
        except Exception as e:
            print(f"iter{it} no stop:", e); break
        try:
            raw2, regs2 = readregs(s, main_th)
        except Exception as e:
            print("reread err", e); break
        insn = readmem(s, regs2[32], 8)
        print(f"iter{it} pc={regs2[32]:#x} sp={regs2[31]:#x} fp={regs2[29]:#x} insn={insn.hex() if insn else None}")
        if regs2[32] == lastPc:
            r = writemem(s, regs2[32], struct.pack("<I", 0xD503201F))
            print(f"iter{it} NOP patch @{regs2[32]:#x}:", r)
        lastPc = regs2[32]
    s.close()

if __name__ == "__main__":
    main()
