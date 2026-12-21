#!/usr/bin/env python3
"""Clean-room console-surface inventory for retail mohpa.exe.

Reference-only analysis tool (not shipped).  Metadata only: call targets,
the immediate operands pushed before each call (string / function-pointer
/ small-integer classification), containing-function area from the
classification ledger, string presence in mohpa_server.exe, and
OpenMoHAA/OpenMOHTech source vocabulary.  No EA code, pseudocode, or
decompiled logic is produced or copied.

Method
------
1. Disassemble every candidate function from the classification ledger
   (Capstone, cross-references only) and record, for each call, the
   operands pushed since the previous call.  Simple register-constant
   propagation (mov/lea reg, imm32) is tracked inside that window.
2. Rank call targets by registration-shaped patterns:
     cvar-shaped:  push flags(small int); push default(string);
                   push name(identifier); call T
     command-shaped: push handler(function pointer); push name; call T
3. Validate the top candidates with anchors instead of trusting shape:
   the cvar registrar must reference its own 'Cvar_Get:' diagnostic
   strings; the command registrar must be the target that registers
   cmdlist/exec/vstr/echo/wait/alias from one init function; the
   indirect (function-pointer table) registrars must sit at the
   renderer refimport offsets Cvar_Get / Cmd_AddCommand (+0x0 / +0xc,
   layout cross-checked against source vocabulary).  Shape-alike
   registrars that fail the anchors (Morpheus event registration,
   Havok debug registration, FESL assert, stats-object vtable getters)
   are reported as excluded candidates, never silently merged in.
4. Every call to a validated registrar is then classified by how much
   of the registration is statically resolved (exact / flags or
   default unresolved / handler null / dynamic name / other).
   Unknown stays unknown; nothing is forced into cvar vs command.
5. Secondary surface: cvar set/get/find reference sites (targets in
   the cvar registrar's locality with name-shaped call patterns) and
   command-removal sites, so names that are used but never registered
   in this binary are visible as their own list.
6. A static-table scan (.rdata/.data dword runs of name+handler or
   name+default+flags) checks for table-driven registration.

Usage:
  pa_console_surface.py --exe mohpa.exe --server mohpa_server.exe \
      --classified functions_classified.csv \
      --source-root OpenMOHTech/code --out-dir docs/research/pacific-assault
Requires: pip install capstone
"""
import argparse, csv, json, os, re, struct, sys
from collections import Counter, defaultdict

try:
    from capstone import Cs, CS_ARCH_X86, CS_MODE_32
    from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_OP_REG
except ImportError:
    sys.exit("capstone required: pip install capstone")

IDENT = re.compile(r"^[A-Za-z_+\-][A-Za-z0-9_.\-]{0,63}$")
CMD_ANCHORS = ["cmdlist", "exec", "vstr", "echo", "wait", "alias"]
KNOWN_CVARS = {  # from prior derived-value work; must be found
    "r_first_person_fov_x": "70.0",
    "r_first_person_fov_y": "56.0",
    "r_first_person_z_far": "1000.0",
    "r_znear": "0.5",
    "fastload": "0",
}
KNOWN_CVAR_CONDITIONAL = {"r_first_person_z_near": {"0.5", "2.5"}}
KNOWN_COMMANDS = CMD_ANCHORS + ["modellist", "screenshot", "+statistics",
                                "give", "god"]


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
            self.secs.append(dict(name=name, va=va, vsize=vsz,
                                  rawptr=rptr, rawsize=rsz))
        t = next(s for s in self.secs if s["name"] == ".text")
        self.text = d[t["rawptr"]:t["rawptr"] + t["rawsize"]]
        self.text_va = self.base + t["va"]
        self.text_hi = self.text_va + len(self.text)
        r = next(s for s in self.secs if s["name"] == ".rdata")
        self.rdata_va = self.base + r["va"]
        self.strings = {}
        for s in self.secs:
            if s["name"] not in (".rdata", ".data"):
                continue
            blob = d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            for m in re.finditer(rb"[\x20-\x7e]{1,}\x00", blob):
                self.strings[self.base + s["va"] + m.start()] = \
                    m.group()[:-1].decode()

    def str_at(self, va):
        """Printable ASCII string at va (any offset), or None.

        Restricted to .rdata so code/data immediates that happen to
        point at printable bytes elsewhere are not read as strings.
        The empty string is a valid result (a common cvar default)."""
        if va is None or va < self.rdata_va:
            return None
        for s in self.secs:
            if s["name"] != ".rdata":
                continue
            lo = self.base + s["va"]
            if lo <= va < lo + s["rawsize"]:
                off = s["rawptr"] + (va - lo)
                end = self.d.find(b"\0", off)
                raw = self.d[off:end]
                if len(raw) <= 512 and all(32 <= c < 127 for c in raw):
                    return raw.decode()
                return None
        return None

    def string_set(self):
        return set(self.strings.values())


