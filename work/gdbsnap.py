#!/usr/bin/env python3
"""gdbsnap.py - read-only all-thread snapshot via GDB RSP.

Patterned after gdbwalk2.py, but enumerates ALL threads instead of only
the main thread. Run ON DEVICE (debugserver is IP-bound to the device):

    # on device, in background:
    debugserver_azj15 192.168.50.30:12345 --attach=<pid>
    # on device, client (loopback to itself):
    /var/jb/usr/bin/python3 /var/mobile/gdbsnap.py

Prints one JSON object per line, per thread:
    {"tid": "...", "pc": "0x...", "lr": "0x...", "sp": "0x...",
     "fp": "0x...", "frames": [{"fp": "0x...", "next": "0x...",
                                 "ret": "0x..."}, ...]}
frames is an FP-chain walk capped at 20, PAC-stripped exactly as
gdbwalk2 (mask 48-bit, then if > 0x7fffffffff mask 39-bit).

Read-only by construction: only ?, qfThreadInfo/qsThreadInfo, Hg, g and
m packets are ever sent. Never c (continue), s (step), M/m-write, G, D.
Socket is closed in a finally block.

Optional argv overrides: gdbsnap.py [host] [port]
(default 192.168.50.30 12345)."""
import socket, binascii, sys, json

HOST = sys.argv[1] if len(sys.argv) > 1 else "192.168.50.30"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 12345
MAX_FRAMES = 20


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


def list_threads(s):
    threads = []
    r = cmd(s, b"qfThreadInfo")
    if r.startswith(b"m"):
        threads += [t for t in r[1:].split(b",") if t]
        # Subsequent batches: qsThreadInfo until server replies 'l'
        # (end) or a non-'m' packet. Capped to avoid looping forever.
        for _ in range(100):
            r = cmd(s, b"qsThreadInfo")
            if not r.startswith(b"m"):
                break
            threads += [t for t in r[1:].split(b",") if t]
    return threads


def snapshot_thread(s, th):
    tid = th.decode("utf-8", "replace")
    entry = {"tid": tid, "pc": None, "lr": None, "sp": None, "fp": None,
             "frames": []}
    cmd(s, b"Hg" + th)
    g = cmd(s, b"g")
    raw = binascii.unhexlify(g.strip())
    regs = [strip(int.from_bytes(raw[i * 8:i * 8 + 8], "little"))
            for i in range(len(raw) // 8)]
    if len(regs) < 33:
        entry["error"] = "short g reply (%d regs)" % len(regs)
        return entry
    # arm64 debugserver layout: x0..x28, x29=fp, x30=lr, x31=sp, x32=pc
    fp, lr, sp, pc = regs[29], regs[30], regs[31], regs[32]
    entry.update({"pc": hex(pc), "lr": hex(lr), "sp": hex(sp), "fp": hex(fp)})
    addr = fp
    for _ in range(MAX_FRAMES):
        if not addr:
            break
        mem = readmem(s, addr, 16)
        if not mem or len(mem) < 16:
            break
        nxt = strip(int.from_bytes(mem[0:8], "little"))
        ret = strip(int.from_bytes(mem[8:16], "little"))
        entry["frames"].append({"fp": hex(addr), "next": hex(nxt),
                                 "ret": hex(ret)})
        if nxt == 0 or nxt <= addr:
            break
        addr = nxt
    return entry


def main():
    s = socket.create_connection((HOST, PORT), timeout=10)
    try:
        cmd(s, b"?")
        threads = list_threads(s)
        for th in threads:
            try:
                entry = snapshot_thread(s, th)
            except Exception as e:
                entry = {"tid": th.decode("utf-8", "replace"), "pc": None,
                         "lr": None, "sp": None, "fp": None, "frames": [],
                         "error": str(e)}
            print(json.dumps(entry), flush=True)
    finally:
        try:
            s.close()
        except Exception:
            pass


if __name__ == "__main__":
    main()
