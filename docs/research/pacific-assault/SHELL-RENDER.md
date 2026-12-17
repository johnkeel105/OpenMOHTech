# Pacific Assault shell scene (`shell_start`) — render analysis

2026-12-11. Analysis + prototype only; no repo edits, no game assets copied
anywhere. Prototype: `shell_preview.py`, preview: (local capture, not included).
Inputs: extracted samples (not included) extractions (wld/wdb/lum/bsp/ter/scr), `materials/shell_start_*.xmat`,
`shaders/metamaterials.mte`, paks in `main/` via `rez.py` listings.

**Headline: the menu backdrop is not brush geometry at all.** It is
(1) a pre-tessellated quadtree **terrain** mesh, (2) one huge **water** plane,
(3) **284 instanced Granny models** (palms/bushes/grass/sandbags) placed by
matrix in the `.wld`, (4) **8 Granny prefabs** (tent interior set, 5 character
bodies, DUKW), (5) a **skybox .gr2** named in the BSP worldspawn, and
(6) script-animated characters/planes. The single convex brush in the `.wld`
is a 32³ placeholder cube at the origin (`textures/notexture`) — and bootcamp's
`.wld` has exactly the same one cube, so brushes are vestigial in PA maps
generally, not just the shell. Everything renderable is terrain + .gr2.

## 1. `Shell_Start.wld` census

XML `<PERSISTENT>` tree, root `WorldList`. Classes: `OrientedClientEntityGroup`
×272, `NonOrientedClientEntityGroup` ×1, `GrannyPrefab` ×8, `ConvexBrushList`
×1 (1 brush, 6 faces, 24 verts, UVs ±0.25, material `textures/notexture`),
`WaterObjectDesc` ×1, `PGlobalLight` ×1, `GlobalWorldInfo` ×1, `WorldDB` ref.

- **Instances (284 total).** Each oriented group holds exactly **one**
  element here (`m_number_of_elements=1`, one `MATRIX4` in `m_transforms`,
  row-major with translation in elements 12–14, mostly yaw-only). The
  non-oriented group is `grass_small.gr2` ×12 `VECTOR4` positions (array
  capacity 44, zero-padded). Note `m_hagname` points **directly at `.gr2`
  files**, not `.hag` — no hag indirection for scatter. Model census:
  bush_branchy_01max ×91, grass_group01 ×37, tree_bentpalm01 ×26,
  bush_round ×23, tree_bentpalm03 ×19, tree_bentpalm02 ×16, grass_small ×12,
  sandbags_hi ×10, bamboo ×10, tree_treewall_01 ×10, bush_leafy_lrg ×8,
  tree_treewall_03 ×5, groundpalm/bush_banana/tree_palmtreewall_02 ×3 each,
  plant_palm_high ×2, and singletons: coconutpalm_05, shell_dock, dvd_tent,
  shell_start_surf, beige rock, tree_treewall_02. 22 unique models.
  Positions span x −7016..3522, y −4649..7816, z 0..620 — a backdrop ring of
  tree-walls/palms well outside the tent area. `world_min/max` on groups are
  all zero (bounds live in the `.wdb`, see below); `scale=1`, `havoc=0`,
  `shadow_flags=0` throughout.
