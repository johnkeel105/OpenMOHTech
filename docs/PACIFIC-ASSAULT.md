# Pacific Assault support

OpenMOHTech extends the OpenMoHAA engine toward **Medal of Honor: Pacific
Assault** (2004), whose "MOH-Tech" engine is a heavily overhauled descendant
of the Allied Assault codebase: same console/cvar/filesystem/script skeleton,
new Direct3D 9 renderer, terrain/world database, Havok physics and Granny
animation on top. (It is not LithTech, despite what game databases say — the
`.rez` data archives are EA's own MOPA format.)

You need your own copy of Pacific Assault. OpenMOHTech replaces only the
engine executable; it never ships game data.

## The openmohpa executable

Pacific Assault gets its own executable, **`openmohpa`**, built from the same
engine sources as `openmohaa` (which continues to run Allied Assault,
Spearhead and Breakthrough, selected with `com_target_game` 0/1/2).
`openmohpa` defaults to `com_target_game 3` (Pacific Assault) and identifies
itself as "OpenMOHTech Pacific Assault".

To use it, drop `openmohpa` (plus the renderer/game libraries it needs) into
your Pacific Assault install folder, beside the `main` folder containing
`pak0.rez`, `pak1.rez`, … — or point `fs_basepath` at that folder. On startup
it reports how many `.rez` archives it found; if there are none it stops with
an explanation instead of a black screen. An existing `newconfig.cfg` from
the stock setup launcher is executed, so your resolution/quality settings
carry over.

## Status

First slice (in progress, branch `max/pa-menu`):

- [x] `.rez` (MOPA) archive support in the filesystem: `pak*.rez` mounted
      beside `pak*.pk3` in numeric order, highest pak wins;
      NONE/RLE/LZSS streaming decompression (`code/qcommon/rez.c`,
      standalone test in `tests/test_rez.c`).
- [x] `TG_MOHPA` target game, PA data detection, `openmohpa` executable.
- [x] Main menu (2D layer): boots straight to `ui/shell_mainmenu.urc`;
      Single Player / Options submenus and the Quit dialog draw and
      navigate (`showmenucvar` slots, `setselected`), over black for now.
      PA `.urc` dialect implemented in uilib: `virtualdim` design space,
      `selectedshader`, `fghighlightcolor`, `disabledcvar`,
      `borderstyle RAISED/OUTLINE_IN`, plus parser hardening so all 293
      shipped `.urc` files load. `localization/mohpa.csf` label keys
      resolve through the localization table; RitualFonts + DDS shell
      art (incl. NPOT / pitch-less DDS) load.
- [ ] Live menu backdrop: the `shell_start` beach scene rendered behind
      the menu. Analysis done: the backdrop is pre-tessellated terrain
      (`.ter`, format cracked) + water plane + 284 instanced Granny
      models + 8 Granny prefabs (tent interior, the guys, DUKW) + skybox
      `.gr2`, placed by `.wld` XML; camera poses are BSP entities driven
      by shell scripts. Next slices: PA world loader (`.wld`/`.ter`/
      `.xmat` material shim) for terrain+water in-engine, then a Granny
      `.gr2` static-mesh reader for the tent/palms/skybox, then
      skinning/animation + shell camera script.
- [ ] Everything after the menu: gameplay, Havok-equivalent physics,
      multiplayer (stock protocol not yet reverse engineered).

The first goal is the main menu as a live render, exactly as stock: menu
buttons over the beach scene, camera flying to hover targets.

## Roadmap

1. **Live main menu** (current): 2D menu done; beach backdrop next
   (world loader → Granny static meshes → animation/camera script).
2. **Multiplayer maps running** — ahead of the single-player campaign.
   The 9 Invader maps are the target — 8 in `pak5.rez` (Airfield, Bataan,
   Bougainville, Bridge, Gavutu, Gifu, Matanikau, Wake Island) plus
   Corregidor, which only ships in the patch pak `pak9.rez`, so the full
   set needs a patched install: load a map, spawn,
   move and shoot on a listen server. Beyond the menu slice that needs
   the `EALA` v21 BSP in-engine (collision/vis lumps, entity lump for
   spawnpoints), the `.wld`/terrain/Granny render path from phase 1 at
   map scale, player movement + weapons, and the listen-server game
   module. Stock network protocol compatibility is a separate, later
   question; local/listen play comes first.
3. Single-player campaign and everything after.

## Notes for developers

- `.rez` format: 32-byte `MOPA` header, 16-byte entries, NONE/RLE
  (PackBits variant, control `0x80` repeats 129 times)/LZSS (Okumura,
  distance = 4096 − position field). See `code/qcommon/rez.h`.
- World/material data is XML text (`.wld`, `.wdb`, `.xmat`, `.mte`);
  the `.bsp` (`EALA` v21) is collision/vis only.
- Menus are text `.urc` (Ritual heritage); PA dialect adds e.g.
  `virtualdim`, `showmenucvar`, `ui_hovertarget`.
- Models are `.hag` text definitions over Granny `.gr2` meshes;
  legacy `.tik`/`.skd` also present.
- OpenMoHAA code is reused directly under GPL-2 (see COPYING.txt);
  Pacific Assault game logic is rewritten from observed behaviour,
  no decompiled EA code.
