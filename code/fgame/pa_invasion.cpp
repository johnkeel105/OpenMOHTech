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

// pa_invasion.cpp: see pa_invasion.h.  Retail references below are
// to the pak scripts global/mp_invader.scr, mp_occupation.scr,
// mp_multi_occupation.scr, mp_destroyable.scr, mp_defuse_bomb.scr,
// mp_flip_switch.scr, mp_retrieve_item.scr and
// mp_objective_status.scr, and configs/InvaderServer.cfg for the
// cvar defaults.

#include "pa_invasion.h"
#include "g_local.h"
#include "level.h"
#include "player.h"
#include "playerstart.h"
#include "dm_manager.h"
#include "gamecvars.h"
#include "weaputils.h"
#include "worldspawn.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PA_MAX_OBJECTIVES 4
#define PA_MAX_STATUS     9
#define PA_MAX_SUBS       64
#define PA_MAX_TRIGGERS   8
#define PA_MAX_CLIENTS    64

enum pa_subtype_t {
    PA_SUB_OCCUPY,      // mp_occupation: attacker in trigger for timer
    PA_SUB_MULTI_OCCUPY,// mp_multi_occupation: all triggers held
    PA_SUB_DESTROY,     // mp_destroyable: bomb plant and/or hurt health
    PA_SUB_FLIP,        // mp_flip_switch: press, countdown, defender cancels
    PA_SUB_RETRIEVE,    // mp_retrieve_item: hold use in trigger
    PA_SUB_STEAL,       // Bataan codebook: touch to steal (random of 3)
    PA_SUB_ESCAPE,      // Bataan codebook: carrier reaches escape trigger
    PA_SUB_PLUNGER      // Bridge: both plunger bombs armed + use plunger
};

typedef struct {
    pa_subtype_t type;
    int          objective; // 1-based; 0 = barricade extra
    bool         counted;   // must finish for the objective to complete
    bool         done;
    char         name[MAX_QPATH];       // receiver / trigger targetname
    char         statusName[MAX_QPATH]; // objectiveStatusName / zonename
    char         trigger[PA_MAX_TRIGGERS][MAX_QPATH];
    int          numTriggers;
    char         hurtName[MAX_QPATH];
    char         bombName[MAX_QPATH];
    char         itemName[MAX_QPATH];
    int          team;      // acting team (occupier / bomb owner / retriever)
    float        timer;     // occupy / flip countdown / retrieve seconds
    float        fuseTime, armTime, disarmTime;
    float        brinkHealth; // hurt-trigger damage pool (default 2100)
    bool         exclusive;   // occupation: defender presence resets
    bool         removeItem;  // retrieve: hide item on success
    bool         usePlunger;  // destroy: armed bomb waits for plunger
    int          pair;        // flip pair / plunger bomb subs, -1 none
    int          statusNum;   // 1..9 while its objective is current

    // runtime
    float        pos[3];
    bool         hasPos;
    float        countdown;   // occupy/flip seconds left, -1 idle
    bool         threatened;  // flip: switch thrown by attackers
    bool         armed;       // destroy: bomb planted
    bool         wasArmed;    // destroy: armed at least once (status text)
    float        fuseLeft;
    int          actor;       // client planting/defusing/retrieving, -1
    float        actorProgress;
    bool         actorDefusing;
    float        healthLeft;  // hurt pool remaining (status %)
    bool         hurtInit;
    float        hurtStartHealth;
    float        receiverStartHealth;
    int          carrier;     // steal/escape: client carrying, -1
    bool         dropped;     // steal: codebook dropped where carrier died
    float        dropPos[3];
} pa_sub_t;

typedef struct {
    char  attackerText[MAX_QPATH];
    char  defenderText[MAX_QPATH];
    float pos[2];
    bool  hasPos;
    bool  completed;
    char  posTarget[MAX_QPATH];
} pa_objective_t;

typedef struct {
    bool  show;
    int   showHealth, health;
    char  text[MAX_QPATH];
    int   showTimer, blinking;
    float timer;     // seconds remaining when set (updateTimer)
    float timerSetAt;
    bool  updateTimer;
    bool  radarShow, radarPulsing;
    float radarX, radarY;
    char  radarTexture[MAX_QPATH];
} pa_status_t;

static bool           pa_active;
static bool           pa_drive;    // pa_obj_drive harness
static int            pa_driveSub; // sub index being driven
static bool           pa_finished;
static int            pa_numObjectives;
static int            pa_current; // 1-based, numObjectives+1 = done
static int            pa_alliedAttackers;
static int            pa_clockSide;
static int            pa_roundLimitMin;
static float          pa_startTime;
static float          pa_lastTick;
static float          pa_holdProgress; // capture-zone fallback
static pa_objective_t pa_objectives[PA_MAX_OBJECTIVES];
static pa_sub_t       pa_subs[PA_MAX_SUBS];
static int            pa_numSubs;
static pa_status_t    pa_status[PA_MAX_STATUS];

// script tuning vars (level.explosiveFuseTime etc.), retail defaults
static float pa_fuseTime, pa_armTime, pa_disarmTime;
static float pa_shortFuseTime, pa_shortArmTime, pa_shortDisarmTime;
static int   pa_spawnMultipleLevel; // level.spawnmultiple, 0 unset

// spawn sets / pool / retreat
static int   pa_spawnSet[2];       // enabled set per team (ALLIES/AXIS idx)
static int   pa_spawnSetWanted;    // set the current objective uses
static float pa_attackerAdvanceAt; // level.time attackers switch sets
static bool  pa_hasSpawnSets;
static bool  pa_initSpawnSet;      // _init spawns exist (Bridge)
static int   pa_pool[2];           // respawns left per team, -1 unsized
static int   pa_poolDeaths[2];     // deaths before sizing
static bool  pa_poolSized;
static float pa_lastStatusRefresh;
static float pa_retreatUntil;      // defender retreat offer expiry
static int   pa_retreatTeam;

// per-client tracking
static bool  pa_prevAlive[PA_MAX_CLIENTS];
static bool  pa_prevUse[PA_MAX_CLIENTS];
/* explosive packs live in player.cpp weapon state, shared
   with backpack swap */
extern int PA_PlayerExplosivePacks(int entnum);

static void PA_ResolveObjectivePositions(void);
static void PA_Publish(void);
static void PA_ApplySpawnSets(void);
static void PA_ProgressSpawnSet(int setNo);
static void PA_RefreshStatus(void);
static void PA_CompleteSub(pa_sub_t *sub, const char *why);
static void PA_DriveTick(void);
static Entity *PA_FindEnt(const char *targetname);

static int PA_TeamIdx(int team)
{
    return team == TEAM_AXIS ? 1 : 0;
}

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

static float PA_CvarFloat(const char *name, float def)
{
    cvar_t *cv = gi.Cvar_Get(name, va("%g", def), 0);
    /* Retail dm_* cvars ship empty and the MP menus bind
       several, creating them empty before first read;
       empty means unset, use the retail default (same
       guard as PA_ClassCvar in player.cpp).  Without it
       dm_combatclassesenabled read 0 and the engineer
       plant/disarm speedups never applied. */
    return cv && cv->string[0] ? cv->value : def;
}

static int PA_CvarInt(const char *name, int def)
{
    cvar_t *cv = gi.Cvar_Get(name, va("%d", def), 0);
    return cv && cv->string[0] ? cv->integer : def;
}

// Objective cvars are SERVERINFO so clients (HUD/scoreboard .urc
// linkcvars, cg_servercmds) receive them like retail updategameinfo.
static void PA_SetCvar(const char *name, const char *value)
{
    if (!*value && !gi.Cvar_Find(name)) {
        return; // never created: client default is already empty
    }
    gi.Cvar_Get(name, "", CVAR_SERVERINFO);
    gi.cvar_set(name, value);
}

static Player *PA_ClientPlayer(int i)
{
    gentity_t *ent;

    if (i < 0 || i >= game.maxclients || i >= PA_MAX_CLIENTS) {
        return NULL;
    }
    ent = &g_entities[i];
    if (!ent->inuse || !ent->client || !ent->entity) {
        return NULL;
    }
    return (Player *)ent->entity;
}

static bool PA_PlayerAlive(Player *player)
{
    extern bool PA_PlayerIncapacitated(int entnum);
    return player && !player->IsSpectator() && player->deadflag == DEAD_NO
           && player->health > 0
           && !PA_PlayerIncapacitated(player->entnum);
}

static int PA_CountPlayers(void)
{
    int i, n = 0;

    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);
        if (player && ((int)player->GetTeam() == TEAM_ALLIES
                       || (int)player->GetTeam() == TEAM_AXIS)) {
            n++;
        }
    }
    return n;
}

// --- objective status lines / radar icons --------------------------
// Retail set_objective_status index is 0-based on the wire
// (mp_objective_status.scr set_status passes number-1).

static void PA_PublishStatus(void)
{
    // One combined cvar each for status lines and radar icons:
    // 18 separate pa_objstatus<N>/pa_radar<N> SERVERINFO keys
    // overflow the 1350-byte serverinfo (empty values still
    // occupy their key) and later keys get dropped.  Lines are
    // ';'-joined: status "health showHealth text showTimer
    // timer blinking" (text sans MPOBJSTATUS: prefix), radar
    // "index x y pulsing" (texture radar_subobjective<index>).
    char status[1024] = "";
    char radar[1024]  = "";
    int  i;

    for (i = 0; i < PA_MAX_STATUS; i++) {
        if (pa_status[i].show) {
            float timer = pa_status[i].timer;
            char  line[256];

            if (pa_status[i].updateTimer && pa_status[i].timerSetAt > 0) {
                timer -= level.time - pa_status[i].timerSetAt;
                if (timer < 0) {
                    timer = 0;
                }
            }
            // Strip the MPOBJSTATUS: prefix; serverinfo is tight.
            const char *text = pa_status[i].text;
            if (!Q_stricmpn(text, "MPOBJSTATUS:", 12)) {
                text += 12;
            }
            Com_sprintf(
                line, sizeof(line), "%s%d %d %s %d %.0f %d",
                status[0] ? ";" : "",
                pa_status[i].showHealth ? pa_status[i].health : -1,
                pa_status[i].showHealth,
                text[0] ? text : "-",
                pa_status[i].showTimer,
                timer,
                pa_status[i].blinking
            );
            Q_strcat(status, sizeof(status), line);
        }
        if (pa_status[i].radarShow) {
            char line[256];

            // Texture is textures/hud/radar_subobjective<index>.tga
            // by construction; publish only the index.
            Com_sprintf(
                line, sizeof(line), "%s%d %.0f %.0f %d",
                radar[0] ? ";" : "", i + 1,
                pa_status[i].radarX, pa_status[i].radarY,
                pa_status[i].radarPulsing
            );
            Q_strcat(radar, sizeof(radar), line);
        }
    }
    PA_SetCvar("pa_objstatus", status);
    PA_SetCvar("pa_radar", radar);
}

void PA_Invasion_SetObjectiveStatus(
    int index, int showHealth, int health, int showText, const char *text,
    int showTimer, int updateTimer, float timer, int blinking
)
{
    if (index < 0 || index >= PA_MAX_STATUS) {
        return;
    }
    pa_status[index].show       = true;
    pa_status[index].showHealth = showHealth;
    pa_status[index].health     = health;
    Q_strncpyz(
        pa_status[index].text,
        (showText && text) ? text : "",
        sizeof(pa_status[index].text)
    );
    pa_status[index].showTimer   = showTimer;
    pa_status[index].updateTimer = updateTimer != 0;
    pa_status[index].timer       = timer;
    pa_status[index].timerSetAt  = level.time;
    pa_status[index].blinking    = blinking;
    PA_PublishStatus();
}

void PA_Invasion_ClearObjectiveStatus(void)
{
    int i;

    for (i = 0; i < PA_MAX_STATUS; i++) {
        pa_status[i].show = false;
        pa_status[i].text[0] = 0;
    }
    PA_PublishStatus();
}

void PA_Invasion_SetRadarIcon(
    int index, int inUse, int pulsing, float x, float y, const char *texture
)
{
    if (index < 0 || index >= PA_MAX_STATUS) {
        return;
    }
    pa_status[index].radarShow    = inUse != 0;
    pa_status[index].radarPulsing = pulsing;
    pa_status[index].radarX       = x;
    pa_status[index].radarY       = y;
    Q_strncpyz(
        pa_status[index].radarTexture,
        texture ? texture : "",
        sizeof(pa_status[index].radarTexture)
    );
    PA_PublishStatus();
}

void PA_Invasion_ClearRadarIcons(void)
{
    int i;

    for (i = 0; i < PA_MAX_STATUS; i++) {
        pa_status[i].radarShow = false;
    }
    PA_PublishStatus();
}

// First incomplete counted sub of the current objective, else any
// incomplete counted sub (compass / bot goal).
static pa_sub_t *PA_FirstIncompleteSub(void)
{
    int i;

    for (i = 0; i < pa_numSubs; i++) {
        if (pa_subs[i].counted && !pa_subs[i].done
            && pa_subs[i].objective == pa_current) {
            return &pa_subs[i];
        }
    }
    return NULL;
}

static int PA_CountedSubs(int objective, int *doneOut)
{
    int i, n = 0, done = 0;

    for (i = 0; i < pa_numSubs; i++) {
        if (pa_subs[i].counted && pa_subs[i].objective == objective) {
            n++;
            if (pa_subs[i].done) {
                done++;
            }
        }
    }
    if (doneOut) {
        *doneOut = done;
    }
    return n;
}

static void PA_Publish(void)
{
    int         i;
    char        name[64];
    char        hudText[256];
    pa_sub_t   *first = PA_FirstIncompleteSub();

    if (!pa_active) {
        return;
    }

    PA_SetCvar("g_num_objectives", va("%d", pa_numObjectives));
    PA_SetCvar("g_invobjno", va("%d", pa_current));
    PA_SetCvar("g_invcurrentobjective", va("%d", pa_current));
    PA_SetCvar("g_allied_side", pa_alliedAttackers ? "1" : "0");
    PA_SetCvar("g_obj_attackername", pa_alliedAttackers ? "Allied Objectives" : "Axis Objectives");
    PA_SetCvar("g_obj_defendername", pa_alliedAttackers ? "Axis Objectives" : "Allied Objectives");
    PA_SetCvar(
        "cg_invalliedspawnpool",
        pa_poolSized ? va("%d", pa_pool[0]) : ""
    );
    PA_SetCvar(
        "cg_invaxisspawnpool",
        pa_poolSized ? va("%d", pa_pool[1]) : ""
    );

    for (i = 1; i <= PA_MAX_OBJECTIVES; i++) {
        const pa_objective_t *obj = (i <= pa_numObjectives) ? &pa_objectives[i - 1] : NULL;

        // Retail mp_invader.scr only fills the current objective's
        // attacker/defender strings; filling all of them overflowed
        // the 1350-byte serverinfo and dropped g_gametype.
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

        Com_sprintf(name, sizeof(name), "cg_show_dmobj%d", i);
        PA_SetCvar(name, obj ? "1" : "0");
        // One-char flag codes, expanded client-side in
        // CG_ParseServerinfo: a/x = allies/axis flag, A/X = current.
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
            if (i == pa_current && first && first->hasPos) {
                // Compass tracks the first incomplete sub-objective
                // (retail set_objective_position per sub).
                PA_SetCvar(name, va("%.0f %.0f", first->pos[0], first->pos[1]));
            } else {
                PA_SetCvar(name, va("%.0f %.0f", obj->pos[0], obj->pos[1]));
            }
        }
    }

    if (pa_finished) {
        Com_sprintf(
            hudText, sizeof(hudText), "%s",
            (pa_current > pa_numObjectives) ? "Objectives complete" : "Objectives failed"
        );
    } else if (pa_current >= 1 && pa_current <= pa_numObjectives) {
        Com_sprintf(
            hudText, sizeof(hudText), "%s", pa_objectives[pa_current - 1].attackerText
        );
    } else {
        hudText[0] = 0;
    }
    PA_SetCvar("ui_hud_objective", hudText);
    PA_SetCvar("ui_scoreboard_team_icon", pa_alliedAttackers ? "a" : "x");
    PA_PublishStatus();

    // Compass/current-objective configstrings (existing AA path).
    for (i = 0; i < pa_numObjectives && i < MAX_OBJECTIVES; i++) {
        char  info[512];
        float lx = pa_objectives[i].pos[0];
        float ly = pa_objectives[i].pos[1];
        float lz = 0;

        if (i + 1 == pa_current && first && first->hasPos) {
            lx = first->pos[0];
            ly = first->pos[1];
            lz = first->pos[2];
        }
        info[0] = 0;
        Info_SetValueForKey(
            info,
            "flags",
            va("%d", pa_objectives[i].completed ? OBJ_FLAG_COMPLETED
                    : (i + 1 == pa_current)   ? OBJ_FLAG_CURRENT
                                              : OBJ_FLAG_NONE)
        );
        Info_SetValueForKey(info, "text", PA_Localize(pa_objectives[i].attackerText));
        Info_SetValueForKey(info, "loc", va("%f %f %f", lx, ly, lz));
        gi.setConfigstring(CS_OBJECTIVES + i, info);
    }
    gi.setConfigstring(
        CS_CURRENT_OBJECTIVE, va("%d", pa_finished ? -1 : pa_current - 1)
    );
}

