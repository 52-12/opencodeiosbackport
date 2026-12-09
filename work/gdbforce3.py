import socket, binascii, time, sys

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
    raw = binascii.unhexlify(g.strip())
    return [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    regs = readregs(s, main_th)
    fp = regs[29]
    print(f"main pc={regs[32]:#x}")
    # walk a few frames to find compat base via decSigHandler ret (base+0x4654)
    compatBase = None
    addr = fp
    for i in range(10):
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        print(f"f{i} fp={addr:#x} ret={ret:#x}")
        if compatBase is None and (ret & 0xfff) == 0x654 and 0x100000000 <= ret <= 0x108000000:
            compatBase = ret - 0x4654
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    print("compatBase:", hex(compatBase) if compatBase else None)
    if compatBase is None:
        print("FAIL base"); return
    # trampoline at decSigHandler entry: ldr x9,[x2,#0x148]; add x9,#4; str; ret
    tramp = bytes.fromhex("49440a94" "29011191" "49440a94".replace("49440a94", "49440af9"))
    # build explicitly:
    import struct as _st
    def ldr_xt_xt_imm(rd, rn, imm):
        return _st.pack("<I", 0xF9400000 | ((imm >> 3) << 10) | (rn << 5) | rd)
    def str_xt_xt_imm(rs, rn, imm):
        return _st.pack("<I", 0xF9000000 | ((imm >> 3) << 10) | (rn << 5) | rs)
    code = ldr_xt_xt_imm(9, 2, 0x148) + _st.pack("<I", 0x91001129) + str_xt_xt_imm(9, 2, 0x148) + _st.pack("<I", 0xD65F03C0)
    print("tramp bytes:", code.hex())
    r = writemem(s, compatBase + 0x4604, code)
    print("tramp patch:", r)
    # continue all threads briefly then interrupt
    send_pkt(s, b"c")
    time.sleep(4)
    try:
        s.sendall(b"\x03")
    except Exception as e:
        print("intr err", e)
    try:
        r = recv_pkt(s, timeout=10)
        print("stop:", r[:80])
    except Exception as e:
        print("no stop:", e)
    try:
        # refresh thread list
        r = cmd(s, b"qfThreadInfo")
        ths = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
        print("threads now:", ths)
        for th in ths[:2]:
            regs2 = readregs(s, th)
            insn = readmem(s, regs2[32], 8)
            print(f"th {th.decode()} pc={regs2[32]:#x} sp={regs2[31]:#x} fp={regs2[29]:#x} insn={insn.hex() if insn else None}")
    except Exception as e:
        print("reread err", e)
    s.close()

if __name__ == "__main__":
    main()
