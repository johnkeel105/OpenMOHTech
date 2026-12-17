#!/usr/bin/env python3
"""Medal of Honor: Pacific Assault .rez (MOPA) archive reader.

Format (reverse-engineered 2026-12-11 from pak0-6,8,9,10; see REZ.md):
  Header (32 bytes):
    0  char[4]  'MOPA'
    4  u32      version (1)
    8  u32      directory size in bytes, counted from offset 24
                (so file data begins at 24 + this value)
    12 char[12] 'LZSSRLE NONE'  (compression method names, 4 chars each)
    24 u32      1 (unknown; possibly directory version)
    28 u32      entry count
  Entry table at offset 32, count * 16 bytes:
    +0  u32     absolute offset of (compressed) data in this file
    +4  u32     uncompressed size
    +8  u32     name offset (relative to offset 24) in low 29 bits,
                compression type in top 3 bits: 0=NONE, 1=LZSS, 2=RLE
    +12 u32     compressed size
  Name strings: NUL-terminated, immediately after the entry table,
  in entry order; then file data, contiguous, in entry order
  (offsets are absolute, so data order need not match entry order).

Compression:
  NONE: stored.
  RLE:  PackBits-like. Control byte h: h<128 -> copy h+1 literals;
        h>=128 -> repeat next byte 257-h times (h=128 repeats 129;
        there is no no-op code).
  LZSS: Okumura-style. Flag bytes, LSB first: bit=1 literal byte,
        bit=0 match, 2 bytes little-endian: low 12 bits = position
        field, high 4 bits = length-3 (length 3..18).
        Copy distance = 4096 - position_field (position 0 => 4096).
        Overlapping copies allowed. No explicit end marker; the
        stream ends when uncompressed size is reached, which
        consumes exactly the compressed size.

Usage:
  rez.py list    <pak.rez> [pattern]
  rez.py extract <pak.rez> <outdir> [pattern]
  rez.py verify  <pak.rez>          # decompress all, check sizes/consumption
  rez.py census  <pak.rez> [...]    # counts/sizes/extensions, no extraction
"""
import os
import struct
import sys
from collections import Counter

METHODS = {0: "NONE", 1: "LZSS", 2: "RLE"}


class Entry:
    __slots__ = ("name", "offset", "usize", "csize", "method")

    def __init__(self, name, offset, usize, csize, method):
        self.name = name
        self.offset = offset
        self.usize = usize
        self.csize = csize
        self.method = method

    def __repr__(self):
        return f"<{self.name} {METHODS.get(self.method, self.method)} {self.csize}->{self.usize} @{self.offset}>"


class Rez:
    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        hdr = self.f.read(32)
        if len(hdr) < 32 or hdr[:4] != b"MOPA":
            raise ValueError(f"{path}: not a MOPA .rez archive")
        self.version, self.dir_size = struct.unpack_from("<II", hdr, 4)
        self.method_names = hdr[12:24]
        self.unk24, self.count = struct.unpack_from("<II", hdr, 24)
        self.data_start = 24 + self.dir_size
        self.f.seek(32)
        raw = self.f.read(self.count * 16)
        names = self.f.read(self.data_start - (32 + self.count * 16))
        names_base = 32 + self.count * 16 - 24  # name offsets are rel. to 24
        self.entries = []
        for i in range(self.count):
            off, usize, nf, csize = struct.unpack_from("<IIII", raw, i * 16)
            noff = (nf & 0x1FFFFFFF) - names_base
            end = names.index(b"\0", noff)
            name = names[noff:end].decode("latin-1")
            self.entries.append(Entry(name, off, usize, csize, nf >> 29))

    def read_raw(self, e):
        self.f.seek(e.offset)
        return self.f.read(e.csize)

    def extract(self, e):
        data = self.read_raw(e)
        if e.method == 0:
            out = data
        elif e.method == 1:
            out = lzss_decompress(data, e.usize)
        elif e.method == 2:
            out = rle_decompress(data, e.usize)
        else:
            raise ValueError(f"unknown compression method {e.method} for {e.name}")
        if len(out) != e.usize:
            raise ValueError(f"{e.name}: got {len(out)} bytes, expected {e.usize}")
        return out

    def close(self):
        self.f.close()


