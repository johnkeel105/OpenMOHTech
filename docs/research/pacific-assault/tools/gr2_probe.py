#!/usr/bin/env python3
"""Throwaway probe for uncompressed format-6 Granny .gr2 files in PA paks.

Local research only (2026-12-13): parses header, sections, relocations,
marshalling table and the in-file type-definition tree, then walks the
root object by member name. Prints counts/names only -- no asset data.

Container facts verified against PA files (see GR2.md "Probe"):
  magic 0..15, header size u32 @16 (= 88 + 44*section_count)
  file info @32: version, total size, crc, section-headers offset (56,
    relative to file info), section count, root-type (section, offset),
    root-object (section, offset), type tag, 4 zero u32s
  section header (44 B): compression, data offset, compressed size,
    decompressed size, alignment, oodle stops x2, relocation offset,
    relocation count, marshalling offset, marshalling count
  relocation (12 B): offset in this section, target section, target offset
  marshalling (16 B): element count, offset in this section,
    type-definition (section, offset)
  type member (32 B): type, name ptr, reference-type ptr, array width,
    4 extra u32s (all zero in probed files); list ends with type 0

Member types seen: 1 Inline, 2 Reference, 3 ReferenceToArray,
4 ArrayOfReferences, 5 VariantReference, 7 ReferenceToVariantArray,
8 String, 9 Transform (68 B), 10 Real32, 12 UInt8, 14 NormalUInt8,
15 Int16, 19 Int32, 20 UInt32. Width 0 means 1.
"""
import re
import struct
import sys
from collections import Counter

import rez

SCALAR_SIZE = {10: 4, 11: 1, 12: 1, 13: 1, 14: 1, 15: 2, 16: 2,
               17: 2, 18: 2, 19: 4, 20: 4, 21: 2}
TYPE_NAME = {0: "End", 1: "Inline", 2: "Reference", 3: "ReferenceToArray",
             4: "ArrayOfReferences", 5: "VariantReference",
             7: "ReferenceToVariantArray", 8: "String", 9: "Transform",
             10: "Real32", 11: "Int8", 12: "UInt8", 13: "BinormalInt8",
             14: "NormalUInt8", 15: "Int16", 16: "UInt16",
             17: "BinormalInt16", 18: "NormalUInt16", 19: "Int32",
             20: "UInt32", 21: "Real16", 22: "EmptyReference"}