// --- retail map script parsing -------------------------------------
// Deliberately a text scan, not script execution: the assignments
// and generic-module init calls below are the objective contract
// of maps/dm/<map>.scr (+ objective_<N>.scr subscripts).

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

static bool PA_ParseFloatAssign(const char *text, const char *needle, float *out)
{
    const char *p = PA_FindAssign(text, needle);

    if (!p) {
        return false;
    }
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    if (!isdigit((unsigned char)*p) && *p != '-' && *p != '.') {
        return false;
    }
    *out = (float)atof(p);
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

// Strip // and /* */ comments in place (no string in the invasion
// scripts contains a comment marker).
static void PA_StripComments(char *text)
{
    char *p = text;

    while (*p) {
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') {
                *p++ = ' ';
            }
        } else if (p[0] == '/' && p[1] == '*') {
            *p++ = ' ';
            *p++ = ' ';
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p != '\n') {
                    *p = ' ';
                }
                p++;
            }
            if (*p) {
                *p++ = ' ';
                *p++ = ' ';
            }
        } else if (*p == '"') {
            p++;
            while (*p && *p != '"' && *p != '\n') {
                p++;
            }
            if (*p == '"') {
                p++;
            }
        } else {
            p++;
        }
    }
}

// Objective number encoded in a targetname: obj<N>... or
// objective_<N>...  0 when neither.
static int PA_ObjectiveFromName(const char *name)
{
    const char *p;

    if (!name) {
        return 0;
    }
    p = strstr(name, "objective_");
    if (p && isdigit((unsigned char)p[10])) {
        return p[10] - '0';
    }
    p = name;
    while ((p = strstr(p, "obj")) != NULL) {
        if (isdigit((unsigned char)p[3])) {
            return p[3] - '0';
        }
        p += 3;
    }
    return 0;
}

// Split one script line into whitespace tokens, keeping quoted
// strings (quotes stripped) as single tokens.
#define PA_MAX_TOKENS 24
static int PA_Tokenize(char *line, char tokens[][MAX_QPATH], int maxTokens)
{
    int   n = 0;
    char *p = line;

    while (*p && n < maxTokens) {
        char *out;
        int   len = 0;

        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        out = tokens[n];
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && len < MAX_QPATH - 1) {
                out[len++] = *p++;
            }
            if (*p == '"') {
                p++;
            }
        } else {
            while (*p && !isspace((unsigned char)*p) && len < MAX_QPATH - 1) {
                out[len++] = *p++;
            }
            while (*p && !isspace((unsigned char)*p)) {
                p++;
            }
        }
        out[len] = 0;
        n++;
    }
    return n;
}

// "$obj1_foo" -> "obj1_foo"; "NULL"/"NIL"/local.* -> "".
static void PA_EntName(const char *token, char *out, int outSize)
{
    out[0] = 0;
    if (!token || token[0] != '$') {
        return;
    }
    Q_strncpyz(out, token + 1, outSize);
    // strip array index / member access: $obj3_triggers[1], $x.target
    {
        char *b = strchr(out, '[');
        char *d = strchr(out, '.');
        if (b) {
            *b = 0;
        }
        if (d) {
            *d = 0;
        }
    }
}

static bool PA_TokenIsNull(const char *token)
{
    return !token || !*token || !Q_stricmp(token, "NULL")
           || !Q_stricmp(token, "NIL");
}

// Numeric script argument: literal, level.explosive*Time,
// level.dm_explosives* (cvar), else fallback.
static float PA_ArgFloat(const char *token, float fallback)
{
    if (PA_TokenIsNull(token)) {
        return fallback;
    }
    if (!Q_stricmp(token, "level.explosiveFuseTime")) {
        return pa_fuseTime;
    }
    if (!Q_stricmp(token, "level.explosiveArmTime")) {
        return pa_armTime;
    }
    if (!Q_stricmp(token, "level.explosiveDisarmTime")) {
        return pa_disarmTime;
    }
    if (!Q_stricmp(token, "level.shortexplosiveFuseTime")) {
        return pa_shortFuseTime;
    }
    if (!Q_stricmp(token, "level.shortexplosiveArmTime")) {
        return pa_shortArmTime;
    }
    if (!Q_stricmp(token, "level.shortexplosiveDisarmTime")) {
        return pa_shortDisarmTime;
    }
    if (!Q_stricmp(token, "level.dm_explosivesFuseTime")) {
        return PA_CvarFloat("dm_explosivesFuseTime", 30);
    }
    if (!Q_stricmp(token, "level.dm_explosivesArmTime")) {
        return PA_CvarFloat("dm_explosivesArmTime", 15);
    }
    if (!Q_stricmp(token, "level.dm_explosivesDisarmTime")) {
        return PA_CvarFloat("dm_explosivesDisarmTime", 15);
    }
    if (isdigit((unsigned char)token[0]) || token[0] == '-'
        || token[0] == '.') {
        return (float)atof(token);
    }
    return fallback;
}

// Team script argument: "allies"/"axis", level.attackers,
// level.alliedAttackers (1 = allies), literal 0/1 (alliesBomb).
static int PA_ArgTeam(const char *token, int fallback)
{
    if (PA_TokenIsNull(token)) {
        return fallback;
    }
    if (!Q_stricmp(token, "allies")) {
        return TEAM_ALLIES;
    }
    if (!Q_stricmp(token, "axis")) {
        return TEAM_AXIS;
    }
    if (!Q_stricmp(token, "level.attackers")) {
        return PA_AttackerTeam();
    }
    if (!Q_stricmp(token, "level.defenders")) {
        return PA_DefenderTeam();
    }
    if (!Q_stricmp(token, "level.alliedAttackers")
        || !Q_stricmp(token, "level.explosiveAlliesBomb")) {
        return pa_alliedAttackers ? TEAM_ALLIES : TEAM_AXIS;
    }
    if (!strcmp(token, "1")) {
        return TEAM_ALLIES;
    }
    if (!strcmp(token, "0")) {
        return TEAM_AXIS;
    }
    return fallback;
}

static pa_sub_t *PA_NewSub(pa_subtype_t type, int objective, bool counted)
{
    pa_sub_t *sub;

    if (pa_numSubs >= PA_MAX_SUBS) {
        return NULL;
    }
    sub = &pa_subs[pa_numSubs++];
    memset(sub, 0, sizeof(*sub));
    sub->type        = type;
    sub->objective   = objective;
    sub->counted     = counted;
    sub->team        = PA_AttackerTeam();
    sub->countdown   = -1;
    sub->actor       = -1;
    sub->carrier     = -1;
    sub->pair        = -1;
    sub->brinkHealth = 2100;
    sub->healthLeft  = 2100;
    sub->fuseTime    = pa_fuseTime;
    sub->armTime     = pa_armTime;
    sub->disarmTime  = pa_disarmTime;
    return sub;
}

static pa_sub_t *PA_FindSubByName(const char *name)
{
    int i;

    for (i = 0; i < pa_numSubs; i++) {
        if (!Q_stricmp(pa_subs[i].name, name)) {
            return &pa_subs[i];
        }
    }
    return NULL;
}

// $name.showObjectiveStatus = 1 / .objectiveStatusName = "..." /
// .brinkOfDeathHealth = N assignments, applied after init parsing
// (they precede the init call in the scripts).
typedef struct {
    char  name[MAX_QPATH];
    int   showStatus; // -1 unset
    char  statusName[MAX_QPATH];
    float brink;      // 0 unset
} pa_entmeta_t;

#define PA_MAX_META 64
static pa_entmeta_t pa_meta[PA_MAX_META];
static int          pa_numMeta;

static pa_entmeta_t *PA_MetaFor(const char *name)
{
    int i;

    for (i = 0; i < pa_numMeta; i++) {
        if (!Q_stricmp(pa_meta[i].name, name)) {
            return &pa_meta[i];
        }
    }
    if (pa_numMeta >= PA_MAX_META) {
        return NULL;
    }
    memset(&pa_meta[pa_numMeta], 0, sizeof(pa_meta[0]));
    Q_strncpyz(pa_meta[pa_numMeta].name, name, MAX_QPATH);
    pa_meta[pa_numMeta].showStatus = -1;
    return &pa_meta[pa_numMeta++];
}

static void PA_ParseMetaLine(char *line)
{
    // $name.field = value
    char        name[MAX_QPATH];
    char       *dot, *eq;
    pa_entmeta_t *meta;

    if (line[0] != '$') {
        return;
    }
    dot = strchr(line, '.');
    eq  = strchr(line, '=');
    if (!dot || !eq || eq < dot) {
        return;
    }
    if (dot - (line + 1) >= MAX_QPATH) {
        return;
    }
    memcpy(name, line + 1, dot - (line + 1));
    name[dot - (line + 1)] = 0;
    meta = PA_MetaFor(name);
    if (!meta) {
        return;
    }
    if (!Q_stricmpn(dot + 1, "showObjectiveStatus", 19)) {
        if (meta->showStatus < 0) {
            meta->showStatus = atoi(eq + 1) ? 1 : 0;
        }
    } else if (!Q_stricmpn(dot + 1, "objectiveStatusName", 19)) {
        const char *q1 = strchr(eq, '"');
        const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
        if (q1 && q2 && q2 - q1 - 1 < MAX_QPATH) {
            memcpy(meta->statusName, q1 + 1, q2 - q1 - 1);
            meta->statusName[q2 - q1 - 1] = 0;
        }
    } else if (!Q_stricmpn(dot + 1, "brinkOfDeathHealth", 18)) {
        meta->brink = (float)atof(eq + 1);
    }
}

