# Granny `.gr2` models — findings, census, and plan

Pacific Assault's models/animation are Granny 3D (RAD Game Tools) `.gr2`
files, described by text `.hag` definitions and loaded by `mohpa_hag.dll`
(pure Granny, 635 `Granny*` exports; see RECON.md). This note records what
public knowledge exists, a full census of PA's `.gr2` corpus, which files
could affect us, and the implementation plan. Ruling (John, 2026-12-12):
uncompressed is fine; track anything that could affect things.

> **Update 2026-12-16:** main has since landed a full Granny
> implementation (`code/qcommon/pa_gr2.c`) including a clean-room
> Oodle1 decompressor, the shell scene, and multiplayer (Dec 14–15,
> through v.05 / `a0a0f03`). The "no open Oodle0/1 decoder / deferred
> trigger" framing below is therefore historical: the 204 compressed
> winners — including the pak8 tent override — are handled on main.
> The census/tracking list remains the record of which files are
> compressed and why they mattered.

## Public knowledge

The container/type-tree layer is well documented by community
reverse-engineering, and MIT-licensed parsers exist to learn from. The one
hard wall is section compression (below).

Format structure (multiple independent sources agree):

- 32-byte magic block; first 16 bytes are a fixed signature encoding
  endianness + pointer size. Classic LE/32-bit:
  `B8 67 B0 CA F8 6D B1 0F 84 72 8C 7E 5E 19 00 1E`.
- File info at offset 32: file-format version (6 for 2000s files, 7 later),
  total size, CRC-32, section-headers offset (56, relative to file info),
  section count (offset 48 in PA files — verified: header size at offset
  16 equals 88 + 44×count for all 8,346 PA files), root type-definition
  (section, offset) at 52 and root object (section, offset) at 60, and a
  type tag at 68 (`0x3666460e` in all probed PA files, not `0x800000xx`).
- Sections: 44-byte headers (PA: from offset 88) — compression type, data
  offset, compressed/decompressed sizes, alignment, Oodle stop offsets,
  relocation (fixup) table, marshalling table.
- Section data is a raw memory image; pointers are stored as
  (section, offset) relocation entries and fixed up after load.
- The root object is described by an in-file type-definition tree (member
  types 0–22: Inline, Reference, arrays, String, Transform, scalars, …).
  A generic walker over this tree dumps any file's logical contents
  (Textures/Materials/Skeletons/VertexDatas/TriTopologies/Meshes/Models/
  Animations) without hard-coding structs, and is robust against per-game
  custom data. Walk by member name, never by fixed offset.
- Compression types: 0 = none, 1 = Oodle0, 2 = Oodle1, 3 = BitKnit,
  4 = BitKnit2. Oodle0/1 (LZ77 + adaptive arithmetic coding) is **not**
  modern Oodle Data; the open `ooz` decoder does not decode it, and **no
  open-source Oodle0/1 decoder is known** — every public tool either calls
  `granny2.dll` or reads only uncompressed files.

Open-source readers:

