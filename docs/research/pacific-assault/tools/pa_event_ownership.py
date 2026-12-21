#!/usr/bin/env python3
"""Clean-room Morpheus event ownership / handler mapping for mohpa.exe.

Reference-only analysis tool (not shipped).  Metadata only: it decodes
immediate operands of static-initializer stubs and reads pointer-table
entries in .data.  No EA code, pseudocode, or decompiled logic is
produced; the outputs are interface metadata (class names, event names,
handler addresses) that a clean-room reimplementation must match.

Structures recovered (all verified by shape counts in the summary JSON):

1. Event definition stubs (static initializers):
       push type; push description; push argspec; push typespec;
       push flags; push name; mov ecx,event_object; call Event-ctor;
       push destructor_thunk; call atexit; pop ecx; ret
   This matches OpenMoHAA corepp/listener.h
   Event(command, flags, formatspec, argument_names, documentation,
   type).  NOTE: the earlier catalog (pa_event_class_catalog.py) named
   the first-pushed value "flags" and the fifth "flag2"; by argument
   position they are type (EV_NORMAL/RETURN/GETTER/SETTER = 0/1/2/3)
   and flags (EV_DEFAULT=-1, EV_CONSOLE=1, EV_CHEAT=2, EV_CODEONLY=4,
   EV_CACHE=8) respectively.  Scanning every call site of the Event
   ctor finds definitions the classifier-kind catalog missed.

2. Class registration stubs (static initializers):
       push classID|0; push classname; push responses_table;
       mov ecx,classinfo_object; call ClassDef-ctor; ...
   (PA's ctor takes only these three arguments -- no superclass,
   newInstance, or class size, unlike OpenMoHAA's CLASS_DECLARATION.)

3. Response tables (the PA analogue of OpenMoHAA Responses[]):
   12-byte entries {Event *event; handler; EventDef *def} terminated
   by {NULL,NULL,NULL}; def is always NULL in the file image (filled
   at runtime).  A table in BSS (zero in the file, referenced only by
   its registration stub) is an empty table: the class registers no
   responses of its own.  A NULL handler is an explicit no-response
   entry (blocks inheritance), as in OpenMoHAA source.

Validation: (class,event) pairs and (name,type,flags) triples are
cross-checked against the OpenMoHAA/OpenMOHTech code/ vocabulary
(CLASS_DECLARATION blocks + Event definitions), excluding PA-added
stubs (EV_PA_* symbols / "PA stub" documentation) so the check is not
circular.  Source presence is vocabulary agreement, not behaviour
equivalence.

Usage:
  pa_event_ownership.py --exe mohpa.exe \
      --catalog ledgers/pa-event-definitions.csv \
      --class-names ledgers/pa-class-names.csv \
      --classified functions_classified.csv \
      --source-root OpenMOHTech/code \
      --out-dir ledgers/
No third-party dependencies.
"""
import argparse, csv, json, os, re, statistics, struct
from collections import Counter, defaultdict