// Parse generic-module init calls from one script text.
// fileObjective: objective number from objective_<N>.scr, 0 = main.
static void PA_ParseMechanics(char *text, int fileObjective)
{
    char *line = text;

    while (*line) {
        char *eol = strchr(line, '\n');
        char  buf[1024];
        int   len = eol ? (int)(eol - line) : (int)strlen(line);
        char *p   = line;

        if (len >= (int)sizeof(buf)) {
            len = sizeof(buf) - 1;
        }
        memcpy(buf, line, len);
        buf[len] = 0;
        line     = eol ? eol + 1 : line + strlen(line);

        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        // meta assignments use the trimmed line
        {
            char *trimmed = buf;
            while (*trimmed && isspace((unsigned char)*trimmed)) {
                trimmed++;
            }
            PA_ParseMetaLine(trimmed);
        }

        if (!strstr(buf, "mp_occupation.scr::init")
            && !strstr(buf, "mp_multi_occupation.scr::init")
            && !strstr(buf, "mp_destroyable.scr::init")
            && !strstr(buf, "mp_flip_switch.scr::init")
            && !strstr(buf, "mp_retrieve_item.scr::init")) {
            continue;
        }

        {
            char tokens[PA_MAX_TOKENS][MAX_QPATH];
            int  n = PA_Tokenize(buf, tokens, PA_MAX_TOKENS);
            int  i, initIdx = -1;
            char receiver[MAX_QPATH];
            int  objective;

            for (i = 0; i < n; i++) {
                if (strstr(tokens[i], "::init")) {
                    initIdx = i;
                    break;
                }
            }
            if (initIdx < 1) {
                continue;
            }
            // receiver is the $ent before waitthread/thread, or for
            // "thread global/mp_flip_switch.scr::init $trigger ..."
            // the first argument.
            PA_EntName(tokens[0], receiver, sizeof(receiver));
            objective = fileObjective;

            if (strstr(tokens[initIdx], "mp_multi_occupation")) {
                // init team timer zonename callback occupied failed
                // dialog triggerArray showStatus
                pa_sub_t *sub;
                char      trig[MAX_QPATH];

                if (initIdx + 8 >= n) {
                    continue;
                }
                PA_EntName(tokens[initIdx + 8], trig, sizeof(trig));
                if (!objective) {
                    objective = PA_ObjectiveFromName(trig);
                }
                sub = PA_NewSub(PA_SUB_MULTI_OCCUPY, objective, true);
                if (!sub) {
                    continue;
                }
                Q_strncpyz(sub->name, trig, MAX_QPATH);
                Q_strncpyz(sub->trigger[0], trig, MAX_QPATH);
                sub->numTriggers = 1; // array resolved at runtime
                sub->team  = PA_ArgTeam(tokens[initIdx + 1], PA_AttackerTeam());
                sub->timer = PA_ArgFloat(tokens[initIdx + 2], 15);
                Q_strncpyz(sub->statusName, tokens[initIdx + 3], MAX_QPATH);
            } else if (strstr(tokens[initIdx], "mp_occupation")) {
                // $trigger thread init team timer zonename callback
                // dialog exclusive disableSiren occupiedCallback
                pa_sub_t *sub;

                if (!receiver[0] || initIdx + 3 >= n) {
                    continue;
                }
                if (PA_FindSubByName(receiver)) {
                    continue; // Airfield single-attacker variant
                }
                if (!objective) {
                    objective = PA_ObjectiveFromName(receiver);
                }
                sub = PA_NewSub(PA_SUB_OCCUPY, objective, true);
                if (!sub) {
                    continue;
                }
                Q_strncpyz(sub->name, receiver, MAX_QPATH);
                Q_strncpyz(sub->trigger[0], receiver, MAX_QPATH);
                sub->numTriggers = 1;
                sub->team  = PA_ArgTeam(tokens[initIdx + 1], PA_AttackerTeam());
                sub->timer = PA_ArgFloat(tokens[initIdx + 2], 15);
                Q_strncpyz(sub->statusName, tokens[initIdx + 3], MAX_QPATH);
                if (initIdx + 6 < n) {
                    sub->exclusive = PA_ArgFloat(tokens[initIdx + 6], 0) != 0;
                }
            } else if (strstr(tokens[initIdx], "mp_destroyable")) {
                // $ent waitthread init hurt clip bomb callback
                // alliesBomb armedCb disarmedCb fuse arm disarm
                pa_sub_t *sub;
                char      hurt[MAX_QPATH], bomb[MAX_QPATH];

                if (!receiver[0] || initIdx + 5 >= n) {
                    continue;
                }
                if (PA_FindSubByName(receiver)) {
                    continue; // prep_tdm duplicate (Airfield fuel depot)
                }
                PA_EntName(tokens[initIdx + 1], hurt, sizeof(hurt));
                PA_EntName(tokens[initIdx + 3], bomb, sizeof(bomb));
                if (!objective) {
                    objective = PA_ObjectiveFromName(bomb);
                }
                if (!objective) {
                    objective = PA_ObjectiveFromName(hurt);
                }
                if (!objective) {
                    objective = PA_ObjectiveFromName(receiver);
                }
                // counted iff showObjectiveStatus (applied later);
                // start uncounted, PA_ApplyMeta promotes.
                sub = PA_NewSub(PA_SUB_DESTROY, objective, false);
                if (!sub) {
                    continue;
                }
                Q_strncpyz(sub->name, receiver, MAX_QPATH);
                Q_strncpyz(sub->hurtName, hurt, MAX_QPATH);
                Q_strncpyz(sub->bombName, bomb, MAX_QPATH);
                sub->team = PA_ArgTeam(tokens[initIdx + 5], PA_AttackerTeam());
                if (initIdx + 8 < n) {
                    sub->fuseTime = PA_ArgFloat(tokens[initIdx + 8], pa_fuseTime);
                }
                if (initIdx + 9 < n) {
                    sub->armTime = PA_ArgFloat(tokens[initIdx + 9], pa_armTime);
                }
                if (initIdx + 10 < n) {
                    sub->disarmTime = PA_ArgFloat(tokens[initIdx + 10], pa_disarmTime);
                }
            } else if (strstr(tokens[initIdx], "mp_flip_switch")) {
                // init trigger team timer objName dialog defended
                // attacked achieved turn_on ...   (init2: two triggers)
                bool      pair = strstr(tokens[initIdx], "::init2") != NULL;
                int       firstArg = initIdx + 1;
                int       count = pair ? 2 : 1;
                pa_sub_t *subs[2] = {NULL, NULL};
                int       k;

                for (k = 0; k < count; k++) {
                    char trig[MAX_QPATH];
                    int  base = firstArg + count;

                    PA_EntName(tokens[firstArg + k], trig, sizeof(trig));
                    if (!trig[0] || base + 2 >= n) {
                        continue;
                    }
                    if (!objective) {
                        objective = PA_ObjectiveFromName(trig);
                    }
                    subs[k] = PA_NewSub(PA_SUB_FLIP, objective, true);
                    if (!subs[k]) {
                        continue;
                    }
                    Q_strncpyz(subs[k]->name, trig, MAX_QPATH);
                    Q_strncpyz(subs[k]->trigger[0], trig, MAX_QPATH);
                    subs[k]->numTriggers = 1;
                    subs[k]->team  = PA_ArgTeam(tokens[base], PA_AttackerTeam());
                    subs[k]->timer = PA_ArgFloat(tokens[base + 1], 20);
                    Q_strncpyz(subs[k]->statusName, tokens[base + 2], MAX_QPATH);
                }
                if (pair && subs[0] && subs[1]) {
                    subs[0]->pair = (int)(subs[1] - pa_subs);
                    subs[1]->pair = (int)(subs[0] - pa_subs);
                    // Pair completes as one: only the first counts,
                    // the second is its partner (both must be
                    // threatened to start the countdown).
                    subs[1]->counted = false;
                    subs[1]->objective = subs[0]->objective;
                }
            } else if (strstr(tokens[initIdx], "mp_retrieve_item")) {
                // $trigger waitthread init item team time callback
                // removeItem useSlot defendedCallback lookAt
                pa_sub_t *sub;
                char      item[MAX_QPATH];

                if (!receiver[0] || initIdx + 3 >= n) {
                    continue;
                }
                PA_EntName(tokens[initIdx + 1], item, sizeof(item));
                if (!objective) {
                    objective = PA_ObjectiveFromName(receiver);
                }
                sub = PA_NewSub(PA_SUB_RETRIEVE, objective, true);
                if (!sub) {
                    continue;
                }
                Q_strncpyz(sub->name, receiver, MAX_QPATH);
                Q_strncpyz(sub->trigger[0], receiver, MAX_QPATH);
                sub->numTriggers = 1;
                Q_strncpyz(sub->itemName, item, MAX_QPATH);
                sub->team  = PA_ArgTeam(tokens[initIdx + 2], PA_AttackerTeam());
                sub->timer = PA_ArgFloat(tokens[initIdx + 3], 5);
                if (sub->timer < 1) {
                    sub->timer = 5;
                }
                if (initIdx + 5 < n) {
                    sub->removeItem = PA_ArgFloat(tokens[initIdx + 5], 0) != 0;
                }
                if (initIdx + 6 < n && !PA_TokenIsNull(tokens[initIdx + 6])) {
                    Q_strncpyz(sub->statusName, tokens[initIdx + 6], MAX_QPATH);
                }
            }
        }
    }
}

static void PA_ApplyMeta(void)
{
    int i, j;

    for (i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];

        for (j = 0; j < pa_numMeta; j++) {
            if (Q_stricmp(pa_meta[j].name, sub->name)
                && Q_stricmp(pa_meta[j].name, sub->bombName)) {
                continue;
            }
            if (pa_meta[j].showStatus == 1
                && sub->type == PA_SUB_DESTROY) {
                sub->counted = true;
            }
            if (pa_meta[j].statusName[0] && !sub->statusName[0]) {
                Q_strncpyz(sub->statusName, pa_meta[j].statusName, MAX_QPATH);
            }
            if (pa_meta[j].brink > 0) {
                sub->brinkHealth = pa_meta[j].brink;
                if (!sub->hurtInit) {
                    sub->healthLeft = pa_meta[j].brink;
                }
            }
        }
    }
}

static char *PA_ReadScript(const char *path)
{
    void *buffer = NULL;
    long  length = gi.FS_ReadFile(path, &buffer, qtrue);
    char *text;

    if (length <= 0 || !buffer) {
        return NULL;
    }
    text = (char *)malloc(length + 1);
    memcpy(text, buffer, length);
    text[length] = 0;
    gi.FS_FreeFile(buffer);
    PA_StripComments(text);
    return text;
}

static void PA_ParseMapScript(const char *mapname)
{
    char  path[MAX_QPATH];
    char *text;
    int   i, value;
    float fvalue;

    // Defaults match Bataan; the script overrides what it sets.
    pa_numObjectives   = 3;
    pa_alliedAttackers = 1;
    pa_clockSide       = TEAM_AXIS;
    pa_roundLimitMin   = 0;
    pa_fuseTime        = 30;
    pa_armTime         = 10;
    pa_disarmTime      = 5;
    pa_shortFuseTime   = 15;
    pa_shortArmTime    = 5;
    pa_shortDisarmTime = 5;
    pa_spawnMultipleLevel = 0;
    pa_numSubs         = 0;
    pa_numMeta         = 0;

    Com_sprintf(path, sizeof(path), "maps/%s.scr", mapname);
    text = PA_ReadScript(path);
    if (!text) {
        gi.Printf("PA_Invasion: no retail map script %s, using defaults\n", path);
        return;
    }

    if (PA_ParseIntAssign(text, "level.spawnSetCount", &value) && value > 0) {
        pa_numObjectives = value > PA_MAX_OBJECTIVES ? PA_MAX_OBJECTIVES : value;
    }
    if (PA_ParseIntAssign(text, "level.alliedAttackers", &value)) {
        pa_alliedAttackers = value ? 1 : 0;
    }
    if (PA_ParseIntAssign(text, "level.dmroundlimit", &value) && value > 0) {
        pa_roundLimitMin = value;
    }
    if (PA_ParseIntAssign(text, "level.spawnmultiple", &value) && value > 0) {
        pa_spawnMultipleLevel = value;
    }
    if (PA_ParseFloatAssign(text, "level.explosiveFuseTime", &fvalue)) {
        pa_fuseTime = fvalue;
    }
    if (PA_ParseFloatAssign(text, "level.explosiveArmTime", &fvalue)) {
        pa_armTime = fvalue;
    }
    if (PA_ParseFloatAssign(text, "level.explosiveDisarmTime", &fvalue)) {
        pa_disarmTime = fvalue;
    }
    if (PA_ParseFloatAssign(text, "level.shortexplosiveFuseTime", &fvalue)) {
        pa_shortFuseTime = fvalue;
    }
    if (PA_ParseFloatAssign(text, "level.shortexplosiveArmTime", &fvalue)) {
        pa_shortArmTime = fvalue;
    }
    if (PA_ParseFloatAssign(text, "level.shortexplosiveDisarmTime", &fvalue)) {
        pa_shortDisarmTime = fvalue;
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
        // Literal compass positions: setcvar "com_inv_obj_1" "5699 584".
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
            // local.Obj3Origin = "" + $obj3_escape_trigger.origin[0] ...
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

    PA_ParseMechanics(text, 0);

    // Bataan codebook carry (objective_2b/objective_3.scr custom
    // script, no generic module): steal from a random one of three
    // codebook triggers, then carry to the escape trigger.
    if (strstr(text, "obj2_codebook_trigger_1")) {
        pa_sub_t *steal  = PA_NewSub(PA_SUB_STEAL, 2, true);
        pa_sub_t *escape = PA_NewSub(PA_SUB_ESCAPE, 3, true);
        int       pick   = rand() % 3 + 1;

        if (steal) {
            Com_sprintf(steal->name, MAX_QPATH, "obj2_codebook_trigger_%d", pick);
            Q_strncpyz(steal->trigger[0], steal->name, MAX_QPATH);
            steal->numTriggers = 1;
            Com_sprintf(steal->itemName, MAX_QPATH, "obj2_codebook_%d", pick);
            Q_strncpyz(steal->statusName, "BATAAN:offenseObj2", MAX_QPATH);
            steal->pair = escape ? (int)(escape - pa_subs) : -1;
        }
        if (escape) {
            Q_strncpyz(escape->name, "obj3_escape_trigger", MAX_QPATH);
            Q_strncpyz(escape->trigger[0], escape->name, MAX_QPATH);
            escape->numTriggers = 1;
            Q_strncpyz(escape->statusName, "BATAAN:offenseObj3", MAX_QPATH);
            escape->pair = steal ? (int)(steal - pa_subs) : -1;
        }
        gi.Printf("PA_Invasion: Bataan codebook at trigger %d of 3\n", pick);
    }

    // Bridge plunger (custom script): two usePlunger bombs on
    // $obj4_explosive_trigger1/2, detonated from $obj4_plunger_trigger
    // once both are armed; defenders may still defuse either.
    if (strstr(text, "usePlunger") && strstr(text, "obj4_plunger_trigger")) {
        pa_sub_t *bombs[2] = {NULL, NULL};
        pa_sub_t *plunger;
        int       k;

        for (k = 0; k < 2; k++) {
            bombs[k] = PA_NewSub(PA_SUB_DESTROY, 4, false);
            if (!bombs[k]) {
                continue;
            }
            Com_sprintf(
                bombs[k]->name, MAX_QPATH, "obj4_explosive_trigger%d", k + 1
            );
            Q_strncpyz(bombs[k]->trigger[0], bombs[k]->name, MAX_QPATH);
            bombs[k]->numTriggers = 1;
            bombs[k]->usePlunger  = true;
            Q_strncpyz(
                bombs[k]->statusName,
                k == 0 ? "BRIDGE:Obj4StatusName1" : "BRIDGE:Obj4StatusName2",
                MAX_QPATH
            );
        }
        plunger = PA_NewSub(PA_SUB_PLUNGER, 4, true);
        if (plunger) {
            Q_strncpyz(plunger->name, "obj4_plunger_trigger", MAX_QPATH);
            Q_strncpyz(plunger->trigger[0], plunger->name, MAX_QPATH);
            plunger->numTriggers = 1;
            Q_strncpyz(plunger->statusName, "BRIDGE:PlungerNotReady", MAX_QPATH);
            plunger->pair = bombs[0] ? (int)(bombs[0] - pa_subs) : -1;
            if (bombs[0]) {
                bombs[0]->pair = bombs[1] ? (int)(bombs[1] - pa_subs) : -1;
            }
        }
    }
    free(text);

    // Objective subscripts: maps/dm/<map>/objective_<N>.scr
    // (directory is the lowercased map name in the paks).
    {
        char lower[MAX_QPATH];
        int  n;

        Q_strncpyz(lower, mapname, sizeof(lower));
        for (n = 0; lower[n]; n++) {
            lower[n] = tolower((unsigned char)lower[n]);
        }
        for (i = 1; i <= PA_MAX_OBJECTIVES; i++) {
            char *sub;

            Com_sprintf(
                path, sizeof(path), "maps/%s/objective_%d.scr", lower, i
            );
            sub = PA_ReadScript(path);
            if (!sub && Q_stricmp(lower, mapname)) {
                Com_sprintf(
                    path, sizeof(path), "maps/%s/objective_%d.scr", mapname, i
                );
                sub = PA_ReadScript(path);
            }
            if (sub) {
                PA_ParseMechanics(sub, i);
                free(sub);
            }
        }
        // Bataan objective_2.scr is superseded by objective_2b.scr
        // (main script activates 2b); neither uses generic modules,
        // so nothing to parse from them.
    }

    PA_ApplyMeta();
    gi.Printf(
        "PA_Invasion: parsed maps/%s.scr: %d objectives, %s attack, "
        "clockside %s, roundlimit %d, %d sub-objectives\n",
        mapname,
        pa_numObjectives,
        pa_alliedAttackers ? "allies" : "axis",
        pa_clockSide == TEAM_ALLIES ? "allies" : pa_clockSide == TEAM_AXIS ? "axis" : "none",
        pa_roundLimitMin,
        pa_numSubs
    );
}

// --- entity resolution ---------------------------------------------

static Entity *PA_FindEnt(const char *targetname)
{
    if (!targetname || !*targetname) {
        return NULL;
    }
    return G_FindTarget(NULL, targetname);
}

// All entities sharing a targetname (trigger arrays).
static int PA_FindEnts(const char *targetname, Entity **out, int maxOut)
{
    Entity *ent = NULL;
    int     n   = 0;

    if (!targetname || !*targetname) {
        return 0;
    }
    while (n < maxOut && (ent = G_FindTarget(ent, targetname)) != NULL) {
        out[n++] = ent;
    }
    return n;
}

static bool PA_EntPos(Entity *ent, float *pos)
{
    if (!ent) {
        return false;
    }
    pos[0] = ent->origin.x;
    pos[1] = ent->origin.y;
    pos[2] = ent->origin.z;
    // Brush triggers often sit at origin 0 with the volume in
    // absmin/absmax; use the volume centre then.
    if (ent->absmax.x > ent->absmin.x && ent->absmax.y > ent->absmin.y
        && fabsf(pos[0]) < 1 && fabsf(pos[1]) < 1) {
        pos[0] = (ent->absmin.x + ent->absmax.x) * 0.5f;
        pos[1] = (ent->absmin.y + ent->absmax.y) * 0.5f;
        pos[2] = (ent->absmin.z + ent->absmax.z) * 0.5f;
    }
    return true;
}

// Player inside a trigger entity: retail isinside (brush volume)
// when the trigger has a volume, else a radius around its origin
// (pa_obj_radius, default 256, the old capture-zone radius).
static bool PA_PlayerInTrigger(Player *player, Entity *trigger)
{
    float pos[3];
    float dx, dy, dz, radius;

    if (!player || !trigger) {
        return false;
    }
    if (trigger->absmax.x > trigger->absmin.x
        && trigger->absmax.y > trigger->absmin.y
        && trigger->absmax.z > trigger->absmin.z) {
        return player->IsInside(trigger) != qfalse;
    }
    if (!PA_EntPos(trigger, pos)) {
        return false;
    }
    radius = PA_CvarFloat("pa_obj_radius", 256);
    dx     = player->origin[0] - pos[0];
    dy     = player->origin[1] - pos[1];
    dz     = player->origin[2] - pos[2];
    return dx * dx + dy * dy <= radius * radius && fabsf(dz) <= 256;
}

static Entity *PA_BombTrigger(pa_sub_t *sub);

static bool PA_PlayerInSubZone(Player *player, pa_sub_t *sub)
{
    int i;

    if (sub->numTriggers == 0) {
        // Parsed destroyable: plant/defuse zone is the bomb's
        // proximity trigger (bomb.target), else radius at bomb.
        Entity *trigger = PA_BombTrigger(sub);
        if (trigger) {
            return PA_PlayerInTrigger(player, trigger);
        }
        if (sub->hasPos) {
            float dx = player->origin[0] - sub->pos[0];
            float dy = player->origin[1] - sub->pos[1];
            float r  = PA_CvarFloat("pa_obj_radius", 256);
            return dx * dx + dy * dy <= r * r;
        }
        return false;
    }

    for (i = 0; i < sub->numTriggers; i++) {
        Entity *ents[PA_MAX_TRIGGERS];
        int     n = PA_FindEnts(sub->trigger[i], ents, PA_MAX_TRIGGERS);
        int     j;

        for (j = 0; j < n; j++) {
            if (PA_PlayerInTrigger(player, ents[j])) {
                return true;
            }
        }
        if (n == 0 && sub->hasPos) {
            float dx = player->origin[0] - sub->pos[0];
            float dy = player->origin[1] - sub->pos[1];
            float r  = PA_CvarFloat("pa_obj_radius", 256);
            if (dx * dx + dy * dy <= r * r) {
                return true;
            }
        }
    }
    return false;
}

// Bomb proximity trigger: retail bomb.target is the trigger
// (mp_defuse_bomb proximity setthread).  For plunger/barricade
// subs the trigger is known and its target is the bomb.
static Entity *PA_BombTrigger(pa_sub_t *sub)
{
    Entity *bomb, *trigger;

    if (sub->numTriggers > 0 && sub->trigger[0][0]) {
        return PA_FindEnt(sub->trigger[0]);
    }
    bomb = PA_FindEnt(sub->bombName);
    if (bomb && bomb->target.length()) {
        trigger = PA_FindEnt(bomb->target.c_str());
        if (trigger) {
            return trigger;
        }
    }
    return bomb;
}

static void PA_ResolveSubPositions(void)
{
    int i;

    for (i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];
        Entity   *ent = NULL;

        if (sub->type == PA_SUB_DESTROY && sub->bombName[0]) {
            ent = PA_FindEnt(sub->bombName);
        }
        if (!ent && sub->numTriggers > 0) {
            ent = PA_FindEnt(sub->trigger[0]);
        }
        if (!ent && sub->itemName[0]) {
            ent = PA_FindEnt(sub->itemName);
        }
        if (!ent) {
            ent = PA_FindEnt(sub->name);
        }
        if (ent && PA_EntPos(ent, sub->pos)) {
            sub->hasPos = true;
        }
    }
}