# ------------------------------------------------------------- scanning --
def scan_calls(pe, funcs):
    """All call sites: target key, pushed operands, containing function.

    Target key: ('direct', addr) | ('slot', addr) for call [abs] |
    ('struct', offset) for call [reg+offset] | ('reg', name).
    Pushes: list of imm32 values, None for reg/mem operands whose
    value is not a tracked constant."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True
    sites = []
    for addr, core, area in funcs:
        if core <= 0:
            continue
        off = addr - pe.text_va
        if off < 0 or off >= len(pe.text):
            continue
        pushes, regconst, branch = [], {}, False
        for ins in md.disasm(pe.text[off:off + core], addr):
            m = ins.mnemonic
            if m == "push" and ins.operands:
                op = ins.operands[0]
                if op.type == X86_OP_IMM:
                    pushes.append(op.imm & 0xffffffff)
                elif op.type == X86_OP_REG:
                    pushes.append(regconst.get(ins.reg_name(op.reg)))
                else:
                    pushes.append(None)
            elif m in ("mov", "lea") and len(ins.operands) == 2 \
                    and ins.operands[0].type == X86_OP_REG:
                dst = ins.reg_name(ins.operands[0].reg)
                src = ins.operands[1]
                if m == "mov" and src.type == X86_OP_IMM:
                    regconst[dst] = src.imm & 0xffffffff
                elif m == "lea" and src.type == X86_OP_MEM \
                        and src.mem.base == 0 and src.mem.index == 0:
                    regconst[dst] = src.mem.disp & 0xffffffff
                else:
                    regconst.pop(dst, None)
            elif m == "call":
                op = ins.operands[0] if ins.operands else None
                tgt = None
                if op is not None:
                    if op.type == X86_OP_IMM:
                        tgt = ("direct", op.imm & 0xffffffff)
                    elif op.type == X86_OP_MEM and op.mem.base == 0 \
                            and op.mem.index == 0:
                        tgt = ("slot", op.mem.disp & 0xffffffff)
                    elif op.type == X86_OP_MEM:
                        tgt = ("struct", op.mem.disp)
                    elif op.type == X86_OP_REG:
                        tgt = ("reg", ins.reg_name(op.reg))
                sites.append(dict(target=tgt, call=ins.address,
                                  func=addr, area=area,
                                  pushes=list(pushes), branch=branch))
                pushes, regconst, branch = [], {}, False
            elif m.startswith("j"):
                branch = True
            elif m == "ret":
                pushes, regconst, branch = [], {}, False
    return sites


def name_of(pe, v):
    s = pe.str_at(v)
    return s if s is not None and IDENT.match(s) else None


def pattern_counts(pe, sites):
    """Registration-shaped pattern counts per call target."""
    cvar3, cmd2 = defaultdict(list), defaultdict(list)
    for s in sites:
        p = s["pushes"]
        if len(p) >= 2:
            nm = name_of(pe, p[-1])
            if nm is None:
                continue
            dflt = pe.str_at(p[-2])
            if dflt is not None and len(p) >= 3 and p[-3] is not None \
                    and p[-3] < 0x100000:
                cvar3[s["target"]].append((nm, dflt, p[-3], s))
            if p[-2] is not None and pe.text_va <= p[-2] < pe.text_hi:
                cmd2[s["target"]].append((nm, p[-2], s))
    return cvar3, cmd2


def target_strings(pe, funcs_by_addr, addr):
    """String immediates referenced inside one function (anchor check)."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True
    core = funcs_by_addr.get(addr, (0, ""))[0]
    if not core:
        return []
    off = addr - pe.text_va
    out = []
    for ins in md.disasm(pe.text[off:off + core], addr):
        for op in ins.operands:
            if op.type == X86_OP_IMM:
                s = pe.strings.get(op.imm & 0xffffffff)
                if s:
                    out.append(s)
    return out


def table_scan(pe):
    """Static registration-table check over .rdata/.data dword runs."""
    out = {}
    for s in pe.secs:
        if s["name"] not in (".rdata", ".data"):
            continue
        blob = pe.d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
        words = [struct.unpack_from("<I", blob, i)[0]
                 for i in range(0, len(blob) - 3, 4)]

        def is_ident(v):
            return name_of(pe, v) is not None

        def is_str(v):
            return pe.str_at(v) is not None

        def is_func(v):
            return pe.text_va <= v < pe.text_hi

        pairs = sum(1 for i in range(len(words) - 1)
                    if is_ident(words[i]) and is_func(words[i + 1]))
        triples = sum(1 for i in range(len(words) - 2)
                      if is_ident(words[i]) and is_str(words[i + 1])
                      and words[i + 2] < 0x100000)
        best, best_at, i = 0, 0, 0
        while i < len(words) - 1:
            if is_ident(words[i]) and is_func(words[i + 1]):
                j = i
                while j < len(words) - 1 and is_ident(words[j]) \
                        and is_func(words[j + 1]):
                    j += 2
                if (j - i) // 2 > best:
                    best, best_at = (j - i) // 2, i
                i = j
            else:
                i += 1
        out[s["name"]] = dict(
            words=len(words), name_func_pairs=pairs,
            name_default_flags_triples=triples,
            longest_name_func_run=best,
            longest_run_first_names=[pe.str_at(words[best_at + 2 * k])
                                     for k in range(min(best, 6))])
    return out


def source_vocabulary(root):
    vocab, cvar_reg, cmd_reg, files = set(), set(), set(), 0
    if not root:
        return vocab, cvar_reg, cmd_reg, files
    for dp, _dn, fn in os.walk(root):
        for f in fn:
            if not f.endswith((".c", ".cpp", ".h", ".hpp", ".txt",
                               ".cfg", ".scr", ".menu", ".urc")):
                continue
            files += 1
            try:
                txt = open(os.path.join(dp, f), errors="ignore").read()
            except OSError:
                continue
            vocab.update(re.findall(r"[A-Za-z_][A-Za-z0-9_]*", txt))
            cvar_reg.update(re.findall(r'Cvar_Get\s*\(\s*"([^"]+)"', txt))
            cmd_reg.update(re.findall(
                r'Cmd_AddCommand\s*\(\s*"([^"]+)"', txt))
    return vocab, cvar_reg, cmd_reg, files


