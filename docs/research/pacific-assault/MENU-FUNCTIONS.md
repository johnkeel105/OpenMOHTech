# Pacific Assault main menu — function scope for a test build

John, 2026-12-11: "we need to make a list of functions for just that menu for a
test build." The menu is a **live render**: the `shell_start` beach scene
(guys on cots, tent, water, sky, planes) running behind the `.urc` menu,
driven by shell scripts. This doc bounds that scope against the 80,278-function
census (`FUNCTIONS.md`). Companion ledger: `menu-functions.csv` (generator:
`menu_scope.py`).

## Headline

| | Functions | % of 80,278 |
|---|---:|---:|
| **MUST** (anchored/propagated rows in menu-core buckets) | **3,498** | 4.4% |
| **SHOULD** (range-inferred region ceilings + support) | **12,981** | 16.2% |
| **Ledger total (ceiling)** | **16,479** | **20.5%** |
| Excluded (gameplay/Havok/net/editor/…) | 63,799 | 79.5% |
| Estimated actually-touched by the menu | ~8,000–13,000 | ~10–16% |

The ledger is a **ceiling**: SHOULD rows are whole link-order regions
(renderer, Granny/model) that the menu draws on heavily but not exhaustively.
MUST rows are string/import-anchored or vtable-propagated. The honest
test-build target is the MUST set plus the parts of the SHOULD regions the
shell scene actually exercises — roughly **a tenth to a sixth of the binary**,
and a much smaller fraction of the *work*, because OpenMoHAA already provides
the skeleton (see per-area equivalents). Against the ~35–45k substantive EA
functions, menu scope is roughly a quarter.

## Method

1. **Asset trace first.** What the menu loads, from the data itself:
   - `maps/Shell_Start.scr` → `shell/shell_global.scr` (34,856 B) →
     `shell/0_1_shell_hovermenu.scr` (31,011 B), `0_1_shell_camera.scr`,
     `0_1_shell_objectmanager.scr`, `shell_radio_playlist.scr`,
     `global/ambient.scr`, `global/gameflow.scr`, `global/obj.scr`,
     `maps/postfx_scripts/shell_START_postfx.scr`.
   - `maps/Shell_Start.wld` XML: 272 `OrientedClientEntityGroup`, 8
     `GrannyPrefab`, 1 `ConvexBrush` (6 faces), `WaterObjectDesc`,
     `PGlobalLight`, `GlobalWorldInfo`; `.wdb` 185 `DBRecord`/`GeomAabb`;
     `.rep` 501 replicant lines; `terrain/shell_start.ter` (817,329 B, pak3);
     `materials/shell_start_{Ocean,Surf,flare,sunflare}.xmat`; lightmap DDS
     under `textures/Lightmaps/shell_start/` (pak4).
   - Guys: `$willy/$jimmy/$frank/$mp1/$mp2` NPCs, hag models
     `allied_{willy,jimmy,frank}_cinematic1`, `allied_marinenormal_cinematic2/3`
     (autocache), shell idle anims (`laydownreadingcycle`, `writinglettercycle`,
     `situpcycle`, `lookingAtCards*`), attached props
     `Shell_{Magazine,PaperPad,Pen,PlayingCards}.gr2`, coffee-steam `.tik` FX,
     `RunRandomPlanes`, radio playlist.
   - UI: `ui/shell_mainmenu.urc` (buttons SinglePlayer/Multiplayer/Options/
     Intelligence/Quit; shaders `textures/shell/B_01_*`, `FE_Box_01`,
     `MOHPA_LOGO_a`; sounds `sound/menu/{scroll,apply}.wav`; font `Arial-14`)
     + submenus `shell_mainmenu_{sp,sp_cont,option,intell,quit,…}` (39
     `shell_mainmenu*` .urc in pak0); `localization/mohpa.csf` (6,518 labels,
     pak10); `fonts/%s.RitualFont` (29 in corpus).
   - Audio: `level.music = "shell_start"`, `sound/amb_stereo/Shell_Start_AMB.mp3`
     (pak2), menu scroll/apply wavs, radio.
   - Post: `postfx_mode 7`, colour-correct mul `0.63 0.548 0.548`, fadein 3.5 s,
     `drawhud 0`, `cv_shell_running=1`, camera `cuecamera`/`cameraidle`/
     `smoothflytoentity` driven by `ui_hovertarget` cvar from button
     `stuffcommand`s.
