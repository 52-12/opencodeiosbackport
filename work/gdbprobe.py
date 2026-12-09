import socket, sys, binascii

HOST, PORT = "192.168.50.30", 12345

def cksum(data: bytes) -> int:
    return sum(data) & 0xFF

def send_pkt(s, data: bytes):
    pkt = b"$" + data + b"#" + ("%02x" % cksum(data)).encode()
    s.sendall(pkt)

def recv_pkt(s, timeout=10):
    s.settimeout(timeout)
    buf = b""
    # read until '$'
    while True:
        ch = s.recv(1)
        if not ch:
            raise EOFError("closed")
        if ch == b"$":
            break
        # '+' acks and stray bytes ignored
    data = b""
    while True:
        ch = s.recv(1)
        if ch == b"#":
            break
        data += ch
    c = s.recv(2)
    s.sendall(b"+")
    return data

def cmd(s, data: bytes, timeout=15):
    send_pkt(s, data)
    return recv_pkt(s, timeout)

def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    # initial stop reply query
    r = cmd(s, b"?")
    print("stopreply:", r)
    r = cmd(s, b"qfThreadInfo")
    print("threadinfo:", r)
    threads = []
    if r.startswith(b"m"):
        threads = [t for t in r[1:].split(b",") if t]
        while True:
            r2 = cmd(s, b"qsThreadInfo")
            print("qs:", r2)
            if r2.startswith(b"l") or not r2.startswith(b"m"):
                break
            threads += [t for t in r2[1:].split(b",") if t]
    print("threads:", threads)
    for th in threads:
        cmd(s, b"Hg" + th)
        g = cmd(s, b"g")
        raw = binascii.unhexlify(g.strip())
        regs = []
        for i in range(min(34, len(raw) // 8)):
            regs.append(int.from_bytes(raw[i*8:i*8+8], "little"))
        names = [f"x{i}" for i in range(29)] + ["fp", "lr", "sp", "pc"]
        print(f"--- thread {th.decode()} ({len(raw)} bytes) ---")
        for n, v in zip(names, regs):
            print(f"  {n} = {v:#x}")
        # also dump raw first 36 qwords for layout sanity
        extra = [int.from_bytes(raw[i*8:i*8+8], "little") for i in range(len(raw)//8)]
        print("  raw36:", [hex(x) for x in extra[:36]])
    s.close()

if __name__ == "__main__":
    main()
