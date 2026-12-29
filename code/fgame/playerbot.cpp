/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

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
// playerbot.cpp: Multiplayer bot system.
//
// FIXME: Refactor code and use OOP-based state system

#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "consoleevent.h"
#include "debuglines.h"
#include "scriptexception.h"
#include "vehicleturret.h"
#include "weaputils.h"
#include "windows.h"
#include "g_bot.h"
#include "pa_invasion.h"

// We assume that we have limited access to the server-side
// and that most logic come from the playerstate_s structure

CLASS_DECLARATION(Listener, BotController, NULL) {
    {NULL, NULL}
};

BotController::botfunc_t BotController::botfuncs[MAX_BOT_FUNCTIONS];

BotController::BotController()
{
    if (LoadingSavegame) {
        return;
    }

    m_botCmd.serverTime = 0;
    m_botCmd.msec       = 0;
    m_botCmd.buttons    = 0;
    m_botCmd.angles[0]  = ANGLE2SHORT(0);
    m_botCmd.angles[1]  = ANGLE2SHORT(0);
    m_botCmd.angles[2]  = ANGLE2SHORT(0);

    m_botCmd.forwardmove = 0;
    m_botCmd.rightmove   = 0;
    m_botCmd.upmove      = 0;

    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;
    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = DEFAULT_VIEWHEIGHT;

    m_iCuriousTime        = 0;
    m_iAttackTime         = 0;
    m_iEnemyEyesTag       = -1;
    m_iContinuousFireTime = 0;
    m_iLastSeenTime       = 0;
    m_iLastUnseenTime     = 0;
    m_iLastBurstTime      = 0;

    m_iNextTauntTime = 0;

    m_fPASkill         = 0;
    m_bPADeadRolled    = false;
    m_iPAWeaponIdx     = -1;
    m_iPATeam          = -1;
    m_iPAReactMs       = 0;
    m_iPAAcquireTime   = 0;
    m_vPAAimTarget     = vec_zero;
    m_iPANextTrigger   = 0;
    m_iPAStrafeTime    = 0;
    m_iPAKills         = 0;
    m_iPADeaths        = 0;
    m_iPALastStatsLog  = 0;
    m_iPAMgMountTime   = 0;
    m_iPAMgSeekTime    = 0;
    m_iPAMgCooldown    = 0;
    m_iPAObjLog        = 0;
    m_vAimOffset       = vec_zero;
    m_iLastAimTime     = 0;
    m_iAttackStopAimTime = 0;
    m_iLastFireTime    = 0;

    m_StateFlags = 0;
}

BotController::~BotController()
{
    if (controlledEnt) {
        controlledEnt->delegate_gotKill.Remove(delegateHandle_gotKill);
        controlledEnt->delegate_killed.Remove(delegateHandle_killed);
        controlledEnt->delegate_stufftext.Remove(delegateHandle_stufftext);
        controlledEnt->delegate_spawned.Remove(delegateHandle_spawned);
    }
}

BotMovement& BotController::GetMovement()
{
    return movement;
}

void BotController::Init(void)
{
    for (int i = 0; i < MAX_BOT_FUNCTIONS; i++) {
        botfuncs[i].BeginState = &BotController::State_DefaultBegin;
        botfuncs[i].EndState   = &BotController::State_DefaultEnd;
    }

    InitState_Attack(&botfuncs[0]);
    InitState_Curious(&botfuncs[1]);
    InitState_Grenade(&botfuncs[2]);
    InitState_Idle(&botfuncs[3]);
    //InitState_Weapon(&botfuncs[4]);
}

void BotController::GetUsercmd(usercmd_t *ucmd)
{
    *ucmd = m_botCmd;
}

void BotController::GetEyeInfo(usereyes_t *eyeinfo)
{
    *eyeinfo = m_botEyes;
}

// Cached: FS_ReadFile per think would hitch the server frame.
static bool PA_BotMap()
{
    static str  cachedMap;
    static bool cachedPA = false;
    if (cachedMap != level.mapname) {
        cachedMap = level.mapname;
        cachedPA  = gi.FS_ReadFile(va("maps/%s.wld", level.mapname.c_str()), NULL, qtrue) != -1;
    }
    return cachedPA;
}

/* DEVIATION (toggleable via sv_maxbots/sv_numbots, default off):
   retail Pacific Assault had no multiplayer bots at all.  Where
   retail behaviour exists it is kept exact -- authored .hag
   damage/delay/clip/spread/range and the retail class/weapon
   select flow; only bot skill (reaction, aim error, burst
   discipline, steering) is invented, and tuned conservatively.
   Pacific Assault bot loadouts.  Retail PA had no bots, so the
   pool is the retail variable-equip list from the class-select
   menus (dm_combatclassselect[_axis].urc, mirrored by the
   secondaryselect names in player.cpp), weighted so rifles are
   the common spawn and sniper/MG/shotgun stay occasional.
   delayMs mirrors the authored .hag dm delay (PA_WeaponDef log)
   and only paces the bot's trigger finger; the fire path still
   enforces the real delay/clip/reload.  rangeLo/rangeHi is the
   band the bot tries to fight in, errMul scales aim error. */
struct PABotWeapon {
    int         idx;       // pa_weapons[] index
    const char *select;    // secondaryselect argument
    int         weight;
    int         delayMs;
    bool        automatic;
    float       rangeLo;
    float       rangeHi;
    float       errMul;
    int         burstMs;   // trigger held/toggled this long...
    int         pauseMs;   // ...then a discipline pause
};
static const PABotWeapon pa_bot_allied[] = {
    // idx select        wt delay auto  lo    hi    err  burst pause
    {3,  "garand",       34, 199, false, 450, 1100, 1.0f, 650, 700},
    {4,  "m1Carbine",    18, 149, false, 350, 900,  1.05f, 600, 600},
    {5,  "springfield",  8, 1749, false, 800, 2200, 0.55f, 150, 250},
    {6,  "m1Sniper",     6, 1749, false, 1000, 2600, 0.45f, 150, 350},
    {10, "thompson50",   14, 99,  true,  150, 550,  1.25f, 800, 550},
    {12, "reising55",    6, 99,  true,  150, 500,  1.3f, 750, 550},
    {15, "browning",     8, 149, true,  350, 850,  1.05f, 750, 800},
    {17, "riot",         6, 749, false, 80,  350,  1.4f, 250, 450},
};
static const PABotWeapon pa_bot_axis[] = {
    {8,  "japan44",      30, 1749, false, 700, 2000, 0.6f, 150, 250},
    {7,  "arisaka",      30, 1749, false, 800, 2200, 0.55f, 150, 250},
    {13, "model100smg",  18, 99,  true,  150, 550,  1.25f, 800, 550},
    {16, "Model96LMG",   14, 149, true,  350, 850,  1.05f, 750, 800},
    {9,  "JPNsniper",    8, 1990, false, 1000, 2600, 0.45f, 150, 350},
};
static const PABotWeapon *PA_BotWeaponFor(int idx)
{
    for (const PABotWeapon& w : pa_bot_allied) {
        if (w.idx == idx) return &w;
    }
    for (const PABotWeapon& w : pa_bot_axis) {
        if (w.idx == idx) return &w;
    }
    return &pa_bot_allied[0]; // Garand fallback
}

/* Roll a retail class + variable-equip weapon for this bot's
   team and push it through the same console commands the
   select menus stuff, so EquipWeapons spawns it every life.
   Without this, Auto_Join_DM_Team gives every bot the side's
   first gun (Garand / Japan 44) forever. */
