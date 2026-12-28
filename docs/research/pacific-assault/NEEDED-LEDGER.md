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

Partial: Invasion objective completion not bot/human exercised
end-to-end in sandbox (advancement verified via pa_obj_sub); heal
completion/ammobox pickup wired not observed; revive state, backpack
drop/swap, engineer objective planting speedups, objective-status/
radar widget rendering, shell dialogue/facial, bot steering to
objectives, collision fidelity vs retail Havok, swim specifics.

Missing/blocked: flamethrower (unfinished retail data — no mapping,
arms, HUD, sounds; wiring would invent stats), Bink playback,
Havok ragdoll/destruction (stubbed by design), medal/rank earning
(criteria not in data, John's ruling: off until researched), Player
Setup model preview, internet master listing (external: no community
master serves mohpa, secret unregistered).

Graphics extras (B, after gameplay): shadow silhouettes/sun-vis
dapple, postfx cc exact, shader-2.0/FFT water, true normal mapping,
facial/lip playback, sword white blade, filler-card fog/sky edge.

Campaign-held: campaign maps/squad AI/corpsman, campaign Morpheus
objectives/cinematics, campaign save progress. Not built.