static void PA_ResolveObjectivePositions(void)
{
    int i;

    PA_ResolveSubPositions();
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
        }
    }
    // Objective compass fallback: first counted sub position.
    for (i = 0; i < pa_numObjectives; i++) {
        int j;

        if (pa_objectives[i].hasPos) {
            continue;
        }
        for (j = 0; j < pa_numSubs; j++) {
            if (pa_subs[j].counted && pa_subs[j].objective == i + 1
                && pa_subs[j].hasPos) {
                pa_objectives[i].pos[0] = pa_subs[j].pos[0];
                pa_objectives[i].pos[1] = pa_subs[j].pos[1];
                pa_objectives[i].hasPos = true;
                break;
            }
        }
    }
}

// --- spawn sets (mp_invader progress_spawn_set) --------------------

static bool PA_ParseSpawnName(
    const char *targetname, int *team, int *set, int *variant
)
{
    const char *rest;

    *variant = 0;
    if (!Q_stricmpn(targetname, "allies_spawn_", 13)) {
        *team = TEAM_ALLIES;
        rest  = targetname + 13;
    } else if (!Q_stricmpn(targetname, "axis_spawn_", 11)) {
        *team = TEAM_AXIS;
        rest  = targetname + 11;
    } else {
        return false;
    }
    if (!Q_stricmpn(rest, "init", 4)) {
        *set = -1;
        rest += 4;
    } else if (isdigit((unsigned char)*rest)) {
        *set = atoi(rest);
        while (isdigit((unsigned char)*rest)) {
            rest++;
        }
    } else {
        return false;
    }
    if (!Q_stricmp(rest, "_small")) {
        *variant = 1;
    } else if (!Q_stricmp(rest, "_big")) {
        *variant = 2;
    } else if (*rest) {
        return false;
    }
    return true;
}

static bool PA_IsTeamSpawnClass(const char *classname)
{
    return !Q_stricmp(classname, "info_player_allied")
           || !Q_stricmp(classname, "info_player_axis");
}

// Enable exactly the current set per team.  Retail: disable all
// sets + non-invader spawns, enable one set; _small/_big chosen by
// player count vs dm_largePlayerCount when both exist (a plain set
// ignores variants).  Safety: a team/set with no authored spawns
// leaves that team's spawns untouched rather than soft-locking.
static void PA_ApplySpawnSets(void)
{
    int  i, team;
    bool anySet[2]    = {false, false};
    bool plain[2]     = {false, false};
    bool hasSmall[2]  = {false, false};
    bool hasBig[2]    = {false, false};
    bool useBig;
    int  enabled[2]   = {0, 0};

    if (!pa_active) {
        return;
    }
    useBig = PA_CountPlayers() >= PA_CvarInt("dm_largePlayerCount", 12);

    for (i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
        SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
        int                   sTeam, sSet, sVariant;

        if (!PA_ParseSpawnName(ent->TargetName().c_str(), &sTeam, &sSet, &sVariant)) {
            continue;
        }
        team = PA_TeamIdx(sTeam);
        if (sSet == pa_spawnSet[team]) {
            anySet[team] = true;
            if (sVariant == 0) {
                plain[team] = true;
            } else if (sVariant == 1) {
                hasSmall[team] = true;
            } else {
                hasBig[team] = true;
            }
        }
    }
    pa_hasSpawnSets = anySet[0] || anySet[1];

    for (i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
        SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
        const char           *classname = ent->getClassID();
        PlayerStart          *spawn;
        int                   sTeam, sSet, sVariant;
        bool                  invader;

        if (!PA_IsTeamSpawnClass(classname)) {
            continue;
        }
        spawn   = static_cast<PlayerStart *>(ent);
        invader = PA_ParseSpawnName(
            ent->TargetName().c_str(), &sTeam, &sSet, &sVariant
        );
        if (!invader) {
            // Retail disables leftover non-invader team spawns --
            // but only when invader sets exist at all.
            if (pa_hasSpawnSets) {
                spawn->m_bForbidSpawns = true;
            }
            continue;
        }
        team = PA_TeamIdx(sTeam);
        if (!anySet[team]) {
            spawn->m_bForbidSpawns = false; // no authored set: fallback
            continue;
        }
        if (sSet != pa_spawnSet[team]) {
            spawn->m_bForbidSpawns = true;
            continue;
        }
        if (plain[team]) {
            spawn->m_bForbidSpawns = sVariant != 0;
        } else if (hasSmall[team] && hasBig[team]) {
            spawn->m_bForbidSpawns = useBig ? sVariant != 2 : sVariant != 1;
        } else {
            spawn->m_bForbidSpawns = false;
        }
        if (!spawn->m_bForbidSpawns) {
            enabled[team]++;
        }
    }
    gi.Printf(
        "PA_Invasion: spawn sets allies=%d (%d enabled) axis=%d (%d enabled)%s\n",
        pa_spawnSet[0], enabled[0], pa_spawnSet[1], enabled[1],
        pa_hasSpawnSets ? "" : " (no authored sets, fallback)"
    );
}

// progress_spawn_set N: defenders advance immediately, attackers
// keep spawning at the old set for dm_attackerAdvanceDelay seconds
// (retail enable_spawn_set delaySpawns), and living defenders get
// the retreat offer (do_defender_retreat).
static void PA_ProgressSpawnSet(int setNo)
{
    int defender = PA_DefenderTeam();
    int attacker = PA_AttackerTeam();
    float delay  = PA_CvarFloat("dm_attackerAdvanceDelay", 10);

    if (setNo < 1) {
        setNo = 1;
    }
    pa_spawnSetWanted = setNo;
    if (pa_spawnSet[PA_TeamIdx(defender)] != setNo) {
        pa_spawnSet[PA_TeamIdx(defender)] = setNo;
        if (PA_CvarInt("g_retreat_enable", 1) && pa_startTime > 0) {
            pa_retreatTeam  = defender;
            pa_retreatUntil = level.time + PA_CvarFloat("g_retreat_time", 10);
            gi.Printf(
                "PA_Invasion: defenders may retreat to spawn set %d for %.0fs\n",
                setNo, PA_CvarFloat("g_retreat_time", 10)
            );
        }
    }
    if (pa_spawnSet[PA_TeamIdx(attacker)] != setNo) {
        if (setNo == 1 || delay <= 0 || pa_startTime <= 0) {
            pa_spawnSet[PA_TeamIdx(attacker)] = setNo;
            pa_attackerAdvanceAt              = 0;
        } else {
            pa_attackerAdvanceAt = level.time + delay;
            gi.Printf(
                "PA_Invasion: attackers advance to spawn set %d in %.0fs\n",
                setNo, delay
            );
        }
    }
    PA_ApplySpawnSets();
}

// Barricade extras authored as trigger arrays rather than
// destroyable init calls: Airfield obj<N>_barrier_trigger<K>,
// Bougainville barricade_trigger<K>.  trigger.target = bomb,
// bomb.target = wall/clip.  Plant/defuse/fuse like any bomb;
// explosion removes the wall.  Not counted.
static void PA_AddBarricade(const char *name)
{
    pa_sub_t *sub;
    int       objective;

    if (!name || (!strstr(name, "barricade_trigger")
                  && !strstr(name, "barrier_trigger"))) {
        return;
    }
    if (PA_FindSubByName(name)) {
        return;
    }
    {
        // Bridge obj3_barricade_trigger is the proximity trigger
        // of the already-parsed obj3_barrier destroyable: same
        // bomb, do not double-register.
        Entity *trigger = PA_FindEnt(name);
        int     i;

        if (trigger && trigger->target.length()) {
            for (i = 0; i < pa_numSubs; i++) {
                if (!Q_stricmp(pa_subs[i].bombName, trigger->target.c_str())) {
                    return;
                }
            }
        }
        // Same barrier authored both ways (Bridge obj3_barrier
        // destroyable + obj3_barricade_trigger at the same spot).
        if (trigger) {
            float pos[3];
            if (PA_EntPos(trigger, pos)) {
                for (i = 0; i < pa_numSubs; i++) {
                    float dx, dy;
                    if (pa_subs[i].type != PA_SUB_DESTROY
                        || !pa_subs[i].hasPos) {
                        continue;
                    }
                    dx = pa_subs[i].pos[0] - pos[0];
                    dy = pa_subs[i].pos[1] - pos[1];
                    if (dx * dx + dy * dy < 256 * 256) {
                        return;
                    }
                }
            }
        }
    }
    objective = PA_ObjectiveFromName(name);
    sub       = PA_NewSub(PA_SUB_DESTROY, objective, false);
    if (!sub) {
        return;
    }
    Q_strncpyz(sub->name, name, MAX_QPATH);
    Q_strncpyz(sub->trigger[0], name, MAX_QPATH);
    sub->numTriggers = 1;
    {
        Entity *trigger = PA_FindEnt(name);
        if (trigger && trigger->target.length()) {
            Q_strncpyz(sub->bombName, trigger->target.c_str(), MAX_QPATH);
        }
    }
    gi.Printf("PA_Invasion: barricade extra %s (objective %d)\n", name, objective);
}

static void PA_ScanBarricades(void)
{
    int i;

    // Triggers are full Entities (g_entities), not simple archived
    // entities; scan both.
    for (i = 0; i < globals.num_entities; i++) {
        if (g_entities[i].inuse && g_entities[i].entity) {
            PA_AddBarricade(g_entities[i].entity->targetname.c_str());
        }
    }
    for (i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
        SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
        PA_AddBarricade(ent->TargetName().c_str());
    }
}

// --- spawn pool ----------------------------------------------------
// mp_invader set_spawnpool_size: 5s after round start the pool is
// players * multiple (g_spawnmultiple, else level.spawnmultiple,
// else 6; min 5), minus deaths in those 5 seconds.  Each respawn
// consumes one; an empty pool stops that team's respawns
// (DM_Manager::StopTeamRespawn) and a team with no living players
// and no pool loses.

static void PA_SizeSpawnPool(void)
{
    int multiple = PA_CvarInt("g_spawnmultiple", -1);
    int n, team;

    if (multiple < 1) {
        multiple = pa_spawnMultipleLevel > 0 ? pa_spawnMultipleLevel : 6;
    }
    n = PA_CountPlayers() * multiple;
    if (n < 5) {
        n = 5;
    }
    for (team = 0; team < 2; team++) {
        pa_pool[team] = n - pa_poolDeaths[team];
        if (pa_pool[team] < 0) {
            pa_pool[team] = 0;
        }
    }
    pa_poolSized = true;
    gi.Printf(
        "PA_Invasion: spawn pool allies=%d axis=%d (%d players x %d)\n",
        pa_pool[0], pa_pool[1], PA_CountPlayers(), multiple
    );
    PA_Publish();
}

// --- status lines from sub state (mp_objective_status) -------------