# ---------------------------------------------------------------- PE --
class PE:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        pe = struct.unpack_from("<I", d, 0x3c)[0]
        assert d[pe:pe + 4] == b"PE\0\0"
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        optsz = struct.unpack_from("<H", d, pe + 20)[0]
        opt = pe + 24
        self.base = struct.unpack_from("<I", d, opt + 28)[0]
        self.secs = []
        for i in range(nsec):
            o = opt + optsz + 40 * i
            name = d[o:o + 8].split(b"\0")[0].decode("latin1")
            vsz, va, rsz, rptr = struct.unpack_from("<IIII", d, o + 8)
            self.secs.append(dict(name=name, lo=self.base + va,
                                  vsz=vsz, rsz=rsz, rp=rptr))
        t = next(s for s in self.secs if s["name"] == ".text")
        self.text = t
        self.traw = d[t["rp"]:t["rp"] + t["rsz"]]

    def va2off(self, va):
        for s in self.secs:
            if s["lo"] <= va < s["lo"] + s["rsz"]:
                return s["rp"] + (va - s["lo"])
        return None

    def where(self, va):
        """'section-raw' if file-backed, 'section-bss' if zero-filled."""
        for s in self.secs:
            if s["lo"] <= va < s["lo"] + s["rsz"]:
                return s["name"] + "-raw"
            if s["lo"] <= va < s["lo"] + s["vsz"]:
                return s["name"] + "-bss"
        return None

    def dword(self, va):
        off = self.va2off(va)
        if off is None:
            return None
        return struct.unpack_from("<I", self.d, off)[0]

    def cstr(self, va):
        off = self.va2off(va) if va else None
        if off is None:
            return None
        end = self.d.find(b"\0", off)
        if not (0 < end - off <= 4096):
            return None
        raw = self.d[off:end]
        if all(9 <= c < 127 for c in raw):
            return raw.decode("latin1")
        return None

    def call_sites(self, target):
        """VAs of `call target` instructions (e8 rel32) in .text."""
        out, traw, lo = [], self.traw, self.text["lo"]
        for i in range(len(traw) - 5):
            if traw[i] == 0xE8 and \
               lo + i + 5 + struct.unpack_from("<i", traw, i + 1)[0] == target:
                out.append(lo + i)
        return out

    def text_occurrences(self, value):
        pat, occ, i = struct.pack("<I", value), 0, 0
        while True:
            i = self.traw.find(pat, i)
            if i < 0:
                return occ
            occ += 1
            i += 1

def hx(v):
    return "0x%08x" % v

# ------------------------------------------------------- stub decode --
PUSH = rb"(?:\x6a.|\x68....)"

def parse_pushes(pe, start, count):
    """Parse `count` push imm8/imm32 at VA start; (values, end_va)."""
    off = pe.va2off(start)
    vals = []
    for _ in range(count):
        op = pe.d[off]
        if op == 0x6A:
            v = pe.d[off + 1]
            vals.append(v - 256 if v > 127 else v)
            off += 2
        elif op == 0x68:
            vals.append(struct.unpack_from("<I", pe.d, off + 1)[0])
            off += 5
        else:
            return None, None
    return vals, pe.text["lo"] + (off - pe.text["rp"])

def event_definitions(pe, ctor):
    """Every Event-ctor call site with the 6-push + mov ecx shape."""
    pat = re.compile(PUSH + rb"{6}\xb9(....)\xe8(....)", re.S)
    defs = {}
    for m in pat.finditer(pe.traw):
        callva = pe.text["lo"] + m.end() - 5
        if callva + 5 + struct.unpack("<i", m.group(2))[0] != ctor:
            continue
        stub = pe.text["lo"] + m.start()
        args, _ = parse_pushes(pe, stub, 6)
        if args is None:
            continue
        typ, desc, argspec, typespec, flags, name = args
        obj = struct.unpack("<I", m.group(1))[0]
        defs[obj] = dict(stub=stub, type=typ, flags=flags,
                         name=pe.cstr(name), typespec=pe.cstr(typespec),
                         argspec=pe.cstr(argspec),
                         description=pe.cstr(desc), event_object=obj)
    return defs