void BotController::PA_RollLoadout(bool force)
{
    if (!PA_BotMap() || !controlledEnt || !controlledEnt->client) {
        return;
    }
    const int team = (int)controlledEnt->GetTeam();
    if (team != TEAM_ALLIES && team != TEAM_AXIS) {
        return;
    }
    if (!force && m_iPAWeaponIdx >= 0 && m_iPATeam == team) {
        return;
    }
    if (m_fPASkill <= 0) {
        // One skill roll per bot, kept across lives: a named
        // roster regular is recognisably sharper or sloppier.
        m_fPASkill = 0.9f + G_Random(0.3f); // conservative spread
    }
    const PABotWeapon *pool  = team == TEAM_AXIS ? pa_bot_axis : pa_bot_allied;
    const int          count = team == TEAM_AXIS
                                   ? (int)(sizeof(pa_bot_axis) / sizeof(pa_bot_axis[0]))
                                   : (int)(sizeof(pa_bot_allied) / sizeof(pa_bot_allied[0]));
    int total = 0;
    for (int i = 0; i < count; i++) {
        total += pool[i].weight;
    }
    int roll = rand() % total;
    const PABotWeapon *pick = &pool[0];
    for (int i = 0; i < count; i++) {
        if (roll < pool[i].weight) {
            pick = &pool[i];
            break;
        }
        roll -= pool[i].weight;
    }
    // Class drives the backpack kit + PA_BotClassUse
    // (player.cpp); keep the roster mixed: mostly infantry.
    static const char *classes[] = {"infantry", "infantry", "infantry",
                                    "corpsman", "engineer", "ammotech"};
    // Invasion: only engineers plant (classes on) and they defuse
    // fastest, so bias bot classes engineer-heavy or objectives
    // stall with no planter on the attacking team.
    static const char *invClasses[] = {"engineer", "engineer", "engineer",
                                       "infantry", "infantry", "corpsman",
                                       "ammotech"};
    const char *cls = PA_Invasion_Active() ? invClasses[rand() % 7]
                                           : classes[rand() % 6];
    m_iPAWeaponIdx  = pick->idx;
    m_iPATeam       = team;
    SendCommand(va("combatclassselect %s", cls));
    SendCommand(va("secondaryselect %s", pick->select));
    SendCommand("classselectiondone");
    gi.Printf("PA_BotLoadout: %s team=%s class=%s weapon=%s skill=%.2f\n",
              controlledEnt->client->pers.netname,
              team == TEAM_AXIS ? "axis" : "allies", cls, pick->select,
              m_fPASkill);
}

void BotController::UpdateBotStates(void)
{
    m_botCmd.serverTime = level.svsTime;

    {
        static int lastLog = 0;
        if (level.inttime >= lastLog + 10000) {
            lastLog = level.inttime;
            gi.Printf(
                "PA_Bot: think %s team %i dead %i spectator %i moving %i origin (%.0f %.0f %.0f) goal (%.0f %.0f %.0f) fwd %i atk %i cur %i enemy %i weap %i states %i vel (%.0f %.0f %.0f) flags %i pmtype %i pmflags %i movetype %i ground %i\n",
                controlledEnt->client ? controlledEnt->client->pers.netname : "?",
                (int)controlledEnt->GetTeam(), (int)controlledEnt->IsDead(),
                (int)controlledEnt->IsSpectator(), (int)movement.IsMoving(),
                controlledEnt->origin.x, controlledEnt->origin.y, controlledEnt->origin.z,
                movement.GetCurrentGoal().x, movement.GetCurrentGoal().y, movement.GetCurrentGoal().z,
                (int)m_botCmd.forwardmove, m_iAttackTime, m_iCuriousTime,
                (int)(m_pEnemy != NULL), (int)(controlledEnt->GetActiveWeapon(WEAPON_MAIN) != NULL),
                (int)m_StateFlags,
                controlledEnt->velocity.x, controlledEnt->velocity.y,
                controlledEnt->velocity.z, (int)controlledEnt->flags,
                controlledEnt->client ? (int)controlledEnt->client->ps.pm_type : -1,
                controlledEnt->client ? (int)controlledEnt->client->ps.pm_flags : -1,
                controlledEnt->getMoveType(),
                controlledEnt->groundentity ? 1 : 0
            );
        }
    }

    if (PA_BotMap() && level.inttime >= m_iPALastStatsLog + 30000) {
        m_iPALastStatsLog = level.inttime;
        gi.Printf("PA_BotStats: %s kills=%i deaths=%i weapon=%s skill=%.2f\n",
                  controlledEnt->client ? controlledEnt->client->pers.netname : "?",
                  m_iPAKills, m_iPADeaths,
                  PA_BotWeaponFor(m_iPAWeaponIdx)->select, m_fPASkill);
    }

    if (PA_BotMap() && !controlledEnt->IsDead()
        && !controlledEnt->IsSpectator()) {
        extern bool PA_PlayerIncapacitated(int entnum);
        if (PA_PlayerIncapacitated(controlledEnt->entnum)) {
            m_bPADeadRolled = true;
            // Down: wait for a corpsman (server taps bots
            // out after 20s); no move/fire/use spam.
            m_botCmd.buttons = 0;
            m_botCmd.forwardmove = m_botCmd.rightmove
                = m_botCmd.upmove = 0;
            return;
        }
    }

    if (controlledEnt->IsDead() || controlledEnt->IsSpectator()) {
        if (PA_BotMap() && controlledEnt->IsDead()
            && m_bPADeadRolled) {
            // Tap-out deaths never fired delegate_killed;
            // re-roll the next life here (once per death).
            // Normal deaths re-roll in Killed().
            m_bPADeadRolled = false;
            PA_RollLoadout(true);
        }
        // The bot should respawn
        m_botCmd.buttons ^= BUTTON_ATTACKLEFT;
        /* PA FFA: the attack-button respawn path never fired for
           bots (verified: dead bot stayed dead minutes), so post
           the respawn event directly, once per death. */
        if (PA_BotMap() && controlledEnt->IsDead()
            && !controlledEnt->EventPending(EV_Player_Respawn)) {
            // Stagger respawns: a fixed 2s for every bot made
            // whole squads reappear on the same tick.
            const float delay = 1.5f + G_Random(2.0f);
            controlledEnt->PostEvent(EV_Player_Respawn, delay);
            gi.Printf("PA_Bot: %s dead, respawn in %.1fs\n",
                      controlledEnt->client
                          ? controlledEnt->client->pers.netname : "?",
                      delay);
        }
        return;
    }

    if (g_bot_manualmove->integer) {
        m_botCmd.buttons = 0;
        m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
        return;
    }

    if (!controlledEnt->client->pers.dm_primary[0]) {
        Event *event;

        //
        // Primary weapon
        //
        event = new Event(EV_Player_PrimaryDMWeapon);
        event->AddString("auto");

        controlledEnt->ProcessEvent(event);
    }

    if (controlledEnt->GetTeam() == TEAM_NONE || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        float time;

        // Add some delay to avoid telefragging
        time = controlledEnt->entnum / 20.0;

        if (controlledEnt->EventPending(EV_Player_AutoJoinDMTeam)) {
            return;
        }

        //
        // Team
        //
        controlledEnt->PostEvent(EV_Player_AutoJoinDMTeam, time);
        return;
    }

    if (PA_BotMap() && controlledEnt->origin.z < -2000) {
        // Fell through a terrain-heightfield hole: put the bot back on
        // a spawn point instead of falling forever.  Pick a spot away
        // from living players (the first listed spawn could be camped
        // or occupied), with jitter so bots don't stack on one point.
        Vector best;
        float  bestScore = -1;
        for (int i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
            SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
            if (Q_stricmp(ent->getClassID(), "info_player_deathmatch")) {
                continue;
            }
            float minDistSq = Square(23170.0f);
            for (int j = 0; j < game.maxclients; j++) {
                gentity_t *other = &g_entities[j];
                if (!other->inuse || !other->entity || other->entity == controlledEnt
                    || !other->entity->IsSubclassOfPlayer()) {
                    continue;
                }
                Player *p = static_cast<Player *>(other->entity);
                if (p->IsDead() || p->IsSpectator()) {
                    continue;
                }
                const float d = (p->origin - ent->origin).lengthSquared();
                if (d < minDistSq) {
                    minDistSq = d;
                }
            }
            const float score = sqrt(minDistSq) * (0.7f + G_Random(0.6f));
            if (score > bestScore) {
                bestScore = score;
                best      = ent->origin;
            }
        }
        if (bestScore >= 0) {
            gi.Printf("PA_Bot: %s fell out of world, respawn teleport\n",
                controlledEnt->client ? controlledEnt->client->pers.netname : "?");
            controlledEnt->setOrigin(best + Vector(0, 0, 32));
            controlledEnt->velocity = vec_zero;
            movement.ClearMove();
        }
    }

    m_botCmd.buttons |= BUTTON_RUN;

    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = controlledEnt->viewheight;
    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;

    CheckStates();

    movement.MoveThink(m_botCmd);
    rotation.TurnThink(m_botCmd, m_botEyes);
    CheckUse();

    CheckValidWeapon();
}