static const char *PA_SubStatusText(pa_sub_t *sub, int *showTimer,
                                    float *timer, int *blinking)
{
    *showTimer = 0;
    *timer     = 0;
    *blinking  = 0;
    switch (sub->type) {
    case PA_SUB_DESTROY:
        if (sub->done) {
            return "MPOBJSTATUS:Destroyed";
        }
        if (sub->armed) {
            *blinking = 1;
            if (!sub->usePlunger) {
                *showTimer = 1;
                *timer     = sub->fuseLeft;
            }
            return "MPOBJSTATUS:BombArmed";
        }
        return sub->wasArmed ? "MPOBJSTATUS:BombDisarmed"
                             : "MPOBJSTATUS:Intact";
    case PA_SUB_OCCUPY:
    case PA_SUB_MULTI_OCCUPY:
        if (sub->done) {
            return "MPOBJSTATUS:Captured";
        }
        if (sub->countdown >= 0) {
            *showTimer = 1;
            *timer     = sub->countdown;
            *blinking  = 1;
            return "MPOBJSTATUS:Threatened";
        }
        return "MPOBJSTATUS:Secure";
    case PA_SUB_FLIP:
        if (sub->done) {
            return "MPOBJSTATUS:Captured";
        }
        if (sub->threatened) {
            pa_sub_t *pair = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
            *blinking = 1;
            if (sub->countdown >= 0) {
                *showTimer = 1;
                *timer     = sub->countdown;
            } else if (pair && pair->countdown >= 0) {
                *showTimer = 1;
                *timer     = pair->countdown;
            }
            return "MPOBJSTATUS:Threatened";
        }
        return "MPOBJSTATUS:Secure";
    case PA_SUB_RETRIEVE:
        if (sub->done) {
            return "MPOBJSTATUS:Captured";
        }
        if (sub->actor >= 0) {
            *showTimer = 1;
            *timer     = sub->timer - sub->actorProgress;
            *blinking  = 1;
            return "MPOBJSTATUS:Threatened";
        }
        return "MPOBJSTATUS:Secure";
    case PA_SUB_STEAL:
        return sub->done ? "MPOBJSTATUS:Captured" : "MPOBJSTATUS:Secure";
    case PA_SUB_ESCAPE:
        if (sub->done) {
            return "MPOBJSTATUS:Captured";
        }
        *blinking = sub->carrier >= 0 ? 1 : 0;
        return sub->carrier >= 0 ? "MPOBJSTATUS:Threatened"
                                 : "MPOBJSTATUS:Secure";
    case PA_SUB_PLUNGER: {
        pa_sub_t *b1 = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
        pa_sub_t *b2 = (b1 && b1->pair >= 0) ? &pa_subs[b1->pair] : NULL;
        bool      ready = b1 && b2 && b1->armed && b2->armed;
        *blinking = ready ? 1 : 0;
        return ready ? "BRIDGE:PlungerReady" : "BRIDGE:PlungerNotReady";
    }
    }
    return "MPOBJSTATUS:Secure";
}

// Assign status numbers to the current objective's counted subs
// (retail clears lines at each objective) and republish.  Called
// on state changes and once a second from Tick for timers/health.
static void PA_RefreshStatus(void)
{
    int i, num = 0;

    if (!pa_active) {
        return;
    }
    for (i = 0; i < pa_numSubs; i++) {
        pa_subs[i].statusNum = 0;
    }
    PA_Invasion_ClearObjectiveStatus();
    PA_Invasion_ClearRadarIcons();
    for (i = 0; i < pa_numSubs && num < PA_MAX_STATUS; i++) {
        pa_sub_t *sub = &pa_subs[i];
        int       showTimer, blinking, health = -1;
        float     timer;
        const char *text;

        if (!sub->counted || sub->objective != pa_current) {
            continue;
        }
        // Flip pair partner shares the countdown; one line each in
        // retail init2, but only the counted one is listed here.
        num++;
        sub->statusNum = num;
        text = PA_SubStatusText(sub, &showTimer, &timer, &blinking);
        if (sub->type == PA_SUB_DESTROY && sub->hurtName[0]
            && sub->brinkHealth > 0 && !sub->done) {
            health = (int)(100.0f * sub->healthLeft / sub->brinkHealth);
            if (health < 0) {
                health = 0;
            }
            if (health > 100) {
                health = 100;
            }
        }
        PA_Invasion_SetObjectiveStatus(
            num - 1, health >= 0, health < 0 ? 0 : health,
            1, text, showTimer, showTimer, timer, blinking
        );
        if (sub->hasPos && !sub->done) {
            char texture[MAX_QPATH];
            Com_sprintf(
                texture, sizeof(texture),
                "textures/hud/radar_subobjective%d.tga", num
            );
            PA_Invasion_SetRadarIcon(
                num - 1, 1, blinking, sub->pos[0], sub->pos[1], texture
            );
        }
    }
    PA_Publish();
}

// --- completion ----------------------------------------------------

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
    int i;

    if (!pa_active || pa_finished || pa_current < 1 || pa_current > pa_numObjectives) {
        return false;
    }
    pa_objectives[pa_current - 1].completed = true;
    for (i = 0; i < pa_numSubs; i++) {
        if (pa_subs[i].counted && pa_subs[i].objective == pa_current) {
            pa_subs[i].done = true;
        }
    }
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
        // progress_spawn_set for the new objective, then publish.
        PA_ProgressSpawnSet(pa_current);
        PA_RefreshStatus();
        G_CenterPrintToAllClients(
            va("\n\n\nObjective %d/%d: %s\n",
               pa_current,
               pa_numObjectives,
               PA_Localize(pa_objectives[pa_current - 1].attackerText))
        );
    }
    return true;
}

static void PA_CompleteSub(pa_sub_t *sub, const char *why)
{
    int done = 0, total;

    if (sub->done) {
        return;
    }
    sub->done      = true;
    sub->countdown = -1;
    sub->actor     = -1;
    gi.Printf(
        "PA_Invasion: sub-objective %s (objective %d%s) complete (%s)\n",
        sub->name, sub->objective, sub->counted ? "" : ", extra", why
    );
    if (!sub->counted || sub->objective != pa_current) {
        PA_RefreshStatus();
        return;
    }
    total = PA_CountedSubs(pa_current, &done);
    G_PrintToAllClients(
        va("Objective %d: %d/%d complete\n", pa_current, done, total)
    );
    if (done >= total) {
        PA_Invasion_CompleteCurrent(why);
    } else {
        PA_RefreshStatus();
    }
}

// Explosion + removal for a destroyed destroyable/barricade.
static void PA_ExplodeSub(pa_sub_t *sub, const char *why)
{
    Entity *bomb    = PA_FindEnt(sub->bombName);
    Entity *trigger = PA_BombTrigger(sub);
    Entity *hurt    = PA_FindEnt(sub->hurtName);
    Entity *self    = PA_FindEnt(sub->name);
    float   pos[3];
    bool    havePos = false;

    if (bomb && PA_EntPos(bomb, pos)) {
        havePos = true;
    } else if (sub->hasPos) {
        pos[0] = sub->pos[0];
        pos[1] = sub->pos[1];
        pos[2] = sub->pos[2];
        havePos = true;
    }
    if (havePos) {
        // dm_explosivesDamage/Radius retail defaults 200/500.
        // (G_RadiusDamage in g_local.h has no definition; the
        // live radius-damage entry is weaputils RadiusDamage.)
        Entity *inflictor = bomb ? bomb : self ? self : (Entity *)world;
        RadiusDamage(
            Vector(pos[0], pos[1], pos[2]), inflictor, inflictor,
            PA_CvarFloat("dm_explosivesDamage", 200),
            inflictor, MOD_EXPLOSION,
            PA_CvarFloat("dm_explosivesRadius", 500)
        );
    }
    // Hide the destroyable, its bomb/trigger/hurt and (barricade)
    // the wall the bomb targeted.  Retail swaps in destroyed
    // models / havok rubble; removal is the native approximation.
    if (bomb) {
        if (bomb->target.length()) {
            Entity *wall = PA_FindEnt(bomb->target.c_str());
            if (wall && wall != trigger && wall != self) {
                wall->hideModel();
                wall->setSolidType(SOLID_NOT);
                wall->takedamage = DAMAGE_NO;
            }
        }
        bomb->hideModel();
        bomb->setSolidType(SOLID_NOT);
    }
    if (trigger && trigger != self) {
        trigger->setSolidType(SOLID_NOT);
        trigger->takedamage = DAMAGE_NO;
    }
    if (hurt) {
        hurt->setSolidType(SOLID_NOT);
        hurt->takedamage = DAMAGE_NO;
    }
    if (self && self != trigger) {
        self->hideModel();
        self->setSolidType(SOLID_NOT);
        self->takedamage = DAMAGE_NO;
    }
    sub->armed = false;
    PA_CompleteSub(sub, why);
}

// --- mechanics runtime ---------------------------------------------

static bool PA_IsEngineer(int client)
{
    extern int PA_PlayerCombatClass(int entnum);
    return PA_PlayerCombatClass(client) == 2; // engineer class
}
// mp_defuse_bomb.scr can_plant_bomb: anyone carrying an
// engineer backpack can plant; the speedup is class-only.
static bool PA_HasEngineerPack(int client)
{
    extern int PA_PlayerBackpackType(int entnum);
    return PA_PlayerBackpackType(client) == 2;
}

static bool PA_ClassesEnabled(void)
{
    return PA_CvarInt("dm_combatclassesenabled", 1) != 0;
}

// First alive player of team in the sub zone holding use.
static int PA_FindUseActor(pa_sub_t *sub, int team, bool needEngineer)
{
    int i;

    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);

        if (!PA_PlayerAlive(player) || (int)player->GetTeam() != team) {
            continue;
        }
        if (!(player->GetButtons() & BUTTON_USE)) {
            continue;
        }
        if (needEngineer && PA_ClassesEnabled() && !PA_HasEngineerPack(i)) {
            continue;
        }
        if (PA_PlayerInSubZone(player, sub)) {
            return i;
        }
    }
    return -1;
}

static bool PA_TeamInZone(pa_sub_t *sub, int team)
{
    int i;

    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);

        if (PA_PlayerAlive(player) && (int)player->GetTeam() == team
            && PA_PlayerInSubZone(player, sub)) {
            return true;
        }
    }
    return false;
}

static void PA_TickOccupy(pa_sub_t *sub, float dt)
{
    bool attackerIn, defenderIn = false;

    if (sub->type == PA_SUB_MULTI_OCCUPY) {
        // All trigger entities sharing the targetname must be held.
        Entity *ents[PA_MAX_TRIGGERS];
        int     n = PA_FindEnts(sub->trigger[0], ents, PA_MAX_TRIGGERS);
        int     j;

        attackerIn = n > 0;
        for (j = 0; j < n; j++) {
            bool held = false;
            int  i;

            for (i = 0; i < game.maxclients && !held; i++) {
                Player *player = PA_ClientPlayer(i);
                if (PA_PlayerAlive(player)
                    && (int)player->GetTeam() == sub->team
                    && PA_PlayerInTrigger(player, ents[j])) {
                    held = true;
                }
            }
            if (!held) {
                attackerIn = false;
                break;
            }
        }
    } else {
        attackerIn = PA_TeamInZone(sub, sub->team);
        if (sub->exclusive) {
            defenderIn = PA_TeamInZone(
                sub, sub->team == TEAM_ALLIES ? TEAM_AXIS : TEAM_ALLIES
            );
        }
    }

    if (attackerIn && !defenderIn) {
        if (sub->countdown < 0) {
            sub->countdown = sub->timer;
            gi.Printf(
                "PA_Invasion: %s occupied, %.0fs to capture\n",
                sub->name, sub->timer
            );
            G_PrintToAllClients(
                va("%s threatened: %.0f seconds to capture\n",
                   PA_Localize(sub->statusName), sub->timer)
            );
            PA_RefreshStatus();
        }
        sub->countdown -= dt;
        if (sub->countdown <= 0) {
            PA_CompleteSub(sub, "occupation held");
        }
    } else if (sub->countdown >= 0) {
        sub->countdown = -1;
        gi.Printf("PA_Invasion: %s occupation broken\n", sub->name);
        PA_RefreshStatus();
    }
}

static void PA_TickDestroy(pa_sub_t *sub, float dt)
{
    Entity *bomb, *hurt, *self;
    int     defender = sub->team == TEAM_ALLIES ? TEAM_AXIS : TEAM_ALLIES;

    // Barricade/plunger subs know the trigger; bomb is its target.
    if (!sub->bombName[0] && sub->numTriggers > 0) {
        Entity *trigger = PA_FindEnt(sub->trigger[0]);
        if (trigger && trigger->target.length()) {
            Q_strncpyz(
                sub->bombName, trigger->target.c_str(), MAX_QPATH
            );
        }
    }
    bomb = PA_FindEnt(sub->bombName);
    hurt = PA_FindEnt(sub->hurtName);
    self = PA_FindEnt(sub->name);

    // Hurt-trigger health pool (mp_destroyable health_monitor):
    // pool is brinkOfDeathHealth of explosive damage.  The trigger
    // is made damageable with a huge health so script health
    // semantics (100000 - brink) hold; receiver damage counts too
    // (turrets/artillery take direct damage in this engine).
    if (!sub->hurtInit) {
        sub->hurtInit    = true;
        sub->healthLeft  = sub->brinkHealth;
        if (hurt) {
            hurt->health     = 100000;
            hurt->max_health = 100000;
            hurt->takedamage = DAMAGE_YES;
            sub->hurtStartHealth = hurt->health;
        }
        if (self) {
            sub->receiverStartHealth = self->health;
        }
    }
    if (hurt || self) {
        float damage = 0;

        if (hurt && hurt->health < sub->hurtStartHealth) {
            damage += sub->hurtStartHealth - hurt->health;
        }
        if (self && sub->receiverStartHealth > 0
            && self->health < sub->receiverStartHealth) {
            damage += sub->receiverStartHealth - self->health;
        }
        if (damage > 0) {
            float left = sub->brinkHealth - damage;
            if (left < sub->healthLeft) {
                sub->healthLeft = left;
            }
        }
        if (sub->healthLeft <= 0) {
            PA_ExplodeSub(sub, "destroyed by damage");
            return;
        }
    }

    if (!bomb) {
        return; // health-only destroyable
    }

    if (sub->armed) {
        if (!sub->usePlunger) {
            sub->fuseLeft -= dt;
            if (sub->fuseLeft <= 0) {
                PA_ExplodeSub(sub, "bomb detonated");
                return;
            }
        }
        // Defuse: defender holds use in the proximity trigger.
        if (sub->actor >= 0 && sub->actorDefusing) {
            Player *player = PA_ClientPlayer(sub->actor);
            float   need   = sub->disarmTime;

            if (PA_ClassesEnabled() && PA_IsEngineer(sub->actor)) {
                need /= PA_CvarFloat("dm_engineerDisarmExplSpeedup", 4);
            }
            need = (float)(int)need; // script: stopwatch integral
            if (need < 1) need = 1;
            if (!PA_PlayerAlive(player)
                || !(player->GetButtons() & BUTTON_USE)
                || !PA_PlayerInSubZone(player, sub)) {
                sub->actor = -1;
            } else {
                sub->actorProgress += dt;
                if (sub->actorProgress >= need) {
                    sub->armed = false;
                    sub->actor = -1;
                    gi.Printf("PA_Invasion: bomb on %s defused\n", sub->name);
                    G_PrintToAllClients(
                        va("Bomb on %s defused\n", PA_Localize(sub->statusName))
                    );
                    PA_RefreshStatus();
                }
            }
        } else {
            int actor = PA_FindUseActor(sub, defender, false);
            if (actor >= 0) {
                sub->actor         = actor;
                sub->actorDefusing = true;
                sub->actorProgress = 0;
                float need = sub->disarmTime;
                if (PA_ClassesEnabled() && PA_IsEngineer(actor)) {
                    need /= PA_CvarFloat(
                        "dm_engineerDisarmExplSpeedup", 4);
                }
                gi.Printf("PA_Invasion: defusing bomb on %s by "
                          "client %d need %.0fs (disarm %.0f "
                          "engineer=%i)\n",
                          sub->name, actor,
                          need < 1 ? 1 : (float)(int)need,
                          sub->disarmTime,
                          PA_IsEngineer(actor) ? 1 : 0);
            }
        }
        return;
    }

    // Plant: bomb-team engineer (classes on) holds use in trigger.
    if (sub->actor >= 0 && !sub->actorDefusing) {
        Player *player = PA_ClientPlayer(sub->actor);
        float   need   = sub->armTime;

        if (PA_ClassesEnabled() && PA_IsEngineer(sub->actor)) {
            need /= PA_CvarFloat("dm_engineerPlantExplSpeedup", 4);
        }
        need = (float)(int)need; // script: stopwatch integral
        if (need < 1) need = 1;
        if (!PA_PlayerAlive(player) || !(player->GetButtons() & BUTTON_USE)
            || !PA_PlayerInSubZone(player, sub)) {
            sub->actor = -1;
        } else {
            sub->actorProgress += dt;
            if (sub->actorProgress >= need) {
                sub->armed     = true;
                sub->wasArmed  = true;
                sub->fuseLeft  = sub->fuseTime;
                if (PA_ClassesEnabled()) {
                    extern void PA_ConsumeExplosivePack(int entnum);
                    PA_ConsumeExplosivePack(sub->actor);
                }
                sub->actor = -1;
                gi.Printf(
                    "PA_Invasion: bomb planted on %s, fuse %.0fs%s\n",
                    sub->name, sub->fuseTime,
                    sub->usePlunger ? " (plunger)" : ""
                );
                G_PrintToAllClients(
                    va("Bomb planted on %s%s\n",
                       PA_Localize(sub->statusName),
                       sub->usePlunger ? "" : va(" - %.0f seconds", sub->fuseTime))
                );
                PA_RefreshStatus();
            }
        }
    } else {
        int actor = PA_FindUseActor(sub, sub->team, true);
        if (actor >= 0) {
            extern int PA_PlayerExplosivePacks(int entnum);
            if (!PA_ClassesEnabled()
                || PA_PlayerExplosivePacks(actor) > 0) {
                sub->actor         = actor;
                sub->actorDefusing = false;
                sub->actorProgress = 0;
                float need = sub->armTime;
                if (PA_ClassesEnabled() && PA_IsEngineer(actor)) {
                    need /= PA_CvarFloat(
                        "dm_engineerPlantExplSpeedup", 4);
                }
                gi.Printf("PA_Invasion: planting on %s by client %d "
                          "need %.0fs (arm %.0f engineer=%i packs=%i)\n",
                          sub->name, actor,
                          need < 1 ? 1 : (float)(int)need,
                          sub->armTime, PA_IsEngineer(actor) ? 1 : 0,
                          PA_PlayerExplosivePacks(actor));
            }
        }
    }
}

