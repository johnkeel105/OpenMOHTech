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

// pa_invasion.cpp: see pa_invasion.h.

#include "pa_invasion.h"
#include "g_local.h"
#include "level.h"
#include "player.h"
#include "dm_manager.h"
#include "gamecvars.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define PA_MAX_OBJECTIVES 4
#define PA_MAX_STATUS     9

typedef struct {
    char  attackerText[MAX_QPATH];
    char  defenderText[MAX_QPATH];
    float pos[2];
    bool  hasPos;
    bool  completed;
    // Retail scripts also publish positions from entity origins
    // (Bataan: $obj2_codebook_1, $obj3_escape_trigger); the
    // targetname is parsed from the script and resolved against
    // spawned entities until it lands.
    char  posTarget[MAX_QPATH];
} pa_objective_t;

static bool           pa_active;
static bool           pa_finished;
static int            pa_numObjectives;
static int            pa_current; // 1-based, numObjectives+1 = done
static int            pa_alliedAttackers;
static int            pa_clockSide; // TEAM_ALLIES / TEAM_AXIS / TEAM_NONE
static int            pa_roundLimitMin;
static float          pa_startTime;
static float          pa_holdProgress;
static float          pa_lastTick;
static pa_objective_t pa_objectives[PA_MAX_OBJECTIVES];
static char           pa_statusText[PA_MAX_STATUS][MAX_QPATH];

static void PA_ResolveObjectivePositions(void);

static int PA_AttackerTeam(void)
{
    return pa_alliedAttackers ? TEAM_ALLIES : TEAM_AXIS;
}

static int PA_DefenderTeam(void)
{
    return pa_alliedAttackers ? TEAM_AXIS : TEAM_ALLIES;
}

static const char *PA_Localize(const char *key)
{
    const char *text;

    if (!key || !*key) {
        return "";
    }
    text = gi.LV_ConvertString(key);
    return (text && *text) ? text : key;
}

// Objective cvars are SERVERINFO so clients (HUD/scoreboard .urc
// linkcvars, cg_servercmds) receive them like retail updategameinfo.
static void PA_SetCvar(const char *name, const char *value)
{
    gi.Cvar_Get(name, "", CVAR_SERVERINFO);
    gi.cvar_set(name, value);
}

