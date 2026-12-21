#!/usr/bin/env python3
"""Clean-room area classification for retail mohpa.exe candidate functions.

Reference-only analysis tool (not shipped).  Metadata only: candidate
function intervals from the census ledger, direct-call targets, import
thunks/IAT slots, referenced string *identifiers* (rule names and counts
are reported; string text is not reproduced in the summary), vtable
co-membership, normalized-hash duplicates, and client-vs-server hash
presence.  No EA code, pseudocode, or decompiled logic is produced or
copied.  Area labels are evidence tiers, not proof of behaviour:

  direct      string/import evidence inside the function itself
  vtable      majority area of direct-labelled vtable siblings
  locality    address-window vote of direct anchors (linker TU order)
  vtable      majority area of direct-labelled vtable siblings
  propagated  label propagation over the direct-call graph (validated
              by masking held-out direct labels; see summary JSON)
  unknown     no usable evidence -- left unknown, never guessed

Usage:
  pe_function_classify.py --exe mohpa.exe --server mohpa_server.exe \
      --ledger functions.csv --source-root OpenMOHTech/code \
      --out-dir out/
Requires: pip install capstone
"""
import argparse, bisect, csv, json, math, os, re, struct, sys
from collections import Counter, defaultdict

try:
    from capstone import Cs, CS_ARCH_X86, CS_MODE_32
except ImportError:
    sys.exit("capstone required: pip install capstone")

