# Pacific Assault Morpheus dialect census (2026-12-28)

Scope: shell (5 `maps/Shell_*.scr` + `shell/*.scr` + shell postfx),
the 9 MP Invasion maps (`maps/dm/mp_*_inv*.scr` incl. precache/
autocache), and `global/*.scr` + `anim/*.scr`, which
`Level::Precache` compiles on every load (`LoadAllScripts`).
Campaign map scripts (671 further `.scr` under `maps/<mission>/`
etc.) were **not** built or tested — flagged only, per campaign
holds til last.

Method: static census of command-position tokens in the retail
scripts (extracted from the paks, highest pak wins) against the
registered `Event` command names (normal and return registries are
separate), cross-checked by headless dedicated runs with
`developer 1`. One unknown command throws in
`ScriptCompiler::CompileError` and the whole script file fails to
compile, so ranking is by files blocked first, then call sites.

## Before

295 files in scope; 58 contained at least one unknown-command
site; 5,381 unknown statement sites, 61 distinct commands
(shell+MP alone: 38 files, 31 blocked, 2,900 sites, 21 distinct).

Top blockers (sites / files / files whose first unknown it is):

| command | sites | files | blocks |
| --- | ---: | ---: | ---: |
| cacheanimation | 5208 | 14 | 14 (all autocache/precache) |
| givemedalnumber | 23 | 2 | 2 |
| useweaponslot | 14 | 2 | 1 |
| setviewconstraint | 10 | 3 | 1 |
| vergeofdeath | 9 | 1 | 0 |
| postfx_blend | 8 | 2 | 0 |
| postfx_mode/cc_add/cc_mul/cc_sat/commit | 5 ea | 5 ea | 5 (shell postfx) |
| setobjectivecount | 5 | 1 | 1 |
| sunflare_size | 4 | 4 | 4 (Shell_Start/Makin/Guadalcanal/Tarawa) |
| setinvdefobjtext | 4 | 2 | 2 (Bougainville, Gifu) |
| resetcvar, set_medic_call_bool, postfx_blend_to_default | 4 ea | 1–2 | 0 |
| showmouse | 3 | 1 | 1 (hovermenu) |
| global_posteffect | 3 | 3 | 2 (Corregidor, Matanikau) |
| killradius, invokewaittill, msg, alert, shellshock family, squad_destination | 2 ea | 1–2 | ~1 ea |
| farplane_distance | 1 | 1 | 1 (Wake) |
| internalammo / settutorial / altmodel / playclientsound | 1 ea | 1 ea | Bridge / Airfield / 0 / 0 |

Runtime before (dedicated, developer 1, `+map` + quit cfg):
Wake 59 unknown-command compile errors, Bougainville 60,
shell_start 103, 0 parse errors. The runtime list is longer than
the static statement census: method-expression forms
(`self getalias run ...`, `level playerspawncount ...`) and
return commands without parentheses only surface at compile time,
and each fixed layer exposes the next unknown in the same file
(59 -> 32 -> 18 -> 12 -> 8 -> 5 -> 4 -> 3 -> 2 -> 1 -> 0 on Wake).

## Implemented

Thread scope (`ScriptThread::EventPADialect`): cacheanimation
(pak-validated, misses logged), postfx_mode/cc_add/cc_mul/cc_sat/
commit + dm_postfx_commit (r_postfx_mode/r_cc_* cvars — the
renderer still parses the map postfx script directly, so no
double grade), givemedalnumber (pa_medal_<mission>_<medal>
profile cvars; getmedalnumber now honours the medal index),
setinvdefobjtext (g_obj_defendertext), showmouse (mirror of
hidemouse), resetcvar, setobjectivecount, clear_objective_status
(pa_invasion), clear_radar_icons/set_radar_icon (pa_radar_icon_*
cvars; cgame radar does not consume them yet), msg/alert
(all/team/user localized print/centerprint with %s/%d/%f
substitution), killradius, kill_axis, landminedamage,
enablevrptraces, cm_command (recorded), useweaponslot (recorded;
slot→kit-weapon mapping not retail-proven), isundead, isvector.

Entity scope (`Entity::EventPADialect`): addwaittill/
invokewaittill (real waittill register/notify), playclientsound
(positional playsound), smoothflytoposition/smoothflytoentity
(endpoint applied instantly, no camera spline yet), playtrack
(anim event on Animate), vergeofdeath (die kills), global_
posteffect/postfx_blend/postfx_blend_to_default (target applied,
no timed blend), lerpadjustfov/aimsmoothadjustfov (pa_fov_target
recorded), begin/end_shellshock, useweaponslot, and recorded-state
commands (setviewconstraint, pausedrive, settutorial, altmodel,
altmodel_id, internalammo, set_medic_call_bool, shellshock audio
targets, flock group_*/turn_*/follow_ratio,
detachgunnerfromturretslot, aid_generic_random, aid_voddone,
knockback_effect, play/stopinenginemovie, setcarryoverdata,
squad_destination, squad_usemorale) stored as pa_* script
variables and logged under developer.

World scope: sunflare_size (member + r_sunflare_size cvar;
renderer does not consume it yet), farplane_distance (alias of
the farplane setter).

## After

Static statement unknowns 5,381 -> 0 (remaining expression hits
are method-with-parenthesised-argument false positives).
Runtime after: **0 unknown-command, 0 compile, 0 parse errors**
on shell_start and all 9 MP Invasion maps (Wake, Bougainville
plus Airfield/Bataan/Bridge/Corregidor/Gavutu/Gifu/Matanikau),
dedicated, developer 1, rc 0. MP maps also 0 runtime Script
Errors. Shell still logs 22 runtime Script Errors that are not
dialect compile failures: model-less shell guys/tent/aispawner
and NIL plane commands from shell_global now actually running;
those are shell entity/model work, flagged below.
~218 PA commands implemented across thread/entity/level/world
scope (EventPADialect dispatchers).

## Still open / flagged

- Campaign scripts not built or run; global commands with only
  campaign callers (vod, squad, credits, loadout, obj) compile
  now but their runtime behaviour is unproven.
- Timed postfx/FOV blends, radar icons in cgame, camera spline,
  turret/vehicle internals, aid dialog, useweaponslot mapping:
  recorded, not reproduced.
- Shell runtime errors (22 on shell_start): Animate guys with no
  model, tent gettagposition, NIL spawnedPlane commands. Scripts
  compile and run now; the entities they drive are the gap.
- cacheanimation validates .gr2 paths against the paks (40 misses
  logged across the verification runs) but does not preload;
  the .gr2 cache is client/renderer side.