static void PA_Publish(void)
{
    int         i;
    char        name[64];
    const char *currentText;
    char        hudText[256];

    if (!pa_active) {
        return;
    }

    PA_SetCvar("g_num_objectives", va("%d", pa_numObjectives));
    PA_SetCvar("g_invobjno", va("%d", pa_current));
    PA_SetCvar("g_invcurrentobjective", va("%d", pa_current));
    PA_SetCvar("g_allied_side", pa_alliedAttackers ? "1" : "0");
    PA_SetCvar("g_obj_attackername", pa_alliedAttackers ? "Allied Objectives" : "Axis Objectives");
    PA_SetCvar("g_obj_defendername", pa_alliedAttackers ? "Axis Objectives" : "Allied Objectives");

    for (i = 1; i <= PA_MAX_OBJECTIVES; i++) {
        const pa_objective_t *obj = (i <= pa_numObjectives) ? &pa_objectives[i - 1] : NULL;

        // Retail mp_invader.scr only fills the current objective's
        // attacker/defender strings.  Filling all of them (plus the
        // allied/axis duplicates below) overflowed the 1350-byte
        // serverinfo and dropped g_gametype; the only consumer
        // (cl_ui objective line) reads the current objective, and
        // the scoreboard reads the allied/axis texts.  Empty
        // values are dropped from the info string entirely.
        Com_sprintf(name, sizeof(name), "g_obj%d_attackers", i);
        PA_SetCvar(name, (obj && i == pa_current) ? obj->attackerText : "");
        Com_sprintf(name, sizeof(name), "g_obj%d_defenders", i);
        PA_SetCvar(name, (obj && i == pa_current) ? obj->defenderText : "");
        Com_sprintf(name, sizeof(name), "g_obj_alliedtext%d", i);
        PA_SetCvar(
            name,
            obj ? (pa_alliedAttackers ? obj->attackerText : obj->defenderText) : ""
        );
        Com_sprintf(name, sizeof(name), "g_obj_axistext%d", i);
        PA_SetCvar(
            name,
            obj ? (pa_alliedAttackers ? obj->defenderText : obj->attackerText) : ""
        );

        // hud_objective.urc / hud_objective_status.urc flag labels.
        Com_sprintf(name, sizeof(name), "cg_show_dmobj%d", i);
        PA_SetCvar(name, obj ? "1" : "0");
        // One-char flag codes, expanded client-side in
        // CG_ParseServerinfo: the full texture paths (4 x ~70
        // bytes) were a third of the serverinfo overflow.
        // a/x = allies/axis flag, A/X = current objective (_bam).
        Com_sprintf(name, sizeof(name), "invader_obj%d_flag", i);
        if (!obj) {
            PA_SetCvar(name, "");
        } else if (obj->completed) {
            PA_SetCvar(name, pa_alliedAttackers ? "a" : "x");
        } else if (i == pa_current) {
            PA_SetCvar(name, pa_alliedAttackers ? "X" : "A");
        } else {
            PA_SetCvar(name, pa_alliedAttackers ? "x" : "a");
        }
        if (obj && obj->hasPos) {
            Com_sprintf(name, sizeof(name), "com_inv_obj_%d", i);
            PA_SetCvar(name, va("%.0f %.0f", obj->pos[0], obj->pos[1]));
        }
    }

    // HUD/scoreboard labels localize linkcvar values that are
    // retail keys (AIRFIELD:offenseObj1) client-side, so publish
    // the raw key like retail, not a composed sentence.
    if (pa_finished) {
        currentText = (pa_current > pa_numObjectives) ? "Objectives complete" : "Objectives failed";
        Com_sprintf(hudText, sizeof(hudText), "%s", currentText);
    } else if (pa_current >= 1 && pa_current <= pa_numObjectives) {
        Com_sprintf(
            hudText, sizeof(hudText), "%s", pa_objectives[pa_current - 1].attackerText
        );
    } else {
        hudText[0] = 0;
    }
    PA_SetCvar("ui_hud_objective", hudText);
    // ui_scoreboard_objective duplicates hudText; cgame mirrors
    // it client-side instead of spending serverinfo bytes twice.
    PA_SetCvar("ui_scoreboard_team_icon", pa_alliedAttackers ? "a" : "x");

    // Compass/current-objective configstrings (existing AA path).
    for (i = 0; i < pa_numObjectives && i < MAX_OBJECTIVES; i++) {
        char info[512];

        info[0] = 0;
        Info_SetValueForKey(
            info,
            "flags",
            va("%d", pa_objectives[i].completed ? OBJ_FLAG_COMPLETED
                    : (i + 1 == pa_current)   ? OBJ_FLAG_CURRENT
                                              : OBJ_FLAG_NONE)
        );
        Info_SetValueForKey(info, "text", PA_Localize(pa_objectives[i].attackerText));
        Info_SetValueForKey(
            info,
            "loc",
            va("%f %f %f", pa_objectives[i].pos[0], pa_objectives[i].pos[1], 0.0f)
        );
        gi.setConfigstring(CS_OBJECTIVES + i, info);
    }
    gi.setConfigstring(
        CS_CURRENT_OBJECTIVE, va("%d", pa_finished ? -1 : pa_current - 1)
    );
}

// --- retail map script parsing -------------------------------------
// Deliberately a text scan, not script execution: the assignments
// below are the whole objective contract of maps/dm/<map>.scr.

static const char *PA_FindAssign(const char *text, const char *needle)
{
    const char *p = text;

    while ((p = strstr(p, needle)) != NULL) {
        const char *eq = strchr(p, '=');

        if (eq && eq - p < 64) {
            return eq + 1;
        }
        p += strlen(needle);
    }
    return NULL;
}

static bool PA_ParseIntAssign(const char *text, const char *needle, int *out)
{
    const char *p = PA_FindAssign(text, needle);

    if (!p) {
        return false;
    }
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    if (!isdigit((unsigned char)*p) && *p != '-') {
        return false; // e.g. dmroundlimit = int(getcvar(...))
    }
    *out = atoi(p);
    return true;
}

static bool PA_ParseStringAssign(const char *text, const char *needle, char *out, int outSize)
{
    const char *p = PA_FindAssign(text, needle);
    const char *end;
    int         len;

    if (!p) {
        return false;
    }
    p = strchr(p, '"');
    if (!p) {
        return false;
    }
    p++;
    end = strchr(p, '"');
    if (!end) {
        return false;
    }
    len = (int)(end - p);
    if (len >= outSize) {
        len = outSize - 1;
    }
    memcpy(out, p, len);
    out[len] = 0;
    return true;
}

