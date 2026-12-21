#!/usr/bin/env python3
"""Clean-room identity evidence for string-less 64 KB segments of mohpa.exe.

Reference-only analysis tool (not shipped).  Metadata only: candidate
function intervals and area tiers from pe_function_classify.py output,
direct-call graph, import IAT operands, referenced-string *counts* plus
interface identifiers (Morpheus class/event names), vtable pointer runs,
data-pointer tables, client-vs-server normalized-hash presence, and
byte/instruction shape statistics.  No EA code, pseudocode, or
decompiled logic is produced or copied; segment identities in the
companion report are labelled inference from this evidence.  No
individual unknown function is relabelled by this tool.

Segment selection is deterministic: the four priority segments from
UNKNOWN-MASS-QUEUE.md (0x770000, 0x490000, 0x6a0000, 0x930000) plus
every other game-region segment (0x400000-0x93ffff) with >=89.5% of
real functions unknown and >=43,000 unknown core bytes.

Neighbourhood area composition uses direct-tier anchors only.
Propagated/locality labels are deliberately excluded: measured on this
binary they assign e.g. ui_menu to global hubs (event registration,
allocator/string helpers with thousands of callers), which would
poison a segment profile.  Hub edges (>200 distinct callers) are
counted separately for the same reason.

Event-handler evidence: Morpheus response tables are arrays of
12-byte records {event_object*, handler, flags}; a data dword equal
to a catalogued event_object (ledgers/pa-event-definitions.csv)
immediately before a dword pointing at a function start identifies
that function as a handler for the named event.  The tool reports
counts and sample event names per segment, plus a global validation
(topic agreement where both the handler's direct area and the event
topic are known).  It does not write per-function labels.

Usage:
  pa_stringless_segments.py --exe mohpa.exe \
      --classified functions_classified.csv \
      --event-ledger ledgers/pa-event-definitions.csv \
      --out-dir ledgers/
Requires: pip install capstone
"""
import argparse, bisect, collections, csv, json, os, re, statistics, struct, sys

try:
    from capstone import Cs, CS_ARCH_X86, CS_MODE_32
except ImportError:
    sys.exit("capstone required: pip install capstone")

PRIORITY = [0x770000, 0x490000, 0x6A0000, 0x930000]
GAME_LO, GAME_HI = 0x400000, 0x940000
EXTRA_MIN_UNKNOWN_PCT = 89.5
EXTRA_MIN_UNKNOWN_BYTES = 43000
HUB_CALLERS = 200
HEX = re.compile(r"0x[0-9a-f]+")


def seg_of(va):
    return va & ~0xFFFF