2. **Census buckets second.** Each asset class maps to a census subsystem;
   whole buckets included only where the menu is the bucket's main consumer
   (UI, platform, worlddb, audio). Mixed buckets (fgame, unattributed,
   registration) included by keyword-anchored rows only
   (`shell|hover|camera|script|listener|anim|entity|prefab|cache|spawn|…`
   in `str_refs`). Renderer and Granny/model regions included whole as SHOULD
   ceilings — row-level proof inside a link-order region isn't defensible.
3. **Priorities.** MUST = anchored/propagated, menu cannot work without the
   capability. SHOULD = region ceiling / polish / support. DEFER = excluded
   table below.

## The list, by area

| Area | MUST | SHOULD | Census basis | OpenMoHAA equivalent |
|---|---:|---:|---|---|
| Boot / FS (.rez) / console / cvar / config | 451 | 1 | platform/FS/console bucket (296 anchored) + setup handshake | **Extend**: qcommon `files.cpp` pk3 FS + `cmd.c`/`cvar.c` exist; add MOPA .rez (spec in REZ.md, proven by rez.py) |
| UI (.urc, widgets, fonts, csf, cursor) | 718 | 79 | UI bucket 795 (406 anchored: `MenuManager`, `UIWidget`) + unattributed `.urc`/`UILayout` rows | **Extend**: `code/uilib` parses .urc; PA dialect adds `virtualdim`, `showmenucvar`, `setselected`, `disabledcvar`, `ui_hovertarget`, shellmenu cvars |
| Renderer (materials, DDS, lightmaps, terrain, sky/water, post) | 612 | 5,654 | renderer bucket 6,266 (365 anchored) | **Extend**: renderergl2 + `tr_image_dds.c` exist; new: .xmat/.mte metamaterials, terrain, water, postfx chain |
| World (.wld/.wdb XML, entity groups, prefabs) | 203 | 0 | worlddb/terrain bucket (90 anchored: `WorldDBClientEntity`, `AntiPortalEntity`) — a floor | **New**: no wld/worlddb in OpenMoHAA; XML is text, parser is straightforward |
| Models/animation (.hag/.gr2, guys' idles) | 497 | 6,475 | Granny glue 497 anchored/propagated + model region ceiling | **New**: tiki/skeletor cover .tik/.skd only; .hag text defs + .gr2 need a loader/skinning path |
| Script subset (shell .scr, camera, NPC idles) | 795 | 331 | fgame keyword-anchored (795 anchored: `Listener`, `ScriptMaster`, cache/anim events) + registration/unattributed keyword rows | **Extend**: fgame Listener/Event/ScriptThread exists; PA events (`anim`, `attachmodel`, `cuecamera`, `smoothflytoentity`, `cameraidle`, `fadein/out`, `drawhud`) to add/verify |
| Audio (menu music, UI sounds, ambient, radio) | 222 | 151 | Miles/audio bucket 363 (222 anchored, incl. `sound/menu/scroll.wav` refs) + Bink glue 10 | **Extend**: OpenAL path exists; Miles/EAX replaced, .mus/ambient/radio logic new |
| Input (mouse hover/click, keys, console) | 0 | 17 | keyword rows only (`showmouse`, widget mouse events) — no census bucket; true input code hides in platform/unattributed | **Exists**: SDL input + cl_input; hover semantics are script/UI-side |
| CRT/STL support | 0 | 273 | anchored CRT/STL floor | Exists (host toolchain) |
| **Total** | **3,498** | **12,981** | | |

Key named anchors the menu actually touches:
- Cvars: `cv_shell_running`, `ui_hovertarget`, `shellmenu_sub`,
  `shellmenu_config`, `shellmenu_root_menu`, `ui_quitscreen`, `cl_playintro`,
  `com_maxfps`, `g_mission`/`g_missionlevel`, `UpdateShellCamera`,
  `ShellDisabled`, `shell_playradio`, `r_screenwidth/height` (newconfig.cfg).
- Commands/events: `pushmenu`, `showmenucvar`, `setselected`, `stuffcommand`,
  `cache`, `cacheanimation`, `anim`, `attachmodel`, `cuecamera`,
  `smoothflytoentity`, `cameraidle`, `fadein`, `fadeout`, `drawhud`,
  `postfx_mode/cc_mul/commit`, `showmouse`/`hidemouse`, widget mouse events
  (`mouse_entered/exited/moved`, `left_mouse_down/up`).
- Classes: `MenuManager`, `UIWidget`, `UILayout`, `Listener`, `ScriptMaster`,
  `ShellCamera`/`func_shellcamera`, `WorldDBClientEntity`,
  `OrientedClientEntityGroup`, `GrannyPrefab`, `WaterObjectDesc`,
  `PGlobalLight`, `AntiPortalEntity`.

## Explicit exclusions (DEFER — not menu)

| Excluded | Functions | Why |
|---|---:|---|
| fgame remainder (AI combat, weapons, player, missions, vehicles) | 20,215 | Menu NPCs only idle; no gameplay |
| Unattributed remainder | 16,453 | Mixed regions; only keyword-anchored rows pulled in — some menu code certainly hides here (see uncertainty) |
| Registration/thunks remainder | 14,533 | Compiler-generated; regenerates from class registry, not hand-ported |
| Havok | 7,007 | No physics in menu scene (ragdoll/vehicles are gameplay) |
| D3DX+zlib/libpng + D3DX | 2,867 | Effect compiler dead weight; compiled shaders consumed, not compiled |
| FESL/net/CRT region + net/protocol | 2,429 | No multiplayer/login in test build (MP button can be present-but-inert) |
| Physics glue | 155 | Havok-facing |
| Editor tools | 72 | In-exe editor, not menu |
| GameSpy / PunkBuster / FESL anchored | 46 | Dead services |
| **Total excluded** | **63,799** | |

Note: Bink (10) is SHOULD, not excluded — only for the intro movie
(`cl_playintro`); skipping intros removes it from MUST scope.

## Uncertainty, honestly

- **Ceilings vs floors.** Renderer (6,266) and Granny/model (6,972) are
  region ceilings; the menu likely touches 40–60% of renderer and 15–25% of
  model/animation. UI (795), platform (451), worlddb (203), audio (363) are
  anchored **floors** — their bulk partly sits in the 16,499 unattributed
  mixed-region functions, so true counts are higher.
- **fgame keyword subset** (1,126 rows) is evidence-based but incomplete:
  script VM core functions without menu keywords in `str_refs` are missed;
  conversely some `Listener`/`anim` rows serve gameplay only.
- Estimated actually-touched: **~8,000–13,000 functions**. The CSV ledger
  (16,479 rows) is the bounded superset to work from; rows carry
  `menu_area` + `priority` + original attribution so MUST-only filtering is
  one grep.

## Test-build acceptance checklist — "the menu works"

Boot / FS / config
- [ ] Own exe (based on OpenMoHAA) dropped in a PA folder boots without mohpa.exe/mohpa_setup.exe
- [ ] All pak0–6,8,9,10.rez mount, highest-pak-wins; missing-data case fails with a clear message, not a crash
- [ ] newconfig.cfg-equivalent read (resolution/refresh), console opens, `cv_shell_running` set

Live beach scene
- [ ] shell_start renders live: terrain, water, sky, tent/props, lightmaps — recognisably the beach, correct camera framing
- [ ] Guys present and idling (Willy reading, Jimmy writing, Frank sit-ups, MPs cards) with attached props
- [ ] Ambient motion: coffee steam, planes, radio/ambient audio, fade-in from black
- [ ] Post colour grade applied (postfx mode 7 / cc_mul) or consciously deferred with a note
- [ ] Camera flies to the right vantage when menu selection changes (hover targets)

UI overlay
- [ ] shell_mainmenu draws: FE_Box, MOHPA logo, SP/MP/Options/Intelligence/Quit buttons with correct art
- [ ] Hover/selected shader states + scroll/apply sounds; mouse cursor visible and tracking
- [ ] Strings from mohpa.csf (not hardcoded), RitualFont/Arial-14 text renders
- [ ] Submenus open: Single Player, Options (video/audio/controls pages), Intelligence, Quit confirm
- [ ] Quit actually exits cleanly; Esc/back navigation works
- [ ] MP button present but inert-or-explained (no FESL/GameSpy in test build)

Non-goals for the test build (explicitly): starting a mission, load/save
actually loading, multiplayer, hero moments/movies playback, stats/medals
data, other shell maps (pearl/makin/guadalcanal/tarawa), gameplay of any kind.