extern bool PA_BotMgInfo(int entnum, const Vector& from, Vector *origin,
                         float *dist, float *yaw, bool *mounted);
extern bool PA_BotSupportGoal(int entnum, Vector *goal, int *kind,
                              float *stopDist, int *targetEnt);

void BotController::CheckUse(void)
{
    /* PA map MGs: mount is proximity + BUTTON_USE edge in
       PA_TickMachineGun, which CheckUse used to clear for every
       non-door/ladder trace -- bots could never man an MG.
       Opportunistic: seek a nearby unoccupied MG when an enemy
       is in its arc, mount in range, stay while the fight is
       live, dismount after ~6s with no seen enemy. */
    if (PA_BotMap()) {
        Vector mgOrigin;
        float  mgDist = 1e9f, mgYaw = 0;
        bool   mounted = false;
        bool   haveMg  = PA_BotMgInfo(controlledEnt->entnum,
                                      controlledEnt->origin,
                                      &mgOrigin, &mgDist, &mgYaw, &mounted);
        if (mounted) {
            if (!m_iPAMgMountTime) {
                m_iPAMgMountTime = level.inttime;
                gi.Printf("PA_BotMG: %s mounted map MG\n",
                          controlledEnt->client
                              ? controlledEnt->client->pers.netname : "?");
            }
            movement.ClearMove();
            m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
            m_botCmd.buttons &= ~BUTTON_USE;
            if (level.inttime - m_iPAMgMountTime > 4000
                && level.inttime - m_iLastSeenTime > 6000
                && !m_iCuriousTime) {
                m_botCmd.buttons |= BUTTON_USE; // dismount edge
                m_iPAMgMountTime = 0;
                m_iPAMgCooldown  = level.inttime + 20000;
                gi.Printf("PA_BotMG: %s dismounting (fight over)\n",
                          controlledEnt->client
                              ? controlledEnt->client->pers.netname : "?");
            }
            return;
        }
        m_iPAMgMountTime = 0;
        {
            Vector supGoal;
            int supKind = 0, supTarget = -1;
            float supStop = 0;
            if (PA_BotSupportGoal(controlledEnt->entnum, &supGoal,
                                  &supKind, &supStop, &supTarget)) {
                /* corpsman/ammotech en route to a patient or a
                   manned MG: no MG mount, no door-use edge */
                m_botCmd.buttons &= ~BUTTON_USE;
                return;
            }
        }
        if (haveMg && m_pEnemy && level.inttime >= m_iPAMgCooldown) {
            Vector toEnemy = m_pEnemy->origin - mgOrigin;
            float  enemyYaw = atan2f(toEnemy.y, toEnemy.x) * 180.0f / (float)M_PI;
            float  rel = enemyYaw - mgYaw;
            while (rel > 180) rel -= 360;
            while (rel < -180) rel += 360;
            if (fabsf(rel) < 55.0f) {
                if (mgDist < 90.0f) {
                    m_botCmd.buttons |= BUTTON_USE; // mount edge
                    return;
                }
                if (mgDist < 650.0f && level.inttime >= m_iPAMgSeekTime
                    && (rand() % 3) == 0) {
                    float yr = mgYaw * (float)M_PI / 180.0f;
                    movement.MoveTo(mgOrigin
                                    - Vector(cosf(yr), sinf(yr), 0) * 30.0f);
                    m_iPAMgSeekTime = level.inttime + 1500;
                }
            }
        }
    }

    Vector  dir;
    Vector  start;
    Vector  end;
    trace_t trace;

    if (controlledEnt->GetLadder()) {
        return;
    }

    controlledEnt->angles.AngleVectorsLeft(&dir);

    start = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    end   = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight) + dir * 64;

    trace = G_Trace(
        start, vec_zero, vec_zero, end, controlledEnt, MASK_USABLE | MASK_LADDER, false, "BotController::CheckUse"
    );

    if (!trace.ent || trace.ent->entity == world) {
        m_botCmd.buttons &= ~BUTTON_USE;
        return;
    }

    if (trace.ent->entity->IsSubclassOfDoor()) {
        Door *door = static_cast<Door *>(trace.ent->entity);
        if (door->isOpen()) {
            // Don't use an open door
            m_botCmd.buttons &= ~BUTTON_USE;
            return;
        }
    } else if (!trace.ent->entity->isSubclassOf(FuncLadder)) {
        m_botCmd.buttons &= ~BUTTON_USE;
        return;
    }

    //
    // Toggle the use button
    //
    m_botCmd.buttons ^= BUTTON_USE;

#if 0
    Vector  forward;
    Vector  start, end;

    AngleVectors(controlledEnt->GetViewAngles(), forward, NULL, NULL);

    start = (controlledEnt->m_vViewPos - forward * 12.0f);
    end   = (controlledEnt->m_vViewPos + forward * 128.0f);

    trace = G_Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_LADDER, qfalse, "checkladder");
    if (trace.ent->entity && trace.ent->entity->isSubclassOf(FuncLadder)) {
        return;
    }

    m_botCmd.buttons ^= BUTTON_USE;
#endif
}

bool BotController::CheckWindows(void)
{
    trace_t trace;
    Vector  start, end;
    Vector  dir;

    controlledEnt->angles.AngleVectorsLeft(&dir);
    start = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    end   = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight) + dir * 64;

    trace = G_Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_PLAYERSOLID, false, "BotController::CheckUse");

    if (trace.fraction != 1 && trace.ent) {
        if (trace.ent->entity->isSubclassOf(WindowObject)) {
            return true;
        }
    }

    return false;
}

void BotController::CheckValidWeapon()
{
    Weapon *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (!weapon) {
        // If holstered, use the best weapon available
        UseWeaponWithAmmo();
    } else if (!weapon->HasAmmo(FIRE_PRIMARY) && !controlledEnt->GetNewActiveWeapon()) {
        // In case the current weapon has no ammo, use the best available weapon
        UseWeaponWithAmmo();
    }
}

void BotController::SendCommand(const char *text)
{
    char        *buffer;
    char        *data;
    size_t       len;
    ConsoleEvent ev;

    len = strlen(text) + 1;

    buffer = (char *)gi.Malloc(len);
    data   = buffer;
    Q_strncpyz(data, text, len);

    const char *com_token = COM_Parse(&data);

    if (!com_token) {
        return;
    }

    controlledEnt->m_lastcommand = com_token;

    if (!Event::GetEvent(com_token)) {
        return;
    }

    ev = ConsoleEvent(com_token);

    if (!(ev.GetEventFlags(ev.eventnum) & EV_CONSOLE)) {
        gi.Free(buffer);
        return;
    }

    ev.SetConsoleEdict(controlledEnt->edict);

    while (1) {
        com_token = COM_Parse(&data);

        if (!com_token || !*com_token) {
            break;
        }

        ev.AddString(com_token);
    }

    gi.Free(buffer);

    try {
        controlledEnt->ProcessEvent(ev);
    } catch (ScriptException& exc) {
        gi.DPrintf("*** Bot Command Exception *** %s\n", exc.string.c_str());
    }
}

/*
====================
AimAtAimNode

Make the bot face toward the current path
====================
*/
void BotController::AimAtAimNode(void)
{
    Vector goal;

    if (!movement.IsMoving()) {
        return;
    }

    //goal = movement.GetCurrentGoal();
    //if (goal != controlledEnt->origin) {
    //    rotation.AimAt(goal);
    //}

    if (controlledEnt->GetLadder()) {
        Vector vAngles = movement.GetCurrentPathDirection().toAngles();
        vAngles.x      = Q_clamp_float(vAngles.x, -80, 80);

        rotation.SetTargetAngles(vAngles);
        return;
    } else {
        Vector targetAngles;
        targetAngles   = movement.GetCurrentPathDirection().toAngles();
        targetAngles.x = 0;
        rotation.SetTargetAngles(targetAngles);
    }
}

/*
====================
CheckReload

Make the bot reload if necessary
====================
*/
void BotController::CheckReload(void)
{
    Weapon *weap;

    if (level.inttime < m_iLastFireTime + 2000) {
        // Don't reload while attacking
        return;
    }

    weap = controlledEnt->GetActiveWeapon(WEAPON_MAIN);

    if (weap && weap->CheckReload(FIRE_PRIMARY)) {
        SendCommand("reload");
    }
}

