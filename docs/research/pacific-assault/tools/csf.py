#!/usr/bin/env python3
"""Westwood CSF decoder for PA localization/mohpa.csf (pak10; older copy in pak6).

Format (verified against the 983,025-byte pak10 file, 6,518 labels):
  Header 24 bytes: ' FSC' (0x43534620), u32 version=3, u32 label count,
    u32 string count, u32 reserved=0, u32 language id (0 = English here).
  Then per label:
    ' LBL' (0x4C424C20), u32 string count (1 for all PA labels),
    u32 name length, name bytes (ASCII, no NUL; e.g. 'Shell:SinglePlayer').
    Per string:
      ' RTS' (0x53545220) plain, or 'WRTS' if an extra-speech field follows
        (none in PA), u32 char count, then char count UTF-16LE code units,
        each XOR 0xFFFF.
Usage: csf.py <mohpa.csf> [label-prefix ...]   # dump TSV label<TAB>string
       csf.py <mohpa.csf> --stats
"""
import struct, sys, collections

def load(path):
    d = open(path, "rb").read()
    magic, ver, nlabels, nstrings, res, lang = struct.unpack_from("<IIIIII", d, 0)
    assert magic == 0x43534620, hex(magic)  # ' FSC'
    off, out = 24, {}
    for _ in range(nlabels):
        tag, cnt, nlen = struct.unpack_from("<III", d, off); off += 12
        assert tag == 0x4C424C20, (hex(tag), off)  # ' LBL'
        name = d[off:off+nlen].decode("latin-1"); off += nlen
        strs = []
        for _ in range(cnt):
            tag, clen = struct.unpack_from("<II", d, off); off += 8
            assert tag in (0x53545220, 0x53545257), (hex(tag), off)  # ' RTS'/'WRTS'
            raw = d[off:off+clen*2]; off += clen*2
            s = bytes(b ^ 0xFF for b in raw).decode("utf-16-le")
            if tag == 0x53545257:  # WRTS: extra speech string, u32 len + bytes
                elen, = struct.unpack_from("<I", d, off); off += 4 + elen
            strs.append(s)
        out[name] = strs
    assert off == len(d), (off, len(d))
    return dict(version=ver, labels=nlabels, strings=nstrings, lang=lang), out

if __name__ == "__main__":
    hdr, table = load(sys.argv[1])
    print(f"# {hdr} parsed={len(table)}", file=sys.stderr)
    if len(sys.argv) > 2 and sys.argv[2] == "--stats":
        pref = collections.Counter(k.split(":")[0] for k in table)
        print("prefixes:", pref.most_common(30))
        print("multi-string labels:", sum(1 for v in table.values() if len(v) != 1))
        print("empty strings:", sum(1 for v in table.values() if not v[0]))
        print("max len:", max(len(v[0]) for v in table.values()))
    else:
        prefs = [p.lower() for p in sys.argv[2:]]
        for k in sorted(table, key=str.lower):
            if not prefs or any(k.lower().startswith(p) for p in prefs):
                print(f"{k}\t{table[k][0]!r}")