def lzss_decompress(data, usize):
    out = bytearray()
    i = 0
    n = len(data)
    while len(out) < usize:
        flags = data[i]
        i += 1
        for bit in range(8):
            if len(out) >= usize:
                break
            if (flags >> bit) & 1:
                out.append(data[i])
                i += 1
            else:
                v = data[i] | (data[i + 1] << 8)
                i += 2
                dist = 4096 - (v & 0xFFF)
                ln = (v >> 12) + 3
                start = len(out) - dist
                if dist >= ln:
                    out += out[start:start + ln]
                else:
                    pat = bytes(out[start:])
                    reps = (ln + dist - 1) // dist
                    out += (pat * reps)[:ln]
    if i != n:
        raise ValueError(f"LZSS stream consumed {i} of {n} compressed bytes")
    return bytes(out)


def rle_decompress(data, usize):
    out = bytearray()
    i = 0
    n = len(data)
    while len(out) < usize:
        h = data[i]
        i += 1
        if h < 128:
            out += data[i:i + h + 1]
            i += h + 1
        else:
            out += bytes((data[i],)) * (257 - h)
            i += 1
    if i != n:
        raise ValueError(f"RLE stream consumed {i} of {n} compressed bytes")
    return bytes(out)


def ext_of(name):
    base = name.rsplit("/", 1)[-1]
    return base.rsplit(".", 1)[-1].lower() if "." in base else "(none)"


def cmd_list(path, pattern=None):
    rez = Rez(path)
    for e in rez.entries:
        if pattern and pattern.lower() not in e.name.lower():
            continue
        print(f"{METHODS.get(e.method, e.method):4} {e.csize:>12} {e.usize:>12}  {e.name}")
    print(f"# {rez.count} entries, data starts {rez.data_start}", file=sys.stderr)


def cmd_extract(path, outdir, pattern=None):
    rez = Rez(path)
    n = 0
    for e in rez.entries:
        if pattern and pattern.lower() not in e.name.lower():
            continue
        dest = os.path.join(outdir, e.name)
        os.makedirs(os.path.dirname(dest) or outdir, exist_ok=True)
        with open(dest, "wb") as f:
            f.write(rez.extract(e))
        n += 1
    print(f"extracted {n} files to {outdir}")


def cmd_verify(path):
    rez = Rez(path)
    bad = 0
    for e in rez.entries:
        try:
            rez.extract(e)
        except Exception as ex:
            bad += 1
            print(f"BAD {e.name}: {ex}")
    print(f"{path}: {rez.count} entries, {bad} bad")
    return bad


def cmd_census(paths):
    for path in paths:
        rez = Rez(path)
        exts = Counter()
        ext_bytes = Counter()
        dirs = Counter()
        methods = Counter()
        for e in rez.entries:
            exts[ext_of(e.name)] += 1
            ext_bytes[ext_of(e.name)] += e.usize
            dirs[e.name.split("/", 1)[0] if "/" in e.name else "(root)"] += 1
            methods[METHODS.get(e.method, e.method)] += 1
        print(f"== {path}: {rez.count} files, "
              f"{sum(e.usize for e in rez.entries)} uncompressed, "
              f"{sum(e.csize for e in rez.entries)} compressed, methods {dict(methods)}")
        print("   dirs:", ", ".join(f"{k}={v}" for k, v in dirs.most_common(12)))
        print("   exts:", ", ".join(f".{k}={v}" for k, v in exts.most_common(20)))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    cmd = sys.argv[1]
    if cmd == "list":
        cmd_list(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    elif cmd == "extract":
        cmd_extract(sys.argv[2], sys.argv[3], sys.argv[4] if len(sys.argv) > 4 else None)
    elif cmd == "verify":
        sys.exit(1 if cmd_verify(sys.argv[2]) else 0)
    elif cmd == "census":
        cmd_census(sys.argv[2:])
    else:
        print(__doc__)
        sys.exit(1)