/*
====================
NoticeEvent

Warn the bot of an event
====================
*/
void BotController::NoticeEvent(Vector vPos, int iType, Entity *pEnt, float fDistanceSquared, float fRadiusSquared)
{
    Sentient *pSentOwner;
    float     fRangeFactor;
    Vector    delta1, delta2;

    if (m_iCuriousTime) {
        delta1 = vPos - controlledEnt->origin;
        delta2 = m_vNewCuriousPos - controlledEnt->origin;
        if (delta1.lengthSquared() < delta2.lengthSquared()) {
            return;
        }
    }

    fRangeFactor = 1.0 - (fDistanceSquared / fRadiusSquared);

    if (fRangeFactor < random()) {
        return;
    }

    if (pEnt->IsSubclassOfSentient()) {
        pSentOwner = static_cast<Sentient *>(pEnt);
    } else if (pEnt->IsSubclassOfVehicleTurretGun()) {
        VehicleTurretGun *pVTG = static_cast<VehicleTurretGun *>(pEnt);
        pSentOwner             = pVTG->GetSentientOwner();
    } else if (pEnt->IsSubclassOfItem()) {
        Item *pItem = static_cast<Item *>(pEnt);
        pSentOwner  = pItem->GetOwner();
    } else if (pEnt->IsSubclassOfProjectile()) {
        Projectile *pProj = static_cast<Projectile *>(pEnt);
        pSentOwner        = pProj->GetOwner();
    } else {
        pSentOwner = NULL;
    }

    if (pSentOwner) {
        if (pSentOwner == controlledEnt) {
            // Ignore self
            return;
        }

        if ((pSentOwner->flags & FL_NOTARGET) || pSentOwner->getSolidType() == SOLID_NOT) {
            return;
        }

        // Ignore teammates
        if (pSentOwner->IsSubclassOfPlayer()) {
            Player *p = static_cast<Player *>(pSentOwner);

            if (g_gametype->integer >= GT_TEAM && p->GetTeam() == controlledEnt->GetTeam()) {
                return;
            }
        }
    }

    switch (iType) {
    case AI_EVENT_MISC:
    case AI_EVENT_MISC_LOUD:
        break;
    case AI_EVENT_WEAPON_FIRE:
    case AI_EVENT_WEAPON_IMPACT:
    case AI_EVENT_EXPLOSION:
    case AI_EVENT_AMERICAN_VOICE:
    case AI_EVENT_GERMAN_VOICE:
    case AI_EVENT_AMERICAN_URGENT:
    case AI_EVENT_GERMAN_URGENT:
    case AI_EVENT_FOOTSTEP:
    case AI_EVENT_GRENADE:
    default:
        m_iCuriousTime   = level.inttime + 20000;
        m_vNewCuriousPos = vPos;
        break;
    }
}

/*
====================
ClearEnemy

Clear the bot's enemy
====================
*/
void BotController::ClearEnemy(void)
{
    m_iAttackTime   = 0;
    m_iPAAcquireTime = 0;
    m_pEnemy        = NULL;
    m_iEnemyEyesTag = -1;
    m_vOldEnemyPos  = vec_zero;
    m_vLastEnemyPos = vec_zero;
}

/*
====================
Bot states
--------------------
____________________
--------------------
____________________
--------------------
____________________
--------------------
____________________
====================
*/

void BotController::CheckStates(void)
{
    m_StateCount = 0;

    for (int i = 0; i < MAX_BOT_FUNCTIONS; i++) {
        botfunc_t *func = &botfuncs[i];

        if (func->CheckCondition) {
            if ((this->*func->CheckCondition)()) {
                if (!(m_StateFlags & (1 << i))) {
                    m_StateFlags |= 1 << i;

                    if (func->BeginState) {
                        (this->*func->BeginState)();
                    }
                }

                if (func->ThinkState) {
                    m_StateCount++;
                    (this->*func->ThinkState)();
                }
            } else {
                if ((m_StateFlags & (1 << i))) {
                    m_StateFlags &= ~(1 << i);

                    if (func->EndState) {
                        (this->*func->EndState)();
                    }
                }
            }
        } else {
            if (func->ThinkState) {
                m_StateCount++;
                (this->*func->ThinkState)();
            }
        }
    }

    assert(m_StateCount);
    if (!m_StateCount) {
        gi.DPrintf("*** WARNING *** %s was stuck with no states !!!", controlledEnt->client->pers.netname);
        State_Reset();
    }
}

/*
====================
Default state


====================
*/
void BotController::State_DefaultBegin(void)
{
    movement.ClearMove();
}

void BotController::State_DefaultEnd(void) {}

void BotController::State_Reset(void)
{
    m_iCuriousTime    = 0;
    m_iAttackTime     = 0;
    m_vLastCuriousPos = vec_zero;
    m_vOldEnemyPos    = vec_zero;
    m_vLastEnemyPos   = vec_zero;
    m_vLastDeathPos   = vec_zero;
    m_pEnemy          = NULL;
    m_iEnemyEyesTag   = -1;
}

/*
====================
Idle state

Make the bot move to random directions
====================
*/
void BotController::InitState_Idle(botfunc_t *func)
{
    func->CheckCondition = &BotController::CheckCondition_Idle;
    func->ThinkState     = &BotController::State_Idle;
}

bool BotController::CheckCondition_Idle(void)
{
    if (m_iCuriousTime) {
        return false;
    }

    if (m_iAttackTime) {
        return false;
    }

    return true;
}

