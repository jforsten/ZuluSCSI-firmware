"""Wi-Fi write speed with several @write commands in flight. Takes the drive,
writes <file> from sector 0 (all of it, or the first [sectors] sectors),
checks each piece's CRC-32, gives the drive back and prints @wifistat.
It overwrites the image: use it only on a test image, for example with the
pattern from "test_image.py create". See 10-handoff-speed.md.

    wifi_pipe_write.py <host> <id> <file> <depth> [piece] [sectors]
"""
import socket, sys, time, zlib

host, sid, path, depth = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4])
piece = int(sys.argv[5]) if len(sys.argv) > 5 else 256
data = open(path, "rb").read()
total = len(data) // 512
if len(sys.argv) > 6:
    total = min(total, int(sys.argv[6]))

s = socket.create_connection((host, 4321), timeout=60)
s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
buf = b""

def line():
    global buf
    while b"\n" not in buf:
        d = s.recv(65536)
        if not d:
            raise SystemExit("closed")
        buf += d
    l, buf = buf.split(b"\n", 1)
    return l.decode(errors="replace").strip()

def reply(word):
    while True:
        l = line()
        if l.startswith("@EVENT"):
            continue
        if l.startswith("@OK " + word) or l.startswith("@ERR"):
            return l

print(line())
s.sendall(b"@take %d\n" % sid)
print(reply("take"))
try:
    pending = []  # (lba, count)
    sent = 0
    start = time.monotonic()
    while sent < total or pending:
        while sent < total and len(pending) < depth:
            n = min(piece, total - sent)
            chunk = data[sent * 512:(sent + n) * 512]
            s.sendall(b"@write %d %d %d\n" % (sid, sent, n) + chunk)
            pending.append((sent, n, zlib.crc32(chunk)))
            sent += n
        r = reply("write")
        lba, n, crc = pending.pop(0)
        if r.startswith("@ERR") or int(r.split("crc32=")[1].split()[0], 16) != crc:
            raise SystemExit("write failed at %d: %s" % (lba, r))
    el = time.monotonic() - start
    print("depth %d piece %d: wrote %d sectors in %.1f s = %.0f kB/s"
          % (depth, piece, total, el, total * 512 / 1024 / el))
finally:
    s.sendall(b"@give %d\n" % sid)
    print(reply("give"))
    s.sendall(b"@wifistat\n")
    print(reply("wifistat"))
    s.sendall(b"@quit\n")
    s.close()
