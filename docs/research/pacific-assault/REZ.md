# Medal of Honor: Pacific Assault — .rez (MOPA) format + data census

2026-12-11. Data: John's EA App install, `main/pak{0,1,2,3,4,5,6,8,9,10}.rez`
(no pak7 — Director's Edition content). Unpacker: `rez.py` (list/extract/verify/census).
Samples extracted to extracted samples (not included) (shell_start + bootcamp map sets, metamaterials, shaders.cmp, csf).

**Headline: the format is fully cracked and every entry in all 10 paks decompresses
exactly** (uncompressed size matches, compressed stream consumed to the byte —
`rez.py verify` on all 30,791 entries, 0 bad). No checksums/timestamps in the format;
exact consumption + size + magic checks are the integrity proof.

## 1. Container format (proven)

All integers little-endian u32.

```
Header, 32 bytes:
  +0   char[4]  'MOPA'
  +4   u32      version = 1 (all paks)
  +8   u32      directory size, counted from offset 24
                => file data begins at 24 + this value
  +12  char[12] 'LZSSRLE NONE'  (method names, 4 chars each, space-padded)
  +24  u32      1 in all paks (unknown; directory version?)
  +28  u32      entry count

Entry table at offset 32, count * 16 bytes:
  +0   u32      absolute offset of this file's (compressed) data
  +4   u32      uncompressed size
  +8   u32      low 29 bits: name offset, relative to offset 24
                top 3 bits: compression type (0=NONE, 1=LZSS, 2=RLE)
  +12  u32      compressed size

Name strings: NUL-terminated, immediately after the entry table, in entry
order. Then file data, contiguous with no gaps/alignment, ending exactly
at EOF (verified all paks). Data order usually matches entry order but
offsets are absolute (pak2's first entries are out of order), so readers
must use the offsets.
```

There is no central directory at the end, no per-file checksum or timestamp,
and no encryption/obfuscation. It is a streaming-friendly front-directory
archive, nothing like LithTech .rez despite the extension.

### Compression

- **NONE (0):** stored; compressed size == uncompressed size (always).
- **RLE (2):** PackBits-like, one difference: control byte `h<128` copies
  `h+1` literals; `h>=128` repeats the next byte `257-h` times. `h=128`
  repeats 129 times — there is **no** PackBits no-op code. (Proven on all
  1,272 RLE entries; the 0x80 long-run is what a stock PackBits decoder
  gets wrong.)
- **LZSS (1):** Okumura-style. Flag bytes, LSB first: bit 1 = literal byte,
  bit 0 = match, 2 bytes little-endian: low 12 bits = position field,
  high 4 bits = length-3 (length 3..18). **Copy distance =
  4096 - position_field** (position 0 => distance 4096). Overlapping
  copies allowed (distance 1 = run). No end marker; stream ends at
  uncompressed size, consuming exactly the compressed size. Equivalent
  formulation: 4096-byte ring buffer where the position field is the
  source index relative to the current write position. Initial buffer
  content is never referenced by valid streams in this corpus
  (distances never reach before output start in the samples checked;
  decoders should still zero-fill defensively).

Method choice looks per-file heuristic at pack time: already-compressed
media (bik/mp3/jpg) mostly NONE or RLE, text/models/textures mostly LZSS,
some DDS/TGA RLE. Header name order 'LZSS RLE NONE' does not match the
type numbering (0=NONE,1=LZSS,2=RLE); the exe contains the string
`NONELZSSRLE`, which does.

### Validation evidence

- All 30,791 entries: exact size + exact consumption.
- `localization/mohpa.csf` (pak10) decodes to a valid Westwood-style CSF:
  `' FSC'`, version 3, 6,518 labels / 6,518 strings, ` LBL`/` RTS` records,
  UTF-16 strings XOR 0xFFFF.
- Scripts/configs decode to clean text (e.g. `anim/anim.scr`,
  `default.cfg`, `configs/profiler.cfg`).
- All 47 unique `.bsp` decode to `'EALA'` magic, version 21, header 236.
- 200-file DDS sample: 200/200 `DDS ` magic (DXT1 108, DXT5 85, DXT3 4,
  uncompressed 3). 100-file GR2 sample: 100/100 identical Granny magic.
  JPG/BIK/MP3/WAV/TGA samples all carry correct magics.

## 2. Per-pak census

| pak | archive bytes | files | uncompressed | NONE | LZSS | RLE | role |
|---|---|---|---|---|---|---|---|
| 0 | 122,021,794 | 2,840 | 390,779,929 | 57 | 2,428 | 355 | SP maps+scripts, materials, shaders, UI, slideshow |
| 1 | 1,412,145,077 | 12,123 | 2,358,570,673 | 243 | 11,808 | 72 | **models** (all of it) |
| 2 | 1,023,043,572 | 5,538 | 1,045,201,674 | 4,515 | 707 | 316 | sound + video |
| 3 | 113,316,016 | 245 | 256,269,531 | 0 | 239 | 6 | terrain (.ter + terrain DDS) |
| 4 | 87,502,081 | 3,443 | 208,583,200 | 32 | 3,136 | 275 | textures (2,327 lightmaps) |
| 5 | 338,751,544 | 5,494 | 756,174,367 | 61 | 5,170 | 263 | MP content + more models/textures |
| 6 | 20,068,218 | 184 | 26,239,717 | 9 | 175 | 0 | shell/menu textures+models, csf (older) |
| 8 | 59,473,621 | 325 | 148,297,973 | 3 | 318 | 4 | patch/override pak |
| 9 | 75,546,231 | 598 | 192,759,540 | 37 | 508 | 53 | patch/override pak |
| 10 | 287,531 | 1 | 983,025 | 0 | 1 | 0 | localization/mohpa.csf only |
| **total** | **3,252,155,685** | **30,791** | **5,383,859,629 (5.01 GiB)** | | | | 30,324 unique names |

Override order: 454 names appear in more than one pak, almost always as
(base pak, 8) or (base pak, 9) or (5,8)/(5,9) pairs with slightly different
sizes — i.e. pak8/pak9 are patch paks overriding earlier content, pak10's
csf overrides pak6's. So resolution is **highest pak number wins**
(inferred from duplication pattern; consistent with Quake pk3 convention).
Within a pak, names are unique (case-insensitively; the FS is
case-insensitive — `maps/Shell_Start.wld` vs `maps/shell_start.bsp`).

## 3. Corpus by type (unique-name counts, all paks)

Top directories: models 14,793 · textures 6,555 · sound 5,577 · maps 1,123 ·
materials 589 · shaders 498 · terrain 397 · Slideshow/slideshow 442 · ui 329 ·
global 193 · anim 92.

| ext | count | uncompressed | what it is (sampled) |
|---|---|---|---|
| .dds | 10,908 | 1,744 MiB | DDS textures, mostly DXT1/DXT5 |
| .gr2 | 8,346 | 1,419 MiB | Granny models/anims (uniform magic) |
| .mp3 | 4,112 | 379 MiB | dialogue/music (ID3) |
| .wav | 1,507 | 318 MiB | RIFF/WAVE |
| .hag | 1,068 | 2 MiB | **text** model defs (`HAG\nsetup{...}`) |
| .scr | 1,060 | 14 MiB | **text** MoHAA-style scripts |
| .tik | 853 | — | **text** TIKI model defs (legacy, .skd models) |
| .xmat | 590 | — | **XML** materials (`<PERSISTENT class="Material">`) |
| .o | 488 | — | compiled D3D9 vertex/pixel shader bytecode |
| .jpg | 428 | 46 MiB | slideshow/menu art |
| .urc | 308 | — | **text** UI menus (Ritual FAKK heritage) |
| .tga | 302 | 328 MiB | uncompressed TGA (skyboxes, normal maps) |
| .bsp | 58 entries / 47 unique | 28 MiB | `'EALA'` v21 collision/vis BSP |
| .wld | 56 / 47 | 174 MiB | **XML** world list (brushes, entity groups, prefabs) |
| .wdb | 55 / 46 | 83 MiB | **XML** world DB records (bounding volumes etc.) |
| .ter | 28 | 63 MiB | terrain heightfields |
| .til | 21 | 136 MiB | terrain tile/light data (in maps/, per chunk) |
| .bik | 9 | 351 MiB | Bink video |
| .mte | 1 | 9 MiB | **XML** metamaterials (13,561 load records) |
| .cmp | 1 | 1.3 MiB | **XML** shader compile records |
| .fxo | 6 | — | D3DX effect bytecode (post chain) |
| .csf | 2 entries / 1 unique | 2 MiB | localization string table |
| .skd/.skc | 54/74 | — | legacy skeletal model/anim (`SKMD`/`SKAN`) |
| .hat/.hi | 71/38 | — | **text** animation/props tables |
| .mus | 38 | — | **text** music cue sheets |
| .ritualfont | 29 | — | Ritual fonts |
| .min/.rep/.lum/.pth | 45/46/42/33 | — | per-map: minimap data (text), replicant list (CSV text), lumination (XML), AI paths (`CSVG`/`MHAA`) |

**The big surprise: the world/material layer is XML text.** `.wld`, `.wdb`,
`.xmat`, `.mte`, `.cmp`, `.lum` are all `<PERSISTENT class="...">` XML with
named props — including brush faces with explicit vertices/UVs/normals and
entity groups with transforms and hag references. That is editor data shipped
in the game, and it makes a first render far more tractable than the BSP
alone would suggest. (Whether the engine loads the XML at runtime or a
compiled form is a separate question for the binary; the data is here either way.)

## 4. Maps

47 unique BSPs: 32 SP chunks, 9 MP Invader maps, 5 shell (menu backdrop)
maps, 1 stray (`to_Mishak/MP_Airfield_INV.bsp`, a near-duplicate of the MP
airfield map in a folder named for a person — dev leftover shipped in pak8).

SP: 1_1 BootCamp (2 chunks), 2_1 Pearl a/b (1+3), 4_1 NightMoves (3),
4_2 ManDown (3), 4_4 SittingDucks, 5_1 Henderson (4 + forceceg variant),
5_2 BloodyRidge (3), 5_3 RiverWalk (2), 5_5 Village (3), 5_6 Flyboys,
7_1 Tarawa a/b (3+2). MP: Airfield, Bataan, Bougainville, Bridge,
Corregidor, Gavutu, Gifu, Matanikau, Wake Island (all `_INV`).
Shell: shell_start, shell_pearl, shell_makin, shell_guadalcanal, shell_tarawa.

Per-map file set (stem-matched): `.bsp` (EALA v21, 23 KB–1.1 MB) +
`.wld` XML world (0.25–6.5 MB) + `.wdb` XML + `.min` + `.rep` replicants +
`.lum` + `.pth` AI paths (SP) + `_autocache.scr` + postfx script +
terrain `.ter` + terrain DDS set (in pak3, named by mission not chunk) +
lightmap DDS under `textures/Lightmaps/<map>/` (pak4/5/8/9).
Note the BSP is small (28 MiB total) — collision/vis only; the renderable
world description is the .wld XML + terrain + Granny prefabs.

BSP header (all 47): `'EALA'`, version 21, checksum?, header size 236,
then (size, offset) lump pairs from offset 16, lumps contiguous.
Lump identities still to pin (RECON §3.7: shaders/models/brushes/leafs/
planes/sideequations from CM_LoadMap).

## 5. First-render candidate

**`maps/shell_start`** (menu backdrop, pak0): smallest complete map.
Core set already extracted to extracted samples (not included):
- `maps/shell_start.bsp` 23,468 · `maps/Shell_Start.wld` 253,743
  (1 convex brush, 272 oriented entity groups, 8 granny prefabs, water, sky)
- `maps/Shell_Start.wdb` 221,369 · `.lum` 32,295 · `.min` 5,030 ·
  `.rep` 41,178 · `Shell_Start.scr` 6,635 · `_autocache.scr` 9,069
- `terrain/shell_start.ter` 817,329 (pak3) + terrain DDS set (pak3)
- materials `materials/shell_start_*.xmat` (pak0), lightmaps
  `textures/Lightmaps/shell_start/*.dds` (pak4)

Runner-up / first real SP target: `1_1_bootcamp_chunk1` (bsp 181,060,
wld 1,746,744 with 1,916 entity groups, terrain `1_1_BootCamp.ter`
2,341,750) — also in extracted samples (not included).

## 6. Proven vs inferred / unknowns

Proven: container layout, all three codecs, entry/name/data arrangement,
exact-consumption on 100% of entries, BSP/CSF/DDS/GR2 magics, XML nature
of wld/wdb/xmat/mte/cmp/lum, duplication/override pattern.

Inferred: highest-pak-wins resolution; pak8/9 = patch paks (1.1/1.2 era),
pak5 = MP content pak, pak6 = shell/menu; header u32@24 and BSP lump
identities; `.til` exact role.

Unknown: whether engine reads .wld XML at runtime; Granny revision of
.gr2; .ter/.til internal layout; shader .o/.cmp binding; what pak7
(Director's Edition) contained beyond the Johnson LMG/media.