void BotController::State_Idle(void)
{
    if (CheckWindows()) {
        m_botCmd.buttons ^= BUTTON_ATTACKLEFT;
        m_iLastFireTime = level.inttime;
    } else {
        m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
        CheckReload();
    }

    AimAtAimNode();

    // Organic class support (player.cpp PA_BotSupportGoal):
    // corpsman seeks incapacitated/wounded teammates, ammotech
    // seeks a manned friendly MG low on reserve.  The action
    // itself is PA_BotClassUse at the goal (heal/revive channel,
    // MG supply); here we only steer and hold position in range.
    if (PA_BotMap()) {
        Vector supGoal;
        int supKind = 0, supTarget = -1;
        float supStop = 64.0f;
        if (PA_BotSupportGoal(controlledEnt->entnum, &supGoal,
                              &supKind, &supStop, &supTarget)) {
            const float dist = (supGoal - controlledEnt->origin).lengthXY();
            m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT
                                  | BUTTON_USE);
            if (dist <= supStop) {
                movement.ClearMove();
                m_botCmd.forwardmove = m_botCmd.rightmove
                    = m_botCmd.upmove = 0;
                rotation.AimAt(supGoal + Vector(0, 0, 32));
            } else if (level.inttime >= m_iPAMgSeekTime
                       && (!movement.IsMoving()
                           || (movement.GetCurrentGoal() - supGoal)
                                      .lengthXYSquared()
                                  > Square(128))) {
                movement.MoveTo(supGoal);
                m_iPAMgSeekTime = level.inttime + 1500;
                gi.Printf(
                    "PA_BotSupport: %s seeking %s target=%i dist=%.0f\n",
                    controlledEnt->client
                        ? controlledEnt->client->pers.netname : "?",
                    supKind == 1 ? "revive"
                        : supKind == 2 ? "heal" : "MG supply",
                    supTarget, dist);
            }
            return;
        }
    }

    // Invasion objective goal (pa_invasion): work/defend the
    // first incomplete sub-objective; hold use in its zone when
    // the mechanic needs it (plant/defuse/retrieve/flip).
    {
        float gx, gy, gz;
        int   useMode = 0;
        if (PA_Invasion_BotGoal((int)controlledEnt->GetTeam(),
                                controlledEnt->entnum,
                                &gx, &gy, &gz, &useMode)) {
            // Goal already carries the per-bot distribution /
            // guard-ring offset (pa_invasion.cpp).
            Vector goal(gx, gy, gz);
            const float distSq = (goal - controlledEnt->origin).lengthXYSquared();
            if (distSq <= Square(256)
                && level.inttime >= m_iPAObjLog + 30000) {
                m_iPAObjLog = level.inttime;
                gi.Printf(
                    "PA_BotObj: %s team %i at objective goal (%.0f %.0f) dist %.0f useMode %i\n",
                    controlledEnt->client ? controlledEnt->client->pers.netname : "?",
                    (int)controlledEnt->GetTeam(), gx, gy,
                    sqrt(distSq), useMode
                );
            }
            const float stopDist = useMode == 0 ? 96 : 48;
            if (distSq > Square(stopDist)) {
                m_botCmd.buttons &= ~BUTTON_USE;
                if (!movement.IsMoving()
                    || (movement.GetCurrentGoal() - goal).lengthXYSquared() > Square(256)) {
                    movement.MoveTo(goal);
                }
            } else if (useMode == 1) {
                m_botCmd.buttons |= BUTTON_USE;
            } else if (useMode == 2) {
                m_botCmd.buttons ^= BUTTON_USE; // press edges
            } else {
                m_botCmd.buttons &= ~BUTTON_USE;
            }
            return;
        }
    }

    if (!movement.MoveToBestAttractivePoint() && !movement.IsMoving()) {
        if (m_vLastDeathPos != vec_zero) {
            movement.MoveTo(m_vLastDeathPos);

            if (movement.MoveDone()) {
                m_vLastDeathPos = vec_zero;
            }
        } else if (g_pa_bot_steer && g_pa_bot_steer->integer && PA_BotMap()) {
            // Pacific Assault: no usable navmesh over .ter terrain, so
            // wander between the map's deathmatch spawn points (59-391
            // per invasion map) using direct steering.  Enemy contact
            // still goes through the normal Attack state.
            // Spawn points are SimpleArchivedEntities, not g_entities,
            // so G_FindClass cannot see them.
            // Nearer-biased pick: uniform-over-the-map sent bots
            // on cross-map treks through hills they cannot path
            // around; a jittered nearest score keeps legs local
            // (512..~6000) while still varying the route.
            Vector best;
            bool   haveBest  = false;
            float  bestScore = 0;
            for (int i = 1; i <= level.m_SimpleArchivedEntities.NumObjects(); i++) {
                SimpleArchivedEntity *ent = level.m_SimpleArchivedEntities.ObjectAt(i);
                const char *classname     = ent->getClassID();
                if (Q_stricmp(classname, "info_player_deathmatch")
                    && Q_stricmp(classname, "info_player_allied")
                    && Q_stricmp(classname, "info_player_axis")) {
                    continue;
                }
                const float distSq = (ent->origin - controlledEnt->origin).lengthXYSquared();
                if (distSq < Square(512) || distSq > Square(7000)) {
                    continue;
                }
                const float score = sqrt(distSq) * (0.35f + G_Random(1.3f));
                if (!haveBest || score < bestScore) {
                    best      = ent->origin;
                    bestScore = score;
                    haveBest  = true;
                }
            }
            if (haveBest) {
                movement.MoveTo(best);
            }
        } else {
            Vector randomDir(G_CRandom(16), G_CRandom(16), G_CRandom(16));
            Vector preferredDir;
            float  radius = 512 + G_Random(2048);

            preferredDir += Vector(controlledEnt->orientation[0]) * (rand() % 5 ? 1024 : -1024);
            preferredDir += Vector(controlledEnt->orientation[2]) * (rand() % 5 ? 1024 : -1024);
            movement.AvoidPath(controlledEnt->origin + randomDir, radius, preferredDir);
        }
    }
}

/*
====================
Curious state

Forward to the last event position
====================
*/
void BotController::InitState_Curious(botfunc_t *func)
{
    func->CheckCondition = &BotController::CheckCondition_Curious;
    func->ThinkState     = &BotController::State_Curious;
}

bool BotController::CheckCondition_Curious(void)
{
    if (PA_BotMap()) {
        Vector supGoal;
        int supKind = 0, supTarget = -1;
        float supStop = 0;
        if (PA_BotSupportGoal(controlledEnt->entnum, &supGoal,
                              &supKind, &supStop, &supTarget)) {
            /* a downed/wounded teammate or a manned MG beats
               investigating a noise; State_Idle steers there.
               Attack still preempts: combat first. */
            m_iCuriousTime = 0;
            return false;
        }
    }
    if (m_iAttackTime) {
        m_iCuriousTime = 0;
        return false;
    }

    if (level.inttime > m_iCuriousTime) {
        if (m_iCuriousTime) {
            movement.ClearMove();
            m_iCuriousTime = 0;
        }

        return false;
    }

    return true;
}

void BotController::State_Curious(void)
{
    if (CheckWindows()) {
        m_botCmd.buttons ^= BUTTON_ATTACKLEFT;
        m_iLastFireTime = level.inttime;
    } else {
        m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
    }

    AimAtAimNode();

    if (!movement.MoveToBestAttractivePoint(3) && (!movement.IsMoving() || m_vLastCuriousPos != m_vNewCuriousPos)) {
        movement.MoveTo(m_vNewCuriousPos);
        m_vLastCuriousPos = m_vNewCuriousPos;
    }

    if (movement.MoveDone()) {
        m_iCuriousTime = 0;
    }
}

/*
====================
Attack state

Attack the enemy
====================
*/
void BotController::InitState_Attack(botfunc_t *func)
{
    func->CheckCondition = &BotController::CheckCondition_Attack;
    func->EndState       = &BotController::State_EndAttack;
    func->ThinkState     = &BotController::State_Attack;
}

static Vector bot_origin;

static int sentients_compare(const void *elem1, const void *elem2)
{
    Entity *e1, *e2;
    float   delta[3];
    float   d1, d2;

    e1 = *(Entity **)elem1;
    e2 = *(Entity **)elem2;

    VectorSubtract(bot_origin, e1->origin, delta);
    d1 = VectorLengthSquared(delta);

    VectorSubtract(bot_origin, e2->origin, delta);
    d2 = VectorLengthSquared(delta);

    if (d2 <= d1) {
        return d1 > d2;
    } else {
        return -1;
    }
}

bool BotController::IsValidEnemy(Sentient *sent) const
{
    if (sent == controlledEnt) {
        return false;
    }

    if (sent->hidden() || (sent->flags & FL_NOTARGET)) {
        // Ignore hidden / non-target enemies
        return false;
    }

    if (sent->IsDead()) {
        // Ignore dead enemies
        return false;
    }

    if (sent->getSolidType() == SOLID_NOT) {
        // Ignore non-solid, like spectators
        return false;
    }

    if (sent->IsSubclassOfPlayer()) {
        Player *player = static_cast<Player *>(sent);

        if (g_gametype->integer >= GT_TEAM && player->GetTeam() == controlledEnt->GetTeam()) {
            return false;
        }
    } else {
        if (sent->m_Team == controlledEnt->m_Team) {
            return false;
        }
    }

    return true;
}

bool BotController::CheckCondition_Attack(void)
{
    Container<Sentient *> sents       = SentientList;
    float                 maxDistance = 0;

    bot_origin = controlledEnt->origin;
    sents.Sort(sentients_compare);

    for (int i = 1; i <= sents.NumObjects(); i++) {
        Sentient *sent = sents.ObjectAt(i);

        if (!IsValidEnemy(sent)) {
            continue;
        }

        maxDistance = Q_min(world->m_fAIVisionDistance, world->farplane_distance * 0.828);

        if (controlledEnt->CanSee(sent, 80, maxDistance, false)) {
            if (m_pEnemy != sent) {
                m_iEnemyEyesTag = -1;
            }

            if (!m_pEnemy) {
                m_iLastUnseenTime = level.inttime;
            }

            m_pEnemy        = sent;
            m_vLastEnemyPos = m_pEnemy->origin;
        }

        if (m_pEnemy) {
            m_iAttackTime = level.inttime + 1000;
            return true;
        }
    }

    if (level.inttime > m_iAttackTime) {
        if (m_iAttackTime) {
            movement.ClearMove();
            m_iAttackTime = 0;
        }

        return false;
    }

    return true;
}

void BotController::State_EndAttack(void)
{
    m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
    controlledEnt->ZoomOff();
}