static void PA_TickFlip(pa_sub_t *sub, float dt)
{
    int defender = sub->team == TEAM_ALLIES ? TEAM_AXIS : TEAM_ALLIES;
    int i;

    // Use press (edge) in the trigger toggles the switch.
    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);
        bool    useNow;

        if (!PA_PlayerAlive(player)) {
            continue;
        }
        useNow = (player->GetButtons() & BUTTON_USE) != 0;
        if (!useNow || pa_prevUse[i] || !PA_PlayerInSubZone(player, sub)) {
            continue;
        }
        if ((int)player->GetTeam() == sub->team && !sub->threatened) {
            pa_sub_t *pair = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;

            sub->threatened = true;
            gi.Printf("PA_Invasion: switch %s flipped by attackers\n", sub->name);
            G_PrintToAllClients(
                va("%s threatened: %.0f seconds\n",
                   PA_Localize(sub->statusName), sub->timer)
            );
            if (!pair || pair->threatened) {
                sub->countdown = sub->timer;
                if (pair) {
                    pair->countdown = sub->timer;
                }
            }
            PA_RefreshStatus();
        } else if ((int)player->GetTeam() == defender && sub->threatened) {
            pa_sub_t *pair = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;

            sub->threatened = false;
            sub->countdown  = -1;
            if (pair) {
                pair->countdown = -1;
                // Retail defenders_flipped on one switch cancels
                // the pair countdown; the other switch stays
                // threatened until flipped back itself... in
                // practice both must be re-thrown to restart, so
                // clear the partner too.
                pair->threatened = false;
            }
            gi.Printf("PA_Invasion: switch %s flipped back by defenders\n", sub->name);
            G_PrintToAllClients(
                va("%s secured\n", PA_Localize(sub->statusName))
            );
            PA_RefreshStatus();
        }
    }

    if (sub->counted && sub->threatened && sub->countdown >= 0) {
        sub->countdown -= dt;
        if (sub->countdown <= 0) {
            PA_CompleteSub(sub, "switch held");
        }
    }
}

static void PA_TickRetrieve(pa_sub_t *sub, float dt)
{
    if (sub->actor >= 0) {
        Player *player = PA_ClientPlayer(sub->actor);

        if (!PA_PlayerAlive(player) || !(player->GetButtons() & BUTTON_USE)
            || !PA_PlayerInSubZone(player, sub)) {
            sub->actor = -1;
            PA_RefreshStatus();
        } else {
            sub->actorProgress += dt;
            if (sub->actorProgress >= sub->timer) {
                if (sub->removeItem && sub->itemName[0]) {
                    Entity *item = PA_FindEnt(sub->itemName);
                    if (item) {
                        item->hideModel();
                        item->setSolidType(SOLID_NOT);
                    }
                }
                PA_CompleteSub(sub, "item retrieved");
            }
        }
        return;
    }
    {
        int actor = PA_FindUseActor(sub, sub->team, false);
        if (actor >= 0) {
            sub->actor         = actor;
            sub->actorProgress = 0;
            PA_RefreshStatus();
        }
    }
}

static void PA_TickSteal(pa_sub_t *sub, float dt)
{
    pa_sub_t *escape = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
    int       i;

    (void)dt;
    if (sub->done) {
        return;
    }
    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);

        if (!PA_PlayerAlive(player) || (int)player->GetTeam() != sub->team) {
            continue;
        }
        if (PA_PlayerInSubZone(player, sub)) {
            sub->carrier = i;
            if (escape) {
                escape->carrier = i;
            }
            gi.Printf(
                "PA_Invasion: codebook stolen by %s\n",
                player->client ? player->client->pers.netname : "?"
            );
            G_PrintToAllClients("The codebook has been stolen\n");
            if (sub->itemName[0]) {
                Entity *item = PA_FindEnt(sub->itemName);
                if (item) {
                    item->hideModel();
                }
            }
            PA_CompleteSub(sub, "codebook stolen");
            return;
        }
    }
}

static void PA_TickEscape(pa_sub_t *sub, float dt)
{
    pa_sub_t *steal = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
    Player   *carrier;
    int       i;

    (void)dt;
    if (sub->carrier < 0) {
        // Dropped codebook: attacker touch picks it up, defender
        // touch returns it to its start (objective_3.scr).
        if (steal && steal->dropped) {
            for (i = 0; i < game.maxclients; i++) {
                Player *player = PA_ClientPlayer(i);
                float   dx, dy;

                if (!PA_PlayerAlive(player)) {
                    continue;
                }
                dx = player->origin[0] - steal->dropPos[0];
                dy = player->origin[1] - steal->dropPos[1];
                if (dx * dx + dy * dy > 128 * 128) {
                    continue;
                }
                if ((int)player->GetTeam() == sub->team) {
                    sub->carrier   = i;
                    steal->carrier = i;
                    steal->dropped = false;
                    G_PrintToAllClients("The codebook has been picked up\n");
                    PA_RefreshStatus();
                } else if ((int)player->GetTeam() == PA_DefenderTeam()) {
                    steal->dropped = false;
                    steal->done    = false;
                    if (steal->itemName[0]) {
                        Entity *item = PA_FindEnt(steal->itemName);
                        if (item) {
                            item->showModel();
                        }
                    }
                    G_PrintToAllClients("The codebook has been returned\n");
                    // Objective 2 reopens: current stays 3 in
                    // retail flow only if escape not reached; the
                    // steal must be redone before escape counts.
                    PA_RefreshStatus();
                }
                break;
            }
        }
        return;
    }
    carrier = PA_ClientPlayer(sub->carrier);
    if (!PA_PlayerAlive(carrier)) {
        // Drop where the carrier fell.
        if (steal && carrier) {
            steal->dropped    = true;
            steal->dropPos[0] = carrier->origin[0];
            steal->dropPos[1] = carrier->origin[1];
            steal->dropPos[2] = carrier->origin[2];
            steal->pos[0]     = steal->dropPos[0];
            steal->pos[1]     = steal->dropPos[1];
            steal->pos[2]     = steal->dropPos[2];
            steal->hasPos     = true;
        }
        sub->carrier = -1;
        if (steal) {
            steal->carrier = -1;
        }
        G_PrintToAllClients("The codebook has been dropped\n");
        PA_RefreshStatus();
        return;
    }
    if (steal && steal->done && PA_PlayerInSubZone(carrier, sub)) {
        PA_CompleteSub(sub, "codebook escaped");
    }
}

static void PA_TickPlunger(pa_sub_t *sub, float dt)
{
    pa_sub_t *b1 = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
    pa_sub_t *b2 = (b1 && b1->pair >= 0) ? &pa_subs[b1->pair] : NULL;
    int       actor;

    (void)dt;
    if (!b1 || !b2 || !b1->armed || !b2->armed) {
        return;
    }
    actor = PA_FindUseActor(sub, sub->team, false);
    if (actor >= 0) {
        gi.Printf("PA_Invasion: plunger used, bridge charges detonated\n");
        PA_ExplodeSub(b1, "plunger detonated");
        PA_ExplodeSub(b2, "plunger detonated");
        PA_CompleteSub(sub, "plunger detonated");
    }
}

static bool PA_SubActive(pa_sub_t *sub)
{
    if (sub->done || pa_finished) {
        return false;
    }
    if (sub->counted) {
        return sub->objective == pa_current;
    }
    if (sub->type == PA_SUB_FLIP) {
        return sub->objective == pa_current; // pair partner
    }
    // Extras (barricades): active once their objective is reached;
    // objective 0 extras from round start.
    return sub->objective <= pa_current;
}

// --- fallback capture zone -----------------------------------------
// Only for objectives where no counted sub-objective parsed (parse
// miss on a future map): the pre-slice-F behaviour, attacker holds
// the compass point.  Defender presence pauses (not retail
// occupation, but this path means retail mechanics are unknown).

static void PA_TickFallback(float dt)
{
    pa_objective_t *obj = &pa_objectives[pa_current - 1];
    int             i;
    bool            attackerIn = false, defenderIn = false;
    float           radius     = PA_CvarFloat("pa_obj_radius", 256);
    float           holdTime   = PA_CvarFloat("pa_obj_holdtime", 5);

    if (PA_CountedSubs(pa_current, NULL) > 0 || !obj->hasPos) {
        return;
    }
    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);
        float   dx, dy;

        if (!PA_PlayerAlive(player)) {
            continue;
        }
        dx = player->origin[0] - obj->pos[0];
        dy = player->origin[1] - obj->pos[1];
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
            PA_Invasion_CompleteCurrent("fallback capture zone");
        }
    } else if (!attackerIn && pa_holdProgress > 0) {
        pa_holdProgress = 0;
    }
}

// --- init / tick ---------------------------------------------------

void PA_Invasion_Init(void)
{
    const char *mapname;
    int         i;

    pa_active        = false;
    pa_finished      = false;
    pa_drive         = false;
    pa_driveSub      = -1;
    pa_current       = 1;
    pa_startTime     = 0;
    pa_lastTick      = 0;
    pa_holdProgress  = 0;
    pa_pool[0]       = pa_pool[1] = 100;
    pa_poolDeaths[0] = pa_poolDeaths[1] = 0;
    pa_poolSized     = false;
    pa_spawnSet[0]   = pa_spawnSet[1] = 1;
    pa_spawnSetWanted = 1;
    pa_attackerAdvanceAt = 0;
    pa_retreatTeam   = TEAM_NONE;
    pa_retreatUntil  = 0;
    pa_lastStatusRefresh = 0;
    memset(pa_objectives, 0, sizeof(pa_objectives));
    memset(pa_prevAlive, 0, sizeof(pa_prevAlive));
    memset(pa_prevUse, 0, sizeof(pa_prevUse));
    memset(pa_status, 0, sizeof(pa_status));

    mapname = level.mapname.c_str();
    if (!mapname || !*mapname) {
        mapname = gi.Cvar_Get("mapname", "", 0)->string;
    }
    // PA gametype 6 is Invasion; AA/Spearhead gametype 6 is
    // Liberation.  The .wld placement file only exists for PA maps.
    if ((int)g_gametype->integer != GT_LIBERATION || !mapname || !*mapname
        || (!strstr(mapname, "_inv") && !strstr(mapname, "_INV"))
        || gi.FS_ReadFile(va("maps/%s.wld", mapname), NULL, qtrue) == -1) {
        PA_SetCvar("g_num_objectives", "0");
        PA_SetCvar("g_invobjno", "0");
        PA_SetCvar("g_invcurrentobjective", "0");
        PA_SetCvar("ui_hud_objective", "");
        PA_SetCvar("cg_invalliedspawnpool", "");
        PA_SetCvar("cg_invaxisspawnpool", "");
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
        PA_SetCvar("pa_objstatus", "");
        PA_SetCvar("pa_radar", "");
        gi.setConfigstring(CS_CURRENT_OBJECTIVE, "-1");
        return;
    }
    gi.Cvar_Get("pa_obj_radius", "256", 0);
    gi.Cvar_Get("pa_obj_holdtime", "5", 0);
    PA_ParseMapScript(mapname);
    pa_active = true;

    PA_ResolveObjectivePositions();
    PA_ScanBarricades();
    PA_ResolveSubPositions();
    // _init spawn set (Bridge): first wave spawns there, respawns
    // progress to set 1 once the round is running.
    {
        bool hasInit[2] = {false, false};
        int  j;

        for (j = 1; j <= level.m_SimpleArchivedEntities.NumObjects(); j++) {
            SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(j);
            int                   sTeam, sSet, sVariant;

            if (PA_ParseSpawnName(ent->TargetName().c_str(), &sTeam, &sSet, &sVariant)
                && sSet == -1) {
                hasInit[PA_TeamIdx(sTeam)] = true;
                pa_spawnSet[PA_TeamIdx(sTeam)] = -1;
            }
        }
        pa_initSpawnSet = hasInit[0] || hasInit[1];
    }
    PA_ApplySpawnSets();
    PA_RefreshStatus();
    for (i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];
        gi.Printf(
            "PA_Invasion: sub %d obj%d type%d %s %s pos %s(%.0f %.0f %.0f) "
            "timer %.0f fuse %.0f/%.0f/%.0f\n",
            i, sub->objective, sub->type, sub->counted ? "counted" : "extra",
            sub->name, sub->hasPos ? "" : "UNRESOLVED ",
            sub->pos[0], sub->pos[1], sub->pos[2],
            sub->timer, sub->fuseTime, sub->armTime, sub->disarmTime
        );
    }
    gi.Printf(
        "PA_Invasion: active on %s, %d objectives, %s attack, clockside %s, "
        "roundlimit %d min\n",
        mapname,
        pa_numObjectives,
        pa_alliedAttackers ? "allies" : "axis",
        pa_clockSide == TEAM_ALLIES ? "allies" : pa_clockSide == TEAM_AXIS ? "axis" : "none",
        pa_roundLimitMin
    );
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