| Project | Lang / License | Notes |
|---|---|---|
| [LSLib](https://github.com/Norbyte/lslib) (`LSLib/Granny/GR2`) | C# / MIT | Most complete public reader+writer: meshes, skeletons, skinning, animations, materials, textures. Targets Granny 2.8.49 (Divinity/BG3) but generic type-tree based. Delegates Oodle0/1 decompression to `granny2.dll`. |
| [opengr2](https://github.com/arves100/Granny2-research) | C / verify license in repo | Serializer/deserializer for format 6, researched against Granny 2.1.0.3 / 2.4.0.10 — closest version match to PA. Its wiki is the best single format doc. |
| opengr2-rs | Rust / MIT | Basic parsing, some types missing. |
| rustydemon_gr2 | Rust | Pure-Rust, type-tree walker, mesh extraction; D2R-focused. |
| NWN2 / Noesis / Metin2 tools | various | All rely on a shipped `granny2.dll` or SDK runtime to decompress; not reimplementations. |
| ooz | C++ / GPL-3.0 | Modern Oodle/BitKnit only; not Oodle0/1. Not needed for 2004 files. |

Sources: [OpenGR2 wiki file-format doc](https://github-wiki-see.page/m/arves100/Granny2-research/wiki/File-Format-Documentation) ·
[Ragnarok Research Lab GR2](https://ragnarokresearchlab.github.io/file-formats/gr2/) ·
[RAD version history](https://www.radgametools.com/granny/history.html)

Legal posture: Granny is a commercial SDK; redistributing `granny2.dll`
is the known violation (Norbyte removed it from LSLib releases). Clean-room
readers have existed publicly for years with no takedown history found.
We write our own reader from documented format facts and never bundle or
depend on RAD's dll. MIT code (LSLib) may be ported/borrowed into GPL-2
with attribution.

Version inference: Granny 2.4 final shipped 2004-08-27; a Nov-2004 game
with an Oct-2004 hag.dll most plausibly used Granny 2.4.x, file format 6,
32-bit LE. The census below confirms format 6 for every PA file.

## Census of PA's `.gr2` corpus

Full census 2026-12-12 (`tools/gr2_census.py`, ledger
`ledgers/gr2-census.csv`): every `.gr2` entry in all 10 paks, format
version + per-section compression types, highest-pak-wins resolution.

- **8,346 `.gr2` entries, 8,275 unique names, all format 6.**
- Sections: 95,907 total — 94,479 uncompressed (type 0), 1,428 type 2
  (Oodle1; 7 of 8 sections in each compressed file). No Oodle0/BitKnit
  anywhere. Section counts per file: 13 (4,591 files), 10 (3,449),
  8 (204, the compressed ones), 1 (102, all uncompressed — mostly MP
  props, so they are readable).
- **204 compressed entries, and all 204 are highest-pak winners** — i.e.
  204 of 8,275 winning files (2.5%) have Oodle1 sections and cannot be
  read by a clean-room reader today. By pak: pak5 156, pak1 47, pak8 1.
- Compressed winners by area: `models/characters` 168 (mostly animation
  files, incl. pak5 character animation), `models/weapons` 14,
  `models/statweapons` 10, `models/common` 9, mission1 1, MP_Bridge 1,
  Shell 1.
- Only **1** compressed winner has an uncompressed lower-pak fallback
  (the tent, below).

### What could affect us (tracking list)

- **Menu / shell scene: 1 file.** All shell assets are uncompressed —
  skyboxes, palms, props, the guys' models and shell idle animations —
  except:
  - `models/Shell/Shell_Start/Shell_Tent_Start.gr2` — pak1 version
    uncompressed (4,582,824 B); **pak8 patch override Oodle1-compressed
    (1,823,630 B, 8 sections, comp types 2 2 2 2 2 0 2 2) and
    highest-pak-wins.** Decision
    per John's ruling: use the uncompressed pak1 version for the menu
    shot; this should not affect the scene. Tracked here in case the
    patch changed the tent visibly (compare once rendering).
- **Multiplayer maps (phase 2):** map geometry/props are uncompressed in
  the census; the one MP-path compressed winner is
  `models/MP_Bridge/Vehicles/Railcar_Idle.gr2` (pak5, 5,243 B). But 155
  compressed pak5 files under `models/characters` (animation) plus
  weapons/statweapons will matter for MP player models/arms/weapons —
  same Oodle1 question, deferred until phase 2 needs them.
- **Single-player (later):** 168 compressed character files are mostly
  SP animation; same deferred question.

The full compressed-winner list is filterable in `ledgers/gr2-census.csv`
(`winner=1, compressed=1`).

## Probe (2026-12-13, local only)

Throwaway parser `gr2_probe.py` (header → sections → relocations →
marshalling → type-tree walker by name) run on the shell_start beach
assets, all pak1 uncompressed: `Shell_Tent_Start.gr2` (4,582,824 B),
`tree_bentpalm01.gr2` (mission5, ×26 in the `.wld`), `Shell_start_skybox.gr2`,
`sandbags_hi.gr2` (×10 in the `.wld`). Sanity OK on all four: layout chain
(header, per-section relocations ×12 B, marshalling ×16 B, data) is
contiguous and exactly covers each file; all relocations in-bounds; group
TriCounts sum to index counts; all indices < vertex counts. Sections:
10 per file, secs 1–5 and 7 empty, sec0 root/objects/strings, sec6 type
definitions, sec8 bulk data, sec9 animation curves. Root type in sec6,
root object sec0+0. Member = 32 B (type, name, ref-type, width, 4 zero
extras); variant array stored (type, count, ptr); no Stride member —
vertex size is the vertex type's size.

- **Exporter (settled):** all four `Granny Standard Exporter, SDK version
  2.4.0.6` (major 2, minor 4, customization 0, build 6), art tool
  `3D Studio MAX` rev 5.0, UnitsPerMeter 100, Z-up. So opengr2's
  2.4.0.10 research is the closest match; LSLib 2.8 assumptions must be
  checked per member, as planned.
- **Textures (settled): external, never embedded.** Root `Textures` count
  is 0 in all four; the single Granny material is `BLANK_MATERIAL` with
  0 Maps and null Texture. Real materials/textures live in EA
  ExtendedData XML (below) as external paths, mostly `.tga` names that
  resolve to shipped `.dds` (palm 4/4, sandbags 2/2), real `.tga` for the
  skybox (5/5 exact), and for the tent 138 unique: 1 exact `.dds`,
  51 `.tga`→`.dds`, 86 lightmaps resolving to pak4
  `textures/Lightmaps/shell_start/<name>_182.dds`. No Bink/DXT-in-gr2 wall.
- **ExtendedData (settled):** root/material/track-group ExtendedData is
  null. Two carriers: (a) every Mesh has ExtendedData `{Mesh_ID: Int32}`
  (103/103 tent, 7/7 palm, 5/5 skybox, 4/4 sandbags); (b) `Skeletons[0]`
  is a dummy `Model_Info_Node` (1 bone, `Models[0]` binds 0 meshes)
  whose bone ExtendedData is `{Model_Data: String, Havok_Data: String}`
  — Model_Data is EA XML (`xgranny_file_info/renderable/collision/lod/
  mesh_binding/hull_binding/skeleton/bone`, `Material`, `TextureStage`),
  Havok_Data empty in all four. XML carries per-mesh material + texture
  stages (stage_id, valid_texture_stages bitmask, alpha/cull/shadow/fog
  props), LOD `SwitchDistance`, collision hull bindings, keyed by
  `MeshUniqueId` = Mesh_ID. Tent: 234,507 chars, 97 mesh bindings +
  6 hull bindings, 193 texture stages. The static reader must parse this
  XML (or at least mesh_binding/Material/TextureStage) — Granny material
  bindings alone give only BLANK_MATERIAL.
- **Counts:** tent 103 VertexDatas/Meshes/TriTopologies, 57,451 verts,
  51,825 tris (97 LOD_0 render + 6 collision); palm 7/7/7, 1,382 verts,
  1,230 tris (LOD_0×2, LOD_1×2, LOD_2, 2 collision); skybox 5/5/5,
  20 verts, 10 tris; sandbags 4/4/4, 235 verts, 266 tris. Indices are
  32-bit `Indices` everywhere (no Indices16). One MaterialBinding and
  (almost always) one BoneBinding per mesh; real model is `Models[1]`.
- **Vertex formats:** Position/Normal/TextureCoordinates0 always;
  Binormal+Tangent on render meshes; TextureCoordinates1 where lightmapped
  (tent 87/103); DiffuseColor0:UInt32 on some (tent 24, skybox 5/5);
  BoneIndices:UInt8×4 + BoneWeights:NormalUInt8×4 only on skinned datas
  (tent 2, palm 1). Sizes 32–72 B. Marshalling entries (tent 2, palm 1)
  point at exactly those skinned vertex arrays.
- **`.hag` role (settled for shell):** palm/skybox/sandbags have no
  `.hag` (placed as `.wld` GrannyPrefabs). `shell_tent_start.hag` (706 B)
  carries only setup (Scale, path, skelmodel), a `tag_coffee` particle
  emitter, and idle-animation mapping — no materials/textures/LOD.
  `.hag` parsing is not needed for the static beach slice.

Still unknown: exact XML semantics beyond names (valid_texture_stages
bit meanings, stage_id→UV-set mapping, lightmap `_182` suffix rule,
SwitchDistance units), whether pak8's compressed tent changed anything
visibly, and animation curve decoding (slice 2). None blocks the static
reader.

## Plan

1. **Static `.gr2` reader in-engine** (next slice): header → sections →
   relocations → generic type-tree walker by name → Meshes (VertexData +
   TriTopology + MaterialBindings). Architecture modelled on LSLib
   (MIT, attribution; port the design, write C), field semantics
   cross-checked against opengr2's format-6 research. Target: tent
   (pak1 version), palms, skybox, props instanced per `.wld` XML on the
   shell_start beach.
2. **Skinning/animation** for the guys + shell camera fly-to: skeleton
   (bone list, parent indices, inverse bind transforms) is easy once the
   walker exists; animation is track groups with compressed B-spline
   curves — curve evaluation is the meat of that slice; LSLib decodes
   these. Idle anims for five guys is a narrow target.
3. ~~**Oodle1 only if/when a needed asset is compressed**~~ — resolved
   on main (2026-12-14/15): a clean-room Oodle1 decompressor landed in
   `code/qcommon/pa_gr2.c`, so compressed character animation/weapons
   and the pak8 tent override no longer need a fallback route.

Risks/unknowns (updated by the 2026-12-13 probe above):

- Format 6 / SDK 2.4.0.6 vs LSLib's format-7/2.8 assumptions — walk by
  name, verify against PA files, don't copy struct layouts blindly.
- Materials/textures/LOD live in the Model_Data ExtendedData XML, not in
  Granny materials or `.hag`; the reader needs that XML subset. Semantics
  of its stage/valid-stage/lightmap naming still to pin down.
- ~~Textures embedded vs external~~ — settled: external only, no Bink wall.
- ~~Exporter version~~ — settled: Granny SDK 2.4.0.6, 3ds Max 5.