# ------------------------------------------------------------------ PE --
class PE:
    """Minimal PE reader: sections, IAT, strings, data dwords."""

    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        assert d[pe:pe + 4] == b"PE\0\0"
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        optsz = struct.unpack_from("<H", d, pe + 20)[0]
        opt = pe + 24
        self.base = struct.unpack_from("<I", d, opt + 28)[0]
        self.size_image = struct.unpack_from("<I", d, opt + 56)[0]
        ndirs = struct.unpack_from("<I", d, opt + 92)[0]
        self.dirs = [struct.unpack_from("<II", d, opt + 96 + 8 * i)
                     for i in range(min(ndirs, 16))]
        self.secs = []
        for i in range(nsec):
            o = opt + optsz + 40 * i
            name = d[o:o + 8].split(b"\0")[0].decode("latin1")
            vsz, va, rsz, rptr = struct.unpack_from("<IIII", d, o + 8)
            self.secs.append(dict(name=name, vsize=vsz, va=va,
                                  rawsize=rsz, rawptr=rptr))
        t = next(s for s in self.secs if s["name"] == ".text")
        self.text_lo = self.base + t["va"]
        self.text_hi = self.text_lo + t["rawsize"]
        self.code = d[t["rawptr"]:t["rawptr"] + t["rawsize"]]

    def rva2off(self, rva):
        for s in self.secs:
            if s["va"] <= rva < s["va"] + max(s["vsize"], s["rawsize"]):
                return s["rawptr"] + (rva - s["va"])
        return None

    def iat_map(self):
        out = {}
        if len(self.dirs) > 1 and self.dirs[1][0]:
            o = self.rva2off(self.dirs[1][0])
            while True:
                oft, _, _, name_rva, ft = struct.unpack_from("<IIIII", self.d, o)
                if not (oft or name_rva or ft):
                    break
                do = self.rva2off(name_rva)
                dll = self.d[do:self.d.find(b"\0", do)].decode("latin1")
                t = self.rva2off(oft or ft)
                slot = self.base + ft
                while True:
                    v = struct.unpack_from("<I", self.d, t)[0]
                    t += 4
                    if not v:
                        break
                    if v & 0x80000000:
                        nm = "#%d" % (v & 0xFFFF)
                    else:
                        no = self.rva2off(v) + 2
                        nm = self.d[no:self.d.find(b"\0", no)].decode("latin1")
                    out[slot] = "%s!%s" % (dll, nm)
                    slot += 4
                o += 20
        return out

    def strings(self):
        out = {}
        for s in self.secs:
            if s["name"] not in (".rdata", ".data"):
                continue
            raw = self.d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            base_va = self.base + s["va"]
            for m in re.finditer(rb"[ -~]{4,}", raw):
                out[base_va + m.start()] = m.group().decode("latin1")
            for m in re.finditer(rb"(?:[ -~]\x00){4,}", raw):
                out.setdefault(base_va + m.start(),
                               m.group().decode("utf-16le"))
        return out

    def data_dwords(self):
        """Yield (va, value) for every dword in .rdata/.data."""
        for s in self.secs:
            if s["name"] not in (".rdata", ".data"):
                continue
            raw = self.d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            vals = struct.unpack("<%dI" % (len(raw) // 4),
                                 raw[:len(raw) // 4 * 4])
            base_va = self.base + s["va"]
            for i, v in enumerate(vals):
                yield base_va + 4 * i, v

    def vtable_runs(self):
        """Runs of >=3 consecutive .text pointers in .rdata/.data.

        Adjacent vtables merge into one run; runs are split later at
        starts referenced from code.  Chunks that still contain >1
        class-name getter are reported as merged, not trusted as a
        single class.
        """
        runs = []
        for s in self.secs:
            if s["name"] not in (".rdata", ".data"):
                continue
            raw = self.d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            vals = struct.unpack("<%dI" % (len(raw) // 4),
                                 raw[:len(raw) // 4 * 4])
            run, start = [], None
            for i, v in enumerate(vals + (0,)):
                if self.text_lo <= v < self.text_hi:
                    if not run:
                        start = self.base + s["va"] + 4 * i
                    run.append(v)
                else:
                    if len(run) >= 3:
                        runs.append((start, run))
                    run = []
        return runs


# --------------------------------------------------------------- scan --
def load_classified(path):
    funcs = {}
    with open(path, newline="") as fh:
        for r in csv.DictReader(fh):
            va = int(r["address"], 16)
            funcs[va] = dict(
                va=va, core=int(r["core_bytes"]), kind=r["kind"],
                area=r["area"], tier=r["tier"], topic=r["topic_area"],
                in_server=int(r["in_server_hash"]),
                hash_group=int(r["hash_group_size"]),
                vtable_slots=int(r["vtable_slots"]),
                calls=set(), callers=set(), imports=[], str_refs=[],
                data_refs=set(), indirect=0, insns=0, x87=0, sse=0,
                ret_imm=[], head="")
    return funcs


def scan(pe, funcs):
    """Disassemble candidate intervals; collect metadata xrefs only."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.skipdata = True
    strings = pe.strings()
    iat = pe.iat_map()
    starts = sorted(funcs)
    start_set = set(starts)
    for idx, va in enumerate(starts):
        f = funcs[va]
        end = starts[idx + 1] if idx + 1 < len(starts) else pe.text_hi
        body = pe.code[va - pe.text_lo:end - pe.text_lo].rstrip(b"\xcc")
        f["head"] = body[:16].hex()
        if not body:
            continue
        for ins in md.disasm(body, va):
            if ins.mnemonic == ".byte":
                continue
            f["insns"] += 1
            m, ops = ins.mnemonic, ins.op_str
            if m[0] == "f" and m != "fwait":
                f["x87"] += 1
            if "xmm" in ops:
                f["sse"] += 1
            if m == "ret" and ops.startswith("0x"):
                f["ret_imm"].append(int(ops, 16))
            if m in ("call", "jmp") and ops.startswith("0x"):
                tgt = int(ops, 16)
                if tgt in start_set and tgt != va:
                    f["calls"].add(tgt)
                continue
            if m == "call":
                f["indirect"] += 1
            if "0x" in ops:
                for h in HEX.findall(ops):
                    v = int(h, 16)
                    if v in strings:
                        f["str_refs"].append(v)
                    elif v in iat:
                        f["imports"].append(iat[v])
                    elif pe.base <= v < pe.base + pe.size_image:
                        f["data_refs"].add(v)
    for va, f in funcs.items():
        for tgt in f["calls"]:
            funcs[tgt]["callers"].add(va)
    # Import thunks: only ff25 (jmp [IAT]) thunks resolve to an import.
    # The e9 rel32 majority are incremental-link jumps to real code and
    # must not be followed (following them attributes CRT imports to
    # arbitrary callers).
    thunk_import = {}
    for va, f in funcs.items():
        if f["kind"] == "import_thunk" and f["head"].startswith("ff25") \
                and f["imports"]:
            thunk_import[va] = f["imports"][0]
    for f in funcs.values():
        for tgt in f["calls"]:
            if tgt in thunk_import:
                f["imports"].append(thunk_import[tgt])
    return strings, iat, thunk_import


def vtable_chunks(pe, funcs):
    """Split pointer runs at starts referenced from code."""
    refs = sorted({v for f in funcs.values() for v in f["data_refs"]})
    chunks = []
    for start, run in pe.vtable_runs():
        lo = bisect.bisect_left(refs, start)
        hi = bisect.bisect_left(refs, start + 4 * len(run))
        starts = sorted({0} | {(v - start) // 4 for v in refs[lo:hi]
                                if (v - start) % 4 == 0})
        for i, st in enumerate(starts):
            en = starts[i + 1] if i + 1 < len(starts) else len(run)
            chunks.append((start + 4 * st, run[st:en]))
    return chunks


def top(counter, n=8):
    return [[k, v] for k, v in sorted(counter.items(),
                                      key=lambda kv: (-kv[1], str(kv[0])))[:n]]


def neighbourhood(funcs, unk, sg, direction):
    if direction == "callers":
        edges = [c for f in unk for c in f["callers"] if seg_of(c) != sg]
    else:
        edges = [t for f in unk for t in f["calls"] if seg_of(t) != sg]
    direct_areas = collections.Counter(
        funcs[e]["area"] for e in edges if funcs[e]["tier"] == "direct")
    return dict(
        ext_edges=len(edges),
        direct_tier_edges=sum(direct_areas.values()),
        direct_areas=top(direct_areas),
        hub_edges=sum(1 for e in edges
                      if len(funcs[e]["callers"]) > HUB_CALLERS),
        ext_segments=top(collections.Counter(
            "0x%06x" % seg_of(e) for e in edges)),
        top_functions=[[("0x%06x" % va), n, funcs[va]["area"],
                        funcs[va]["tier"], funcs[va]["core"]]
                       for va, n in sorted(collections.Counter(edges).items(),
                                           key=lambda kv: (-kv[1], kv[0]))[:8]])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--classified", required=True,
                    help="functions_classified.csv from pe_function_classify.py")
    ap.add_argument("--event-ledger", required=True,
                    help="ledgers/pa-event-definitions.csv")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    pe = PE(args.exe)
    funcs = load_classified(args.classified)
    strings, iat, thunk_import = scan(pe, funcs)
    chunks = vtable_chunks(pe, funcs)

    getter = {va: strings[f["str_refs"][0]]
              for va, f in funcs.items()
              if f["kind"] == "class_name_getter" and f["str_refs"]}

    # Event-response tables: {event_object*, handler, flags} records.
    events = {}
    with open(args.event_ledger, newline="") as fh:
        for r in csv.DictReader(fh):
            events[int(r["event_object"], 16)] = r
    dwords = dict(pe.data_dwords())
    handlers = collections.defaultdict(list)  # handler va -> [event rows]
    data_ptr_count = collections.Counter()
    for slot_va, v in dwords.items():
        if v in funcs:
            data_ptr_count[v] += 1
            prev = dwords.get(slot_va - 4)
            if prev in events:
                handlers[v].append(events[prev])

    # Global validation of the handler identification: where the
    # handler already has a direct area and the event has a topic,
    # how often do they agree?  (Topic is itself a string-rule label,
    # so this is a consistency check, not ground truth.)
    agree = disagree = 0
    for va, rows in handlers.items():
        f = funcs[va]
        if f["tier"] != "direct":
            continue
        for r in rows:
            if r["topic_area"]:
                if r["topic_area"] == f["area"]:
                    agree += 1
                else:
                    disagree += 1

    # Segment selection (deterministic rule in module docstring).
    seg_stats = {}
    for f in funcs.values():
        if f["kind"] != "function":
            continue
        s = seg_stats.setdefault(seg_of(f["va"]),
                                 dict(real=0, unk=0, unk_bytes=0))
        s["real"] += 1
        if f["area"] == "unknown":
            s["unk"] += 1
            s["unk_bytes"] += f["core"]
    selected = list(PRIORITY)
    for sg in sorted(seg_stats):
        s = seg_stats[sg]
        if GAME_LO <= sg < GAME_HI and sg not in selected \
                and s["real"] and 100.0 * s["unk"] / s["real"] \
                >= EXTRA_MIN_UNKNOWN_PCT \
                and s["unk_bytes"] >= EXTRA_MIN_UNKNOWN_BYTES:
            selected.append(sg)
    selected.sort()

    rows, detail = [], {}
    for sg in selected:
        real = [f for f in funcs.values()
                if seg_of(f["va"]) == sg and f["kind"] == "function"]
        unk = [f for f in real if f["area"] == "unknown"]
        unk_bytes = sum(f["core"] for f in unk)
        insns = sum(f["insns"] for f in unk) or 1
        sizes = sorted(f["core"] for f in unk)

        # Vtable co-membership (chunks may still merge adjacent
        # vtables; named-class slot counts are upper bounds).
        vt_slots = vt_named_slots = 0
        vt_funcs, vt_classes = set(), collections.Counter()
        for _addr, chunk in chunks:
            in_seg = [v for v in chunk if seg_of(v) == sg
                      and v in funcs and funcs[v]["kind"] == "function"]
            if not in_seg:
                continue
            vt_slots += len(in_seg)
            vt_funcs.update(in_seg)
            names = {getter[v] for v in chunk if v in getter}
            if names:
                vt_named_slots += len(in_seg)
                for n in names:
                    vt_classes[n] += len(in_seg)

        seg_handlers = {va: rows_ for va, rows_ in handlers.items()
                        if seg_of(va) == sg}
        handler_events = sorted(
            (r["name"] for rows_ in seg_handlers.values() for r in rows_))
        imports = collections.Counter()
        for f in unk:
            for name in set(f["imports"]):
                imports[name] += 1
        bins = []
        for b in range(8):
            lo = sg + b * 0x2000
            bu = [f for f in unk if lo <= f["va"] < lo + 0x2000]
            bc = [f for f in real if lo <= f["va"] < lo + 0x2000
                  and f["tier"] == "direct"]
            bins.append(dict(
                bin="0x%06x" % lo, unknown=len(bu),
                unknown_bytes=sum(f["core"] for f in bu),
                unknown_in_server_bytes=sum(f["core"] for f in bu
                                            if f["in_server"]),
                unknown_with_strings=sum(1 for f in bu if f["str_refs"]),
                direct_areas=top(collections.Counter(
                    f["area"] for f in bc), 4)))

        d = dict(
            segment="0x%06x" % sg,
            priority=sg in PRIORITY,
            real_functions=len(real),
            unknown_functions=len(unk),
            unknown_core_bytes=unk_bytes,
            unknown_pct_real=round(100.0 * len(unk) / len(real), 2),
            classified_functions=len(real) - len(unk),
            direct_anchors=top(collections.Counter(
                f["area"] for f in real if f["tier"] == "direct")),
            mean_unknown_bytes=round(statistics.mean(sizes), 1),
            median_unknown_bytes=statistics.median(sizes),
            p90_unknown_bytes=sizes[int(0.9 * len(sizes))],
            max_unknown_bytes=sizes[-1],
            tiny_le16=sum(1 for s in sizes if s <= 16),
            unknown_in_server_functions=sum(1 for f in unk if f["in_server"]),
            unknown_in_server_bytes=sum(f["core"] for f in unk
                                        if f["in_server"]),
            unknown_client_only_bytes=sum(f["core"] for f in unk
                                          if not f["in_server"]),
            client_only_ge200_functions=sum(
                1 for f in unk if not f["in_server"] and f["core"] >= 200),
            client_only_ge200_bytes=sum(
                f["core"] for f in unk
                if not f["in_server"] and f["core"] >= 200),
            unknown_with_strings=sum(1 for f in unk if f["str_refs"]),
            distinct_strings=len({v for f in unk
                                  for v in set(f["str_refs"])}),
            unknown_with_imports=sum(1 for f in unk if f["imports"]),
            imports=top(imports, 10),
            x87_pct_insns=round(100.0 * sum(f["x87"] for f in unk) / insns, 2),
            sse_pct_insns=round(100.0 * sum(f["sse"] for f in unk) / insns, 3),
            indirect_calls_per_unknown=round(
                sum(f["indirect"] for f in unk) / len(unk), 3),
            ret_imm_top=top(collections.Counter(
                r for f in unk for r in f["ret_imm"]), 5),
            hash_duplicate_pct=round(
                100.0 * sum(1 for f in unk if f["hash_group"] > 1)
                / len(unk), 1),
            internal_call_edges=sum(1 for f in unk for t in f["calls"]
                                    if seg_of(t) == sg),
            unknown_no_callers=sum(1 for f in unk if not f["callers"]),
            unknown_with_data_ptr=sum(1 for f in unk if data_ptr_count[f["va"]]),
            unknown_with_data_ptr_bytes=sum(
                f["core"] for f in unk if data_ptr_count[f["va"]]),
            getters_in_segment=top(collections.Counter(
                getter[va] for va in getter if seg_of(va) == sg), 12),
            vtable_slots=vt_slots,
            vtable_distinct_functions=len(vt_funcs),
            vtable_named_slots=vt_named_slots,
            vtable_named_classes=top(vt_classes, 12),
            event_handler_functions=len(seg_handlers),
            event_handler_records=sum(len(r) for r in seg_handlers.values()),
            event_handler_unknown_functions=sum(
                1 for va in seg_handlers
                if funcs[va]["kind"] == "function"
                and funcs[va]["area"] == "unknown"),
            event_topics=top(collections.Counter(
                r["topic_area"] for rows_ in seg_handlers.values()
                for r in rows_ if r["topic_area"]), 6),
            sample_event_names=handler_events[:20],
            identifier_strings=top(collections.Counter(
                strings[v] for f in unk for v in set(f["str_refs"])
                if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_:.\\/-]{2,60}",
                                strings[v])), 20),
            callers=neighbourhood(funcs, unk, sg, "callers"),
            callees=neighbourhood(funcs, unk, sg, "callees"),
            bins_8k=bins,
        )
        detail[d["segment"]] = d
        rows.append(d)

    summary = dict(
        tool="pa_stringless_segments.py",
        candidates=len(funcs),
        real_functions=sum(1 for f in funcs.values()
                           if f["kind"] == "function"),
        unknown_real_functions=sum(
            1 for f in funcs.values()
            if f["kind"] == "function" and f["area"] == "unknown"),
        iat_slots=len(iat),
        ff25_import_thunks_resolved=len(thunk_import),
        class_name_getters=len(getter),
        vtable_chunks=len(chunks),
        vtable_chunks_named=sum(
            1 for _a, c in chunks if any(v in getter for v in c)),
        vtable_chunks_multi_name=sum(
            1 for _a, c in chunks
            if len({getter[v] for v in c if v in getter}) > 1),
        event_objects=len(events),
        event_handler_functions_total=len(handlers),
        event_handler_records_total=sum(len(r) for r in handlers.values()),
        event_handler_unknown_functions_total=sum(
            1 for va in handlers if funcs[va]["kind"] == "function"
            and funcs[va]["area"] == "unknown"),
        event_topic_agreement=dict(agree=agree, disagree=disagree),
        selection=dict(priority=["0x%06x" % s for s in PRIORITY],
                       extra_min_unknown_pct=EXTRA_MIN_UNKNOWN_PCT,
                       extra_min_unknown_bytes=EXTRA_MIN_UNKNOWN_BYTES,
                       selected=["0x%06x" % s for s in selected]),
        segments=detail,
    )

    os.makedirs(args.out_dir, exist_ok=True)
    csv_path = os.path.join(args.out_dir, "pa-stringless-segments.csv")
    fields = ["segment", "priority", "real_functions", "unknown_functions",
              "unknown_core_bytes", "unknown_pct_real",
              "classified_functions", "mean_unknown_bytes",
              "median_unknown_bytes", "unknown_in_server_bytes",
              "unknown_client_only_bytes", "unknown_with_strings",
              "distinct_strings", "x87_pct_insns",
              "indirect_calls_per_unknown", "hash_duplicate_pct",
              "internal_call_edges", "unknown_no_callers",
              "unknown_with_data_ptr", "vtable_slots",
              "vtable_distinct_functions", "vtable_named_slots",
              "event_handler_functions", "event_handler_records",
              "event_handler_unknown_functions",
              "caller_ext_edges", "caller_direct_areas",
              "caller_ext_segments", "callee_ext_edges",
              "callee_direct_areas", "callee_ext_segments",
              "direct_anchors", "getters_in_segment",
              "vtable_named_classes", "sample_event_names",
              "identifier_strings"]
    with open(csv_path, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=fields)
        w.writeheader()
        for d in rows:
            row = {k: d[k] for k in fields if k in d}
            row.update(
                caller_ext_edges=d["callers"]["ext_edges"],
                caller_direct_areas=";".join(
                    "%s:%d" % (a, n) for a, n in d["callers"]["direct_areas"]),
                caller_ext_segments=";".join(
                    "%s:%d" % (a, n) for a, n in d["callers"]["ext_segments"]),
                callee_ext_edges=d["callees"]["ext_edges"],
                callee_direct_areas=";".join(
                    "%s:%d" % (a, n) for a, n in d["callees"]["direct_areas"]),
                callee_ext_segments=";".join(
                    "%s:%d" % (a, n) for a, n in d["callees"]["ext_segments"]),
                direct_anchors=";".join(
                    "%s:%d" % (a, n) for a, n in d["direct_anchors"]),
                getters_in_segment=";".join(
                    "%s:%d" % (a, n) for a, n in d["getters_in_segment"]),
                vtable_named_classes=";".join(
                    "%s:%d" % (a, n) for a, n in d["vtable_named_classes"]),
                sample_event_names=";".join(d["sample_event_names"]),
                identifier_strings=";".join(
                    "%s:%d" % (a, n) for a, n in d["identifier_strings"]))
            w.writerow(row)
    json_path = os.path.join(args.out_dir, "pa-stringless-segments-summary.json")
    with open(json_path, "w") as fh:
        json.dump(summary, fh, indent=1, sort_keys=True)
        fh.write("\n")
    print("selected segments:", ", ".join("0x%06x" % s for s in selected))
    print("wrote", csv_path)
    print("wrote", json_path)


if __name__ == "__main__":
    main()