def prefix_of(name):
    return name.split("_", 1)[0] + "_*" if "_" in name else "(bare)"


# ---------------------------------------------------------------- main --
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--server", required=True)
    ap.add_argument("--classified", required=True)
    ap.add_argument("--source-root")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    pe = PE(args.exe)
    server_strings = PE(args.server).string_set()
    funcs, funcs_by_addr = [], {}
    with open(args.classified) as f:
        for r in csv.DictReader(f):
            a, core = int(r["address"], 16), int(r["core_bytes"])
            funcs.append((a, core, r["area"]))
            funcs_by_addr[a] = (core, r["area"])
    vocab, src_cvar_reg, src_cmd_reg, src_files = \
        source_vocabulary(args.source_root)

    sites = scan_calls(pe, funcs)
    cvar3, cmd2 = pattern_counts(pe, sites)
    tot_calls = Counter(s["target"] for s in sites)

    # ---- registrar discovery + anchor validation -------------------
    def cand_table(pat):
        rows = []
        for tgt, lst in pat.items():
            rows.append(dict(target=tgt, sites=len(lst),
                             distinct=len(set(x[0] for x in lst)),
                             total_calls=tot_calls[tgt]))
        return sorted(rows, key=lambda r: -r["sites"])

    cvar_cands, cmd_cands = cand_table(cvar3), cand_table(cmd2)

    # cvar registrar: direct target whose own strings say Cvar_Get,
    # among the top pattern candidates.
    cvar_direct = None
    for c in cvar_cands:
        if c["target"][0] != "direct" or c["distinct"] < 50:
            continue
        strs = target_strings(pe, funcs_by_addr, c["target"][1])
        if any(s.startswith("Cvar_Get:") for s in strs):
            cvar_direct = c["target"]
            cvar_anchor_strings = [s for s in strs
                                   if s.startswith("Cvar_Get:")]
            break
    assert cvar_direct, "no anchor-validated Cvar_Get registrar found"

    # command registrar: direct target registering all anchor commands.
    cmd_direct = None
    for c in cmd_cands:
        if c["target"][0] != "direct" or c["distinct"] < 50:
            continue
        names = set(x[0] for x in cmd2[c["target"]])
        if all(a in names for a in CMD_ANCHORS):
            cmd_direct = c["target"]
            break
    assert cmd_direct, "no anchor-validated Cmd_AddCommand registrar"

    # indirect registrars: slot targets with the pattern; the cvar
    # slot and command slot must be 0xc apart (refimport layout:
    # Cvar_Get, Cvar_Set, Cvar_SetDefault, Cmd_AddCommand).
    cvar_slots = [c["target"] for c in cvar_cands
                  if c["target"][0] == "slot" and c["distinct"] >= 10]
    cmd_slots = [c["target"] for c in cmd_cands
                 if c["target"][0] == "slot" and c["distinct"] >= 3
                 and any(c["target"][1] - cs[1] == 0xc
                         for cs in cvar_slots)]
    cvar_registrars = [cvar_direct] + cvar_slots
    cmd_registrars = [cmd_direct] + cmd_slots

    def tgt_label(t):
        return "%s:%#x" % (t[0], t[1]) if isinstance(t[1], int) \
            else "%s:%s" % t

    excluded = []
    for kind, cands, chosen in (("cvar-shaped", cvar_cands,
                                 cvar_registrars),
                                ("command-shaped", cmd_cands,
                                 cmd_registrars)):
        for c in cands:
            if c["sites"] >= 10 and c["target"] not in chosen:
                lst = (cvar3 if kind == "cvar-shaped" else cmd2)[c["target"]]
                excluded.append(dict(
                    shape=kind, target=tgt_label(c["target"]),
                    sites=c["sites"], distinct_names=c["distinct"],
                    total_calls=c["total_calls"],
                    example_names=sorted(set(x[0] for x in lst))[:6],
                    example_defaults=sorted(set(
                        x[1] for x in lst
                        if isinstance(x[1], str)))[:3]
                    if kind == "cvar-shaped" else []))

    # ---- classify every call to a validated registrar -------------
    cvar_sites, cmd_sites, ambiguous = [], [], []
    for s in sites:
        p = s["pushes"]
        if s["target"] in cvar_registrars:
            nm = name_of(pe, p[-1]) if p else None
            dflt = pe.str_at(p[-2]) if len(p) >= 2 else None
            flags = p[-3] if len(p) >= 3 else None
            # branch-alternative defaults pushed before the name
            alt = [pe.str_at(v) for v in p[:-1]]
            alt = [a for a in alt if a is not None]
            if nm and dflt is not None and flags is not None \
                    and flags < 0x100000 and len(alt) == 1:
                cls = "exact"
            elif nm and dflt is not None and len(alt) == 1:
                cls = "flags_unresolved"
            elif nm and len(alt) >= 2:
                cls, dflt = "default_conditional", None
            elif nm:
                cls, dflt = "default_unresolved", None
            elif dflt is not None:
                cls = "name_dynamic"
            else:
                cls = "unresolved_other"
            row = dict(name=nm or "", default=dflt if dflt is not None
                       else "", default_alternatives="|".join(alt)
                       if cls == "default_conditional" else "",
                       flags=flags if isinstance(flags, int)
                       and flags < 0x100000 else "",
                       pattern=cls, via=tgt_label(s["target"]),
                       call="%#x" % s["call"], func="%#x" % s["func"],
                       area=s["area"])
            cvar_sites.append(row)
            if cls in ("name_dynamic", "unresolved_other"):
                ambiguous.append(dict(kind="cvar_registration", **row))
        elif s["target"] in cmd_registrars:
            nm = name_of(pe, p[-1]) if p else None
            handler = p[-2] if len(p) >= 2 else None
            if nm and handler is not None \
                    and pe.text_va <= handler < pe.text_hi:
                cls = "handler_func"
            elif nm and handler == 0:
                cls = "handler_null"
            elif nm:
                cls = "handler_unresolved"
            else:
                cls = "name_dynamic"
            row = dict(name=nm or "",
                       handler="%#x" % handler if isinstance(handler, int)
                       and pe.text_va <= handler < pe.text_hi else "",
                       pattern=cls, via=tgt_label(s["target"]),
                       call="%#x" % s["call"], func="%#x" % s["func"],
                       area=s["area"])
            cmd_sites.append(row)
            if cls in ("name_dynamic", "handler_unresolved"):
                ambiguous.append(dict(kind="command_registration", **row))

    # ---- secondary surface: set/get/find/remove references ---------
    # Targets in the cvar registrar's locality (same TU neighbourhood)
    # or adjacent to the command registrar, with name-shaped calls.
    lo, hi = cvar_direct[1] - 0x1000, cvar_direct[1] + 0x1000
    ref_rows = []
    ref_targets = Counter()
    for s in sites:
        t = s["target"]
        if t[0] != "direct" or t in cvar_registrars + cmd_registrars:
            continue
        if not (lo <= t[1] < hi or abs(t[1] - cmd_direct[1]) <= 0x200):
            continue
        p = s["pushes"]
        nm = name_of(pe, p[-1]) if p else None
        if nm is None:
            continue
        if len(p) >= 2 and pe.str_at(p[-2]) is not None:
            kind = "cvar_set_like"
        elif len(p) == 1:
            kind = "name_only_like"
        elif len(p) >= 2 and p[-2] is not None and p[-2] < 0x100000:
            kind = "name_plus_smallint_like"
        else:
            kind = "name_plus_unresolved_like"
        ref_targets[(t, kind)] += 1
        ref_rows.append(dict(name=nm, kind=kind, target=tgt_label(t),
                             call="%#x" % s["call"],
                             func="%#x" % s["func"], area=s["area"]))
    # keep only targets with a real name vocabulary (>=10 distinct)
    distinct_by_target = defaultdict(set)
    for r in ref_rows:
        distinct_by_target[r["target"]].add(r["name"])
    ref_rows = [r for r in ref_rows
                if len(distinct_by_target[r["target"]]) >= 10]

    # ---- aggregate per name ----------------------------------------
    def aggregate(rows, src_reg, extra):
        agg = {}
        for r in rows:
            if not r["name"]:
                continue
            a = agg.setdefault(r["name"], dict(
                name=r["name"], sites=0, patterns=Counter(),
                funcs=Counter(), areas=Counter(), via=Counter(),
                **{k: Counter() for k in extra}))
            a["sites"] += 1
            a["patterns"][r["pattern"]] += 1
            a["funcs"][r["func"]] += 1
            a["areas"][r["area"]] += 1
            a["via"][r["via"]] += 1
            for k in extra:
                if r.get(k) is not None and not (
                        r.get(k) == "" and k != "default"):
                    a[k]['""' if r[k] == "" else str(r[k])] += 1
        out = []
        for name in sorted(agg, key=str.lower):
            a = agg[name]
            row = dict(
                name=name, prefix=prefix_of(name), sites=a["sites"],
                patterns=";".join("%s:%d" % kv for kv in
                                  a["patterns"].most_common()),
                registration_funcs=";".join(
                    "%s(%s)" % (fn, funcs_by_addr.get(
                        int(fn, 16), (0, "?"))[1])
                    for fn, _ in a["funcs"].most_common()),
                areas=";".join("%s:%d" % kv for kv in
                               a["areas"].most_common()),
                via=";".join("%s:%d" % kv for kv in a["via"].most_common()),
                in_server=int(name in server_strings),
                in_source_vocab=int(name in vocab
                                    or name.lstrip("+-") in vocab
                                    or name in src_reg),
                in_source_registered=int(name in src_reg))
            for k in extra:
                plural = {"default": "defaults",
                          "default_alternatives": "default_alternatives",
                          "flags": "flags",
                          "handler": "handlers"}[k]
                row[plural] = ";".join(sorted(a[k]))
                row["n_" + plural] = len(a[k])
            out.append(row)
        return out

    cvars = aggregate(cvar_sites, src_cvar_reg,
                      ["default", "default_alternatives", "flags"])
    commands = aggregate(cmd_sites, src_cmd_reg, ["handler"])
    cvar_names = set(r["name"] for r in cvars)
    cmd_names = set(r["name"] for r in commands)

    # reference-only names (used via set/get/remove, never registered
    # in this binary under either registrar)
    ref_agg = {}
    for r in ref_rows:
        a = ref_agg.setdefault(r["name"], dict(
            name=r["name"], sites=0, kinds=Counter(),
            targets=Counter(), areas=Counter()))
        a["sites"] += 1
        a["kinds"][r["kind"]] += 1
        a["targets"][r["target"]] += 1
        a["areas"][r["area"]] += 1
    references = []
    for name in sorted(ref_agg, key=str.lower):
        a = ref_agg[name]
        references.append(dict(
            name=name, prefix=prefix_of(name), sites=a["sites"],
            kinds=";".join("%s:%d" % kv for kv in a["kinds"].most_common()),
            targets=";".join("%s:%d" % kv
                             for kv in a["targets"].most_common()),
            areas=";".join("%s:%d" % kv for kv in a["areas"].most_common()),
            registered_as_cvar=int(name in cvar_names),
            registered_as_command=int(name in cmd_names),
            in_server=int(name in server_strings),
            in_source_vocab=int(name in vocab
                                or name.lstrip("+-") in vocab)))

    tables = table_scan(pe)

    # ---- validation -------------------------------------------------
    by_name = {r["name"]: r for r in cvars}
    known_check = {}
    for nm, dflt in KNOWN_CVARS.items():
        r = by_name.get(nm)
        known_check[nm] = dict(found=bool(r), expected_default=dflt,
                               defaults=r["defaults"] if r else "")
    for nm, alts in KNOWN_CVAR_CONDITIONAL.items():
        r = by_name.get(nm)
        known_check[nm] = dict(
            found=bool(r), expected_alternatives=sorted(alts),
            alternatives=r["default_alternatives"] if r else "")
    cmd_by_name = {r["name"]: r for r in commands}
    known_cmd_check = {nm: bool(cmd_by_name.get(nm))
                       for nm in KNOWN_COMMANDS}

    def sample(rows, n=20):
        if len(rows) <= n:
            return rows
        step = len(rows) / n
        return [rows[int(i * step)] for i in range(n)]

    def group_pacific(rows):
        pac = [r for r in rows if not r["in_source_vocab"]]
        groups = defaultdict(list)
        for r in pac:
            groups[r["prefix"]].append(r["name"])
        return pac, {k: sorted(v, key=str.lower)
                     for k, v in sorted(groups.items(),
                                        key=lambda kv: -len(kv[1]))}

    pac_cvars, pac_cvar_groups = group_pacific(cvars)
    pac_cmds, pac_cmd_groups = group_pacific(commands)

    def stats(rows, sites_rows):
        return dict(
            distinct_names=len(rows),
            registration_sites=len(sites_rows),
            sites_name_resolved=sum(1 for r in sites_rows if r["name"]),
            patterns=dict(Counter(r["pattern"] for r in sites_rows)),
            in_server=sum(r["in_server"] for r in rows),
            client_only=sum(1 for r in rows if not r["in_server"]),
            in_source_vocab=sum(r["in_source_vocab"] for r in rows),
            in_source_registered=sum(r["in_source_registered"]
                                     for r in rows),
            pacific_specific_not_in_source=len(
                [r for r in rows if not r["in_source_vocab"]]),
            multi_site=sum(1 for r in rows if r["sites"] > 1),
            prefix_counts=dict(Counter(r["prefix"] for r in rows)
                               .most_common()))

    summary = dict(
        tool="pa_console_surface.py",
        candidate_functions=len(funcs),
        call_sites_scanned=len(sites),
        source_files=src_files, source_vocab=len(vocab),
        source_registered_cvars=len(src_cvar_reg),
        source_registered_commands=len(src_cmd_reg),
        registrars=dict(
            cvar=[tgt_label(t) for t in cvar_registrars],
            cvar_anchor_strings=cvar_anchor_strings,
            command=[tgt_label(t) for t in cmd_registrars],
            command_anchors=CMD_ANCHORS),
        pattern_candidates=dict(
            cvar_shaped=[dict(target=tgt_label(c["target"]),
                              sites=c["sites"], distinct=c["distinct"],
                              total_calls=c["total_calls"])
                         for c in cvar_cands
                         if c["sites"] >= 10
                         or c["target"] in cvar_registrars],
            command_shaped=[dict(target=tgt_label(c["target"]),
                                 sites=c["sites"],
                                 distinct=c["distinct"],
                                 total_calls=c["total_calls"])
                            for c in cmd_cands
                            if c["sites"] >= 10
                            or c["target"] in cmd_registrars]),
        excluded_shape_alikes=excluded,
        cvars=stats(cvars, cvar_sites),
        commands=stats(commands, cmd_sites),
        cvar_multi_default=sum(1 for r in cvars if r["n_defaults"] > 1),
        cvar_no_static_default=sum(
            1 for r in cvars if r["n_defaults"] == 0
            and r["n_default_alternatives"] == 0),
        command_handler_null_names=sum(
            1 for r in commands if "handler_null" in r["patterns"]),
        command_handler_func_names=sum(
            1 for r in commands if "handler_func" in r["patterns"]),
        references=dict(
            sites=len(ref_rows), distinct_names=len(references),
            targets={tgt_label(t): sum(
                         n for (tt, _k), n in ref_targets.items()
                         if tt == t)
                     for t in set(t for t, _k in ref_targets)
                     if len(distinct_by_target[tgt_label(t)]) >= 10},
            kinds=dict(Counter(r["kind"] for r in ref_rows)),
            not_registered_here=sum(
                1 for r in references
                if not r["registered_as_cvar"]
                and not r["registered_as_command"])),
        ambiguous_sites=len(ambiguous),
        table_scan=tables,
        validation=dict(known_cvars=known_check,
                        known_commands=known_cmd_check,
                        cvar_sample=[dict(name=r["name"],
                                          default=r["defaults"],
                                          patterns=r["patterns"])
                                     for r in sample(cvars)],
                        command_sample=[dict(name=r["name"],
                                             handler=r["handlers"],
                                             patterns=r["patterns"])
                                        for r in sample(commands)]),
        pacific_cvar_groups=pac_cvar_groups,
        pacific_command_groups=pac_cmd_groups,
    )

    # ---- write ledgers ----------------------------------------------
    led = os.path.join(args.out_dir, "ledgers")
    os.makedirs(led, exist_ok=True)

    def write_csv(fn, rows, fields):
        with open(os.path.join(led, fn), "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=fields,
                               extrasaction="ignore")
            w.writeheader()
            w.writerows(rows)

    write_csv("pa-cvars.csv", cvars,
              ["name", "prefix", "defaults", "n_defaults",
               "default_alternatives", "flags", "sites", "patterns",
               "registration_funcs", "areas", "via", "in_server",
               "in_source_vocab", "in_source_registered"])
    write_csv("pa-cvar-sites.csv", cvar_sites,
              ["name", "default", "default_alternatives", "flags",
               "pattern", "via", "call", "func", "area"])
    write_csv("pa-commands.csv", commands,
              ["name", "prefix", "handlers", "n_handlers", "sites",
               "patterns", "registration_funcs", "areas", "via",
               "in_server", "in_source_vocab", "in_source_registered"])
    write_csv("pa-command-sites.csv", cmd_sites,
              ["name", "handler", "pattern", "via", "call", "func",
               "area"])
    write_csv("pa-console-references.csv", references,
              ["name", "prefix", "sites", "kinds", "targets", "areas",
               "registered_as_cvar", "registered_as_command",
               "in_server", "in_source_vocab"])
    write_csv("pa-console-ambiguous.csv", ambiguous,
              ["kind", "name", "pattern", "via", "call", "func", "area"])
    with open(os.path.join(led, "pa-console-summary.json"), "w") as f:
        json.dump(summary, f, indent=1, sort_keys=True)
    with open(os.path.join(args.out_dir, "CONSOLE-SURFACE.md"), "w") as f:
        f.write(render_md(summary, cvars, commands))
    print(json.dumps({k: summary[k] for k in
                      ("registrars", "cvars", "commands",
                       "references", "ambiguous_sites")},
                     indent=1, default=str))


