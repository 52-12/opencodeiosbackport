import socket, binascii, time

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

def cont_interrupt(s, th, secs):
    cmd(s, b"Hc" + th)
    send_pkt(s, b"c")
    time.sleep(secs)
    try:
        s.sendall(b"\x03")
    except Exception:
        pass
    try:
        r = recv_pkt(s, timeout=10)
        print("stop:", r[:60])
    except Exception as e:
        print("no stop:", e)

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    cmd(s, b"?")
    r = cmd(s, b"qfThreadInfo")
    threads = [t for t in r[1:].split(b",") if t] if r.startswith(b"m") else []
    print("threads:", threads)
    for th in threads[:2]:
        cmd(s, b"Hg" + th)
        g = cmd(s, b"g")
        raw = bytearray(binascii.unhexlify(g.strip()))
        regs = [strip(int.from_bytes(raw[i*8:i*8+8], "little")) for i in range(len(raw)//8)]
        pc, lr = regs[32], regs[30]
        print(f"th {th.decode()} pc={pc:#x} lr={lr:#x} sp={regs[31]:#x} fp={regs[29]:#x}")
        def setreg(idx, val):
            raw[idx*8:idx*8+8] = (val & ((1 << 64) - 1)).to_bytes(8, "little")
        setreg(32, lr)
        setreg(0, 0)
        r = cmd(s, b"G" + binascii.hexlify(bytes(raw)))
        print("  G:", r)
        cont_interrupt(s, th, 3)
        try:
            cmd(s, b"Hg" + th)
            g2 = cmd(s, b"g")
            raw2 = binascii.unhexlify(g2.strip())
            regs2 = [strip(int.from_bytes(raw2[i*8:i*8+8], "little")) for i in range(len(raw2)//8)]
            insn = readmem(s, regs2[32], 8)
            print(f"  after pc={regs2[32]:#x} sp={regs2[31]:#x} fp={regs2[29]:#x} lr={regs2[30]:#x} insn={insn.hex() if insn else None}")
        except Exception as e:
            print("  reread err", e)
    s.close()

if __name__ == "__main__":
    main()
