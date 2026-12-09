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
    pc = regs[32]
    print(f"main pc={pc:#x} sp={regs[31]:#x} fp={regs[29]:#x}")
    insn = readmem(s, pc, 16)
    print("insn@pc:", insn.hex() if insn else None)
    r = writemem(s, pc, struct.pack("<I", 0xD503201F))
    print("nop patch:", r)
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
