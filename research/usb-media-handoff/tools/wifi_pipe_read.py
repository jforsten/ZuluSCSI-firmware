"""Wi-Fi read speed with several @read commands queued. Read-only: takes the
drive, reads <sectors> sectors from sector 0 and checks each piece's CRC-32,
gives the drive back and prints the board's @wifistat. See 10-handoff-speed.md.

    wifi_pipe_read.py <host> <id> <sectors> <depth> [piece]

depth: @read commands in flight (1 = wait for each, like wifi_handoff.py);
piece: sectors per @read, default 256 (128 kB).
"""
import socket, sys, time, zlib

host, sid, total, depth = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
piece = int(sys.argv[5]) if len(sys.argv) > 5 else 256

s = socket.create_connection((host, 4321), timeout=30)
s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
buf = b""

def fill():
    global buf
    d = s.recv(1 << 20)
    if not d:
        raise SystemExit("closed")
    buf += d

def line():
    global buf
    while b"\n" not in buf:
        fill()
    l, buf = buf.split(b"\n", 1)
    return l.decode(errors="replace").strip()

def take_bytes(n):
    global buf
    while len(buf) < n:
        fill()
    d, buf = buf[:n], buf[n:]
    return d

def reply(word):
    while True:
        l = line()
        if l.startswith("@EVENT"):
            continue
        if l.startswith("@OK " + word) or l.startswith("@ERR"):
            return l

print(line())  # @HELLO
s.sendall(b"@take %d\n" % sid)
print(reply("take"))
try:
    sent = done = 0
    start = time.monotonic()
    nbytes = 0
    while done < total:
        while sent < total and (sent - done) < depth * piece:
            n = min(piece, total - sent)
            s.sendall(b"@read %d %d %d\n" % (sid, sent, n))
            sent += n
        while True:
            l = line()
            if l.startswith("@DATA read"):
                break
            if l.startswith("@ERR"):
                raise SystemExit(l)
        n = int(l.split("bytes=")[1].split()[0])
        data = take_bytes(n)
        end = reply("read")
        crc = int(end.split("crc32=")[1].split()[0], 16)
        if crc != zlib.crc32(data):
            raise SystemExit("CRC mismatch")
        nbytes += n
        done += n // 512
    el = time.monotonic() - start
    print("depth %d piece %d: %d sectors in %.1f s = %.0f kB/s" % (depth, piece, total, el, nbytes / 1024 / el))
finally:
    s.sendall(b"@give %d\n" % sid)
    print(reply("give"))
    s.sendall(b"@wifistat\n")
    print(reply("wifistat"))
    s.sendall(b"@quit\n")
    s.close()
