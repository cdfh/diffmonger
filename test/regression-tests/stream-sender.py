#!/usr/bin/env python3
"""A sender for receive's tests, written from design.md §9.6 alone.

It is the other end of a receive started as

    diffmonger receive R=<mirror> cmd=python3 =-I =stream-sender.py =<source> [=option ...]

so its standard input is receive's output and its standard output receive's
input. It sends the files of <source> as their records: each file's bytes on
disk less its last 16, its checksum (design.md §3), never checking them, and
a blob whole; so a test forges a stream by editing a copy of a repository.
Options (each one argv element):

  version=<64 hex digits>  the protocol version and driver to send
  uuid=<32 hex digits>     the repository-uuid to send
  public=none|<file>       keys/public to send: none, or a file's record
  nodes=<n>,<n>,...        the nodes to send, in this order (by default every
                           node of <source> above the mirror's greatest)
  newest=none|<n>|<n>:<32 hex digits>
                           the newest node to claim: none, or a node, with the
                           checksum that ends its id in <source> or the one
                           given (by default <source>'s newest)
  cut=<bytes>              stop after this many bytes, then exit 0
  no-end                   send no end marker
"""

import os
import struct
import sys

# The protocol version, then the zfs driver's identifier (design.md §3.1, §9.6).
PROTOCOL = bytes.fromhex("7f322153359e40e3a973424d52197d12"
                         "e37cfbbe3516af29f4267ec1df50c161")
CROCKFORD = "0123456789abcdefghjkmnpqrstvwxyz"


class Cut(Exception):
    pass


class Out:
    def __init__(self, limit):
        self.limit = limit
        self.written = 0

    def write(self, data):
        if self.limit is not None and self.written + len(data) > self.limit:
            self.write_all(data[: self.limit - self.written])
            raise Cut()
        self.write_all(data)

    def write_all(self, data):
        while data:
            n = os.write(1, data)
            data = data[n:]
            self.written += n


def u32(n):
    return struct.pack("<I", n)


def u64(n):
    return struct.pack("<Q", n)


def bytes_(b):
    return u32(len(b)) + b


def optional(b):
    return b"\x00" if b is None else b"\x01" + b


def read_exactly(n):
    out = b""
    while len(out) < n:
        chunk = os.read(0, n - len(out))
        if not chunk:
            sys.exit("stream-sender: end of input")
        out += chunk
    return out


def fingerprint_bytes(name):
    """The 6 bytes of a fingerprint's text, or None if name is not one."""
    if len(name) != 9 or any(c not in CROCKFORD for c in name):
        return None
    v = 0
    for c in name:
        v = v << 5 | CROCKFORD.index(c)
    return (v << 3).to_bytes(6, "big")


def main():
    source = sys.argv[1]
    opts = dict(a.split("=", 1) if "=" in a else (a, "") for a in sys.argv[2:])
    out = Out(int(opts["cut"]) if "cut" in opts else None)

    def file(*path):
        with open(os.path.join(source, *path), "rb") as f:
            return f.read()

    def record(*path):
        return file(*path)[:-16]

    try:
        out.write(bytes.fromhex(opts.get("version", PROTOCOL.hex())))

        # receive's protocol version and report: optional(uuid), optional(u64).
        if read_exactly(32) != PROTOCOL:
            sys.exit("stream-sender: wrong protocol version from receive")
        report = read_exactly(struct.unpack("<I", read_exactly(4))[0])
        rest = report[17:] if report[0] == 1 else report[1:]
        greatest = struct.unpack("<Q", rest[1:9])[0] if rest[0] == 1 else None

        uuid = bytes.fromhex(opts["uuid"]) if "uuid" in opts else record("repository-uuid")
        public = opts.get("public")
        if public is None:
            path = os.path.join(source, "keys", "public")
            public = record("keys", "public") if os.path.exists(path) else None
        elif public == "none":
            public = None
        else:
            with open(public, "rb") as f:
                public = f.read()[:-16]

        entries = sorted((fingerprint_bytes(n), n) for n in os.listdir(os.path.join(source, "keys"))
                         if fingerprint_bytes(n))
        held = sorted(int(n) for n in os.listdir(os.path.join(source, "snapshots")))
        newest = opts.get("newest", str(held[-1]) if held else "none")
        if newest == "none":
            newest = None
        elif ":" in newest:
            newest = u64(int(newest.split(":")[0])) + bytes.fromhex(newest.split(":")[1])
        else:
            newest = u64(int(newest)) + file("snapshots", newest, "id")[-16:]
        identity = (uuid + bytes_(record("initargs")) + optional(None if public is None else bytes_(public))
                    + u32(len(entries))
                    + b"".join(fp + bytes_(record("keys", n)) for fp, n in entries)
                    + optional(newest))
        out.write(bytes_(identity))

        if "nodes" in opts:
            nodes = [int(n) for n in opts["nodes"].split(",") if n]
        else:
            nodes = [n for n in held if greatest is None or n > greatest]
        for n in nodes:
            blob = file("snapshots", str(n), "blob")
            out.write(bytes_(optional(bytes_(record("snapshots", str(n), "id")) + u64(len(blob)))))
            out.write(blob)

        if "no-end" not in opts:
            out.write(bytes_(optional(None)))
    except Cut:
        pass
    except BrokenPipeError:
        sys.exit("stream-sender: receive stopped reading")


main()
