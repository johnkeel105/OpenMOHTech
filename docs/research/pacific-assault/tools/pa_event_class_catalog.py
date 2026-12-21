#!/usr/bin/env python3
"""Clean-room Morpheus event / class-name catalog + unknown-mass queue.

Reference-only analysis tool (not shipped).  Metadata only: it reads the
classified-function CSV from pe_function_classify.py, then for the
event_definition and class_name_getter stubs it decodes the stub's own
immediate operands (push/mov/call shapes) to recover the strings the stub
references -- event name, argument spec, type spec, description, handler
thunk address -- and the class-name string.  No EA code, pseudocode, or
decompiled logic is produced or copied; strings are interface metadata
(the script system's public vocabulary), exactly what a clean-room
reimplementation must match.

Canonical event stub (3,444 of 3,447 candidates; the other 3 are
shape-alikes and are reported as non-canonical, not catalogued):
    push flags; push description; push argspec|0; push typespec|0;
    push flag2; push name; mov ecx,event_object; call Event-ctor;
    push callback_thunk; call register; pop ecx; ret
The 40-byte form pushes 0,0 for argspec/typespec (no arguments).
Class-name getters are `mov eax,class_name; ret` (6 bytes); 15-byte
candidates are census fragments of event stubs and are excluded.

Usage:
  pa_event_class_catalog.py --exe mohpa.exe \
      --classified functions_classified.csv \
      --source-root OpenMOHTech/code --scripts-root study/ \
      --out-dir ledgers/
No third-party dependencies.
"""
import argparse, csv, json, os, re, struct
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
            self.secs.append(dict(name=name, vsize=vsz, va=va,
                                  rawsize=rsz, rawptr=rptr))
        t = next(s for s in self.secs if s["name"] == ".text")
        self.text_lo = self.base + t["va"]
        self.text_hi = self.text_lo + t["rawsize"]
        self.code = d[t["rawptr"]:t["rawptr"] + t["rawsize"]]

    def cstr(self, va):
        """NUL-terminated ASCII string at VA, or None."""
        for s in self.secs:
            lo = self.base + s["va"]
            if lo <= va < lo + s["rawsize"]:
                off = s["rawptr"] + (va - lo)
                end = self.d.find(b"\0", off)
                if end < 0 or end - off > 4096:
                    return None
                raw = self.d[off:end]
                if all(9 <= c < 127 for c in raw):
                    return raw.decode("latin1")
                return None
        return None

def decode_stub(pe, va, core):
    """Sequential decode of the tiny stub shapes; None if unrecognised."""
    b = pe.code[va - pe.text_lo:va - pe.text_lo + core]
    i, ops = 0, []
    while i < len(b):
        op = b[i]
        if op == 0x6a and i + 2 <= len(b):
            v = b[i + 1]
            ops.append(("push8", v - 256 if v > 127 else v)); i += 2
        elif op == 0x68 and i + 5 <= len(b):
            ops.append(("push32", struct.unpack_from("<I", b, i + 1)[0]))
            i += 5
        elif op in (0xb8, 0xb9) and i + 5 <= len(b):
            ops.append(("moveax" if op == 0xb8 else "movecx",
                        struct.unpack_from("<I", b, i + 1)[0])); i += 5
        elif op == 0xe8 and i + 5 <= len(b):
            ops.append(("call", va + i + 5 +
                        struct.unpack_from("<i", b, i + 1)[0])); i += 5
        elif op in (0x50, 0x59, 0xc3):
            ops.append(({0x50: "pusheax", 0x59: "popecx",
                         0xc3: "ret"}[op], None)); i += 1
        elif op == 0x83 and i + 3 <= len(b):
            ops.append(("add", b[i + 2])); i += 3
        else:
            return None
    return ops if i == len(b) else None

EVENT_SHAPES = {
    ("push8", "push32", "push32", "push32", "push8", "push32",
     "movecx", "call", "push32", "call", "popecx", "ret"),
    ("push8", "push32", "push8", "push8", "push8", "push32",
     "movecx", "call", "push32", "call", "popecx", "ret"),
}

def vocab(root, exts, skip_dirs=()):
    """Lower-cased identifier tokens + file count under root."""
    toks, nfiles = set(), 0
    if not root or not os.path.isdir(root):
        return toks, 0
    for dirpath, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs if x not in skip_dirs
                   and not x.startswith(".")]
        for fn in files:
            if fn.rsplit(".", 1)[-1].lower() in exts:
                nfiles += 1
                try:
                    txt = open(os.path.join(dirpath, fn),
                               errors="ignore").read()
                except OSError:
                    continue
                toks.update(t.lower() for t in
                            re.findall(r"[A-Za-z_][A-Za-z0-9_]*", txt))
    return toks, nfiles