void BotController::State_Attack(void)
{
    bool    bMelee              = false;
    bool    bCanSee             = false;
    bool    bCanAttack          = false;
    float   fMinDistance        = 128;
    float   fMinDistanceSquared = fMinDistance * fMinDistance;
    float   fEnemyDistanceSquared;
    Weapon *pWeap   = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    bool    bNoMove = false;
    bool    bFiring = false;

    if (!m_pEnemy || !IsValidEnemy(m_pEnemy)) {
        // Ignore dead enemies
        m_iAttackTime = 0;
        return;
    }
    float fDistanceSquared = (m_pEnemy->origin - controlledEnt->origin).lengthSquared();

    m_vOldEnemyPos = m_vLastEnemyPos;

    bCanSee =
        controlledEnt->CanSee(m_pEnemy, 20, Q_min(world->m_fAIVisionDistance, world->farplane_distance * 0.828), false);

    if (bCanSee) {
        if (!pWeap) {
            /* Pacific Assault: no Weapon entity exists (.hag guns
               fire from Player think on BUTTON_ATTACKLEFT with
               authored DM stats), so drive the trigger here.
               Feel pass: per-engagement reaction roll, aim error
               that drifts instead of teleporting every 100ms and
               is worst on the snap shot, weapon-range bands with
               strafing instead of a stationary turret, and burst /
               trigger cadence per weapon class.  Authored delay/
               clip/reload/damage/spread are still enforced by the
               PA fire path itself. */
            if (!PA_BotMap()) {
                return;
            }
            const PABotWeapon *bw    = PA_BotWeaponFor(m_iPAWeaponIdx);
            const float        skill = m_fPASkill > 0 ? m_fPASkill : 1.0f;
            float              fDist = sqrt(fDistanceSquared);
            if (!m_iPAAcquireTime || level.inttime > m_iLastSeenTime + 2000) {
                // New engagement: roll reaction once (the old code
                // derived it from entnum, so every bot reacted in
                // exactly the same time, every fight).
                m_iPAAcquireTime = level.inttime;
                m_iPAReactMs     = (int)((320 + G_Random(320)
                                          + Q_min(fDist * 0.12f, 420.0f))
                                         * skill);
                m_vAimOffset     = Vector(G_CRandom(48), G_CRandom(48),
                                          G_CRandom(24));
                m_vPAAimTarget   = m_vAimOffset;
                m_iLastAimTime   = 0;
                m_iLastBurstTime = 0;
                m_iContinuousFireTime = 0;
            }
            /* Aim error: floor so point-blank is not a laser (old:
               dist*0.02 capped 24, ~4 units at 200u = guaranteed
               chest hit, 16/16 shots in the shootback log), growing
               with distance, weapon and bot skill; snap shots in
               the first ~0.7s are much worse, then it settles.
               The offset drifts toward a re-rolled target instead
               of jumping, so tracking a strafing target lags. */
            if (level.inttime >= m_iLastAimTime + 300) {
                const int   age    = level.inttime - m_iPAAcquireTime;
                const float settle = age >= 700 ? 1.0f
                                                : 1.7f - age / 1000.0f;
                float err = Q_min(12.0f + fDist * 0.045f, 68.0f)
                            * skill * bw->errMul * settle
                            * (g_bot_attack_spreadmult
                                   ? g_bot_attack_spreadmult->value : 1.0f);
                if (controlledEnt->velocity.lengthSquared() > Square(150)) {
                    err *= 1.35f; // firing on the move
                }
                m_vPAAimTarget = Vector(G_CRandom(err), G_CRandom(err),
                                        G_CRandom(err * 0.55f));
                m_iLastAimTime = level.inttime;
            }
            {
                const float k = Q_min(1.0f, level.frametime * 7.0f);
                m_vAimOffset += (m_vPAAimTarget - m_vAimOffset) * k;
            }
            rotation.AimAt(m_pEnemy->origin + Vector(0, 0, 48) + m_vAimOffset);
            m_iAttackTime        = level.inttime + 1000;
            m_iAttackStopAimTime = level.inttime + 3000;
            m_vLastEnemyPos      = m_pEnemy->origin;
            /* Fight in the weapon's band: chase when beyond it,
               back off when a rifle/MG is crowded, otherwise
               strafe between re-rolled side points.  Move orders
               are throttled; re-issuing MoveTo every frame reset
               the blocked checks and made steering jitter. */
            if (level.inttime >= m_iPAStrafeTime) {
                Vector toEnemy = m_pEnemy->origin - controlledEnt->origin;
                toEnemy.z      = 0;
                toEnemy.normalize();
                if (fDist > bw->rangeHi) {
                    movement.MoveTo(m_vLastEnemyPos);
                    m_iPAStrafeTime = level.inttime + 700;
                } else if (fDist < bw->rangeLo && bw->rangeLo >= 350) {
                    const Vector side(-toEnemy.y, toEnemy.x, 0);
                    movement.MoveTo(controlledEnt->origin - toEnemy * 300
                                    + side * G_CRandom(180));
                    m_iPAStrafeTime = level.inttime + 900;
                } else {
                    const Vector side(-toEnemy.y, toEnemy.x, 0);
                    const float  mid = (bw->rangeLo + bw->rangeHi) * 0.5f;
                    movement.MoveTo(controlledEnt->origin
                                    + side * (rand() % 2 ? 220 : -220)
                                    + toEnemy * (fDist > mid ? 120 : -60));
                    m_iPAStrafeTime = level.inttime + 1000 + (rand() % 700);
                }
            }
            /* reaction gate */
            if (level.inttime <= m_iPAAcquireTime + m_iPAReactMs) {
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                m_iLastSeenTime = level.inttime;
                return;
            }
            m_iLastSeenTime = level.inttime;
            /* CanSee traces BSP only; PA terrain is heightfield, so
               verify line of sight or bots shoot hills forever */
            {
                trace_t los = G_Trace(
                    controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight),
                    vec_zero, vec_zero, m_pEnemy->origin + Vector(0, 0, 48),
                    controlledEnt, MASK_PLAYERSOLID, false, "PA bot LOS"
                );
                if (los.fraction < 0.95f
                    && (!los.ent || los.ent->entity != m_pEnemy)) {
                    m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                    if (!movement.IsMoving()) {
                        movement.MoveTo(m_vLastEnemyPos);
                    }
                    return;
                }
            }
            /* Don't plink across the map with a shotgun/SMG. */
            if (fDist > Q_max(bw->rangeHi * 1.8f, 900.0f) || fDist > 4000) {
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                return;
            }
            /* Burst discipline per weapon class; m_iLastBurstTime
               is the pause end time on this path. */
            if (m_iLastBurstTime && level.inttime < m_iLastBurstTime) {
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                return;
            }
            m_iContinuousFireTime += level.intframetime;
            if (m_iContinuousFireTime > bw->burstMs) {
                m_iContinuousFireTime = 0;
                m_iLastBurstTime      = level.inttime
                                        + (int)(bw->pauseMs * (0.75f + G_Random(0.5f)));
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                return;
            }
            if (bw->automatic) {
                m_botCmd.buttons |= BUTTON_ATTACKLEFT;
            } else if (level.inttime >= m_iPANextTrigger) {
                /* Semi/bolt: one press, then a human cadence slower
                   than the authored max rate of fire. */
                m_botCmd.buttons |= BUTTON_ATTACKLEFT;
                m_iPANextTrigger  = level.inttime + (bw->delayMs >= 800
                    ? bw->delayMs + 250 + (int)G_Random(500)
                    : (int)(bw->delayMs * (1.25f + G_Random(0.55f))));
            } else {
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
            }
            m_iLastFireTime = level.inttime;
            return;
        }

        bCanAttack = true;
        if (m_iLastUnseenTime) {
            const float reactionTime = Q_min(1000 * Q_min(1, fDistanceSquared / Square(2048)), 1000);
            const unsigned int minDelay = g_bot_attack_react_min_delay->value * 1000;
            const unsigned int randomDelay = g_bot_attack_react_random_delay->value * 1000;
            if (level.inttime <= m_iLastUnseenTime + minDelay + G_Random(randomDelay)) {
                bCanAttack = false;
            } else {
                m_iLastUnseenTime = 0;
            }
        }

        if (bCanAttack) {
            const int fireDelay                    = pWeap->FireDelay(FIRE_PRIMARY) * 1000;
            float     fPrimaryBulletRange          = pWeap->GetBulletRange(FIRE_PRIMARY) / 1.25f;
            float     fPrimaryBulletRangeSquared   = fPrimaryBulletRange * fPrimaryBulletRange;
            float     fSecondaryBulletRange        = pWeap->GetBulletRange(FIRE_SECONDARY);
            float     fSecondaryBulletRangeSquared = fSecondaryBulletRange * fSecondaryBulletRange;
            float     fSpreadFactor                = pWeap->GetSpreadFactor(FIRE_PRIMARY);

            const int maxcontinuousFireTime = fireDelay + g_bot_attack_continuousfire_min_firetime->value * 1000
                                           + G_Random(g_bot_attack_continuousfire_random_firetime->value * 1000);
            const int maxBurstTime = fireDelay + g_bot_attack_burst_min_time->value * 1000
                                   + G_Random(g_bot_attack_burst_random_delay->value * 1000);

            //
            // check the fire movement speed if the weapon has a max fire movement
            //
            if (pWeap->GetMaxFireMovement() < 1 && pWeap->HasAmmoInClip(FIRE_PRIMARY)) {
                float length;

                length = controlledEnt->velocity.length();
                if ((length / sv_runspeed->value) > (pWeap->GetMaxFireMovementMult())) {
                    bNoMove = true;
                    movement.ClearMove();
                }
            }

            fMinDistance = fPrimaryBulletRange;

            if (fMinDistance > 256) {
                fMinDistance = 256;
            }

            fMinDistanceSquared = fMinDistance * fMinDistance;

            if (controlledEnt->client->ps.stats[STAT_AMMO] <= 0
                && controlledEnt->client->ps.stats[STAT_CLIPAMMO] <= 0) {
                m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
                controlledEnt->ZoomOff();
            } else if (fDistanceSquared > fPrimaryBulletRangeSquared) {
                m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
                controlledEnt->ZoomOff();
            } else {
                //
                // Attacking
                //

                if (pWeap->IsSemiAuto()) {
                    if (controlledEnt->client->ps.iViewModelAnim != VM_ANIM_IDLE
                        && (controlledEnt->client->ps.iViewModelAnim < VM_ANIM_IDLE_0
                            || controlledEnt->client->ps.iViewModelAnim > VM_ANIM_IDLE_2)) {
                        m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
                        controlledEnt->ZoomOff();
                    } else if (fSpreadFactor < 0.25) {
                        bFiring = true;
                        m_botCmd.buttons ^= BUTTON_ATTACKLEFT;
                        if (pWeap->GetZoom()) {
                            if (!controlledEnt->IsZoomed()) {
                                m_botCmd.buttons |= BUTTON_ATTACKRIGHT;
                            } else {
                                m_botCmd.buttons &= ~BUTTON_ATTACKRIGHT;
                            }
                        }
                    } else {
                        bNoMove = true;
                        movement.ClearMove();
                    }
                } else {
                    bFiring = true;
                    m_botCmd.buttons |= BUTTON_ATTACKLEFT;
                }
            }

            //
            // Burst
            //

            if (m_iLastBurstTime) {
                if (level.inttime > m_iLastBurstTime + maxBurstTime) {
                    m_iLastBurstTime      = 0;
                    m_iContinuousFireTime = 0;
                } else {
                    m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
                }
            } else {
                if (bFiring) {
                    m_iContinuousFireTime += level.intframetime;
                } else {
                    m_iContinuousFireTime = 0;
                }

                if (!m_iLastBurstTime && m_iContinuousFireTime > maxcontinuousFireTime) {
                    m_iLastBurstTime      = level.inttime;
                    m_iContinuousFireTime = 0;
                }
            }

            m_iLastFireTime = level.inttime;

            if (pWeap->GetFireType(FIRE_SECONDARY) == FT_MELEE) {
                if (controlledEnt->client->ps.stats[STAT_AMMO] <= 0
                    && controlledEnt->client->ps.stats[STAT_CLIPAMMO] <= 0) {
                    bMelee = true;
                } else if (fDistanceSquared <= fSecondaryBulletRangeSquared) {
                    bMelee = true;
                }
            }

            if (bMelee) {
                m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;

                if (fDistanceSquared <= fSecondaryBulletRangeSquared) {
                    m_botCmd.buttons ^= BUTTON_ATTACKRIGHT;
                } else {
                    m_botCmd.buttons &= ~BUTTON_ATTACKRIGHT;
                }
            }

            m_iAttackTime        = level.inttime + 1000;
            m_iAttackStopAimTime = level.inttime + 3000;
            m_iLastSeenTime      = level.inttime;
            m_vLastEnemyPos      = m_pEnemy->origin;
        }
    } else {
        m_botCmd.buttons &= ~(BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
        fMinDistanceSquared = 0;

        if (level.inttime > m_iLastSeenTime + 2000) {
            m_iLastUnseenTime = level.inttime;
        }
    }

    if (bCanSee || level.inttime < m_iAttackStopAimTime) {
        Vector        vRandomOffset;
        Vector        vTarget;
        orientation_t eyes_or;

        if (m_iEnemyEyesTag == -1) {
            // Cache the tag
            m_iEnemyEyesTag = gi.Tag_NumForName(m_pEnemy->edict->tiki, "eyes bone");
        }

        if (m_iEnemyEyesTag != -1) {
            // Use the enemy's eyes bone
            m_pEnemy->GetTag(m_iEnemyEyesTag, &eyes_or);

            //vRandomOffset = Vector(G_CRandom(8), G_CRandom(8), -G_Random(32));
            vTarget = eyes_or.origin;
        } else {
            //vRandomOffset = Vector(G_CRandom(8), G_CRandom(8), 16 + G_Random(m_pEnemy->viewheight - 16));
            vTarget = m_pEnemy->origin;
        }

        if (level.inttime >= m_iLastAimTime + 100) {
            if (m_iEnemyEyesTag != -1) {
                m_vAimOffset[0] = G_CRandom((m_pEnemy->maxs.x - m_pEnemy->mins.x) * 0.5);
                m_vAimOffset[1] = G_CRandom((m_pEnemy->maxs.y - m_pEnemy->mins.y) * 0.5);
                m_vAimOffset[2] = -G_Random(m_pEnemy->maxs.z * 0.5);
            } else {
                m_vAimOffset[0] = G_CRandom((m_pEnemy->maxs.x - m_pEnemy->mins.x) * 0.5);
                m_vAimOffset[1] = G_CRandom((m_pEnemy->maxs.y - m_pEnemy->mins.y) * 0.5);
                m_vAimOffset[2] = 16 + G_Random(m_pEnemy->viewheight - 16);
            }
            m_iLastAimTime = level.inttime;
        }

        rotation.AimAt(vTarget + m_vAimOffset * g_bot_attack_spreadmult->value);
    } else {
        AimAtAimNode();
    }

    if (bNoMove) {
        return;
    }

    fEnemyDistanceSquared = (controlledEnt->origin - m_vLastEnemyPos).lengthSquared();

    if ((!movement.MoveToBestAttractivePoint(5) && !movement.IsMoving())
        || (m_vOldEnemyPos != m_vLastEnemyPos && !movement.MoveDone()) || fEnemyDistanceSquared < fMinDistanceSquared) {
        if (!bMelee || !bCanSee) {
            if (fEnemyDistanceSquared < fMinDistanceSquared) {
                Vector vDir = controlledEnt->origin - m_vLastEnemyPos;
                VectorNormalizeFast(vDir);

                movement.AvoidPath(m_vLastEnemyPos, fMinDistance, Vector(controlledEnt->orientation[1]) * 512);
            } else {
                movement.MoveTo(m_vLastEnemyPos);
            }

            if (!bCanSee && movement.MoveDone()) {
                // Lost track of the enemy
                ClearEnemy();
                return;
            }
        } else {
            movement.MoveTo(m_vLastEnemyPos);
        }
    }

    if (movement.IsMoving()) {
        m_iAttackTime = level.inttime + 1000;
    }
}