static void PA_ParseMapScript(const char *mapname)
{
    char  path[MAX_QPATH];
    void *buffer = NULL;
    long  length;
    char *text;
    int   i, value;

    // Defaults match Bataan; the script overrides what it sets.
    pa_numObjectives   = 3;
    pa_alliedAttackers = 1;
    pa_clockSide       = TEAM_AXIS;
    pa_roundLimitMin   = 0;

    Com_sprintf(path, sizeof(path), "maps/%s.scr", mapname);
    length = gi.FS_ReadFile(path, &buffer, qtrue);
    if (length <= 0 || !buffer) {
        gi.Printf("PA_Invasion: no retail map script %s, using defaults\n", path);
        return;
    }
    text = (char *)buffer;

    if (PA_ParseIntAssign(text, "level.spawnSetCount", &value) && value > 0) {
        pa_numObjectives = value > PA_MAX_OBJECTIVES ? PA_MAX_OBJECTIVES : value;
    }
    if (PA_ParseIntAssign(text, "level.alliedAttackers", &value)) {
        pa_alliedAttackers = value ? 1 : 0;
    }
    if (PA_ParseIntAssign(text, "level.dmroundlimit", &value) && value > 0) {
        pa_roundLimitMin = value;
    }
    {
        const char *p = PA_FindAssign(text, "level.clockside");

        if (p) {
            while (*p && isspace((unsigned char)*p)) {
                p++;
            }
            if (!Q_stricmpn(p, "allies", 6)) {
                pa_clockSide = TEAM_ALLIES;
            } else if (!Q_stricmpn(p, "axis", 4)) {
                pa_clockSide = TEAM_AXIS;
            } else {
                pa_clockSide = TEAM_NONE; // kills / draw
            }
        }
    }

    for (i = 1; i <= PA_MAX_OBJECTIVES; i++) {
        char needle[64];
        char posText[64];

        Com_sprintf(needle, sizeof(needle), "level.attackerObjective[%d]", i);
        PA_ParseStringAssign(
            text, needle, pa_objectives[i - 1].attackerText, sizeof(pa_objectives[i - 1].attackerText)
        );
        Com_sprintf(needle, sizeof(needle), "level.defenderObjective[%d]", i);
        PA_ParseStringAssign(
            text, needle, pa_objectives[i - 1].defenderText, sizeof(pa_objectives[i - 1].defenderText)
        );
        // Literal compass/capture positions only:
        // setcvar "com_inv_obj_1" "5699 584". Entity-origin
        // assignments (local.Obj3Origin) don't parse as numbers.
        Com_sprintf(needle, sizeof(needle), "\"com_inv_obj_%d\"", i);
        {
            const char *p = strstr(text, needle);

            if (p) {
                p += strlen(needle);
                p = strchr(p, '"');
                if (p) {
                    const char *end = strchr(p + 1, '"');
                    int         len = end ? (int)(end - (p + 1)) : 0;

                    if (len > 0 && len < (int)sizeof(posText)) {
                        memcpy(posText, p + 1, len);
                        posText[len] = 0;
                        if (sscanf(
                                posText,
                                "%f %f",
                                &pa_objectives[i - 1].pos[0],
                                &pa_objectives[i - 1].pos[1]
                            ) == 2) {
                            pa_objectives[i - 1].hasPos = true;
                        }
                    }
                }
            }
        }
        if (!pa_objectives[i - 1].hasPos) {
            // local.Obj3Origin = "" + $obj3_escape_trigger.origin[0]
            // + " " + $obj3_escape_trigger.origin[1]
            // setcvar "com_inv_obj_3" local.Obj3Origin
            char        objNeedle[32];
            const char *p;

            Com_sprintf(objNeedle, sizeof(objNeedle), "Obj%dOrigin", i);
            p = text;
            while ((p = strstr(p, objNeedle)) != NULL) {
                const char *dollar = strchr(p, '$');
                const char *dot    = dollar ? strstr(dollar, ".origin") : NULL;
                int         len    = (dollar && dot) ? (int)(dot - (dollar + 1)) : 0;

                if (len > 0 && len < MAX_QPATH && dot - p < 128) {
                    memcpy(pa_objectives[i - 1].posTarget, dollar + 1, len);
                    pa_objectives[i - 1].posTarget[len] = 0;
                    break;
                }
                p += strlen(objNeedle);
            }
        }
        if (!*pa_objectives[i - 1].attackerText) {
            Com_sprintf(
                pa_objectives[i - 1].attackerText,
                sizeof(pa_objectives[i - 1].attackerText),
                "Objective %d",
                i
            );
        }
        if (!*pa_objectives[i - 1].defenderText) {
            Com_sprintf(
                pa_objectives[i - 1].defenderText,
                sizeof(pa_objectives[i - 1].defenderText),
                "Defend objective %d",
                i
            );
        }
    }

    gi.FS_FreeFile(buffer);
    gi.Printf(
        "PA_Invasion: parsed %s: %d objectives, %s attack, clockside %s, roundlimit %d\n",
        path,
        pa_numObjectives,
        pa_alliedAttackers ? "allies" : "axis",
        pa_clockSide == TEAM_ALLIES ? "allies" : pa_clockSide == TEAM_AXIS ? "axis" : "none",
        pa_roundLimitMin
    );
}