def class_registrations(pe, getter_names):
    """Find the class-registration ctor by shape, then decode its stubs.

    Shape: push classID|0; push classname; push table; mov ecx,obj;
    call ctor.  Candidate ctors are ranked by how many stubs name a
    known class-name getter; the winner must be unambiguous.
    """
    pat = re.compile(PUSH + rb"{3}\xb9(....)\xe8(....)", re.S)
    cand = defaultdict(list)
    for m in pat.finditer(pe.traw):
        stub = pe.text["lo"] + m.start()
        args, end = parse_pushes(pe, stub, 3)
        if args is None:
            continue
        classid, classname, table = args
        name = pe.cstr(classname)
        if not name or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
            continue
        if pe.where(table) not in (".data-raw", ".data-bss"):
            continue
        obj = struct.unpack("<I", m.group(1))[0]
        if pe.where(obj) != ".data-bss":
            continue
        callva = pe.text["lo"] + m.end() - 5
        ctor = callva + 5 + struct.unpack("<i", m.group(2))[0]
        cand[ctor].append(dict(stub=stub, name=name,
                               classid=pe.cstr(classid) if classid else None,
                               table=table, classinfo=obj))
    ranked = sorted(cand.items(),
                    key=lambda kv: sum(1 for r in kv[1]
                                       if r["name"] in getter_names),
                    reverse=True)
    ctor, regs = ranked[0]
    score = sum(1 for r in regs if r["name"] in getter_names)
    runner = sum(1 for r in ranked[1][1] if r[1]["name"] in getter_names) \
        if len(ranked) > 1 else 0
    return ctor, regs, score, runner

# ------------------------------------------------------ source vocab --
FLAGMAP = {"EV_DEFAULT": -1, "EV_CONSOLE": 1, "EV_CHEAT": 2,
           "EV_CODEONLY": 4, "EV_CACHE": 8, "EV_TIKIONLY": 16,
           "EV_SCRIPTONLY": 32, "EV_SERVERCMD": 64, "EV_ZERO": 0}
TYPEMAP = {"EV_NORMAL": 0, "EV_RETURN": 1, "EV_GETTER": 2, "EV_SETTER": 3}

def source_vocab(root):
    """Event definitions + CLASS_DECLARATION pairs from code/ (vocab)."""
    evdef, pairs, classes = {}, set(), set()
    if not root or not os.path.isdir(root):
        return evdef, pairs, classes
    for dp, dn, fn in os.walk(root):
        dn[:] = [x for x in dn if not x.startswith(".")]
        for f in fn:
            if not f.endswith((".cpp", ".h", ".c")):
                continue
            txt = open(os.path.join(dp, f), errors="ignore").read()
            for m in re.finditer(r"\bEvent\s+(EV_\w+)\s*\((.*?)\)\s*;",
                                 txt, re.S):
                body = m.group(2)
                strs = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
                if not strs:
                    continue
                flags, typ = None, 0
                for t in re.findall(r"EV_\w+", body):
                    if t in FLAGMAP:
                        flags = FLAGMAP[t] if flags in (None, -1) \
                            else flags | FLAGMAP[t]
                    if t in TYPEMAP:
                        typ = TYPEMAP[t]
                pa_stub = "PA stub" in body or \
                    m.group(1).startswith("EV_PA_")
                evdef.setdefault(m.group(1), []).append(
                    (strs[0], flags, typ, pa_stub))
            for m in re.finditer(
                    r"CLASS_DECLARATION\s*\(\s*(\w+)\s*,\s*(\w+)\s*,"
                    r"[^)]*\)\s*\{(.*?)\n\};", txt, re.S):
                cls, body = m.group(2), m.group(3)
                classes.add(cls)
                for em in re.finditer(r"\{\s*&(EV_\w+)\s*,\s*([^}]+)\}",
                                      body):
                    pairs.add((cls, em.group(1),
                               em.group(2).strip()))
    return evdef, pairs, classes