/*
====================
Grenade state

Avoid any grenades
====================
*/
void BotController::InitState_Grenade(botfunc_t *func)
{
    func->CheckCondition = &BotController::CheckCondition_Grenade;
    func->ThinkState     = &BotController::State_Grenade;
}

bool BotController::CheckCondition_Grenade(void)
{
    // FIXME: TODO
    return false;
}

void BotController::State_Grenade(void)
{
    // FIXME: TODO
}

/*
====================
Weapon state

Change weapon when necessary
====================
*/
void BotController::InitState_Weapon(botfunc_t *func)
{
    func->CheckCondition = &BotController::CheckCondition_Weapon;
    func->BeginState     = &BotController::State_BeginWeapon;
}

bool BotController::CheckCondition_Weapon(void)
{
    return controlledEnt->GetActiveWeapon(WEAPON_MAIN)
        != controlledEnt->BestWeapon(NULL, false, WEAPON_CLASS_THROWABLE);
}

void BotController::State_BeginWeapon(void)
{
    Weapon *weap = controlledEnt->BestWeapon(NULL, false, WEAPON_CLASS_THROWABLE);

    if (weap == NULL) {
        SendCommand("safeholster 1");
        return;
    }

    SendCommand(va("use \"%s\"", weap->model.c_str()));
}