# Event-name family: leading verb / prefix only -- a naming-shape
# grouping, not an area claim.
FAMILIES = [
    ("get_*", r"^get_"), ("set_*", r"^set_"), ("is_*", r"^is_"),
    ("can_*", r"^can_"), ("on_*", r"^on_"), ("do_*", r"^do_"),
    ("dm_*", r"^dm_"), ("ui_*", r"^ui_"), ("ia_*", r"^ia_"),
    ("ai_*", r"^ai_"), ("sv_*", r"^sv_"), ("cg_*", r"^cg_"),
    ("cl_*", r"^cl_"), ("g_*", r"^g_"), ("r_*", r"^r_"),
    ("s_*", r"^s_"), ("net_*", r"^net_"), ("hud_*", r"^hud_"),
    ("trigger_*", r"^trigger_"), ("weapon_*", r"^weapon_"),
]
FAMILY_RX = [(n, re.compile(p)) for n, p in FAMILIES]

def family(name):
    low = name.lower()
    for n, rx in FAMILY_RX:
        if rx.search(low):
            return n
    return "(bare)"

def class_family(name):
    for prefix in ("UI", "DM_", "CG", "SV", "AI", "MP", "hk", "Granny",
                   "Tiki", "Script", "Path", "Cover", "Trigger",
                   "Vehicle", "Turret", "Weapon", "Ammo", "Actor",
                   "Squad", "World", "Terrain", "Camera", "Sound",
                   "Music", "Radio", "Menu", "Console", "Player",
                   "Entity", "Item", "Door", "Mover", "Light",
                   "Shader", "Texture", "Material", "Render"):
        if name.startswith(prefix):
            return prefix + "*"
    if "ComponentData" in name:
        return "*ComponentData"
    if "Entity" in name:
        return "*Entity"
    return "(other)"

# Region inference for unknown mass.  Ranges/bases are from the
# 2026-12-20 classification segment map (direct-anchor composition per
# 64 KB segment); labels are inference, stated as such, never area truth.
REGIONS = [
    (0x400000, 0x940000, "game_code_mixed",
     "dense direct anchors across ui/net/world/npc/script areas"),
    (0x940000, 0xa30000, "likely_havok_library",
     "near-zero anchors, physics_havok fringe only; string-less"),
    (0xa30000, 0xac0000, "likely_d3dx_shader_compiler",
     "largest mean function size, renderer/compression fringe"),
    (0xac0000, 0xb30000, "likely_fesl_gamespy_crt",
     "net_online anchors at 0xae0000-0xaf0000, then string-less tail"),
    (0xb30000, 0xb70000, "likely_template_eh_instantiations",
     "very high candidate density, tiny mean size, ~no anchors"),
    (0xb70000, 0xba0000, "event_registration_tail",
     "event_definition stubs dominate; few real unknowns"),
    (0xba0000, 0xbc0000, "adjustor_thunk_tail",
     "adjustor thunks dominate; few real unknowns"),
]

def region_of(va):
    for lo, hi, name, basis in REGIONS:
        if lo <= va < hi:
            return name, basis
    return "unranged", ""