# ---------------------------------------------------------------- main --
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--catalog", help="pa-event-definitions.csv")
    ap.add_argument("--class-names", help="pa-class-names.csv")
    ap.add_argument("--classified", help="functions_classified.csv")
    ap.add_argument("--source-root", help="OpenMoHAA/OpenMOHTech code/")
    ap.add_argument("--out-dir", required=True)
    a = ap.parse_args()
    pe = PE(a.exe)
    os.makedirs(a.out_dir, exist_ok=True)

    catalog = {}
    if a.catalog:
        for r in csv.DictReader(open(a.catalog)):
            catalog[int(r["event_object"], 16)] = r
    getter_names = set()
    if a.class_names:
        getter_names = {r["class_name"]
                        for r in csv.DictReader(open(a.class_names))}
    classified = {}
    if a.classified:
        for r in csv.DictReader(open(a.classified)):
            classified[int(r["address"], 16)] = r

    # Event ctor: common call target of catalog stubs (decode one).
    ctor = None
    if catalog:
        stub = int(next(iter(catalog.values()))["address"], 16)
        args, end = parse_pushes(pe, stub, 6)
        # end -> mov ecx,obj (5 bytes) -> call
        off = pe.va2off(end + 5)
        assert pe.d[off] == 0xE8
        ctor = end + 10 + struct.unpack_from("<i", pe.d, off + 1)[0]
    defs = event_definitions(pe, ctor) if ctor else {}

    class_ctor, regs, ctor_score, ctor_runner = \
        class_registrations(pe, getter_names)

    # Walk response tables.
    entries = []          # (reg, index, event_obj, handler)
    for r in regs:
        r["entries"] = []
        r["table_bss"] = pe.where(r["table"]) == ".data-bss"
        r["table_text_xrefs"] = pe.text_occurrences(r["table"])
        if r["table_bss"]:
            continue
        n = 0
        while True:
            e = pe.dword(r["table"] + 12 * n)
            h = pe.dword(r["table"] + 12 * n + 4)
            df = pe.dword(r["table"] + 12 * n + 8)
            if e == 0 and h == 0:
                r["terminator_def"] = df
                break
            r["entries"].append((e, h, df))
            entries.append((r, n, e, h, df))
            n += 1
            assert n < 2000, r["name"]

    # ---------------------------------------------------- validation --
    evdef, src_pairs_sym, src_classes = source_vocab(a.source_root)
    src_named, unresolved, pa_stub_pairs = set(), 0, 0
    for cls, sym, handler in src_pairs_sym:
        if sym not in evdef:
            unresolved += 1
            continue
        name, flags, typ, pa_stub = evdef[sym][0]
        if pa_stub:
            pa_stub_pairs += 1
            continue
        src_named.add((cls, name.lower()))
    pa_pairs = {(r["name"], defs[e]["name"].lower())
                for r, _, e, h, _ in entries if e in defs and defs[e]["name"]}
    pa_classes = {r["name"] for r in regs}
    pa_names = {v["name"].lower() for v in defs.values() if v["name"]}
    src_names = {lst[0][0].lower() for lst in evdef.values()
                 if not lst[0][3]}
    both = [p for p in src_named if p[0] in pa_classes and p[1] in pa_names]
    both_hit = [p for p in both if p in pa_pairs]
    rev = [p for p in pa_pairs if p[0] in src_classes and p[1] in src_names]
    rev_hit = [p for p in rev if p in src_named]
    pa_triples = {(v["name"].lower(), v["type"], v["flags"])
                  for v in defs.values() if v["name"]}
    src_triples = {(name.lower(), typ, flags)
                   for lst in evdef.values()
                   for name, flags, typ, pa_stub in lst
                   if not pa_stub and flags is not None}
    pa_by_name, src_by_name = defaultdict(set), defaultdict(set)
    for n, t, f in pa_triples:
        pa_by_name[n].add((t, f))
    for n, t, f in src_triples:
        src_by_name[n].add((t, f))
    common_names = set(pa_by_name) & set(src_by_name)

    # ------------------------------------------------------- locality --
    stubs = sorted(v["stub"] for v in defs.values())
    gaps = [b - a_ for a_, b in zip(stubs, stubs[1:])]
    dists = sorted(abs(defs[e]["stub"] - r["stub"])
                   for r, _, e, h, _ in entries if e in defs)
    entry_classes = defaultdict(set)
    for r, _, e, h, _ in entries:
        entry_classes[e].add(r["name"])
    blocks = defaultdict(Counter)
    for obj, v in defs.items():
        if len(entry_classes.get(obj, ())) == 1:
            blocks[v["stub"] >> 14][next(iter(entry_classes[obj]))] += 1
    purity = [c.most_common(1)[0][1] / sum(c.values())
              for c in blocks.values()]

    have_entry = {e for _, _, e, _, _ in entries}
    unresponded = [v for o, v in defs.items() if o not in have_entry]
    handlers = [h for _, _, _, h, _ in entries if h]

    summary = {
        "event_ctor": hx(ctor) if ctor else None,
        "class_ctor": hx(class_ctor),
        "class_ctor_getter_name_score": ctor_score,
        "class_ctor_runner_up_score": ctor_runner,
        "definitions": {
            "total_ctor_call_sites": len(defs),
            "in_prior_catalog": sum(1 for o in defs if o in catalog),
            "recovered_beyond_catalog":
                sum(1 for o in defs if o not in catalog),
            "unique_names_case_insensitive": len(pa_names),
            "with_response_entry":
                sum(1 for o in defs if o in have_entry),
            "without_response_entry": len(unresponded),
            "type_distribution":
                dict(sorted(Counter(v["type"] for v in defs.values())
                            .items())),
            "flags_distribution":
                dict(sorted(Counter(v["flags"] for v in defs.values())
                            .items())),
            "typespec_presence_by_type": {
                str(t): [sum(1 for v in defs.values()
                             if v["type"] == t and v["typespec"]),
                         sum(1 for v in defs.values() if v["type"] == t)]
                for t in sorted({v["type"] for v in defs.values()})},
        },
        "classes": {
            "registered": len(regs),
            "unique_names": len(pa_classes),
            "with_classid": sum(1 for r in regs if r["classid"]),
            "nonempty_table": sum(1 for r in regs if r["entries"]),
            "empty_bss_table": sum(1 for r in regs if r["table_bss"]),
            "in_class_name_getters": len(pa_classes & getter_names),
            "getter_names_total": len(getter_names),
            "getter_names_not_registered":
                len(getter_names - pa_classes),
            "registered_not_in_getters":
                sorted(pa_classes - getter_names),
            "largest_tables": sorted(
                ((len(r["entries"]), r["name"]) for r in regs),
                reverse=True)[:15],
        },
        "entries": {
            "total": len(entries),
            "null_handler": sum(1 for *_, h, _ in
                                [(r, n, e, h, df) for r, n, e, h, df
                                 in entries] if not h),
            "def_field_nonzero": sum(1 for *_, df in entries if df),
            "handler_in_text":
                sum(1 for h in handlers if pe.where(h) == ".text-raw"),
            "handler_unique": len(set(handlers)),
            "handler_exact_classified_start":
                sum(1 for h in handlers if h in classified),
            "event_object_not_a_definition":
                sum(1 for _, _, e, _, _ in entries if e not in defs),
            "distinct_class_event_pairs": len(pa_pairs),
            "entries_per_definition": dict(sorted(Counter(
                Counter(e for _, _, e, _, _ in entries).values())
                .items())),
        },
        "table_xrefs": {
            "tables_with_single_text_xref":
                sum(1 for r in regs if r["table_text_xrefs"] == 1),
            "tables_with_other_xref_count":
                [(r["name"], r["table_text_xrefs"]) for r in regs
                 if r["table_text_xrefs"] != 1],
        },
        "source_validation": {
            "source_event_symbols": len(evdef),
            "source_classes_with_declaration": len(src_classes),
            "source_pairs_unresolved_symbol": unresolved,
            "source_pairs_excluded_pa_stub": pa_stub_pairs,
            "src_pairs_class_and_event_in_pa": len(both),
            "src_pairs_present_in_pa_table": len(both_hit),
            "pa_pairs_class_and_event_in_source": len(rev),
            "pa_pairs_present_in_source_declaration": len(rev_hit),
            "names_in_both": len(common_names),
            "type_flags_set_exact": sum(
                1 for n in common_names
                if pa_by_name[n] == src_by_name[n]),
            "type_flags_source_subset_of_pa": sum(
                1 for n in common_names
                if src_by_name[n] <= pa_by_name[n]),
        },
        "locality": {
            "definition_stub_range": [hx(stubs[0]), hx(stubs[-1])],
            "definition_stub_gap_median": statistics.median(gaps),
            "definition_stub_gaps_over_0x100":
                sum(1 for g in gaps if g > 0x100),
            "entry_defstub_to_classreg_distance_median":
                dists[len(dists) // 2],
            "entry_defstub_to_classreg_distance_p90":
                dists[int(len(dists) * 0.9)],
            "entry_defstub_within_0x10000_of_classreg":
                sum(1 for x in dists if x < 0x10000),
            "entry_defstub_distances_total": len(dists),
            "stub_0x4000_blocks": len(blocks),
            "stub_block_dominant_class_purity_mean":
                round(statistics.mean(purity), 3) if purity else None,
        },
    }

    # --------------------------------------------------------- ledgers --
    with open(os.path.join(a.out_dir, "pa-event-ownership.csv"),
              "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["class_name", "class_id", "table_address",
                    "entry_index", "event_name", "event_type",
                    "event_flags", "typespec", "argspec",
                    "event_object", "definition_stub",
                    "in_prior_catalog", "handler_address",
                    "handler_null", "handler_classified_start",
                    "handler_area", "handler_kind", "evidence_tier"])
        for r, n, e, h, df in sorted(entries,
                                     key=lambda x: (x[0]["name"], x[1])):
            v = defs.get(e, {})
            hc = classified.get(h, {})
            w.writerow([r["name"], r["classid"] or "", hx(r["table"]), n,
                        v.get("name") or "", v.get("type", ""),
                        v.get("flags", ""), v.get("typespec") or "",
                        v.get("argspec") or "", hx(e),
                        hx(v["stub"]) if v else "",
                        1 if e in catalog else 0,
                        hx(h) if h else "", 0 if h else 1,
                        1 if h in classified else 0,
                        hc.get("area", ""), hc.get("kind", ""),
                        "A-table-entry" if h else "A-table-entry-null"])
    with open(os.path.join(a.out_dir, "pa-event-classes.csv"),
              "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["class_name", "class_id", "registration_stub",
                    "classinfo_object", "table_address", "table_in_bss",
                    "entries", "distinct_event_names", "null_handlers",
                    "in_class_name_getters", "in_source_declaration"])
        for r in sorted(regs, key=lambda r: r["name"]):
            names = {defs[e]["name"].lower() for e, h, _ in r["entries"]
                     if e in defs and defs[e]["name"]}
            w.writerow([r["name"], r["classid"] or "", hx(r["stub"]),
                        hx(r["classinfo"]), hx(r["table"]),
                        1 if r["table_bss"] else 0, len(r["entries"]),
                        len(names),
                        sum(1 for _, h, _ in r["entries"] if not h),
                        1 if r["name"] in getter_names else 0,
                        1 if r["name"] in src_classes else 0])
    with open(os.path.join(a.out_dir, "pa-event-unresponded.csv"),
              "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["event_name", "event_type", "event_flags",
                    "typespec", "argspec", "event_object",
                    "definition_stub", "in_prior_catalog"])
        for v in sorted(unresponded, key=lambda v: (v["name"] or "").lower()):
            w.writerow([v["name"] or "", v["type"], v["flags"],
                        v["typespec"] or "", v["argspec"] or "",
                        hx(v["event_object"]), hx(v["stub"]),
                        1 if v["event_object"] in catalog else 0])
    with open(os.path.join(a.out_dir,
                           "pa-event-ownership-summary.json"), "w") as f:
        json.dump(summary, f, indent=1, sort_keys=True)
    print(json.dumps(summary, indent=1, sort_keys=True))

if __name__ == "__main__":
    main()