Weapon *BotController::FindWeaponWithAmmo()
{
    Weapon               *next;
    int                   n;
    int                   j;
    int                   bestrank;
    Weapon               *bestweapon;
    const Container<int>& inventory = controlledEnt->getInventory();

    n = inventory.NumObjects();

    // Search until we find the best weapon with ammo
    bestweapon = NULL;
    bestrank   = -999999;

    for (j = 1; j <= n; j++) {
        next = (Weapon *)G_GetEntity(inventory.ObjectAt(j));

        assert(next);
        if (!next->IsSubclassOfWeapon() || next->IsSubclassOfInventoryItem()) {
            continue;
        }

        if (next->GetWeaponClass() & WEAPON_CLASS_THROWABLE) {
            continue;
        }

        if (next->GetRank() < bestrank) {
            continue;
        }

        if (!next->HasAmmo(FIRE_PRIMARY)) {
            continue;
        }

        bestweapon = (Weapon *)next;
        bestrank   = bestweapon->GetRank();
    }

    return bestweapon;
}

Weapon *BotController::FindMeleeWeapon()
{
    Weapon               *next;
    int                   n;
    int                   j;
    int                   bestrank;
    Weapon               *bestweapon;
    const Container<int>& inventory = controlledEnt->getInventory();

    n = inventory.NumObjects();

    // Search until we find the best weapon with ammo
    bestweapon = NULL;
    bestrank   = -999999;

    for (j = 1; j <= n; j++) {
        next = (Weapon *)G_GetEntity(inventory.ObjectAt(j));

        assert(next);
        if (!next->IsSubclassOfWeapon() || next->IsSubclassOfInventoryItem()) {
            continue;
        }

        if (next->GetRank() < bestrank) {
            continue;
        }

        if (next->GetFireType(FIRE_SECONDARY) != FT_MELEE) {
            continue;
        }

        bestweapon = (Weapon *)next;
        bestrank   = bestweapon->GetRank();
    }

    return bestweapon;
}

void BotController::UseWeaponWithAmmo()
{
    Weapon *bestWeapon = FindWeaponWithAmmo();
    if (!bestWeapon) {
        //
        // If there is no weapon with ammo, fallback to a weapon that can melee
        //
        bestWeapon = FindMeleeWeapon();
    }

    if (!bestWeapon || bestWeapon == controlledEnt->GetActiveWeapon(WEAPON_MAIN)) {
        return;
    }

    controlledEnt->useWeapon(bestWeapon, WEAPON_MAIN);
}

void BotController::Spawned(void)
{
    ClearEnemy();
    m_iCuriousTime   = 0;
    m_botCmd.buttons = 0;
    m_iPAReactMs     = 0;
    m_iPAAcquireTime = 0;
    // First spawn (or a team switch): replace the auto-join
    // default gun with this bot's rolled loadout.  Later lives
    // keep it; Killed() re-rolls for the next spawn.
    PA_RollLoadout(false);
}

void BotController::Think()
{
    usercmd_t  ucmd;
    usereyes_t eyeinfo;

    UpdateBotStates();
    GetUsercmd(&ucmd);
    GetEyeInfo(&eyeinfo);

    G_ClientThink(controlledEnt->edict, &ucmd, &eyeinfo);
}

void BotController::Killed(const Event& ev)
{
    Entity *attacker;

    // send the respawn buttons
    if (!(m_botCmd.buttons & BUTTON_ATTACKLEFT)) {
        m_botCmd.buttons |= BUTTON_ATTACKLEFT;
    } else {
        m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
    }

    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = 0;
    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;

    attacker = ev.GetEntity(1);

    if (attacker && rand() % 5 == 0) {
        // 1/5 chance to go back to the attacker position
        m_vLastDeathPos = attacker->origin;
    } else {
        m_vLastDeathPos = vec_zero;
    }

    m_iPADeaths++;
    if (PA_BotMap()) {
        // Next life, new class/weapon roll (applies on respawn
        // via EquipWeapons; dm_primary marker set by the
        // select flow, so no PrimaryDMWeapon "auto" here).
        PA_RollLoadout(true);
    } else {
        // Choose a new random primary weapon
        Event event(EV_Player_PrimaryDMWeapon);
        event.AddString("auto");

        controlledEnt->ProcessEvent(event);
    }

    //
    // This is useful to change nationality in Spearhead and Breakthrough
    // this allows the AI to use more weapons
    //
    Info_SetValueForKey(controlledEnt->client->pers.userinfo, "dm_playermodel", G_GetRandomAlliedPlayerModel());
    Info_SetValueForKey(controlledEnt->client->pers.userinfo, "dm_playergermanmodel", G_GetRandomGermanPlayerModel());

    G_ClientUserinfoChanged(controlledEnt->edict, controlledEnt->client->pers.userinfo);
}

void BotController::GotKill(const Event& ev)
{
    m_iPAKills++;
    ClearEnemy();
    m_iCuriousTime = 0;

    if (g_bot_instamsg_chance->integer && level.inttime >= m_iNextTauntTime && (rand() % g_bot_instamsg_chance->integer) == 0) {
        //
        // Randomly play a taunt
        //
        Event event("dmmessage");

        event.AddInteger(0);

        if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
            event.AddString("*5" + str(1 + (rand() % 8)));
        } else {
            event.AddString("*4" + str(1 + (rand() % 9)));
        }

        controlledEnt->ProcessEvent(event);

        m_iNextTauntTime = level.inttime + g_bot_instamsg_delay->integer;
    }
}

void BotController::EventStuffText(const str& text)
{
    SendCommand(text);
}

void BotController::setControlledEntity(Player *player)
{
    controlledEnt = player;
    movement.SetControlledEntity(player);
    rotation.SetControlledEntity(player);

    delegateHandle_gotKill =
        player->delegate_gotKill.Add(std::bind(&BotController::GotKill, this, std::placeholders::_1));
    delegateHandle_killed = player->delegate_killed.Add(std::bind(&BotController::Killed, this, std::placeholders::_1));
    delegateHandle_stufftext =
        player->delegate_stufftext.Add(std::bind(&BotController::EventStuffText, this, std::placeholders::_1));
    delegateHandle_spawned = player->delegate_spawned.Add(std::bind(&BotController::Spawned, this));
}

Player *BotController::getControlledEntity() const
{
    return controlledEnt;
}

BotController *BotControllerManager::createController(Player *player)
{
    BotController *controller = new BotController();
    controller->setControlledEntity(player);

    controllers.AddObject(controller);

    return controller;
}

void BotControllerManager::removeController(BotController *controller)
{
    controllers.RemoveObject(controller);
    delete controller;
}

BotController *BotControllerManager::findController(Entity *ent)
{
    int i;

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        if (controller->getControlledEntity() == ent) {
            return controller;
        }
    }

    return nullptr;
}

const Container<BotController *>& BotControllerManager::getControllers() const
{
    return controllers;
}

BotControllerManager::~BotControllerManager()
{
    Cleanup();
}

void BotControllerManager::Init()
{
    BotController::Init();
}

void BotControllerManager::Cleanup()
{
    int i;

    BotController::Init();

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        delete controller;
    }

    controllers.FreeObjectList();
}

void BotControllerManager::ThinkControllers()
{
    int i;

    // Delete controllers that don't have associated player entity
    // This cannot happen unless some mods remove them
    for (i = controllers.NumObjects(); i > 0; i--) {
        BotController *controller = controllers.ObjectAt(i);
        if (!controller->getControlledEntity()) {
            gi.DPrintf(
                "Bot %d has no associated player entity. This shouldn't happen unless the entity has been removed by a "
                "script. The controller will be removed, please fix.\n",
                i
            );

            // Remove the controller, it will be recreated later to match `sv_numbots`
            delete controller;
            controllers.RemoveObjectAt(i);
        }
    }

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        controller->Think();
    }
}