- **Prefabs (8).** `shell_tent_start.gr2` (AABB 2152..2856 × −1472..−848 ×
  456..728 — the whole tent interior set as one 4.58 MB model),
  `allied_body_mediumhbt.gr2` ×5 (the seated/lying guys' bodies, ~56×120×112),
  `dukw_shell_water.gr2` (880..1368 × −1472..−1320 × 424..536, in the surf),
  and one empty-`model_name` prefab (24³ box at 2311,−1221,518 — matches the
  `aispawner` entity; placeholder). Each has `world_pos`, `world_rot`
  quaternion (yaw only), and a real AABB. These duplicate BSP entities by
  `uniqueid` (tent 182, DUKW 204, frank/willy/jimmy/mp1/mp2 177–183): the BSP
  entity carries the `.hag` (animation/emitters), the `.wld` prefab carries
  the static render placement + bounds.
- **Water.** One `WaterObjectDesc`: AABB x −18892..2388, y −12104..10072,
  z 392..456, centre (−8252,−1016,424) → surface plane **z=424**,
  `material_name="shell_start_ocean"`, `water_type=2`, `fft_water_type=2`,
  `num_nodes=8`, collision material `Water`. Ocean is everything west of
  x≈2388; shoreline is where terrain crosses z=424.
- **Light.** `PGlobalLight` + duplicated in `GlobalWorldInfo`: direction
  (0.557,−0.321,−0.766), colour (1,1,0.941), ambient 0.294 grey,
  shadowmap cascade heights 20/100/400, inset extents
  (−8192,−8192,8192,8192) and (−160,−5280,3184,168). `GlobalWorldInfo` also
  names the terrain: `m_TerrainFileName="Shell_Start.ter"`, mins/maxs ±8192.
  No point lights in the shell (`.lum` `m_PointLights` is empty).
- **Camera / shell entities are not in the `.wld`** — they are in the BSP
  entity lump (plain Quake-style text key/values, 69 entities):
  `func_shellcamera` at (2208,−2528,542); menu poses as `info_notnull`
  pairs, e.g. `singleplayer_cam_pos_0` (2558,−1223,545) →
  `lookat_sp_cam_pos0` (2382,−1115,536) — **inside the tent**, looking west
  across the interior toward the beach; plus options/multiplayer/intelligence/
  quit/idle poses and 11 hero-moment close-ups. `Shell_Start.scr` +
  `shell/0_1_shell_camera.scr` fly the camera between poses on hover.
  Worldspawn keys: `terrain`, `sky_model=models/skyboxes/shell_start_skybox.gr2`,
  `farplane=10000`, `farplane_color=163 177 188`, `sunflare=shell_start_sunflare`
  (size 1000), global light dir `50 330`, terrain lightmap/shadow inset
  texture names (below). Also 5 `animate` characters (`.hag`), 3 `model`
  (tent, DUKW, aispawner), plane spline paths for the flyovers.
- **`.wdb`** (221 KB): a visibility/BVH tree — 185 `DBRecord` nodes each with
  one `GeomAabb`, `children`, `antiportals` (empty here), flags/index/score.
  Pure culling structure; a first render can ignore it and frustum-cull by
  instance/prefab AABB (prefabs have them; instances would need model bounds).
- **`.rep`** is a replicant/preload list (hag + anim ids), **`.min`** a
  precache manifest — neither is geometry.

## 2. Terrain `.ter` — cracked enough to render

`terrain/shell_start.ter` (817,329 B; bootcamp's is 2,341,750 B, same layout):

```
header 36 B:  u32 127 (version? same in both samples)
              f32 mins (-8192,-8192,0)   f32 scale (8,8,8)   u32 grid 512,512
u8 layer:     512*512 bytes, constant in both samples (shell 0x00, bootcamp 0x03)
              -- per-cell surface/detail index is the guess; unproven, not needed to render
detail table: u32 count (5), then per entry:
              u32 len (incl. terminator byte), name bytes,
              u32 surface type (its first byte is the len-th name byte), f32 tile scale
              shell: Shell/M0_Sand_Grass_med01.tga, Sand_wet_light03.tga,
                     shell\m0_sand_flat01.tga, Sand_wet_Dark_01.tga (all scale 102.4),
                     Stone_03.tga (51.2);  bootcamp: 4 grass/path textures, type 3
quadtree:     node headers (64 B: bounds/step/child info, not fully pinned)
              interleaved with leaf meshes; geometry does not need the nodes
leaf mesh:    i32 detail_index, i32 -1, u32 index_count=1536, u32 vert_count=289,
              u32 index_bytes=3072, u16 indices[1536], u32 vert_bytes=10404,
              verts[289] x 36 B:
                f32 pos[3] (local 0..2048), f32 uv_detail[2], f32 uv_macro[2],
                u32 colour, u32 blend/detail weights (packed bytes)
```

- Shell terrain = **37 leaf patches, 18,944 tris**, each a 17×17 grid;
  patch sizes (local units) 1024×2, 512×6, 256×5, 128×8, 64×16. Patch areas
  sum to exactly 2048² — the leaves **tile the chunk with no overlap**, i.e.
  one adaptive tessellation is stored, not LOD levels. Finest patches cluster
  around the tent/beach. Bootcamp: 125 patches (256/128/64), same vertex format.
- **World transform (proven):** `world = mins + local * scale`, i.e.
  x,y = −8192 + 8·local (chunk covers ±8192, matching wld/BSP extents),
  z = 8·local_z. Checks: terrain height at the tent origin = 470.6 vs tent
  `world_pos` z 470.59; instance z vs 8·height median offset −8 (instances
  sunk slightly / origin conventions). World height range 192..1784; beach
  ≈456–470, water 424.
- Per-mesh `detail_index`: shell mostly 2 (`m0_sand_flat01`, 30 patches),
  4 = Stone_03 (5), −1 = none (2). Vertex colour is all-white in shell
  (bootcamp has baked tint ~0xB2B2B4); last u32 is packed blend bytes
  (255-dominant). `uv_macro` = local/2048 (0..1 across chunk);
  `uv_detail` = local/10 (tile scale 102.4 ≈ 2048/20).
- **Terrain texture set (pak3):** `terrain/shell_start.dds` (5,592,560 B,
  macro colour, size consistent with 2048² DXT5 + mips), `shell_start_i1.dds`
  / `_i2.dds` (terrain lightmaps for inset1/inset2, named in worldspawn as
  `terrain_lightmap_1/2`), and `_i{1,2}_p{1,2,3}.dds` (shadow-cascade inset
  textures). So terrain shading = macro DDS × inset lightmap + detail TGA
  blend — all standard texture binds once DDS loading exists.

## 3. Materials: xmat → metamaterial → DDS

- **`.xmat`** (XML `Material`): `name_material`, `name_metamaterial`, blend/
  alpha/cull/fog/shadow state, `const_register_variables` (shader constants
  with descriptions — ocean deep/shallow colour, wave angle/amplitude, tile
  rate, timer), and `textures`: `TextureStage` list (`stage_id`,
  `name_texture`, addressing). Shell examples: `shell_start_Ocean.xmat`
  (metamaterial `ocean`; stages: waves2.tga, shell_start_ocean.dds,
  water_fresnel.tga, ocean mask), `Shell_Start_Surf.xmat` (`ocean_shore`,
  bound to the `shell_start_surf.gr2` instance), flare/sunflare
  (`default_prelit`, single sprite texture, additive blend 3).
- **`metamaterials.mte`**: 48 `Metamaterial` records (the shader templates:
  `default_prelit`, `ocean`, `ocean_shore`, …) with `TextureStageRecord`s
  (stage function diffuse/light/…), constant-variable records, and 13,561
  `MetamaterialLoadRecord`s — the per-material shader-variant load table
  (which compiled `.o` D3D9 shader pair + permutations each material uses).
  For an OpenGL port this collapses to: metamaterial name → hand-written
  GLSL/FFP equivalent; the load records are not needed.
- **Prefab/instance binding:** `.gr2` meshes carry material names internally
  (Granny material bindings); the engine resolves name → `.xmat` →
  metamaterial + texture stages. The one brush binds by `materialName`
  string the same way. So the missing link for prefabs is inside the `.gr2`,
  not the `.wld`.
- **Lightmaps:** per-instance, via `.lum`: 86 `InstanceMaterialOverride`s, all
  `unique_id=182` (the tent), each `material_name` (e.g. `FieldManual_08`) →
  `texture_name=textures/Lightmaps/shell_start/fieldmanual_08lm_182.tga`,
  `texture_stage="light"`. Pak4 holds 95 such DDS (all `*_182.dds`; 86
  referenced + spares). I.e. the tent interior is lightmapped per sub-mesh;
  everything else in the shell is lit by sun + ambient + shadow cascades.
  Terrain lightmaps are the `_i1/_i2` DDS above.

## 4. Prototype + preview

`shell_preview.py` (numpy + PIL software rasteriser, ~15 s): parses the
`.ter` leaf meshes, `.wld` instances/prefabs/water/light, and BSP entities;
renders terrain (height/slope-coloured, sun-shaded from the stock light
direction, fog to farplane colour) + water plane as real geometry, instances
as category billboards, prefabs as labelled AABB wireframes, plus a top-down
inset. Camera is the `func_shellcamera` origin (2208,−2528,542) looking at
the tent — the stock menu pose is inside the tent prefab, which isn't decoded,
so it would show near-empty sand/ocean; the exterior view shows the scene's
actual proportions (beach, shoreline west, hills east, tent, palm ring).

**Coverage, honestly:** terrain 100% of its 18,944 tris and the water plane
are exact geometry at exact world placement. That is the minority of the
visual scene: **zero .gr2 geometry** — all 284 instances and 8 prefabs
(including the tent interior that fills the real menu frame, the 5 animated
characters, skybox, DUKW, dock, surf) are proxies; no textures (macro/detail/
lightmap DDS not decoded in the prototype), no sky model (gradient only), no
sun flare, no animation, no shadow cascades. Proportions/placement are
stock-exact; appearance is not.

## 5. Integration into OpenMoHAA / OpenMOHTech

Reusable as-is: the renderer core (`renderergl1`: scene/refEntity submission,
shader system, sky, flares), **DDS loading** (`tr_image.c` already parses DDS
headers/DXT), TGA loading, the filesystem/pak search-order model, and the
entity/script heritage (PA `.scr` is MoHAA-derived). Not reusable: MoHAA
terrain (`tr_terrain.c`/`cm_terrain.c` ROAM varnode patches from BSP
gamelumps — PA terrain is pre-tessellated quadtree meshes, a different data
model; only the "terrain as surfaces" concept carries), `cm_load.c` BSP
(EALA v21 lumps differ; collision can be deferred for a menu backdrop), and
model loading (skeletor/tiki know `.skd/.tik`, nothing knows Granny `.gr2`).

New loader code needed, smallest first:

1. **MOPA `.rez` filesystem** (format fully cracked, see REZ.md; ~200 lines,
   hook into `files.cpp` next to pk3, highest pak wins).
2. **PA world loader** (new file, e.g. `tr_paworld.c`): parse `.wld` XML
   (instances/prefabs/water/light — a small PERSISTENT-prop reader also serves
   `.xmat`/`.lum`/`.mte`), `.ter` leaf meshes → static surfaces with
   macro+detail+lightmap UVs, BSP entity lump text (trivial) for
   camera/sky/worldspawn. Submit terrain+water as drawSurfs/polys; ignore
   `.wdb` (frustum-cull by AABB), ignore brushes, ignore BSP collision.
3. **Material shim**: xmat → generated `shader_t` (diffuse stage + optional
   light stage + blend/cull state); metamaterial name → a handful of
   hand-written equivalents (`default_prelit`, `ocean`, `ocean_shore`, terrain).
   Skip `.mte` load records and `.o` shaders entirely.
4. **Granny `.gr2` reader** — the big one, and the gate for a recognisable
   menu: static mesh extraction first (positions/normals/UVs/material names;
   tent + palms + skybox), then skinning/animation for the characters.
   `.hag` is text (skelmodel + anim list + emitters) and easy by comparison.
5. **Shell camera/script**: hard-code the BSP poses + hover fly-to first;
   full `.scr` shell logic later.

Smallest path to a live scene in-engine: steps 1–3 with terrain + water +
skybox-as-gradient + instance billboards/AABBs gets the exact beach in-engine
(this preview, but textured); step 4 static-only gets the tent interior and
palms, which is what the menu actually frames. Characters/animation and
shadow cascades are polish after that. Nothing here needs the PA BSP
collision/vis, Havok, or the D3D9 shader corpus.
