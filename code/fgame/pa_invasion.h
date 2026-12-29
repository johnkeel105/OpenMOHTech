/*
===========================================================================

Copyright (C) 2026 the OpenMOHTech team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// pa_invasion.h: Pacific Assault Invasion (g_gametype 6) objectives.
//
// Retail invasion is script-driven: maps/dm/<map>.scr (plus
// maps/dm/<map>/objective_<N>.scr on Bataan/Corregidor/Gavutu/
// Matanikau) sets level.spawnSetCount / level.alliedAttackers /
// level.attackerObjective[] / level.defenderObjective[] and execs
// global/mp_invader.scr; each objective is built from the generic
// global modules mp_occupation / mp_multi_occupation /
// mp_destroyable (+ mp_defuse_bomb) / mp_flip_switch /
// mp_retrieve_item, with mp_objective_status publishing the
// status lines and radar icons.  Those scripts do not execute in
// this engine (Morpheus dialect), so this module parses the same
// retail script text out of the paks and owns the state natively:
//
//  - sub-objectives per objective, parsed from the generic-module
//    init calls (occupation timer, multi-occupation, destroyable
//    plant/defuse/fuse + hurt-trigger health, flip-switch
//    countdown, retrieve hold, Bataan codebook carry, Bridge
//    plunger pair, barricade extras).  A destroyable counts
//    toward its objective iff the script sets showObjectiveStatus
//    (true on every counted destroyable in the 9 maps); the rest
//    are barricade extras.  All counted subs must finish
//    (retail parallel-objectives semantics).
//  - spawn-set advancement (mp_invader progress_spawn_set):
//    allies_spawn_<N>/axis_spawn_<N>[_small|_big|_init] targetnames,
//    non-invader spawns disabled, defenders advance at once,
//    attackers after dm_attackerAdvanceDelay (spawning at the old
//    set meanwhile), _small/_big by dm_largePlayerCount, defender
//    retreat offer (g_retreat_*), spawn pool
//    (players * g_spawnmultiple, default 6, min 5, sized 5s after
//    round start; cg_invalliedspawnpool/cg_invaxisspawnpool HUD).
//  - objective status lines + radar icons (mp_objective_status):
//    published as combined pa_objstatus / pa_radar serverinfo
//    cvars, mirrored into ui_hud_objective; compass objective
//    position tracks the first incomplete sub-objective.
//
// Objectives with no parsed counted sub fall back to the old
// capture zone at the retail com_inv_obj_<N> position so a parse
// miss never soft-locks a map.  Attackers completing the last
// objective win; the round clock (level.dmroundlimit / timelimit)
// expiring wins for clockside; a team whose spawn pool is empty
// and whose players are all dead loses.

#pragma once

#include "../qcommon/q_shared.h"

// Called from DM_Manager::InitGame. No-op unless g_gametype == 6
// on a PA invasion map (maps/<mapname>.wld present, _inv name).
void PA_Invasion_Init(void);

// Called every frame from DM_Manager::CheckEndMatch. Returns true
// when the match just ended (win condition fired).
bool PA_Invasion_Tick(void);

bool PA_Invasion_Active(void);

// Objective i (0-based) authored XY for bot route-graph nodes.
// Parses the retail map script on _inv maps even outside Invasion
// gametype (positions only; does not activate objectives).
// Returns false past the last positioned objective.
bool PA_Invasion_ObjectivePos(int i, float *x, float *y);

// Complete the current objective (mechanics, console, script).
// Returns false when invasion is not active or already finished.
bool PA_Invasion_CompleteCurrent(const char *why);

// Bot objective goal: an incomplete counted sub of the current
// objective, distributed across subs by entnum so a team does
// not stack on the first sub (multi-occupation needs bodies on
// every point); defenders get a guard-ring offset around their
// sub, attackers a small jitter on it.  An armed bomb overrides:
// defenders defuse, attackers guard.  useMode: 0 = just be
// there, 1 = hold use in the zone, 2 = press use in the zone.
// False when no goal.
bool PA_Invasion_BotGoal(
    int team, int entnum, float *x, float *y, float *z, int *useMode
);

// Retail script commands (global/mp_objective_status.scr):
// set/clear objective status lines and radar icons.  One
// definition each -- the Morpheus dialect slice's duplicates
// were folded into these (integration).
void PA_Invasion_SetObjectiveStatus(
    int index, int showHealth, int health, int showText, const char *text,
    int showTimer, int updateTimer, float timer, int blinking
);
void PA_Invasion_ClearObjectiveStatus(void);
void PA_Invasion_SetRadarIcon(
    int index, int inUse, int pulsing, float x, float y, const char *texture
);
void PA_Invasion_ClearRadarIcons(void);

// Console commands (gamecmds.cpp).
struct gentity_s;
qboolean PA_ObjStatusCommand(gentity_s *ent);
qboolean PA_ObjCompleteCommand(gentity_s *ent);
qboolean PA_ObjResetCommand(gentity_s *ent);
qboolean PA_ObjSubCommand(gentity_s *ent);
qboolean PA_ObjDriveCommand(gentity_s *ent);
