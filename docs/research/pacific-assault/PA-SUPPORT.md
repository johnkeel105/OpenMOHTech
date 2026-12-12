# Pacific Assault support — first slice progress (2026-12-11)

Repo: `<repo>`, branch `max/pa-menu` (local only, NOT pushed).
Stage reached: **menu-2D** (live beach scene analysed + prototyped offline,
not yet in-engine).

## Commits (on main 5506201)

- `e5f44bd` Pacific Assault: .rez filesystem, TG_MOHPA target, openmohpa exe
- `4dfffd0` Pacific Assault: .urc dialect deltas for the shell main menu
- `6357ae6` Pacific Assault: boot to shell main menu, CSF strings, font/DDS fixes
- `4f984a8` docs: Pacific Assault status + roadmap (live menu, then MP maps)

## What works (verified)

- Build: client + dedicated server + 4 launchers build on Linux
  (BUILD-BASELINE.md; flex/bison + SDL2-dev absent in sandbox, so game
  libraries/QVMs not built — shims used, see that doc). Targets:
  `openmohaa`, `openmohpa`, `omohaaded`, `launch_openmohaa_*`
  (incl. `launch_openmohaa_pacificassault`).
- Exe name: **`openmohpa`** — parallel to `openmohaa`/`omohaaded`, PA's
  game name is `mohpa`; same engine sources, `OPENMOHTECH_PACIFIC_ASSAULT`
  define, defaults `com_target_game 3`, banner/window identify as
  "OpenMOHTech Pacific Assault". John can rename.
- `.rez` FS: all 10 paks mount highest-wins, 30,791 files; standalone
  `tests/test_rez.c` decoded every entry in all 10 paks, 0 bad
  (pak0/6/10 FNV hashes match Python `rez.py` exactly).
- Runtime (Xvfb + llvmpipe, stage dir `stage/` with `main/` symlinked to
  the paks, `ALSOFT_DRIVERS=null`): `openmohpa` boots, execs
  default/menu/newconfig.cfg, loads all 293 `ui/*.urc` (unknown widget
  types skipped), CSF loads 6,510 entries, draws shell main menu +
  Single Player/Options submenus (`showmenucvar`/`setselected`) + Quit
  dialog ("Quit?" from CSF) over black, exits cleanly.
  Captures: (local capture, not included) (main+SP), (local capture, not included),
  (local capture, not included); logs (local capture, not included).
- AA regression: `openmohaa`/`omohaaded` still build and smoke-start
  (graceful missing-data exit in empty dir). No AA data in sandbox to
  play-test; PA paths are target-game guarded where behaviour differs.

## Bugs found+fixed along the way

- `Z_Free(NULL)` segfault when a dir has `.rez` but no `.pk3` (stock PA
  install!) — FS_Startup crash.
- PA DDS: pitchOrFirstMipSize=0 (font atlases), NPOT logo 184×104,
  DXT software-decode fallback.
- Font atlas shader must be LIGHTMAP_2D (PA has no .shader scripts;
  vertex-lit default crashed first text draw).
- RitFontList trailing-whitespace EOF, broken `font \`-20` in PA data
  (fallback), bind-file unknown tokens, plain-string exceptions in .urc.

## Not done / blockers to full live menu

- Live beach: shell_start = terrain `.ter` (cracked, 37 patches/18,944
  tris) + water + 284 instanced Granny models + 8 Granny prefabs
  (tent interior, guys, DUKW) + skybox `.gr2`; `.wld` XML placement,
  BSP entity camera poses, shell scripts. Offline prototype:
  `shell_preview.py`, (local capture, not included), analysis `SHELL-RENDER.md`.
  In-engine needs, in order: PA world loader (.wld/.ter/.xmat shim) →
  Granny .gr2 static reader → skinning/animation + camera script.
- Menu polish: hover camera targets are cvar-only until scene exists;
  selected-vs-hover precedence, RAISED border look, `showmenucvar`
  exact stock semantics unpinned; unknown PA widget types
  (SelectionLabel, RadioButton, ServerBrowser, …) skipped;
  `>= TG_MOHTA/MOHTT` expansion gates now also fire for PA=3
  (mostly benign/menu-unreachable; GameSpy/instant-action paths to guard
  before MP work).
- Sound: menu sounds register but sandbox has no audio device;
  untested audibly. Music/radio/ambience not wired.
- Game modules (fgame/cgame/ui libs + QVMs) unbuilt in sandbox
  (flex/bison missing) — needed before gameplay; install
  `flex bison libsdl2-dev` for full build.

## Roadmap (John)

1. Live main menu (current).
2. **Multiplayer maps running** (ahead of SP): 9 Invader maps
   (8 BSPs in pak5: Airfield, Bataan, Bougainville, Bridge, Gavutu,
   Gifu, Matanikau, Wake Island INV — pak5's default_maplist.cfg lists
   exactly those 8 — plus MP_Corregidor_INV, which exists only in the
   patch pak9, full .wld/.ter/.lum set included; verified by listing
   every pak's BSPs 2026-12-11. So the full MP set needs a patched
   install. pak5 also 3,511 DDS / 1,201 gr2 /
   148 tik / 140 hag / 91 scr). Needs EALA v21 BSP collision/vis +
   entity lump (spawnpoints), phase-1 render path at map scale,
   player movement/weapons, listen server. Stock protocol compat later.
3. SP campaign.

## Next slice (recommended)

PA world loader: `.wld` PERSISTENT-prop XML reader + `.ter` leaf meshes
→ static surfaces (macro DDS × inset lightmap), water plane, BSP entity
camera pose; draw terrain+water behind the menu. Then `.gr2` static
meshes (tent/palms/skybox) — that is what the menu actually frames.
