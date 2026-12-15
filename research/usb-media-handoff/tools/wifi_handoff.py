#!/usr/bin/env python3
r"""Client for the ZuluSCSI Wi-Fi media handoff: commands and image data over
one TCP connection. Protocol: ../09-wifi-handoff.md.

    wifi_handoff.py HOST status
    wifi_handoff.py HOST take 4
    wifi_handoff.py HOST give 4
    wifi_handoff.py HOST images 4
    wifi_handoff.py HOST load 4 2
    wifi_handoff.py HOST read 4 0 2048 out.bin          # sectors 0..2047 to a file
    wifi_handoff.py HOST write 4 0 in.bin               # a file to sector 0 onwards
    wifi_handoff.py HOST backup 4 image.img             # take, read the whole image, give
    wifi_handoff.py HOST test 4                         # pattern image: verify, write, verify
    wifi_handoff.py HOST test 4 --speed                 # the same, plus a full read and rewrite

HOST is the board's address or host name (zuluscsi.local by default), with
an optional :port (default 4321). --key KEY if the board wants one
(WiFiMediaHandoffKey).

"test" works on the patterned test image of test_image.py (every sector holds
its own number), like the USB tests: it overwrites the marker runs and puts
the pattern back. Never run "test" or "write" on a real image you need.

Only the Python standard library is needed. The Client class can be used
from other programs.
"""

import argparse
import os
import socket
import sys
import time
import zlib

SECTOR_SIZE = 512
DEFAULT_PORT = 4321


class HandoffError(Exception):
    """The board answered @ERR, or the connection failed."""


class Client:
    def __init__(self, host, port=DEFAULT_PORT, key=None, timeout=15.0, verbose=False):
        self.verbose = verbose
        self.events = []
        self._buf = b""
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        hello = self._line()
        if not hello.startswith("@HELLO"):
            raise HandoffError("unexpected greeting: %r" % hello)
        self.hello = hello
        self.info = parse_fields(hello)
        if self.info.get("auth") == "required":
            if not key:
                raise HandoffError("the board wants a key (WiFiMediaHandoffKey), use --key")
            self.command("@auth " + key)

    def close(self):
        try:
            self.sock.sendall(b"@quit\n")
        except OSError:
            pass
        self.sock.close()

    # Low level

    def _fill(self):
        chunk = self.sock.recv(65536)
        if not chunk:
            raise HandoffError("the board closed the connection")
        self._buf += chunk

    def _line(self):
        while b"\n" not in self._buf:
            self._fill()
        raw, self._buf = self._buf.split(b"\n", 1)
        line = raw.decode("ascii", errors="replace").rstrip("\r")
        if self.verbose:
            print("<", line)
        return line

    def _bytes(self, n):
        while len(self._buf) < n:
            self._fill()
        data, self._buf = self._buf[:n], self._buf[n:]
        return data

    def _send(self, line, data=b""):
        if self.verbose:
            print(">", line)
        self.sock.sendall(line.encode("ascii") + b"\n" + data)

    def _reply(self, word):
        """Lines up to "@OK <word>" or "@ERR <word>". Events are kept apart."""
        lines = []
        while True:
            line = self._line()
            if line.startswith("@EVENT"):
                self.events.append(line)
                continue
            lines.append(line)
            if line.startswith("@OK " + word) or line.startswith("@ERR " + word) or \
               line.startswith("@ERR unknown-command") or line.startswith("@ERR line-too-long"):
                if line.startswith("@ERR"):
                    raise HandoffError(line)
                return lines

    # Commands

    def command(self, line):
        """Send an '@' command line, return the reply lines (the last is @OK)."""
        self._send(line)
        return self._reply(line.split()[0][1:])

    def status(self):
        return self.command("@status")

    def take(self, scsi_id):
        return parse_fields(self.command("@take %d" % scsi_id)[-1])

    def give(self, scsi_id):
        return self.command("@give %d" % scsi_id)

    def read(self, scsi_id, lba, count):
        """Read sectors; the board's CRC-32 is checked."""
        self._send("@read %d %d %d" % (scsi_id, lba, count))
        while True:
            line = self._line()
            if line.startswith("@EVENT"):
                self.events.append(line)
                continue
            if line.startswith("@ERR read"):
                raise HandoffError(line)
            if line.startswith("@DATA read"):
                break
            raise HandoffError("unexpected line: %r" % line)
        nbytes = int(parse_fields(line)["bytes"])
        data = self._bytes(nbytes)
        end = self._reply("read")[-1]
        crc = int(parse_fields(end)["crc32"], 16)
        if crc != zlib.crc32(data):
            raise HandoffError("CRC mismatch on read: board %08x, received %08x" % (crc, zlib.crc32(data)))
        return data

    def write(self, scsi_id, lba, data):
        """Write whole sectors; the board's CRC-32 of what it received is checked."""
        if len(data) == 0 or len(data) % SECTOR_SIZE:
            raise ValueError("data must be whole sectors")
        count = len(data) // SECTOR_SIZE
        self._send("@write %d %d %d" % (scsi_id, lba, count), data)
        end = self._reply("write")[-1]
        crc = int(parse_fields(end)["crc32"], 16)
        if crc != zlib.crc32(data):
            raise HandoffError("CRC mismatch on write: board %08x, sent %08x" % (crc, zlib.crc32(data)))
        return end


