#!/usr/bin/env python3
"""Binary device descriptions (b1/<hash>.xzd of ddb): encoder. Format: docs/ZIGBEE_LIBRARY.md "Binary format".

The same encoder as library/zb_blob.c zb_blob_encode(); host_test/run_blob.sh compares the bytes of both.
Usage: xzd.py <description.json>... --out <dir>     (writes <dir>/<content hash>.xzd)
"""
import argparse
import json
import os
import struct
import sys
import zlib

MAGIC = b"XZD1"
MAX_DEPTH = 12


def fnv(data):
    h = 2166136261
    for c in data:
        h = ((h ^ c) * 16777619) & 0xffffffff
    return h


def unique(pairs):
    d = dict(pairs)
    if len(d) != len(pairs):
        raise ValueError("duplicate key in %s" % [k for k, _ in pairs])
    return d


class Encoder:
    def __init__(self):
        self.ids, self.strs, self.nodes, self.values = {}, [], {}, bytearray()

    def sid(self, s):
        if s not in self.ids:
            if "\0" in s:
                raise ValueError("NUL in a string")
            self.ids[s] = len(self.strs)
            self.strs.append(s.encode("utf-8") + b"\0")
        return self.ids[s]

    @staticmethod
    def vint(n):
        o = bytearray()
        while n > 127:
            o.append(n & 127 | 128)
            n >>= 7
        o.append(n)
        return bytes(o)

    def raw(self, v, depth=0):
        if depth > MAX_DEPTH:
            raise ValueError("nesting over %d" % MAX_DEPTH)
        if v is None:
            return b"\0"
        if v is True:
            return b"\1"
        if v is False:
            return b"\2"
        if isinstance(v, (int, float)):
            x = float(v)
            if x.is_integer() and -2 ** 31 <= x < 2 ** 31 and struct.pack("<d", x) != struct.pack("<d", -0.0):
                i = int(x)
                return b"\3" + self.vint((i << 1) ^ (i >> 31))
            return b"\4" + struct.pack("<d", x)
        if isinstance(v, str):
            return b"\5" + self.vint(self.sid(v))
        o = (b"\6" if isinstance(v, list) else b"\7") + self.vint(len(v))
        for k in v:
            if not isinstance(v, list):
                o += self.vint(self.sid(k))
            o += self.ref(k if isinstance(v, list) else v[k], depth + 1)
        return o

    def put(self, b):
        if b not in self.nodes:
            self.nodes[b] = len(self.values)
            self.values += b
        return self.nodes[b]

    def ref(self, v, depth):
        b = self.raw(v, depth)
        return b if len(b) <= 3 else b"\x08" + struct.pack("<H", self.put(b))


def encode(text):
    """bytes of a d/<hash>.json -> bytes of the .xzd; ValueError / struct.error when it does not fit the format"""
    j = json.loads(text, object_pairs_hook=unique)
    e = Encoder()
    vendor, desc = e.sid(j.get("v", "")), e.sid(j.get("d", ""))
    lists, counts = b"", []
    for key, names in (("e", "x"), ("p", "n"), ("a", "n")):
        refs = [(i["ep"], n) for i in j.get(key, []) for n in i[names]]
        counts.append(len(refs))
        for ep, n in refs:
            if not 0 < len(n.encode("utf-8")) <= 30:
                raise ValueError("bad name %r" % n)
            lists += struct.pack("<BH", ep, e.sid(n))
    binds = [(i["ep"], c) for i in j.get("b", []) for c in (i["c"] if isinstance(i["c"], list) else [i["c"]])]
    lists += b"".join(struct.pack("<BH", *b) for b in binds)
    for i in j.get("r", []):
        lists += struct.pack("<BHHBHHi", i["ep"], i["c"], i["a"], i["t"], i.get("min", 0), i.get("max", 0xffff), int(i.get("ch", 0)))
    for i in j.get("q", []):
        lists += struct.pack("<BHH", i["ep"], i["c"], i["a"])
    opts = j.get("o", {})
    index = b""
    for k, v in opts.items():
        kid = e.sid(k)
        index += struct.pack("<HH", kid, e.put(e.raw(v)))
    offs, n = b"", 0
    for s in e.strs:
        offs += struct.pack("<H", n)
        n += len(s)
    strings = offs + b"".join(e.strs)
    body = index + strings + lists + bytes(e.values)
    counts += [len(binds), len(j.get("r", [])), len(j.get("q", [])), len(opts)]
    head = MAGIC + struct.pack("<I12H", fnv(text), len(e.strs), len(strings), vendor, desc, *counts, 1 if j.get("multi") else 0)
    return head + struct.pack("<I", zlib.crc32(head + body)) + body


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for f in a.files:
        with open(f, "rb") as h:
            text = h.read()
        with open(os.path.join(a.out, "%08x.xzd" % fnv(text)), "wb") as h:
            h.write(encode(text))
    return 0


if __name__ == "__main__":
    sys.exit(main())
