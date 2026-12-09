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
    raw = binascii.unhexlify(g.strip())
    return [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    main_th = threads[0]
    regs = readregs(s, main_th)
    print(f"main pc={regs[32]:#x}")
    # compat base from handler-entry trampoline presence: handler at compat+0x4604;
    # find via fp walk ret 0x654 pattern
    fp = regs[29]
    compatBase = None
    addr = fp
    for i in range(12):
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        if compatBase is None and (ret & 0xfff) == 0x654 and 0x100000000 <= ret <= 0x108000000:
            compatBase = ret - 0x4654
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    print("compatBase:", hex(compatBase) if compatBase else None)
    # libunwind base: pc is in step(); step entry = pc-616 by LLDB earlier (autib at +616)
    pcval = regs[32]
    stepEntry = pcval - 616
    print(f"stepEntry candidate={stepEntry:#x}")
    b = readmem(s, stepEntry, 12)
    print("step bytes:", b.hex() if b else None)
    # patch step entry -> mov x0,xzr; retab
    r = writemem(s, stepEntry, struct.pack("<III", 0xAA1F03E0, 0xD65F0BE0, 0xD503201F))
    print("step patch:", r)
    # patch handler epilogue: NOP bl at +0x472c, ret at +0x4748
    if compatBase:
        r = writemem(s, compatBase + 0x472c, struct.pack("<I", 0xD503201F))
        print("epilogue nop:", r)
        r = writemem(s, compatBase + 0x4748, struct.pack("<I", 0xD65F03C0))
        print("epilogue ret:", r)
    # continue 4s, interrupt, report
    cmd(s, b"Hc" + main_th)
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
        r = cmd(s, b"qfThreadInfo")
        ths = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
        print("threads now:", ths)
        for th in ths[:3]:
            rr = readregs(s, th)
            insn = readmem(s, rr[32], 8)
            print(f"th {th.decode()} pc={rr[32]:#x} sp={rr[31]:#x} fp={rr[29]:#x} insn={insn.hex() if insn else None}")
    except Exception as e:
        print("reread err", e)
    s.close()

if __name__ == "__main__":
    main()