void PA_Invasion_Init(void)
{
    const char *mapname = level.mapname.c_str();
    int         i;

    pa_active   = false;
    pa_finished = false;
    pa_current  = 1;
    pa_holdProgress = 0;
    pa_lastTick     = 0;
    memset(pa_objectives, 0, sizeof(pa_objectives));
    memset(pa_statusText, 0, sizeof(pa_statusText));

    // PA gametype 6 is Invasion; AA/Spearhead gametype 6 is
    // Liberation. The .wld placement file only exists for PA maps.
    if (g_gametype->integer != 6 || !strstr(mapname, "_inv") && !strstr(mapname, "_INV")
        || gi.FS_ReadFile(va("maps/%s.wld", mapname), NULL, qtrue) == -1) {
        /* Clear every objective cvar a previous Invasion map
           published: serverinfo persists across map changes, so
           FFA/TDM after Invasion kept the objective HUD/flags. */
        PA_SetCvar("g_num_objectives", "0");
        PA_SetCvar("g_invobjno", "0");
        PA_SetCvar("g_invcurrentobjective", "0");
        PA_SetCvar("ui_hud_objective", "");
        for (i = 1; i <= PA_MAX_OBJECTIVES; i++) {
            char name[64];
            Com_sprintf(name, sizeof(name), "g_obj%d_attackers", i);
            PA_SetCvar(name, "");
            Com_sprintf(name, sizeof(name), "g_obj%d_defenders", i);
            PA_SetCvar(name, "");
            Com_sprintf(name, sizeof(name), "g_obj_alliedtext%d", i);
            PA_SetCvar(name, "");
            Com_sprintf(name, sizeof(name), "g_obj_axistext%d", i);
            PA_SetCvar(name, "");
            Com_sprintf(name, sizeof(name), "cg_show_dmobj%d", i);
            PA_SetCvar(name, "0");
            Com_sprintf(name, sizeof(name), "invader_obj%d_flag", i);
            PA_SetCvar(name, "");
        }
        gi.setConfigstring(CS_CURRENT_OBJECTIVE, "-1");
        return;
    }

    gi.Cvar_Get("pa_obj_radius", "256", 0);
    gi.Cvar_Get("pa_obj_holdtime", "5", 0);

    PA_ParseMapScript(mapname);
    pa_active    = true;
    PA_ResolveObjectivePositions();
    /* Round clock starts when the round goes active (both teams
       in), not at map init: waiting-for-players / connect time
       used to eat the clock and expire it on round start. */
    pa_startTime = 0;

    for (i = 0; i < pa_numObjectives; i++) {
        gi.Printf(
            "PA_Invasion: objective %d/%d attackers \"%s\" defenders \"%s\" pos %s\n",
            i + 1,
            pa_numObjectives,
            PA_Localize(pa_objectives[i].attackerText),
            PA_Localize(pa_objectives[i].defenderText),
            pa_objectives[i].hasPos
                ? va("(%.0f %.0f)", pa_objectives[i].pos[0], pa_objectives[i].pos[1])
                : "(none, pa_obj_complete)"
        );
    }
    PA_Publish();
}

bool PA_Invasion_Active(void)
{
    return pa_active && !pa_finished;
}

