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
// Retail invasion is script-driven: maps/dm/<map>.scr sets
// level.spawnSetCount / level.alliedAttackers /
// level.attackerObjective[] / level.defenderObjective[] and execs
// global/mp_invader.scr, whose progress_objectives() publishes the
// g_invobjno / g_obj<N>_attackers / g_obj<N>_defenders cvars and
// calls teamwin when the last objective falls. The map scripts do
// not execute in this engine yet, so this module parses that same
// retail script text out of the paks and owns the objective state
// natively, publishing the same cvars (plus the HUD/scoreboard
// text the retail .urc menus bind) so HUD, scoreboard and any
// future script execution see retail-shaped state.
//
// Completion is a capture zone at the retail com_inv_obj_<N>
// position when the map script gives a literal one (Airfield gives
// all four): an attacker standing in the zone for pa_obj_holdtime
// seconds completes the objective, a defender in the zone contests
// (pauses) it. Objectives without a literal position (Bataan 2/3
// are entity origins) complete via pa_obj_complete / script
// set_objective_status until the retail objective scripts run.
// Attackers completing the last objective win; the round clock
// (level.dmroundlimit / timelimit) expiring wins for clockside.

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

// Complete the current objective (capture zone, console, script).
// Returns false when invasion is not active or already finished.
bool PA_Invasion_CompleteCurrent(const char *why);

// Retail script command set_objective_status (global/
// mp_objective_status.scr): record one status line and republish.
void PA_Invasion_SetObjectiveStatus(
    int index, int showHealth, int health, int showText, const char *text,
    int showTimer, int updateTimer, float timer, int blinking
);

// Console commands (gamecmds.cpp).
struct gentity_s;
qboolean PA_ObjStatusCommand(gentity_s *ent);
qboolean PA_ObjCompleteCommand(gentity_s *ent);
qboolean PA_ObjResetCommand(gentity_s *ent);