class Gr2:
    def __init__(self, data, label):
        self.data = data
        self.label = label
        assert data[:16] == bytes.fromhex(
            "b867b0caf86db10f84728c7e5e19001e"), "magic mismatch"
        self.header_size, = struct.unpack_from("<I", data, 16)
        (self.version, self.total_size, self.crc, self.sections_off,
         self.section_count) = struct.unpack_from("<IIIII", data, 32)
        (self.root_type, self.root_obj) = (
            struct.unpack_from("<II", data, 52),
            struct.unpack_from("<II", data, 60))
        self.tag, = struct.unpack_from("<I", data, 68)
        self.sections = []
        for i in range(self.section_count):
            v = struct.unpack_from("<11I", data, 88 + i * 44)
            self.sections.append(dict(
                comp=v[0], data_off=v[1], csize=v[2], dsize=v[3],
                align=v[4], stops=v[5:7], rel_off=v[7], rel_count=v[8],
                mar_off=v[9], mar_count=v[10]))
        self.reloc = {}
        for i, s in enumerate(self.sections):
            for j in range(s["rel_count"]):
                off, ts, toff = struct.unpack_from(
                    "<III", data, s["rel_off"] + j * 12)
                assert (i, off) not in self.reloc, "duplicate relocation"
                self.reloc[(i, off)] = (ts, toff)
        self.marshalling = []
        for i, s in enumerate(self.sections):
            for j in range(s["mar_count"]):
                cnt, off, ts, toff = struct.unpack_from(
                    "<IIII", data, s["mar_off"] + j * 16)
                self.marshalling.append((i, cnt, off, ts, toff))
        self._type_cache = {}
        self._size_cache = {}

    # --- sanity -------------------------------------------------------
    def check(self):
        problems = []
        if self.total_size != len(self.data):
            problems.append("total_size != file length")
        if self.header_size != 88 + 44 * self.section_count:
            problems.append("header_size != 88+44*sections")
        if 32 + self.sections_off != 88:
            problems.append("section headers not at 88")
        # layout chain: header, then per section relocations,
        # marshalling, data -- contiguous and covering the file
        pos = self.header_size
        for i, s in enumerate(self.sections):
            if s["comp"] != 0:
                problems.append(f"sec{i} compressed (type {s['comp']})")
            if s["csize"] != s["dsize"]:
                problems.append(f"sec{i} csize != dsize")
            if s["rel_off"] != pos:
                problems.append(f"sec{i} rel_off {s['rel_off']} != {pos}")
            pos += s["rel_count"] * 12
            if s["mar_off"] != pos:
                problems.append(f"sec{i} mar_off {s['mar_off']} != {pos}")
            pos += s["mar_count"] * 16
            if s["data_off"] != pos:
                problems.append(f"sec{i} data_off {s['data_off']} != {pos}")
            pos += s["dsize"]
        if pos != len(self.data):
            problems.append(f"layout ends {pos}, file is {len(self.data)}")
        for (sec, off), (ts, toff) in self.reloc.items():
            if off + 4 > self.sections[sec]["dsize"]:
                problems.append(f"reloc src out of bounds sec{sec}+{off}")
                break
            if ts >= self.section_count or \
                    toff > self.sections[ts]["dsize"]:
                problems.append(f"reloc dst out of bounds sec{ts}+{toff}")
                break
        return problems

    # --- primitives ---------------------------------------------------
    def sec_bytes(self, sec):
        s = self.sections[sec]
        return self.data[s["data_off"]:s["data_off"] + s["dsize"]]

    def u32(self, sec, off):
        return struct.unpack_from("<I", self.sec_bytes(sec), off)[0]

    def i32(self, sec, off):
        return struct.unpack_from("<i", self.sec_bytes(sec), off)[0]

    def ptr(self, sec, off):
        """Relocated pointer at (sec,off) -> (tsec,toff) or None."""
        return self.reloc.get((sec, off))

    def cstr(self, target):
        if target is None:
            return None
        sec, off = target
        b = self.sec_bytes(sec)
        return b[off:b.index(b"\0", off)].decode("latin-1")

    # --- type tree ----------------------------------------------------
    def type_members(self, target):
        """[(type, name, ref_target, width)] for a type definition."""
        if target in self._type_cache:
            return self._type_cache[target]
        sec, off = target
        members = []
        while True:
            mtype, _name_ptr, _ref_ptr, width = struct.unpack_from(
                "<IIII", self.sec_bytes(sec), off)
            if mtype == 0:
                break
            name = self.cstr(self.ptr(sec, off + 4))
            ref = self.ptr(sec, off + 8)
            members.append((mtype, name, ref, width))
            off += 32
            assert len(members) < 10000
        self._type_cache[target] = members
        return members

    def member_size_align(self, mtype, ref, width):
        w = width or 1
        if mtype == 1:
            return self.type_size(ref), 4
        if mtype in (2, 8, 22):
            return 4, 4
        if mtype in (3, 4, 5):
            return 8, 4
        if mtype == 7:
            return 12, 4
        if mtype == 9:
            return 68, 4
        if mtype in SCALAR_SIZE:
            sz = SCALAR_SIZE[mtype]
            return sz * w, min(sz, 4)
        raise ValueError(f"unknown member type {mtype}")

    def type_size(self, target):
        if target in self._size_cache:
            return self._size_cache[target]
        off = 0
        for mtype, _name, ref, width in self.type_members(target):
            size, align = self.member_size_align(mtype, ref, width)
            off = (off + align - 1) // align * align + size
        off = (off + 3) // 4 * 4
        self._size_cache[target] = off
        return off

    def member_offsets(self, target):
        """{name: (offset, mtype, ref, width)}"""
        out = {}
        off = 0
        for mtype, name, ref, width in self.type_members(target):
            size, align = self.member_size_align(mtype, ref, width)
            off = (off + align - 1) // align * align
            out[name] = (off, mtype, ref, width)
            off += size
        return out

    # --- generic field readers ---------------------------------------
    def field(self, type_target, obj, name):
        """(mtype, ref, width, obj_sec, obj_off) for a named member."""
        off, mtype, ref, width = self.member_offsets(type_target)[name]
        return mtype, ref, width, obj[0], obj[1] + off

    def ref_field(self, type_target, obj, name):
        _t, ref, _w, sec, off = self.field(type_target, obj, name)
        return ref, self.ptr(sec, off)

    def string_field(self, type_target, obj, name):
        _t, _r, _w, sec, off = self.field(type_target, obj, name)
        return self.cstr(self.ptr(sec, off))

    def int_field(self, type_target, obj, name):
        _t, _r, _w, sec, off = self.field(type_target, obj, name)
        return self.i32(sec, off)

    def array_refs(self, type_target, obj, name):
        """ArrayOfReferences -> (elem_type, [obj targets])"""
        _t, ref, _w, sec, off = self.field(type_target, obj, name)
        count = self.i32(sec, off)
        arr = self.ptr(sec, off + 4)
        if count == 0:
            assert arr is None, f"{name}: count 0 but pointer set"
            return ref, []
        return ref, [self.ptr(arr[0], arr[1] + i * 4)
                     for i in range(count)]

    def array_inline(self, type_target, obj, name):
        """ReferenceToArray -> (elem_type, count, first_elem target)"""
        _t, ref, _w, sec, off = self.field(type_target, obj, name)
        count = self.i32(sec, off)
        return ref, count, self.ptr(sec, off + 4)

    def variant(self, type_target, obj, name):
        """VariantReference -> (variant_type, obj target) or (None,None)"""
        _t, _r, _w, sec, off = self.field(type_target, obj, name)
        return self.ptr(sec, off), self.ptr(sec, off + 4)

    def variant_array(self, type_target, obj, name):
        """ReferenceToVariantArray -> (count, elem_type, first target).
        Stored order is (type ptr, count, obj ptr) -- verified: skybox
        VertexDatas hold 4 vertices of 60 B each."""
        _t, _r, _w, sec, off = self.field(type_target, obj, name)
        return (self.i32(sec, off + 4), self.ptr(sec, off),
                self.ptr(sec, off + 8))