def pct(n, d):
    return round(100.0 * n / d, 2) if d else 0.0

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--classified", required=True)
    ap.add_argument("--source-root")
    ap.add_argument("--scripts-root")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()
    os.makedirs(args.out_dir, exist_ok=True)
    pe = PE(args.exe)
    rows = list(csv.DictReader(open(args.classified)))
    src_toks, src_files = vocab(args.source_root,
                                ("c", "h", "cpp", "hpp", "cc"),
                                skip_dirs=("thirdparty", "curl"))
    scr_toks, scr_files = vocab(args.scripts_root, ("scr",))

    # ---------------------------------------------------- events ----
    events, noncanon = [], []
    for r in rows:
        if r["kind"] != "event_definition":
            continue
        va, core = int(r["address"], 16), int(r["core_bytes"])
        ops = decode_stub(pe, va, core)
        if not ops or tuple(o[0] for o in ops) not in EVENT_SHAPES:
            noncanon.append(r["address"])
            continue
        cb = ops[8][1]
        cb_body = pe.code[cb - pe.text_lo:cb - pe.text_lo + 10]
        cb_target = ""
        if len(cb_body) == 10 and cb_body[0] == 0xb9 and cb_body[5] == 0xe9:
            cb_target = "0x%08x" % (cb + 10 +
                                    struct.unpack_from("<i", cb_body, 6)[0])
        name = pe.cstr(ops[5][1])
        desc = pe.cstr(ops[1][1]) or ""
        argspec = pe.cstr(ops[2][1]) if ops[2][0] == "push32" else ""
        typespec = pe.cstr(ops[3][1]) if ops[3][0] == "push32" else ""
        events.append(dict(
            address=r["address"], name=name or "",
            argspec=argspec or "", typespec=typespec or "",
            description=" ".join(desc.split()),
            flags=ops[0][1], flag2=ops[4][1],
            event_object="0x%08x" % ops[6][1],
            ctor="0x%08x" % ops[7][1],
            callback_thunk="0x%08x" % cb, callback_target=cb_target,
            register="0x%08x" % ops[9][1],
            topic_area=r["topic_area"],
            family=family(name or ""),
            in_source=int((name or "").lower() in src_toks),
            in_scripts=int((name or "").lower() in scr_toks),
            in_server_hash=r["in_server_hash"]))
    events.sort(key=lambda e: (e["name"].lower(), e["address"]))

    by_name = defaultdict(list)
    for e in events:
        by_name[e["name"].lower()].append(e)
    name_rows = []
    for low, group in sorted(by_name.items()):
        variants = sorted({e["name"] for e in group})
        topics = Counter(e["topic_area"] for e in group if e["topic_area"])
        name_rows.append(dict(
            name=variants[0], name_lower=low, definitions=len(group),
            case_variants=";".join(variants),
            family=group[0]["family"],
            topic_areas=";".join("%s:%d" % kv
                                 for kv in topics.most_common()),
            arg_forms=len({(e["argspec"], e["typespec"]) for e in group}),
            in_source=int(low in src_toks),
            in_scripts=int(low in scr_toks)))

    # --------------------------------------------------- classes ----
    getters, fragments = [], []
    for r in rows:
        if r["kind"] != "class_name_getter":
            continue
        va, core = int(r["address"], 16), int(r["core_bytes"])
        ops = decode_stub(pe, va, core)
        if (ops and [o[0] for o in ops] == ["moveax", "ret"]
                and pe.cstr(ops[0][1])):
            getters.append((pe.cstr(ops[0][1]), r))
        else:
            fragments.append(r["address"])
    by_class = defaultdict(list)
    for name, r in getters:
        by_class[name].append(r)
    class_rows = []
    for name, group in sorted(by_class.items()):
        topics = Counter(r["topic_area"] for r in group if r["topic_area"])
        class_rows.append(dict(
            class_name=name, getters=len(group),
            family=class_family(name),
            topic_areas=";".join("%s:%d" % kv
                                 for kv in topics.most_common()),
            first_address=min(r["address"] for r in group),
            in_source=int(name.lower() in src_toks),
            in_scripts=int(name.lower() in scr_toks)))

    # ---------------------------------------------- unknown mass ----
    real = [r for r in rows if r["kind"] == "function"]
    unknown = [r for r in real if r["area"] == "unknown"]
    segs = defaultdict(list)
    for r in rows:
        segs[int(r["address"], 16) & ~0xFFFF].append(r)
    seg_rows = []
    for seg in sorted(segs):
        rs = segs[seg]
        unk = [r for r in rs if r["kind"] == "function"
               and r["area"] == "unknown"]
        cls = [r for r in rs if r["kind"] == "function"
               and r["area"] != "unknown"]
        struct_n = len(rs) - len(unk) - len(cls)
        anchors = Counter(r["area"] for r in rs if r["tier"] == "direct")
        region, basis = region_of(seg)
        unk_bytes = sum(int(r["core_bytes"]) for r in unk)
        seg_rows.append(dict(
            segment="0x%06x" % seg, candidates=len(rs),
            unknown_functions=len(unk), unknown_core_bytes=unk_bytes,
            unknown_pct_of_segment_real=pct(len(unk), len(unk) + len(cls)),
            classified_functions=len(cls), structural=struct_n,
            mean_unknown_bytes=(round(unk_bytes / len(unk), 1)
                                if unk else 0),
            unknown_in_server_hash=sum(int(r["in_server_hash"])
                                       for r in unk),
            top_direct_anchors=";".join("%s:%d" % kv for kv in
                                        anchors.most_common(3)),
            region_inference=region, region_basis=basis))
    region_tot = {}
    for name, basis in [(r[2], r[3]) for r in REGIONS]:
        sub = [r for r in unknown
               if region_of(int(r["address"], 16))[0] == name]
        region_tot[name] = dict(
            unknown_functions=len(sub),
            unknown_core_bytes=sum(int(r["core_bytes"]) for r in sub),
            pct_of_unknown_functions=pct(len(sub), len(unknown)),
            basis=basis)

    # ---------------------------------------------------- outputs ---
    def write_csv(fn, data, fields):
        with open(os.path.join(args.out_dir, fn), "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=fields)
            w.writeheader()
            w.writerows({k: d[k] for k in fields} for d in data)

    write_csv("pa-event-definitions.csv", events,
              ["address", "name", "argspec", "typespec", "description",
               "flags", "flag2", "event_object", "callback_thunk",
               "callback_target",
               "topic_area", "family", "in_source", "in_scripts",
               "in_server_hash"])
    write_csv("pa-event-names.csv", name_rows,
              ["name", "name_lower", "definitions", "case_variants",
               "family", "topic_areas", "arg_forms", "in_source",
               "in_scripts"])
    write_csv("pa-class-names.csv", class_rows,
              ["class_name", "getters", "family", "topic_areas",
               "first_address", "in_source", "in_scripts"])
    write_csv("pa-unknown-segments.csv", seg_rows,
              ["segment", "candidates", "unknown_functions",
               "unknown_core_bytes", "unknown_pct_of_segment_real",
               "classified_functions", "structural",
               "mean_unknown_bytes", "unknown_in_server_hash",
               "top_direct_anchors", "region_inference", "region_basis"])

    summary = dict(
        events=dict(
            candidates=sum(1 for r in rows
                           if r["kind"] == "event_definition"),
            canonical=len(events), noncanonical=noncanon,
            unique_names=len(by_name),
            unique_names_case_sensitive=len({e["name"] for e in events}),
            definitions_with_args=sum(1 for e in events if e["typespec"]),
            definitions_no_args=sum(1 for e in events if not e["typespec"]),
            names_in_source=sum(1 for n in name_rows if n["in_source"]),
            names_in_scripts=sum(1 for n in name_rows if n["in_scripts"]),
            definitions_in_source=sum(e["in_source"] for e in events),
            definitions_in_scripts=sum(e["in_scripts"] for e in events),
            topic_area_known=sum(1 for e in events if e["topic_area"]),
            topic_areas=dict(Counter(e["topic_area"] for e in events
                                     if e["topic_area"]).most_common()),
            families=dict(Counter(e["family"] for e in events)
                          .most_common()),
            name_families=dict(Counter(n["family"] for n in name_rows)
                               .most_common()),
            flags=dict(Counter(str(e["flags"]) for e in events)),
            flag2=dict(Counter(str(e["flag2"]) for e in events)),
            typespec_top=Counter(e["typespec"] for e in events
                                 if e["typespec"]).most_common(15),
            ctor=sorted({e["ctor"] for e in events}),
            register=sorted({e["register"] for e in events}),
            callback_thunks_unique=len({e["callback_thunk"]
                                       for e in events}),
            callback_targets=dict(Counter(
                e["callback_target"] or "(other shape)"
                for e in events).most_common()),
            duplicated_names=sum(1 for g in by_name.values()
                                 if len(g) > 1),
            max_definitions_per_name=max(len(g)
                                         for g in by_name.values())),
        classes=dict(
            candidates=sum(1 for r in rows
                           if r["kind"] == "class_name_getter"),
            getters=len(getters), fragments_excluded=fragments,
            unique_names=len(by_class),
            names_in_source=sum(1 for c in class_rows if c["in_source"]),
            names_in_scripts=sum(1 for c in class_rows if c["in_scripts"]),
            getters_in_source=sum(c["getters"] for c in class_rows
                                  if c["in_source"]),
            families=dict(Counter(c["family"] for c in class_rows)
                          .most_common()),
            top=Counter({k: len(v) for k, v in by_class.items()})
                .most_common(15)),
        unknown=dict(
            real_functions=len(real), unknown_functions=len(unknown),
            unknown_pct_of_real=pct(len(unknown), len(real)),
            unknown_core_bytes=sum(int(r["core_bytes"]) for r in unknown),
            real_core_bytes=sum(int(r["core_bytes"]) for r in real),
            regions=region_tot),
        vocab=dict(source_files=src_files, source_tokens=len(src_toks),
                   script_files=scr_files, script_tokens=len(scr_toks)))
    with open(os.path.join(args.out_dir,
                           "pa-event-class-summary.json"), "w") as f:
        json.dump(summary, f, indent=1, sort_keys=True)
    print(json.dumps(summary, indent=1, sort_keys=True))

if __name__ == "__main__":
    main()
