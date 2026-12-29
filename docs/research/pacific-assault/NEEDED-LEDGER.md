# Pacific Assault — needed functions vs extra graphics

John's bar (2026-12-28): fully functional gameplay end-to-end is needed;
graphics extras only after. Campaign holds til last.

## Census classification (80,278 functions, mohpa.exe)

Every census row classified (reproducible classifier + per-row CSV kept
locally with the census; range-inferred = region-level truth, not
per-function; unattributed kept probable, not force-fit):

| Class | Functions | Bytes | Meaning |
|---|---:|---:|---|
| A needed | 39,937 | 4,146,718 | shell/menu, MP, net, gameplay, AI/bots, weapons, collision, sound, scripting, save/config, world loading |
| B extra graphics | 13,236 | 1,001,630 | renderer + Granny glue/model presentation (postfx, shadows, water shader, reflections, facial) |
| C middleware/dead/editor | 27,073 | 2,351,610 | registration/thunks 14,577, Havok 7,007, D3DX/zlib/png, FESL/GameSpy/PunkBuster, editor |
| D campaign-held | 32 | 7,232 | anchored floor only — campaign mass shares fgame with MP/shell and cannot be split per-row from census evidence |

A: fgame 21,230, unattributed-probable 16,488, UI/HUD 791,
platform/FS 450, audio 363, net 257, worlddb 203, physics glue 155.
Substantive (excl. SEH funclets/thunks): A 35,863, B 11,829, C 25,361, D 30.
No %-ported figure exists: PA is built system-level on OpenMoHAA, and
inventing one would be false. Status below is per needed system.

## Needed systems status (this branch)

Wired: shell/menu live render + guys, .rez FS, Granny .gr2+Oodle1,
all 9 MP maps, FFA/Team/Invasion, bots, weapons/MG/mortar, browser/
bookmarks/direct-IP, IRC chat, dedicated server, config/profile.

Wired in this batch: team select auto-push, single logo, START sign
removed, MG manual reload, bush collision pass-through + alpha-card
boxes, class backpacks (corpsman heal, ammotech resupply, engineer
mines/defuse), PA callvote tree, binoculars, Lewis/Boys statweapons,
retail Invasion objective mechanics + spawn sets/pool, Morpheus
dialect (~218 commands; shell+9 MP maps 0 unknown-command compile
errors, was 59–103 per map).

Class backpacks completion (heal-day slice): incapacitated/revive
state (dm_incapacitatedMaxHealth 25, tap-out on Use, finishing-move
only death, morphine revive dm_corpsmanReviveTime), backpack
death-drop + same-type restock + Use-held swap (mp_backpack.scr
caps/class gates, >20 prune), corpsman Fire=self-heal /
Alt-Fire=heal+revive teammate (tutorial-corrected), ammobox pickup
restock, engineer mine stepped-noose + Use defuse/bury, satchel
walk-over defuse, ammotech MG supply, objective plant gated by
engineer backpack with engineer-class plant/disarm speedups
(int-truncated; empty-cvar guard so speedups actually apply).
Client-observed staged (pa_class_test) at 1920x1080 + 1024x768:
heal 40->125, revive 0->125, ammobox pickup +43, backpack
drop/swap, mine place/arm, objective plant need 2s (arm 10/4).
Flagged assumptions: revive health = dm_corpsmanHealAmount capped
(not authored), backpack/ammobox touch radius 48, landmine carry
cap 8, ammobox cap 10, MG reserve cap = maxCount x size, dropped
pack visual is class-item marker not retail *_backpack.gr2.

Invasion/radar (inv+radar slices): all 9 maps complete every
objective end-to-end through real trigger logic via pa_obj_drive
(sv_cheats harness pinning actors into zones; mechanics, timers,
plant/fuse, steal/escape, spawn advancement, win, defuse and
flip-back counter-play all retail paths), client Corregidor
16:9 + Bridge 4:3. ObjectiveStatus widget + radar sub-objective
icons client-verified both aspects (Bougainville); bots distribute
across subs, defender guard rings, arrivals logged. Partial:
unaided bots-only objective progress 1/9 maps (Bridge occupy) —
bot navigation (direct-steer stalls) is the blocker, not objective
mechanics; attacker bot completion unobserved; flag row in
hud_objective_status not visibly rendering; injured/armed radar
icon variants unwired; mp_defuse_bomb/mp_flip_switch retail scripts
error-spam (Morpheus) without blocking completion; occupy-contest
and codebook drop/return not explicitly exercised.

Partial: mine defuse/bury/stepped-noose, satchel defuse, MG supply
wired not observed; organic bot heal/revive unobserved (staged
proof only); bleeding/bandage not modelled; collision fidelity vs
retail Havok; swim specifics (pmove waterlevel from .wld water
volumes wired; retail submerge/gasp/drown aliases absent or
campaign-map-gated, MP water sounds retail-silent except
impact_playerleavewater01); Player Setup preview draw blank.

Shell dialogue/facial: radio + hero-moment dialogue aliases
resolve and play (5 shells client 16:9+4:3, radio track started,
0 alias errors); playsound/say "wait" no longer hangs the script
thread when the alias is map-gated out or no channel is free
(retail data gates e.g. radio_on01 to campaign maps). Jeep-trip
driver dialogue is cut in retail itself (firstTime forced 0,
facial anim TODO commented out) — not re-invented. Player Setup
picker wired from retail data (initDisplayModel /
switchDisplayModel 0/1 / switchDisplayTeam, 11 allied + 10 axis
MP .hag roster, defaults allied_marine1_mp /
axis_marineofficer_MP); preview model draw in the box is still
blank (rendermodel .hag presentation), name/team/arrows work.

Missing/blocked: flamethrower (unfinished retail data — no mapping,
arms, HUD, sounds; wiring would invent stats), Bink playback,
Havok ragdoll/destruction (stubbed by design), medal/rank earning
(criteria not in data, John's ruling: off until researched),
Player Setup preview draw (picker wired, see above),
internet master listing (external: no community master serves
mohpa, secret unregistered).

Graphics extras (B, after gameplay): shadow silhouettes/sun-vis
dapple, postfx cc exact, shader-2.0/FFT water, true normal mapping,
facial/lip playback, sword white blade, filler-card fog/sky edge.

Campaign-held: campaign maps/squad AI/corpsman, campaign Morpheus
objectives/cinematics, campaign save progress. Not built.