def describe_extended(gr2, type_target, obj, where, out):
    if "ExtendedData" not in gr2.member_offsets(type_target):
        out.append(f"  ExtendedData[{where}]: no such member")
        return
    vtype, vobj = gr2.variant(type_target, obj, "ExtendedData")
    if vtype is None:
        out.append(f"  ExtendedData[{where}]: null")
        return
    members = gr2.type_members(vtype)
    desc = ", ".join(
        f"{name}:{TYPE_NAME.get(t, t)}" for t, name, _r, _w in members)
    out.append(f"  ExtendedData[{where}]: type sec{vtype[0]}+{vtype[1]}"
               f" obj sec{vobj[0]}+{vobj[1]} members=[{desc}]")
    for t, name, _r, _w in members:
        if t == 8:  # String
            s = gr2.string_field(vtype, vobj, name) or ""
            classes = Counter(re.findall(r'class="([^"]+)"', s))
            textures = re.findall(
                r'name_texture"[^>]*>"([^"]+)"', s)
            materials = re.findall(
                r'name_material"[^>]*>"([^"]+)"', s)
            props = Counter(re.findall(r'PROP name="([^"]+)"', s))
            out.append(f"    {name}: {len(s)} chars; "
                       f"XML classes={dict(classes)}")
            out.append(f"    XML props: {dict(props)}")
            if textures:
                exts = Counter(t.rsplit(".", 1)[-1].lower()
                               for t in textures)
                out.append(f"    name_texture: {len(textures)} values, "
                           f"{len(set(textures))} unique, exts "
                           f"{dict(exts)}, first {textures[:6]}")
            if materials:
                out.append(f"    name_material: {len(materials)} "
                           f"values, unique {sorted(set(materials))[:8]}")
        elif t in SCALAR_SIZE:
            out.append(f"    {name} = "
                       f"{gr2.int_field(vtype, vobj, name)}")