def parse_fields(line):
    """key=value fields of a reply line. A value runs to the next space,
    except "image=", "name=" and "folder=", which run to the end."""
    fields = {}
    rest = line
    for last in ("image=", "name=", "folder="):
        i = rest.find(" " + last)
        if i >= 0:
            fields[last[:-1]] = rest[i + 1 + len(last):]
            rest = rest[:i]
    for word in rest.split():
        if "=" in word:
            k, v = word.split("=", 1)
            fields[k] = v
    return fields


def split_host(host):
    if ":" in host:
        name, port = host.rsplit(":", 1)
        return name, int(port)
    return host, DEFAULT_PORT


# Transfers in pieces, with progress

PIECE = 256  # sectors per @read / @write, 128 kB


def read_range(client, scsi_id, lba, count, sink=None):
    start = time.monotonic()
    out = []
    done = 0
    while done < count:
        n = min(PIECE, count - done)
        data = client.read(scsi_id, lba + done, n)
        if sink:
            sink(lba + done, data)
        else:
            out.append(data)
        done += n
    elapsed = time.monotonic() - start
    return b"".join(out), elapsed


def write_range(client, scsi_id, lba, data):
    start = time.monotonic()
    for offset in range(0, len(data), PIECE * SECTOR_SIZE):
        piece = data[offset:offset + PIECE * SECTOR_SIZE]
        client.write(scsi_id, lba + offset // SECTOR_SIZE, piece)
    return time.monotonic() - start


def kbs(nbytes, seconds):
    return nbytes / 1024 / seconds if seconds > 0 else 0


# The test on the patterned image

def pattern_test(client, scsi_id, speed):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import test_image as ti

    taken = client.take(scsi_id)
    sectors = int(taken["sectors"])
    print("take: %s sectors" % sectors)
    failures = 0
    try:
        def verify(label, marked, count):
            nonlocal failures
            bad = 0

            def check(first, data):
                nonlocal bad
                n = len(data) // SECTOR_SIZE
                if data != ti.make_chunk(first, n, marked):
                    for i in range(n):
                        if data[i * SECTOR_SIZE:(i + 1) * SECTOR_SIZE] != \
                           ti.make_chunk(first + i, 1, marked):
                            bad += 1

            _, elapsed = read_range(client, scsi_id, 0, count, check)
            print("%s: checked %d sectors, %d wrong, %.1f s = %.0f kB/s"
                  % (label, count, bad, elapsed, kbs(count * SECTOR_SIZE, elapsed)))
            failures += bad

        first_check = sectors if speed else min(sectors, 8192)
        verify("verify", False, first_check)

        if speed:
            start = time.monotonic()
            for first in range(0, sectors, PIECE):
                n = min(PIECE, sectors - first)
                client.write(scsi_id, first, ti.make_chunk(first, n))
            elapsed = time.monotonic() - start
            print("rewrite: %d sectors, %.1f s = %.0f kB/s"
                  % (sectors, elapsed, kbs(sectors * SECTOR_SIZE, elapsed)))

        def write_runs(marked):
            start = time.monotonic()
            total = 0
            for first, count in ti.MARK_RUNS:
                for offset in range(0, count, PIECE):
                    n = min(PIECE, count - offset)
                    client.write(scsi_id, first + offset, ti.make_chunk(first + offset, n, marked))
                    total += n
            elapsed = time.monotonic() - start
            print("%s: %d sectors, %.1f s" % ("mark" if marked else "unmark", total, elapsed))

        def verify_runs(label, marked):
            nonlocal failures
            bad = 0
            for first, count in ti.MARK_RUNS:
                lo = max(0, first - 4)
                hi = min(sectors, first + count + 4)
                data, _ = read_range(client, scsi_id, lo, hi - lo)
                for i in range(hi - lo):
                    if data[i * SECTOR_SIZE:(i + 1) * SECTOR_SIZE] != ti.make_chunk(lo + i, 1, marked):
                        bad += 1
            print("%s: marker runs and their neighbours, %d wrong" % (label, bad))
            failures += bad

        write_runs(True)
        client.give(scsi_id)
        client.take(scsi_id)
        verify_runs("verify marked after give and take", True)
        write_runs(False)
        client.give(scsi_id)
        client.take(scsi_id)
        verify_runs("verify unmarked after give and take", False)
        verify("verify", False, first_check)
    finally:
        client.give(scsi_id)
        print("give: done")

    print("PASS" if failures == 0 else "FAIL: %d wrong sectors" % failures)
    return 0 if failures == 0 else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="board address or host name, optionally :port (default zuluscsi.local)")
    ap.add_argument("action", choices=["status", "take", "give", "images", "load", "read", "write",
                                       "backup", "test", "raw"])
    ap.add_argument("args", nargs="*")
    ap.add_argument("--key", help="WiFiMediaHandoffKey of the board")
    ap.add_argument("--speed", action="store_true", help="test: also read and rewrite the whole image")
    ap.add_argument("-v", "--verbose", action="store_true", help="print every line")
    a = ap.parse_args()

    host, port = split_host(a.host)
    client = Client(host, port, key=a.key, verbose=a.verbose)
    try:
        if a.action == "status":
            print(client.hello)
            for line in client.status():
                print(line)
        elif a.action in ("take", "give", "images"):
            for line in client.command("@%s %s" % (a.action, " ".join(a.args))):
                print(line)
        elif a.action == "load":
            for line in client.command("@load " + " ".join(a.args)):
                print(line)
        elif a.action == "raw":
            for line in client.command(" ".join(a.args)):
                print(line)
        elif a.action == "read":
            scsi_id, lba, count, path = int(a.args[0]), int(a.args[1]), int(a.args[2]), a.args[3]
            data, elapsed = read_range(client, scsi_id, lba, count)
            with open(path, "wb") as f:
                f.write(data)
            print("read %d sectors in %.1f s = %.0f kB/s" % (count, elapsed, kbs(len(data), elapsed)))
        elif a.action == "write":
            scsi_id, lba, path = int(a.args[0]), int(a.args[1]), a.args[2]
            with open(path, "rb") as f:
                data = f.read()
            elapsed = write_range(client, scsi_id, lba, data)
            print("wrote %d sectors in %.1f s = %.0f kB/s"
                  % (len(data) // SECTOR_SIZE, elapsed, kbs(len(data), elapsed)))
        elif a.action == "backup":
            scsi_id, path = int(a.args[0]), a.args[1]
            sectors = int(client.take(scsi_id)["sectors"])
            try:
                with open(path, "wb") as f:
                    _, elapsed = read_range(client, scsi_id, 0, sectors, lambda lba, d: f.write(d))
            finally:
                client.give(scsi_id)
            print("saved %d sectors to %s in %.1f s = %.0f kB/s"
                  % (sectors, path, elapsed, kbs(sectors * SECTOR_SIZE, elapsed)))
        elif a.action == "test":
            return pattern_test(client, int(a.args[0]), a.speed)
        for event in client.events:
            print(event)
        return 0
    except HandoffError as e:
        print("error:", e)
        return 1
    finally:
        client.close()


if __name__ == "__main__":
    sys.exit(main())