bool PA_Invasion_ObjectivePos(int i, float *x, float *y)
{
    static char parsedMap[MAX_QPATH];
    const char *mapname = level.mapname.c_str();
    if (!pa_active && Q_stricmp(parsedMap, mapname)) {
        Q_strncpyz(parsedMap, mapname, sizeof(parsedMap));
        if ((strstr(mapname, "_inv") || strstr(mapname, "_INV"))
            && gi.FS_ReadFile(va("maps/%s.wld", mapname), NULL, qtrue) != -1) {
            PA_ParseMapScript(mapname);
            PA_ResolveObjectivePositions();
        }
    }
    if (i < 0 || i >= pa_numObjectives || !pa_objectives[i].hasPos) {
        return false;
    }
    *x = pa_objectives[i].pos[0];
    *y = pa_objectives[i].pos[1];
    return true;
}

static void PA_Finish(int winningTeam, const char *why)
{
    if (pa_finished) {
        return;
    }
    pa_finished = true;
    PA_Publish();
    gi.Printf(
        "PA_Invasion: %s win (%s) at objective %d/%d\n",
        winningTeam == TEAM_ALLIES ? "allies" : winningTeam == TEAM_AXIS ? "axis" : "none",
        why,
        pa_current > pa_numObjectives ? pa_numObjectives : pa_current,
        pa_numObjectives
    );
    G_CenterPrintToAllClients(
        va("\n\n\n%s\n",
           winningTeam == TEAM_ALLIES ? "Allies win!"
           : winningTeam == TEAM_AXIS ? "Axis win!"
                                      : "Draw!")
    );
    dmManager.TeamWin(winningTeam);
}

bool PA_Invasion_CompleteCurrent(const char *why)
{
    if (!pa_active || pa_finished || pa_current < 1 || pa_current > pa_numObjectives) {
        return false;
    }
    pa_objectives[pa_current - 1].completed = true;
    gi.Printf(
        "PA_Invasion: objective %d/%d complete (%s): \"%s\"\n",
        pa_current,
        pa_numObjectives,
        why,
        PA_Localize(pa_objectives[pa_current - 1].attackerText)
    );
    G_PrintToAllClients(
        va("Objective %d/%d complete: %s\n",
           pa_current,
           pa_numObjectives,
           PA_Localize(pa_objectives[pa_current - 1].attackerText))
    );
    pa_current++;
    pa_holdProgress = 0;
    if (pa_current > pa_numObjectives) {
        PA_Finish(PA_AttackerTeam(), "all objectives complete");
    } else {
        PA_Publish();
        G_CenterPrintToAllClients(
            va("\n\n\nObjective %d/%d: %s\n",
               pa_current,
               pa_numObjectives,
               PA_Localize(pa_objectives[pa_current - 1].attackerText))
        );
    }
    return true;
}

static void PA_ResolveObjectivePositions(void)
{
    int i;

    for (i = 0; i < pa_numObjectives; i++) {
        Entity *ent;

        if (pa_objectives[i].hasPos || !pa_objectives[i].posTarget[0]) {
            continue;
        }
        ent = G_FindTarget(NULL, pa_objectives[i].posTarget);
        if (ent) {
            pa_objectives[i].pos[0] = ent->origin.x;
            pa_objectives[i].pos[1] = ent->origin.y;
            pa_objectives[i].hasPos = true;
            gi.Printf(
                "PA_Invasion: objective %d pos (%.0f %.0f) from $%s.origin\n",
                i + 1,
                pa_objectives[i].pos[0],
                pa_objectives[i].pos[1],
                pa_objectives[i].posTarget
            );
            PA_Publish();
        }
    }
}