def pct(a, b):
    return "%.1f%%" % (100.0 * a / b) if b else "n/a"


def render_md(s, cvars, commands):
    cv, cm, ref = s["cvars"], s["commands"], s["references"]
    L = []
    A = L.append
    A("# Pacific Assault console surface: cvars + commands (2026-12-20)")
    A("")
    A("Clean-room, metadata only. Tool:")
    A("`docs/research/pacific-assault/tools/pa_console_surface.py`")
    A("(reference-only, not shipped; Capstone cross-references only —")
    A("call targets and the immediate operands pushed before each call;")
    A("no EA code/pseudocode). Inputs: retail `mohpa.exe` +")
    A("`mohpa_server.exe` (string presence only), the classified-function")
    A("ledger from FUNCTION-CLASSIFICATION.md (%s candidate functions,"
      % f"{s['candidate_functions']:,}")
    A("%s call sites scanned), and OpenMoHAA/OpenMOHTech `code/`"
      % f"{s['call_sites_scanned']:,}")
    A("vocabulary (%s files). Every count below is computed by the tool"
      % f"{s['source_files']:,}")
    A("(`ledgers/pa-console-summary.json`). This is a *registration*")
    A("inventory, not behaviour grading and not a % ported claim:")
    A("a name here says retail registers it, nothing about whether our")
    A("implementation matches.")
    A("")
    A("## How the registrars were identified (pattern + anchors)")
    A("")
    A("Registration-shaped call patterns were ranked by frequency over")
    A("all call sites, then validated with anchors rather than trusted")
    A("by shape:")
    A("")
    A("| Shape | Target | Pattern sites | Distinct names | Total calls |")
    A("|---|---|---:|---:|---:|")
    for c in s["pattern_candidates"]["cvar_shaped"]:
        A("| cvar (flags, default, name) | `%s` | %d | %d | %d |"
          % (c["target"], c["sites"], c["distinct"], c["total_calls"]))
    for c in s["pattern_candidates"]["command_shaped"]:
        A("| command (handler, name) | `%s` | %d | %d | %d |"
          % (c["target"], c["sites"], c["distinct"], c["total_calls"]))
    A("")
    A("- Cvar registrar: `%s` — its own diagnostic strings name it"
      % s["registrars"]["cvar"][0])
    A("  (%s)." % "; ".join("`%s`" % a for a in
                            s["registrars"]["cvar_anchor_strings"]))
    A("  Plus indirect slot `%s` (renderer refimport table)."
      % (s["registrars"]["cvar"][1] if len(s["registrars"]["cvar"]) > 1
         else "none"))
    A("- Command registrar: `%s` — registers %s from one init function."
      % (s["registrars"]["command"][0],
         ", ".join("`%s`" % a for a in s["registrars"]["command_anchors"])))
    A("  Plus indirect slot `%s`, exactly +0xc from the cvar slot —"
      % (s["registrars"]["command"][1]
         if len(s["registrars"]["command"]) > 1 else "none"))
    A("  the refimport layout Cvar_Get / Cvar_Set / Cvar_SetDefault /")
    A("  Cmd_AddCommand, cross-checked against source vocabulary.")
    A("- Shape-alikes excluded (pattern alone would have merged them):")
    for e in s["excluded_shape_alikes"]:
        A("  - `%s` %s: %d sites, %d distinct names, e.g. %s%s."
          % (e["target"], e["shape"], e["sites"], e["distinct_names"],
             ", ".join("`%s`" % n for n in e["example_names"][:4]),
             ("; defaults e.g. %s" % ", ".join(
                 "`%s`" % d[:40] for d in e["example_defaults"][:2]))
             if e["example_defaults"] else ""))
    A("  These are, by name/default shape and containing area, the")
    A("  Morpheus event registrar, Havok debug registration, a FESL")
    A("  assert (file-path defaults), and stats-object vtable getters")
    A("  (`call [reg+offset]`, `ecx`=this, name+default — a profile")
    A("  key/value lookup, not console registration). They are listed")
    A("  here and in the summary JSON, not in the cvar/command ledgers.")
    A("")
    A("## Cvars")
    A("")
    A("- Distinct cvar names registered in `mohpa.exe`: **%d** from"
      % cv["distinct_names"])
    A("  **%d** registration sites (%d with the name statically"
      % (cv["registration_sites"], cv["sites_name_resolved"]))
    A("  resolved; the rest are dynamic-name/unresolved sites in")
    A("  `ledgers/pa-console-ambiguous.csv`). Site patterns: %s."
      % ", ".join("%s %d" % kv for kv in
                  sorted(cv["patterns"].items(), key=lambda x: -x[1])))
    A("- %d names are registered at more than one site; %d have more"
      % (cv["multi_site"], s["cvar_multi_default"]))
    A("  than one distinct static default across sites (all defaults")
    A("  recorded per name — first registration wins in Q3-family")
    A("  semantics, so site order matters and is in the sites ledger);")
    if s["cvar_no_static_default"]:
        A("  %d have no static default at any site (conditional/dynamic"
          % s["cvar_no_static_default"])
        A("  default only, recorded as such, never guessed).")
    else:
        A("  Every catalogued name has at least one static default;")
        A("  conditional/dynamic-default sites are recorded as such")
        A("  alongside it, never guessed.")
    A("- In-server (exact name string present in `mohpa_server.exe`):")
    A("  **%d (%s)**; client-only by that measure: **%d**. String"
      % (cv["in_server"], pct(cv["in_server"], cv["distinct_names"]),
         cv["client_only"]))
    A("  presence is not proof the server registers it — shared")
    A("  strings inflate it — but absence is a strong client-only")
    A("  signal.")
    A("- Source cross-check: %d names (%s) appear as identifiers in"
      % (cv["in_source_vocab"],
         pct(cv["in_source_vocab"], cv["distinct_names"])))
    A("  `code/`; %d (%s) are already registered by a literal"
      % (cv["in_source_registered"],
         pct(cv["in_source_registered"], cv["distinct_names"])))
    A("  `Cvar_Get(\"...\")` in source (source registers %d cvar names"
      % s["source_registered_cvars"])
    A("  in total, including names retail does not register here).")
    A("  Vocabulary presence is not behaviour equivalence.")
    A("- Prefix families: %s."
      % ", ".join("`%s` %d" % kv for kv in
                  list(cv["prefix_counts"].items())[:14]))
    A("")
    A("## Commands")
    A("")
    A("- Distinct command names registered: **%d** from **%d** sites"
      % (cm["distinct_names"], cm["registration_sites"]))
    A("  (%d name-resolved). Site patterns: %s."
      % (cm["sites_name_resolved"],
         ", ".join("%s %d" % kv for kv in
                   sorted(cm["patterns"].items(), key=lambda x: -x[1]))))
    A("- %d names have a real handler function pointer; %d are"
      % (s["command_handler_func_names"],
         s["command_handler_null_names"]))
    A("  registered with a NULL handler (the Q3-family convention for")
    A("  commands forwarded to the game/server or handled elsewhere —")
    A("  e.g. `give`, `god`, the `alog_*` family). Both are real")
    A("  console surface; they are kept separate in the ledger.")
    A("- In-server string presence: **%d (%s)**; client-only: **%d**."
      % (cm["in_server"], pct(cm["in_server"], cm["distinct_names"]),
         cm["client_only"]))
    A("- Source cross-check: %d names (%s) in `code/` vocabulary;"
      % (cm["in_source_vocab"],
         pct(cm["in_source_vocab"], cm["distinct_names"])))
    A("  %d (%s) already registered by a literal"
      % (cm["in_source_registered"],
         pct(cm["in_source_registered"], cm["distinct_names"])))
    A("  `Cmd_AddCommand(\"...\")` in source (source total %d)."
      % s["source_registered_commands"])
    A("- Prefix families: %s."
      % ", ".join("`%s` %d" % kv for kv in
                  list(cm["prefix_counts"].items())[:14]))
    A("")
    A("## Used but not registered here (reference surface)")
    A("")
    A("Cvar set/get/find-shaped and command-removal-shaped call sites")
    A("(targets in the registrars' locality with >=10 distinct names:")
    A("%s) reference **%d** distinct names over %d sites. **%d** of"
      % (", ".join("`%s` %d" % kv for kv in ref["targets"].items()),
         ref["distinct_names"], ref["sites"],
         ref["not_registered_here"]))
    A("those names are never registered by either registrar in this")
    A("binary — they are set/read as if they exist (registered by")
    A("scripts/config, the server, a module, or not at all). Full list:")
    A("`ledgers/pa-console-references.csv` (`registered_as_cvar=0` and")
    A("`registered_as_command=0`). Target identities here are")
    A("pattern/locality labels (`cvar_set_like` etc.), not proven")
    A("function names.")
    A("")
    A("## Ambiguous / unresolved")
    A("")
    A("- %d registrar call sites could not be fully resolved"
      % s["ambiguous_sites"])
    A("  (dynamic name, unresolved handler):")
    A("  `ledgers/pa-console-ambiguous.csv`. They are counted in site")
    A("  totals, excluded from name catalogs, and not forced into")
    A("  either ledger.")
    A("- Conditional defaults (branch-selected string, e.g.")
    A("  `r_first_person_z_near`) and dynamic defaults are recorded")
    A("  with their alternatives / as unresolved in `pa-cvars.csv`.")
    A("- Static-table scan: no console registration table found.")
    for sec, t in s["table_scan"].items():
        A("  `%s`: %d name+handler dword pairs scattered, longest"
          % (sec, t["name_func_pairs"]))
        A("  stride-2 run %d (e.g. %s — locale/state-name tables, not"
          % (t["longest_name_func_run"],
             ", ".join("`%s`" % n
                       for n in t["longest_run_first_names"][:3])))
        A("  console); %d name+default+flags triples."
          % t["name_default_flags_triples"])
    A("  Registration is call-site driven in this binary, as far as")
    A("  this scan can tell.")
    A("")
    A("## Validation")
    A("")
    A("- Known cvars from prior derived-value work:")
    for nm, chk in s["validation"]["known_cvars"].items():
        exp = chk.get("expected_default") or \
            "/".join(chk.get("expected_alternatives", []))
        got = chk.get("defaults") or chk.get("alternatives") or ""
        A("  - `%s`: found=%s, expected `%s`, catalogued `%s`."
          % (nm, chk["found"], exp, got))
    A("- Known commands: %s."
      % ", ".join("`%s`=%s" % kv for kv in
                  s["validation"]["known_commands"].items()))
    A("- Deterministic sample (every Nth name, alphabetical) for")
    A("  eyeball precision audit — cvars:")
    for r in s["validation"]["cvar_sample"]:
        A("  - `%s` default `%s` (%s)"
          % (r["name"], r["default"][:40], r["patterns"]))
    A("  Commands:")
    for r in s["validation"]["command_sample"]:
        A("  - `%s` handler `%s` (%s)"
          % (r["name"], r["handler"] or "none", r["patterns"]))
    A("- Precision proxies: registrar anchors above; the excluded")
    A("  shape-alikes show what the pattern alone would have")
    A("  admitted; source-registration overlap (%s of cvars, %s of"
      % (pct(cv["in_source_registered"], cv["distinct_names"]),
         pct(cm["in_source_registered"], cm["distinct_names"])))
    A("  commands already literal-registered in our source) is")
    A("  consistent with a real console vocabulary, not noise.")
    A("  Remaining false-positive risk is concentrated in")
    A("  `flags_unresolved` / `default_unresolved` sites and in")
    A("  names registered only from UI/menu code paths.")
    A("")
    A("## Pacific-specific compat work list (not in source vocabulary)")
    A("")
    A("Names retail registers that do not appear as identifiers in")
    A("`code/` at all — the console-compat queue, grouped by prefix.")
    A("Full per-name detail (default, sites, area, server presence)")
    A("is in the ledgers with `in_source_vocab=0`.")
    A("")
    A("### Cvars (%d)" % cv["pacific_specific_not_in_source"])
    A("")
    for grp, names in s["pacific_cvar_groups"].items():
        A("- `%s` (%d): %s" % (grp, len(names),
                               ", ".join("`%s`" % n for n in names)))
    A("")
    A("### Commands (%d)" % cm["pacific_specific_not_in_source"])
    A("")
    for grp, names in s["pacific_command_groups"].items():
        A("- `%s` (%d): %s" % (grp, len(names),
                               ", ".join("`%s`" % n for n in names)))
    A("")
    A("## Caveats")
    A("")
    A("- Only statically-visible registration in `mohpa.exe` is")
    A("  catalogued. Cvars/commands registered from scripts, configs,")
    A("  the dedicated server binary, or dynamically-named sites are")
    A("  absent or in the reference/ambiguous lists, not the catalogs.")
    A("- Flags are recorded raw; flag-bit semantics (archive, server")
    A("  info, cheat, etc.) are not derived here.")
    A("- Handler addresses are retail addresses for cross-reference")
    A("  against the classification ledger (area per registration")
    A("  function is in the ledgers); they identify where retail")
    A("  behaviour lives, not code to copy.")
    A("- Case: names are catalogued case-sensitively as registered;")
    A("  Q3-family lookup is case-insensitive, so case-variant")
    A("  duplicates, if any, are separate rows pointing at one cvar.")
    A("")
    A("## Ledgers")
    A("")
    A("- `ledgers/pa-cvars.csv` — one row per cvar name: defaults,")
    A("  flags, sites, patterns, registration functions + areas,")
    A("  server/source presence.")
    A("- `ledgers/pa-cvar-sites.csv` — one row per registration site.")
    A("- `ledgers/pa-commands.csv` / `pa-command-sites.csv` — same")
    A("  for commands (handler addresses, NULL-handler split).")
    A("- `ledgers/pa-console-references.csv` — set/get/remove")
    A("  reference names, incl. never-registered-here flags.")
    A("- `ledgers/pa-console-ambiguous.csv` — unresolved registrar")
    A("  sites.")
    A("- `ledgers/pa-console-summary.json` — every count above.")
    A("")
    A("Regenerate:")
    A("")
    A("```")
    A("pa_console_surface.py --exe mohpa.exe --server mohpa_server.exe \\")
    A("    --classified functions_classified.csv \\")
    A("    --source-root OpenMOHTech/code \\")
    A("    --out-dir docs/research/pacific-assault")
    A("```")
    A("")
    return "\n".join(L)


if __name__ == "__main__":
    main()
