import socket, binascii, sys

HOST, PORT = "192.168.50.30", 12345
def strip(v):
    v &= (1 << 48) - 1
    if v > 0x7fffffffff:
        v &= (1 << 39) - 1
    return v
MASK = (1 << 48) - 1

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
    print("threads:", threads)
    main_th = threads[0]
    cmd(s, b"Hg" + main_th)
    g = cmd(s, b"g")
    raw = binascii.unhexlify(g.strip())
    regs = [int.from_bytes(raw[i*8:i*8+8], "little") for i in range(len(raw)//8)]
    pc = strip(regs[32])
    fp = strip(regs[29])
    print(f"main pc={pc:#x} fp={fp:#x} lr={strip(regs[30]):#x} sp={strip(regs[31]):#x}")
    print(f"x0={regs[0]:#x} x1={regs[1]:#x} x19={regs[19]:#x} x20={regs[20]:#x}")
    # walk fp chain
    addr = fp
    for i in range(48):
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            print(f"frame {i} fp={addr:#x} READFAIL")
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        print(f"frame {i} fp={addr:#x} next={nxt:#x} ret={ret:#x}")
        if nxt == 0 or nxt <= addr:
            print("chain end")
            break
        addr = nxt
    s.close()

if __name__ == "__main__":
    main()