// Bot goal: an incomplete counted sub of the current objective
// (attackers work it, defenders hold it / defuse an armed bomb;
// plunger bombs planted first).  Bots distribute across the
// current objective's incomplete counted subs by entnum --
// multi-occupation and parallel destroyables stall if the whole
// team stacks on sub 1 -- and defenders take a guard ring
// around their sub instead of standing on the plant point.
// useMode: 0 stand in zone, 1 hold use, 2 press use (edges).
bool PA_Invasion_BotGoal(int team, int entnum, float *x, float *y, float *z, int *useMode)
{
    int       i, n = 0, pick;
    pa_sub_t *sub = NULL;
    bool      defender = team == PA_DefenderTeam();

    if (!PA_Invasion_Active()) {
        return false;
    }
    // Armed bomb: defenders defuse, attackers guard the bomb.
    for (i = 0; i < pa_numSubs; i++) {
        sub = &pa_subs[i];
        if (sub->counted && sub->objective == pa_current
            && sub->type == PA_SUB_DESTROY && sub->armed && !sub->done
            && sub->hasPos) {
            *x = sub->pos[0];
            *y = sub->pos[1];
            *z = sub->pos[2];
            *useMode = defender ? 1 : 0;
            if (!defender) {
                // Guard ring, not the bomb itself.
                float ang = (entnum * 137 % 360) * 0.0174533f;
                *x += cosf(ang) * 192.0f;
                *y += sinf(ang) * 192.0f;
            }
            return true;
        }
    }
    // Count incomplete counted subs with a position, then pick
    // this bot's share.  Deterministic in entnum: stable across
    // thinks, reshuffles only when a sub completes.
    for (i = 0; i < pa_numSubs; i++) {
        if (pa_subs[i].counted && !pa_subs[i].done
            && pa_subs[i].objective == pa_current && pa_subs[i].hasPos) {
            n++;
        }
    }
    if (!n) {
        return false;
    }
    pick = ((entnum % n) + n) % n;
    for (i = 0; i < pa_numSubs; i++) {
        if (pa_subs[i].counted && !pa_subs[i].done
            && pa_subs[i].objective == pa_current && pa_subs[i].hasPos) {
            if (pick-- == 0) {
                sub = &pa_subs[i];
                break;
            }
        }
    }
    if (!sub) {
        return false;
    }
    // Plunger bombs are uncounted pair members: plant them first.
    if (sub->type == PA_SUB_PLUNGER && sub->pair >= 0) {
        pa_sub_t *b1 = &pa_subs[sub->pair];
        pa_sub_t *b2 = b1->pair >= 0 ? &pa_subs[b1->pair] : NULL;

        if (b1 && !b1->armed && b1->hasPos) {
            sub = b1;
        } else if (b2 && !b2->armed && b2->hasPos) {
            sub = b2;
        }
    }
    // Flip pair (Wake obj4): the countdown only starts once BOTH
    // switches are threatened, and the partner is uncounted, so
    // without this attackers camp the thrown switch forever and
    // the objective can never complete on the bot path.
    if (sub->type == PA_SUB_FLIP && team == PA_AttackerTeam()
        && sub->threatened && sub->countdown < 0 && sub->pair >= 0
        && !pa_subs[sub->pair].threatened && !pa_subs[sub->pair].done) {
        sub = &pa_subs[sub->pair];
    }
    if (!sub->hasPos) {
        return false;
    }
    *x = sub->pos[0];
    *y = sub->pos[1];
    *z = sub->pos[2];
    // Multi-occupation (Airfield obj3): every trigger sharing the
    // targetname must be held at once; distribute bots across the
    // trigger volumes instead of stacking on the first one.
    if (sub->type == PA_SUB_MULTI_OCCUPY && sub->numTriggers > 0) {
        Entity *ents[PA_MAX_TRIGGERS];
        int     n = PA_FindEnts(sub->trigger[0], ents, PA_MAX_TRIGGERS);

        if (n > 1) {
            float pos[3];
            if (PA_EntPos(ents[abs(entnum) % n], pos)) {
                *x = pos[0];
                *y = pos[1];
                *z = pos[2];
            }
        }
    }
    // Dropped codebook: attackers go pick it up where it fell,
    // not to the (useless without it) escape trigger.
    if (sub->type == PA_SUB_ESCAPE && sub->carrier < 0 && sub->pair >= 0
        && pa_subs[sub->pair].dropped
        && team == PA_AttackerTeam()) {
        *x = pa_subs[sub->pair].dropPos[0];
        *y = pa_subs[sub->pair].dropPos[1];
        *z = pa_subs[sub->pair].dropPos[2];
    }
    switch (sub->type) {
    case PA_SUB_OCCUPY:
    case PA_SUB_MULTI_OCCUPY:
    case PA_SUB_STEAL:
    case PA_SUB_ESCAPE:
        *useMode = 0;
        break;
    case PA_SUB_FLIP:
        // Press (edge), not hold: attackers throw it, defenders
        // throw it back while threatened.
        if (team == PA_AttackerTeam()) {
            *useMode = sub->threatened ? 0 : 2;
        } else {
            *useMode = sub->threatened ? 2 : 0;
        }
        break;
    default:
        *useMode = team == PA_AttackerTeam() ? 1 : 0;
        break;
    }
    if (defender && *useMode == 0) {
        // Guard ring around the sub (deterministic per bot):
        // defenders cover approaches instead of stacking on the
        // capture/plant point where one grenade clears them.
        float ang = (entnum * 137 % 360) * 0.0174533f;
        float rad = 96.0f + (entnum * 61 % 96);
        *x += cosf(ang) * rad;
        *y += sinf(ang) * rad;
    } else {
        // Attackers/workers: small stable jitter so the team
        // does not stack on one point.
        *x += ((entnum * 37) % 161) - 80;
        *y += ((entnum * 53) % 161) - 80;
    }
    return true;
}

bool PA_Invasion_Tick(void)
{
    float dt;
    int   i, aliveCount[2] = {0, 0}, teamCount[2] = {0, 0};

    if (!pa_active || pa_finished) {
        return false;
    }
    if (!dmManager.IsGameActive()) {
        pa_lastTick = level.time;
        return false;
    }
    if (pa_startTime <= 0) {
        pa_startTime = level.time;
        pa_lastTick  = level.time;
        gi.Printf("PA_Invasion: round clock started\n");
        // _init first wave done: respawns progress to set 1.
        if (pa_initSpawnSet) {
            pa_spawnSet[0] = pa_spawnSet[1] = 1;
            PA_ApplySpawnSets();
        }
        PA_Publish();
        return false;
    }
    dt = level.time - pa_lastTick;
    pa_lastTick = level.time;
    if (dt <= 0) {
        return false;
    }
    if (dt > 1) {
        dt = 1;
    }

    // Attacker spawn-set advance after the retail delay.
    if (pa_attackerAdvanceAt > 0 && level.time >= pa_attackerAdvanceAt) {
        pa_spawnSet[PA_TeamIdx(PA_AttackerTeam())] = pa_spawnSetWanted;
        pa_attackerAdvanceAt = 0;
        gi.Printf(
            "PA_Invasion: attackers now spawn at set %d\n", pa_spawnSetWanted
        );
        PA_ApplySpawnSets();
    }

    // Player lifecycle: deaths (pool), respawns (pool).
    // Incapacitated counts as alive here: a down is not a
    // pool death and a revive is not a respawn.
    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);
        bool    alive  = player && !player->IsSpectator()
                         && player->deadflag == DEAD_NO
                         && player->health > 0;
        int     team;

        if (!player) {
            pa_prevAlive[i] = false;
            continue;
        }
        team = (int)player->GetTeam();
        if (team == TEAM_ALLIES || team == TEAM_AXIS) {
            teamCount[PA_TeamIdx(team)]++;
            if (alive) {
                aliveCount[PA_TeamIdx(team)]++;
            }
        }
        if (pa_prevAlive[i] && !alive
            && (team == TEAM_ALLIES || team == TEAM_AXIS)) {
            if (!pa_poolSized) {
                pa_poolDeaths[PA_TeamIdx(team)]++;
            }
        }
        if (!pa_prevAlive[i] && alive) {
            if (pa_poolSized
                && (team == TEAM_ALLIES || team == TEAM_AXIS)
                && level.time - pa_startTime > 6) {
                int idx = PA_TeamIdx(team);
                if (pa_pool[idx] > 0) {
                    pa_pool[idx]--;
                    PA_Publish();
                    if (pa_pool[idx] == 0) {
                        dmManager.StopTeamRespawn(team == TEAM_ALLIES ? CONTROLLER_ALLIES : CONTROLLER_AXIS);
                        gi.Printf(
                            "PA_Invasion: %s spawn pool empty, respawns stopped\n",
                            team == TEAM_ALLIES ? "allies" : "axis"
                        );
                    }
                }
            }
        }
        pa_prevAlive[i] = alive;
    }
    if (!pa_poolSized && level.time - pa_startTime >= 5) {
        PA_SizeSpawnPool();
    }
    // Pool exhausted and nobody alive: other team wins.
    if (pa_poolSized && level.time - pa_startTime > 10) {
        int team;
        for (team = 0; team < 2; team++) {
            int other = team == 0 ? TEAM_AXIS : TEAM_ALLIES;
            if (pa_pool[team] == 0 && aliveCount[team] == 0
                && teamCount[team] > 0) {
                PA_Finish(
                    other, team == 0 ? "allied pool exhausted" : "axis pool exhausted"
                );
                return false;
            }
        }
    }

    // Defender retreat: use press teleports to a new-set spawn.
    if (pa_retreatTeam != TEAM_NONE && level.time < pa_retreatUntil) {
        float delay = PA_CvarFloat("g_retreat_delay", 0);

        if (level.time >= pa_retreatUntil
                              - PA_CvarFloat("g_retreat_time", 10) + delay) {
            for (i = 0; i < game.maxclients; i++) {
                Player *player = PA_ClientPlayer(i);
                bool    useNow;

                if (!PA_PlayerAlive(player)
                    || (int)player->GetTeam() != pa_retreatTeam) {
                    continue;
                }
                useNow = (player->GetButtons() & BUTTON_USE) != 0;
                if (!useNow || pa_prevUse[i]) {
                    continue;
                }
                {
                    PlayerStart *spawn = player->GetDM_Team()
                                        ? player->GetDM_Team()->GetRandomTeamSpawnpoint(player)
                                        : NULL;
                    int cost = PA_CvarInt("g_retreat_cost", 0);

                    if (!spawn) {
                        continue;
                    }
                    if (cost && pa_poolSized
                        && pa_pool[PA_TeamIdx(pa_retreatTeam)] < cost) {
                        continue;
                    }
                    if (cost && pa_poolSized) {
                        pa_pool[PA_TeamIdx(pa_retreatTeam)] -= cost;
                    }
                    player->setOrigin(spawn->origin);
                    player->velocity = vec_zero;
                    player->link();
                    if (PA_CvarInt("g_retreat_respawn", 0)) {
                        player->health = player->max_health;
                    }
                    gi.centerprintf(player->edict, "Retreated to spawn set %d", pa_spawnSetWanted);
                    gi.Printf(
                        "PA_Invasion: defender %s retreated to set %d\n",
                        player->client->pers.netname, pa_spawnSetWanted
                    );
                    PA_Publish();
                }
            }
        }
    } else if (pa_retreatTeam != TEAM_NONE) {
        pa_retreatTeam = TEAM_NONE;
    }

    // Verification drive harness (pa_obj_drive): pin actors into
    // zones / drive use before the real mechanics consume it.
    PA_DriveTick();

    // Mechanics.
    for (i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];

        if (!PA_SubActive(sub)) {
            continue;
        }
        switch (sub->type) {
        case PA_SUB_OCCUPY:
        case PA_SUB_MULTI_OCCUPY:
            PA_TickOccupy(sub, dt);
            break;
        case PA_SUB_DESTROY:
            PA_TickDestroy(sub, dt);
            break;
        case PA_SUB_FLIP:
            PA_TickFlip(sub, dt);
            break;
        case PA_SUB_RETRIEVE:
            PA_TickRetrieve(sub, dt);
            break;
        case PA_SUB_STEAL:
            PA_TickSteal(sub, dt);
            break;
        case PA_SUB_ESCAPE:
            PA_TickEscape(sub, dt);
            break;
        case PA_SUB_PLUNGER:
            PA_TickPlunger(sub, dt);
            break;
        }
        if (pa_finished) {
            return false;
        }
    }
    PA_TickFallback(dt);

    // Track use edges for flip/retreat after mechanics consumed.
    for (i = 0; i < game.maxclients; i++) {
        Player *player = PA_ClientPlayer(i);
        pa_prevUse[i]  = player && (player->GetButtons() & BUTTON_USE) != 0;
    }

    // Timers/health in status lines + clock cvars, once a second.
    if (level.time - pa_lastStatusRefresh >= 1) {
        pa_lastStatusRefresh = level.time;
        PA_RefreshStatus();
    }

    // Round clock: retail dmroundlimit, else server timelimit;
    // clockside wins when it expires.
    {
        int limitMin = pa_roundLimitMin;
        if (!limitMin && timelimit) {
            limitMin = timelimit->integer;
        }
        if (limitMin > 0 && level.time - pa_startTime >= limitMin * 60) {
        if (pa_clockSide == TEAM_ALLIES || pa_clockSide == TEAM_AXIS) {
            PA_Finish(pa_clockSide, "round clock expired");
        } else {
            PA_Finish(TEAM_NONE, "round clock expired");
        }
            return true;
        }
    }
    return pa_finished;
}

// --- objective drive harness (verification) ------------------------
// pa_obj_drive on|off (server console only, like pa_obj_sub):
// pins suitable attacker players into the real trigger zones of
// the current objective and drives their use button, so the
// retail mechanics above (zone membership, engineer gating and
// packs, plant/fuse/defuse, occupy/flip/retrieve timers,
// steal/escape carrier, plunger pair, spawn-set advancement,
// win) run end to end without a human walking the map.
// Defenders stay free: defuse/contest/flip-back by defender bots
// is real interference the drive must overcome by retrying.
// Test driver only: it never completes a sub itself.

static float pa_driveSubSince;
static float pa_driveLogAt;
static bool  pa_driveCounter;      // exercise defuse/flip-back once
static int   pa_driveCounterState; // 0 pending, 1 seen, 2 done

typedef struct {
    pa_sub_t *sub;        // sub whose zone the actor stands in
    Entity   *triggerEnt; // specific trigger (multi-occupy), or NULL
    float     pos[3];     // explicit stand point (escape drop), if set
    bool      hasPos;
    int       useMode;    // 0 stand, 1 hold use, 2 press edges
    bool      engineer;   // actor must be engineer (classes on)
    int       client;     // specific client (carrier), -1 any
    int       team;       // actor team, 0 = attackers
} pa_drive_task_t;

