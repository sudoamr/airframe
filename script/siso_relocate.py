#!/usr/bin/env python3
"""Relocate a Siso build directory to another source checkout.

Siso stores absolute paths in two files: .siso_fs_state (zstd-compressed
protobuf: path -> digest, mtime, command hash) and .siso_deps (ninja deps log
v4). Copying an out/ dir to another checkout leaves them pointing at the old
tree, so Siso can't find any command hash and rebuilds everything. This
rewrites path prefixes and keeps every digest, mtime and hash as is.

Usage: siso_relocate.py OUT_DIR OLD_PREFIX NEW_PREFIX [OLD2 NEW2 ...]
Prefixes are plain byte prefixes, e.g.
  /old/src/out/Default/ /new/src/out/Release/   /old/src/ /new/src/
(more specific first). Writes .bak copies before touching anything.
"""
import os
import shutil
import struct
import subprocess
import sys


def varint(buf, i):
    shift = val = 0
    while True:
        b = buf[i]
        i += 1
        val |= (b & 0x7F) << shift
        if b < 0x80:
            return val, i
        shift += 7


def enc_varint(v):
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


class Rewriter:
    def __init__(self, pairs):
        self.pairs = pairs
        self.marker = min((o for o, _ in pairs), key=len)
        self.count = 0

    def sub(self, s):
        for old, new in self.pairs:
            if s.startswith(old):
                self.count += 1
                return new + s[len(old):]
        if self.marker in s:  # embedded, not a prefix: replace anywhere
            for old, new in self.pairs:
                if old in s:
                    self.count += 1
                    return s.replace(old, new)
        return s

    def message(self, buf):
        """Rewrite a protobuf message; raises ValueError if buf isn't one."""
        out = bytearray()
        i, n = 0, len(buf)
        while i < n:
            key, j = varint(buf, i)
            wt = key & 7
            if key >> 3 == 0:
                raise ValueError("field 0")
            if wt == 0:
                _, k = varint(buf, j)
                out += buf[i:k]
                i = k
            elif wt == 1:
                out += buf[i:j + 8]
                i = j + 8
            elif wt == 5:
                out += buf[i:j + 4]
                i = j + 4
            elif wt == 2:
                ln, k = varint(buf, j)
                val = buf[k:k + ln]
                if k + ln > n:
                    raise ValueError("overrun")
                if self.marker in val:
                    if val.startswith(b"/"):
                        val = self.sub(val)  # a path string
                    else:
                        try:
                            val = self.message(val)  # a nested message holding paths
                        except (ValueError, IndexError):
                            val = self.sub(val)  # a string with an embedded path
                out += enc_varint(key) + enc_varint(len(val)) + val
                i = k + ln
            else:
                raise ValueError(f"wire type {wt}")
        if i != n:
            raise ValueError("trailing bytes")
        return bytes(out)


def fs_state(path, rw):
    raw = subprocess.run(["zstd", "-dc", path], check=True, capture_output=True).stdout
    new = rw.message(raw)
    enc = subprocess.run(["zstd", "-q", "-c", "-3"], input=new, check=True, capture_output=True).stdout
    with open(path, "wb") as f:
        f.write(enc)


def deps_log(path, rw):
    data = open(path, "rb").read()
    head = b"# ninjadeps\n"
    assert data.startswith(head), "not a ninja deps log"
    (version,) = struct.unpack_from("<i", data, len(head))
    assert version == 4, f"deps log version {version}"
    out = bytearray(data[:len(head) + 4])
    i = len(head) + 4
    while i < len(data):
        (size,) = struct.unpack_from("<I", data, i)
        body = data[i + 4:i + 4 + (size & 0x7FFFFFFF)]
        if size & 0x80000000:  # deps record: ids + mtime, no paths
            out += data[i:i + 4] + body
        else:  # path record: path, NUL padding to 4, then uint32 checksum
            p, checksum = body[:-4].rstrip(b"\0"), body[-4:]
            p = rw.sub(p)
            pad = (4 - len(p) % 4) % 4
            rec = p + b"\0" * pad + checksum
            out += struct.pack("<I", len(rec)) + rec
        i += 4 + (size & 0x7FFFFFFF)
    with open(path, "wb") as f:
        f.write(out)


def main():
    out, rest = sys.argv[1], sys.argv[2:]
    if not rest or len(rest) % 2:
        sys.exit(__doc__)
    pairs = [(rest[k].encode(), rest[k + 1].encode()) for k in range(0, len(rest), 2)]
    for name, fn in ((".siso_fs_state", fs_state), (".siso_deps", deps_log)):
        p = os.path.join(out, name)
        if not os.path.exists(p):
            continue
        shutil.copy2(p, p + ".bak")
        rw = Rewriter(pairs)
        fn(p, rw)
        print(f"{name}: rewrote {rw.count} paths")


if __name__ == "__main__":
    main()