bool PA_Invasion_Tick(void)
{
    float dt;
    int   limitMin;

    if (!pa_active || pa_finished) {
        return false;
    }
    PA_ResolveObjectivePositions();
    dt          = level.time - pa_lastTick;
    pa_lastTick = level.time;
    if (dt < 0 || dt > 1.0f) {
        dt = 0;
    }

    if (!dmManager.IsGameActive()) {
        return false; /* warmup: no clock, no capture progress */
    }
    if (!pa_startTime) {
        pa_startTime = level.time;
        gi.Printf("PA_Invasion: round clock started at %.1f\n", pa_startTime);
    }

    // Round clock: retail dmroundlimit, else server timelimit.
    limitMin = pa_roundLimitMin;
    if (!limitMin && timelimit) {
        limitMin = timelimit->integer;
    }
    if (limitMin > 0
        && level.time - pa_startTime >= limitMin * 60.0f) {
        PA_Finish(pa_clockSide, "round clock expired");
        return true;
    }

    // Capture zone at the retail objective position.
    if (pa_current >= 1 && pa_current <= pa_numObjectives
        && pa_objectives[pa_current - 1].hasPos && dt > 0) {
        const float radius   = gi.Cvar_Get("pa_obj_radius", "256", 0)->value;
        const float holdTime = gi.Cvar_Get("pa_obj_holdtime", "5", 0)->value;
        bool        attackerIn = false;
        bool        defenderIn = false;
        int         i;

        for (i = 0; i < game.maxclients; i++) {
            gentity_t *ent = &g_entities[i];
            Player    *player;
            float      dx, dy;

            if (!ent->inuse || !ent->client || !ent->entity) {
                continue;
            }
            player = (Player *)ent->entity;
            if (player->IsSpectator() || player->deadflag != DEAD_NO) {
                continue;
            }
            dx = player->origin[0] - pa_objectives[pa_current - 1].pos[0];
            dy = player->origin[1] - pa_objectives[pa_current - 1].pos[1];
            if (dx * dx + dy * dy > radius * radius) {
                continue;
            }
            if ((int)player->GetTeam() == PA_AttackerTeam()) {
                attackerIn = true;
            } else if ((int)player->GetTeam() == PA_DefenderTeam()) {
                defenderIn = true;
            }
        }

        if (attackerIn && !defenderIn) {
            pa_holdProgress += dt;
            if (pa_holdProgress >= holdTime) {
                PA_Invasion_CompleteCurrent("capture zone held");
                return pa_finished;
            }
        } else if (!attackerIn && pa_holdProgress > 0) {
            pa_holdProgress -= dt;
            if (pa_holdProgress < 0) {
                pa_holdProgress = 0;
            }
        }
        // Defender present = contested: progress pauses.
    }
    return false;
}

void PA_Invasion_SetObjectiveStatus(
    int index, int showHealth, int health, int showText, const char *text,
    int showTimer, int updateTimer, float timer, int blinking
)
{
    gi.Printf(
        "PA_Invasion: set_objective_status %d health %d/%d text \"%s\" timer %d/%.1f blink %d\n",
        index,
        showHealth ? health : -1,
        showHealth,
        (showText && text) ? text : "",
        showTimer,
        timer,
        blinking
    );
    (void)updateTimer;
    if (index >= 0 && index < PA_MAX_STATUS && showText && text) {
        Q_strncpyz(pa_statusText[index], PA_Localize(text), sizeof(pa_statusText[index]));
        if (pa_active && !pa_finished) {
            PA_SetCvar("ui_hud_objective", pa_statusText[index]);
        }
    }
}

qboolean PA_ObjStatusCommand(gentity_t *ent)
{
    int i;

    (void)ent;
    if (!pa_active) {
        gi.Printf("pa_obj_status: invasion not active (g_gametype %d, map %s)\n",
                  g_gametype->integer, level.mapname.c_str());
        return qtrue;
    }
    gi.Printf(
        "pa_obj_status: map %s objective %d/%d %s attack, hold %.1f, finished %d\n",
        level.mapname.c_str(),
        pa_current,
        pa_numObjectives,
        pa_alliedAttackers ? "allies" : "axis",
        pa_holdProgress,
        pa_finished ? 1 : 0
    );
    for (i = 0; i < pa_numObjectives; i++) {
        gi.Printf(
            "  %d. [%s] \"%s\" / \"%s\" pos %s\n",
            i + 1,
            pa_objectives[i].completed ? "done" : (i + 1 == pa_current) ? "current" : "pending",
            PA_Localize(pa_objectives[i].attackerText),
            PA_Localize(pa_objectives[i].defenderText),
            pa_objectives[i].hasPos ? va("(%.0f %.0f)", pa_objectives[i].pos[0], pa_objectives[i].pos[1])
                                    : "(none)"
        );
    }
    return qtrue;
}

qboolean PA_ObjCompleteCommand(gentity_t *ent)
{
    (void)ent;
    if (!PA_Invasion_CompleteCurrent("pa_obj_complete")) {
        gi.Printf("pa_obj_complete: no active objective to complete\n");
    }
    return qtrue;
}

qboolean PA_ObjResetCommand(gentity_t *ent)
{
    (void)ent;
    PA_Invasion_Init();
    gi.Printf("pa_obj_reset: objectives reset\n");
    return qtrue;
}