# ---------------------------------------------------------------- PE --
class PE:
    def __init__(self, path):
        self.path = path
        d = self.d = open(path, "rb").read()
        pe = struct.unpack_from("<I", d, 0x3c)[0]
        assert d[pe:pe + 4] == b"PE\0\0"
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        optsz = struct.unpack_from("<H", d, pe + 20)[0]
        opt = pe + 24
        self.entry_rva = struct.unpack_from("<I", d, opt + 16)[0]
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
                        nm = "#%d" % (v & 0xffff)
                    else:
                        no = self.rva2off(v) + 2
                        nm = self.d[no:self.d.find(b"\0", no)].decode("latin1")
                    out[slot] = "%s!%s" % (dll, nm)
                    slot += 4
                o += 20
        return out

    def strings(self):
        """VA -> text for ASCII/UTF-16LE strings in .rdata/.data raw."""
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

    def vtable_groups(self):
        """Runs of >=3 consecutive .text pointers in .rdata/.data."""
        groups = []
        for s in self.secs:
            if s["name"] not in (".rdata", ".data"):
                continue
            raw = self.d[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            vals = struct.unpack("<%dI" % (len(raw) // 4),
                                 raw[:len(raw) // 4 * 4])
            run = []
            for v in vals + (0,):
                if self.text_lo <= v < self.text_hi:
                    run.append(v)
                else:
                    if len(run) >= 3:
                        groups.append(run)
                    run = []
        return groups

# ------------------------------------------------------------ taxonomy --
# (area, weight, regex) applied to referenced string text, lower-cased.
# Specific prefixes/extensions weigh most; generic words weigh least.
# Order matters only for tie-breaking in reporting rule names.
RULES = [
    # Word boundaries everywhere: substring matches caused measured
    # false positives ("ping" in overlapping, "window" in zlib text,
    # "register" in ConstantRegisterVariable, "makin" in making).
    ("renderer", 5, r"^r_|^tr_|\bdirect3d\b|\bd3d9\b|metamaterial|pixel ?shader|vertex ?shader|\blightmap|\brenderer\b|\bshader\b|\btexture\b|skybox|cubemap|\bspecular\b|fresnel|\.xmat\b|\.mte\b|postfx|\bbloom\b|shadowmap|multisample|antialias|anisotrop|first_person_fov|\bviewmodel\b|\bdecal\b|renderer[\\/]"),
    ("ui_menu", 5, r"^ui_|\bmenu\b|mainmenu|\bwidget|\bbutton\b|checkbox|pulldown|scoreboard|\bhud\b|crosshair|\bcompass\b|\.urc\b|\bcursor\b|shell_mainmenu|uimenu|uiwidget"),
    ("audio", 5, r"^s_|\bsound\b|\bsounds\b|\baudio\b|\bmiles\b|mss32|\beax\b|ubersound|soundtrack|\.mus\b|\.mp3\b|\.wav\b|\bmusic\b|\bradio\b|ambience|ambient|\bfootstep|reverb|\bspeaker\b|announcer|direct ?sound"),
    ("granny_animation", 5, r"\bgranny\b|\.gr2\b|\.hag\b|\banimation\b|\bskeleton\b|track ?mask|lip ?sync|skinning|skeletor|\btiki\b|xgranny|viewhag"),
    ("physics_havok", 5, r"\bhavok\b|\bhavoc\b|\bragdoll\b|\bphysics\b|^hk[A-Z]|\bhk[A-Z]|rigid ?body|hkWorld|me2physics"),
    ("net_online", 5, r"gamespy|\bfesl\b|punkbuster|master ?server|\bbuddy\b|server ?browser|instant ?action|\benlist\b|stat ?track|\blogin\b|ea member|^net_|\bpacket\b|\bsocket\b|ip connect|gamebrowser|palantir"),
    ("bink_video", 6, r"\bbink\b|\.bik\b"),
    ("input_platform", 4, r"dinput|directinput|\bjoystick\b|\bkeyboard\b|\bmouse\b|key ?bind|\bclipboard\b|\bgamepad\b|\bin_midi\b"),
    ("filesystem", 5, r"\.rez\b|\.pk3\b|\bfilesystem\b|\barchive\b|search ?path|basepath|homepath|fs_[a-z]|couldn'?t open|failed to open"),
    ("script", 5, r"morpheus|\bscript\b|\.scr\b|scriptthread|gamescript|scriptclass|scriptorigin"),
    ("world_bsp_terrain", 5, r"\.bsp\b|\.ter\b|\.wld\b|\.lum\b|\bterrain\b|worldspawn|\bbrush\b|worlddb|antiportal|globallight|\bocean\b"),
    ("weapons_combat", 5, r"\bweapon\b|\bweapons\b|garand|thompson|\brifle\b|\bpistol\b|\bgrenade\b|\bammo\b|\bbullet\b|\bmelee\b|bayonet|\bmortar\b|flamethrower|\bsniper\b|\breload\b|projectile|weapon::"),
    ("npc_ai", 5, r"\bnpc\b|\bactor\b|\benemy\b|\bsquad\b|pathfind|\bnavigation\b|ai_|corpsman|\bmedic\b|\bpatrol\b|\bwaypoint\b|takecover"),
    ("player_movement", 5, r"\bpmove\b|\bcrouch\b|\bprone\b|\bsprint\b|\bstamina\b|view ?kick|player_mp|playerstart"),
    ("mp_game", 5, r"\bmultiplayer\b|\binvasion\b|\bdeathmatch\b|team ?death|free ?for ?all|\brespawn\b|gametype|^dm_|^mp_|\bsnapshot\b|towobjective"),
    ("sp_campaign", 5, r"\bcampaign\b|single ?player|pearl ?harbor|guadalcanal|\btarawa\b|save ?game|load ?game|hero ?moment|\bcutscene\b|\bcinematic\b|campaigncomplete"),
    ("profile_medals", 5, r"\bmedal\b|\bmedals\b|\bprofile\b|call ?sign|describemedal|getprofile"),
    ("config_console", 4, r"\bcvar\b|\bconsole\b|\.cfg\b|cmd_addcommand|setcvar|miniconsole"),
    ("compression_image", 5, r"\bzlib\b|libpng|\.png\b|\bjpeg\b|\.jpg\b|\.dds\b|\bdxt\b|\binflate\b|\bdeflate\b|crc32|oodle|lzss|unknown compression|incorrect header check"),
    ("crt_stl", 4, r"std::|bad_alloc|type_info|_purecall|invalid parameter|msvcr|__cdecl|runtime error"),
    ("memory_system", 3, r"out of memory|z_tagmalloc|z_malloc|\bhunk\b|failed on allocation"),
    ("math", 3, r"\bquaternion\b|\bmatrix\b.*\b(normalize|multiply|inverse)"),
]
COMPILED = [(a, w, re.compile(p, re.I)) for a, w, p in RULES]
AREAS = [a for a, _, _ in RULES]

IMPORT_AREA = [
    ("mohpa_hag.dll", "granny_animation", 6),
    ("d3d9.dll", "renderer", 6),
    ("binkw32.dll", "bink_video", 6),
    ("wsock32.dll", "net_online", 5),
    ("ws2_32.dll", "net_online", 5),
    ("tapi32.dll", "net_online", 4),
    ("netapi32.dll", "net_online", 4),
    ("gdi32.dll", "ui_menu", 3),
    ("advapi32.dll", "config_console", 3),
    ("shell32.dll", "input_platform", 2),
    ("shfolder.dll", "filesystem", 3),
    ("psapi.dll", "memory_system", 3),
]
# winmm/user32/kernel32 are ambiguous: area by function name.
IMPORT_NAME_RULES = [
    (r"joy|midi", "input_platform", 4),
    (r"time|timer|tick|performancecounter", "memory_system", 1),
    (r"cursor|key|mouse|clipboard|focus|capture", "input_platform", 4),
    (r"window|message|paint|dc\b|icon|class|menu|display|monitor|rect", "ui_menu", 3),
    (r"file|directory|path|findfirst|findnext|volume|drive", "filesystem", 4),
    (r"heap|virtual|globalalloc|globalfree|memory", "memory_system", 3),
    (r"thread|mutex|event|critical|semaphore|wait", "memory_system", 2),
    (r"loadlibrary|getprocaddress|module", "config_console", 2),
    (r"registry|reg|username", "config_console", 3),
    (r"console|stdhandle", "config_console", 3),
    (r"process|exit|terminate|sleep|error|debug", "memory_system", 1),
    (r"locale|codepage|stringtype|multibyte|widechar|compare|string|char", "crt_stl", 3),
    (r"resource|lockresource|sizeofresource", "filesystem", 2),
    (r"mapped|filemapping|mapview", "filesystem", 3),
    (r"environment|commandline|startup|systeminfo|version|computer|temp", "config_console", 2),
]
IMPORT_NAME_COMPILED = [(re.compile(p, re.I), a, w)
                        for p, a, w in IMPORT_NAME_RULES]

def import_vote(name):
    dll, _, fn = name.partition("!")
    for d, a, w in IMPORT_AREA:
        if dll.lower() == d:
            return a, w
    for rx, a, w in IMPORT_NAME_COMPILED:
        if rx.search(fn):
            return a, w
    return None


PREFIX_AREA = [
    (r"^cg_", "client_game"), (r"^cl_", "client_game"),
    (r"^sv_", "game_server"), (r"^g_", "game_server"),
    (r"^bg_", "player_movement"), (r"^cm_", "world_bsp_terrain"),
    (r"^snd_", "audio"), (r"^hag_", "granny_animation"),
    (r"^tiki_", "granny_animation"), (r"^cam_", "player_movement"),
    (r"^hud_", "ui_menu"), (r"^info_", "world_bsp_terrain"),
    (r"^func_", "world_bsp_terrain"), (r"^trigger_", "world_bsp_terrain"),
    (r"^hk", "physics_havok"), (r"^ia_", "net_online"),
    (r"^com_", "config_console"), (r"^fs_", "filesystem"),
    (r"^in_", "input_platform"), (r"^ai_", "npc_ai"),
    (r"^scr_", "script"), (r"^net_", "net_online"),
]
PREFIX_COMPILED = [(re.compile(p), a) for p, a in PREFIX_AREA]
# CamelCase class-name compounds (identifier strings only)
CLASS_AREA = [
    (r"Shader|Geom|Texture|Material|Render|Lightmap|Sky|Water", "renderer"),
    (r"Actor|Squad|PathNode|NavHint|Enemy|Medic|Corpsman", "npc_ai"),
    (r"Vehicle|Steering|Turret", "physics_havok"),
    (r"Trigger|Door|Mover|Brush|Portal|World|Terrain|Entity", "world_bsp_terrain"),
    (r"Ammo|Weapon|Projectile|Grenade|Bullet", "weapons_combat"),
    (r"^UI[A-Z]|Menu|Widget|Button|Label|Slider|Console", "ui_menu"),
    (r"Player", "player_movement"),
    (r"Script|Morpheus", "script"),
    (r"Sound|Audio|Music|Radio", "audio"),
    (r"Granny|Tiki|Skel|Anim|Bone", "granny_animation"),
    (r"Havok|Physics|Ragdoll", "physics_havok"),
    (r"GameSpy|Fesl|Browser|Buddy|Login", "net_online"),
    (r"Objective|Invasion|Deathmatch|Team", "mp_game"),
    (r"Medal|Profile|Stats", "profile_medals"),
    (r"Campaign|Mission|SaveGame|LoadGame", "sp_campaign"),
]
CLASS_COMPILED = [(re.compile(p), a) for p, a in CLASS_AREA]
PATH_AREA = [
    (r"^(textures|shaders|materials)/", "renderer"),
    (r"^(sound|sounds|music)/", "audio"),
    (r"^(models|anim)/", "granny_animation"),
    (r"^(maps|terrain)/", "world_bsp_terrain"),
    (r"^ui/", "ui_menu"),
    (r"^(scripts|global)/", "script"),
    (r"^configs/", "config_console"),
]
PATH_COMPILED = [(re.compile(p), a) for p, a in PATH_AREA]
STL_STRINGS = re.compile(
    r"invalid (map/set|vector|string|list).*iterator|"
    r"(vector|string|list)<T> too long|bad allocation|"
    r"invalid string position|map/set<T> iterator", re.I)

def string_votes(text):
    """Yield (area, weight) for a referenced string. Capped per string."""
    low = text.lower()
    out = []
    if STL_STRINGS.search(text):
        out.append(("crt_stl", 6))
    for rx, area in PREFIX_COMPILED:
        if rx.search(low):
            out.append((area, 5))
            break
    for rx, area in PATH_COMPILED:
        if rx.search(low):
            out.append((area, 5))
            break
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_:]{2,}", text):
        for rx, area in CLASS_COMPILED:
            if rx.search(text):
                out.append((area, 4))
                break
    for area, w, rx in COMPILED:
        if rx.search(low):
            # exact identifier-like strings (cvars/paths) weigh full;
            # long prose weighs half -- it mentions, not defines.
            ww = w if len(text) <= 48 else max(1, w // 2)
            out.append((area, ww))
    return out

# ------------------------------------------------------------- ledger --
def load_ledger(path, module):
    funcs = []
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            if r["module"] != module:
                continue
            m = dict(re.findall(r"(\w+)=([0-9a-f]+)", r["notes"]))
            funcs.append(dict(
                va=int(r["address"], 16), name=r["name"],
                status=r["status"], evidence=r["evidence"],
                size=int(m.get("size", 0)), core=int(m.get("core", 0)),
                hash=m.get("hash", "")))
    funcs.sort(key=lambda x: x["va"])
    return funcs

def load_hashes(path, module):
    out = Counter()
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            if r["module"] == module:
                m = re.search(r"hash=([0-9a-f]+)", r["notes"])
                if m:
                    out[m.group(1)] += 1
    return out

HEX = re.compile(r"0x[0-9a-f]+")

def scan(pe, funcs):
    """Disassemble each candidate interval; collect xrefs (metadata)."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.skipdata = True
    strings = pe.strings()
    iat = pe.iat_map()
    starts = [f["va"] for f in funcs]
    start_set = set(starts)
    # thunk VA -> import name (from ledger naming)
    thunk_import = {}
    for f in funcs:
        if f["status"] == "thunk" and "!" in f["name"]:
            thunk_import[f["va"]] = f["name"]
    stats = Counter()
    for idx, f in enumerate(funcs):
        end = starts[idx + 1] if idx + 1 < len(starts) else pe.text_hi
        body = pe.code[f["va"] - pe.text_lo:end - pe.text_lo].rstrip(b"\xcc")
        f["head"] = body[:12].hex()
        f["calls"] = set()
        f["str_refs"] = []
        f["imports"] = []
        f["indirect_calls"] = 0
        f["insns"] = 0
        if not body:
            continue
        for ins in md.disasm(body, f["va"]):
            if ins.mnemonic == ".byte":
                stats["skipdata_bytes"] += ins.size
                continue
            f["insns"] += 1
            ops = ins.op_str
            if ins.mnemonic == "call":
                if ops.startswith("0x"):
                    tgt = int(ops, 16)
                    if tgt in thunk_import:
                        f["imports"].append(thunk_import[tgt])
                    elif tgt in start_set:
                        f["calls"].add(tgt)
                else:
                    f["indirect_calls"] += 1
                    for h in HEX.findall(ops):
                        v = int(h, 16)
                        if v in iat:
                            f["imports"].append(iat[v])
                continue
            if ins.mnemonic == "jmp" and ops.startswith("0x"):
                tgt = int(ops, 16)
                if tgt in thunk_import:
                    f["imports"].append(thunk_import[tgt])
                elif tgt in start_set and tgt != f["va"]:
                    f["calls"].add(tgt)  # tail call
                continue
            if "0x" in ops:
                for h in HEX.findall(ops):
                    v = int(h, 16)
                    if v in strings:
                        f["str_refs"].append(v)
                    elif v in iat:
                        f["imports"].append(iat[v])
        stats["insns"] += f["insns"]
    stats["strings_total"] = len(strings)
    stats["strings_referenced"] = len({v for f in funcs for v in f["str_refs"]})
    stats["funcs_with_str_refs"] = sum(1 for f in funcs if f["str_refs"])
    stats["funcs_with_imports"] = sum(1 for f in funcs if f["imports"])
    stats["direct_call_edges"] = sum(len(f["calls"]) for f in funcs)
    return strings, iat, stats


def structural_kind(f, strings):
    """Data-like / thunk candidates that inflate the function count.

    Patterns are byte-shape + reference shape only (metadata):
      import_thunk       ledger thunk (jmp [IAT])
      adjustor_thunk     mov ecx,imm32 / lea ecx,[ebp-x] ; jmp target
                         (core <=12, single tail jump, no strings)
      event_definition   core 40/46, >=2 strings, exactly 2 calls --
                         Morpheus event registration stubs; the strings
                         describe the event, they are not game logic
      class_name_getter  core 6/15, one identifier string, no calls
      function           everything else
    """
    if f["status"] == "thunk":
        return "import_thunk"
    head = bytes.fromhex(f.get("head", ""))
    nstr = len(set(f["str_refs"]))
    if (f["core"] in (40, 46) and nstr >= 2 and len(f["calls"]) == 2
            and not f["imports"]):
        return "event_definition"
    if f["core"] in (6, 15) and nstr == 1 and not f["calls"]:
        text = strings[f["str_refs"][0]]
        if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_:]{2,}", text):
            return "class_name_getter"
    if (f["core"] <= 30 and nstr == 0 and len(f["calls"]) == 1
            and head[:2] in (b"\x8b\x4d", b"\x8b\x45", b"\x8d\x4d")):
        # mov/lea ecx,[ebp-x] then jump/call: EH cleanup funclet
        return "eh_funclet"
    if f["core"] <= 12 and nstr == 0 and len(f["calls"]) == 1:
        if head[:1] == b"\xb9" or head[:2] == b"\x8d\x4d" or head[:1] in (b"\xe9", b"\xeb"):
            return "adjustor_thunk"
    return "function"

def direct_scores(funcs, strings):
    for f in funcs:
        score = Counter()
        rules = Counter()
        seen_str = set()
        for va in f["str_refs"]:
            if va in seen_str:
                continue
            seen_str.add(va)
            for area, w in string_votes(strings[va]):
                score[area] += w
                rules[area] += 1
        for name in set(f["imports"]):
            v = import_vote(name)
            if v:
                score[v[0]] += v[1]
                rules[v[0]] += 1
        f["direct_score"] = score
        f["direct_rules"] = rules

def pick(score, min_score=4, min_margin=2):
    if not score:
        return None, 0, 0
    ranked = score.most_common()
    top, topv = ranked[0]
    second = ranked[1][1] if len(ranked) > 1 else 0
    if topv >= min_score and topv - second >= min_margin:
        return top, topv, second
    return None, topv, second

def propagate(funcs, seeds, rounds=6, decay=0.55):
    """Label propagation on call graph (both directions).

    seeds: va -> area (trusted). Returns va -> (area, strength, hops).
    A node is labelled only if its best area beats the runner-up by
    >=35% and absolute strength clears a floor that rises with hops.
    """
    by_va = {f["va"]: f for f in funcs}
    callers = defaultdict(set)
    for f in funcs:
        for t in f["calls"]:
            callers[t].add(f["va"])
    # degree damping: hubs (allocators, string helpers) spread little
    degree = {f["va"]: len(f["calls"]) + len(callers[f["va"]])
              for f in funcs}
    label = dict(seeds)
    strength = {va: 1.0 for va in seeds}
    hops = {va: 0 for va in seeds}
    frontier = set(seeds)
    for rnd in range(1, rounds + 1):
        votes = defaultdict(Counter)
        for va in frontier:
            area = label[va]
            w = strength[va] * decay / math.sqrt(1 + degree[va] / 8.0)
            for nb in by_va[va]["calls"] | callers[va]:
                if nb not in label:
                    votes[nb][area] += w
        new = {}
        floor = 0.06 * (decay ** (rnd - 1))
        for va, c in votes.items():
            ranked = c.most_common()
            top, topv = ranked[0]
            second = ranked[1][1] if len(ranked) > 1 else 0.0
            if topv >= floor and topv >= second * 1.35 + 0.01:
                new[va] = (top, min(topv, 1.0))
        if not new:
            break
        for va, (area, s) in new.items():
            label[va] = area
            strength[va] = s
            hops[va] = rnd
        frontier = set(new)
    return {va: (label[va], strength[va], hops[va]) for va in label}

def validate_propagation(funcs, direct, holdout_mod=5):
    """Mask every Nth direct label, propagate, measure recovery."""
    vas = sorted(direct)
    held = {va for i, va in enumerate(vas) if i % holdout_mod == 0}
    seeds = {va: a for va, a in direct.items() if va not in held}
    got = propagate(funcs, seeds)
    recovered = [va for va in held if va in got and got[va][2] > 0]
    correct = [va for va in recovered if got[va][0] == direct[va]]
    by_hop = {}
    for h in sorted({got[va][2] for va in recovered}):
        sub = [va for va in recovered if got[va][2] == h]
        by_hop[h] = dict(n=len(sub),
                         correct=sum(1 for va in sub
                                     if got[va][0] == direct[va]))
    return dict(held_out=len(held), recovered=len(recovered),
                correct=len(correct),
                precision=(len(correct) / len(recovered)) if recovered else None,
                coverage_of_held=(len(recovered) / len(held)) if held else None,
                by_hop=by_hop)


def holdout_validate(direct, predict_fn, holdout_mod=5):
    """Mask every Nth direct label; predict; measure precision/coverage.
    predict_fn(seed_map) -> {va: (area, ...)} for unseeded vas."""
    vas = sorted(direct)
    held = {va for i, va in enumerate(vas) if i % holdout_mod == 0}
    seeds = {va: a for va, a in direct.items() if va not in held}
    pred = predict_fn(seeds)
    rec = [va for va in held if va in pred]
    cor = [va for va in rec if pred[va][0] == direct[va]]
    return dict(held_out=len(held), recovered=len(rec), correct=len(cor),
                precision=(len(cor) / len(rec)) if rec else None,
                coverage_of_held=(len(rec) / len(held)) if held else None)

def source_tokens(root):
    toks = set()
    if not root or not os.path.isdir(root):
        return toks
    for dirpath, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in ("thirdparty", "curl")]
        for fn in files:
            if fn.rsplit(".", 1)[-1].lower() in ("c", "h", "cpp", "hpp", "cc"):
                try:
                    txt = open(os.path.join(dirpath, fn),
                               errors="ignore").read()
                except OSError:
                    continue
                toks.update(t.lower() for t in
                            re.findall(r"[A-Za-z_][A-Za-z0-9_]{5,}", txt))
    return toks

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--server")
    ap.add_argument("--ledger", required=True)
    ap.add_argument("--module", default="mohpa.exe")
    ap.add_argument("--server-module", default="mohpa_server.exe")
    ap.add_argument("--source-root")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()
    os.makedirs(args.out_dir, exist_ok=True)

    pe = PE(args.exe)
    funcs = load_ledger(args.ledger, args.module)
    server_hashes = (load_hashes(args.ledger, args.server_module)
                     if args.server else Counter())
    strings, iat, stats = scan(pe, funcs)
    direct_scores(funcs, strings)
    by_va = {f["va"]: f for f in funcs}

    # --- structural kind + tier 1: direct evidence
    for f in funcs:
        f["kind"] = structural_kind(f, strings)
        area, top, second = pick(f["direct_score"])
        f["topic_area"] = area  # for event/class stubs: what they name
        f["area"] = area if f["kind"] == "function" else None
        f["tier"] = "direct" if f["area"] else None
        f["confidence"] = (round(top / (top + second + 2), 3)
                           if f["area"] else 0.0)
        f["evidence_detail"] = (
            "kind=%s score=%d runner_up=%d str_refs=%d imports=%d" %
            (f["kind"], top, second, len(set(f["str_refs"])),
             len(set(f["imports"]))))

    by_hash = defaultdict(list)
    for f in funcs:
        if f["hash"]:
            by_hash[f["hash"]].append(f)
    # NOTE: identical normalized hashes are NOT pooled for area.
    # The hash masks absolute addresses, so template instantiations
    # referencing different strings/data share a hash (measured groups
    # of 1,188 / 1,316). Pooling labelled thousands of stubs with the
    # topic of one member. Hash is kept as a duplicate flag only.

    seeds = {f["va"]: f["area"] for f in funcs
             if f["tier"] == "direct" and f["area"]}

    # --- tier 2: vtable siblings (validated, unanimous-leaning)
    vgroups = pe.vtable_groups()
    vt_membership = Counter()
    for g in vgroups:
        vt_membership.update(g)
    def vtable_predict(seed_map):
        pred = {}
        for g in vgroups:
            votes = Counter(seed_map[v] for v in g if v in seed_map)
            if sum(votes.values()) >= 2:
                top, topv = votes.most_common(1)[0]
                if topv / sum(votes.values()) >= 0.75:
                    for v in g:
                        if v not in seed_map:
                            pred[v] = (top, topv, sum(votes.values()), len(g))
        return pred
    validation = {}
    validation["vtable"] = holdout_validate(seeds, vtable_predict)
    if (validation["vtable"]["precision"] or 0) >= 0.70:
        for va, (area, agree, labelled, size) in vtable_predict(seeds).items():
            f = by_va.get(va)
            if f and not f["area"] and f["kind"] == "function":
                f["area"] = area
                f["tier"] = "vtable"
                f["confidence"] = round(0.85 * agree / labelled, 3)
                f["evidence_detail"] = (
                    "vtable_size=%d labelled=%d agreeing=%d" %
                    (size, labelled, agree))

    # --- tier 3: address locality (linker TU clustering, validated)
    # VS2003 links object files contiguously; direct anchors within a
    # small window vote with distance decay. Applied only where the
    # held-out precision at that window clears 0.70.
    def locality_predict(seed_map, window=2048):
        vas = sorted(seed_map)
        pred = {}
        for f in funcs:
            va = f["va"]
            if va in seed_map or f["kind"] != "function":
                continue
            i = bisect.bisect_left(vas, va - window)
            votes = Counter()
            while i < len(vas) and vas[i] <= va + window:
                if vas[i] != va:
                    votes[seed_map[vas[i]]] += 1.0 / (1 + abs(vas[i] - va) / 128.0)
                i += 1
            if votes:
                ranked = votes.most_common()
                top, topv = ranked[0]
                second = ranked[1][1] if len(ranked) > 1 else 0.0
                if topv >= 0.5 and topv >= second * 2.0:
                    pred[va] = (top, topv, second)
        return pred
    validation["locality_2048"] = holdout_validate(
        seeds, lambda sm: {k: (v[0],) for k, v in locality_predict(sm).items()})
    if (validation["locality_2048"]["precision"] or 0) >= 0.70:
        for va, (area, topv, second) in locality_predict(seeds).items():
            f = by_va[va]
            if not f["area"]:
                f["area"] = area
                f["tier"] = "locality"
                f["confidence"] = round(min(0.9, topv / (topv + second + 0.5)), 3)
                f["evidence_detail"] = (
                    "locality_window=2048 vote=%.2f runner_up=%.2f" %
                    (topv, second))

    # --- tier 4: call-neighbour vote (validated; NOT iterative flood)
    # Iterative label propagation labelled 17k functions at ~70%
    # held-out precision -- too aggressive for systematically
    # string-less unknowns.  One-step vote: >=2 labelled call
    # neighbours (either direction) agreeing with margin >=2.
    callers = defaultdict(set)
    for f in funcs:
        for t in f["calls"]:
            callers[t].add(f["va"])
    def neighbour_predict(seed_map):
        pred = {}
        for f in funcs:
            va = f["va"]
            if va in seed_map or f["kind"] != "function":
                continue
            votes = Counter(seed_map[n] for n in
                            (set(f["calls"]) | callers[va]) if n in seed_map)
            if votes:
                ranked = votes.most_common()
                top, topv = ranked[0]
                second = ranked[1][1] if len(ranked) > 1 else 0
                if topv >= 2 and topv - second >= 2:
                    pred[va] = (top, topv, second)
        return pred
    validation["call_neighbour"] = holdout_validate(
        seeds, lambda sm: {k: (v[0],) for k, v in neighbour_predict(sm).items()})
    validation["call_graph_iterative_measured_not_applied"] = \
        validate_propagation(funcs, seeds)
    max_hop = 0
    if (validation["call_neighbour"]["precision"] or 0) >= 0.70:
        expanded = {f["va"]: f["area"] for f in funcs if f["area"]}
        for va, (area, topv, second) in neighbour_predict(expanded).items():
            f = by_va[va]
            if not f["area"]:
                f["area"] = area
                f["tier"] = "propagated"
                f["confidence"] = round(0.85 * topv / (topv + second + 1), 3)
                f["evidence_detail"] = (
                    "call_neighbours_agreeing=%d runner_up=%d" %
                    (topv, second))

    # --- annotations: shared/client-only, absorbed candidate, disposition
    toks = source_tokens(args.source_root)
    for f in funcs:
        f["in_server"] = bool(server_hashes.get(f["hash"]))
        f["hash_group_size"] = len(by_hash.get(f["hash"], []))
        f["vtable_slots"] = vt_membership.get(f["va"], 0)
        ref_toks = set()
        for va in set(f["str_refs"]):
            ref_toks.update(t.lower() for t in
                            re.findall(r"[A-Za-z_][A-Za-z0-9_]{5,}",
                                       strings[va]))
        f["str_tokens"] = len(ref_toks)
        f["str_tokens_in_source"] = len(ref_toks & toks) if toks else 0
        f["absorbed_candidate"] = bool(
            toks and ref_toks and
            f["str_tokens_in_source"] / len(ref_toks) >= 0.8)
        area = f["area"] or "unknown"
        if f["kind"] != "function":
            f["disposition"] = f["kind"]
        elif area == "sp_campaign":
            f["disposition"] = "sp_skip_candidate"
        elif area in ("bink_video", "physics_havok", "granny_animation",
                      "net_online"):
            f["disposition"] = "middleware_replace_or_strip"
        elif area == "crt_stl":
            f["disposition"] = "library_not_game_code"
        elif f["absorbed_candidate"]:
            f["disposition"] = "absorbed_candidate"
        elif area != "unknown":
            f["disposition"] = "reimplement_or_diff"
        else:
            f["disposition"] = "unknown"

    # --- outputs
    rows_path = os.path.join(args.out_dir, "functions_classified.csv")
    with open(rows_path, "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["module", "address", "name", "status", "evidence",
                    "core_bytes", "hash", "kind", "area", "topic_area",
                    "tier", "confidence",
                    "evidence_detail", "in_server_hash", "hash_group_size",
                    "vtable_slots", "direct_calls", "str_refs", "imports",
                    "str_tokens", "str_tokens_in_source",
                    "absorbed_candidate", "disposition"])
        for f in funcs:
            w.writerow([args.module, "0x%08x" % f["va"], f["name"],
                        f["status"], f["evidence"], f["core"], f["hash"],
                        f["kind"], f["area"] or "unknown",
                        f["topic_area"] or "", f["tier"] or "unknown",
                        f["confidence"], f["evidence_detail"],
                        int(f["in_server"]), f["hash_group_size"],
                        f["vtable_slots"], len(f["calls"]),
                        len(set(f["str_refs"])), len(set(f["imports"])),
                        f["str_tokens"], f["str_tokens_in_source"],
                        int(f["absorbed_candidate"]), f["disposition"]])

    total = len(funcs)
    total_core = sum(f["core"] for f in funcs)
    def agg(keyfn):
        out = {}
        for f in funcs:
            k = keyfn(f)
            d = out.setdefault(k, dict(functions=0, core_bytes=0,
                                       direct=0, vtable=0, locality=0,
                                       propagated=0, unknown=0,
                                       in_server=0, client_only=0,
                                       absorbed_candidate=0, tiny_le16=0))
            d["functions"] += 1
            d["core_bytes"] += f["core"]
            d[f["tier"] or "unknown"] += 1
            d["in_server" if f["in_server"] else "client_only"] += 1
            d["absorbed_candidate"] += int(f["absorbed_candidate"])
            d["tiny_le16"] += int(f["core"] <= 16)
        for d in out.values():
            d["pct_functions"] = round(100 * d["functions"] / total, 2)
            d["pct_core_bytes"] = round(100 * d["core_bytes"] / total_core, 2)
        return dict(sorted(out.items(), key=lambda kv: -kv[1]["functions"]))

    summary = dict(
        module=args.module, total_functions=total,
        total_core_bytes=total_core, scan=dict(stats),
        unique_hashes=len(by_hash),
        hash_groups_ge2=sum(1 for g in by_hash.values() if len(g) >= 2),
        funcs_in_hash_groups=sum(len(g) for g in by_hash.values()
                                 if len(g) >= 2),
        vtable_groups=len(vgroups),
        vtable_slots=sum(len(g) for g in vgroups),
        vtable_unique_funcs=len(vt_membership),
        propagation_validation=validation,
        propagation_max_hop_applied=max_hop,
        by_area=agg(lambda f: f["area"] or "unknown"),
        by_kind=agg(lambda f: f["kind"]),
        by_topic_area=agg(lambda f: f["topic_area"] or "unknown"),
        by_tier=agg(lambda f: f["tier"] or "unknown"),
        by_disposition=agg(lambda f: f["disposition"]),
        by_evidence=agg(lambda f: f["evidence"].replace("census:", "")),
        client_server=dict(
            in_server=sum(1 for f in funcs if f["in_server"]),
            client_only=sum(1 for f in funcs if not f["in_server"])),
        source_tokens=len(toks),
    )
    with open(os.path.join(args.out_dir, "classification_summary.json"),
              "w") as fh:
        json.dump(summary, fh, indent=1, sort_keys=True)
    print(json.dumps({k: summary[k] for k in
                      ("module", "total_functions", "by_tier",
                       "propagation_validation",
                       "propagation_max_hop_applied", "by_kind",
                       "client_server")},
                     indent=1))
    print("by_area:")
    for a, d in summary["by_area"].items():
        print("  %-22s %6d  %5.2f%% funcs  %5.2f%% core  "
              "direct=%d vt=%d loc=%d prop=%d" %
              (a, d["functions"], d["pct_functions"], d["pct_core_bytes"],
               d["direct"], d["vtable"], d["locality"], d["propagated"]))

if __name__ == "__main__":
    main()