// Stand point inside the zone: trigger volume centre at floor
// level, else sub position; verified with the real zone check,
// ring offsets when the centre is outside (bomb model centre vs
// its proximity trigger).  Returns false only with no position.
static bool PA_DriveStandPoint(pa_drive_task_t *task, Player *actor, float *out)
{
    float centre[3];
    int   ring, dir;

    if (task->hasPos) {
        out[0] = task->pos[0];
        out[1] = task->pos[1];
        out[2] = task->pos[2] + 8;
        return true;
    }
    if (task->triggerEnt && task->triggerEnt->absmax.x > task->triggerEnt->absmin.x
        && task->triggerEnt->absmax.y > task->triggerEnt->absmin.y
        && task->triggerEnt->absmax.z > task->triggerEnt->absmin.z) {
        centre[0] = (task->triggerEnt->absmin.x + task->triggerEnt->absmax.x) * 0.5f;
        centre[1] = (task->triggerEnt->absmin.y + task->triggerEnt->absmax.y) * 0.5f;
        centre[2] = task->triggerEnt->absmin.z + 8;
    } else if (task->sub->hasPos) {
        centre[0] = task->sub->pos[0];
        centre[1] = task->sub->pos[1];
        centre[2] = task->sub->pos[2] + 8;
    } else {
        return false;
    }

    for (ring = 0; ring <= 8; ring++) {
        for (dir = 0; dir < (ring ? 8 : 1); dir++) {
            static const float dirs[8][2] = {
                {1, 0}, {1, 1}, {0, 1}, {-1, 1},
                {-1, 0}, {-1, -1}, {0, -1}, {1, -1}
            };
            float  cand[3];
            Vector saved = actor->origin;
            bool   inZone;

            cand[0] = centre[0] + dirs[dir][0] * ring * 32;
            cand[1] = centre[1] + dirs[dir][1] * ring * 32;
            cand[2] = centre[2];
            actor->setOrigin(Vector(cand[0], cand[1], cand[2]));
            actor->link();
            inZone = task->triggerEnt
                         ? PA_PlayerInTrigger(actor, task->triggerEnt)
                         : PA_PlayerInSubZone(actor, task->sub);
            actor->setOrigin(saved);
            actor->link();
            if (inZone) {
                out[0] = cand[0];
                out[1] = cand[1];
                out[2] = cand[2];
                return true;
            }
        }
    }
    out[0] = centre[0];
    out[1] = centre[1];
    out[2] = centre[2];
    if (level.time - pa_driveLogAt > 30) {
        pa_driveLogAt = level.time;
        gi.Printf(
            "PA_Drive: WARNING no sampled stand point inside zone of "
            "%s (centre %.0f %.0f %.0f)\n",
            task->sub->name, centre[0], centre[1], centre[2]
        );
    }
    return true;
}

static void PA_DriveTick(void)
{
    pa_drive_task_t tasks[PA_MAX_TRIGGERS + 2];
    int             numTasks = 0;
    bool            used[PA_MAX_CLIENTS];
    pa_sub_t       *sub;
    int             t, i;

    if (!pa_drive || pa_finished) {
        return;
    }
    sub = PA_FirstIncompleteSub();
    if (!sub) {
        return;
    }
    if ((int)(sub - pa_subs) != pa_driveSub) {
        pa_driveSub      = (int)(sub - pa_subs);
        pa_driveSubSince = level.time;
        gi.Printf(
            "PA_Drive: objective %d driving sub %s (type %d)\n",
            pa_current, sub->name, sub->type
        );
    } else if (level.time - pa_driveSubSince > 240
               && level.time - pa_driveLogAt > 60) {
        pa_driveLogAt = level.time;
        gi.Printf(
            "PA_Drive: STALL sub %s incomplete after %.0fs (armed %d "
            "threatened %d countdown %.0f actor %d carrier %d)\n",
            sub->name, level.time - pa_driveSubSince, (int)sub->armed,
            (int)sub->threatened, sub->countdown, sub->actor, sub->carrier
        );
    }

    memset(tasks, 0, sizeof(tasks));
    for (t = 0; t < (int)(sizeof(tasks) / sizeof(tasks[0])); t++) {
        tasks[t].client = -1;
        tasks[t].sub    = sub;
    }

    // Counter-play exercise (pa_obj_drive on counter): once per
    // map, drive a defender to defuse the first planted bomb or
    // flip back the first threatened switch, so those retail
    // paths run too; attackers then redo the sub for real.
    if (pa_driveCounter && pa_driveCounterState < 2) {
        if (sub->type == PA_SUB_DESTROY && sub->armed) {
            pa_driveCounterState     = 1;
            tasks[numTasks].triggerEnt = PA_BombTrigger(sub);
            tasks[numTasks].useMode    = 1;
            tasks[numTasks].team       = PA_DefenderTeam();
            numTasks++;
        } else if (sub->type == PA_SUB_FLIP && sub->threatened) {
            pa_driveCounterState = 1;
            tasks[numTasks].useMode = 2;
            tasks[numTasks].team    = PA_DefenderTeam();
            numTasks++;
        } else if (pa_driveCounterState == 1) {
            pa_driveCounterState = 2;
            gi.Printf("PA_Drive: counter-play done, attackers redo %s\n",
                      sub->name);
        }
    }

    if (numTasks == 0) switch (sub->type) {
    case PA_SUB_OCCUPY:
    case PA_SUB_STEAL:
        tasks[numTasks++].useMode = 0;
        break;
    case PA_SUB_RETRIEVE:
        tasks[numTasks++].useMode = 1;
        break;
    case PA_SUB_MULTI_OCCUPY: {
        Entity *ents[PA_MAX_TRIGGERS];
        int     n = PA_FindEnts(sub->trigger[0], ents, PA_MAX_TRIGGERS);
        int     j;

        for (j = 0; j < n && numTasks < PA_MAX_TRIGGERS; j++) {
            tasks[numTasks].triggerEnt = ents[j];
            tasks[numTasks].useMode    = 0;
            numTasks++;
        }
        break;
    }
    case PA_SUB_FLIP: {
        pa_sub_t *pair = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;

        if (sub->countdown >= 0) {
            break; // counting down; defenders may flip it back
        }
        if (!sub->threatened) {
            tasks[numTasks++].useMode = 2;
        }
        if (pair && !pair->threatened && !pair->done) {
            tasks[numTasks].sub     = pair;
            tasks[numTasks].useMode = 2;
            numTasks++;
        }
        break;
    }
    case PA_SUB_DESTROY:
        if (!sub->armed) {
            tasks[numTasks].triggerEnt = PA_BombTrigger(sub);
            tasks[numTasks].useMode    = 1;
            tasks[numTasks].engineer   = true;
            numTasks++;
        }
        // armed: stand clear and let the fuse (or a defuse) run
        break;
    case PA_SUB_PLUNGER: {
        pa_sub_t *b1 = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;
        pa_sub_t *b2 = (b1 && b1->pair >= 0) ? &pa_subs[b1->pair] : NULL;

        if (b1 && !b1->armed) {
            tasks[numTasks].sub        = b1;
            tasks[numTasks].triggerEnt = PA_BombTrigger(b1);
            tasks[numTasks].useMode    = 1;
            tasks[numTasks].engineer   = true;
            numTasks++;
        } else if (b2 && !b2->armed) {
            tasks[numTasks].sub        = b2;
            tasks[numTasks].triggerEnt = PA_BombTrigger(b2);
            tasks[numTasks].useMode    = 1;
            tasks[numTasks].engineer   = true;
            numTasks++;
        } else {
            tasks[numTasks++].useMode = 1; // use the plunger
        }
        break;
    }
    case PA_SUB_ESCAPE: {
        pa_sub_t *steal = sub->pair >= 0 ? &pa_subs[sub->pair] : NULL;

        if (sub->carrier >= 0) {
            tasks[numTasks].client  = sub->carrier;
            tasks[numTasks].useMode = 0;
            numTasks++;
        } else if (steal && steal->dropped) {
            tasks[numTasks].pos[0]  = steal->dropPos[0];
            tasks[numTasks].pos[1]  = steal->dropPos[1];
            tasks[numTasks].pos[2]  = steal->dropPos[2];
            tasks[numTasks].hasPos  = true;
            tasks[numTasks].useMode = 0;
            numTasks++;
        }
        break;
    }
    }

    memset(used, 0, sizeof(used));
    for (t = 0; t < numTasks; t++) {
        pa_drive_task_t *task  = &tasks[t];
        int              actor = -1;
        float            stand[3];
        Player          *player;

        if (task->client >= 0) {
            actor = task->client;
        } else {
            // First alive attacker; engineers first when required
            // (plant gating), lowest client number otherwise so a
            // local human (client 0) is driven in client runs.
            int pass;
            for (pass = 0; pass < 2 && actor < 0; pass++) {
                for (i = 0; i < game.maxclients; i++) {
                    Player *cand = PA_ClientPlayer(i);

                    if (used[i] || !PA_PlayerAlive(cand)
                        || (int)cand->GetTeam()
                               != (task->team ? task->team
                                              : PA_AttackerTeam())) {
                        continue;
                    }
                    if (task->engineer && PA_ClassesEnabled()
                        && (PA_IsEngineer(i) != (pass == 0)
                            || (pass == 0 && PA_PlayerExplosivePacks(i) <= 0))) {
                        continue;
                    }
                    actor = i;
                    break;
                }
            }
        }
        if (actor < 0 || actor >= PA_MAX_CLIENTS) {
            if (level.time - pa_driveLogAt > 30) {
                pa_driveLogAt = level.time;
                gi.Printf(
                    "PA_Drive: no alive %s for sub %s%s\n",
                    task->team ? "defender" : "attacker",
                    task->sub->name, task->engineer ? " (engineer)" : ""
                );
            }
            continue;
        }
        player = PA_ClientPlayer(actor);
        if (!PA_PlayerAlive(player)) {
            continue; // carrier dead/respawning; drop logic runs
        }
        used[actor] = true;
        if (!PA_DriveStandPoint(task, player, stand)) {
            continue;
        }
        player->setOrigin(Vector(stand[0], stand[1], stand[2]));
        player->velocity = vec_zero;
        player->link();
        if (task->useMode == 1) {
            player->SetButtons(player->GetButtons() | BUTTON_USE);
        } else if (task->useMode == 2) {
            // press edges: half-second on, half-second off
            if ((int)(level.time * 2) % 2) {
                player->SetButtons(player->GetButtons() | BUTTON_USE);
            } else {
                player->SetButtons(player->GetButtons() & ~BUTTON_USE);
            }
        } else {
            player->SetButtons(player->GetButtons() & ~BUTTON_USE);
        }
    }
}

qboolean PA_ObjDriveCommand(gentity_s *ent)
{
    const char *arg = gi.Argc() > 1 ? gi.Argv(1) : "on";

    (void)ent;
    // Cheat-gated like god/noclip so a listen-server client can
    // drive its own objective verification; pa_obj_sub (instant
    // completion) stays server-console only.
    if (!sv_cheats->integer) {
        gi.Printf("PA_Drive: requires sv_cheats\n");
        return qtrue;
    }
    pa_drive             = Q_stricmp(arg, "off") != 0;
    pa_driveCounter      = gi.Argc() > 2
                           && !Q_stricmp(gi.Argv(2), "counter");
    pa_driveCounterState = 0;
    pa_driveSub          = -1;
    pa_driveLogAt        = 0;
    gi.Printf(
        "PA_Drive: %s%s\n", pa_drive ? "on" : "off",
        pa_driveCounter ? " (counter-play once)" : ""
    );
    return qtrue;
}

// --- console commands ----------------------------------------------

qboolean PA_ObjStatusCommand(gentity_s *ent)
{
    int i;

    (void)ent;
    if (!pa_active) {
        gi.Printf("PA_Invasion: inactive (gametype %d)\n", (int)g_gametype->integer);
        return qtrue;
    }
    gi.Printf(
        "PA_Invasion: objective %d/%d, %s attack, clockside %s, "
        "pool allies=%d axis=%d%s, spawn sets allies=%d axis=%d, "
        "elapsed %.0fs\n",
        pa_current > pa_numObjectives ? pa_numObjectives : pa_current,
        pa_numObjectives,
        pa_alliedAttackers ? "allies" : "axis",
        pa_clockSide == TEAM_ALLIES ? "allies" : pa_clockSide == TEAM_AXIS ? "axis" : "none",
        pa_pool[0], pa_pool[1], pa_poolSized ? "" : " (unsized)",
        pa_spawnSet[0], pa_spawnSet[1],
        pa_startTime > 0 ? level.time - pa_startTime : 0
    );
    for (i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];
        gi.Printf(
            "  sub %d obj%d type%d %s %s%s%s pos (%.0f %.0f %.0f)%s "
            "timer %.0f fuse %.0f/%.0f/%.0f health %.0f/%.0f "
            "bomb %s hurt %s trig %s\n",
            i, sub->objective, sub->type,
            sub->counted ? "counted" : "extra",
            sub->name, sub->done ? " DONE" : "", sub->armed ? " ARMED" : "",
            sub->pos[0], sub->pos[1], sub->pos[2],
            sub->hasPos ? "" : " UNRESOLVED",
            sub->timer, sub->fuseTime, sub->armTime, sub->disarmTime,
            sub->healthLeft, sub->brinkHealth,
            sub->bombName[0] ? sub->bombName : "-",
            sub->hurtName[0] ? sub->hurtName : "-",
            sub->numTriggers > 0 ? sub->trigger[0] : "-"
        );
    }
    return qtrue;
}

// Verification staging: teleport a player to the first
// incomplete destroy sub of the current objective so
// plant/defuse can be driven from a client cfg.
bool PA_Invasion_TeleportToDestroy(int entnum)
{
    Player *player = PA_ClientPlayer(entnum);
    if (!pa_active || !player) return false;
    for (int i = 0; i < pa_numSubs; i++) {
        pa_sub_t *sub = &pa_subs[i];
        if (sub->type != PA_SUB_DESTROY || sub->done
            || sub->objective != pa_current || !sub->hasPos) {
            continue;
        }
        player->setOrigin(Vector(sub->pos[0], sub->pos[1],
                                 sub->pos[2] + 8));
        player->velocity = vec_zero;
        gi.Printf("PA_Invasion: teleported client %d to destroy "
                  "sub %s team=%i arm=%.0f disarm=%.0f "
                  "pos=(%.0f %.0f %.0f)\n",
                  entnum, sub->name, sub->team, sub->armTime,
                  sub->disarmTime, sub->pos[0], sub->pos[1],
                  sub->pos[2]);
        return true;
    }
    gi.Printf("PA_Invasion: no destroy sub on objective %d\n",
              pa_current);
    return false;
}

qboolean PA_ObjCompleteCommand(gentity_s *ent)
{
    (void)ent;
    if (!PA_Invasion_CompleteCurrent("pa_obj_complete console command")) {
        gi.Printf("PA_Invasion: no objective to complete\n");
    }
    return qtrue;
}

// pa_obj_sub <index|name>: complete one sub-objective (verification).
qboolean PA_ObjSubCommand(gentity_s *ent)
{
    const char *arg = gi.Argc() > 1 ? gi.Argv(1) : NULL;
    int         i;

    (void)ent;
    if (!arg || !*arg) {
        gi.Printf("usage: pa_obj_sub <index|targetname>\n");
        return qtrue;
    }
    for (i = 0; i < pa_numSubs; i++) {
        if ((atoi(arg) == i && isdigit((unsigned char)arg[0]))
            || !Q_stricmp(pa_subs[i].name, arg)) {
            if (pa_subs[i].type == PA_SUB_DESTROY) {
                PA_ExplodeSub(&pa_subs[i], "pa_obj_sub console command");
            } else {
                PA_CompleteSub(&pa_subs[i], "pa_obj_sub console command");
            }
            return qtrue;
        }
    }
    gi.Printf("PA_Invasion: no sub-objective \"%s\"\n", arg);
    return qtrue;
}

qboolean PA_ObjResetCommand(gentity_s *ent)
{
    (void)ent;
    PA_Invasion_Init();
    PA_Publish();
    return qtrue;
}