def probe(gr2):
    out = []
    out.append(f"== {gr2.label} ({len(gr2.data)} B) format "
               f"{gr2.version}, {gr2.section_count} sections, "
               f"tag {gr2.tag:#010x}, root type "
               f"sec{gr2.root_type[0]}+{gr2.root_type[1]}, root obj "
               f"sec{gr2.root_obj[0]}+{gr2.root_obj[1]}")
    problems = gr2.check()
    out.append(f"  sanity: {'OK' if not problems else problems}")
    out.append("  sections: " + "; ".join(
        f"sec{i} comp{s['comp']} data {s['dsize']}B "
        f"rel {s['rel_count']} mar {s['mar_count']}"
        for i, s in enumerate(gr2.sections)))
    if gr2.marshalling:
        out.append("  marshalling: " + "; ".join(
            f"sec{sec}+{off} x{cnt} type sec{ts}+{toff} "
            f"members={[n for _t, n, _r, _w in gr2.type_members((ts, toff))]}"
            for sec, cnt, off, ts, toff in gr2.marshalling))

    root_t, root = gr2.root_type, gr2.root_obj
    for info_name in ("ArtToolInfo", "ExporterInfo"):
        itype, iobj = gr2.ref_field(root_t, root, info_name)
        fields = {}
        for t, name, _r, w in gr2.type_members(itype):
            if t == 8:
                fields[name] = gr2.string_field(itype, iobj, name)
            elif t == 10:
                _t, _r2, _w2, sec, off = gr2.field(itype, iobj, name)
                fields[name] = struct.unpack_from(
                    f"<{w or 1}f", gr2.sec_bytes(sec), off)
            elif t in SCALAR_SIZE:
                fields[name] = gr2.int_field(itype, iobj, name)
        out.append(f"  {info_name}: {fields}")
    out.append(f"  FromFileName: "
               f"{gr2.string_field(root_t, root, 'FromFileName')!r}")

    counts = {}
    arrays = {}
    for name in ("Textures", "Materials", "Skeletons", "VertexDatas",
                 "TriTopologies", "Meshes", "Models", "TrackGroups",
                 "Animations"):
        etype, objs = gr2.array_refs(root_t, root, name)
        counts[name] = len(objs)
        arrays[name] = (etype, objs)
    out.append(f"  root counts: {counts}")

    # Textures / Materials detail
    ttype, tobjs = arrays["Textures"]
    for tobj in tobjs:
        out.append("  Texture: " + ", ".join(
            f"{n}={gr2.string_field(ttype, tobj, n)!r}"
            if t == 8 else f"{n}={gr2.int_field(ttype, tobj, n)}"
            for t, n, _r, _w in gr2.type_members(ttype)
            if t == 8 or t in SCALAR_SIZE))
    mtype, mobjs = arrays["Materials"]
    for mobj in mobjs:
        maps_t, maps_n, _ = gr2.array_inline(mtype, mobj, "Maps")
        _tt, tex_obj = gr2.ref_field(mtype, mobj, "Texture")
        out.append(f"  Material Name="
                   f"{gr2.string_field(mtype, mobj, 'Name')!r} "
                   f"Maps={maps_n} Texture={tex_obj}")
        describe_extended(gr2, mtype, mobj, "Material", out)

    # VertexDatas: counts, computed vertex size (= stride; no Stride
    # member in 2.4), member names
    vtype, vobjs = arrays["VertexDatas"]
    formats = Counter()
    total_verts = 0
    for vobj in vobjs:
        nverts, elem_t, first = gr2.variant_array(vtype, vobj, "Vertices")
        members = tuple(
            f"{n}:{TYPE_NAME.get(t, t)}"
            + (f"x{w}" if w and w != 1 else "")
            for t, n, _r, w in gr2.type_members(elem_t))
        formats[(members, gr2.type_size(elem_t))] += 1
        total_verts += nverts
    out.append(f"  VertexDatas: {len(vobjs)} datas, {total_verts} "
               f"vertices total")
    for (members, vsize), n in formats.most_common():
        out.append(f"    x{n} vertex format ({vsize} B): "
                   f"{', '.join(members)}")

    # TriTopologies: index counts, group sums, index range check
    ttype2, tobjs2 = arrays["TriTopologies"]
    total_tris = 0
    idx_kinds = Counter()
    topo_problems = []
    for i, tobj in enumerate(tobjs2):
        nverts, _et, _f = gr2.variant_array(vtype, vobjs[i], "Vertices") \
            if i < len(vobjs) else (None, None, None)
        for arr_name, fmt in (("Indices", "i"), ("Indices16", "h")):
            _et2, n, first = gr2.array_inline(ttype2, tobj, arr_name)
            if n:
                idx_kinds[arr_name] += 1
                total_tris += n // 3
                idx = struct.unpack_from(
                    f"<{n}{fmt}", gr2.sec_bytes(first[0]), first[1])
                if min(idx) < 0 or (nverts is not None
                                    and max(idx) >= nverts):
                    topo_problems.append(f"topology {i} index range")
        gt, groups_n, gf = gr2.array_inline(ttype2, tobj, "Groups")
        gsum = sum(gr2.int_field(
            gt, (gf[0], gf[1] + j * gr2.type_size(gt)), "TriCount")
            for j in range(groups_n)) if groups_n else 0
        _et3, nidx, _f3 = gr2.array_inline(ttype2, tobj, "Indices")
        _et4, nidx16, _f4 = gr2.array_inline(ttype2, tobj, "Indices16")
        if gsum != (nidx + nidx16) // 3:
            topo_problems.append(f"topology {i} group sum {gsum}")
    out.append(f"  TriTopologies: {len(tobjs2)} topologies, "
               f"{total_tris} triangles total, index arrays "
               f"{dict(idx_kinds)}, problems={topo_problems or 'none'}")

    # Meshes / Models / Skeletons
    meshtype, meshobjs = arrays["Meshes"]
    mesh_names = [gr2.string_field(meshtype, m, "Name")
                  for m in meshobjs]
    mat_bind = []
    bone_bind = []
    for m in meshobjs:
        _t, n, _f = gr2.array_inline(meshtype, m, "MaterialBindings")
        mat_bind.append(n)
        _t, n, _f = gr2.array_inline(meshtype, m, "BoneBindings")
        bone_bind.append(n)
    out.append(f"  Meshes: {len(meshobjs)}, names[:8]={mesh_names[:8]}, "
               f"MaterialBindings per mesh {Counter(mat_bind)}, "
               f"BoneBindings per mesh {Counter(bone_bind)}")
    if meshobjs:
        describe_extended(gr2, meshtype, meshobjs[0], "Mesh[0]", out)

    modtype, modobjs = arrays["Models"]
    for mobj in modobjs:
        _st, skel = gr2.ref_field(modtype, mobj, "Skeleton")
        _t, mb_n, _f = gr2.array_inline(modtype, mobj, "MeshBindings")
        out.append(f"  Model Name="
                   f"{gr2.string_field(modtype, mobj, 'Name')!r} "
                   f"MeshBindings={mb_n} skeleton="
                   f"{'sec%d+%d' % skel if skel else None}")
        describe_extended(gr2, modtype, mobj, "Model", out)

    skeltype, skelobjs = arrays["Skeletons"]
    for sobj in skelobjs:
        bonetype, bones_n, bones_first = gr2.array_inline(
            skeltype, sobj, "Bones")
        bone_names = []
        for i in range(bones_n):
            bobj = (bones_first[0],
                    bones_first[1] + i * gr2.type_size(bonetype))
            bone_names.append(gr2.string_field(bonetype, bobj, "Name"))
            vtype_b, _vobj_b = gr2.variant(bonetype, bobj, "ExtendedData")
            if vtype_b is not None:
                describe_extended(gr2, bonetype, bobj,
                                  f"Bone {bone_names[-1]!r}", out)
        out.append(f"  Skeleton Name="
                   f"{gr2.string_field(skeltype, sobj, 'Name')!r} "
                   f"Bones={bones_n} {bone_names[:8]}")

    # Mesh ExtendedData non-null count (Mesh[0] described above)
    ext_nonnull = sum(
        1 for m in meshobjs
        if gr2.variant(meshtype, m, "ExtendedData")[0] is not None)
    out.append(f"  Mesh ExtendedData non-null: {ext_nonnull}/"
               f"{len(meshobjs)}")
    # Mesh name pattern census (LOD / collision split)
    patterns = Counter()
    for n in mesh_names:
        if n and "Collision" in n:
            patterns["collision"] += 1
        elif n:
            m = re.search(r"LOD_(\d+)", n)
            patterns[f"LOD_{m.group(1)}" if m else "other"] += 1
    out.append(f"  Mesh name patterns: {dict(patterns)}")

    describe_extended(gr2, root_t, root, "root", out)
    return "\n".join(out)


TARGETS = [
    (1, "models/Shell/Shell_Start/Shell_Tent_Start.gr2"),
    (1, "models/mission5/naturals/trees/tree_bentpalm01.gr2"),
    (1, "models/SkyBoxes/Shell_start_skybox.gr2"),
    (1, "models/Shell/Common/sandbags_hi.gr2"),
]

if __name__ == "__main__":
    targets = TARGETS
    if len(sys.argv) > 1:
        targets = [(1, a) for a in sys.argv[1:]]
    cache = {}
    for pak, name in targets:
        r = cache.setdefault(pak, rez.Rez(f"main/pak{pak}.rez"))
        entry = [e for e in r.entries
                 if e.name.lower() == name.lower()][0]
        print(probe(Gr2(r.extract(entry), f"pak{pak} {entry.name}")))
        print()
