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
// player.h: Class definition of the player.

#include "g_local.h"
#include "bg_local.h"
#include "g_spawn.h"
#include "g_phys.h"
#include "entity.h"
#include "consoleevent.h"
#include "player.h"
#include "worldspawn.h"
#include "weapon.h"
#include "trigger.h"
#include "scriptmaster.h"
#include "scriptexception.h"
#include "navigate.h"
#include "misc.h"
#include "earthquake.h"
#include "gravpath.h"
#include "g_bot.h"
#include "armor.h"
#include "inventoryitem.h"
#include "gibs.h"
#include "actor.h"
#include "object.h"
#include "characterstate.h"
#include "weaputils.h"
#include "dm_manager.h"
#include "parm.h"
#include "body.h"
#include "playerstart.h"
#include "camera.h"
#include "weapturret.h"
#include "vehicleturret.h"
#include "portableturret.h"
#include "fixedturret.h"
#include "clientvote.h"


/* Pacific Assault selectable guns (2026-12-14): retail .hag
   weapon definitions are TIKI-syntax but their skelmodel/
   animations are .gr2 (Granny), which the TIKI loader rejects --
   so no Weapon entity exists on PA maps.  Until .hag skinning
   lands (characters last), parse the authored DM stats from
   models/weapons/*.hag at runtime (inventory + arms idle paths
   in qcommon/pa_weapons.h; data/weapon_mapping.xml is parsed
   for the record census) and fire them directly.  Renderer
   draws the bind-pose .gr2 viewmodel per gun (tr_pa_world.c);
   pa_vm_kick_seq is the recoil bridge, STAT_EQUIPPED_WEAPON
   (index+1) tells cgame/renderer which gun.  Gate: PA map
   (.wld companion) + MP + no active Weapon.  Selection: the
   retail class keys cycle within pistol/rifle/smg/mg/heavy,
   grenade key cycles grenade/explosive (frag/JPN/training/
   satchel/landmines, indices 20+), next/prev cycle all, and
   the pa_weapon cvar selects by name substring (listen/test).
   Projectile/landmine firetypes parse the referenced
   models/projectiles/*.hag and its explosion .tik too, and
   throw/place a real Projectile entity (bounce + gravity from
   the .hag, charge/cook from the weapon .hag). */
#include "../qcommon/pa_weapons.h"
/* One thrown/placed explosive, all values from retail data:
   speed/minspeed/addvelocity/life/dmlife/minlife/gravity/
   hitdamage/bouncesounds/explosionmodel from the projectile
   .hag, explDamage/explRadius from the explosion .tik init
   (dm wins).  Training grenade's explosion is Animate-class
   with no radiusdamage, so it pops harmlessly, as authored. */
struct PAProjDef {
    char  path[96];
    char  explosionModel[96];
    char  bounce[64], bounceMetal[64], bounceHard[64], bounceWater[64];
    char  meansOfDeath[24];
    float speed, minspeed, addVelZ, life, dmlife, minlife, gravity;
    float hitdamage, explDamage, explRadius, explKnockback, size;
    bool  ok;
};
struct PAWeaponDef {
    char  name[64];
    char  type[16];
    char  firetype[16];
    char  sound[64];
    char  reloadSound[64], pingSound[64], lastSound[64], decaySound[64];
    char  noAmmoSound[64]; /* authored noammosound (dry click) */
    /* aimedfov (iron sights) / zoom (sniper scope) + authored
       entry viewkick scatter pattern (see .hag comment):
       pitch/yaw min/max, recentering fraction/s, pattern T/V,
       absolute pitch/yaw caps, scatter pitch threshold */
    float aimedFov, zoomFov, zoomSpreadMult;
    float vkPitchMin, vkPitchMax, vkYawMin, vkYawMax;
    float vkRecenter, vkPitchAbs, vkYawAbs, vkScatter;
    char  vkPattern;
    float damage, delay, range, spread, knockback;
    /* secondary melee (right-click bash): every retail gun
       .hag authors secondary firetype melee + dm secondary
       bulletdamage/bulletrange + bulletknockback; the parser
       used to drop the whole block, so bash was dead. */
    float bashDamage, bashRange, bashKnockback, bashDelay;
    bool  hasBash;
    /* retail accuracy model: bulletspread min/max (world-unit
       offset at bulletrange, max at top movement speed),
       crouch/prone variants, firespreadmult add/falloff/cap/
       maxtime.  spread above mirrors spreadMin for logging. */
    float spreadMin, spreadMax, crouchMin, crouchMax, proneMin, proneMax;
    float fireAdd, fireFalloff, fireCap, fireTimeCap;
    int   clipsize, startammo, semiauto, bulletcount;
    int   cantpartial, tracerfreq;
    /* authored dm movementspeed (pistol 1.35-1.45, carbine
       1.3, BAR 0.94, Model96 0.925), zoommovement (sniper
       scoped), bulletlarge (rifles/MG only; pistols/SMGs
       small impacts), meansofdeath, crosshair flag.
       All were parsed by nobody: every gun moved at 1.0,
       every impact was large, axe/sword/mortar showed a
       crosshair retail does not author. */
    float moveSpeed, zoomMoveSpeed;
    int   bulletLarge, crosshair;
    char  meansOfDeath[24];
    int   addGrenade, addSmoke; /* dm additionalstartammo */
    int   ammoClips;    /* turret ammoclips (mortar shells) */
    /* projectile/landmine firetypes (grenade/satchel/mine) */
    float minCharge, maxCharge, cookTime, maxRange;
    PAProjDef proj;  /* primary (arcing throw / placed mine) */
    PAProjDef proj2; /* secondary (straight throw), if authored */
    bool  ok;
};
static PAWeaponDef pa_defs[PA_NUM_WEAPONS];
static bool        pa_defsParsed = false;

static void PA_ParseHagText(const char *text, PAWeaponDef *d, int depth);
static void PA_ParseHagFile(const char *path, PAWeaponDef *d, int depth)
{
    char *buf = NULL;
    if (depth > 3 || gi.FS_ReadFile(path, (void **)&buf, qtrue) == -1 || !buf) {
        return;
    }
    PA_ParseHagText(buf, d, depth);
    gi.FS_FreeFile(buf);
}
/* dm value wins over sp over unprefixed: track rank per field */
struct PAFieldRank {
    int damage, delay, range, spread, crouch, prone, fire, startammo,
        bulletcount, clipsize, projectile, explDamage, explRadius,
        bashDamage, bashRange, tracer, moveSpeed;
};
static PAFieldRank pa_rank;
/* When non-NULL, PA_ParseHagText also fills this projectile def
   (parsing a models/projectiles/*.hag or its explosion .tik).
   pa_parseInitOnly stops at the animations block so sfx
   "radius" lines in an explosion .tik cannot pose as the
   authored blast radius. */
static PAProjDef *pa_projTarget = NULL;
static bool       pa_parseInitOnly = false;
static int PA_ModeRank(const char *mode)
{
    if (!mode) return 1;
    if (!Q_stricmp(mode, "dm")) return 3;
    if (!Q_stricmp(mode, "sp")) return 2;
    return 0; /* realism/dmrealism/sprealism: ignore */
}
static void PA_ParseHagText(const char *text, PAWeaponDef *d, int depth)
{
    const char *p = text;
    while (*p) {
        char line[512];
        int  n = 0;
        while (p[n] && p[n] != '\n' && n < (int)sizeof(line) - 1) n++;
        memcpy(line, p, n);
        line[n] = 0;
        p += n + (p[n] == '\n' ? 1 : 0);
        char *comment = strstr(line, "//");
        if (comment) *comment = 0;
        char tok[12][96];
        int  nt = 0;
        const char *q = line;
        while (*q && nt < 12) {
            while (*q == ' ' || *q == '\t' || *q == '\r') q++;
            if (!*q) break;
            int t = 0;
            if (*q == '"') {
                q++;
                while (*q && *q != '"' && t < 95) tok[nt][t++] = *q++;
                if (*q == '"') q++;
            } else {
                while (*q && *q != ' ' && *q != '\t' && *q != '\r' && t < 95) tok[nt][t++] = *q++;
            }
            tok[nt][t] = 0;
            nt++;
        }
        if (!nt) continue;
        if (pa_parseInitOnly && !Q_stricmp(tok[0], "animations")) break;
        if (!Q_stricmp(tok[0], "$include") && nt > 1) {
            PA_ParseHagFile(tok[1], d, depth + 1);
            continue;
        }
        if (!Q_stricmp(tok[0], "entry") && nt > 2
            && (!Q_stricmp(tok[1], "sound") || !Q_stricmp(tok[1], "soundnostomp"))) {
            /* classify: fire/loop vs reload vs ping vs last-shot
               (Garand clip ping, Colt/Nambu slide-back) */
            if (strstr(tok[2], "reload")) {
                Q_strncpyz(d->reloadSound, tok[2], sizeof(d->reloadSound));
            } else if (strstr(tok[2], "ping")) {
                Q_strncpyz(d->pingSound, tok[2], sizeof(d->pingSound));
            } else if (strstr(tok[2], "decay")) {
                Q_strncpyz(d->decaySound, tok[2], sizeof(d->decaySound));
            } else if (strstr(tok[2], "lastshot")) {
                Q_strncpyz(d->lastSound, tok[2], sizeof(d->lastSound));
            } else if (strstr(tok[2], "_snd_fire") || strstr(tok[2], "_loop")
                       || !d->sound[0]) {
                Q_strncpyz(d->sound, tok[2], sizeof(d->sound));
            }
            continue;
        }
        /* framed decay: "3 sound_if_not_firing thompson_snd_decay"
           / "6 sound_if_firing bar_snd_decay" in the fire anim */
        if (nt > 2 && (!Q_stricmp(tok[1], "sound_if_not_firing")
                       || !Q_stricmp(tok[1], "sound_if_firing"))
            && strstr(tok[2], "decay")) {
            Q_strncpyz(d->decaySound, tok[2], sizeof(d->decaySound));
            continue;
        }
        if (!Q_stricmp(tok[0], "entry") && nt > 2
            && !Q_stricmp(tok[1], "viewkick") && !d->vkRecenter) {
            /* entry viewkick pmin pmax ymin ymax recenter "T|V"
               pitchAbs yawAbs scatter [minDecay maxDecay] */
            d->vkPitchMin = atof(tok[2]);
            if (nt > 3) d->vkPitchMax = atof(tok[3]);
            if (nt > 4) d->vkYawMin = atof(tok[4]);
            if (nt > 5) d->vkYawMax = atof(tok[5]);
            if (nt > 6) d->vkRecenter = atof(tok[6]);
            if (nt > 7) d->vkPattern = tok[7][0];
            if (nt > 8) d->vkPitchAbs = atof(tok[8]);
            if (nt > 9) d->vkYawAbs = atof(tok[9]);
            if (nt > 10) d->vkScatter = atof(tok[10]);
            continue;
        }
        int         base = 0;
        const char *mode = NULL;
        if (nt > 1 && (!Q_stricmp(tok[0], "dm") || !Q_stricmp(tok[0], "sp")
                       || !Q_stricmp(tok[0], "realism") || !Q_stricmp(tok[0], "dmrealism")
                       || !Q_stricmp(tok[0], "sprealism"))) {
            mode = tok[0];
            base = 1;
        }
        if (base >= nt) continue;
        const char *key = tok[base];
        const char *val = base + 1 < nt ? tok[base + 1] : "1";
        if (!Q_stricmp(key, "secondary")) {
            /* secondary projectile (straight throw) + secondary
               melee bash stats; dm wins over sp, realism rows
               are ignored like primary fields */
            if (!pa_projTarget && !strstr(line, "realism")) {
                int brank = PA_ModeRank(mode);
                for (int t = base + 1; t + 1 < nt; t++) {
                    if (!Q_stricmp(tok[t], "projectile")) {
                        Q_strncpyz(d->proj2.path, tok[t + 1],
                                   sizeof(d->proj2.path));
                    } else if (!Q_stricmp(tok[t], "firetype")
                               && !Q_stricmp(tok[t + 1], "melee")) {
                        d->hasBash = true;
                    } else if (!Q_stricmp(tok[t], "bulletdamage")
                               && brank >= pa_rank.bashDamage) {
                        pa_rank.bashDamage = brank;
                        d->bashDamage = atof(tok[t + 1]);
                    } else if (!Q_stricmp(tok[t], "bulletrange")
                               && brank >= pa_rank.bashRange) {
                        pa_rank.bashRange = brank;
                        d->bashRange = atof(tok[t + 1]);
                    } else if (!Q_stricmp(tok[t], "bulletknockback")) {
                        d->bashKnockback = atof(tok[t + 1]);
                    } else if (!Q_stricmp(tok[t], "firedelay")) {
                        d->bashDelay = atof(tok[t + 1]);
                    }
                }
            }
            continue;
        }
        int rank = PA_ModeRank(mode);
        if (!rank && mode) continue;
        if (!mode && !Q_stricmp(key, "name")) Q_strncpyz(d->name, val, sizeof(d->name));
        else if (!mode && !Q_stricmp(key, "weapontype")) Q_strncpyz(d->type, val, sizeof(d->type));
        else if (!mode && !Q_stricmp(key, "firetype")) Q_strncpyz(d->firetype, val, sizeof(d->firetype));
        else if (!Q_stricmp(key, "clipsize") && rank >= pa_rank.clipsize) { pa_rank.clipsize = rank; d->clipsize = atoi(val); }
        else if (!pa_projTarget && !Q_stricmp(key, "projectile") && rank >= pa_rank.projectile) {
            pa_rank.projectile = rank;
            Q_strncpyz(d->proj.path, val, sizeof(d->proj.path));
        }
        else if (!mode && !Q_stricmp(key, "minchargetime")) d->minCharge = atof(val);
        else if (!mode && !Q_stricmp(key, "maxchargetime")) d->maxCharge = atof(val);
        else if (!mode && !Q_stricmp(key, "cooktime")) d->cookTime = atof(val);
        else if (!mode && !Q_stricmp(key, "maxrange")) d->maxRange = atof(val);
        else if (!mode && !Q_stricmp(key, "semiauto")) d->semiauto = atoi(val) ? 1 : 0;
        else if (!mode && !Q_stricmp(key, "ammoclips")) d->ammoClips = atoi(val);
        else if (!mode && !Q_stricmp(key, "cantpartialreload")) d->cantpartial = atoi(val) ? 1 : 0;
        else if (!mode && !Q_stricmp(key, "noammosound")) Q_strncpyz(d->noAmmoSound, val, sizeof(d->noAmmoSound));
        else if (!Q_stricmp(key, "bulletdamage") && rank >= pa_rank.damage) { pa_rank.damage = rank; d->damage = atof(val); }
        else if (!Q_stricmp(key, "firedelay") && rank >= pa_rank.delay) { pa_rank.delay = rank; d->delay = atof(val); }
        else if (!Q_stricmp(key, "bulletrange") && rank >= pa_rank.range) { pa_rank.range = rank; d->range = atof(val); }
        else if (!Q_stricmp(key, "bulletspread") && rank >= pa_rank.spread) {
            pa_rank.spread = rank;
            d->spread = d->spreadMin = atof(val);
            d->spreadMax = nt > base + 3 ? atof(tok[base + 3]) : d->spreadMin;
        }
        else if (!Q_stricmp(key, "crouchbulletspread") && rank >= pa_rank.crouch) {
            pa_rank.crouch = rank;
            d->crouchMin = atof(val);
            d->crouchMax = nt > base + 3 ? atof(tok[base + 3]) : d->crouchMin;
        }
        else if (!Q_stricmp(key, "pronebulletspread") && rank >= pa_rank.prone) {
            pa_rank.prone = rank;
            d->proneMin = atof(val);
            d->proneMax = nt > base + 3 ? atof(tok[base + 3]) : d->proneMin;
        }
        else if (!Q_stricmp(key, "firespreadmult") && rank >= pa_rank.fire) {
            pa_rank.fire = rank;
            d->fireAdd     = atof(val);
            d->fireFalloff = nt > base + 2 ? atof(tok[base + 2]) : 0;
            d->fireCap     = nt > base + 3 ? atof(tok[base + 3]) : 0;
            d->fireTimeCap = nt > base + 4 ? atof(tok[base + 4]) : 0;
        }
        else if (!Q_stricmp(key, "startammo") && rank >= pa_rank.startammo) { pa_rank.startammo = rank; d->startammo = atoi(val); }
        else if (!Q_stricmp(key, "bulletcount") && rank >= pa_rank.bulletcount) { pa_rank.bulletcount = rank; d->bulletcount = atoi(val); }
        else if (!Q_stricmp(key, "bulletknockback")) d->knockback = atof(val);
        else if (!Q_stricmp(key, "tracerfrequency") && rank >= pa_rank.tracer) {
            pa_rank.tracer = rank; d->tracerfreq = atoi(val);
        }
        else if (!Q_stricmp(key, "additionalstartammo") && rank >= 3
                 && base + 2 < nt) {
            /* dm loadout extras: "grenade" N / "smokegrenade" N */
            if (!Q_stricmp(val, "grenade")) d->addGrenade = atoi(tok[base + 2]);
            else if (!Q_stricmp(val, "smokegrenade")) d->addSmoke = atoi(tok[base + 2]);
        }
        else if (!mode && !Q_stricmp(key, "aimedfov")) d->aimedFov = atof(val);
        else if (!mode && !Q_stricmp(key, "zoom")) d->zoomFov = atof(val);
        else if (!Q_stricmp(key, "zoomspreadmult")) d->zoomSpreadMult = atof(val);
        else if (!pa_projTarget && !Q_stricmp(key, "movementspeed")
                 && rank >= pa_rank.moveSpeed) {
            pa_rank.moveSpeed = rank; d->moveSpeed = atof(val);
        }
        else if (!pa_projTarget && !Q_stricmp(key, "zoommovement")) d->zoomMoveSpeed = atof(val);
        else if (!pa_projTarget && !mode && !Q_stricmp(key, "bulletlarge")) d->bulletLarge = atoi(val) ? 1 : 0;
        else if (!pa_projTarget && !mode && !Q_stricmp(key, "crosshair")) d->crosshair = atoi(val) ? 1 : 0;
        else if (!pa_projTarget && !mode && !Q_stricmp(key, "meansofdeath")) {
            Q_strncpyz(d->meansOfDeath, val, sizeof(d->meansOfDeath));
        }
        /* projectile .hag / explosion .tik keys (pa_projTarget) */
        else if (pa_projTarget && !mode && !Q_stricmp(key, "speed")) pa_projTarget->speed = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "minspeed")) pa_projTarget->minspeed = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "addvelocity")) {
            pa_projTarget->addVelZ = nt > base + 3 ? atof(tok[base + 3]) : 0;
        }
        else if (pa_projTarget && !pa_parseInitOnly && !mode && !Q_stricmp(key, "life")
                 && pa_projTarget->life == 0) pa_projTarget->life = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "dmlife")) pa_projTarget->dmlife = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "minlife")) pa_projTarget->minlife = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "gravity")) pa_projTarget->gravity = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "hitdamage")) pa_projTarget->hitdamage = atof(val);
        else if (pa_projTarget && !mode && !Q_stricmp(key, "explosionmodel")) {
            Q_strncpyz(pa_projTarget->explosionModel, val,
                       sizeof(pa_projTarget->explosionModel));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "bouncesound")) {
            Q_strncpyz(pa_projTarget->bounce, val, sizeof(pa_projTarget->bounce));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "bouncesound_metal")) {
            Q_strncpyz(pa_projTarget->bounceMetal, val, sizeof(pa_projTarget->bounceMetal));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "bouncesound_hard")) {
            Q_strncpyz(pa_projTarget->bounceHard, val, sizeof(pa_projTarget->bounceHard));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "bouncesound_water")) {
            Q_strncpyz(pa_projTarget->bounceWater, val, sizeof(pa_projTarget->bounceWater));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "meansofdeath")) {
            Q_strncpyz(pa_projTarget->meansOfDeath, val,
                       sizeof(pa_projTarget->meansOfDeath));
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "setsize")) {
            /* setsize "-2 -2 -2" "2 2 2": half-extent from maxs */
            float sx = 0, sy = 0, sz = 0;
            if (nt > base + 2) sscanf(tok[base + 2], "%f %f %f", &sx, &sy, &sz);
            pa_projTarget->size = sx > 0 ? sx : 2.0f;
        }
        else if (pa_projTarget && !Q_stricmp(key, "radiusdamage")
                 && rank >= pa_rank.explDamage) {
            pa_rank.explDamage = rank;
            pa_projTarget->explDamage = atof(val);
        }
        else if (pa_projTarget && !Q_stricmp(key, "radius")
                 && rank >= pa_rank.explRadius) {
            pa_rank.explRadius = rank;
            pa_projTarget->explRadius = atof(val);
        }
        else if (pa_projTarget && !mode && !Q_stricmp(key, "knockback")) {
            pa_projTarget->explKnockback = atof(val);
        }
    }
}
static void PA_ParseWeaponDefs()
{
    if (pa_defsParsed) return;
    pa_defsParsed = true;
    /* weapon_mapping.xml census: 38 WeaponRecords expected */
    {
        char *buf = NULL;
        int   records = 0;
        if (gi.FS_ReadFile("data/weapon_mapping.xml", (void **)&buf, qtrue) != -1 && buf) {
            const char *p = buf;
            while ((p = strstr(p, "class=\"WeaponRecord\"")) != NULL) { records++; p++; }
            gi.FS_FreeFile(buf);
        }
        gi.Printf("PA_Weapons: weapon_mapping.xml %i records, %i selectable guns\n",
                   records, PA_NUM_WEAPONS);
    }
    for (int i = 0; i < PA_NUM_WEAPONS; i++) {
        PAWeaponDef &d = pa_defs[i];
        memset(&d, 0, sizeof(d));
        memset(&pa_rank, 0, sizeof(pa_rank));
        d.bulletcount = 1;
        d.knockback   = 25.0f;
        d.moveSpeed   = 1.0f;
        char path[MAX_QPATH];
        PA_WeaponHagPath(i, path, sizeof(path));
        PA_ParseHagFile(path, &d, 0);
        /* projectile/landmine: parse the referenced projectile
           .hag(s) and each one's explosion .tik init block */
        for (int pi = 0; pi < 2; pi++) {
            PAProjDef &pr = pi ? d.proj2 : d.proj;
            if (!pr.path[0]) continue;
            pa_projTarget = &pr;
            PA_ParseHagFile(pr.path, &d, 0);
            if (pr.explosionModel[0]) {
                pa_rank.explDamage = 0;
                pa_rank.explRadius = 0;
                pa_parseInitOnly   = true;
                PA_ParseHagFile(pr.explosionModel, &d, 0);
                pa_parseInitOnly = false;
            }
            pa_projTarget = NULL;
            /* landmine_axis projectile authors no explosionmodel;
               mines detonate via the retail script damage anyway */
            pr.ok = pr.speed > 0
                    && (pr.explosionModel[0]
                        || !Q_stricmp(d.firetype, "landmine"));
            gi.Printf("PA_ProjDef[%i]%s %s speed=%.0f-%.0f addZ=%.0f "
                       "life=%.1f dm=%.1f min=%.2f grav=%.2f hit=%.0f "
                       "expl=%s dmg=%.0f radius=%.0f mod=%s%s\n",
                       i, pi ? " secondary" : "", pr.path, pr.minspeed,
                       pr.speed, pr.addVelZ, pr.life, pr.dmlife, pr.minlife,
                       pr.gravity, pr.hitdamage, pr.explosionModel,
                       pr.explDamage, pr.explRadius, pr.meansOfDeath,
                       pr.ok ? "" : " [PARSE FAIL]");
        }
        bool explosive = !Q_stricmp(d.firetype, "projectile")
                         || !Q_stricmp(d.firetype, "landmine")
                         || !Q_stricmp(d.firetype, "ammobox");
        /* clickitem covers two items: corpsman_bag (damage 0
           authored; heal values are the dm_corpsman* cvars,
           not the .hag; ok on its delay) and binoculars
           (usenoammo, aimedfov 30 is the whole function --
           raise/lower the view; ok on aimedfov). */
        bool clickItem = !Q_stricmp(d.firetype, "clickitem");
        d.ok = explosive ? (d.delay > 0 && d.proj.ok)
               : clickItem ? (d.delay > 0 || d.aimedFov > 0)
                         : (d.damage > 0 && d.delay > 0);
        gi.Printf("PA_WeaponDef[%i] %s (%s/%s) dmg=%.0f delay=%.3f clip=%i "
                   "start=%i semi=%i spread=%.0f-%.0f range=%.0f pellets=%i snd=%s "
                   "aimfov=%.0f zoom=%.0f vk=%.2f/%.2f rec=%.2f %c tracer=%i cantpartial=%i "
                   "move=%.3f large=%i xhair=%i mod=%s%s\n",
                   i, d.name, d.type, d.firetype, d.damage, d.delay, d.clipsize,
                   d.startammo, d.semiauto, d.spreadMin, d.spreadMax, d.range, d.bulletcount,
                   d.sound, d.aimedFov, d.zoomFov, d.vkPitchMin, d.vkYawMin,
                   d.vkRecenter, d.vkPattern ? d.vkPattern : '-', d.tracerfreq,
                   d.cantpartial, d.moveSpeed, d.bulletLarge,
                   d.crosshair, d.meansOfDeath,
                   d.ok ? "" : " [PARSE FAIL]");
        if (d.hasBash) {
            gi.Printf("PA_WeaponDef[%i] %s bash dmg=%.0f range=%.0f kb=%.0f\n",
                       i, d.name, d.bashDamage, d.bashRange,
                       d.bashKnockback);
        }
    }
}
/* Retail class tuning cvars (mohpa.exe defaults, mirrored in
   pak0 configs/TDMServer.cfg): dm_corpsmanHealAmount 125,
   HealTime/ReviveTime 2.0, MaxSulfa 8, MaxMorphine 6,
   AttentionDist 400, dm_engineerMaxExplosives 4 in the exe
   (TDMServer.cfg sets 8), dm_landmineDefuseTimeEngineer 4.0 /
   DefuseTime -1 (non-engineers cannot), spot 500/0.85/
   0.33/0.5/1.0, dm_cornucopiaAmmo/dm_fullRestockAmmo 1,
   dm_classMaxHealth infantry 125, others 100.  The
   dm_*_count_init cvars ship empty; kit counts fall back to
   the .hag sp startammo / backpack description (PA_GrantKit). */
static float PA_ClassCvar(const char *name, float def)
{
    cvar_t *var = gi.Cvar_Get(name, va("%g", def), 0);
    /* Retail dm_* cvars ship empty and the MP menus bind
       several (dm_combatClassesEnabled et al.), creating
       them empty before the first kit grant; Cvar_Get's
       default then never applies and classes/heal values
       read 0.  Empty means unset: use the retail default. */
    return var->string[0] ? var->value : def;
}
struct PAWeaponState {
    int   cur;
    int   clip[PA_NUM_WEAPONS];
    int   reserve[PA_NUM_WEAPONS];
    bool  init[PA_NUM_WEAPONS];
    float nextFire;
    float reloadDone;
    float fireUntil; /* EF_PA_FIRING held until this level.time */
    float fireMult;      /* firespreadmult accumulator */
    float fireMultTime;  /* last decay update */
    float lastShotTime;
    bool  initAll;
    /* Retail team/class/weapon select flow (pak5
       ui/dm_teamselect.urc, dm_combatclassselect[_axis].urc,
       dm_primaryselect[_axis].urc): the menus stuff
       combatclassselect <class>, secondaryselect <weapon> and
       classselectiondone (Start).  selClass/selWeapon are the
       pending choice (-1 = none yet), selDone means Start was
       pressed and the choice is the spawn loadout.  Class
       backpacks are the slot-3 class items (corpsman bag /
       engineer landmines / ammotech ammo satchel + satchel
       charge) granted by PA_GrantKit.  Backpack drop/swap on
       death (global/mp_backpack.scr) is not modelled yet, so
       backpacktype == combat class for now. */
    int   selClass;
    int   selWeapon;
    bool  selDone;
    /* grenade/satchel charge: level.time the attack button went
       down (0 = not charging), secondary = straight throw */
    float chargeStart;
    bool  chargeSecondary;
    int   tracerCount;  /* BulletAttack tracer cadence counter */
    bool  aiming;       /* +playeraim held (BUTTON_AIM) */
    int   reloadWeapon; /* weapon index the reload belongs to */
    /* Reload state machine (2026-12-18): reloadDone is the
       end time, ammo grants at the authored clip_fill /
       clip_add points before it, framed reload sounds play
       at their anims_*.hag frame offsets.  Cancelling
       (switch/death/spawn/early-out fire) keeps whatever was
       already granted and drops the rest -- no grant may
       land after a respawn. */
    float reloadStart;
    int   reloadNeed;      /* rounds this reload will add */
    int   reloadGranted;   /* rounds already granted */
    bool  reloadClipEmpty; /* clip was empty at start */
    int   reloadSoundIdx;  /* next framed sound to play */
    int   reloadSoundCount;
    struct { float at; const char *alias; } reloadSounds[24];
    int   fireLoopWeapon; /* auto fire-loop alias playing for this weapon, -1 none, -2 map MG */
    char  fireLoopSound[64]; /* alias actually started (gun or MG turret) */
    char  fireLoopDecay[64];
    float nextBash;       /* right-click bash cooldown end */
    int   mgIndex;        /* mounted map MG index, -1 none */
    float mgReloadDone;
    int   mgClip, mgClipSize; /* mounted MG clip cache for R key */
    char  mgReloadSound[64];
    int   deathVariant;   /* anims_shared death table index */
    float bashUntil;      /* bash anim held until (TP/FP) */
    float respawnAt;      /* PA auto-respawn time, 0 none */
    int   respawnShown;   /* last countdown second shown */
    char  lastPaWeapon[64]; /* pa_weapon cvar value already applied */
    unsigned owned;     /* kit bitmask over pa_weapons[] */
    int   carryMortar;  /* PAMg carryable index carried, -1 none */
    /* class backpack consumables (retail classstat sulfa/
       morphine; engineer explosive packs for objectives) */
    int   sulfa, morphine, explosivePacks;
    int   healTarget;   /* entnum being healed, -1 none/self */
    float healDone;     /* channel end time, 0 none */
    bool  healSelf;
    bool  healRevive;   /* channel is a morphine revive */
    float defuseDone;   /* engineer mine-defuse channel end */
    int   defuseMine;   /* pa_explosives index, -1 none */
    /* Retail backpacktype (global/mp_backpack.scr): the pack
       carried, which a swap can change away from selClass.
       0 infantry (no pack) / 1 corpsman / 2 engineer /
       3 ammotech.  Abilities follow the pack; revive,
       self-heal and the plant/defuse speedups follow the
       combat class (Backpack:*_desc, mp_defuse_bomb.scr). */
    int   backpackType;
    /* Incapacitated (retail MP): lethal damage downs instead
       of killing; health is the dm_incapacitatedMaxHealth
       pool, a corpsman revives with morphine, Use taps out,
       a finishing move (melee/grenade/headshot within
       dm_finishingmovedist) kills. */
    bool  incapacitated;
    float incapSince;
    int   incapAttacker; /* entnum, -1 world/self */
    int   incapMod;
    float hideDone;      /* bury/hide own mine channel end */
    int   hideMine;      /* pa_explosives index, -1 none */
    /* Bleeding/wounded (retail MP): isWounded below the
       wounded threshold (mp_tutorial.scr, gated by
       sv_disablebleeding; dm_unhealthyIconThreshold 0.5),
       bandage key (default.cfg bind b) applies over
       dm_bandagespeed 2.0.  dm_bleedtodeath defaults 0 and
       no drain rate is authored in data/scripts, so no
       health drain is modelled (see PA_TickBleeding). */
    bool  bleeding;      /* wounded + not yet bandaged */
    bool  bandaged;      /* latch until next damage/heal */
    float bandageDone;   /* bandage channel end, 0 none */
    float bleedPromptAt; /* wounded prompt throttle */
    float lastHealth;    /* damage-reopen detection */
    float packPromptAt;  /* swap-prompt throttle */
    int   testButtons;   /* pa_class_test press staging */
    float testHoldUntil; /* staged button hold end */
    bool  testPressed;   /* staged edge delivered */
    float botClassNext; /* bot class-item check throttle */
    bool  binocRaised;  /* binoculars (29) clickitem latch */
};
static PAWeaponState pa_weap[64];
static bool PA_IsPacificMap()
{
    static char cachedMap[64] = "";
    static bool cached = false;
    if (Q_stricmp(cachedMap, level.mapname.c_str())) {
        char wldPath[MAX_QPATH];
        Q_strncpyz(cachedMap, level.mapname.c_str(), sizeof(cachedMap));
        Com_sprintf(wldPath, sizeof(wldPath), "maps/%s.wld", cachedMap);
        cached = gi.FS_ReadFile(wldPath, NULL, qtrue) != -1;
    }
    return cached;
}
static PAWeaponState &PA_WeapState(int entnum)
{
    PA_ParseWeaponDefs();
    PAWeaponState &st = pa_weap[entnum & 63];
    if (!st.initAll) {
        st.initAll    = true;
        st.cur        = PA_DEFAULT_WEAPON;
        st.nextFire   = 0;
        st.reloadDone = 0;
        st.fireUntil  = 0;
        st.fireMult   = 0;
        st.fireMultTime = 0;
        st.lastShotTime = -100;
        st.selClass     = -1;
        st.selWeapon    = -1;
        st.selDone      = false;
        st.tracerCount  = 0;
        st.aiming       = false;
        st.reloadWeapon = -1;
        st.reloadStart  = 0;
        st.reloadNeed   = 0;
        st.reloadGranted = 0;
        st.reloadClipEmpty = false;
        st.reloadSoundIdx  = 0;
        st.fireLoopWeapon = -1;
        st.nextBash = 0;
        st.mgIndex = -1;
        st.mgReloadDone = 0;
        st.deathVariant = 0;
        st.bashUntil = 0;
        st.respawnAt = 0;
        st.respawnShown = -1;
        st.owned = 0;
        st.carryMortar = -1;
        st.sulfa = st.morphine = st.explosivePacks = 0;
        st.healTarget = -1;
        st.healDone = 0;
        st.healSelf = false;
        st.healRevive = false;
        st.testButtons = 0;
        st.testHoldUntil = 0;
        st.defuseDone = 0;
        st.defuseMine = -1;
        st.backpackType = 0;
        st.incapacitated = false;
        st.incapSince = 0;
        st.incapAttacker = -1;
        st.incapMod = 0;
        st.hideDone = 0;
        st.hideMine = -1;
        st.bleeding = false;
        st.bandaged = false;
        st.bandageDone = 0;
        st.bleedPromptAt = 0;
        st.lastHealth = -1;
        st.packPromptAt = 0;
        st.botClassNext = 0;
        st.binocRaised = false;
    }
    return st;
}
/* Combat class for pa_invasion engineer gating: 0 infantry,
   1 corpsman, 2 engineer, 3 ammotech; -1 none selected yet. */
int PA_PlayerCombatClass(int entnum)
{
    return PA_WeapState(entnum).selClass;
}
/* Carried backpack (mp_backpack.scr backpacktype), for
   pa_invasion plant gating: 0 none/infantry, 1 corpsman,
   2 engineer, 3 ammotech. */
int PA_PlayerBackpackType(int entnum)
{
    return PA_WeapState(entnum).backpackType;
}
bool PA_PlayerIncapacitated(int entnum)
{
    return PA_WeapState(entnum).incapacitated;
}
/* Engineer explosive packs live in the weapon state (the
   backpack counts), not a second invasion-side array. */
int PA_PlayerExplosivePacks(int entnum)
{
    return PA_WeapState(entnum).explosivePacks;
}
void PA_ConsumeExplosivePack(int entnum)
{
    PAWeaponState &st = PA_WeapState(entnum);
    if (st.explosivePacks > 0) st.explosivePacks--;
}
static void PA_InitWeaponAmmo(PAWeaponState &st, int idx)
{
    if (st.init[idx]) return;
    st.init[idx] = true;
    if (idx == PA_WPN_CORPSMAN_BAG) {
        /* kit grant sets these; pa_weapon dev grant gets full */
        if (!st.sulfa && !st.morphine) {
            st.sulfa = (int)PA_ClassCvar("dm_corpsmanMaxSulfa", 8);
            st.morphine = (int)PA_ClassCvar("dm_corpsmanMaxMorphine", 6);
        }
        st.clip[idx] = st.sulfa;
        st.reserve[idx] = st.morphine;
        return;
    }
    const PAWeaponDef &d = pa_defs[idx];
    int start = d.startammo;
    if (start <= 0 && (!Q_stricmp(d.firetype, "projectile")
                       || !Q_stricmp(d.firetype, "landmine"))) {
        /* Retail dm startammo is 0 for grenades/mines/satchel:
           the combat-class loadout grants them, and class
           the class kit grants them.  FFA/dev deviation: grant
           a small carried count so the item is usable. */
        start = !Q_stricmp(d.type, "explosive") ? 2 : 4;
    }
    st.clip[idx]    = d.clipsize > 0 ? (start < d.clipsize ? start : d.clipsize) : 0;
    st.reserve[idx] = start - st.clip[idx];
    if (st.reserve[idx] < 0) st.reserve[idx] = 0;
}
/* Retail auto guns: entry soundnostomp <gun>_snd_loop starts an
   infinite loop sample; framed stopaliaschannel + *_snd_decay
   ends it when firing stops.  We played the loop alias per shot
   and never stopped it, so it droned on after trigger release.
   Start once per burst, stop + decay on release/reload/switch/
   death.  Entity::Sound argstype 0 plays on the alias's own
   ubersound channel, so stop that channel (looked up), not just
   CHAN_WEAPON. */
static bool PA_IsLoopSound(const PAWeaponDef &d)
{
    return strstr(d.sound, "_loop") != NULL;
}
static void PA_StopFireLoop(PAWeaponState &st, Entity *owner, const char *why)
{
    if (st.fireLoopWeapon == -1) {
        return;
    }
    /* -2 is a mounted map MG: pa_defs[-2] was read on death
       while the MG loop played (OOB).  Stop by the alias
       actually started, which covers gun and turret alike. */
    char sound[64], decay[64];
    Q_strncpyz(sound, st.fireLoopSound, sizeof(sound));
    Q_strncpyz(decay, st.fireLoopDecay, sizeof(decay));
    if (!sound[0] && st.fireLoopWeapon >= 0
        && st.fireLoopWeapon < PA_NUM_WEAPONS) {
        Q_strncpyz(sound, pa_defs[st.fireLoopWeapon].sound,
                   sizeof(sound));
        Q_strncpyz(decay, pa_defs[st.fireLoopWeapon].decaySound,
                   sizeof(decay));
    }
    st.fireLoopWeapon    = -1;
    st.fireLoopSound[0]  = 0;
    st.fireLoopDecay[0]  = 0;
    if (!owner || !sound[0]) {
        return;
    }
    AliasListNode_t *node = NULL;
    gi.GlobalAlias_FindRandom(sound, &node);
    gi.StopSound(owner->entnum, node ? node->channel : CHAN_WEAPON);
    gi.StopSound(owner->entnum, CHAN_WEAPON);
    if (decay[0]) {
        owner->Sound(decay, CHAN_WEAPON, 1.0f, 300.0f);
    }
    gi.Printf("PA_Weapon: fire loop stop %s decay=%s (%s)\n",
              sound, decay[0] ? decay : "-", why);
}
static void PA_StartFireLoop(PAWeaponState &st, Entity *owner,
                             int weaponIdx, const PAWeaponDef &d,
                             float minDist)
{
    PA_StopFireLoop(st, owner, "switch");
    owner->Sound(d.sound, CHAN_WEAPON, 1.0f, minDist);
    st.fireLoopWeapon = weaponIdx;
    Q_strncpyz(st.fireLoopSound, d.sound, sizeof(st.fireLoopSound));
    Q_strncpyz(st.fireLoopDecay, d.decaySound,
               sizeof(st.fireLoopDecay));
}

/* Framed reload sounds from the retail TP anims_*.hag client
   blocks (frame numbers at 30fps, identical in stand/crouch/
   prone variants).  17 of 18 guns were silent before: only
   the Model97 weapon .hag carries an entry reload sound.
   Played positionally on the owner (FP and TP hear the same
   events), scheduled by PA_TickReload. */
struct PAReloadSoundDef { float frame; const char *alias; };
static const PAReloadSoundDef pa_reloadSounds[PA_NUM_WEAPONS][4] = {
    /* Colt */    {{12,"colt45_snd_ejectmag"},{37,"colt45_snd_insertmag"},{53,"colt45_snd_popmag"},{68,"colt45_snd_releaseslider"}},
    /* US45: segmented, see PA_BuildReloadSounds */ {{0,NULL}},
    /* Nambu */   {{9,"japan_8mm_ejectmag"},{33,"japan_8mm_insertmag"},{51,"japan_8mm_popmag"},{73,"japan_8mm_boltpull"}},
    /* Garand */  {{26,"m1garand_snd_cliprest"},{40,"m1garand_snd_cliprest"},{58,"m1garand_snd_closeslider"},{0,NULL}},
    /* Carbine */ {{10,"M1Carb_snd_ejectmag"},{32,"M1Carb_snd_insertmag"},{48,"M1Carb_snd_popmag"},{69,"M1Carb_snd_pullslider"}},
    /* Springfield */ {{11,"sprngfld_snd_boltback"},{53,"sprngfld_snd_clipbump"},{65,"sprngfld_snd_clippushin"},{93,"sprngfld_snd_boltforward"}},
    /* SpringSniper: segmented */ {{0,NULL}},
    /* Arisaka */ {{21,"japan_m38_boltback"},{60,"japan_m38_insertclip"},{97,"japan_m38_boltforward"},{0,NULL}},
    /* JPN44 */   {{20,"japan_m44_boltback"},{62,"japan_m44_clipbump"},{78,"japan_m44_clippushin"},{98,"japan_m44_boltforward"}},
    /* Model97 */ {{16,"type97_snd_boltback"},{55,"type97_snd_cliprest"},{72,"type97_snd_clippush"},{95,"type97_snd_boltforward"}},
    /* Thompson50 */ {{24,"thompson_snd_ejectmag"},{70,"thompson_snd_insertmag"},{83,"thompson_snd_pullslider"},{0,NULL}},
    /* Thompson30 */ {{24,"thompson_snd_ejectmag"},{61,"thompson_snd_insertmag"},{83,"thompson_snd_pullslider"},{0,NULL}},
    /* Reising */ {{19,"reisingm55_snd_ejectmag"},{53,"reisingm55_snd_insertmag"},{77,"reisingm55_snd_pullslider"},{0,NULL}},
    /* Type100 */ {{16,"Japan_type100_removemag"},{48,"Japan_type100_insertmag"},{73,"Japan_type100_sliderpull"},{77,"Japan_type100_sliderrelease"}},
    /* Johnson */ {{27,"johnsonLMG_snd_ejectmag"},{61,"johnsonLMG_snd_insertmag"},{86,"johnsonLMG_snd_pullslider"},{0,NULL}},
    /* BAR */     {{21,"bar_snd_ejectmag"},{53,"bar_snd_insertmag"},{73,"bar_snd_pullslider"},{0,NULL}},
    /* Model96 */ {{38,"japan_m96MG_ejectmag"},{90,"japan_m96MG_insertmag"},{112,"japan_m96MG_pullslider"},{0,NULL}},
    /* Riot: segmented */ {{0,NULL}},
    /* axe, sword */ {{0,NULL}}, {{0,NULL}},
    /* grenades: xgsxx_reload enter sound */ {{0,"m2frag_snd_forward"}}, {{0,"m2frag_snd_forward"}}, {{0,"m2frag_snd_forward"}},
    /* satchel, mines */ {{0,NULL}}, {{0,NULL}}, {{0,NULL}},
    /* class items 26-28, binoculars 29 */
    {{0,NULL}}, {{0,NULL}}, {{0,NULL}}, {{0,NULL}},
};

/* Build the absolute sound schedule for a reload starting at
   st.reloadStart.  Segmented guns repeat the single-segment
   sound per round; revolver one/two have their own sets. */
static void PA_BuildReloadSounds(PAWeaponState &st)
{
    const paWeaponEntry_t &w = pa_weapons[st.cur];
    st.reloadSoundCount = 0;
    st.reloadSoundIdx   = 0;
    #define PA_ADD_SOUND(at_, alias_) do { \
        if (st.reloadSoundCount < 24) { \
            st.reloadSounds[st.reloadSoundCount].at = (at_); \
            st.reloadSounds[st.reloadSoundCount].alias = (alias_); \
            st.reloadSoundCount++; \
        } } while (0)
    if (w.reloadKind == PA_RELOAD_SEGMENTED) {
        float t = st.reloadStart;
        if (st.cur == 17) { /* Riot, rate 1.5 */
            PA_ADD_SOUND(t + 2.0f / 45.0f, "shotgun_snd_insertcasing");
            t += w.reloadDur;
            for (int i = 0; i < st.reloadNeed; i++) {
                PA_ADD_SOUND(t + 2.0f / 45.0f, "shotgun_snd_insertcasing");
                t += w.reloadSeg;
            }
            PA_ADD_SOUND(t + 6.0f / 45.0f, "shotgun_snd_boltclose");
        } else { /* Springfield sniper */
            PA_ADD_SOUND(t + 17.0f / 30.0f, "sprngfldsniper_snd_boltback");
            t += w.reloadDur;
            for (int i = 0; i < st.reloadNeed; i++) {
                PA_ADD_SOUND(t + 13.0f / 30.0f, "sprngfldsniper_snd_insertbullet");
                t += w.reloadSeg;
            }
            PA_ADD_SOUND(t + 6.0f / 30.0f, "sprngfldsniper_snd_boltforward");
        }
    } else if (w.reloadKind == PA_RELOAD_REVOLVER) {
        float t = st.reloadStart;
        PA_ADD_SOUND(t + 10.0f / 30.0f, "smithwes_snd_opencylinder");
        PA_ADD_SOUND(t + 29.0f / 30.0f, "smithwes_snd_dumpblts");
        t += w.reloadDur;
        if (st.reloadNeed > 3) { /* reload_two, clip_add 6 */
            PA_ADD_SOUND(t + 16.0f / 30.0f, "smithwes_snd_place_blts");
            PA_ADD_SOUND(t + 27.0f / 30.0f, "smithwes_snd_pushin_blts");
            PA_ADD_SOUND(t + 60.0f / 30.0f, "smithwes_snd_place_blts");
            PA_ADD_SOUND(t + 68.0f / 30.0f, "smithwes_snd_pushin_blts");
            PA_ADD_SOUND(t + 85.0f / 30.0f, "smithwes_snd_closecylinder");
        } else { /* reload_one, clip_add 3 */
            PA_ADD_SOUND(t + 16.0f / 30.0f, "smithwes_snd_place_blts");
            PA_ADD_SOUND(t + 28.0f / 30.0f, "smithwes_snd_pushin_blts");
            PA_ADD_SOUND(t + 40.0f / 30.0f, "smithwes_snd_closecylinder");
        }
    } else {
        /* reload2 (not-empty Colt/Nambu) drops the final
           slide-release/bolt-pull framed sound */
        int n = 4;
        if (!st.reloadClipEmpty && w.reloadDur2 > 0) n = 3;
        for (int i = 0; i < n; i++) {
            const PAReloadSoundDef &s = pa_reloadSounds[st.cur][i];
            if (s.alias) {
                PA_ADD_SOUND(st.reloadStart + s.frame / 30.0f, s.alias);
            }
        }
    }
    #undef PA_ADD_SOUND
}

/* Cancel any in-progress reload: granted rounds stay granted
   (retail clip_fill/clip_add already landed), the rest never
   arrives.  Switch, death, spawn and early-out fire all go
   through here so reloadDone cannot persist into a respawn. */
static void PA_CancelReload(PAWeaponState &st, const char *why)
{
    if (st.reloadDone) {
        gi.Printf("PA_Weapon: reload cancelled (%s) granted=%i/%i\n",
                  why, st.reloadGranted, st.reloadNeed);
    }
    st.reloadDone       = 0;
    st.reloadWeapon     = -1;
    st.reloadNeed       = 0;
    st.reloadGranted    = 0;
    st.reloadSoundCount = 0;
    st.reloadSoundIdx   = 0;
}

/* The listen-server local client only: viewmodel bridges
   (kick/reload/charge cvars) must not be bumped by remote
   humans or bots.  cgame publishes pa_local_entnum from
   cg.snap->ps.clientNum (cg_modelanim marker); dedicated
   servers have no local client at all. */
static bool PA_IsLocalClient(Entity *owner)
{
    if (!owner || G_IsBot(owner->edict)) return false;
    if (gi.Cvar_Get("dedicated", "0", 0)->integer) return false;
    return owner->entnum == gi.Cvar_Get("pa_local_entnum", "0", 0)->integer;
}
static void PA_BumpLocalSeq(Entity *owner, const char *name)
{
    if (!PA_IsLocalClient(owner)) return;
    cvar_t *seq = gi.Cvar_Get(name, "0", 0);
    seq->value += 1.0f;
    seq->integer = (int)seq->value;
}

static bool PA_Owned(const PAWeaponState &st, int idx)
{
    return idx >= 0 && idx < PA_NUM_WEAPONS
           && (st.owned & (1u << idx)) != 0;
}
static void PA_SelectWeapon(PAWeaponState &st, int idx, const char *why)
{
    if (idx < 0 || idx >= PA_NUM_WEAPONS || !pa_defs[idx].ok) return;
    if (!PA_Owned(st, idx)) {
        gi.Printf("PA_Kit: select [%i] %s denied, not in kit (%s)\n",
                  idx, pa_defs[idx].name, why);
        return;
    }
    PA_CancelReload(st, "switch");
    st.cur          = idx;
    st.fireMult     = 0;
    st.chargeStart  = 0;
    PA_InitWeaponAmmo(st, idx);
    gi.Printf("PA_Weapon: select [%i] %s (%s) clip=%i reserve=%i\n",
               idx, pa_defs[idx].name, why, st.clip[idx], st.reserve[idx]);
}
static void PA_CycleWeapon(PAWeaponState &st, const char *type, int dir)
{
    for (int step = 1; step <= PA_NUM_WEAPONS; step++) {
        int idx = (st.cur + dir * step) % PA_NUM_WEAPONS;
        if (idx < 0) idx += PA_NUM_WEAPONS;
        if (!pa_defs[idx].ok || !PA_Owned(st, idx)) continue;
        if (type && !Q_stricmp(type, "grenade")) {
            /* retail slot 2: frag grenades only, class items
               are slot 3 (useweaponslot 3 / item3) */
            if (idx < 20 || idx >= PA_WPN_SATCHEL) continue;
        } else if (type && !Q_stricmp(type, "class")) {
            /* slot 3 class items only; binoculars are slot 4 */
            if (idx < PA_WPN_SATCHEL || idx == PA_WEAPON_BINOCULARS) continue;
        } else if (type && !Q_stricmp(type, "primary")) {
            if (idx >= 20 || !Q_stricmp(pa_defs[idx].type, "pistol")
                || !Q_stricmp(pa_defs[idx].type, "sword")) continue;
        } else if (type && Q_stricmp(pa_defs[idx].type, type)
            && !(type[0] == 'h' && !Q_stricmp(pa_defs[idx].type, "shotgun"))
            && !(!Q_stricmp(type, "grenade")
                 && !Q_stricmp(pa_defs[idx].type, "explosive"))
            && !(type[0] == 'm' && type[1] == 'e' && !Q_stricmp(pa_defs[idx].type, "sword"))) {
            continue;
        }
        PA_SelectWeapon(st, idx, type ? type : "cycle");
        return;
    }
}

/* Start a reload if retail rules allow: reserve ammo, clip not
   full, cantpartialreload guns (Garand) only from empty.
   Duration always comes from the pa_weapons table (authored
   arms reload-anim length / segmented phase sum), for local,
   remote, bot and dedicated alike -- the old renderer cvar
   bridge gave everyone else a flat 2.0s.  Ammo grants at the
   authored clip_fill/clip_add points (PA_TickReload), framed
   reload sounds play at their frame offsets, and the FP
   anim bridge is bumped for the local client only. */
static bool PA_StartReload(PAWeaponState &st, Entity *owner, const char *why)
{
    const PAWeaponDef &d = pa_defs[st.cur];
    const paWeaponEntry_t &w = pa_weapons[st.cur];
    if (!d.ok || d.clipsize <= 0 || st.reloadDone) return false;
    if (st.reserve[st.cur] <= 0 || st.clip[st.cur] >= d.clipsize) return false;
    if (d.cantpartial && st.clip[st.cur] > 0) {
        gi.Printf("PA_Weapon: %s cantpartialreload, clip=%i not empty\n",
                  d.name, st.clip[st.cur]);
        return false;
    }
    int need = d.clipsize - st.clip[st.cur];
    if (need > st.reserve[st.cur]) need = st.reserve[st.cur];
    bool clipEmpty = st.clip[st.cur] <= 0;
    float dur = PA_ReloadTotalDur(st.cur, need, clipEmpty);
    if (dur <= 0.0f) dur = 1.0f; /* grenade/satchel/mine equip */
    PA_StopFireLoop(st, owner, "reload");
    st.reloadStart     = level.time;
    st.reloadDone      = level.time + dur;
    st.reloadWeapon    = st.cur;
    st.reloadNeed      = need;
    st.reloadGranted   = 0;
    st.reloadClipEmpty = clipEmpty;
    st.chargeStart     = 0;
    PA_BuildReloadSounds(st);
    if (PA_IsLocalClient(owner)) {
        cvar_t *rdur = gi.Cvar_Get("pa_vm_reload_dur_active", "0", 0);
        cvar_t *kind = gi.Cvar_Get("pa_vm_reload_kind", "0", 0);
        cvar_t *needC = gi.Cvar_Get("pa_vm_reload_need", "0", 0);
        cvar_t *emptyC = gi.Cvar_Get("pa_vm_reload_empty", "0", 0);
        rdur->value = dur; rdur->integer = (int)dur;
        kind->value = (float)w.reloadKind; kind->integer = w.reloadKind;
        needC->value = (float)need; needC->integer = need;
        emptyC->value = clipEmpty ? 1.0f : 0.0f;
        emptyC->integer = clipEmpty ? 1 : 0;
        PA_BumpLocalSeq(owner, "pa_vm_reload_seq");
    }
    gi.Printf("PA_Weapon: %s reloading (%s) dur=%.2fs need=%i clip=%i reserve=%i sounds=%i\n",
              d.name, why, dur, need, st.clip[st.cur],
              st.reserve[st.cur], st.reloadSoundCount);
    return true;
}

/* Tick an in-progress reload: framed sounds, clip_fill /
   clip_add grants, completion.  Called every think while
   alive; death/switch/spawn cancel instead (PA_CancelReload),
   so nothing here can grant into a fresh respawn. */
static void PA_TickReload(PAWeaponState &st, Entity *owner)
{
    if (!st.reloadDone || st.reloadWeapon != st.cur) return;
    const PAWeaponDef &d = pa_defs[st.cur];
    const paWeaponEntry_t &w = pa_weapons[st.cur];
    while (st.reloadSoundIdx < st.reloadSoundCount
           && level.time >= st.reloadSounds[st.reloadSoundIdx].at) {
        if (owner) {
            owner->Sound(st.reloadSounds[st.reloadSoundIdx].alias,
                         CHAN_WEAPON, 1.0f, 300.0f);
        }
        gi.Printf("PA_Weapon: %s reload sound %s at %.2fs\n", d.name,
                  st.reloadSounds[st.reloadSoundIdx].alias,
                  st.reloadSounds[st.reloadSoundIdx].at - st.reloadStart);
        st.reloadSoundIdx++;
    }
    /* how many rounds should have been granted by now */
    int want = 0;
    if (w.reloadKind == PA_RELOAD_SEGMENTED) {
        /* clip_add frame inside each single segment: Riot
           frame 20 at rate 1.5, Springfield sniper frame 25 */
        float addAt = st.cur == 17 ? 20.0f / 45.0f : 25.0f / 30.0f;
        for (int i = 0; i < st.reloadNeed; i++) {
            float at = st.reloadStart + w.reloadDur
                       + w.reloadSeg * i + addAt;
            if (level.time >= at) want = i + 1;
        }
    } else if (w.reloadKind == PA_RELOAD_REVOLVER) {
        float addAt = st.reloadStart + w.reloadDur
                      + (st.reloadNeed > 3 ? 100.0f / 30.0f
                                           : 35.0f / 30.0f);
        if (level.time >= addAt) want = st.reloadNeed;
    } else {
        float fill = (!st.reloadClipEmpty && w.reloadDur2 > 0)
                         ? w.reloadFill2 : w.reloadFill;
        if (fill <= 0.0f) fill = (st.reloadDone - st.reloadStart) * 0.75f;
        if (level.time >= st.reloadStart + fill) want = st.reloadNeed;
    }
    if (want > st.reloadGranted) {
        int grant = want - st.reloadGranted;
        if (grant > st.reserve[st.cur]) grant = st.reserve[st.cur];
        if (grant > 0) {
            st.clip[st.cur] += grant;
            st.reserve[st.cur] -= grant;
            st.reloadGranted += grant;
            gi.Printf("PA_Weapon: %s reload grant +%i clip=%i reserve=%i\n",
                      d.name, grant, st.clip[st.cur], st.reserve[st.cur]);
        } else {
            st.reloadGranted = want; /* reserve ran dry elsewhere */
        }
    }
    if (level.time >= st.reloadDone) {
        gi.Printf("PA_Weapon: %s reloaded clip=%i reserve=%i\n",
                  d.name, st.clip[st.cur], st.reserve[st.cur]);
        st.reloadDone       = 0;
        st.reloadWeapon     = -1;
        st.reloadNeed       = 0;
        st.reloadGranted    = 0;
        st.reloadSoundCount = 0;
        st.reloadSoundIdx   = 0;
    }
}
/* R key (retail bind r "reload"): Player::PlayerReload forwards
   here on PA maps where no Weapon entity exists. */
bool PA_RequestReload(Player *player)
{
    if (!player || player->IsSpectator() || player->IsDead()
        || player->deadflag != DEAD_NO
        || player->GetActiveWeapon(WEAPON_MAIN)
        || g_gametype->integer == GT_SINGLE_PLAYER
        || !PA_IsPacificMap()) {
        return false;
    }
    PAWeaponState &st = PA_WeapState(player->entnum);
    gi.Printf("PA_Weapon: reload requested cur=%i clip=%i reserve=%i mg=%i reloadDone=%.2f time=%.2f\n",
              st.cur, st.clip[st.cur], st.reserve[st.cur],
              st.mgIndex, st.reloadDone, level.time);
    if (st.mgIndex >= 0) {
        /* Mounted: R reloads the MG, not the hidden sidearm
           (which it used to, silently, while the MG clip sat
           partial until it ran dry mid-burst). */
        if (!st.mgReloadDone && st.mgClipSize > 0
            && st.mgClip < st.mgClipSize) {
            st.mgReloadDone = level.time + 3.0f;
            PA_StopFireLoop(st, player, "MG manual reload");
            if (st.mgReloadSound[0]) {
                player->Sound(st.mgReloadSound, CHAN_WEAPON,
                              1.0f, 300.0f);
            }
            gi.Printf("PA_MG: %s manual reload clip=%i/%i\n",
                      player->client ? player->client->pers.netname : "?",
                      st.mgClip, st.mgClipSize);
            return true;
        }
        return false;
    }
    PA_InitWeaponAmmo(st, st.cur);
    return PA_StartReload(st, player, "manual");
}


/* ---- PA map machine guns (statweapons) ----
   Retail placement: BSP entity model=models/statweapons/
   <gun>_base_<stance>.hag, init classname TurretGunBase +
   spawnturret "<gun>_turret.hag" ... "<stance>"; the turret
   hag (classname TurretGun) authors damage/delay/clip/
   tracer/spread/range, turnspeed/pitchcaps/maxyawoffset
   (ai player), userdistance, viewoffset, fire loop sound.
   .hag is not TIKI, so SpawnArgs fell back to inert Object
   for every map MG on every map: visible (wld bake) but
   unusable, no fire/anim/sound.  Native registry like the
   PA guns: scan spawned base entities once per map, parse
   both hags, mount on +use within userdistance, clamp aim
   to the authored caps, fire BulletAttack from the barrel,
   loop sound start/stop, clip + reload, HUD clip stats.
   Turret mesh rotation/fire anim: the baked wld instance
   is static; renderer draws a dynamic turret at the
   clamped aim for the mounted gun (pa_mg_* bridge) and
   suppresses nothing yet, so rotation reads on the
   dynamic copy.  Mortars (bug 21, retail): fixed
   TurretMortarBase + carryable Packed mortar (pickup on
   +use, secondary fire places the PortableTurret, +use
   mounts, projectile shells clip 1 / ammoclips 30) share
   this registry as kind 1/2.  Gun aim lags the view at
   authored turnspeed/pitchspeed (bug 22 manoeuvre). */
struct PAMg {
    Vector       origin;
    float        yaw;
    PAWeaponDef  def;
    float        yawCap;     /* maxyawoffset player value */
    float        pitchUp;    /* pitchcaps[0] (negative) */
    float        pitchDown;  /* pitchcaps[1] */
    float        userDist;
    float        viewOff[3];
    int          stance;     /* 0 stand 1 crouch 2 prone */
    int          userEnt;    /* entnum or -1 */
    int          clip;
    int          kind;      /* 0 bullet MG, 1 mortar, 2 carryable */
    int          carryKind; /* kind2: placed kind (0 bullet/heavy, 1 mortar) */
    int          reserve;   /* mortar shells in reserve */
    float        turnSpeed; /* authored turnspeed deg/s */
    float        pitchSpeed;
    float        gunYaw;    /* actual gun aim (lags view) */
    float        gunPitch;
    float        lastTick;
    bool         placed;    /* player-placed (carryable) mortar */
    char         base[96];
    char         turret[96];
};
static PAMg pa_mgs[64];
static int  pa_mgCount = 0;
static char pa_mgMap[64] = "";

static float PA_HagKeyFloat(const char *text, const char *key,
                            float fallback, int which)
{
    const char *p = text;
    while ((p = strstr(p, key)) != NULL) {
        /* word-ish match at line start (after tabs) */
        const char *q = p + strlen(key);
        if (*q == ' ' || *q == '\t') {
            float a = fallback, b = fallback;
            while (*q == ' ' || *q == '\t' || *q == '"') q++;
            int got = sscanf(q, "%f %f", &a, &b);
            if (got >= 1) {
                return (which && got > 1) ? b : a;
            }
        }
        p += strlen(key);
    }
    return fallback;
}
static void PA_ScanMachineGuns()
{
    if (!Q_stricmp(pa_mgMap, level.mapname.c_str())) {
        return;
    }
    Q_strncpyz(pa_mgMap, level.mapname.c_str(), sizeof(pa_mgMap));
    pa_mgCount = 0;
    for (int i = 0; i < globals.num_entities && pa_mgCount < 64; i++) {
        gentity_t *e = &g_entities[i];
        if (!e->inuse || !e->entity) continue;
        const char *model = e->entity->model.c_str();
        if (!model || !strstr(model, "statweapons/")) {
            continue;
        }
        bool isCarry = strstr(model, "_carryable") != NULL;
        /* PortableTurret hags: *_placed.hag and the MP Lewis
           *_placed_mp.hag (the _base/_setup companions carry
           no stats and must not register) */
        bool isPlaced = strstr(model, "_placed.hag") != NULL
                        || strstr(model, "_placed_mp.hag") != NULL;
        if (!isCarry && !isPlaced && !strstr(model, "_base")) {
            continue;
        }
        char *buf = NULL;
        if (gi.FS_ReadFile(model, (void **)&buf, qtrue) == -1 || !buf) {
            continue;
        }
        char turret[96] = "", stance[16] = "stand";
        const char *sp = strstr(buf, "spawnturret");
        if (sp) {
            /* spawnturret "path" "turret0" "tag" "stance" */
            const char *q = sp;
            char tok[4][96] = {{0}};
            int nt = 0;
            while (*q && *q != '\n' && nt < 4) {
                if (*q == '"') {
                    q++;
                    int t = 0;
                    while (*q && *q != '"' && t < 95) tok[nt][t++] = *q++;
                    tok[nt][t] = 0;
                    nt++;
                }
                q++;
            }
            Q_strncpyz(turret, tok[0], sizeof(turret));
            if (nt > 3 && tok[3][0]) {
                Q_strncpyz(stance, tok[3], sizeof(stance));
            }
        }
        if (isPlaced) {
            Q_strncpyz(turret, model, sizeof(turret));
        } else if (isCarry) {
            const char *tt = strstr(buf, "turrettik");
            if (tt) {
                const char *q1 = strchr(tt, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                if (q1 && q2 && q2 - q1 < 96) {
                    memcpy(turret, q1 + 1, q2 - q1 - 1);
                    turret[q2 - q1 - 1] = 0;
                }
            }
        }
        gi.FS_FreeFile(buf);
        if (!turret[0]) continue;
        PAMg &mg = pa_mgs[pa_mgCount];
        memset(&mg, 0, sizeof(mg));
        memset(&pa_rank, 0, sizeof(pa_rank));
        mg.def.bulletcount = 1;
        mg.def.knockback   = 25.0f;
        mg.def.moveSpeed   = 1.0f;
        mg.def.crosshair   = 1; /* turret default; authored 0 wins */
        PA_ParseHagFile(turret, &mg.def, 0);
        bool isMortar = !Q_stricmp(mg.def.firetype, "projectile")
                        && mg.def.proj.path[0];
        /* Boys .55 AT rifle: firetype heavy, dm bulletdamage
           300 / firedelay 1.0 authored, ATround projectile
           speed 6000 (near-hitscan) -- run it as a bullet
           turret on the dm stats instead of dropping it. */
        bool isHeavy = !Q_stricmp(mg.def.firetype, "heavy");
        if ((!isMortar && !isHeavy
             && Q_stricmp(mg.def.firetype, "bullet"))
            || mg.def.delay <= 0
            || (!isMortar && mg.def.damage <= 0)) {
            continue; /* AA/howitzer: not modelled */
        }
        mg.kind = isCarry ? 2 : isMortar ? 1 : 0;
        mg.carryKind = isMortar ? 1 : 0;
        if (isMortar) {
            /* mortarprojectile.tik + mortar_pop explosion */
            pa_projTarget = &mg.def.proj;
            PA_ParseHagFile(mg.def.proj.path, &mg.def, 0);
            if (mg.def.proj.explosionModel[0]) {
                pa_rank.explDamage = 0;
                pa_rank.explRadius = 0;
                pa_parseInitOnly = true;
                PA_ParseHagFile(mg.def.proj.explosionModel,
                                &mg.def, 0);
                pa_parseInitOnly = false;
            }
            pa_projTarget = NULL;
            mg.def.proj.ok = mg.def.proj.speed > 0;
            mg.reserve = mg.def.ammoClips > 0 ? mg.def.ammoClips : 30;
        } else if (mg.def.ammoClips > 0) {
            /* authored spare clips (Lewis 7, Boys 3): reserve
               rounds for the reload refill below */
            mg.reserve = mg.def.ammoClips
                         * (mg.def.clipsize > 0 ? mg.def.clipsize : 0);
        }
        char *tbuf = NULL;
        mg.yawCap    = 135.0f;
        mg.pitchUp   = -30.0f;
        mg.pitchDown = 30.0f;
        mg.userDist  = 55.0f;
        mg.viewOff[0] = -40.0f;
        mg.viewOff[2] = 17.3f;
        if (gi.FS_ReadFile(turret, (void **)&tbuf, qtrue) != -1 && tbuf) {
            mg.yawCap    = PA_HagKeyFloat(tbuf, "maxyawoffset", 135, 1);
            mg.pitchUp   = PA_HagKeyFloat(tbuf, "pitchcaps", -30, 0);
            mg.pitchDown = PA_HagKeyFloat(tbuf, "pitchcaps", 30, 1);
            mg.userDist  = PA_HagKeyFloat(tbuf, "userdistance", 55, 0);
            if (mg.userDist <= 0) mg.userDist = 55.0f;
            mg.turnSpeed = PA_HagKeyFloat(tbuf, "turnspeed", 200, 0);
            mg.pitchSpeed = PA_HagKeyFloat(tbuf, "pitchspeed",
                                           mg.turnSpeed, 0);
            const char *vo = Q_stristr(tbuf, "viewoffset");
            if (vo) {
                vo += strlen("viewoffset");
                while (*vo == ' ' || *vo == '\t') vo++;
                sscanf(vo, "\"%f %f %f\"",
                       &mg.viewOff[0], &mg.viewOff[1], &mg.viewOff[2]);
            }
            gi.FS_FreeFile(tbuf);
        }
        mg.origin  = e->entity->origin;
        mg.yaw     = e->entity->angles[1];
        mg.stance  = !Q_stricmp(stance, "crouch") ? 1
                     : !Q_stricmp(stance, "prone") ? 2 : 0;
        mg.userEnt = -1;
        mg.clip    = mg.def.clipsize > 0 ? mg.def.clipsize : 200;
        mg.gunYaw  = mg.yaw;
        mg.gunPitch = mg.kind == 1 ? -54.5f : 0.0f;
        Q_strncpyz(mg.base, model, sizeof(mg.base));
        Q_strncpyz(mg.turret, turret, sizeof(mg.turret));
        gi.Printf("PA_MG[%i] kind=%i %s base=%s turret=%s at "
                  "(%.0f %.0f %.0f) yaw=%.0f stance=%i dmg=%.0f "
                  "delay=%.3f clip=%i reserve=%i yawCap=%.0f "
                  "pitch=%.0f..%.0f turn=%.0f/%.0f userDist=%.0f "
                  "viewOff=%.0f %.0f %.0f snd=%s proj=%s\n",
                  pa_mgCount, mg.kind, mg.def.name, mg.base,
                  mg.turret, mg.origin.x, mg.origin.y, mg.origin.z,
                  mg.yaw, mg.stance, mg.def.damage, mg.def.delay,
                  mg.clip, mg.reserve, mg.yawCap, mg.pitchUp,
                  mg.pitchDown, mg.turnSpeed, mg.pitchSpeed,
                  mg.userDist, mg.viewOff[0], mg.viewOff[1],
                  mg.viewOff[2], mg.def.sound, mg.def.proj.path);
        pa_mgCount++;
    }
    gi.Printf("PA_MG: %i usable machine guns on %s\n",
              pa_mgCount, pa_mgMap);
}
static float PA_WrapAngle(float a)
{
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}
struct PAExplosive;
static PAExplosive *PA_SpawnExplosive(Entity *owner, int weaponIdx,
    const PAProjDef &pr, Vector pos, Vector vel, float fuse,
    bool mine, bool touchExplode = false, const char *label = NULL,
    bool ammobox = false);
/* Returns true while mounted (gun fire suppressed). */
static float pa_mgTestFireUntil;
static bool PA_TickMachineGun(Player *player, PAWeaponState &pw,
                              int buttons, int newButtons)
{
    PA_ScanMachineGuns();
    if (pw.mgIndex >= 0) {
        PAMg &mg = pa_mgs[pw.mgIndex];
        if ((newButtons & BUTTON_USE) || player->IsDead()) {
            gi.Printf("PA_MG: %s dismount %s clip=%i\n",
                      player->client ? player->client->pers.netname : "?",
                      mg.def.name, mg.clip);
            PA_StopFireLoop(pw, player, "dismount");
            mg.userEnt = -1;
            pw.mgIndex = -1;
            pw.mgReloadDone = 0;
            return false;
        }
        /* lock to the mount: authored viewoffset x is the
           camera setback from the turret pivot */
        float yr = mg.yaw * (float)M_PI / 180.0f;
        Vector fwd(cosf(yr), sinf(yr), 0);
        float back = mg.viewOff[0] < 0 ? -mg.viewOff[0] : 40.0f;
        player->setOrigin(mg.origin - fwd * (back * 0.55f));
        player->velocity = vec_zero;
        if (player->client) {
            player->client->ps.velocity[0] = 0;
            player->client->ps.velocity[1] = 0;
            player->client->ps.velocity[2] = 0;
            player->client->ps.pm_flags |= PMF_TURRET | PMF_NO_PREDICTION;
            player->client->ps.stats[STAT_CLIPAMMO] = mg.clip;
            player->client->ps.stats[STAT_MAXCLIPAMMO] =
                mg.def.clipsize > 0 ? mg.def.clipsize : 200;
            player->client->ps.stats[STAT_AMMO] = mg.reserve;
        }
        pw.mgClip     = mg.clip;
        pw.mgClipSize = mg.def.clipsize > 0 ? mg.def.clipsize : 200;
        Q_strncpyz(pw.mgReloadSound, mg.def.reloadSound,
                   sizeof(pw.mgReloadSound));
        /* clamp aim to authored caps */
        {
            Vector va = player->GetVAngles();
            float rel = PA_WrapAngle(va[1] - mg.yaw);
            if (rel > mg.yawCap) rel = mg.yawCap;
            if (rel < -mg.yawCap) rel = -mg.yawCap;
            va[1] = mg.yaw + rel;
            if (mg.kind == 1) {
                /* pitchcaps -64..-45 are barrel elevation;
                   the gunner looks forward (viewOffset) and
                   view pitch trims elevation around the
                   authored barrelpitchoffset -54.5 */
                if (va[0] < -20.0f) va[0] = -20.0f;
                if (va[0] > 20.0f) va[0] = 20.0f;
            } else {
                if (va[0] < mg.pitchUp) va[0] = mg.pitchUp;
                if (va[0] > mg.pitchDown) va[0] = mg.pitchDown;
            }
            if (va[0] != player->GetVAngles()[0]
                || PA_WrapAngle(va[1] - player->GetVAngles()[1]) != 0) {
                player->SetViewAngles(va);
            }
        }
        /* gun manoeuvre: actual aim lags the view at the
           authored turnspeed/pitchspeed (retail laggedmotion);
           fire + renderer use gun aim, not view aim */
        {
            float dt = mg.lastTick > 0
                           ? level.time - mg.lastTick : 0.0f;
            Vector va = player->GetVAngles();
            float dy = PA_WrapAngle(va[1] - mg.gunYaw);
            float targetPitch = va[0];
            if (mg.kind == 1) {
                targetPitch = -54.5f + va[0];
                if (targetPitch < mg.pitchUp) {
                    targetPitch = mg.pitchUp;
                }
                if (targetPitch > mg.pitchDown) {
                    targetPitch = mg.pitchDown;
                }
            }
            float dp = targetPitch - mg.gunPitch;
            float maxY = (mg.turnSpeed > 0 ? mg.turnSpeed : 200.0f) * dt;
            float maxP = (mg.pitchSpeed > 0 ? mg.pitchSpeed : 100.0f) * dt;
            if (dy > maxY) dy = maxY;
            if (dy < -maxY) dy = -maxY;
            if (dp > maxP) dp = maxP;
            if (dp < -maxP) dp = -maxP;
            mg.gunYaw = PA_WrapAngle(mg.gunYaw + dy);
            mg.gunPitch += dp;
            mg.lastTick = level.time;
        }
        if (pw.mgReloadDone && level.time >= pw.mgReloadDone) {
            pw.mgReloadDone = 0;
            if (mg.kind == 1) {
                if (mg.reserve > 0) { mg.reserve--; mg.clip = 1; }
            } else if (mg.def.ammoClips > 0) {
                int want = mg.def.clipsize > 0 ? mg.def.clipsize : 200;
                if (want > mg.reserve) want = mg.reserve;
                mg.clip = want;
                mg.reserve -= want;
            } else {
                mg.clip = mg.def.clipsize > 0 ? mg.def.clipsize : 200;
            }
            gi.Printf("PA_MG: %s reloaded clip=%i reserve=%i\n",
                      mg.def.name, mg.clip, mg.reserve);
        }
        if (mg.def.fireAdd != 0) {
            float dt2 = level.frametime;
            if (level.time - pw.lastShotTime
                > mg.def.fireTimeCap) {
                pw.fireMult = 0;
            } else {
                pw.fireMult -= dt2 * mg.def.fireFalloff;
                if (pw.fireMult < 0) pw.fireMult = 0;
            }
        }
        bool wantFire = (buttons & BUTTON_ATTACKLEFT) != 0
                        && !pw.mgReloadDone;
        if (level.time < pa_mgTestFireUntil) {
            wantFire = !pw.mgReloadDone;
        }
        if (pw.fireLoopWeapon == -2 && !wantFire) {
            PA_StopFireLoop(pw, player, "MG release");
        }
        if (wantFire && level.time >= pw.nextFire) {
            if (mg.clip > 0) {
                Vector f, r, u;
                pw.nextFire = level.time + mg.def.delay;
                mg.clip--;
                { Vector va2(mg.gunPitch, mg.gunYaw, 0);
                  va2.AngleVectors(&f, &r, &u); }
                Vector barrel = mg.origin + f * 36.0f
                                + Vector(0, 0, 48.0f + mg.viewOff[2]);
                if (mg.kind == 1) {
                    /* mortar shell: chargespeed auto-manipulates
                       minspeed..speed with elevation (steeper =
                       slower/shorter); explodeontouch, life 20 */
                    float frac = mg.pitchUp != mg.pitchDown
                        ? (mg.gunPitch - mg.pitchDown)
                              / (mg.pitchUp - mg.pitchDown) : 0.5f;
                    if (frac < 0) frac = 0;
                    if (frac > 1) frac = 1;
                    float speed = mg.def.proj.speed
                        - (mg.def.proj.speed - mg.def.proj.minspeed)
                              * frac;
                    PAExplosive *ex = PA_SpawnExplosive(
                        player, 23, mg.def.proj,
                        barrel + f * 12.0f, f * speed,
                        mg.def.proj.life > 0 ? mg.def.proj.life : 20.0f,
                        false, true, mg.def.name);
                    pw.fireUntil = level.time + 0.367f;
                    pw.lastShotTime = level.time;
                    if (mg.def.sound[0]) {
                        player->Sound(mg.def.sound, CHAN_WEAPON,
                                      1.0f, 900.0f);
                    }
                    gi.Printf("PA_Mortar: %s fire %s pitch=%.0f "
                              "yaw=%.0f speed=%.0f clip=%i "
                              "reserve=%i shell=%p\n",
                              player->client
                                  ? player->client->pers.netname : "?",
                              mg.def.name, mg.gunPitch, mg.gunYaw,
                              speed, mg.clip, mg.reserve, (void *)ex);
                    if (mg.clip == 0 && mg.reserve > 0) {
                        pw.mgReloadDone = level.time + mg.def.delay;
                        if (mg.def.reloadSound[0]) {
                            player->Sound(mg.def.reloadSound,
                                          CHAN_WEAPON, 1.0f, 300.0f);
                        }
                    }
                } else {
                /* authored firespreadmult bloom (was flat
                   spread forever on a held MG trigger) */
                float spread = (mg.def.spreadMax > 0
                                    ? mg.def.spreadMax
                                    : mg.def.spread)
                               * (1.0f + pw.fireMult);
                pw.fireMult += mg.def.fireAdd;
                if (mg.def.fireCap > 0
                    && pw.fireMult > mg.def.fireCap) {
                    pw.fireMult = mg.def.fireCap;
                }
                float dealt = BulletAttack(
                    barrel, barrel, f, r, u,
                    mg.def.range > 0 ? mg.def.range : 4000.0f,
                    mg.def.damage, mg.def.bulletLarge,
                    mg.def.knockback, 0, MOD_BULLET,
                    Vector(spread, spread, 0), 1, player,
                    mg.def.tracerfreq, &pw.tracerCount,
                    0, 0, NULL, 0);
                pw.fireUntil = level.time + 0.367f;
                pw.lastShotTime = level.time;
                if (mg.def.sound[0] && PA_IsLoopSound(mg.def)) {
                    if (pw.fireLoopWeapon != -2) {
                        PA_StartFireLoop(pw, player, -2, mg.def,
                                         600.0f);
                        gi.Printf("PA_MG: fire loop start %s %s\n",
                                  mg.def.name, mg.def.sound);
                    }
                } else if (mg.def.sound[0]) {
                    player->Sound(mg.def.sound, CHAN_WEAPON,
                                  1.0f, 600.0f);
                }
                gi.Printf("PA_MG: %s fire %s dealt=%.0f clip=%i\n",
                          player->client
                              ? player->client->pers.netname : "?",
                          mg.def.name, dealt, mg.clip);
                if (mg.clip == 0) {
                    pw.mgReloadDone = level.time + 3.0f;
                    if (mg.def.reloadSound[0]) {
                        player->Sound(mg.def.reloadSound, CHAN_WEAPON,
                                      1.0f, 300.0f);
                    }
                    gi.Printf("PA_MG: %s empty, reloading\n",
                              mg.def.name);
                }
                } /* bullet MG */
            } else if (!pw.mgReloadDone) {
                pw.mgReloadDone = level.time + 3.0f;
                pw.nextFire = level.time + 0.3f;
            }
        }
        /* renderer bridge: dynamic turret aim + hide FP gun */
        if (PA_IsLocalClient(player)) {
            struct { const char *name; float v; } mv[] = {
                {"pa_mg_on", 1.0f},
                {"pa_mg_show", 1.0f},
                {"pa_mg_yaw", mg.gunYaw},
                {"pa_mg_pitch", mg.gunPitch},
                {"pa_mg_kind", (float)mg.kind},
                {"pa_mg_x", mg.origin.x},
                {"pa_mg_y", mg.origin.y},
                {"pa_mg_z", mg.origin.z},
                {"pa_mg_firing", level.time < pw.fireUntil ? 1.0f : 0.0f},
            };
            for (size_t vi = 0; vi < sizeof(mv) / sizeof(mv[0]); vi++) {
                cvar_t *c = gi.Cvar_Get(mv[vi].name, "0", 0);
                c->value = mv[vi].v;
                c->integer = (int)mv[vi].v;
            }
            cvar_t *tc = gi.Cvar_Get("pa_mg_turret", "", 0);
            if (Q_stricmp(tc->string, mg.turret)) {
                gi.cvar_set("pa_mg_turret", mg.turret);
            }
        }
        if (level.time < pw.fireUntil) {
            player->edict->s.eFlags |= EF_PA_FIRING;
        } else {
            player->edict->s.eFlags &= ~EF_PA_FIRING;
        }
        return true;
    }
    if (PA_IsLocalClient(player)) {
        cvar_t *c = gi.Cvar_Get("pa_mg_on", "0", 0);
        if (c->integer) { c->value = 0; c->integer = 0; }
        /* player-placed mortar has no baked instance:
           keep its dynamic mesh drawn while unmounted */
        for (int mi = 0; mi < pa_mgCount; mi++) {
            PAMg &pm = pa_mgs[mi];
            if (pm.kind == 1 && pm.placed && pm.userEnt == -1) {
                struct { const char *name; float v; } mv[] = {
                    {"pa_mg_show", 1.0f},
                    {"pa_mg_yaw", pm.gunYaw},
                    {"pa_mg_pitch", pm.gunPitch},
                    {"pa_mg_kind", (float)pm.kind},
                    {"pa_mg_x", pm.origin.x},
                    {"pa_mg_y", pm.origin.y},
                    {"pa_mg_z", pm.origin.z},
                    {"pa_mg_firing", 0.0f},
                };
                for (size_t vi = 0;
                     vi < sizeof(mv) / sizeof(mv[0]); vi++) {
                    cvar_t *cc = gi.Cvar_Get(mv[vi].name, "0", 0);
                    cc->value = mv[vi].v;
                    cc->integer = (int)mv[vi].v;
                }
                cvar_t *tc = gi.Cvar_Get("pa_mg_turret", "", 0);
                if (Q_stricmp(tc->string, pm.turret)) {
                    gi.cvar_set("pa_mg_turret", pm.turret);
                }
                break;
            }
        }
    }
    /* dev hook (pa_weapon precedent): pa_mg_test teleports
       the local player behind MG[0] and mounts it, for
       headless verify of mount/fire/anim/sound */
    if (PA_IsLocalClient(player) && pa_mgCount > 0) {
        cvar_t *tc = gi.Cvar_Get("pa_mg_test", "0", 0);
        if (tc->integer) {
            tc->value = 0;
            tc->integer = 0;
            int mi = 0;
            for (int i = 0; i < pa_mgCount; i++) {
                if (pa_mgs[i].kind == 0) { mi = i; break; }
            }
            PAMg &mg0 = pa_mgs[mi];
            float yr = mg0.yaw * (float)M_PI / 180.0f;
            Vector behind = mg0.origin
                - Vector(cosf(yr), sinf(yr), 0) * 30.0f;
            player->setOrigin(behind);
            pa_mgTestFireUntil = level.time + 2.0f;
            gi.Printf("PA_MG: test teleport to %s at "
                      "(%.0f %.0f %.0f)\n", mg0.def.name,
                      behind.x, behind.y, behind.z);
            newButtons |= BUTTON_USE;
        }
    }
    /* carried packed mortar: secondary fire places it
       (retail CarryableTurret secondary placeturret) */
    if (pw.carryMortar >= 0 && pw.carryMortar < pa_mgCount
        && (newButtons & BUTTON_ATTACKRIGHT)) {
        PAMg &mg = pa_mgs[pw.carryMortar];
        Vector va = player->GetVAngles();
        float yr = va[1] * (float)M_PI / 180.0f;
        Vector at = player->origin
                    + Vector(cosf(yr), sinf(yr), 0) * 48.0f;
        trace_t dn = G_Trace(at + Vector(0, 0, 64), vec_zero,
                             vec_zero, at - Vector(0, 0, 256),
                             player, MASK_PLAYERSOLID, false,
                             "PA mortar place");
        if (dn.fraction < 1.0f) at = dn.endpos;
        mg.origin = at;
        mg.yaw = mg.gunYaw = va[1];
        /* placed kind is the turret's own (mortar vs Lewis/
           Boys bullet turret), not always mortar */
        mg.kind = mg.carryKind;
        mg.gunPitch = mg.kind == 1 ? -54.5f : 0.0f;
        mg.placed = true;
        mg.userEnt = -1;
        pw.carryMortar = -1;
        player->Sound("30cal_setup", CHAN_WEAPON, 1.0f, 300.0f);
        gi.Printf("PA_Carryable: %s placed %s at (%.0f %.0f %.0f) "
                  "yaw=%.0f clip=%i reserve=%i (+use to mount)\n",
                  player->client ? player->client->pers.netname : "?",
                  mg.def.name, at.x, at.y, at.z, mg.yaw, mg.clip,
                  mg.reserve);
        return true; /* consume the bash frame */
    }
    if (PA_IsLocalClient(player) && pa_mgCount > 0) {
        cvar_t *tc = gi.Cvar_Get("pa_mortar_test", "0", 0);
        if (tc->integer) {
            tc->value = 0;
            tc->integer = 0;
            int mi = -1;
            for (int i = 0; i < pa_mgCount; i++) {
                if (pa_mgs[i].kind == 2) { mi = i; break; }
            }
            if (mi < 0) {
                for (int i = 0; i < pa_mgCount; i++) {
                    if (pa_mgs[i].kind == 1) { mi = i; break; }
                }
            }
            if (mi >= 0) {
                PAMg &mm = pa_mgs[mi];
                float yr = mm.yaw * (float)M_PI / 180.0f;
                player->setOrigin(mm.origin
                    - Vector(cosf(yr), sinf(yr), 0) * 30.0f);
                pa_mgTestFireUntil = level.time + 8.0f;
                gi.Printf("PA_Mortar: test teleport to kind=%i %s\n",
                          mm.kind, mm.def.name);
                newButtons |= BUTTON_USE;
            } else {
                gi.Printf("PA_Mortar: test, no mortar on map\n");
            }
        }
    }
    if (!(newButtons & BUTTON_USE)) {
        return false;
    }
    int best = -1;
    float bestDist = 1e9f;
    for (int i = 0; i < pa_mgCount; i++) {
        PAMg &mg = pa_mgs[i];
        if (mg.userEnt >= 0) continue;
        float dist = (mg.origin - player->origin).length();
        if (dist < mg.userDist + 32.0f && dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    if (best < 0) {
        return false;
    }
    PAMg &mg = pa_mgs[best];
    if (mg.kind == 2) {
        if (pw.carryMortar >= 0) {
            gi.Printf("PA_Mortar: %s already carrying a mortar\n",
                      player->client ? player->client->pers.netname
                                     : "?");
            return false;
        }
        pw.carryMortar = best;
        mg.userEnt = -2; /* taken; baked mesh remains (known) */
        player->Sound("bazooka_snd_pickup", CHAN_WEAPON, 1.0f,
                      300.0f);
        gi.Printf("PA_Carryable: %s picked up packed %s "
                  "(secondary fire places it)\n",
                  player->client ? player->client->pers.netname : "?",
                  mg.def.name);
        return true;
    }
    mg.userEnt = player->entnum;
    mg.lastTick = level.time;
    pw.mgIndex = best;
    pw.mgReloadDone = 0;
    PA_StopFireLoop(pw, player, "mount MG");
    pw.fireMult = 0;
    PA_CancelReload(pw, "mount MG");
    player->SetViewAngles(Vector(
        mg.kind == 1 ? 0.0f : mg.gunPitch, mg.gunYaw, 0));
    gi.Printf("PA_MG: %s mount kind=%i %s dist=%.0f clip=%i "
              "reserve=%i stance=%i gunYaw=%.0f gunPitch=%.0f\n",
              player->client ? player->client->pers.netname : "?",
              mg.kind, mg.def.name, bestDist, mg.clip, mg.reserve,
              mg.stance, mg.gunYaw, mg.gunPitch);
    return true;
}

/* Bot MG use (playerbot.cpp): nearest unoccupied map MG
   (kind 0; mortars excluded) + whether this ent is mounted.
   Mount/dismount/fire stay in PA_TickMachineGun via the same
   BUTTON_USE edge a human presses. */
bool PA_BotMgInfo(int entnum, const Vector& from, Vector *origin,
                  float *dist, float *yaw, bool *mounted)
{
    PA_ScanMachineGuns();
    *mounted = entnum >= 0 && entnum < 64 && pa_weap[entnum].initAll
               && pa_weap[entnum].mgIndex >= 0;
    *dist = 1e9f;
    for (int i = 0; i < pa_mgCount; i++) {
        PAMg &mg = pa_mgs[i];
        if (mg.kind != 0 || mg.userEnt >= 0) continue;
        float d = (mg.origin - from).length();
        if (d < *dist) {
            *dist = d;
            *origin = mg.origin;
            *yaw = mg.yaw;
        }
    }
    return *dist < 1e8f;
}

/* ---- PA grenades / satchel / landmines ----
   Retail behaviour mirrored from the data + AA Weapon/
   Projectile semantics: hold attack to charge (pin pull),
   release to throw; charge_fraction = charge/maxCharge once
   past minCharge, speed lerps minspeed->speed, fuse life is
   dmlife*(1-fraction) floored at minlife, holding past
   cookTime explodes in hand.  Primary adds the authored
   addvelocity arc, secondary is the straight throw.  The
   thrown body is a real Projectile entity (MOVETYPE_BOUNCE,
   authored gravity/size/bounce sounds, hitdamage on touch);
   it has no .tik model (the .hag/.gr2 projectile mesh is not
   drawn yet), so it is invisible in flight -- the explosion
   .tik FX/damage at fuse end is the visible part.  Landmines
   place at the authored maxRange, arm after the retail
   script's 1.2s, trigger on a non-owner stepping within
   40 units (script noose floor), and do the script's
   landminedamage 100/150.  Live explosives are ticked from
   the PA player-think block once per frame. */
static int PA_RestockPlayer(Player *player, const char *why);
struct PAExplosive {
    Projectile *ent;
    int         ownerNum;
    int         weaponIdx;
    bool        mine;
    bool        ammobox; /* thrown ammo box: pickup, no blast */
    bool        spotted; /* engineer mine-spotting announced */
    bool        hidden;  /* mine buried (landmine.scr hide_mine) */
    int         stepper; /* mine: entnum caught in the noose, -1 */
    float       noose;   /* mine: step-off distance that detonates */
    float       stepperDefuseDone; /* stepped-on defuse channel */
    bool        armLogged;
    float       explodeTime; /* fuse end; 0 for mines */
    float       armTime;     /* mines: armed from here */
    float       born;
    float       peakZ;
    bool        settled; /* satchel: mp_scharge settle gate */
    float       settleCheckAt;
    Vector      settlePos;
    Vector      startPos;
    PAProjDef   proj;   /* own copy (mortar shell) */
    char        label[64];
};
static PAExplosive pa_explosives[64];
static float       pa_explosivesTicked = -1;

static PAExplosive *PA_NewExplosiveSlot()
{
    for (int i = 0; i < 64; i++) {
        if (!pa_explosives[i].ent) return &pa_explosives[i];
    }
    return NULL;
}
static int PA_MeansOfDeath(const char *name)
{
    if (!Q_stricmp(name, "grenade")) return MOD_GRENADE;
    if (!Q_stricmp(name, "satchel")) return MOD_GRENADE;
    if (!Q_stricmp(name, "landmine")) return MOD_LANDMINE;
    if (!Q_stricmp(name, "bullet")) return MOD_BULLET;
    if (!Q_stricmp(name, "shotgun")) return MOD_SHOTGUN;
    if (!Q_stricmp(name, "bash")) return MOD_BASH;
    if (!Q_stricmp(name, "rocket")) return MOD_ROCKET;
    return MOD_EXPLOSION;
}
static void PA_Detonate(PAExplosive *ex, const char *why)
{
    if (!ex || !ex->ent) return;
    Projectile        *ent   = ex->ent;
    const PAProjDef   &pr    = ex->proj;
    Vector             pos   = ent->origin;
    Entity            *owner = G_GetEntity(ex->ownerNum);
    if (!owner) owner = world;
    ex->ent = NULL;
    gi.Printf("PA_Explosive: %s detonate (%s) at (%.0f %.0f %.0f) "
              "age=%.2f peakZ=%.0f owner=%i\n",
              ex->label, why, pos.x, pos.y, pos.z, level.time - ex->born,
              ex->peakZ, ex->ownerNum);
    if (ex->mine) {
        /* global/landmine.scr: landminedamage self 100 150 */
        ent->Sound("landmine_explode", CHAN_WEAPON, 1.0f, 600.0f);
        RadiusDamage(pos, ent, owner, 100.0f, NULL, MOD_LANDMINE, 150.0f);
        ExplosionAttack(pos, owner, "models/fx/landmine_explode.tik",
                        Vector(0, 0, 1), NULL, 1.0f, NULL, false);
    } else if (pr.explosionModel[0]) {
        /* authored explosion .tik: FX + dm radiusdamage/radius */
        ExplosionAttack(pos, owner, pr.explosionModel, Vector(0, 0, 1),
                        NULL, 1.0f, NULL, false);
        if (pr.explDamage <= 0) {
            gi.Printf("PA_Explosive: %s explosion has no radiusdamage "
                       "(authored harmless)\n", ex->label);
        }
    }
    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *e = &g_entities[i];
        if (e->inuse && e->client && e->entity
            && e->entity->IsSubclassOfPlayer()) {
            gi.Printf("PA_Explosive:   %s health=%.0f dead=%i\n",
                       e->client->pers.netname, e->entity->health,
                       (int)(e->entity->deadflag != DEAD_NO));
        }
    }
    ent->setSolidType(SOLID_NOT);
    ent->setMoveType(MOVETYPE_NONE);
    ent->PostEvent(EV_Remove, level.frametime);
}
static void PA_TickExplosives()
{
    if (pa_explosivesTicked == level.time) return;
    if (level.time < pa_explosivesTicked) {
        /* map restart in the same game .so: entity pointers
           are dangling, drop slots without dereferencing */
        for (int i = 0; i < 64; i++) pa_explosives[i].ent = NULL;
        pa_mgMap[0] = 0; /* force MG rescan (userEnt/clip) */
    }
    pa_explosivesTicked = level.time;
    for (int i = 0; i < 64; i++) {
        PAExplosive *ex = &pa_explosives[i];
        if (!ex->ent) continue;
        if (ex->ent->deadflag != DEAD_NO) {
            /* touch-exploded itself (mortar shell) */
            gi.Printf("PA_Explosive: %s touch detonation at "
                      "(%.0f %.0f %.0f) age=%.2f peakZ=%.0f\n",
                      ex->label, ex->ent->origin.x,
                      ex->ent->origin.y, ex->ent->origin.z,
                      level.time - ex->born, ex->peakZ);
            ex->ent = NULL;
            continue;
        }
        if (ex->ent->origin.z > ex->peakZ) ex->peakZ = ex->ent->origin.z;
        if (ex->ammobox) {
            /* AmmoEntity pickup: a teammate running over the
               box restocks (dm_cornucopiaAmmo/dm_fullRestockAmmo
               in PA_RestockPlayer).  Pickup radius 48 is a
               flagged default (no authored radius in the .hag);
               the thrower may pick it back up after 0.5s.
               Expires at the projectile dmlife (3.0) with no
               explosion -- the .hag explosionmodel is the
               AmmoEntity blast-on-damage, not a fuse. */
            bool picked = false;
            if (level.time - ex->born > 0.5f) {
                Entity *ownerEnt = G_GetEntity(ex->ownerNum);
                int ownerTeam = ownerEnt && ownerEnt->IsSubclassOfPlayer()
                    ? (int)static_cast<Player *>(ownerEnt)->GetTeam() : -1;
                for (int c = 0; c < game.maxclients && !picked; c++) {
                    gentity_t *e = &g_entities[c];
                    if (!e->inuse || !e->client || !e->entity
                        || !e->entity->IsSubclassOfPlayer()
                        || e->entity->deadflag != DEAD_NO) continue;
                    Player *pl = static_cast<Player *>(e->entity);
                    if (pl->IsSpectator()
                        || PA_WeapState(c).incapacitated) continue;
                    if ((g_gametype->integer == GT_TEAM
                         || g_gametype->integer == GT_LIBERATION)
                        && ownerTeam >= 0
                        && (int)pl->GetTeam() != ownerTeam) continue;
                    Vector d = pl->origin - ex->ent->origin;
                    if (fabs(d.z) < 64.0f
                        && d.x * d.x + d.y * d.y < 48.0f * 48.0f
                        && PA_RestockPlayer(pl, "ammobox") > 0) {
                        gi.Printf("PA_Class: ammobox picked up by %s "
                                  "owner=%i age=%.2f\n",
                                  e->client->pers.netname, ex->ownerNum,
                                  level.time - ex->born);
                        picked = true;
                    }
                }
            }
            if (picked || level.time >= ex->explodeTime) {
                if (!picked) {
                    gi.Printf("PA_Class: ammobox expired owner=%i\n",
                              ex->ownerNum);
                }
                ex->ent->setSolidType(SOLID_NOT);
                ex->ent->setMoveType(MOVETYPE_NONE);
                ex->ent->PostEvent(EV_Remove, level.frametime);
                ex->ent = NULL;
            }
            continue;
        }
        if (ex->mine) {
            if (level.time < ex->armTime) continue;
            if (!ex->armLogged) {
                ex->armLogged = true;
                gi.Printf("PA_Explosive: %s armed at (%.0f %.0f %.0f)\n",
                          ex->label, ex->ent->origin.x,
                          ex->ent->origin.y, ex->ent->origin.z);
                ex->ent->Sound("landmine_primed", CHAN_WEAPON, 1.0f, 300.0f);
            }
            /* global/landmine.scr trigger_mine: stepping on a
               live enemy mine does not instantly explode --
               the stepper is caught in a noose (never less
               than 40, tightening as they approach), stepping
               beyond it detonates, and an engineer crouching/
               prone holding Use defuses in
               dm_landmineDefuseTimeEngineer.  Owner/team are
               immune (isimmune; team damage off). */
            Entity *ownerEnt = G_GetEntity(ex->ownerNum);
            int ownerTeam = ownerEnt && ownerEnt->IsSubclassOfPlayer()
                ? (int)static_cast<Player *>(ownerEnt)->GetTeam() : -1;
            if (ex->stepper >= 0) {
                gentity_t *e = &g_entities[ex->stepper];
                Player *pl = e->inuse && e->entity
                                 && e->entity->IsSubclassOfPlayer()
                             ? static_cast<Player *>(e->entity) : NULL;
                if (!pl || pl->deadflag != DEAD_NO
                    || pl->IsSpectator()) {
                    ex->stepper = -1;
                    ex->stepperDefuseDone = 0;
                    continue;
                }
                float dist = (pl->origin - ex->ent->origin).length();
                if (dist > ex->noose) {
                    gi.Printf("PA_Explosive: landmine stepper %s "
                              "stepped off dist=%.0f noose=%.0f\n",
                              e->client ? e->client->pers.netname
                                        : "?",
                              dist, ex->noose);
                    PA_Detonate(ex, "stepped off");
                    continue;
                }
                if (dist < ex->noose) {
                    /* landmine.scr trigger_mine tightens
                       mindist to the actual distance (the 40
                       floor is only the initial noose; the
                       script's dist<40 clamp applies to its
                       local dist, not mindist) */
                    ex->noose = dist;
                }
                PAWeaponState &sw = PA_WeapState(ex->stepper);
                bool low = (pl->GetMovePosFlags()
                            & (MPF_POSITION_CROUCHING
                               | MPF_POSITION_PRONE)) != 0;
                float skill = sw.selClass == 2
                    ? PA_ClassCvar("dm_landmineDefuseTimeEngineer",
                                   4.0f)
                    : PA_ClassCvar("dm_landmineDefuseTime", -1);
                if (low && skill > 0
                    && (pl->GetButtons() & BUTTON_USE)) {
                    if (!ex->stepperDefuseDone) {
                        ex->stepperDefuseDone = level.time + skill;
                        gi.Printf("PA_Class: %s defusing stepped "
                                  "landmine in %.1fs\n",
                                  e->client ? e->client->pers.netname
                                            : "?",
                                  skill);
                        if (!G_IsBot(pl->edict)) {
                            gi.centerprintf(pl->edict,
                                            "Defusing landmine...");
                        }
                    } else if (level.time >= ex->stepperDefuseDone) {
                        ex->ent->Sound("landmine_defuse", CHAN_WEAPON,
                                       1.0f, 300.0f);
                        gi.Printf("PA_Class: %s defused stepped "
                                  "landmine\n",
                                  e->client ? e->client->pers.netname
                                            : "?");
                        if (!G_IsBot(pl->edict)) {
                            gi.centerprintf(pl->edict,
                                            "landmine defused!");
                        }
                        ex->ent->setSolidType(SOLID_NOT);
                        ex->ent->PostEvent(EV_Remove, 0);
                        ex->ent = NULL;
                        ex->stepper = -1;
                        continue;
                    }
                } else {
                    ex->stepperDefuseDone = 0;
                }
                continue;
            }
            for (int c = 0; c < game.maxclients; c++) {
                gentity_t *e = &g_entities[c];
                if (!e->inuse || !e->client || !e->entity
                    || !e->entity->IsSubclassOfPlayer()
                    || e->entity->deadflag != DEAD_NO
                    || c == ex->ownerNum) {
                    continue;
                }
                Player *pl = static_cast<Player *>(e->entity);
                if (pl->IsSpectator()
                    || PA_WeapState(c).incapacitated) continue;
                if ((g_gametype->integer == GT_TEAM
                     || g_gametype->integer == GT_LIBERATION)
                    && ownerTeam >= 0
                    && (int)pl->GetTeam() == ownerTeam) {
                    continue; /* friendly immune */
                }
                Vector d = pl->origin - ex->ent->origin;
                if (fabs(d.z) < 64.0f
                    && d.x * d.x + d.y * d.y < 40.0f * 40.0f) {
                    ex->stepper = c;
                    ex->noose = d.length() + 3.0f;
                    if (ex->noose < 40.0f) ex->noose = 40.0f;
                    ex->hidden = false; /* expose_landmine */
                    ex->spotted = true;
                    ex->ent->Sound("landmine_trigger", CHAN_WEAPON,
                                   1.0f, 300.0f);
                    gi.Printf("PA_Explosive: landmine stepped on by "
                              "%s noose=%.0f\n",
                               e->client->pers.netname, ex->noose);
                    if (!G_IsBot(pl->edict)) {
                        /* COMBATCLASS:SteppedOnLandmine */
                        gi.centerprintf(
                            pl->edict,
                            "You've stepped on a landmine! Crouch "
                            "and hold Use to defuse.");
                    }
                    break;
                }
            }
        } else if (ex->weaponIdx == PA_WPN_SATCHEL
                   && level.time < ex->explodeTime) {
            /* global/mp_scharge.scr toss/detect: can't defuse
               in the first 2s, then only once settled (origin
               moves <1 per 0.1s check); the trigger box is
               (-20 -20 -20)-(20 20 20) and detect checks
               combatclass == ammotech only (no owner/team
               exclusion in the script), granting ammo
               satchel 1.  Was: age>2 only, radius 48, owner
               excluded, grant only if already owned. */
            if (!ex->settled && level.time - ex->born > 2.0f) {
                if (!ex->settleCheckAt) {
                    ex->settleCheckAt = level.time;
                    ex->settlePos = ex->ent->origin;
                } else if (level.time - ex->settleCheckAt >= 0.1f) {
                    if ((ex->ent->origin - ex->settlePos).length()
                        < 1.0f) {
                        ex->settled = true;
                        gi.Printf("PA_Class: satchel charge settled "
                                  "owner=%i age=%.2f defusable\n",
                                  ex->ownerNum,
                                  level.time - ex->born);
                    }
                    ex->settleCheckAt = level.time;
                    ex->settlePos = ex->ent->origin;
                }
            }
            bool defused = false;
            for (int c = 0; c < game.maxclients && !defused
                            && ex->settled; c++) {
                gentity_t *e = &g_entities[c];
                if (!e->inuse || !e->client || !e->entity
                    || !e->entity->IsSubclassOfPlayer()
                    || e->entity->deadflag != DEAD_NO) {
                    continue;
                }
                Player *pl = static_cast<Player *>(e->entity);
                PAWeaponState &sw = PA_WeapState(c);
                if (pl->IsSpectator() || sw.incapacitated
                    || sw.selClass != 3) {
                    continue;
                }
                Vector d = pl->origin - ex->ent->origin;
                if (fabs(d.z) < 64.0f
                    && d.x * d.x + d.y * d.y < 20.0f * 20.0f) {
                    sw.owned |= (1u << PA_WPN_SATCHEL);
                    sw.init[PA_WPN_SATCHEL] = true;
                    if (sw.clip[PA_WPN_SATCHEL] <= 0) {
                        sw.clip[PA_WPN_SATCHEL] = 1;
                    } else {
                        sw.reserve[PA_WPN_SATCHEL]++;
                    }
                    gi.Printf("PA_Class: %s defused satchel charge "
                              "owner=%i age=%.2f\n",
                              e->client->pers.netname, ex->ownerNum,
                              level.time - ex->born);
                    if (!G_IsBot(pl->edict)) {
                        /* COMBATCLASS:YouDefusedSatchel */
                        gi.centerprintf(pl->edict,
                                        "You defused a satchel charge");
                    }
                    ex->ent->setSolidType(SOLID_NOT);
                    ex->ent->setMoveType(MOVETYPE_NONE);
                    ex->ent->PostEvent(EV_Remove, 0);
                    ex->ent = NULL;
                    defused = true;
                }
            }
            if (!defused && level.time >= ex->explodeTime) {
                PA_Detonate(ex, "fuse");
            }
        } else if (level.time >= ex->explodeTime) {
            PA_Detonate(ex, "fuse");
        }
    }
}
/* Spawn the thrown/placed body.  Returns NULL if no slot. */
static PAExplosive *PA_SpawnExplosive(
    Entity *owner, int weaponIdx, const PAProjDef &pr, Vector pos,
    Vector vel, float fuse, bool mine, bool touchExplode,
    const char *label, bool ammobox)
{
    PAExplosive *ex = PA_NewExplosiveSlot();
    if (!ex) return NULL;
    Projectile *proj = new Projectile;
    proj->setMoveType(mine ? MOVETYPE_NONE
                           : touchExplode ? MOVETYPE_TOSS
                                          : MOVETYPE_BOUNCE);
    proj->SetOwner(owner);
    proj->velocity     = vel;
    proj->gravity      = pr.gravity > 0 ? pr.gravity : 1.0f;
    proj->damage       = (mine || ammobox) ? 0 : pr.hitdamage;
    proj->knockback    = 25.0f;
    proj->meansofdeath = (meansOfDeath_t)PA_MeansOfDeath(pr.meansOfDeath);
    if (!touchExplode) proj->projFlags |= P_BOUNCE_TOUCH;
    proj->m_bExplodeOnTouch = touchExplode;
    if (touchExplode) {
        proj->impactmarkshader = "blastmark";
        proj->impactmarkradius = 50.0f;
        proj->impactmarkorientation = "random";
    }
    proj->bouncesound        = pr.bounce;
    proj->bouncesound_metal  = pr.bounceMetal;
    proj->bouncesound_hard   = pr.bounceHard;
    proj->bouncesound_water  = pr.bounceWater;
    proj->explosionmodel     = pr.explosionModel;
    float s = pr.size > 0 ? pr.size : 2.0f;
    proj->setSolidType(mine ? SOLID_TRIGGER : SOLID_BBOX);
    proj->edict->clipmask = MASK_PROJECTILE;
    proj->setSize(Vector(-s, -s, -s), Vector(s, s, s));
    proj->setOrigin(pos);
    pos.copyTo(proj->edict->s.origin2);
    /* thrown/placed mesh: cgame 'PG' marker -> renderer draws
       this weapon's retail .gr2 at the entity origin (was
       invisible in flight).  skinNum = weapon index+1 like
       PA player bodies; EF_PA_FIRING bit reused on a
       non-player entity. */
    proj->edict->s.skinNum = weaponIdx + 1;
    proj->edict->s.eFlags |= EF_PA_FIRING;
    ex->ent         = proj;
    ex->armLogged   = false;
    ex->ownerNum    = owner->entnum;
    ex->weaponIdx   = weaponIdx;
    ex->mine        = mine;
    ex->ammobox     = ammobox;
    ex->spotted     = false;
    ex->hidden      = false;
    ex->stepper     = -1;
    ex->noose       = 40.0f;
    ex->stepperDefuseDone = 0;
    ex->born        = level.time;
    ex->peakZ       = pos.z;
    ex->settled     = false;
    ex->settleCheckAt = 0;
    ex->settlePos   = pos;
    ex->startPos    = pos;
    ex->proj        = pr;
    Q_strncpyz(ex->label,
               label ? label : pa_defs[weaponIdx].name,
               sizeof(ex->label));
    ex->explodeTime = mine ? 0 : level.time + fuse;
    ex->armTime     = mine ? level.time + 1.2f : 0;
    return ex;
}

/* ---- Retail PA team/class/weapon select flow ----
   Menu census (pak5): Dm_SelectTeam / Inv_SelectTeam stuff
   "join_team allies|axis" or "auto_join_team";
   SelectCombatClass[_axis] stuffs "combatclassselect
   infantry|corpsman|engineer|ammotech", "secondaryselect
   <name>" per variable-equip button and "classselectiondone"
   on Start; SelectPrimaryWeapon[_axis] is the same weapon
   list without the class buttons.  FFA keeps auto-join
   (g_client.cpp); Team DM (2) and Invasion (6) go through
   team -> class/weapon -> Start -> spawn. */
static const char *pa_classNames[] = {"infantry", "corpsman", "engineer", "ammotech"};
#define PA_NUM_CLASSES ((int)(sizeof(pa_classNames) / sizeof(pa_classNames[0])))

static int PA_ParseClass(const char *name)
{
    for (int i = 0; i < PA_NUM_CLASSES; i++) {
        if (!Q_stricmp(name, pa_classNames[i])) {
            return i;
        }
    }
    return -1;
}

/* secondaryselect names are the retail .urc button arguments;
   indices are pa_weapons[] order.  A few console aliases. */
static int PA_ParseSelectWeapon(const char *name)
{
    static const struct {
        const char *select;
        int         idx;
    } table[] = {
        /* Allies variable equip (dm_combatclassselect.urc) */
        {"m1Carbine", 4}, {"springfield", 5}, {"garand", 3},
        {"m1Sniper", 6},  {"thompson50", 10}, {"reising55", 12},
        {"browning", 15}, {"riot", 17},
        /* Axis variable equip (dm_combatclassselect_axis.urc) */
        {"japan44", 8},   {"arisaka", 7},     {"model100smg", 13},
        {"Model96LMG", 16}, {"JPNsniper", 9},
        /* console aliases */
        {"colt45", 0},    {"nambu", 2},       {"thompson", 10},
        {"thompson30", 11}, {"reising", 12},  {"bar", 15},
        {"type100", 13},  {"model96", 16},    {"johnson", 14},
        {NULL, -1}
    };
    for (int i = 0; table[i].select; i++) {
        if (!Q_stricmp(name, table[i].select)) {
            return table[i].idx;
        }
    }
    /* fall back to a .hag / display-name substring, like pa_weapon */
    PA_ParseWeaponDefs();
    for (int i = 0; i < PA_NUM_WEAPONS; i++) {
        if (strstr(pa_weapons[i].hag, name) || strstr(pa_defs[i].name, name)) {
            return i;
        }
    }
    return -1;
}

/* Team modes on a PA map run the select flow; FFA auto-joins. */
static bool PA_SelectFlow(void)
{
    // Never on shell maps (main menu; MP gametype may still be
    // latched after Return to Base).
    const char *base = strrchr(level.mapname.c_str(), '/');
    base             = base ? base + 1 : level.mapname.c_str();
    return PA_IsPacificMap() && Q_stricmpn(base, "shell_", 6) != 0
           && (g_gametype->integer == GT_TEAM || g_gametype->integer == GT_LIBERATION);
}

/* Spawn kit only (bug 16: every weapon was reachable by
   cycling, ammo lazily granted).  Retail MP kit = chosen
   primary + sidearm (Colt/Nambu, SP loadout slot 0/1) +
   frag grenades from the primary .hag dm
   additionalstartammo (2, axis rifles 4; smokegrenade has
   no pa_weapons entry yet, count parsed/logged only) +
   class backpack item(s), slot 3 "Equip Explosives"
   (pak5 ui/bind.scr useweaponslot 3, default key 4):
   - corpsman: corpsman_bag.hag (clickitem, bulletrange
     100), sulfa/morphine at the dm_corpsmanMax* caps
     (8/6; init counts are not authored separately, so a
     fresh kit starts full -- flagged assumption)
   - engineer: landmine_[allied|axis].hag x4 (.hag sp
     startammo; dm startammo 0 because the class grants
     them; dm_landmines_count_init overrides when set) +
     explosive packs at dm_engineerMaxExplosives for
     objective planting (planting itself is the Invasion
     objective slice, not this one)
   - ammotech: ammo_satchel[_axis].hag ammo boxes (sp
     startammo 10, dm 0 class-granted;
     dm_ammoboxes_count_init overrides) + ONE explosive
     satchel charge (Backpack:ammotech_desc "a single
     explosive satchel charge"; was x2 from the dm_satchel
     sp startammo before the description was read;
     dm_satchelcharges_count_init overrides)
   dm_combatClassesEnabled 0 grants no class item.
   Everything else is denied by PA_SelectWeapon/
   PA_CycleWeapon until a pickup grants it (pa_weapon dev
   cvar grants explicitly). */
static void PA_GrantKit(PAWeaponState &st, int team, int cls,
                        int primary, const char *why)
{
    bool axis = team == TEAM_AXIS;
    int sidearm = axis ? 2 : 0;
    int grenade = axis ? 21 : 20;
    bool classes = PA_ClassCvar("dm_combatClassesEnabled", 1) != 0;
    int grenades = pa_defs[primary].addGrenade > 0
                       ? pa_defs[primary].addGrenade : 2;
    PA_CancelReload(st, "kit");
    st.chargeStart = 0;
    st.carryMortar = -1;
    st.sulfa = st.morphine = st.explosivePacks = 0;
    st.healTarget = -1;
    st.healDone = 0;
    st.healSelf = false;
    st.healRevive = false;
    st.defuseDone = 0;
    st.defuseMine = -1;
    st.backpackType = classes ? cls : 0;
    st.incapacitated = false;
    st.incapSince = 0;
    st.incapAttacker = -1;
    st.hideDone = 0;
    st.hideMine = -1;
    st.bleeding = false;
    st.bandaged = false;
    st.bandageDone = 0;
    st.lastHealth = -1;
    st.owned = 0;
    for (int i = 0; i < PA_NUM_WEAPONS; i++) {
        st.init[i] = false;
        st.clip[i] = st.reserve[i] = 0;
    }
    /* binoculars (29) are kit for every class:
       weapon_mapping Default=1.  Class items (23-28) are
       granted by the class branches below. */
    st.owned |= (1u << primary) | (1u << sidearm) | (1u << grenade)
              | (1u << PA_WEAPON_BINOCULARS);
    st.binocRaised = false;
    PA_InitWeaponAmmo(st, primary);
    PA_InitWeaponAmmo(st, sidearm);
    st.init[grenade] = true;
    st.clip[grenade] = 1;
    st.reserve[grenade] = grenades > 1 ? grenades - 1 : 0;
    char classLog[128] = "";
    if (classes && cls == 1) { /* corpsman */
        int bag = PA_WPN_CORPSMAN_BAG;
        st.owned |= (1u << bag);
        st.sulfa = (int)PA_ClassCvar("dm_corpsmanMaxSulfa", 8);
        st.morphine = (int)PA_ClassCvar("dm_corpsmanMaxMorphine", 6);
        st.init[bag] = true;
        st.clip[bag] = st.sulfa;
        st.reserve[bag] = st.morphine;
        Com_sprintf(classLog, sizeof(classLog),
                    " classitem=%s sulfa=%i morphine=%i",
                    pa_defs[bag].name, st.sulfa, st.morphine);
    } else if (classes && cls == 2) { /* engineer */
        int mine = axis ? PA_WPN_MINE_AXIS : PA_WPN_MINE_ALLIED;
        int n = (int)PA_ClassCvar("dm_landmines_count_init", 0);
        if (n <= 0) n = 4; /* landmine .hag sp startammo */
        st.owned |= (1u << mine);
        st.init[mine] = true;
        st.clip[mine] = 1;
        st.reserve[mine] = n > 1 ? n - 1 : 0;
        st.explosivePacks =
            (int)PA_ClassCvar("dm_engineerMaxExplosives", 4);
        Com_sprintf(classLog, sizeof(classLog),
                    " classitem=%s x%i explosivepacks=%i",
                    pa_defs[mine].name, n, st.explosivePacks);
    } else if (classes && cls == 3) { /* ammotech */
        int ammo = axis ? PA_WPN_AMMO_AXIS : PA_WPN_AMMO_ALLIED;
        int boxes = (int)PA_ClassCvar("dm_ammoboxes_count_init", 0);
        if (boxes <= 0) boxes = 10; /* ammo_satchel sp startammo */
        int satchels =
            (int)PA_ClassCvar("dm_satchelcharges_count_init", 0);
        if (satchels <= 0) satchels = 1; /* backpack description */
        st.owned |= (1u << ammo) | (1u << PA_WPN_SATCHEL);
        st.init[ammo] = true;
        st.clip[ammo] = 1; /* dm clipsize 1 */
        st.reserve[ammo] = boxes > 1 ? boxes - 1 : 0;
        st.init[PA_WPN_SATCHEL] = true;
        st.clip[PA_WPN_SATCHEL] = 1;
        st.reserve[PA_WPN_SATCHEL] = satchels > 1 ? satchels - 1 : 0;
        Com_sprintf(classLog, sizeof(classLog),
                    " classitem=%s x%i satchel x%i",
                    pa_defs[ammo].name, boxes, satchels);
    }
    st.cur = primary;
    gi.Printf("PA_Kit: %s team=%s class=%s primary=[%i]%s "
              "sidearm=%s grenade=%s x%i%s smoke=%i owned=%08x\n",
              why, axis ? "axis" : "allies",
              cls >= 0 && cls < PA_NUM_CLASSES ? pa_classNames[cls]
                                               : "infantry",
              primary, pa_defs[primary].name, pa_defs[sidearm].name,
              pa_defs[grenade].name, grenades, classLog,
              pa_defs[primary].addSmoke, st.owned);
}

/* Make the pending selection the spawn kit, fresh
   clip/reserve (not whatever was left). */
static void PA_ApplySelection(int entnum, const char *why, int team)
{
    PAWeaponState &st = PA_WeapState(entnum);
    if (st.selWeapon < 0) {
        return;
    }
    /* A selection carried across a gametype/team change must not
       grant the other side's gun in a team mode. */
    if ((g_gametype->integer == GT_TEAM || g_gametype->integer == GT_LIBERATION)
        && ((team == TEAM_AXIS && st.selWeapon != 7 && st.selWeapon != 8
             && st.selWeapon != 9 && st.selWeapon != 13 && st.selWeapon != 16)
            || (team != TEAM_AXIS && (st.selWeapon == 7 || st.selWeapon == 8
                                      || st.selWeapon == 9 || st.selWeapon == 13
                                      || st.selWeapon == 16)))) {
        st.selWeapon = team == TEAM_AXIS ? 8 : PA_DEFAULT_WEAPON;
    }
    PA_GrantKit(st, team, st.selClass >= 0 ? st.selClass : 0,
                st.selWeapon, why);
}

/* ---- PA backpack drop/swap + incapacitated/revive ----
   Retail sources: global/mp_backpack.scr (drop on death
   under dm_classesDeathDropBackpack, same-type walk-over
   restock capped at the dm_* maxima, different-type swap
   on Use-held with the old pack dropped, >20 packs pruned
   on the 20s monitor, triggerable after 1s), the
   *_backpack.hag trigger size (-8 -8 0)-(8 8 8),
   Backpack:*_desc + TUTORIAL:EquipCorpsmanPouch/URIncap/
   Swap* (abilities follow the pack; revive + self-heal
   are corpsman-class only), dm_incapacitatedMaxHealth 25,
   dm_corpsmanReviveTime 2.0, dm_finishingmovedist 100
   (exe strings: finishing move = melee/grenade/headshot,
   "Cant kill someone who is incapacitated without a
   finishing move").  Revive health is not authored in
   data/scripts: dm_corpsmanHealAmount capped at
   max_health, the same grant a sulfa heal makes, flagged. */
static int PA_ItemCount(const PAWeaponState &st, int idx)
{
    return PA_Owned(st, idx) && st.init[idx]
               ? st.clip[idx] + st.reserve[idx] : 0;
}
static void PA_SetItemCount(PAWeaponState &st, int idx, int count)
{
    if (count < 0) count = 0;
    st.owned |= (1u << idx);
    st.init[idx] = true;
    st.clip[idx] = count > 0 ? 1 : 0;
    st.reserve[idx] = count > 1 ? count - 1 : 0;
}
static int PA_PackItem(int type, int team)
{
    bool axis = team == TEAM_AXIS;
    switch (type) {
    case 1: return PA_WPN_CORPSMAN_BAG;
    case 2: return axis ? PA_WPN_MINE_AXIS : PA_WPN_MINE_ALLIED;
    case 3: return axis ? PA_WPN_AMMO_AXIS : PA_WPN_AMMO_ALLIED;
    default: return -1;
    }
}
/* Mirror the class state onto script variables so map
   scripts reading backpacktype/combatclass/sulfacount/
   morphinecount/explosivepackcount/incapacitated (the
   retail names) see the native truth. */
static void PA_SyncClassVars(Player *player)
{
    if (!player) return;
    PAWeaponState &st = PA_WeapState(player->entnum);
    int cls = st.selClass >= 0 ? st.selClass : 0;
    player->Vars()->SetVariable("combatclass", pa_classNames[cls]);
    player->Vars()->SetVariable(
        "backpacktype",
        pa_classNames[st.backpackType >= 0 && st.backpackType < 4
                          ? st.backpackType : 0]);
    player->Vars()->SetVariable("sulfacount", st.sulfa);
    player->Vars()->SetVariable("morphinecount", st.morphine);
    player->Vars()->SetVariable("explosivepackcount",
                                st.explosivePacks);
    player->Vars()->SetVariable("incapacitated",
                                st.incapacitated ? 1 : 0);
    /* retail wounded/bleeding script names (mp_tutorial.scr
       isWounded, playerprompts.scr isbleeding) */
    player->Vars()->SetVariable("isWounded",
                                st.bleeding ? 1 : 0);
    player->Vars()->SetVariable("isbleeding",
                                st.bleeding ? 1 : 0);
}
struct PABackpack {
    Entity *ent;
    int     type; /* 1 corpsman 2 engineer 3 ammotech */
    int     sulfa, morphine, landmines, explosives;
    int     ammoboxes, satchels;
    int     ownerNum;
    float   born;
    float   nextMonitor;
};
static PABackpack pa_backpacks[32];
static int PA_BackpackCount(void)
{
    int n = 0;
    for (int i = 0; i < 32; i++) {
        if (pa_backpacks[i].ent) n++;
    }
    return n;
}
static void PA_RemoveBackpack(PABackpack *bp, const char *why)
{
    if (!bp->ent) return;
    gi.Printf("PA_Class: backpack %s removed (%s) left=%i\n",
              pa_classNames[bp->type], why, PA_BackpackCount() - 1);
    bp->ent->setSolidType(SOLID_NOT);
    bp->ent->PostEvent(EV_Remove, 0);
    bp->ent = NULL;
}
/* Drop the carried pack with its remaining consumables
   (mp_backpack.scr counts).  Death drops honour
   dm_classesDeathDropBackpack; a swap always drops the
   old pack (script dropBackpack).  Infantry has no pack. */
static bool PA_DropBackpack(Player *player, bool death)
{
    PAWeaponState &st = PA_WeapState(player->entnum);
    int type = st.backpackType;
    if (type < 1 || type > 3) return false;
    if (PA_ClassCvar("dm_combatClassesEnabled", 1) == 0) return false;
    if (death
        && PA_ClassCvar("dm_classesDeathDropBackpack", 1) == 0) {
        return false;
    }
    PABackpack *bp = NULL;
    for (int i = 0; i < 32; i++) {
        if (!pa_backpacks[i].ent) { bp = &pa_backpacks[i]; break; }
    }
    if (!bp) return false;
    int team = (int)player->GetTeam();
    Entity *ent = new Entity;
    ent->setMoveType(MOVETYPE_NONE);
    ent->setSolidType(SOLID_TRIGGER);
    ent->edict->clipmask = MASK_PLAYERSOLID;
    /* *_backpack.hag setsize "-8 -8 0" "8 8 8"; the pickup
       scan widens to a player-touch radius (see tick). */
    ent->setSize(Vector(-8, -8, 0), Vector(8, 8, 8));
    Vector at = player->origin;
    trace_t dn = G_Trace(at + Vector(0, 0, 32), vec_zero, vec_zero,
                         at - Vector(0, 0, 256), player,
                         MASK_PLAYERSOLID, false, "PA backpack floor");
    if (dn.fraction < 1.0f) at = dn.endpos;
    ent->setOrigin(at + Vector(0, 0, 4));
    /* visible marker: cgame 'PG' -> renderer draws the class
       item's retail .gr2 (the *_backpack.gr2 itself is not
       in the PG table yet) */
    int item = PA_PackItem(type, team);
    ent->edict->s.skinNum = item + 1;
    ent->edict->s.eFlags |= EF_PA_FIRING;
    bp->ent = ent;
    bp->type = type;
    bp->sulfa = st.sulfa;
    bp->morphine = st.morphine;
    bp->landmines = PA_ItemCount(
        st, team == TEAM_AXIS ? PA_WPN_MINE_AXIS : PA_WPN_MINE_ALLIED);
    bp->explosives = st.explosivePacks;
    bp->ammoboxes = PA_ItemCount(
        st, team == TEAM_AXIS ? PA_WPN_AMMO_AXIS : PA_WPN_AMMO_ALLIED);
    bp->satchels = PA_ItemCount(st, PA_WPN_SATCHEL);
    bp->ownerNum = player->entnum;
    bp->born = level.time;
    bp->nextMonitor = level.time + 20.0f;
    gi.Printf("PA_Class: %s dropped %s backpack at (%.0f %.0f %.0f) "
              "sulfa=%i morphine=%i mines=%i packs=%i boxes=%i "
              "satchels=%i total=%i (%s)\n",
              player->client ? player->client->pers.netname : "?",
              pa_classNames[type], at.x, at.y, at.z, bp->sulfa,
              bp->morphine, bp->landmines, bp->explosives,
              bp->ammoboxes, bp->satchels, PA_BackpackCount(),
              death ? "death" : "swap");
    return true;
}
/* Give the slot-3 item(s) for a pack type with the given
   consumable counts, removing the previous pack's items.
   Swap counts come from the dropped pack (script sets, not
   adds); class-gated counts (morphine/landmines/satchels)
   only land for the matching combat class. */
static void PA_GivePack(Player *player, int type, PABackpack *bp)
{
    PAWeaponState &st = PA_WeapState(player->entnum);
    int team = (int)player->GetTeam();
    bool axis = team == TEAM_AXIS;
    for (int i = PA_WPN_SATCHEL; i <= PA_WPN_AMMO_AXIS; i++) {
        st.owned &= ~(1u << i);
        st.init[i] = false;
        st.clip[i] = st.reserve[i] = 0;
    }
    st.sulfa = st.morphine = st.explosivePacks = 0;
    st.healDone = 0;
    st.healTarget = -1;
    st.defuseDone = 0;
    st.defuseMine = -1;
    st.backpackType = type;
    if (type == 1) {
        st.owned |= (1u << PA_WPN_CORPSMAN_BAG);
        st.sulfa = bp ? bp->sulfa
                      : (int)PA_ClassCvar("dm_corpsmanMaxSulfa", 8);
        st.morphine = st.selClass == 1
                          ? (bp ? bp->morphine
                                : (int)PA_ClassCvar(
                                      "dm_corpsmanMaxMorphine", 6))
                          : 0;
        st.init[PA_WPN_CORPSMAN_BAG] = true;
        st.clip[PA_WPN_CORPSMAN_BAG] = st.sulfa;
        st.reserve[PA_WPN_CORPSMAN_BAG] = st.morphine;
    } else if (type == 2) {
        int mine = axis ? PA_WPN_MINE_AXIS : PA_WPN_MINE_ALLIED;
        int mines = st.selClass == 2 ? (bp ? bp->landmines : 4) : 0;
        PA_SetItemCount(st, mine, mines);
        st.explosivePacks = bp ? bp->explosives
                               : (int)PA_ClassCvar(
                                     "dm_engineerMaxExplosives", 4);
    } else if (type == 3) {
        int ammo = axis ? PA_WPN_AMMO_AXIS : PA_WPN_AMMO_ALLIED;
        PA_SetItemCount(st, ammo, bp ? bp->ammoboxes : 10);
        if (st.selClass == 3) {
            PA_SetItemCount(st, PA_WPN_SATCHEL,
                            bp ? bp->satchels : 1);
        }
    }
    int item = PA_PackItem(type, team);
    if (item >= 0 && PA_Owned(st, item)) {
        PA_SelectWeapon(st, item, "backpack swap");
    } else if (st.selWeapon >= 0) {
        PA_SelectWeapon(st, st.selWeapon, "backpack swap");
    }
    PA_SyncClassVars(player);
    gi.Printf("PA_Class: %s now carries %s backpack sulfa=%i "
              "morphine=%i packs=%i class=%s\n",
              player->client ? player->client->pers.netname : "?",
              pa_classNames[type], st.sulfa, st.morphine,
              st.explosivePacks,
              st.selClass >= 0 ? pa_classNames[st.selClass] : "?");
}
/* Same-type walk-over restock (mp_backpack.scr *_trigger
   first branch): capped takes, pack removed only if
   something was actually taken. */
static bool PA_RestockFromPack(Player *player, PABackpack *bp)
{
    PAWeaponState &st = PA_WeapState(player->entnum);
    int team = (int)player->GetTeam();
    bool took = false;
    char msg[128] = "";
    if (bp->type == 1) {
        int maxSulfa = (int)PA_ClassCvar("dm_corpsmanMaxSulfa", 8);
        if (bp->sulfa > 0 && st.sulfa < maxSulfa) {
            int take = bp->sulfa < maxSulfa - st.sulfa
                           ? bp->sulfa : maxSulfa - st.sulfa;
            st.sulfa += take;
            bp->sulfa -= take;
            st.clip[PA_WPN_CORPSMAN_BAG] = st.sulfa;
            Com_sprintf(msg, sizeof(msg), "You picked up %i sulfa powder.",
                        take);
            took = true;
        }
        int maxMorph = (int)PA_ClassCvar("dm_corpsmanMaxMorphine", 6);
        if (st.selClass == 1 && bp->morphine > 0
            && st.morphine < maxMorph) {
            int take = bp->morphine < maxMorph - st.morphine
                           ? bp->morphine : maxMorph - st.morphine;
            st.morphine += take;
            bp->morphine -= take;
            st.reserve[PA_WPN_CORPSMAN_BAG] = st.morphine;
            if (!msg[0]) {
                Com_sprintf(msg, sizeof(msg),
                            "You picked up %i morphine syrettes.", take);
            }
            took = true;
        }
    } else if (bp->type == 2) {
        int mine = team == TEAM_AXIS ? PA_WPN_MINE_AXIS
                                     : PA_WPN_MINE_ALLIED;
        int have = PA_ItemCount(st, mine);
        /* maxgiveableammo landmine: no authored cap in data;
           the placed-mine cap is 8, used as the carry cap */
        if (st.selClass == 2 && bp->landmines > 0 && have < 8) {
            int take = bp->landmines < 8 - have ? bp->landmines
                                                : 8 - have;
            PA_SetItemCount(st, mine, have + take);
            bp->landmines -= take;
            Com_sprintf(msg, sizeof(msg), "You picked up %i landmines",
                        take);
            took = true;
        }
        int maxPacks = (int)PA_ClassCvar("dm_engineerMaxExplosives", 4);
        if (bp->explosives > 0 && st.explosivePacks < maxPacks) {
            int take = bp->explosives < maxPacks - st.explosivePacks
                           ? bp->explosives
                           : maxPacks - st.explosivePacks;
            st.explosivePacks += take;
            bp->explosives -= take;
            if (!msg[0]) {
                Com_sprintf(msg, sizeof(msg),
                            "You picked up %i explosives.", take);
            }
            took = true;
        }
    } else if (bp->type == 3) {
        int ammo = team == TEAM_AXIS ? PA_WPN_AMMO_AXIS
                                     : PA_WPN_AMMO_ALLIED;
        int have = PA_ItemCount(st, ammo);
        int maxBoxes = (int)PA_ClassCvar("dm_ammoboxes_count_max", 0);
        if (maxBoxes <= 0) maxBoxes = 10; /* sp startammo cap */
        if (st.selClass == 3 && bp->satchels > 0
            && PA_ItemCount(st, PA_WPN_SATCHEL) < 1) {
            PA_SetItemCount(st, PA_WPN_SATCHEL, 1);
            bp->satchels--;
            Com_sprintf(msg, sizeof(msg),
                        "You picked up 1 satchel charges");
            took = true;
        }
        if (bp->ammoboxes > 0 && have < maxBoxes) {
            int take = bp->ammoboxes < maxBoxes - have
                           ? bp->ammoboxes : maxBoxes - have;
            PA_SetItemCount(st, ammo, have + take);
            bp->ammoboxes -= take;
            if (!msg[0]) {
                Com_sprintf(msg, sizeof(msg),
                            "You picked up %i ammoboxes", take);
            }
            took = true;
        }
    }
    if (took) {
        gi.Printf("PA_Class: %s restocked from %s backpack sulfa=%i "
                  "morphine=%i packs=%i\n",
                  player->client ? player->client->pers.netname : "?",
                  pa_classNames[bp->type], st.sulfa, st.morphine,
                  st.explosivePacks);
        if (!G_IsBot(player->edict) && msg[0]) {
            gi.centerprintf(player->edict, "%s", msg);
        }
        PA_SyncClassVars(player);
    }
    return took;
}
/* Per-frame pack scan (called once per frame from the PA
   think block): 1s trigger delay, 20s monitor pruning
   above 20 packs, same-type restock on touch, different
   type swap while Use is held (script useslot loop).
   Touch radius 48: the .hag trigger is 16 wide, a player
   bbox touch is wider; 48 matches the ammobox pickup. */
static float pa_backpacksTicked = -1;
static void PA_TickBackpacks(void)
{
    if (pa_backpacksTicked == level.time) return;
    if (level.time < pa_backpacksTicked) {
        for (int i = 0; i < 32; i++) pa_backpacks[i].ent = NULL;
    }
    pa_backpacksTicked = level.time;
    for (int i = 0; i < 32; i++) {
        PABackpack *bp = &pa_backpacks[i];
        if (!bp->ent) continue;
        if (level.time >= bp->nextMonitor) {
            bp->nextMonitor = level.time + 20.0f;
            if (PA_BackpackCount() > 20) {
                PA_RemoveBackpack(bp, "monitor >20");
                continue;
            }
        }
        if (level.time - bp->born < 1.0f) continue;
        for (int c = 0; c < game.maxclients && bp->ent; c++) {
            gentity_t *e = &g_entities[c];
            if (!e->inuse || !e->client || !e->entity
                || !e->entity->IsSubclassOfPlayer()
                || e->entity->deadflag != DEAD_NO) continue;
            Player *pl = static_cast<Player *>(e->entity);
            if (pl->IsSpectator()) continue;
            PAWeaponState &st = PA_WeapState(c);
            if (st.incapacitated) continue;
            Vector d = pl->origin - bp->ent->origin;
            if (fabs(d.z) >= 64.0f
                || d.x * d.x + d.y * d.y >= 48.0f * 48.0f) {
                continue;
            }
            if (st.backpackType == bp->type) {
                if (PA_RestockFromPack(pl, bp)) {
                    PA_RemoveBackpack(bp, "restock pickup");
                }
            } else if (pl->GetButtons() & BUTTON_USE) {
                /* swap: drop the old pack first (script
                   dropBackpack), then take this one.  The
                   dropped pack's 1s trigger delay stops an
                   instant re-swap bounce. */
                PABackpack taken = *bp;
                PA_RemoveBackpack(bp, "swap pickup");
                PA_DropBackpack(pl, false);
                if (!G_IsBot(pl->edict)) {
                    gi.centerprintf(
                        pl->edict, "You picked up a%s %s backpack",
                        taken.type == 3 ? "n" : "",
                        pa_classNames[taken.type]);
                }
                gi.Printf("PA_Class: %s swapped backpack -> %s\n",
                          pl->client ? pl->client->pers.netname : "?",
                          pa_classNames[taken.type]);
                PA_GivePack(pl, taken.type, &taken);
            } else if (!G_IsBot(pl->edict)
                       && level.time >= st.packPromptAt) {
                st.packPromptAt = level.time + 3.0f;
                gi.centerprintf(
                    pl->edict,
                    "Hold Use to pick up the %s backpack",
                    pa_classNames[bp->type]);
            }
        }
    }
}
/* Lethal-damage intercept (Sentient::ArmorDamage): team
   modes with classes on down the player instead of
   killing.  Already incapacitated: only a finishing move
   (melee, grenade/satchel, headshot, within
   dm_finishingmovedist of the attacker) or tap-out kills;
   other damage is absorbed by the incapacitated pool
   floor.  Returns true when death was averted/absorbed. */
bool PA_TryIncapacitate(Entity *victim, Entity *attacker,
                        int meansofdeath, int location)
{
    if (!victim || !victim->IsSubclassOfPlayer()) return false;
    if (!PA_IsPacificMap()) return false;
    if (g_gametype->integer != GT_TEAM
        && g_gametype->integer != GT_LIBERATION) {
        return false;
    }
    if (PA_ClassCvar("dm_combatClassesEnabled", 1) == 0) return false;
    if (meansofdeath == MOD_TELEFRAG) return false;
    Player *pl = static_cast<Player *>(victim);
    if (pl->IsSpectator() || pl->deadflag != DEAD_NO) return false;
    PAWeaponState &st = PA_WeapState(pl->entnum);
    if (st.incapacitated) {
        bool finishing = meansofdeath == MOD_BASH
                         || meansofdeath == MOD_GRENADE
                         || location == HITLOC_HEAD
                         || location == HITLOC_HELMET;
        float dist = attacker
                         ? (attacker->origin - pl->origin).length()
                         : 0.0f;
        if (finishing
            && dist <= PA_ClassCvar("dm_finishingmovedist", 100)) {
            gi.Printf("PA_Class: %s finishing move on incapacitated "
                      "%s mod=%i loc=%i dist=%.0f\n",
                      attacker && attacker->IsSubclassOfPlayer()
                          && static_cast<Player *>(attacker)->client
                          ? static_cast<Player *>(attacker)
                                ->client->pers.netname
                          : "?",
                      pl->client ? pl->client->pers.netname : "?",
                      meansofdeath, location, dist);
            return false; /* death proceeds */
        }
        /* absorbed: pool floor, still down */
        pl->health = PA_ClassCvar("dm_incapacitatedMaxHealth", 25);
        gi.Printf("PA_Class: incapacitated %s absorbed hit mod=%i "
                  "(no finishing move)\n",
                  pl->client ? pl->client->pers.netname : "?",
                  meansofdeath);
        return true;
    }
    st.incapacitated = true;
    st.incapSince = level.time;
    st.incapAttacker = attacker && attacker != victim
                           ? attacker->entnum : -1;
    st.incapMod = meansofdeath;
    st.healDone = 0;
    st.healTarget = -1;
    st.chargeStart = 0;
    PA_CancelReload(st, "incapacitated");
    pl->health = PA_ClassCvar("dm_incapacitatedMaxHealth", 25);
    pl->velocity = vec_zero;
    gi.Printf("PA_Class: %s incapacitated by %s mod=%i health=%.0f\n",
              pl->client ? pl->client->pers.netname : "?",
              attacker && attacker->IsSubclassOfPlayer()
                      && static_cast<Player *>(attacker)->client
                  ? static_cast<Player *>(attacker)
                        ->client->pers.netname
                  : "world",
              meansofdeath, pl->health);
    if (!G_IsBot(pl->edict)) {
        /* DMSlugline:IncapacitatedTapOut / TUTORIAL:URIncap */
        gi.centerprintf(pl->edict,
                        "You are incapacitated. Wait for a corpsman, "
                        "or press Use to tap out.");
    }
    PA_SyncClassVars(pl);
    return true;
}
/* Tap-out: Use while incapacitated dies for real (the
   stored attacker/mod keep the obituary honest), which
   drops the backpack and starts the respawn countdown. */
static void PA_TapOut(Player *player)
{
    PAWeaponState &st = PA_WeapState(player->entnum);
    if (!st.incapacitated) return;
    st.incapacitated = false;
    gi.Printf("PA_Class: %s tapped out after %.1fs incapacitated\n",
              player->client ? player->client->pers.netname : "?",
              level.time - st.incapSince);
    PA_SyncClassVars(player);
    Entity *attacker = st.incapAttacker >= 0
                           ? G_GetEntity(st.incapAttacker) : NULL;
    if (!attacker) attacker = player;
    Event *ev = new Event(EV_Killed, 10);
    ev->AddEntity(attacker);
    ev->AddFloat(player->max_health);
    ev->AddEntity(attacker);
    ev->AddVector(player->origin);
    ev->AddVector(vec_zero);
    ev->AddVector(Vector(0, 0, 1));
    ev->AddInteger(0);
    ev->AddInteger(0);
    ev->AddInteger(st.incapMod);
    ev->AddInteger(HITLOC_GENERAL);
    player->health = 0;
    player->ProcessEvent(ev);
    /* bots: delegate_killed never fired (no damage event);
       BotController re-rolls on seeing the dead state */
}


/* ---- PA bleeding / bandage (retail MP) ----
   Evidence in retail data (pak0): global/mp_tutorial.scr
   posts u_r_injured when isWounded==1, not incapacitated,
   and sv_disablebleeding is 0 (exe default 1; the shipped
   configs/*Server.cfg set it 0); dm_unhealthyIconThreshold
   0.5 (mp_tuning.scr, commented) + the tutorial's "was for
   health < 50" give the wounded threshold; default.cfg
   binds b to "bandage" (player_bandage event,
   Slugline:BandageApplied, ui_bandage_used in the exe);
   configs set dm_bandagespeed 2.0 ("speed at which
   bandages can be applied" -- read as seconds, flagged)
   and dm_bleedtodeath 0 ("allow players to bleed to death
   when they take aggravated wounds").  No bleed drain
   rate, aggravated-wound trigger, or bandage heal amount
   is authored in scripts/.hag/cfgs (bleeding_manager.scr
   is grunt/heartbeat/breath sounds only; the MP
   player_bleed alias is sound/null.wav), so this models
   the wounded/bleeding state + bandage channel only and
   invents no drain: with the retail default
   dm_bleedtodeath 0 there is no authored health loss to
   apply.  Bandaging stops the bleeding (latch) without
   healing; fresh damage reopens it, healing back over
   the threshold clears it.  Bots bandage themselves
   (retail had no bots; same mechanism a human drives). */
static bool PA_BleedingEnabled(void)
{
    /* exe default sv_disablebleeding 1; server cfgs set 0 */
    return PA_ClassCvar("sv_disablebleeding", 1) == 0;
}
static void PA_StartBandage(Player *player, PAWeaponState &pw)
{
    if (!pw.bleeding || pw.bandageDone) return;
    float t = PA_ClassCvar("dm_bandagespeed", 2.0f);
    if (t <= 0) t = 2.0f;
    pw.bandageDone = level.time + t;
    gi.Printf("PA_Class: %s applying bandage in %.1fs "
              "health=%.0f/%.0f\n",
              player->client ? player->client->pers.netname : "?",
              t, player->health, player->max_health);
    if (!G_IsBot(player->edict)) {
        gi.centerprintf(player->edict, "Applying bandage...");
    }
}
qboolean PA_BandageCommand(gentity_t *ent)
{
    Player *me = ent && ent->entity
                     && ent->entity->IsSubclassOfPlayer()
                     ? static_cast<Player *>(ent->entity) : NULL;
    if (!me) {
        for (int i = 0; i < game.maxclients && !me; i++) {
            gentity_t *e = &g_entities[i];
            if (e->inuse && e->client && !G_IsBot(e) && e->entity
                && e->entity->IsSubclassOfPlayer()) {
                me = static_cast<Player *>(e->entity);
            }
        }
    }
    if (!me || me->IsSpectator() || me->deadflag != DEAD_NO) {
        return qfalse;
    }
    PAWeaponState &pw = PA_WeapState(me->entnum);
    if (!pw.bleeding) {
        gi.Printf("PA_Class: %s bandage denied, not bleeding "
                  "health=%.0f/%.0f\n",
                  me->client ? me->client->pers.netname : "?",
                  me->health, me->max_health);
        if (!G_IsBot(me->edict)) {
            gi.centerprintf(me->edict, "You are not bleeding");
        }
        return qtrue;
    }
    PA_StartBandage(me, pw);
    return qtrue;
}
static void PA_TickBleeding(Player *player, PAWeaponState &pw)
{
    float thresh = PA_ClassCvar("dm_unhealthyIconThreshold",
                                 0.5f);
    bool wounded = PA_BleedingEnabled() && !pw.incapacitated
                   && player->health > 0
                   && player->max_health > 0
                   && player->health
                          < thresh * player->max_health;
    /* fresh damage reopens a bandaged wound */
    if (pw.lastHealth >= 0
        && player->health < pw.lastHealth - 0.5f) {
        pw.bandaged = false;
    }
    pw.lastHealth = player->health;
    if (!wounded) {
        if (pw.bleeding || pw.bandageDone) {
            gi.Printf("PA_Class: %s bleeding cleared "
                      "health=%.0f/%.0f incap=%i\n",
                      player->client
                          ? player->client->pers.netname : "?",
                      player->health, player->max_health,
                      pw.incapacitated ? 1 : 0);
            pw.bleeding = false;
            pw.bandageDone = 0;
            PA_SyncClassVars(player);
        }
        pw.bandaged = false;
        return;
    }
    if (!pw.bleeding && !pw.bandaged) {
        pw.bleeding = true;
        gi.Printf("PA_Class: %s wounded/bleeding "
                  "health=%.0f/%.0f threshold=%.2f "
                  "bleedtodeath=%g\n",
                  player->client ? player->client->pers.netname
                                 : "?",
                  player->health, player->max_health, thresh,
                  PA_ClassCvar("dm_bleedtodeath", 0));
        PA_SyncClassVars(player);
    }
    if (!pw.bleeding) return;
    if (pw.bandageDone) {
        if (level.time >= pw.bandageDone) {
            pw.bandageDone = 0;
            pw.bleeding = false;
            pw.bandaged = true;
            gi.Printf("PA_Class: %s bandage applied, bleeding "
                      "stopped health=%.0f/%.0f\n",
                      player->client
                          ? player->client->pers.netname : "?",
                      player->health, player->max_health);
            if (!G_IsBot(player->edict)) {
                /* Slugline:BandageApplied */
                gi.centerprintf(player->edict, "Bandage applied");
            }
            PA_SyncClassVars(player);
        }
        return;
    }
    if (G_IsBot(player->edict)) {
        PA_StartBandage(player, pw);
    } else if (level.time >= pw.bleedPromptAt) {
        pw.bleedPromptAt = level.time + 8.0f;
        /* Slugline:PressKeyToBandage (playerprompts.scr
           re-prompts every 8s while bleeding) */
        gi.centerprintf(player->edict,
                        "You are wounded! Press B to bandage.");
    }
}

/* ---- PA class backpack use ----
   Retail mechanism (pak5 data): class items are slot-3
   weapons fired with attack -- corpsman_bag clickitem
   (TUTORIAL:EquipCorpsmanPouch: Fire heals yourself,
   Alt-Fire revives or heals teammates near you; sulfa
   heals, morphine revives, revive/self-heal corpsman
   class only), ammo_satchel ammobox throw (+ Alt-Fire
   MG supply), engineer landmines with spotting, stepped
   noose + Use defuse, bury/hide.  Values: .hag
   range/delay/projectile + dm_* cvar defaults
   (PA_ClassCvar) + global/landmine.scr. */
static bool PA_SameSide(Player *a, Player *b)
{
    if (g_gametype->integer != GT_TEAM
        && g_gametype->integer != GT_LIBERATION) {
        return true; /* FFA: no sides */
    }
    return a->GetTeam() == b->GetTeam();
}
static Player *PA_FindPatient(Player *player, float range,
                              const Vector &fwd)
{
    Player *best = NULL;
    float bestDist = range;
    for (int c = 0; c < game.maxclients; c++) {
        gentity_t *e = &g_entities[c];
        if (!e->inuse || !e->client || !e->entity
            || !e->entity->IsSubclassOfPlayer()
            || e->entity == player
            || e->entity->deadflag != DEAD_NO) continue;
        Player *pl = static_cast<Player *>(e->entity);
        if (pl->IsSpectator() || pl->health >= pl->max_health
            || PA_WeapState(c).incapacitated
            || !PA_SameSide(player, pl)) continue;
        Vector to = pl->origin - player->origin;
        float dist = to.length();
        if (dist < bestDist && dist > 0.01f
            && (to.x * fwd.x + to.y * fwd.y + to.z * fwd.z) / dist
                   > 0.5f) {
            bestDist = dist;
            best = pl;
        }
    }
    return best;
}
static Player *PA_FindIncap(Player *player, float range,
                            const Vector &fwd)
{
    Player *best = NULL;
    float bestDist = range;
    for (int c = 0; c < game.maxclients; c++) {
        gentity_t *e = &g_entities[c];
        if (!e->inuse || !e->client || !e->entity
            || !e->entity->IsSubclassOfPlayer()
            || e->entity == player
            || e->entity->deadflag != DEAD_NO) continue;
        Player *pl = static_cast<Player *>(e->entity);
        if (pl->IsSpectator() || !PA_WeapState(c).incapacitated
            || !PA_SameSide(player, pl)) continue;
        Vector to = pl->origin - player->origin;
        float dist = to.length();
        if (dist < bestDist && dist > 0.01f
            && (to.x * fwd.x + to.y * fwd.y + to.z * fwd.z) / dist
                   > 0.5f) {
            bestDist = dist;
            best = pl;
        }
    }
    return best;
}
static void PA_StartHeal(Player *player, PAWeaponState &pw,
                         Player *patient, bool self,
                         bool revive = false)
{
    pw.healSelf = self;
    pw.healRevive = revive;
    pw.healTarget = self ? -1 : patient->entnum;
    float t = revive ? PA_ClassCvar("dm_corpsmanReviveTime", 2.0f)
                     : PA_ClassCvar("dm_corpsmanHealTime", 2.0f);
    pw.healDone = level.time + t;
    player->Sound("snd_medic_heal01", CHAN_WEAPON, 1.0f, 300.0f);
    gi.Printf("PA_Class: %s %s %s sulfa=%i morphine=%i done in %.1fs\n",
              player->client ? player->client->pers.netname : "?",
              revive ? "reviving" : "healing",
              self ? "self"
                   : (patient->client ? patient->client->pers.netname
                                      : "?"),
              pw.sulfa, pw.morphine, t);
    if (!G_IsBot(player->edict)) {
        gi.centerprintf(player->edict,
                        revive ? "Reviving teammate..."
                        : self ? "Healing yourself..."
                               : "Healing teammate...");
    }
}
/* Corpsman bag tick (TUTORIAL:EquipCorpsmanPouch):
   Fire heals yourself (corpsman class only, sulfa);
   Alt-Fire heals the wounded teammate in front within
   the .hag bulletrange 100 (any pack holder, sulfa) or
   revives the incapacitated teammate there (corpsman
   class only, morphine, dm_corpsmanReviveTime).
   dm_corpsmanAttentionDist 400 is the attention/alert
   distance bots seek patients at.  Channel while the
   button is held and the patient stays in range; grants
   dm_corpsmanHealAmount capped at max_health.  Bots
   hold automatically. */
static void PA_TickCorpsman(Player *player, PAWeaponState &pw,
                            int buttons, int newButtons,
                            const Vector &fwd)
{
    const PAWeaponDef &def = pa_defs[PA_WPN_CORPSMAN_BAG];
    float range = def.range > 0 ? def.range : 100.0f;
    bool bot = G_IsBot(player->edict) != 0;
    if (pw.healDone) {
        bool held = bot || (buttons & (BUTTON_ATTACKLEFT
                                       | BUTTON_ATTACKRIGHT)) != 0;
        Player *patient = player;
        bool ok = held && (pw.healRevive ? pw.morphine > 0
                                         : pw.sulfa > 0);
        if (ok && !pw.healSelf) {
            gentity_t *e = pw.healTarget >= 0
                               ? &g_entities[pw.healTarget] : NULL;
            if (!e || !e->inuse || !e->entity
                || !e->entity->IsSubclassOfPlayer()
                || e->entity->deadflag != DEAD_NO) {
                ok = false;
            } else {
                patient = static_cast<Player *>(e->entity);
                if ((patient->origin - player->origin).length()
                    > range + 32.0f) {
                    ok = false;
                }
                if (pw.healRevive
                    && !PA_WeapState(patient->entnum).incapacitated) {
                    ok = false;
                }
            }
        }
        if (!ok) {
            gi.Printf("PA_Class: %s %s cancelled held=%i sulfa=%i "
                      "morphine=%i\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      pw.healRevive ? "revive" : "heal",
                      held ? 1 : 0, pw.sulfa, pw.morphine);
            pw.healDone = 0;
            pw.healTarget = -1;
            pw.healRevive = false;
            if (bot && pw.selWeapon >= 0) {
                PA_SelectWeapon(pw, pw.selWeapon, "bot heal cancel");
            }
            return;
        }
        if (level.time < pw.healDone) return;
        bool revive = pw.healRevive;
        pw.healDone = 0;
        pw.healTarget = -1;
        pw.healRevive = false;
        if (revive) {
            pw.morphine--;
            pw.reserve[PA_WPN_CORPSMAN_BAG] = pw.morphine;
            PAWeaponState &ps = PA_WeapState(patient->entnum);
            ps.incapacitated = false;
            ps.incapAttacker = -1;
            patient->health = 0; /* grant below is the revive pool */
            PA_SyncClassVars(patient);
        } else {
            pw.sulfa--;
            pw.clip[PA_WPN_CORPSMAN_BAG] = pw.sulfa;
        }
        float amount = PA_ClassCvar("dm_corpsmanHealAmount", 125);
        float before = patient->health;
        patient->health += amount;
        if (patient->health > patient->max_health) {
            patient->health = patient->max_health;
        }
        PA_SyncClassVars(player);
        player->Sound("snd_medic_heal01", CHAN_WEAPON, 1.0f, 300.0f);
        gi.Printf("PA_Class: %s %s %s %.0f->%.0f (+%.0f) "
                  "sulfa=%i morphine=%i\n",
                  player->client ? player->client->pers.netname : "?",
                  revive ? "revived" : "healed",
                  patient->client ? patient->client->pers.netname : "?",
                  before, patient->health, patient->health - before,
                  pw.sulfa, pw.morphine);
        if (!G_IsBot(player->edict)) {
            if (revive) {
                gi.centerprintf(player->edict,
                                "Revived %s  morphine %i",
                                patient->client
                                    ? patient->client->pers.netname
                                    : "?",
                                pw.morphine);
            } else {
                gi.centerprintf(player->edict,
                                "Healed %s (+%.0f)  sulfa %i",
                                patient->client
                                    ? patient->client->pers.netname
                                    : "?",
                                patient->health - before, pw.sulfa);
            }
        }
        if (patient != player && !G_IsBot(patient->edict)) {
            gi.centerprintf(patient->edict,
                            revive ? "Revived by %s"
                                   : "Healed by %s (+%.0f)",
                            player->client
                                ? player->client->pers.netname : "?",
                            patient->health - before);
        }
        pw.nextFire = level.time + def.delay;
        if (bot && pw.selWeapon >= 0) {
            PA_SelectWeapon(pw, pw.selWeapon, "bot heal done");
        }
        return;
    }
    if (level.time < pw.nextFire) return;
    bool newL = (newButtons & BUTTON_ATTACKLEFT) != 0;
    bool newR = (newButtons & BUTTON_ATTACKRIGHT) != 0;
    if (!newL && !newR) return;
    if (newR) {
        /* Alt-Fire: revive first, then heal a teammate */
        Player *down = PA_FindIncap(player, range, fwd);
        if (down) {
            if (pw.selClass != 1) {
                if (!bot) {
                    gi.centerprintf(player->edict,
                                    "Only a corpsman can revive");
                }
                gi.Printf("PA_Class: %s revive denied, not corpsman "
                          "class (pack=%s)\n",
                          player->client ? player->client->pers.netname
                                         : "?",
                          pa_classNames[pw.backpackType]);
                pw.nextFire = level.time + 0.3f;
                return;
            }
            if (pw.morphine <= 0) {
                if (def.noAmmoSound[0]) {
                    player->Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f,
                                  300.0f);
                }
                if (!bot) {
                    gi.centerprintf(player->edict, "No morphine left");
                }
                gi.Printf("PA_Class: %s revive denied, no morphine\n",
                          player->client ? player->client->pers.netname
                                         : "?");
                pw.nextFire = level.time + 0.3f;
                return;
            }
            PA_StartHeal(player, pw, down, false, true);
            return;
        }
        Player *patient = PA_FindPatient(player, range, fwd);
        if (patient) {
            if (pw.sulfa <= 0) {
                if (!bot) {
                    gi.centerprintf(player->edict, "No sulfa left");
                }
                gi.Printf("PA_Class: %s heal denied, no sulfa\n",
                          player->client ? player->client->pers.netname
                                         : "?");
                pw.nextFire = level.time + 0.3f;
                return;
            }
            PA_StartHeal(player, pw, patient, false);
            return;
        }
        if (!bot) {
            gi.centerprintf(player->edict,
                            "No wounded teammate in range");
        }
        pw.nextFire = level.time + 0.3f;
        return;
    }
    /* Fire: heal yourself, corpsman class only */
    if (pw.selClass != 1) {
        if (!bot) {
            gi.centerprintf(player->edict,
                            "Only a corpsman can heal themselves; "
                            "Alt-Fire heals teammates");
        }
        gi.Printf("PA_Class: %s self-heal denied, not corpsman "
                  "class (pack=%s)\n",
                  player->client ? player->client->pers.netname : "?",
                  pa_classNames[pw.backpackType]);
        pw.nextFire = level.time + 0.3f;
        return;
    }
    if (pw.sulfa <= 0) {
        if (def.noAmmoSound[0]) {
            player->Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f, 300.0f);
        }
        if (!bot) gi.centerprintf(player->edict, "No sulfa left");
        gi.Printf("PA_Class: %s heal denied, no sulfa\n",
                  player->client ? player->client->pers.netname : "?");
        pw.nextFire = level.time + 0.3f;
        return;
    }
    if (player->health >= player->max_health) {
        /* COMBATCLASS:HealSelfAlreadyFull */
        if (!bot) {
            gi.centerprintf(player->edict,
                            "You can't heal yourself - you're at "
                            "full health.");
        }
        gi.Printf("PA_Class: %s self-heal denied (full health)\n",
                  player->client ? player->client->pers.netname : "?");
        pw.nextFire = level.time + 0.3f;
        return;
    }
    PA_StartHeal(player, pw, player, true);
}
/* Ammotech resupply: dm_cornucopiaAmmo 1 = every owned gun,
   0 = weapon in hand only; dm_fullRestockAmmo 1 = reserve
   topped to the .hag startammo total, 0 = one clip.
   Class items/grenades are not restocked (no authored
   rule; prevents box->box loops).  Returns rounds granted. */
static int PA_RestockPlayer(Player *player, const char *why)
{
    if (!player || player->IsSpectator() || player->IsDead()) return 0;
    PAWeaponState &st = PA_WeapState(player->entnum);
    bool cornucopia = PA_ClassCvar("dm_cornucopiaAmmo", 1) != 0;
    bool full = PA_ClassCvar("dm_fullRestockAmmo", 1) != 0;
    int granted = 0;
    for (int i = 0; i < 20; i++) {
        if (!PA_Owned(st, i) || !st.init[i]) continue;
        if (!cornucopia && i != st.cur) continue;
        const PAWeaponDef &d = pa_defs[i];
        if (d.clipsize <= 0 || d.startammo <= 0) continue;
        int want = full ? d.startammo - st.clip[i]
                        : st.reserve[i] + d.clipsize;
        if (want > d.startammo - st.clip[i]) {
            want = d.startammo - st.clip[i];
        }
        if (want > st.reserve[i]) {
            granted += want - st.reserve[i];
            st.reserve[i] = want;
        }
    }
    if (granted > 0) {
        gi.Printf("PA_Class: %s restocked +%i rounds (%s) "
                  "cornucopia=%i full=%i\n",
                  player->client ? player->client->pers.netname : "?",
                  granted, why, cornucopia ? 1 : 0, full ? 1 : 0);
        if (!G_IsBot(player->edict)) {
            gi.centerprintf(player->edict, "Ammo resupplied (+%i)",
                            granted);
        }
        player->Sound("m1_snd_pickup_ammo", CHAN_WEAPON, 1.0f,
                      300.0f);
    }
    return granted;
}
static bool PA_ThrowAmmoBox(Player *player, PAWeaponState &pw,
                            const Vector &dir)
{
    const PAWeaponDef &def = pa_defs[pw.cur];
    if (pw.clip[pw.cur] <= 0) return false;
    Vector pos = player->EyePosition() + dir * 16.0f;
    Vector vel = dir * def.proj.speed
                 + Vector(0, 0, def.proj.addVelZ);
    float fuse = def.proj.dmlife > 0 ? def.proj.dmlife
                                     : def.proj.life;
    PAExplosive *ex = PA_SpawnExplosive(
        player, pw.cur, def.proj, pos, vel, fuse, false, false,
        def.name, true);
    if (!ex) return false;
    pw.clip[pw.cur]--;
    pw.nextFire = level.time + def.delay; /* authored 1.5 */
    pw.fireUntil = level.time + 0.367f;
    if (pw.reserve[pw.cur] > 0) {
        PA_StartReload(pw, player, "equip");
    }
    if (def.sound[0]) {
        player->Sound(def.sound, CHAN_WEAPON, 1.0f, 300.0f);
    }
    PA_BumpLocalSeq(player, "pa_vm_kick_seq");
    gi.Printf("PA_Class: %s threw ammo box clip=%i reserve=%i "
              "speed=%.0f fuse=%.1f\n",
              player->client ? player->client->pers.netname : "?",
              pw.clip[pw.cur], pw.reserve[pw.cur], def.proj.speed,
              fuse);
    return true;
}
/* Ammotech MG supply (TUTORIAL:URAmmotech: Alt-Fire
   with the ammo box equipped supplies placed machine
   guns): consume one box, add dm_mgSupplySize (30) to
   the nearest MG reserve within dm_mgUserDistance (64),
   capped at dm_mgSupplyMaxCount (5) supplies.  Mortars
   use dm_artillerySupplySize (1) / MaxCount (5). */
static bool PA_TryMgSupply(Player *player, PAWeaponState &pw)
{
    PA_ScanMachineGuns();
    int best = -1;
    float bestDist = PA_ClassCvar("dm_mgUserDistance", 64);
    for (int i = 0; i < pa_mgCount; i++) {
        float d = (pa_mgs[i].origin - player->origin).length();
        if (d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    if (best < 0) return false;
    if (pw.clip[pw.cur] <= 0) return false;
    PAMg &mg = pa_mgs[best];
    bool mortar = mg.kind == 1;
    int size = (int)PA_ClassCvar(
        mortar ? "dm_artillerySupplySize" : "dm_mgSupplySize",
        mortar ? 1 : 30);
    int maxReserve = size * (int)PA_ClassCvar(
        mortar ? "dm_artillerySupplyMaxCount"
               : "dm_mgSupplyMaxCount", 5);
    if (mg.reserve >= maxReserve) {
        if (!G_IsBot(player->edict)) {
            gi.centerprintf(player->edict,
                            "Machine gun fully supplied");
        }
        gi.Printf("PA_Class: %s MG supply denied, reserve=%i "
                  "max=%i\n",
                  player->client ? player->client->pers.netname : "?",
                  mg.reserve, maxReserve);
        pw.nextFire = level.time + 0.3f;
        return true;
    }
    pw.clip[pw.cur]--;
    mg.reserve += size;
    if (mg.reserve > maxReserve) mg.reserve = maxReserve;
    pw.nextFire = level.time + pa_defs[pw.cur].delay;
    pw.fireUntil = level.time + 0.367f;
    if (pw.reserve[pw.cur] > 0) {
        PA_StartReload(pw, player, "equip");
    }
    gi.Printf("PA_Class: %s supplied MG %s +%i reserve=%i "
              "boxes clip=%i reserve=%i dist=%.0f\n",
              player->client ? player->client->pers.netname : "?",
              mg.def.name, size, mg.reserve, pw.clip[pw.cur],
              pw.reserve[pw.cur], bestDist);
    if (!G_IsBot(player->edict)) {
        gi.centerprintf(player->edict,
                        "Supplied machine gun (+%i)", size);
    }
    return true;
}
/* Engineer mine spotting (global/mp_combat_classes.scr
   engineer_thread, 0.3s cadence there; per-frame here with
   the announced flag): enemy mine within
   dm_landmineMaxSpotDistance x stance mult, looking at it
   within dm_landmineSpottingNarrowness. */
static void PA_TickMineSpot(Player *player, PAWeaponState &pw,
                            const Vector &fwd, int movePosFlags)
{
    if (pw.selClass != 2) return;
    float mult = (movePosFlags & MPF_POSITION_PRONE)
                     ? PA_ClassCvar("dm_landmineSpotMultProne", 1.0f)
                 : (movePosFlags & MPF_POSITION_CROUCHING)
                     ? PA_ClassCvar("dm_landmineSpotMultCrouch", 0.5f)
                     : PA_ClassCvar("dm_landmineSpotMultStand", 0.33f);
    float range = PA_ClassCvar("dm_landmineMaxSpotDistance", 500)
                  * mult;
    float narrow = PA_ClassCvar("dm_landmineSpottingNarrowness",
                                0.85f);
    for (int i = 0; i < 64; i++) {
        PAExplosive *ex = &pa_explosives[i];
        if (!ex->ent || !ex->mine || ex->spotted
            || ex->ownerNum == player->entnum) continue;
        Entity *ownerEnt = G_GetEntity(ex->ownerNum);
        if ((g_gametype->integer == GT_TEAM
             || g_gametype->integer == GT_LIBERATION)
            && ownerEnt && ownerEnt->IsSubclassOfPlayer()
            && PA_SameSide(player,
                           static_cast<Player *>(ownerEnt))) {
            continue; /* friendly mine: already known */
        }
        Vector to = ex->ent->origin - player->EyePosition();
        float dist = to.length();
        if (dist < range && dist > 0.01f
            && (to.x * fwd.x + to.y * fwd.y + to.z * fwd.z) / dist
                   > narrow) {
            ex->spotted = true;
            ex->ent->Sound("landmine_trigger", CHAN_WEAPON, 1.0f,
                           300.0f);
            gi.Printf("PA_Class: %s discovered landmine owner=%i "
                      "dist=%.0f range=%.0f\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      ex->ownerNum, dist, range);
            if (!G_IsBot(player->edict)) {
                /* COMBATCLASS:DiscoveredLandmine */
                gi.centerprintf(player->edict, "Landmine discovered!");
            }
        }
    }
}
/* Mine defuse + bury (TUTORIAL:DefuseMines/HideMine,
   global/landmine.scr hide_mine/defuse): hold Use near a
   mine.  Enemy mine: engineer class defuses in
   dm_landmineDefuseTimeEngineer (4.0); non-engineers
   cannot (dm_landmineDefuseTime -1) unless the server
   sets a time.  Own/team mine: crouch or prone + Use
   for 2s within 57 buries/hides it (visible to the
   owning team only; spotting still exposes it).
   Defusing returns 1 landmine ammo (landmine.scr::defuse)
   to an engineer-pack holder. */
static bool PA_MineFriendly(Player *player, PAExplosive *ex)
{
    if (ex->ownerNum == player->entnum) return true;
    Entity *ownerEnt = G_GetEntity(ex->ownerNum);
    return ownerEnt && ownerEnt->IsSubclassOfPlayer()
           && PA_SameSide(player, static_cast<Player *>(ownerEnt));
}
static void PA_TickDefuse(Player *player, PAWeaponState &pw,
                          int buttons, int newButtons,
                          const Vector &fwd, int movePosFlags)
{
    (void)newButtons;
    bool held = (buttons & BUTTON_USE) != 0;
    bool low = (movePosFlags & (MPF_POSITION_CROUCHING
                                | MPF_POSITION_PRONE)) != 0;
    if (pw.defuseDone || pw.hideDone) {
        bool hiding = pw.hideDone != 0;
        int idx = hiding ? pw.hideMine : pw.defuseMine;
        PAExplosive *ex = idx >= 0 ? &pa_explosives[idx] : NULL;
        bool ok = held && ex && ex->ent && ex->mine
                  && (!hiding || low)
                  && (ex->ent->origin - player->origin).length()
                         <= (hiding ? 57.0f : 64.0f);
        if (!ok) {
            gi.Printf("PA_Class: %s mine %s cancelled\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      hiding ? "hide" : "defuse");
            pw.defuseDone = pw.hideDone = 0;
            pw.defuseMine = pw.hideMine = -1;
            return;
        }
        if (level.time < (hiding ? pw.hideDone : pw.defuseDone)) {
            return;
        }
        pw.defuseDone = pw.hideDone = 0;
        pw.defuseMine = pw.hideMine = -1;
        if (hiding) {
            ex->hidden = true;
            ex->spotted = false;
            gi.Printf("PA_Class: %s hid landmine owner=%i\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      ex->ownerNum);
            if (!G_IsBot(player->edict)) {
                /* COMBATCLASS:HidLandmine */
                gi.centerprintf(player->edict, "landmine hidden!");
            }
            return;
        }
        ex->ent->Sound("landmine_defuse", CHAN_WEAPON, 1.0f, 300.0f);
        ex->ent->PostEvent(EV_Remove, 0);
        ex->ent = NULL;
        ex->stepper = -1;
        {
            /* landmine.scr::defuse grants ammo landmine 1
               unconditionally (pack swap may have taken the
               engineer pack; the class gate is upstream) */
            int mine = PA_PackItem(2, (int)player->GetTeam());
            int have = PA_ItemCount(pw, mine);
            if (have < 8) PA_SetItemCount(pw, mine, have + 1);
        }
        gi.Printf("PA_Class: %s defused landmine\n",
                  player->client ? player->client->pers.netname : "?");
        if (!G_IsBot(player->edict)) {
            /* COMBATCLASS:DefusedLandmine */
            gi.centerprintf(player->edict, "landmine defused!");
        }
        return;
    }
    if (!held) return;
    int best = -1;
    float bestDist = 64.0f;
    for (int i = 0; i < 64; i++) {
        PAExplosive *ex = &pa_explosives[i];
        if (!ex->ent || !ex->mine) continue;
        Vector to = ex->ent->origin - player->origin;
        float dist = to.length();
        if (dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    if (best < 0) return;
    PAExplosive *ex = &pa_explosives[best];
    if (PA_MineFriendly(player, ex)) {
        if (!ex->hidden && low && bestDist < 57.0f) {
            pw.hideMine = best;
            pw.hideDone = level.time + 2.0f;
            gi.Printf("PA_Class: %s burying landmine dist=%.0f "
                      "in 2.0s\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      bestDist);
            if (!G_IsBot(player->edict)) {
                gi.centerprintf(player->edict, "Burying landmine...");
            }
        }
        return;
    }
    float t = pw.selClass == 2
                  ? PA_ClassCvar("dm_landmineDefuseTimeEngineer", 4.0f)
                  : PA_ClassCvar("dm_landmineDefuseTime", -1);
    if (t < 0) {
        if (level.time >= pw.nextFire) {
            pw.nextFire = level.time + 1.0f;
            gi.Printf("PA_Class: %s defuse denied, not engineer\n",
                      player->client ? player->client->pers.netname
                                     : "?");
            if (!G_IsBot(player->edict)) {
                gi.centerprintf(player->edict,
                                "Only engineers can defuse landmines");
            }
        }
        return;
    }
    pw.defuseMine = best;
    pw.defuseDone = level.time + t;
    gi.Printf("PA_Class: %s defusing landmine dist=%.0f in %.1fs\n",
              player->client ? player->client->pers.netname : "?",
              bestDist, t);
    if (!G_IsBot(player->edict)) {
        gi.centerprintf(player->edict, "Defusing landmine...");
    }
}
/* Organic bot support goal (playerbot.cpp State_Idle): the
   movement half PA_BotClassUse never had -- it only acted
   when a patient happened to be within bag range.  A bot
   corpsman now seeks the nearest incapacitated teammate
   (revive, morphine) or badly wounded teammate (heal,
   sulfa); a bot ammotech seeks the nearest manned friendly
   MG whose reserve is below the dm_mgSupply cap.  Retail
   PA had no bots; ranges are bot-only tuning (revive/MG
   3500, heal 2500) and every action at the goal still goes
   through the human mechanism (PA_StartHeal channel /
   PA_TryMgSupply).  kind: 1 revive, 2 heal, 3 MG supply. */
bool PA_BotSupportGoal(int entnum, Vector *goal, int *kind,
                       float *stopDist, int *targetEnt)
{
    *kind = 0;
    *targetEnt = -1;
    if (entnum < 0 || entnum >= game.maxclients) return false;
    gentity_t *be = &g_entities[entnum];
    if (!be->inuse || !be->entity
        || !be->entity->IsSubclassOfPlayer()) return false;
    Player *bot = static_cast<Player *>(be->entity);
    PAWeaponState &pw = PA_WeapState(entnum);
    if (bot->IsSpectator() || bot->deadflag != DEAD_NO
        || pw.incapacitated || pw.mgIndex >= 0) {
        return false;
    }
    if (pw.backpackType == 1 && PA_Owned(pw, PA_WPN_CORPSMAN_BAG)) {
        Player *bestDown = NULL, *bestWounded = NULL;
        float bestDownDist = 3500.0f, bestWoundedDist = 2500.0f;
        for (int c = 0; c < game.maxclients; c++) {
            gentity_t *e = &g_entities[c];
            if (!e->inuse || !e->client || !e->entity
                || !e->entity->IsSubclassOfPlayer()
                || e->entity == bot
                || e->entity->deadflag != DEAD_NO) continue;
            Player *pl = static_cast<Player *>(e->entity);
            if (pl->IsSpectator() || !PA_SameSide(bot, pl)) continue;
            float dist = (pl->origin - bot->origin).length();
            if (PA_WeapState(c).incapacitated) {
                if (pw.selClass == 1 && pw.morphine > 0
                    && dist < bestDownDist) {
                    bestDownDist = dist;
                    bestDown = pl;
                }
            } else if (pw.sulfa > 0
                       && pl->health < pl->max_health * 0.8f
                       && dist < bestWoundedDist) {
                /* another corpsman much closer owns the patient */
                bool claimed = false;
                for (int o = 0; o < game.maxclients && !claimed; o++) {
                    gentity_t *oe = &g_entities[o];
                    if (o == entnum || o == c || !oe->inuse
                        || !oe->entity
                        || !oe->entity->IsSubclassOfPlayer()
                        || oe->entity->deadflag != DEAD_NO) continue;
                    Player *op = static_cast<Player *>(oe->entity);
                    if (!op->IsSpectator() && PA_SameSide(bot, op)
                        && PA_WeapState(o).backpackType == 1
                        && PA_WeapState(o).sulfa > 0
                        && (pl->origin - op->origin).length()
                               < dist - 200.0f) {
                        claimed = true;
                    }
                }
                if (!claimed) {
                    bestWoundedDist = dist;
                    bestWounded = pl;
                }
            }
        }
        Player *patient = bestDown ? bestDown : bestWounded;
        if (patient) {
            *goal = patient->origin;
            *kind = bestDown ? 1 : 2;
            *stopDist = 64.0f;
            *targetEnt = patient->entnum;
            return true;
        }
        return false;
    }
    if (pw.backpackType == 3) {
        int ammo = PA_Owned(pw, PA_WPN_AMMO_AXIS) ? PA_WPN_AMMO_AXIS
                                                  : PA_WPN_AMMO_ALLIED;
        if (!PA_Owned(pw, ammo)
            || pw.clip[ammo] + pw.reserve[ammo] <= 0) {
            return false;
        }
        PA_ScanMachineGuns();
        float bestDist = 3500.0f;
        int best = -1;
        for (int i = 0; i < pa_mgCount; i++) {
            PAMg &mg = pa_mgs[i];
            if (mg.userEnt < 0 || mg.userEnt == entnum) continue;
            gentity_t *ue = &g_entities[mg.userEnt];
            if (!ue->inuse || !ue->entity
                || !ue->entity->IsSubclassOfPlayer()) continue;
            Player *gunner = static_cast<Player *>(ue->entity);
            if (gunner->IsSpectator() || gunner->deadflag != DEAD_NO
                || !PA_SameSide(bot, gunner)) continue;
            bool mortar = mg.kind == 1;
            int size = (int)PA_ClassCvar(
                mortar ? "dm_artillerySupplySize" : "dm_mgSupplySize",
                mortar ? 1 : 30);
            int maxReserve = size * (int)PA_ClassCvar(
                mortar ? "dm_artillerySupplyMaxCount"
                       : "dm_mgSupplyMaxCount", 5);
            if (mg.reserve >= maxReserve) continue;
            float dist = (mg.origin - bot->origin).length();
            if (dist < bestDist) {
                bestDist = dist;
                best = i;
            }
        }
        if (best >= 0) {
            *goal = pa_mgs[best].origin;
            *kind = 3;
            *stopDist = 48.0f;
            *targetEnt = pa_mgs[best].userEnt;
            return true;
        }
    }
    return false;
}
/* Bot class-item use (retail PA had no bots; behaviour is
   the same server mechanism a human drives, opportunistic
   and out of combat): corpsman seeks a wounded teammate
   within dm_corpsmanAttentionDist and heals in bag range,
   or self-heals below 60%; ammotech throws a box to a
   nearby low-reserve teammate; engineer places a mine
   when none of his is nearby.  Reselects the primary
   afterwards so bot fire logic never spams class items. */
static void PA_BotClassUse(Player *player, PAWeaponState &pw,
                           const Vector &fwd)
{
    if (!G_IsBot(player->edict) || pw.reloadDone || pw.chargeStart
        || pw.healDone || level.time < pw.botClassNext
        || level.time < pw.lastShotTime + 2.0f
        || pw.selWeapon < 0) {
        return;
    }
    pw.botClassNext = level.time + 1.0f;
    if (pw.backpackType == 1
        && PA_Owned(pw, PA_WPN_CORPSMAN_BAG)) {
        /* revive first: corpsman class + morphine, in range */
        if (pw.selClass == 1 && pw.morphine > 0) {
            Player *down = PA_FindIncap(player, 100.0f, fwd);
            if (!down) {
                for (int c = 0; c < game.maxclients; c++) {
                    gentity_t *e = &g_entities[c];
                    if (!e->inuse || !e->entity
                        || !e->entity->IsSubclassOfPlayer()
                        || e->entity == player
                        || e->entity->deadflag != DEAD_NO) continue;
                    Player *pl = static_cast<Player *>(e->entity);
                    if (!pl->IsSpectator() && PA_SameSide(player, pl)
                        && PA_WeapState(c).incapacitated
                        && (pl->origin - player->origin).length()
                               < 100.0f) {
                        down = pl;
                        break;
                    }
                }
            }
            if (down) {
                PA_SelectWeapon(pw, PA_WPN_CORPSMAN_BAG, "bot revive");
                PA_StartHeal(player, pw, down, false, true);
                pw.botClassNext = level.time + 5.0f;
                return;
            }
        }
        if (pw.sulfa <= 0) return;
        float attention = PA_ClassCvar("dm_corpsmanAttentionDist",
                                       400);
        Player *patient = PA_FindPatient(player, attention, fwd);
        if (!patient) {
            /* any direction: bot turns are the movement
               system's job; heal only once in bag range */
            for (int c = 0; c < game.maxclients; c++) {
                gentity_t *e = &g_entities[c];
                if (!e->inuse || !e->entity
                    || !e->entity->IsSubclassOfPlayer()
                    || e->entity == player
                    || e->entity->deadflag != DEAD_NO) continue;
                Player *pl = static_cast<Player *>(e->entity);
                if (!pl->IsSpectator() && PA_SameSide(player, pl)
                    && pl->health < pl->max_health
                    && (pl->origin - player->origin).length()
                           < 100.0f) {
                    patient = pl;
                    break;
                }
            }
        }
        if (patient
            && (patient->origin - player->origin).length() < 100.0f) {
            PA_SelectWeapon(pw, PA_WPN_CORPSMAN_BAG, "bot heal");
            PA_StartHeal(player, pw, patient, false);
            pw.botClassNext = level.time + 5.0f;
        } else if (pw.selClass == 1
                   && player->health < player->max_health * 0.6f) {
            PA_SelectWeapon(pw, PA_WPN_CORPSMAN_BAG, "bot self-heal");
            PA_StartHeal(player, pw, player, true);
            pw.botClassNext = level.time + 5.0f;
        }
    } else if (pw.backpackType == 3) {
        int ammo = PA_Owned(pw, PA_WPN_AMMO_AXIS) ? PA_WPN_AMMO_AXIS
                                                  : PA_WPN_AMMO_ALLIED;
        if (!PA_Owned(pw, ammo)
            || pw.clip[ammo] + pw.reserve[ammo] <= 0) {
            return;
        }
        /* manned friendly MG in supply range first: the same
           alt-fire PA_TryMgSupply a human ammotech drives */
        {
            Vector mgGoal;
            int mgKind = 0, mgTarget = -1;
            float mgStop = 0;
            if (PA_BotSupportGoal(player->entnum, &mgGoal, &mgKind,
                                  &mgStop, &mgTarget)
                && mgKind == 3
                && (mgGoal - player->origin).length()
                       < PA_ClassCvar("dm_mgUserDistance", 64)) {
                PA_SelectWeapon(pw, ammo, "bot MG supply");
                if (pw.clip[ammo] <= 0 && pw.reserve[ammo] > 0) {
                    PA_StartReload(pw, player, "bot MG supply equip");
                } else if (PA_TryMgSupply(player, pw)) {
                    gi.Printf("PA_BotSupport: %s supplied manned MG "
                              "(gunner ent %i)\n",
                              player->client
                                  ? player->client->pers.netname : "?",
                              mgTarget);
                    PA_SelectWeapon(pw, pw.selWeapon,
                                    "bot MG supply done");
                }
                pw.botClassNext = level.time + 8.0f;
                return;
            }
        }
        for (int c = 0; c < game.maxclients; c++) {
            gentity_t *e = &g_entities[c];
            if (!e->inuse || !e->entity
                || !e->entity->IsSubclassOfPlayer()
                || e->entity == player
                || e->entity->deadflag != DEAD_NO) continue;
            Player *pl = static_cast<Player *>(e->entity);
            if (pl->IsSpectator() || !PA_SameSide(player, pl)
                || PA_WeapState(c).incapacitated) {
                continue;
            }
            Vector to = pl->origin - player->origin;
            float dist = to.length();
            if (dist > 300.0f || dist < 0.01f) continue;
            PAWeaponState &ts = PA_WeapState(pl->entnum);
            if (ts.cur >= 20
                || ts.reserve[ts.cur] >= pa_defs[ts.cur].clipsize) {
                continue;
            }
            PA_SelectWeapon(pw, ammo, "bot resupply");
            if (pw.clip[ammo] <= 0 && pw.reserve[ammo] > 0) {
                PA_StartReload(pw, player, "bot equip");
            } else {
                Vector dir = to * (1.0f / dist);
                dir.z = 0.25f; /* lob onto the teammate */
                dir.normalize();
                PA_ThrowAmmoBox(player, pw, dir);
                PA_SelectWeapon(pw, pw.selWeapon, "bot resupply done");
            }
            pw.botClassNext = level.time + 10.0f;
            break;
        }
    } else if (pw.backpackType == 2) {
        int mine = PA_Owned(pw, PA_WPN_MINE_AXIS) ? PA_WPN_MINE_AXIS
                                                  : PA_WPN_MINE_ALLIED;
        if (!PA_Owned(pw, mine)
            || pw.clip[mine] + pw.reserve[mine] <= 0) {
            return;
        }
        int own = 0;
        bool near = false;
        for (int i = 0; i < 64; i++) {
            PAExplosive *ex = &pa_explosives[i];
            if (ex->ent && ex->mine && ex->ownerNum == player->entnum) {
                own++;
                if ((ex->ent->origin - player->origin).length()
                    < 200.0f) {
                    near = true;
                }
            }
        }
        if (near || own >= 8) return;
        PA_SelectWeapon(pw, mine, "bot mine");
        Vector at = player->origin + fwd * 48.0f;
        trace_t dn = G_Trace(at + Vector(0, 0, 32), vec_zero,
                             vec_zero, at - Vector(0, 0, 256), player,
                             MASK_PLAYERSOLID, false, "PA bot mine");
        if (dn.fraction < 1.0f) at = dn.endpos;
        PAExplosive *ex = PA_SpawnExplosive(
            player, mine, pa_defs[mine].proj, at + Vector(0, 0, 4),
            vec_zero, 0, true);
        if (ex) {
            if (pw.clip[mine] > 0) pw.clip[mine]--;
            else pw.reserve[mine]--;
            if (pw.clip[mine] <= 0 && pw.reserve[mine] > 0) {
                pw.clip[mine] = 1;
                pw.reserve[mine]--;
            }
            player->Sound("landmine_place", CHAN_WEAPON, 1.0f, 300.0f);
            gi.Printf("PA_Class: bot %s placed landmine at "
                      "(%.0f %.0f %.0f) clip=%i reserve=%i\n",
                      player->client ? player->client->pers.netname
                                     : "?",
                      at.x, at.y, at.z, pw.clip[mine],
                      pw.reserve[mine]);
        }
        PA_SelectWeapon(pw, pw.selWeapon, "bot mine done");
        pw.botClassNext = level.time + 30.0f;
    }
}


/* Verification staging (like pa_bottest / pa_obj_sub):
   pa_class_test status|wound [hp]|down|drop|givepack <class>|
   stage.  stage freezes bots, lines them up in front of
   the caller, wounds the nearest teammate and downs the
   next one so heal/revive/backpack flows can be driven
   from a client cfg at 16:9 and 4:3. */
static void PA_ClassTestStatus(void)
{
    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *e = &g_entities[i];
        if (!e->inuse || !e->client || !e->entity
            || !e->entity->IsSubclassOfPlayer()) continue;
        Player *pl = static_cast<Player *>(e->entity);
        PAWeaponState &st = PA_WeapState(i);
        gi.Printf("PA_ClassTest: %s team=%i class=%s pack=%s "
                  "health=%.0f/%.0f incap=%i bleeding=%i bandaged=%i "
                  "sulfa=%i morphine=%i "
                  "packs=%i cur=%i origin=(%.0f %.0f %.0f) bot=%i spec=%i dead=%i buttons=%i\n",
                  e->client->pers.netname, (int)pl->GetTeam(),
                  st.selClass >= 0 ? pa_classNames[st.selClass]
                                   : "?",
                  pa_classNames[st.backpackType], pl->health,
                  pl->max_health, st.incapacitated ? 1 : 0,
                  st.bleeding ? 1 : 0, st.bandaged ? 1 : 0,
                  st.sulfa, st.morphine, st.explosivePacks, st.cur,
                  pl->origin.x, pl->origin.y, pl->origin.z,
                  G_IsBot(e) ? 1 : 0, pl->IsSpectator() ? 1 : 0,
                  (int)pl->deadflag, pl->GetButtons());
    }
    gi.Printf("PA_ClassTest: dropped backpacks=%i\n",
              PA_BackpackCount());
    for (int i = 0; i < 64; i++) {
        PAExplosive *ex = &pa_explosives[i];
        if (!ex->ent) continue;
        gi.Printf("PA_ClassTest: explosive %i %s mine=%i "
                  "owner=%i origin=(%.0f %.0f %.0f) hidden=%i "
                  "stepper=%i noose=%.0f settled=%i age=%.1f\n",
                  i, ex->label, ex->mine ? 1 : 0, ex->ownerNum,
                  ex->ent->origin.x, ex->ent->origin.y,
                  ex->ent->origin.z, ex->hidden ? 1 : 0,
                  ex->stepper, ex->noose, ex->settled ? 1 : 0,
                  level.time - ex->born);
    }
}
static void PA_ClassTestDamage(Player *victim, Player *attacker,
                               int mod)
{
    victim->CancelInvulnerable(); // spawn protection
    Event *ev = new Event(EV_Damage, 10);
    ev->AddEntity(attacker ? attacker : victim);
    ev->AddFloat(1000.0f); // ArmorDamage reads GetFloat(2)
    ev->AddEntity(attacker ? attacker : victim);
    ev->AddVector(victim->origin);
    ev->AddVector(Vector(1, 0, 0));
    ev->AddVector(Vector(0, 0, 1));
    ev->AddInteger(0);
    ev->AddInteger(0);
    ev->AddInteger(mod);
    ev->AddInteger(HITLOC_GENERAL);
    victim->ProcessEvent(ev);
    gi.Printf("PA_ClassTest: damage %s health=%.0f incap=%i "
              "spec=%i dead=%i takedamage=%i\n",
              victim->client ? victim->client->pers.netname : "?",
              victim->health,
              PA_WeapState(victim->entnum).incapacitated ? 1 : 0,
              victim->IsSpectator() ? 1 : 0, (int)victim->deadflag,
              (int)victim->takedamage);
}
qboolean PA_ClassTestCommand(gentity_t *ent)
{
    Player *me = ent && ent->entity && ent->entity->IsSubclassOfPlayer()
                     ? static_cast<Player *>(ent->entity) : NULL;
    if (!me) {
        // Local listen-server cfg runs as server console
        // (ent NULL): stage around the first human player.
        for (int i = 0; i < game.maxclients && !me; i++) {
            gentity_t *e = &g_entities[i];
            if (e->inuse && e->client && !G_IsBot(e) && e->entity
                && e->entity->IsSubclassOfPlayer()) {
                me = static_cast<Player *>(e->entity);
            }
        }
    }
    const char *arg = gi.Argc() > 1 ? gi.Argv(1) : "status";
    if (!Q_stricmp(arg, "status")) {
        PA_ClassTestStatus();
        return qtrue;
    }
    if (!me) {
        gi.Printf("pa_class_test: caller is not a player\n");
        return qfalse;
    }
    if (!Q_stricmp(arg, "wound")) {
        float hp = gi.Argc() > 2 ? atof(gi.Argv(2)) : 40.0f;
        me->health = hp;
        gi.Printf("PA_ClassTest: %s health=%.0f\n",
                  me->client->pers.netname, me->health);
    } else if (!Q_stricmp(arg, "down")) {
        PA_ClassTestDamage(me, NULL, MOD_BULLET);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "drop")) {
        PA_DropBackpack(me, false);
        PA_GivePack(me, 0, NULL);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "givepack") && gi.Argc() > 2) {
        int cls = PA_ParseClass(gi.Argv(2));
        if (cls >= 0) PA_GivePack(me, cls, NULL);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "equip")) {
        PAWeaponState &st = PA_WeapState(me->entnum);
        int item = PA_PackItem(st.backpackType, (int)me->GetTeam());
        if (item >= 0 && PA_Owned(st, item)) {
            PA_SelectWeapon(st, item, "pa_class_test equip");
        }
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "press") && gi.Argc() > 2) {
        PAWeaponState &st = PA_WeapState(me->entnum);
        const char *b = gi.Argv(2);
        st.testButtons = !Q_stricmp(b, "left") ? BUTTON_ATTACKLEFT
                         : !Q_stricmp(b, "right") ? BUTTON_ATTACKRIGHT
                         : !Q_stricmp(b, "use") ? BUTTON_USE : 0;
        float secs = gi.Argc() > 3 ? atof(gi.Argv(3)) : 4.0f;
        st.testHoldUntil = level.time + secs;
        st.testPressed = false;
        gi.Printf("PA_ClassTest: press %s hold %.1fs buttons=%i time=%.1f\n",
                  b, secs, st.testButtons, level.time);
    } else if (!Q_stricmp(arg, "bandage")) {
        PA_BandageCommand(ent);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "stance") && gi.Argc() > 2) {
        const char *s = gi.Argv(2);
        me->m_iPAStancePending = !Q_stricmp(s, "crouch") ? 1
                                 : !Q_stricmp(s, "prone") ? 2
                                 : !Q_stricmp(s, "stand") ? 3 : 0;
        gi.Printf("PA_ClassTest: stance %s pending=%i\n", s,
                  me->m_iPAStancePending);
    } else if (!Q_stricmp(arg, "forward") && gi.Argc() > 2) {
        Vector fwd, right, up;
        Vector(0, me->client->ps.viewangles[1], 0)
            .AngleVectors(&fwd, &right, &up);
        fwd.z = 0;
        fwd.normalize();
        me->setOrigin(me->origin + fwd * atof(gi.Argv(2))
                      + Vector(0, 0, 8));
        me->velocity = vec_zero;
        gi.Printf("PA_ClassTest: forward %s origin=(%.0f %.0f %.0f)\n",
                  gi.Argv(2), me->origin.x, me->origin.y,
                  me->origin.z);
    } else if (!Q_stricmp(arg, "clear")) {
        int n = 0;
        for (int i = 0; i < 64; i++) {
            PAExplosive *ex = &pa_explosives[i];
            if (!ex->ent) continue;
            ex->ent->setSolidType(SOLID_NOT);
            ex->ent->PostEvent(EV_Remove, 0);
            ex->ent = NULL;
            ex->stepper = -1;
            n++;
        }
        gi.Printf("PA_ClassTest: cleared %i explosives\n", n);
    } else if (!Q_stricmp(arg, "explosive") && gi.Argc() > 4) {
        /* explosive mine|satchel enemy|own <dist>: stage a
           live charge that far in front of the caller, owned
           by an enemy bot (or the caller), at floor height,
           so defuse/bury/stepped/satchel paths can be driven
           from a cfg.  Mine arms after the retail 1.2s;
           satchel fuse is the authored dmlife. */
        bool mine = !Q_stricmp(gi.Argv(2), "mine");
        bool own = !Q_stricmp(gi.Argv(3), "own");
        float dist = atof(gi.Argv(4));
        Player *owner = own ? me : NULL;
        for (int i = 0; i < game.maxclients && !owner; i++) {
            gentity_t *e = &g_entities[i];
            if (e->inuse && e->client && G_IsBot(e) && e->entity
                && e->entity->IsSubclassOfPlayer()) {
                Player *bot = static_cast<Player *>(e->entity);
                if (!bot->IsSpectator()
                    && bot->deadflag == DEAD_NO
                    && (int)bot->GetTeam() != (int)me->GetTeam()) {
                    owner = bot;
                }
            }
        }
        if (!owner) owner = me;
        Vector fwd, right, up;
        Vector(0, me->client->ps.viewangles[1], 0)
            .AngleVectors(&fwd, &right, &up);
        fwd.z = 0;
        fwd.normalize();
        Vector at = me->origin + fwd * dist;
        trace_t dn = G_Trace(at + Vector(0, 0, 32), vec_zero,
                             vec_zero, at - Vector(0, 0, 256), me,
                             MASK_PLAYERSOLID, false,
                             "PA class test explosive");
        if (dn.fraction < 1.0f) at = dn.endpos;
        int wpn = mine ? PA_PackItem(2, (int)owner->GetTeam())
                       : PA_WPN_SATCHEL;
        float fuse = mine ? 0
                          : (pa_defs[wpn].proj.dmlife > 0
                                 ? pa_defs[wpn].proj.dmlife
                                 : pa_defs[wpn].proj.life);
        PAExplosive *ex = PA_SpawnExplosive(
            owner, wpn, pa_defs[wpn].proj,
            at + Vector(0, 0, 4), vec_zero, fuse, mine);
        gi.Printf("PA_ClassTest: staged %s %s dist=%.0f "
                  "owner=%s at=(%.0f %.0f %.0f) fuse=%.1f ok=%i\n",
                  mine ? "mine" : "satchel",
                  own ? "own" : "enemy", dist,
                  owner->client ? owner->client->pers.netname
                                : "?",
                  at.x, at.y, at.z, fuse, ex ? 1 : 0);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "objective")) {
        extern bool PA_Invasion_TeleportToDestroy(int entnum);
        PA_Invasion_TeleportToDestroy(me->entnum);
        PA_ClassTestStatus();
    } else if (!Q_stricmp(arg, "stage")) {
        Vector fwd, right, up;
        Vector(0, me->client->ps.viewangles[1], 0)
            .AngleVectors(&fwd, &right, &up);
        fwd.z = 0;
        fwd.normalize();
        right.z = 0;
        right.normalize();
        gi.cvar_set("g_bot_manualmove", "1");
        if (me->IsSpectator()) {
            // Sandbox join flow can leave the local player
            // spectating; staging needs a live body.  Run
            // stage again after respawn to re-line the bots.
            me->EndSpectator();
            if (me->deadflag) me->deadflag = DEAD_DEAD;
            me->PostEvent(EV_Player_Respawn, 0);
            gi.Printf("PA_ClassTest: caller was spectator, "
                      "respawning\n");
        }
        int n = 0, wounded = 0, downed = 0;
        for (int i = 0; i < game.maxclients; i++) {
            gentity_t *e = &g_entities[i];
            if (!e->inuse || !e->client || !G_IsBot(e) || !e->entity
                || !e->entity->IsSubclassOfPlayer()) continue;
            Player *bot = static_cast<Player *>(e->entity);
            if (bot->IsSpectator() || bot->deadflag != DEAD_NO) {
                continue;
            }
            bool mate = (int)bot->GetTeam() == (int)me->GetTeam();
            float side = mate ? (wounded ? 35.0f : -35.0f)
                              : (float)(n - 2) * 60.0f;
            float ahead = mate ? 55.0f : 160.0f;
            bot->setOrigin(me->origin + fwd * ahead
                           + right * side + Vector(0, 0, 8));
            bot->velocity = vec_zero;
            // Drain reserves so an ammobox pickup can grant.
            for (int w = 0; w < 20; w++) {
                PA_WeapState(i).reserve[w] = 0;
            }
            bot->SetViewAngles(Vector(0, me->client->ps.viewangles[1]
                                             + 180.0f, 0));
            if ((int)bot->GetTeam() == (int)me->GetTeam()
                && !PA_WeapState(i).incapacitated) {
                if (!wounded) {
                    bot->health = 40;
                    wounded = 1;
                    gi.Printf("PA_ClassTest: staged wounded teammate "
                              "%s health=40\n",
                              e->client->pers.netname);
                } else if (!downed) {
                    PA_ClassTestDamage(bot, NULL, MOD_BULLET);
                    downed = 1;
                    gi.Printf("PA_ClassTest: staged incapacitated "
                              "teammate %s\n",
                              e->client->pers.netname);
                }
            }
            n++;
        }
        gi.Printf("PA_ClassTest: staged %i bots wounded=%i "
                  "downed=%i\n", n, wounded, downed);
        PA_ClassTestStatus();
    } else {
        gi.Printf("usage: pa_class_test status|wound [hp]|down|"
                  "drop|givepack <class>|stage|press <btn> [s]|"
                  "explosive mine|satchel enemy|own <dist>|clear|"
                  "forward <u>|stance crouch|prone|stand|bandage\n");
        return qfalse;
    }
    return qtrue;
}

/* Current authored spread (world units at bulletrange), mirroring
   Weapon::GetSpreadFactor + firespreadmult: lerp min->max by
   speed/top-speed, stance selects the spread set, firing adds
   fireAdd per shot decaying at fireFalloff/s (reset after
   fireTimeCap without a shot), total scaled by 1+fireMult.
   Drives both BulletAttack and STAT_PA_SPREAD (dynamic crosshair),
   so the reticle expansion matches the actual shot cone. */
static float PA_CurrentSpread(PAWeaponState &st, const PAWeaponDef &d,
                              float speed, int movePosFlags, float now)
{
    if (d.fireAdd != 0) {
        if (now - st.lastShotTime > d.fireTimeCap) {
            st.fireMult = 0;
        } else if (now > st.fireMultTime) {
            st.fireMult -= (now - st.fireMultTime) * d.fireFalloff;
            if (st.fireMult < 0) st.fireMult = 0;
        }
        st.fireMultTime = now;
    }
    float mn = d.spreadMin, mx = d.spreadMax;
    if ((movePosFlags & MPF_POSITION_PRONE) && d.proneMax > 0) {
        mn = d.proneMin; mx = d.proneMax;
    } else if ((movePosFlags & MPF_POSITION_CROUCHING) && d.crouchMax > 0) {
        mn = d.crouchMin; mx = d.crouchMax;
    }
    float factor = sv_runspeed && sv_runspeed->value > 0
                       ? speed / sv_runspeed->value : 0;
    if (factor > 1) factor = 1;
    if (factor < 0) factor = 0;
    return (mn + (mx - mn) * factor) * (1.0f + st.fireMult);
}

const Vector power_color(0.0, 1.0, 0.0);
const Vector acolor(1.0, 1.0, 1.0);
const Vector bcolor(1.0, 0.0, 0.0);

ScriptDelegate Player::scriptDelegate_connected("player_connected", "Sent once when the player connected");
ScriptDelegate Player::scriptDelegate_disconnecting("player_disconnecting", "The player is disconnecting");
ScriptDelegate Player::scriptDelegate_spawned("player_spawned", "The player has spawned");
ScriptDelegate Player::scriptDelegate_damage("player_damaged", "The player got hit");
ScriptDelegate Player::scriptDelegate_kill("player_killed", "The player got killed");
ScriptDelegate Player::scriptDelegate_textMessage("player_textMessage", "The player just sent a text message");

//
// mohaas 2.0 and above
//
const char *pInstantMsgEng[6][9] = {
    {"Good job team!",
     "Alright!", "We've done it!",
     "Wooohoo!", "Objective achieved.",
     "We've completed an objective.", "We've lost an objective!",
     "The enemy has overrun our objective!", NULL},
    {"Squad, move in!",
     "Squad, fall back!", "Squad, attack right flank!",
     "Squad, attack left flank!", "Squad, hold this position!",
     "Squad, covering fire!", "Squad, regroup!",
     "Squad, split up!", NULL},
    {"Cover me!",
     "I'll cover you!", "Follow me!",
     "You take point.", "Taking Fire!  Need some help!",
     "Get ready to move in on my signal.", "Attack!",
     "Open fire!", NULL},
    {"Yes sir!",
     "No sir!", "Enemy Spotted.",
     "Sniper!", "Grenade! Take Cover!",
     "Area Clear.", "Thanks.",
     "I owe you one.", NULL},
    {"Who wants more?!",
     "Never send boys to do a man's job.", "This is too easy!",
     "You mess with the best, you die like the rest.", "Watch that friendly fire!",
     "Hey!  I'm on your team!", "Come on out you cowards!",
     "Where are you hiding?", NULL},
    // Added in 2.30
    {"Guard our jail!",
     "Capture the enemy jail!", "I'm defending our jail!",
     "I'm attacking the enemy jail!", "Rescue the Prisoners!",
     "The enemy is attacking our jail!"}
};

//
// for mohaa version 1.11 and below
//
const char *pInstantMsgEng_ver6[5][9] = {
    {"Squad, move in!",
     "Squad, fall back!", "Squad, attack right flank!",
     "Squad, attack left flank!", "Squad, hold this position!",
     "Squad, covering fire!", "Squad, regroup!",
     "", ""},
    {
     "Cover me!", "I'll cover you!",
     "Follow me!", "You take point.",
     "You take the lead.", "Taking Fire!  Need some help!",
     "Charge!", "Attack!",
     "Open fire!", },
    {
     "Yes sir!", "No sir!",
     "Enemy Spotted.", "Sniper!",
     "Grenade! Take Cover!", "Area Clear.",
     "Great Shot!", "Thanks.",
     "I owe you one.", },
    {
     "Is that all you've got?", "I think they are all out of real men!",
     "Go on and run, you yellow-bellies!", "They're a bunch of cowards!",
     "Come back when you've had some target practice!", "Come prepared next time!",
     "Try again!", "I've seen French school girls shoot better!",
     "That made a mess.", },
    {"He's going to get us killed!",
     "A lot of good men are going to die because of his poor leadership", "Good riddance!",
     "That guy is going to get us all killed!", "Hey buddy, get down!",
     "Stay out of my foxhole, pal!", "Find your own hiding place!",
     "Get out of my way!", ""}
};

Event EV_Player_DumpState
(
    "state",
    EV_CHEAT,
    NULL,
    NULL,
    "Dumps the player's state to the console.",
    EV_NORMAL
);
Event EV_Player_ForceTorsoState
(
    "forcetorsostate",
    EV_DEFAULT,
    "s",
    "torsostate",
    "Force the player's torso to a certain state",
    EV_NORMAL
);
Event EV_Player_ForceLegsState
(
    "forcelegsstate",
    EV_DEFAULT,
    "s",
    "legsstate",
    "Force the player's legs to a certain state",
    EV_NORMAL
);
Event EV_Player_GiveAllCheat
(
    "wuss",
    EV_CONSOLE | EV_CHEAT,
    NULL,
    NULL,
    "Gives player all weapons.",
    EV_NORMAL
);
Event EV_Player_GiveNewWeaponsCheat
(
    "giveweapon",
    EV_CONSOLE | EV_CHEAT,
    "s",
    "weapon_name",
    "Gives player all weapons.",
    EV_NORMAL
);
Event EV_Player_EndLevel
(
    "endlevel",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called when the player gets to the end of the level.",
    EV_NORMAL
);
Event EV_Player_DevGodCheat
(
    "dog",
    EV_CHEAT | EV_CONSOLE,
    "I",
    "god_mode",
    "Sets the god mode cheat or toggles it.",
    EV_NORMAL
);
Event EV_Player_FullHeal
(
    "fullheal",
    EV_CHEAT | EV_CONSOLE,
    NULL,
    NULL,
    "Heals player.",
    EV_NORMAL
);
Event EV_Player_DevNoTargetCheat
(
    "notarget",
    EV_CHEAT,
    NULL,
    NULL,
    "Toggles the notarget cheat.",
    EV_NORMAL
);
Event EV_Player_DevNoClipCheat
(
    "noclip",
    EV_CHEAT | EV_CONSOLE,
    NULL,
    NULL,
    "Toggles the noclip cheat.",
    EV_NORMAL
);
Event EV_Player_PrevItem
(
    "invprev",
    EV_CONSOLE,
    NULL,
    NULL,
    "Cycle to player's previous item.",
    EV_NORMAL
);
Event EV_Player_NextItem
(
    "invnext",
    EV_CONSOLE,
    NULL,
    NULL,
    "Cycle to player's next item.",
    EV_NORMAL
);
Event EV_Player_PrevWeapon
(
    "weapprev",
    EV_CONSOLE,
    NULL,
    NULL,
    "Cycle to player's previous weapon.",
    EV_NORMAL
);
Event EV_Player_NextWeapon
(
    "weapnext",
    EV_CONSOLE,
    NULL,
    NULL,
    "Cycle to player's next weapon.",
    EV_NORMAL
);
Event EV_Player_DropWeapon
(
    "weapdrop",
    EV_CONSOLE,
    NULL,
    NULL,
    "Drops the player's current weapon.",
    EV_NORMAL
);
Event EV_Player_Reload
(
    "reload",
    EV_CONSOLE,
    NULL,
    NULL,
    "Reloads the player's weapon",
    EV_NORMAL
);
Event EV_Player_CorrectWeaponAttachments
(
    "correctweaponattachments",
    EV_CONSOLE,
    NULL,
    NULL,
    "makes sure the weapons is properly attached when interrupting a reload",
    EV_NORMAL
);
Event EV_Player_GiveCheat
(
    "give",
    EV_CONSOLE | EV_CHEAT,
    "sI",
    "name amount",
    "Gives the player the specified thing (weapon, ammo, item, etc.) and optionally the amount.",
    EV_NORMAL
);
Event EV_Player_GiveWeaponCheat
(
    "giveweapon",
    EV_CONSOLE | EV_CHEAT,
    "s",
    "weapon_name",
    "Gives the player the specified weapon.",
    EV_NORMAL
);
Event EV_Player_GameVersion
(
    "gameversion",
    EV_CONSOLE,
    NULL,
    NULL,
    "Prints the game version.",
    EV_NORMAL
);
Event EV_Player_Fov
(
    "fov",
    EV_CONSOLE,
    "F",
    "fov",
    "Sets the fov.",
    EV_NORMAL
);
Event EV_Player_Dead
(
    "dead",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called when the player is dead.",
    EV_NORMAL
);
Event EV_Player_SpawnEntity
(
    "spawn",
    EV_CHEAT,
    "sSSSSSSSS",
    "entityname keyname1 value1 keyname2 value2 keyname3 value3 keyname4 value4",
    "Spawns an entity.",
    EV_NORMAL
);
Event EV_Player_SpawnActor
(
    "actor",
    EV_CHEAT,
    "sSSSSSSSS",
    "modelname keyname1 value1 keyname2 value2 keyname3 value3 keyname4 value4",
    "Spawns an actor.",
    EV_NORMAL
);
Event EV_Player_Respawn
(
    "respawn",
    EV_DEFAULT,
    NULL,
    NULL,
    "Respawns the player.",
    EV_NORMAL
);
Event EV_Player_TestThread
(
    "testthread",
    EV_CHEAT,
    "sS",
    "scriptfile label",
    "Starts the named thread at label if provided.",
    EV_NORMAL
);
Event EV_Player_PowerupTimer
(
    "poweruptimer",
    EV_DEFAULT,
    "ii",
    "poweruptimer poweruptype",
    "Sets the powerup timer and powerup type.",
    EV_NORMAL
);
Event EV_Player_UpdatePowerupTimer
(
    "updatepoweruptime",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called once a second to decrement powerup time.",
    EV_NORMAL
);
Event EV_Player_ResetState
(
    "resetstate",
    EV_CHEAT,
    NULL,
    NULL,
    "Reset the player's state table.",
    EV_NORMAL
);
Event EV_Player_WhatIs
(
    "whatis",
    EV_CHEAT,
    "i",
    "entity_number",
    "Prints info on the specified entity.",
    EV_NORMAL
);
Event EV_Player_ActorInfo
(
    "actorinfo",
    EV_CHEAT,
    "i",
    "actor_number",
    "Prints info on the specified actor.",
    EV_NORMAL
);
Event EV_Player_KillEnt
(
    "killent",
    EV_CHEAT,
    "i",
    "entity_number",
    "Kills the specified entity.",
    EV_NORMAL
);
// Changed in OPM
//  Allow including/excluding sub-classes
Event EV_Player_KillClass
(
    "killclass",
    EV_CHEAT,
    "sIB",
    "classname except_entity_number include_subclasses",
    "Kills all of the entities in the specified class. Kills subclasses by default.",
    EV_NORMAL
);
Event EV_Player_RemoveEnt
(
    "removeent",
    EV_CHEAT,
    "i",
    "entity_number",
    "Removes the specified entity.",
    EV_NORMAL
);
// Changed in OPM
//  Allow including/excluding sub-classes
Event EV_Player_RemoveClass
(
    "removeclass",
    EV_CHEAT,
    "sIB",
    "classname except_entity_number include_subclasses",
    "Removes all of the entities in the specified class. Removes sub-classes by default.",
    EV_NORMAL
);
Event EV_Player_Jump
(
    "jump",
    EV_DEFAULT,
    "f",
    "height",
    "Makes the player jump.",
    EV_NORMAL
);
Event EV_Player_AnimLoop_Torso
(
    "animloop_torso",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called when the torso animation has finished.",
    EV_NORMAL
);
Event EV_Player_AnimLoop_Legs
(
    "animloop_legs",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called when the legs animation has finished.",
    EV_NORMAL
);
Event EV_Player_AnimLoop_Pain // Added in 2.0
(
    "animloop_pain",
    EV_DEFAULT,
    NULL,
    NULL,
    "Called when the pain animation has finished.",
    EV_NORMAL
);
Event EV_Player_DoUse
(
    "usestuff",
    EV_DEFAULT,
    NULL,
    NULL,
    "Makes the player try to use whatever is in front of her.",
    EV_NORMAL
);
Event EV_Player_ListInventory
(
    "listinventory",
    EV_CONSOLE,
    NULL,
    NULL,
    "List of the player's inventory.",
    EV_NORMAL
);
Event EV_Player_ActivateShield
(
    "activateshield",
    EV_DEFAULT,
    NULL,
    NULL,
    "Activates the player's shield",
    EV_NORMAL
);
Event EV_Player_DeactivateShield
(
    "deactivateshield",
    EV_DEFAULT,
    NULL,
    NULL,
    "Deactivates the player's shield",
    EV_NORMAL
);
Event EV_Player_Turn
(
    "turn",
    EV_DEFAULT,
    "f",
    "yawangle",
    "Causes player to turn the specified amount.",
    EV_NORMAL
);
Event EV_Player_TurnUpdate
(
    "turnupdate",
    EV_DEFAULT,
    "ff",
    "yaw timeleft",
    "Causes player to turn the specified amount.",
    EV_NORMAL
);
Event EV_Player_TurnLegs
(
    "turnlegs",
    EV_DEFAULT,
    "f",
    "yawangle",
    "Turns the players legs instantly by the specified amount.",
    EV_NORMAL
);
Event EV_Player_NextPainTime(
    "nextpaintime",
    EV_DEFAULT,
    "f",
    "seconds",
    "Set the next time the player experiences pain (Current time + seconds specified).",
    EV_NORMAL
);

Event EV_Player_FinishUseAnim
(
    "finishuseanim",
    EV_DEFAULT,
    NULL,
    NULL,
    "Fires off all targets associated with a particular useanim.",
    EV_NORMAL
);
Event EV_Player_Holster
(
    "holster",
    EV_CONSOLE,
    NULL,
    NULL,
    "Holsters all wielded weapons, or unholsters previously put away weapons",
    EV_NORMAL
);
Event EV_Player_SafeHolster
(
    "safeholster",
    EV_CONSOLE,
    "b",
    "putaway",
    "Holsters all wielded weapons, or unholsters previously put away weapons\n"
    "preserves state, so it will not holster or unholster unless necessary",
    EV_NORMAL
);
Event EV_Player_SafeZoom
(
    "safezoom",
    EV_DEFAULT,
    "b",
    "zoomin",
    "0 turns off zoom,"
    "and 1 returns zoom to previous setting"
);
Event EV_Player_ZoomOff
(
    "zoomoff",
    EV_DEFAULT,
    NULL,
    NULL,
    "makes sure that zoom is off",
    EV_NORMAL
);
Event EV_Player_StartUseObject
(
    "startuseobject",
    EV_DEFAULT,
    NULL,
    NULL,
    "starts up the useobject's animations.",
    EV_NORMAL
);
Event EV_Player_FinishUseObject
(
    "finishuseobject",
    EV_DEFAULT,
    NULL,
    NULL,
    "Fires off all targets associated with a particular useobject.",
    EV_NORMAL
);
Event EV_Player_WatchActor
(
    "watchactor",
    EV_DEFAULT,
    "e",
    "actor_to_watch",
    "Makes the player's camera watch the specified actor.",
    EV_NORMAL
);
Event EV_Player_StopWatchingActor
(
    "stopwatchingactor",
    EV_DEFAULT,
    "e",
    "actor_to_stop_watching",
    "Makes the player's camera stop watching the specified actor.",
    EV_NORMAL
);
Event EV_Player_SetDamageMultiplier
(
    "damage_multiplier",
    EV_DEFAULT,
    "f",
    "damage_multiplier",
    "Sets the current damage multiplier",
    EV_NORMAL
);
Event EV_Player_WaitForState
(
    "waitForState",
    EV_DEFAULT,
    "s",
    "stateToWaitFor",
    "When set, the player will clear waitforplayer when this state is hit\n"
    "in the legs or torso.",
    EV_NORMAL
);
Event EV_Player_LogStats
(
    "logstats",
    EV_CHEAT,
    "b",
    "state",
    "Turn on/off the debugging playlog",
    EV_NORMAL
);
Event EV_Player_TakePain
(
    "takepain",
    EV_DEFAULT,
    "b",
    "bool",
    "Set whether or not to take pain",
    EV_NORMAL
);
Event EV_Player_SkipCinematic
(
    "skipcinematic",
    EV_CONSOLE,
    NULL,
    NULL,
    "Skip the current cinematic",
    EV_NORMAL
);
Event EV_Player_ResetHaveItem
(
    "resethaveitem",
    EV_CONSOLE,
    "s",
    "weapon_name",
    "Resets the game var that keeps track that we have gotten this weapon",
    EV_NORMAL
);
Event EV_Player_ModifyHeight
(
    "modheight",
    EV_DEFAULT,
    "s",
    "height",
    "change the maximum height of the player\ncan specify 'stand', 'duck' or 'prone'.",
    EV_NORMAL
);
 // Added in 2.40
Event EV_Player_ModifyHeightFloat
(
    "modheightfloat",
     EV_DEFAULT,
     "ff",
     "height max_z",
     "Specify the view height of the player and the height of his bounding box.",
     EV_NORMAL
);
Event EV_Player_SetMovePosFlags
(
    "moveposflags",
    EV_DEFAULT,
    "sS",
    "position movement",
    "used by the state files to tell the game dll what the player is doing",
    EV_NORMAL
);
Event EV_Player_GetPosition
(
    "getposition",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns the player current position",
    EV_RETURN
);
Event EV_Player_GetMovement
(
    "getmovement",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns the player current movement",
    EV_RETURN
);
Event EV_Player_Score
(
    "score",
    EV_CONSOLE,
    NULL,
    NULL,
    "Show the score for the current deathmatch game",
    EV_NORMAL
);
Event EV_Player_JoinDMTeam
(
    "join_team",
    EV_CONSOLE,
    "sS",
    "team force_switch",
    "Join the specified team (allies or axis), optional arg to force the switch",
    EV_NORMAL
);
Event EV_Player_AutoJoinDMTeam
(
    "auto_join_team",
    EV_CONSOLE,
    NULL,
    NULL,
    "Join the team with fewer players",
    EV_NORMAL
);
Event EV_Player_PickWeapon
(
    "pickweapon",
    EV_CONSOLE,
    NULL,
    NULL,
    "Pick your weapon.",
    EV_NORMAL
);
Event EV_Player_SetInJail // Added in 2.30
(
    "injail",
    EV_DEFAULT,
    "i",
    "boolean",
    "set to 1 to indicate when player is in jail,"
    "0 when they are free",
    EV_SETTER
);
Event EV_Player_GetInJail // Added in 2.30
(
    "injail",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if player is in jail,"
    "0 if out",
    EV_GETTER
);
Event EV_Player_GetNationalityPrefix // Added in 2.30
(
    "nationalityprefix",
    EV_DEFAULT,
    NULL,
    NULL,
    "get the three or five letter prefix that denotes the player's nationality",
    EV_GETTER
);
Event EV_Player_IsSpectator // Added in 2.30
(
    "isSpectator",
    EV_DEFAULT,
    NULL,
    NULL,
    "Check to see if player is a spectator (non-zero return value)",
    EV_GETTER
);
Event EV_Player_Spectator
(
    "spectator",
    EV_CONSOLE,
    NULL,
    NULL,
    "Become a spectator",
    EV_NORMAL
);
Event EV_Player_JoinArena
(
    "join_arena",
    EV_CONSOLE,
    "i",
    "arena_id_num",
    "Join the specified arena",
    EV_NORMAL
);
Event EV_Player_LeaveArena
(
    "leave_arena",
    EV_CONSOLE,
    NULL,
    NULL,
    "Leave the current arena",
    EV_NORMAL
);
Event EV_Player_CreateTeam
(
    "create_team",
    EV_CONSOLE,
    NULL,
    NULL,
    "Create a team in the current arena",
    EV_NORMAL
);
Event EV_Player_LeaveTeam
(
    "leave_team",
    EV_CONSOLE,
    NULL,
    NULL,
    "Leave the current team",
    EV_NORMAL
);
Event EV_Player_RefreshArenaUI
(
    "arena_ui",
    EV_CONSOLE,
    NULL,
    NULL,
    "Refresh the arena UI",
    EV_NORMAL
);
Event EV_Player_CallVote
(
    "callvote",
    EV_CONSOLE,
    "ss",
    "arg1 arg2",
    "Player calls a vote",
    EV_NORMAL
);
Event EV_Player_Vote
(
    "vote",
    EV_CONSOLE,
    "s",
    "arg1",
    "Player votes either yes or no",
    EV_NORMAL
);
Event EV_Player_RetrieveVoteOptions // Added in 2.0
(
    "gvo",
    EV_CONSOLE,
    NULL,
    NULL,
    "Retrieves the server's vote options file",
    EV_NORMAL
);
Event EV_Player_PrimaryDMWeapon
(
    "primarydmweapon",
    EV_CONSOLE,
    "s",
    "weaptype",
    "Sets the player's primary DM weapon",
    EV_NORMAL
);
/* Pacific Assault retail select menus (dm_combatclassselect
   [_axis].urc / dm_primaryselect[_axis].urc stuffcommands). */
Event EV_Player_PACombatClassSelect
(
    "combatclassselect",
    EV_CONSOLE,
    "s",
    "classname",
    "Pacific Assault: select combat class (infantry/corpsman/engineer/ammotech)",
    EV_NORMAL
);
Event EV_Player_PASecondarySelect
(
    "secondaryselect",
    EV_CONSOLE,
    "s",
    "weaponname",
    "Pacific Assault: select variable-equip weapon (garand/arisaka/...)",
    EV_NORMAL
);
Event EV_Player_PAClassSelectionDone
(
    "classselectiondone",
    EV_CONSOLE,
    NULL,
    NULL,
    "Pacific Assault: confirm class/weapon selection and spawn",
    EV_NORMAL
);
Event EV_Player_DeadBody
(
    "deadbody",
    EV_DEFAULT,
    NULL,
    NULL,
    "Spawn a dead body",
    EV_NORMAL
);
Event EV_Player_Physics_On
(
    "physics_on",
    EV_DEFAULT,
    NULL,
    NULL,
    "turn player physics on.",
    EV_NORMAL
);
Event EV_Player_Physics_Off
(
    "physics_off",
    EV_DEFAULT,
    NULL,
    NULL,
    "turn player physics off.",
    EV_NORMAL
);
// Pacific Assault cinematic locks: partial immobilize keeps the
// player in place (FL_PARTIAL_IMMOBILE -> PMF_NO_MOVE) without
// the full physics_off state reset.
Event EV_Player_Physics_On_PartialImmobilize
(
    "physics_on_partial_immobilize",
    EV_DEFAULT,
    NULL,
    NULL,
    "PA: release partial immobilize lock.",
    EV_NORMAL
);
Event EV_Player_Physics_Off_PartialImmobilize
(
    "physics_off_partial_immobilize",
    EV_DEFAULT,
    NULL,
    NULL,
    "PA: partially immobilize the player (movement lock).",
    EV_NORMAL
);
Event EV_Player_ArmWithWeapons // Added in 2.30
(
    "armwithweapons",
    EV_DEFAULT,
    NULL,
    NULL,
    "give player their primary and secondary weapons.",
    EV_NORMAL
);
Event EV_Player_GetCurrentDMWeaponType // Added in 2.30
(
    "getcurrentdmweapontype",
    EV_DEFAULT,
    NULL,
    NULL,
    "get the player's current DM weapon type.",
    EV_GETTER
);
Event EV_Player_AttachToLadder
(
    "attachtoladder",
    EV_DEFAULT,
    NULL,
    NULL,
    "Attaches the sentient to a ladder",
    EV_NORMAL
);
Event EV_Player_UnattachFromLadder
(
    "unattachfromladder",
    EV_DEFAULT,
    NULL,
    NULL,
    "Unattaches the sentient from a ladder",
    EV_NORMAL
);
Event EV_Player_TweakLadderPos
(
    "tweakladderpos",
    EV_DEFAULT,
    NULL,
    NULL,
    "Tweaks the player's position on a ladder to be proper",
    EV_NORMAL
);
Event EV_Player_EnsureOverLadder
(
    "ensureoverladder",
    EV_DEFAULT,
    NULL,
    NULL,
    "Ensures that the player is at the proper height when getting off the top of a ladder",
    EV_NORMAL
);
Event EV_Player_EnsureForwardOffLadder
(
    "ensureforwardoffladder",
    EV_DEFAULT,
    NULL,
    NULL,
    "Ensures that the player went forward off the ladder.",
    EV_NORMAL
);
Event EV_Player_JailIsEscaping // Added in 2.30
(
    "isEscaping",
    EV_DEFAULT,
    NULL,
    NULL,
    "Return non-zero if escaping or assisting escape",
    EV_GETTER
);
Event EV_Player_JailEscape // Added in 2.30
(
    "jailescape",
    EV_DEFAULT,
    NULL,
    NULL,
    "Start the escape from jail animation",
    EV_NORMAL
);
Event EV_Player_JailAssistEscape // Added in 2.30
(
    "jailassistescape",
    EV_DEFAULT,
    NULL,
    NULL,
    "Start the assist jail escape animation",
    EV_NORMAL
);
Event EV_Player_JailEscapeStop // Added in 2.30
(
    "jailescapestop",
    EV_DEFAULT,
    NULL,
    NULL,
    "Stop either the escape from jail or assist animation",
    EV_NORMAL
);
Event EV_Player_GetIsDisguised
(
    "is_disguised",
    EV_DEFAULT,
    NULL,
    NULL,
    "zero = not disguised"
    "non-zero = disguised",
    EV_GETTER
);
Event EV_Player_GetHasDisguise
(
    "has_disguise",
    EV_DEFAULT,
    NULL,
    NULL,
    "zero = does not have a disguise,"
    "non - zero = has a disguise",
    EV_GETTER
);
Event EV_Player_SetHasDisguise
(
    "has_disguise",
    EV_DEFAULT,
    "i",
    "is_disguised",
    "zero = does not have a disguise,"
    "non - zero = has a disguise",
    EV_SETTER
);
Event EV_Player_ObjectiveCount
(
    "objective",
    EV_DEFAULT,
    "ii",
    "num_completed out_of",
    "Sets the number of objectives completed and the total number of objectives",
    EV_NORMAL
);
Event EV_Player_Stats
(
    "stats",
    EV_CONSOLE,
    NULL,
    NULL,
    "Display the MissionLog.",
    EV_NORMAL
);
Event EV_Player_Teleport
(
    "tele",
    EV_CHEAT | EV_CONSOLE,
    "v",
    "location",
    "Teleport to location",
    EV_NORMAL
);
Event EV_Player_Face
(
    "face",
    EV_CHEAT | EV_CONSOLE,
    "v",
    "angles",
    "Force angles to specified vector",
    EV_NORMAL
);
Event EV_Player_Coord
(
    "coord",
    EV_CONSOLE,
    NULL,
    NULL,
    "Prints out current location and angles",
    EV_NORMAL
);
Event EV_Player_TestAnim
(
    "testplayeranim",
    EV_CHEAT,
    "fS",
    "weight anim",
    "Plays a test animation on the player",
    EV_NORMAL
);
Event EV_Player_StuffText
(
    "stufftext",
    EV_DEFAULT,
    "s",
    "stuffstrings",
    "Stuffs text to the player's console",
    EV_NORMAL
);
Event EV_Player_DMMessage
(
    "dmmessage",
    EV_CONSOLE,
    "is",
    "mode stuffstrings",
    "sends a DM message to the appropriate players",
    EV_NORMAL
);
Event EV_Player_IPrint
(
    "iprint",
    EV_CONSOLE,
    "sI",
    "string bold",
    "prints a string to the player,"
    "optionally in bold",
    EV_NORMAL
);
Event EV_SetViewangles
(
    "viewangles",
    EV_DEFAULT,
    "v",
    "newAngles",
    "set the view angles of the entity to newAngles.",
    EV_SETTER
);
Event EV_GetViewangles
(
    "viewangles",
    EV_DEFAULT,
    NULL,
    NULL,
    "get the angles of the entity.",
    EV_GETTER
);
Event EV_GetUseHeld
(
    "useheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if this player is holding use,"
    "or 0 if he is not",
    EV_GETTER
);
Event EV_GetFireHeld
(
    "fireheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if this player is holding fire,"
    "or 0 if he is not",
    EV_GETTER
);
Event EV_GetPrimaryFireHeld // Added in 2.30
(
    "primaryfireheld",
     EV_DEFAULT,
     NULL,
     NULL,
     "returns 1 if this player is holding the primary fire, or 0 if not",
     EV_GETTER);
Event EV_GetSecondaryFireHeld // Added in 2.30
(
    "secondaryfireheld",
     EV_DEFAULT,
     NULL,
     NULL,
     "returns 1 if this player is holding the secondary fire, or 0 if not",
     EV_GETTER
);
Event EV_Player_GetReady
(
    "ready",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if this player is ready,"
    "0 otherwise",
    EV_GETTER
);
Event EV_Player_SetReady
(
    "ready",
    EV_CONSOLE,
    NULL,
    NULL,
    "makes this player ready for the round to start",
    EV_NORMAL
);
Event EV_Player_SetNotReady
(
    "notready",
    EV_CONSOLE,
    NULL,
    NULL,
    "makes this player not ready for the round to start",
    EV_NORMAL
);
Event EV_Player_GetName
(
    "netname",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns player's name",
    EV_GETTER
);
Event EV_Player_GetDMTeam
(
    "dmteam",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 'allies',"
    "'axis',"
    "'spectator',"
    "or 'freeforall'",
    EV_GETTER
);
Event EV_Player_SetViewModelAnim
(
    "viewmodelanim",
    EV_DEFAULT,
    "sI",
    "name force_restart",
    "Sets the player's view model animation.",
    EV_NORMAL
);
Event EV_Player_DMDeathDrop
(
    "dmdeathdrop",
    EV_DEFAULT,
    NULL,
    NULL,
    "Drops the player inventory in DM after's he's been killed",
    EV_NORMAL
);
Event EV_Player_Stopwatch
(
    "stopwatch",
    EV_DEFAULT,
    "i",
    "duration",
    "Starts a stopwatch for a given duration... use 0 to clear the stopwatch",
    EV_NORMAL
);
Event EV_Player_EnterIntermission
(
    "_enterintermission",
    EV_CODEONLY,
    NULL,
    NULL,
    "CODE USE ONLY",
    EV_NORMAL
);
Event EV_Player_SetPerferredWeapon
(
    "perferredweapon",
    EV_DEFAULT,
    "s",
    "weapon_name",
    "Overrides your preferred weapon that is displayed in the stats screen.",
    EV_NORMAL
);
Event EV_Player_SetVoiceType
(
    "voicetype",
    EV_DEFAULT,
    "s",
    "voice_name",
    "Sets the voice type to use the player.",
    EV_NORMAL
);

Event EV_Player_AddKills // Added in 2.0
(
    "addkills",
    EV_DEFAULT,
    "i",
    "kills",
    "Give or take kills from the player",
    EV_NORMAL
);

Event EV_Player_KillAxis // Added in 2.30
(
    "killaxis",
    EV_CHEAT,
    "f",
    "radius",
    "Kills all of the axis that are in the passed radius, or all of them if radius is 0.",
    EV_NORMAL
);
Event EV_Player_GetTurret // Added in 2.30
(
    "turret",
    EV_DEFAULT,
    NULL,
    NULL,
    "Returns the turret the player is using. NULL if player isn't using a turret.",
    EV_GETTER
);
Event EV_Player_GetVehicle // Added in 2.30
(
    "vehicle",
    EV_DEFAULT,
    NULL,
    NULL,
    "Returns the vehicle the player is using. NULL if player isn't using a vehicle.",
    EV_GETTER
);

////////////////////////////
//
// Added in OPM
//
////////////////////////////
Event EV_Player_AddDeaths
(
    "adddeaths",
    EV_DEFAULT,
    "i",
    "deaths",
    "adds deaths number to player",
    EV_NORMAL
);
Event EV_Player_AdminRights
(
    "adminrights",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns client admin rights",
    EV_GETTER
);
Event EV_Player_IsAdmin
(
    "isadmin",
    EV_DEFAULT,
    NULL,
    NULL,
    "checks if player is logged as admin",
    EV_RETURN
);
Event EV_Player_BindWeap
(
    "bindweap",
    EV_DEFAULT,
    "ei",
    "weapon handnum",
    "binds weapon to player and sets him as weapon owner",
    EV_NORMAL
);
Event EV_Player_Dive
(
    "dive",
    EV_DEFAULT,
    "fF",
    "height airborne_duration",
    "Makes the player dive into prone position.",
    EV_NORMAL
);
Event EV_Player_FreezeControls
(
    "freezecontrols",
    EV_DEFAULT,
    "b",
    "freeze_state",
    "Blocks or unblocks control input from this player.",
    EV_NORMAL
);
Event EV_Player_GetConnState
(
    "getconnstate",
    EV_DEFAULT,
    NULL,
    NULL,
    "gets connection state. [DEPRECATED]",
    EV_RETURN
);
Event EV_Player_GetDamageMultiplier
(
    "damage_multiplier",
    EV_DEFAULT,
    "Gets the current damage multiplier",
    NULL,
    NULL,
    EV_GETTER
);
Event EV_Player_GetKillHandler
(
    "killhandler",
    EV_DEFAULT,
    "s",
    "label",
    "Gets the player's current killed event handler. Returns NIL if no custom killhandler was set.",
    EV_GETTER
);
Event EV_Player_GetKills
(
    "getkills",
    EV_DEFAULT,
    NULL,
    NULL,
    "gets kills number of player",
    EV_RETURN
);
Event EV_Player_GetDeaths
(
    "getdeaths",
    EV_DEFAULT,
    NULL,
    NULL,
    "gets deaths number of player",
    EV_RETURN
);
Event EV_Player_GetLegsState
(
    "getlegsstate",
    EV_DEFAULT,
    NULL,
    NULL,
    "Gets the player's current legs state name",
    EV_RETURN
);
Event EV_Player_GetStateFile
(
    "statefile",
    EV_DEFAULT,
    NULL,
    NULL,
    "Gets the player's current state file.",
    EV_GETTER
);
Event EV_Player_GetTorsoState
(
    "gettorsostate",
    EV_DEFAULT,
    NULL,
    NULL,
    "Gets the player's current torso state name",
    EV_RETURN
);
Event EV_Player_GetUserInfo
(
    "userinfo",
    EV_DEFAULT,
    NULL,
    NULL,
    "Retrieves the player's user info. Use info_valueforkey to retrieve the value for the specified key."
);
Event EV_Player_Inventory
(
    "inventory",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns player's inventory",
    EV_GETTER
);
Event EV_Player_InventorySet
(
    "inventory",
    EV_DEFAULT,
    "e",
    "array",
    "Set up the player's inventory",
    EV_SETTER
);
Event EV_Player_LeanLeftHeld
(
    "leanleftheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "Returns 1 if this player is holding lean left key, or 0 if he is not",
    EV_GETTER
);
Event EV_Player_LeanRightHeld
(
    "leanrightheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns EV_RETURN if this player is holding lean right key, or 0 if he is not",
    EV_GETTER
);
Event EV_Player_MoveSpeedScale
(
    "moveSpeedScale",
    EV_DEFAULT,
    "f",
    "speed",
    "Sets the player's speed multiplier (default 1.0).",
    EV_SETTER
);
Event EV_Player_MoveSpeedScaleGet
(
    "moveSpeedScale",
    EV_DEFAULT,
    NULL,
    NULL,
    "Gets the player's speed multiplier.",
    EV_GETTER
);
Event EV_Player_PlayLocalSound
(
    "playlocalsound",
    EV_DEFAULT,
    "sBF",
    "soundName loop time",
    "Plays a local sound to the player. The sound must be aliased globally. Requires sv_reborn to be set for stereo "
    "sounds.",
    EV_NORMAL
);
Event EV_Player_RunHeld
(
    "runheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if this player is holding run key,"
    "or 0 if he is not",
    EV_GETTER
);
Event EV_Player_SecFireHeld
(
    "secfireheld",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns 1 if this player is holding secondary fire, or 0 if he is not",
    EV_GETTER
);
Event EV_Player_SetAnimSpeed
(
    "setanimspeed",
    EV_DEFAULT,
    "f",
    "speed",
    "set the player's animation speed multiplier (default 1.0).",
    EV_NORMAL
);
Event EV_Player_SetFov
(
    "setfov",
    EV_DEFAULT,
    "f",
    "fov",
    "set the player's fov (default 80).",
    EV_NORMAL
);
Event EV_Player_SetKillHandler
(
    "killhandler",
    EV_DEFAULT,
    "s",
    "label",
    "Replace the player's killed event by a new scripted handler. None or an empty string will revert to the default "
    "killed event handler.",
    EV_SETTER
);
Event EV_Player_SetSpeed
(
    "setspeed",
    EV_DEFAULT,
    "fI",
    "speed index",
    "Sets the player's speed multiplier (default 1.0). Index specify which array value will be used (maximum 4).",
    EV_NORMAL
);
Event EV_Player_SetStateFile
(
    "statefile",
    EV_DEFAULT,
    "S",
    "statefile",
    "Sets the player's current state file (setting NIL, NULL or an empty string will revert to the global statefile).",
    EV_SETTER
);
Event EV_Player_SetTeam
(
    "setteam",
    EV_DEFAULT,
    "s",
    "team_name",
    "sets the player's team without respawning.\n"
    "Available team names are 'none', 'spectator', 'freeforall', 'axis' and 'allies'.",
    EV_NORMAL
);
Event EV_Player_HideEnt
(
    "hideent",
    EV_DEFAULT,
    "e",
    "entity",
    "Hides the specified entity to the player.",
    EV_NORMAL
);
Event EV_Player_ShowEnt
(
    "showent",
    EV_DEFAULT,
    "e",
    "entity",
    "Shows the specified entity to the player.",
    EV_NORMAL
);
Event EV_Player_StopLocalSound
(
    "stoplocalsound",
    EV_DEFAULT,
    "sF",
    "soundName time",
    "Stops the specified sound.",
    EV_NORMAL
);
Event EV_Player_Userinfo
(
    "userinfo",
    EV_DEFAULT,
    NULL,
    NULL,
    "returns userinfo string",
    EV_GETTER
);

#ifdef OPM_FEATURES
Event EV_Player_ViewModelGetAnim
(
    "viewmodelgetanim",
    EV_DEFAULT,
    "B",
    "fullanim",
    "Gets the player's current view model animation.",
    EV_RETURN
);
Event EV_Player_ViewModelAnimFinished
(
    "viewmodelanimfinished",
    EV_DEFAULT,
    NULL,
    NULL,
    "True if the player's current view model finished its animation.",
    EV_RETURN
);
Event EV_Player_ViewModelAnimValid
(
    "viewmodelanimvalid",
    EV_DEFAULT,
    "sB",
    "anim fullanim",
    "True if the view model animation is valid.",
    EV_RETURN
);

Event EV_Player_Earthquake
(
    "earthquake2",
    EV_DEFAULT,
    "ffbbVF",
    "duration magnitude no_rampup no_rampdown location radius",
    "Create a smooth realistic earthquake for a player. Requires sv_reborn to be set.",
    EV_NORMAL
);
Event EV_Player_Replicate
(
    "replicate",
    EV_DEFAULT,
    "s",
    "variable",
    "Replicate a variable to the client (needs patch 1.12).",
    EV_NORMAL
);
Event EV_Player_SetClientFlag
(
    "setclientflag",
    EV_DEFAULT,
    "s",
    "name",
    "Calls a flag to the script client.",
    EV_NORMAL
);
Event EV_Player_SetEntityShader
(
    "setentshader",
    EV_DEFAULT,
    "es",
    "entity shadername",
    "Sets an entity shader for this player. An empty string will revert to the normal entity shader.",
    EV_NORMAL
);
Event EV_Player_SetLocalSoundRate
(
    "setlocalsoundrate",
    EV_DEFAULT,
    "sfF",
    "name rate time",
    "Sets the local sound rate.",
    EV_NORMAL
);
Event EV_Player_SetViewModelAnimSpeed
(
    "setvmaspeed",
    EV_DEFAULT,
    "sf",
    "name speed",
    "Sets the player's animation speed when playing it.",
    EV_NORMAL
);
Event EV_Player_VisionSetBlur
(
    "visionsetblur",
    EV_DEFAULT,
    "fF",
    "level transition_time",
    "Sets the player's blur level. Level is a fraction from 0-1",
    EV_NORMAL
);
Event EV_Player_VisionGetNaked
(
    "visiongetnaked",
    EV_DEFAULT,
    NULL,
    NULL,
    "Gets the player's current naked-eye vision.",
    EV_RETURN
);
Event EV_Player_VisionSetNaked
(
    "visionsetnaked",
    EV_DEFAULT,
    "sFF",
    "vision_name transition_time phase",
    "Sets the player's naked-eye vision. Optionally give a transition time from the current vision. If vision_name is "
    "an empty string, it will revert to the current global vision.",
    EV_NORMAL
);
#endif

qboolean TryPush(int entnum, vec3_t move_origin, vec3_t move_end);

/*
==============================================================================

PLAYER

==============================================================================
*/

CLASS_DECLARATION(Sentient, Player, "player") {
    {&EV_Vehicle_Enter,                   &Player::EnterVehicle                 },
    {&EV_Vehicle_Exit,                    &Player::ExitVehicle                  },
    {&EV_Turret_Enter,                    &Player::EnterTurret                  },
    {&EV_Turret_Exit,                     &Player::ExitTurret                   },
    {&EV_Player_EndLevel,                 &Player::EndLevel                     },
    {&EV_Player_PrevItem,                 &Player::SelectPreviousItem           },
    {&EV_Player_NextItem,                 &Player::SelectNextItem               },
    {&EV_Player_PrevWeapon,               &Player::SelectPreviousWeapon         },
    {&EV_Player_NextWeapon,               &Player::SelectNextWeapon             },
    {&EV_Player_DropWeapon,               &Player::DropCurrentWeapon            },
    {&EV_Player_Reload,                   &Player::PlayerReload                 },
    {&EV_Player_CorrectWeaponAttachments, &Player::EventCorrectWeaponAttachments},
    {&EV_Player_GiveCheat,                &Player::GiveCheat                    },
    {&EV_Player_GiveWeaponCheat,          &Player::GiveWeaponCheat              },
    {&EV_Player_GiveAllCheat,             &Player::GiveAllCheat                 },
    {&EV_Player_GiveNewWeaponsCheat,      &Player::GiveNewWeaponsCheat          },
    {&EV_Player_DevGodCheat,              &Player::GodCheat                     },
    {&EV_Player_FullHeal,                 &Player::FullHeal                     },
    {&EV_Player_DevNoTargetCheat,         &Player::NoTargetCheat                },
    {&EV_Player_DevNoClipCheat,           &Player::NoclipCheat                  },
    {&EV_Player_GameVersion,              &Player::GameVersion                  },
    {&EV_Player_DumpState,                &Player::DumpState                    },
    {&EV_Player_ForceTorsoState,          &Player::ForceTorsoState              },
    {&EV_Player_ForceLegsState,           &Player::ForceLegsState               },
    {&EV_Player_Fov,                      &Player::EventSetSelectedFov          },
    {&EV_Kill,                            &Player::Kill                         },
    {&EV_Player_Dead,                     &Player::Dead                         },
    {&EV_Player_SpawnEntity,              &Player::SpawnEntity                  },
    {&EV_Player_SpawnActor,               &Player::SpawnActor                   },
    {&EV_Player_Respawn,                  &Player::Respawn                      },
    {&EV_Player_DoUse,                    &Player::DoUse                        },
    {&EV_Pain,                            &Player::Pain                         },
    {&EV_Killed,                          &Player::Killed                       },
    {&EV_GotKill,                         &Player::GotKill                      },
    {&EV_Player_TestThread,               &Player::TestThread                   },
    {&EV_Player_PowerupTimer,             &Player::SetPowerupTimer              },
    {&EV_Player_UpdatePowerupTimer,       &Player::UpdatePowerupTimer           },
    {&EV_Player_ResetState,               &Player::ResetState                   },
    {&EV_Player_WhatIs,                   &Player::WhatIs                       },
    {&EV_Player_ActorInfo,                &Player::ActorInfo                    },
    {&EV_Player_KillEnt,                  &Player::KillEnt                      },
    {&EV_Player_RemoveEnt,                &Player::RemoveEnt                    },
    {&EV_Player_KillClass,                &Player::KillClass                    },
    {&EV_Player_RemoveClass,              &Player::RemoveClass                  },
    {&EV_Player_AnimLoop_Legs,            &Player::EndAnim_Legs                 },
    {&EV_Player_AnimLoop_Torso,           &Player::EndAnim_Torso                },
    {&EV_Player_AnimLoop_Pain,            &Player::EndAnim_Pain                 },
    {&EV_Player_Jump,                     &Player::Jump                         },
    {&EV_Sentient_JumpXY,                 &Player::JumpXY                       },
    {&EV_Player_ListInventory,            &Player::ListInventoryEvent           },
    {&EV_Player_NextPainTime,             &Player::NextPainTime                 },
    {&EV_Player_Turn,                     &Player::Turn                         },
    {&EV_Player_TurnUpdate,               &Player::TurnUpdate                   },
    {&EV_Player_TurnLegs,                 &Player::TurnLegs                     },
    {&EV_Player_FinishUseAnim,            &Player::FinishUseAnim                },
    {&EV_Player_Holster,                  &Player::HolsterToggle                },
    {&EV_Player_SafeHolster,              &Player::Holster                      },
    {&EV_Player_SafeZoom,                 &Player::SafeZoomed                   },
    {&EV_Player_ZoomOff,                  &Player::ZoomOffEvent                 },
    {&EV_Player_StartUseObject,           &Player::StartUseObject               },
    {&EV_Player_FinishUseObject,          &Player::FinishUseObject              },
    {&EV_Player_WatchActor,               &Player::WatchActor                   },
    {&EV_Player_StopWatchingActor,        &Player::StopWatchingActor            },
    {&EV_Player_SetDamageMultiplier,      &Player::SetDamageMultiplier          },
    {&EV_Player_WaitForState,             &Player::WaitForState                 },
    {&EV_Player_LogStats,                 &Player::LogStats                     },
    {&EV_Player_TakePain,                 &Player::SetTakePain                  },
    {&EV_Player_SkipCinematic,            &Player::SkipCinematic                },
    {&EV_Player_ResetHaveItem,            &Player::ResetHaveItem                },
    {&EV_Show,                            &Player::PlayerShowModel              },
    {&EV_Player_ModifyHeight,             &Player::ModifyHeight                 },

    // Added in 2.40
    {&EV_Player_ModifyHeightFloat,        &Player::ModifyHeightFloat            },

    {&EV_Player_SetMovePosFlags,          &Player::SetMovePosFlags              },
    {&EV_Player_GetPosition,              &Player::GetPositionForScript         },
    {&EV_Player_GetMovement,              &Player::GetMovementForScript         },
    {&EV_Player_Teleport,                 &Player::EventTeleport                },
    {&EV_Player_Face,                     &Player::EventFace                    },
    {&EV_Player_Coord,                    &Player::EventCoord                   },
    {&EV_Player_TestAnim,                 &Player::EventTestAnim                },
    {&EV_Player_JailIsEscaping,           &Player::EventGetIsEscaping           },
    {&EV_Player_JailEscapeStop,           &Player::EventJailEscapeStop          },
    {&EV_Player_JailAssistEscape,         &Player::EventJailAssistEscape        },
    {&EV_Player_JailEscape,               &Player::EventJailEscape              },
    {&EV_Player_Score,                    &Player::Score                        },
    {&EV_Player_JoinDMTeam,               &Player::Join_DM_Team                 },
    {&EV_Player_AutoJoinDMTeam,           &Player::Auto_Join_DM_Team            },
    {&EV_Player_LeaveTeam,                &Player::Leave_DM_Team                },
    {&EV_Player_IsSpectator,              &Player::GetIsSpectator               },
    {&EV_Player_GetNationalityPrefix,     &Player::GetNationalityPrefix         },
    {&EV_Player_SetInJail,                &Player::EventSetInJail               },
    {&EV_Player_GetInJail,                &Player::EventGetInJail               },
    {&EV_Player_Spectator,                &Player::Spectator                    },
    {&EV_Player_PickWeapon,               &Player::PickWeaponEvent              },
    {&EV_Player_CallVote,                 &Player::CallVote                     },
    {&EV_Player_Vote,                     &Player::Vote                         },
    {&EV_Player_RetrieveVoteOptions,      &Player::RetrieveVoteOptions          },
    {&EV_Player_PrimaryDMWeapon,          &Player::EventPrimaryDMWeapon         },
    {&EV_Player_PACombatClassSelect,      &Player::EventPACombatClassSelect     },
    {&EV_Player_PASecondarySelect,        &Player::EventPASecondarySelect       },
    {&EV_Player_PAClassSelectionDone,     &Player::EventPAClassSelectionDone    },
    {&EV_Player_DeadBody,                 &Player::DeadBody                     },
    {&EV_Player_ArmWithWeapons,           &Player::ArmWithWeapons               },
    {&EV_Player_GetCurrentDMWeaponType,   &Player::EventGetCurrentDMWeaponType  },
    {&EV_Player_Physics_On,               &Player::PhysicsOn                    },
    {&EV_Player_Physics_Off,              &Player::PhysicsOff                   },
    {&EV_Player_Physics_On_PartialImmobilize, &Player::PhysicsOnPartialImmobilize },
    {&EV_Player_Physics_Off_PartialImmobilize, &Player::PhysicsOffPartialImmobilize },
    {&EV_Player_AttachToLadder,           &Player::AttachToLadder               },
    {&EV_Player_UnattachFromLadder,       &Player::UnattachFromLadder           },
    {&EV_Player_TweakLadderPos,           &Player::TweakLadderPos               },
    {&EV_Player_EnsureOverLadder,         &Player::EnsureOverLadder             },
    {&EV_Player_EnsureForwardOffLadder,   &Player::EnsureForwardOffLadder       },
    {&EV_Damage,                          &Player::ArmorDamage                  },
    {&EV_Player_GetIsDisguised,           &Player::GetIsDisguised               },
    {&EV_Player_GetHasDisguise,           &Player::GetHasDisguise               },
    {&EV_Player_SetHasDisguise,           &Player::SetHasDisguise               },
    {&EV_Player_ObjectiveCount,           &Player::SetObjectiveCount            },
    {&EV_Player_Stats,                    &Player::Stats                        },
    {&EV_Player_StuffText,                &Player::EventStuffText               },
    {&EV_Player_DMMessage,                &Player::EventDMMessage               },
    {&EV_Player_IPrint,                   &Player::EventIPrint                  },
    {&EV_SetViewangles,                   &Player::SetViewangles                },
    {&EV_GetViewangles,                   &Player::GetViewangles                },
    {&EV_GetUseHeld,                      &Player::EventGetUseHeld              },
    {&EV_GetFireHeld,                     &Player::EventGetFireHeld             },
    {&EV_GetPrimaryFireHeld,              &Player::EventGetPrimaryFireHeld      },
    {&EV_GetSecondaryFireHeld,            &Player::EventGetSecondaryFireHeld    },
    {&EV_Player_GetReady,                 &Player::EventGetReady                },
    {&EV_Player_SetReady,                 &Player::EventSetReady                },
    {&EV_Player_SetNotReady,              &Player::EventSetNotReady             },
    {&EV_Player_GetDMTeam,                &Player::EventGetDMTeam               },
    {&EV_Player_GetName,                  &Player::EventGetNetName              },
    {&EV_Player_SetViewModelAnim,         &Player::EventSetViewModelAnim        },
    {&EV_Player_DMDeathDrop,              &Player::EventDMDeathDrop             },
    {&EV_Player_Stopwatch,                &Player::EventStopwatch               },
    {&EV_Player_EnterIntermission,        &Player::EventEnterIntermission       },
    {&EV_Player_SetPerferredWeapon,       &Player::EventSetPerferredWeapon      },
    {&EV_Player_SetVoiceType,             &Player::EventSetVoiceType            },
    {&EV_Player_AddKills,                 &Player::EventAddKills                },
    {&EV_Player_KillAxis,                 &Player::EventKillAxis                },
    {&EV_Player_GetTurret,                &Player::EventGetTurret               },
    {&EV_Player_GetVehicle,               &Player::EventGetVehicle              },

    {&EV_Player_AddDeaths,                &Player::AddDeaths                    },
    {&EV_Player_AdminRights,              &Player::AdminRights                  },
    {&EV_Player_BindWeap,                 &Player::BindWeap                     },
    {&EV_Player_Dive,                     &Player::Dive                         },
    {&EV_Player_FreezeControls,           &Player::FreezeControls               },
    {&EV_Player_SetTeam,                  &Player::EventSetTeam                 },
    {&EV_Player_GetConnState,             &Player::GetConnState                 },
    {&EV_Player_GetDamageMultiplier,      &Player::GetDamageMultiplier          },
    {&EV_Player_GetDeaths,                &Player::GetDeaths                    },
    {&EV_Player_GetKillHandler,           &Player::GetKillHandler               },
    {&EV_Player_GetKills,                 &Player::GetKills                     },
    {&EV_Player_GetLegsState,             &Player::GetLegsState                 },
    {&EV_Player_GetStateFile,             &Player::GetStateFile                 },
    {&EV_Player_GetTorsoState,            &Player::GetTorsoState                },
    {&EV_Player_GetUserInfo,              &Player::GetUserInfo                  },
    {&EV_Player_HideEnt,                  &Player::HideEntity                   },
    {&EV_Player_Inventory,                &Player::Inventory                    },
    {&EV_Player_InventorySet,             &Player::InventorySet                 },
    {&EV_Player_IsSpectator,              &Player::GetIsSpectator               },
    {&EV_Player_IsAdmin,                  &Player::IsAdmin                      },
    {&EV_Player_LeanLeftHeld,             &Player::LeanLeftHeld                 },
    {&EV_Player_LeanRightHeld,            &Player::LeanRightHeld                },
    {&EV_Player_MoveSpeedScale,           &Player::SetSpeed                     },
    {&EV_Player_MoveSpeedScaleGet,        &Player::GetMoveSpeedScale            },
    {&EV_Player_PlayLocalSound,           &Player::PlayLocalSound               },
    {&EV_Player_RunHeld,                  &Player::RunHeld                      },
    {&EV_Player_SecFireHeld,              &Player::SecFireHeld                  },
    {&EV_Player_SetAnimSpeed,             &Player::SetAnimSpeed                 },
    {&EV_Player_SetKillHandler,           &Player::SetKillHandler               },
    {&EV_Player_SetSpeed,                 &Player::SetSpeed                     },
    {&EV_Player_SetStateFile,             &Player::SetStateFile                 },
    {&EV_Player_ShowEnt,                  &Player::ShowEntity                   },
    {&EV_Player_Spectator,                &Player::Spectator                    },
    {&EV_Player_StopLocalSound,           &Player::StopLocalSound               },
    {&EV_Player_Userinfo,                 &Player::Userinfo                     },
#ifdef OPM_FEATURES
    {&EV_Player_ViewModelAnimFinished,    &Player::EventGetViewModelAnimFinished},
    {&EV_Player_ViewModelGetAnim,         &Player::EventGetViewModelAnim        },
    {&EV_Player_ViewModelAnimValid,       &Player::EventGetViewModelAnimValid   },
    {&EV_Player_Earthquake,               &Player::EventEarthquake              },
    {&EV_Player_SetClientFlag,            &Player::SetClientFlag                },
    {&EV_Player_SetEntityShader,          &Player::SetEntityShader              },
    {&EV_Player_SetLocalSoundRate,        &Player::SetLocalSoundRate            },
    {&EV_Player_SetViewModelAnimSpeed,    &Player::SetVMASpeed                  },
    {&EV_Player_VisionGetNaked,           &Player::VisionGetNaked               },
    {&EV_Player_VisionSetBlur,            &Player::VisionSetBlur                },
    {&EV_Player_VisionSetNaked,           &Player::VisionSetNaked               },
#endif
    {NULL,                                NULL                                  }
};

movecontrolfunc_t Player::MoveStartFuncs[] = {
    NULL, // MOVECONTROL_USER,				// Quake style
    NULL, // MOVECONTROL_LEGS,				// Quake style, legs state system active
    NULL, // MOVECONTROL_USER_MOVEANIM,		// Quake style, legs state system active
    NULL, // MOVECONTROL_ANIM,				// move based on animation, with full collision testing
    NULL, // MOVECONTROL_ABSOLUTE,			// move based on animation, with full collision testing but no turning
    NULL, // MOVECONTROL_HANGING,				// move based on animation, with full collision testing, hanging
    NULL, // MOVECONTROL_ROPE_GRAB
    NULL, // MOVECONTROL_ROPE_RELEASE
    NULL, // MOVECONTROL_ROPE_MOVE
    NULL, // MOVECONTROL_PICKUPENEMY
    &Player::StartPush,        // MOVECONTROL_PUSH
    NULL,                      // MOVECONTROL_CLIMBWALL
    &Player::StartUseAnim,     // MOVECONTROL_USEANIM
    NULL,                      // MOVECONTROL_CROUCH
    &Player::StartLoopUseAnim, // MOVECONTROL_LOOPUSEANIM
    &Player::SetupUseObject,   // MOVECONTROL_USEOBJECT
    NULL,                      // MOVECONTROL_COOLOBJECT
};

Player::Player()
{
    //
    // set the entity type
    //
    entflags |= ECF_PLAYER;

    mCurTrailOrigin   = 0;
    mLastTrailTime    = 0;
    m_pLastSpawnpoint = NULL;

    voted                      = false;
    m_fInvulnerableTimeElapsed = 0;
    m_voiceType                = PVT_NONE_SET;
    m_fTalkTime                = 0;
    num_deaths                 = 0;
    num_kills                  = 0;
    num_won_matches            = 0;
    num_lost_matches           = 0;
    num_team_kills             = 0;
    m_iLastNumTeamKills        = 0;
    m_bTempSpectator           = false;
    m_bSpectator               = false;
    m_bSpectatorSwitching      = false;
    m_bAllowFighting           = false;
    m_bReady                   = false;
    m_iPlayerSpectating        = 0;
    dm_team                    = TEAM_NONE;
    m_fTeamSelectTime          = -30;
    votecount                  = 0;
    m_fNextVoteOptionTime      = 0;
    m_fWeapSelectTime          = 0;

    fAttackerDispTime   = 0;
    m_iInfoClient       = 0;
    m_iInfoClientHealth = 0;
    m_fInfoClientTime   = 0;

    m_bDeathSpectator            = false;
    m_fSpawnTimeLeft             = 0;
    m_bRespawnWhenReady          = false;
    m_bReadyToRespawn            = false;
    last_camera_type             = -1;
    m_fLastInvulnerableTime      = 0;
    m_iInvulnerableTimeRemaining = 0;
    m_fAllowVoteTime             = 0;

    //
    // Added in OPM
    //====
    m_bConnected = false;

    m_iInstantMessageTime = 0;
    m_iTextChatTime       = 0;

    voteUpload = NULL;
    //====

    if (LoadingSavegame) {
        return;
    }

    actor_camera_right          = false;
    starting_actor_camera_right = false;
    useanim_numloops            = 1;
    move_right_vel              = 0;

    m_iInfoClient       = -1;
    m_iInfoClientHealth = 0;
    m_fInfoClientTime   = 0.0;

    music_current_volume   = -1;
    music_saved_volume     = -1;
    music_volume_fade_time = -1;

    feetfalling        = false;
    edict->s.eType     = ET_PLAYER;
    buttons            = 0;
    new_buttons        = 0;
    server_new_buttons = 0;
    respawn_time       = -1.0;

    //
    // State
    //
    statemap_Legs      = NULL;
    statemap_Torso     = NULL;
    m_fPartBlends[0]   = 0;
    m_fPartBlends[1]   = 0;
    m_iPartSlot[legs]  = 0;
    m_iPartSlot[torso] = 2;
    partBlendMult[0]   = 0;
    partBlendMult[1]   = 0;
    m_fPainBlend       = 0;
    animdone_Pain      = false;

    m_fLastDeltaTime = level.time;

    camera         = NULL;
    atobject       = NULL;
    atobject_dist  = 0;
    toucheduseanim = NULL;
    useitem_in_use = NULL;

    damage_blood = 0;
    damage_count = 0;
    damage_from  = vec_zero;
    damage_alpha = 0;
    damage_yaw   = 0;

    fAttackerDispTime    = 0;
    pAttackerDistPointer = NULL;
    last_attack_button   = 0;
    attack_blocked       = false;
    canfall              = false;

    move_left_vel     = 0;
    move_right_vel    = 0;
    move_backward_vel = 0;
    move_forward_vel  = 0;
    move_up_vel       = 0;
    move_down_vel     = 0;

    moveresult                = 0;
    animspeed                 = 0;
    airspeed                  = 200.0f;
    weapons_holstered_by_code = false;
    actor_camera              = NULL;

    damage_multiplier = 1.0f;
    take_pain         = true;
    m_bIsInJail       = false;
    dm_team           = TEAM_NONE;
    current_team      = NULL;

    m_bTempSpectator      = false;
    m_bSpectator          = false;
    m_bSpectatorSwitching = false;
    m_bAllowFighting      = false;
    m_bReady              = true;
    m_fTeamSelectTime     = -30;
    m_fTalkTime           = 0;

    num_deaths            = 0;
    num_kills             = 0;
    num_team_kills        = 0;
    m_iLastNumTeamKills   = 0;
    num_won_matches       = 0;
    num_lost_matches      = 0;
    client->ps.voted      = false;
    votecount             = 0;
    m_fAllowVoteTime      = 0;
    m_fNextVoteOptionTime = 0;
    m_fWeapSelectTime     = 0;
    m_jailstate           = JAILSTATE_NONE;

    SetSelectedFov(atof(Info_ValueForKey(client->pers.userinfo, "fov")));
    SetFov(selectedfov);

    m_iInZoomMode       = 0;
    m_iNumShotsFired    = 0;
    m_iNumHits          = 0;
    m_iNumGroinShots    = 0;
    m_iNumHeadShots     = 0;
    m_iNumLeftArmShots  = 0;
    m_iNumLeftLegShots  = 0;
    m_iNumRightArmShots = 0;
    m_iNumRightLegShots = 0;
    m_iNumTorsoShots    = 0;

    m_sPerferredWeaponOverride = "";

    SetTargetName("player");

    Init();

    for (int i = 0; i < MAX_TRAILS; i++) {
        mvTrail[i] = Vector(0, 0, 0);
    }

    for (int i = 0; i < MAX_TRAILS; i++) {
        mvTrailEyes[i] = Vector(0, 0, 0);
    }

    client->ps.pm_flags &= ~PMF_NO_HUD;

    m_fLastSprintTime = 0;
    m_bHasJumped      = false;
    m_iPAStancePending = 0;

    m_fLastInvulnerableTime      = 0;
    m_iInvulnerableTimeRemaining = -1;
    m_fSpawnTimeLeft             = 0;
    m_bRespawnWhenReady          = false;
    m_bReadyToRespawn            = false;
    m_bDeathSpectator            = false;

    m_vViewPos = vec_zero;

    //
    // Added in OPM
    //

    m_bFrozen = false;

    for (int i = 0; i < MAX_SPEED_MULTIPLIERS; i++) {
        speed_multiplier[i] = 1.0f;
    }

#ifdef OPM_FEATURES
    m_fpsTiki  = NULL;
    animDoneVM = true;
    m_fVMAtime = 0;

    m_bShowingHint = false;
#endif
}

Player::~Player()
{
    int          i, num;
    Conditional *cond;

    num = legs_conditionals.NumObjects();
    for (i = num; i > 0; i--) {
        cond = legs_conditionals.ObjectAt(i);
        delete cond;
    }

    num = torso_conditionals.NumObjects();
    for (i = num; i > 0; i--) {
        cond = torso_conditionals.ObjectAt(i);
        delete cond;
    }

    legs_conditionals.FreeObjectList();
    torso_conditionals.FreeObjectList();

    // Added in 2.11
    //  Make sure to clean turret stuff up
    //  when the player is deleted
    RemoveFromVehiclesAndTurrets();

    // Added in OPM
    //  Remove the player at destructor
    if (g_gametype->integer != GT_SINGLE_PLAYER && dmManager.PlayerCount()) {
        dmManager.RemovePlayer(this);
    }

    if (voteUpload) {
        delete voteUpload;
    }

    entflags &= ~ECF_PLAYER;
}

static qboolean logfile_started = qfalse;

void Player::Init(void)
{
    InitClient();
    InitPhysics();
    InitPowerups();
    InitWorldEffects();
    InitSound();
    InitView();
    InitState();
    InitEdict();
    InitMaxAmmo();
    InitWeapons();
    InitInventory();
    InitHealth();
    InitStats();
    InitModel();
    InitInvulnerable();

    LoadStateTable();

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        InitDeathmatch();
    } else if (!LoadingSavegame) {
        ChooseSpawnPoint();
        JoinNearbySquads();
    }

    // make sure we put the player back into the world
    link();
    logfile_started = qfalse;

    // notify scripts for the spawning player
    parm.other = this;
    parm.owner = this;
    level.Unregister(STRING_PLAYERSPAWN);

    //
    // Added in OPM
    //
    if (!m_bConnected) {
        m_bConnected = true;

        Event *ev = new Event;
        ev->AddEntity(this);

        scriptDelegate_connected.Trigger(this, *ev);
        scriptedEvents[SE_CONNECTED].Trigger(ev);
    }

    Spawned();
}

void Player::InitStats(void)
{
    m_iNumObjectives       = 0;
    m_iObjectivesCompleted = 0;
    m_iNumHitsTaken        = 0;
    m_iNumEnemiesKilled    = 0;
    m_iNumObjectsDestroyed = 0;
}

void Player::InitEdict(void)
{
    // entity state stuff
    setSolidType(SOLID_BBOX);
    if (m_bSpectator) {
        //
        // 2.0: always noclip when spectating
        //
        setMoveType(MOVETYPE_NOCLIP);
    } else {
        setMoveType(MOVETYPE_WALK);
    }

    setSize(Vector(-16, -16, 0), Vector(16, 16, 72));

    edict->clipmask   = MASK_PLAYERSOLID;
    edict->r.ownerNum = ENTITYNUM_NONE;

    // clear entity state values
    edict->s.eFlags   = 0;
    edict->s.wasframe = 0;

    // players have precise shadows
    edict->s.renderfx |= RF_SHADOW_PRECISE | RF_SHADOW;
}

void Player::InitSound(void)
{
    //
    // reset the music
    //
    client->ps.current_music_mood  = mood_normal;
    client->ps.fallback_music_mood = mood_normal;
    ChangeMusic("normal", "normal", false);

    client->ps.music_volume           = 1.0;
    client->ps.music_volume_fade_time = 0.0;
    ChangeMusicVolume(1.0, 0.0);

    music_forced = false;

    // Reset the reverb stuff

    client->ps.reverb_type  = eax_generic;
    client->ps.reverb_level = 0;
    SetReverb(client->ps.reverb_type, client->ps.reverb_level);
}

void Player::InitClient(void)
{
    client_persistant_t saved;

    // deathmatch wipes most client data every spawn
    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        char       userinfo[MAX_INFO_STRING];
        char       dm_primary[MAX_QPATH];
        float      enterTime   = client->pers.enterTime;
        teamtype_t team        = client->pers.teamnum;
        int        round_kills = client->pers.round_kills;

        memcpy(userinfo, client->pers.userinfo, sizeof(userinfo));
        memcpy(dm_primary, client->pers.dm_primary, sizeof(dm_primary));
        G_InitClientPersistant(client);
        G_ClientUserinfoChanged(edict, userinfo);

        memcpy(client->pers.dm_primary, dm_primary, sizeof(client->pers.dm_primary));
        client->pers.enterTime   = enterTime;
        client->pers.teamnum     = team;
        client->pers.round_kills = round_kills;
    }

    // clear everything but the persistant data and fov
    saved = client->pers;

    memset(client, 0, sizeof(*client));
    client->pers = saved;

    client->ps.clientNum   = client - game.clients;
    client->lastActiveTime = level.inttime;
    client->ps.commandTime = level.svsTime;

    SetStopwatch(0);

#ifdef OPM_FEATURES
    m_bShowingHint = false;
#endif
}

void Player::InitState(void)
{
    gibbed       = false;
    pain         = 0;
    nextpaintime = 0;

    m_fMineDist      = 1000;
    m_fMineCheckTime = 0;
    m_sDmPrimary     = "";

    knockdown     = false;
    pain_dir      = PAIN_NONE;
    pain_type     = MOD_NONE;
    pain_location = -2;
    takedamage    = DAMAGE_AIM;
    deadflag      = DEAD_NO;
    flags &= ~FL_TEAMSLAVE;
    flags |= (FL_POSTTHINK | FL_THINK | FL_DIE_EXPLODE | FL_BLOOD);
    m_iMovePosFlags = MPF_POSITION_STANDING;

    if (!com_blood->integer) {
        flags &= ~(FL_DIE_EXPLODE | FL_BLOOD);
    }
}

void Player::InitHealth(void)
{
    static cvar_t *pMaxHealth = gi.Cvar_Get("g_maxplayerhealth", "250", 0);
    static cvar_t *pDMHealth  = gi.Cvar_Get("g_playerdmhealth", "100", 0);

    // Don't do anything if we're loading a server game.
    // This is either a loadgame or a restart
    if (LoadingSavegame) {
        return;
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER && !g_realismmode->integer) {
        max_health = pMaxHealth->integer;
    } else if (g_gametype->integer != GT_SINGLE_PLAYER && pDMHealth->integer > 0) {
        max_health = pDMHealth->integer;
    } else {
        // reset the health values
        max_health = 100;
    }

    health = max_health;

    // 2.0:
    //  Make sure to clear the heal rate and the dead flag when respawning
    //
    m_fHealRate = 0;
    edict->s.eFlags &= ~EF_DEAD;

    // Fixed in OPM
    //  This avoid losing weapons when dying and then immediately respawning
    CancelEventsOfType(EV_Player_DMDeathDrop);
    //  And this prevents the player from dying when respawning immediately after getting killed
    CancelEventsOfType(EV_Player_Dead);
}

void Player::InitModel(void)
{
    static const char *defaultAxisModel   = "models/player/german_wehrmacht_soldier.tik";
    static const char *defaultAlliedModel = "models/player/american_army.tik";

    // Fixed in 2.0:
    //  Make sure to detach from any object before initializing.
    //  To prevent client from respawning at the location of these objects.
    RemoveFromVehiclesAndTurrets();
    UnattachFromLadder(NULL);

    gi.clearmodel(edict);

    if (g_gametype->integer != GT_SINGLE_PLAYER && PA_IsPacificMap()) {
        // PA bodies are .hag/Granny drawn from the team marker
        // below; AA .tik names (german_wehrmacht_soldier etc.)
        // do not exist in PA data and must not be requested.
    } else if (g_gametype->integer == GT_SINGLE_PLAYER) {
        setModel("models/player/" + str(g_playermodel->string) + ".tik");
    } else if (dm_team == TEAM_AXIS) {
        size_t len = strlen(client->pers.dm_playergermanmodel);

        if (len >= 4 && !Q_stricmp(client->pers.dm_playergermanmodel + len - 4, "_fps")) {
            // Fixed in OPM
            //  Prevent the player from using the first-person model
            setModel(defaultAxisModel);
        } else if (Q_stricmpn(client->pers.dm_playergermanmodel, "german", 6)
                   && Q_stricmpn(client->pers.dm_playergermanmodel, "axis", 4)
                   //
                   // 2.30 models
                   //
                   && Q_stricmpn(client->pers.dm_playergermanmodel, "it", 2)
                   && Q_stricmpn(client->pers.dm_playergermanmodel, "sc", 2)) {
            setModel(defaultAxisModel);
        } else {
            setModel("models/player/" + str(client->pers.dm_playergermanmodel) + ".tik");
        }
    } else {
        size_t len = strlen(client->pers.dm_playermodel);

        if (len >= 4 && !Q_stricmp(client->pers.dm_playermodel + len - 4, "_fps")) {
            // Fixed in OPM
            //  Prevent the player from using the first-person model
            setModel(defaultAlliedModel);
        } else if (Q_stricmpn(client->pers.dm_playermodel, "american", 8)
                   && Q_stricmpn(client->pers.dm_playermodel, "allied", 6)) {
            setModel(defaultAlliedModel);
        } else {
            setModel("models/player/" + str(client->pers.dm_playermodel) + ".tik");
        }
    }

    //
    // Fallback to a default model if not found
    //
    if (!edict->tiki && !(g_gametype->integer != GT_SINGLE_PLAYER && PA_IsPacificMap())) {
        if (dm_team == TEAM_AXIS) {
            setModel("models/player/german_wehrmacht_soldier.tik");
        } else {
            setModel("models/player/american_army.tik");
        }
    }

    if (!edict->tiki) {
        // Pacific Assault: player bodies are .hag/Granny, no .tik
        // exists in PA data.  Do NOT hideModel(): that sets
        // SVF_NOCLIENT (solid is still trigger at this point), so
        // other clients never receive the entity -- bots were
        // invisible and the hitbox unshootable-looking.  Keep the
        // entity networked; cgame/renderer draw the bind-pose
        // .gr2 body from a marker (CG_PA_PlayerBodyMarker), team
        // from EF_ALLIES/EF_AXIS set here (the normal path below
        // is unreachable without a tiki).
        if (g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator()) {
            hideModel();
        } else {
            showModel();
        }
        edict->s.eFlags &= ~EF_ANY_TEAM;
        edict->s.eFlags &= ~EF_PA_FIRING;
        if (dm_team == TEAM_AXIS) {
            edict->s.eFlags |= EF_AXIS;
        } else if (dm_team == TEAM_ALLIES) {
            edict->s.eFlags |= EF_ALLIES;
        }
        /* modelindex 0 entities are dropped from snapshots
           unless SVF_SENDPVS (sv_snapshot.c) */
        edict->r.svFlags |= SVF_SENDPVS;
        /* authored PA hitbox: setsize "-16 -16 0" "16 16 92"
           in the MP .hag (AA default is 72 tall) */
        setSize(Vector(-16, -16, 0), Vector(16, 16, 92));
        G_SetClientConfigString(edict);
        return;
    }

    SetControllerTag(HEAD_TAG, gi.Tag_NumForName(edict->tiki, "Bip01 Head"));
    SetControllerTag(TORSO_TAG, gi.Tag_NumForName(edict->tiki, "Bip01 Spine2"));
    SetControllerTag(ARMS_TAG, gi.Tag_NumForName(edict->tiki, "Bip01 Spine1"));
    SetControllerTag(PELVIS_TAG, gi.Tag_NumForName(edict->tiki, "Bip01 Pelvis"));

    if (g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator()) {
        hideModel();
    } else {
        showModel();
    }

    if (GetActiveWeapon(WEAPON_MAIN)) {
        // Show the arms
        edict->s.eFlags &= ~EF_UNARMED;
    } else {
        edict->s.eFlags |= EF_UNARMED;
    }

    edict->s.eFlags &= ~EF_ANY_TEAM;

    if (dm_team == TEAM_ALLIES) {
        edict->s.eFlags |= EF_ALLIES;
    } else if (dm_team == TEAM_AXIS) {
        edict->s.eFlags |= EF_AXIS;
    }

    G_SetClientConfigString(edict);

    client->ps.iViewModelAnim        = 0;
    client->ps.iViewModelAnimChanged = 0;

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        if (dm_team == TEAM_AXIS) {
            if (m_voiceType <= PVT_AXIS_START || m_voiceType >= PVT_AXIS_END) {
                m_voiceType = PVT_AXIS_GERMAN;
            }
        } else {
            if (m_voiceType <= PVT_ALLIED_START || m_voiceType >= PVT_ALLIED_END) {
                m_voiceType = PVT_ALLIED_AMERICAN;
            }
        }
    } else {
        if (dm_team == TEAM_AXIS) {
            if (m_voiceType >= PVT_AXIS_END) {
                m_voiceType = PVT_AXIS_AXIS4;
            }
        } else {
            if (m_voiceType >= PVT_ALLIED_END) {
                m_voiceType = PVT_ALLIED_PILOT;
            }
        }
    }

#ifdef OPM_FEATURES
    InitModelFps();
#endif
}

void Player::InitPhysics(void)
{
    // Physics stuff
    oldvelocity  = vec_zero;
    velocity     = vec_zero;
    old_v_angle  = v_angle;
    gravity      = 1.0;
    falling      = false;
    mediumimpact = false;
    hardimpact   = false;
    setContents(CONTENTS_BODY);
    mass = 500;
    memset(&last_ucmd, 0, sizeof(last_ucmd));

    client->ps.groundTrace.fraction = 1.0f;

    // Added in OPM
    //  Prevent the player from being stuck
    flags &= ~FL_PARTIAL_IMMOBILE;
}

void Player::InitPowerups(void)
{
    // powerups
    poweruptimer = 0;
    poweruptype  = 0;
}

void Player::InitWorldEffects(void)
{
    // world effects
    next_painsound_time = 0;
}

void Player::InitMaxAmmo(void)
{
    GiveAmmo("pistol", 0, 200);
    GiveAmmo("rifle", 0, 200);
    GiveAmmo("smg", 0, 300);
    GiveAmmo("mg", 0, 500);
    GiveAmmo("grenade", 0, 5);
    GiveAmmo("agrenade", 0, 5);
    GiveAmmo("heavy", 0, 5);
    GiveAmmo("shotgun", 0, 50);

    if (g_target_game >= target_game_e::TG_MOHTT) {
        //
        // Team tactics ammunition
        //
        GiveAmmo("landmine", 0, 5);
    }

    if (g_target_game >= target_game_e::TG_MOHTA) {
        //
        // Team assault ammunition
        //
        GiveAmmo("smokegrenade", 0, 5);
        GiveAmmo("asmokegrenade", 0, 5);
        GiveAmmo("riflegrenade", 0, 3);
    }
}

void Player::InitWeapons(void)
{
    // Don't do anything if we're loading a server game.
    // This is either a loadgame or a restart
    if (LoadingSavegame) {
        return;
    }

    // Added in OPM
    //  This fixes a bug where player can charge then go to spectator or respawn.
    //  The grenade would immediately explode when firing
    charge_start_time = 0;
}

void Player::InitInventory(void) {}

void Player::InitView(void)
{
    // view stuff
    camera  = NULL;
    v_angle = vec_zero;
    SetViewAngles(v_angle);
    viewheight = DEFAULT_VIEWHEIGHT;

    // blend stuff
    damage_blend = vec_zero;
}

void Player::ChooseSpawnPoint(void)
{
    // set up the player's spawn location
    PlayerStart *p = SelectSpawnPoint(this);
    setOrigin(p->origin + Vector(0, 0, 1));
#ifdef __SWITCH__
    // Keep the player-state origin in sync with the entity origin so the first
    // Pmove (which reads client->ps.origin) doesn't snap the player back to
    // (0,0,0). The MP ClientBegin path does this explicitly; the SP path relied
    // on it happening implicitly, which doesn't hold on the single-binary Switch.
    client->ps.origin[0] = origin[0];
    client->ps.origin[1] = origin[1];
    client->ps.origin[2] = origin[2];
#endif
    origin.copyTo(edict->s.origin2);
    edict->s.renderfx |= RF_FRAMELERP;

    if (g_gametype->integer != GT_SINGLE_PLAYER && !IsSpectator()) {
        KillBox(this);
    }

    setAngles(p->angles);
    SetViewAngles(p->angles);
    SetupView();

    VectorCopy(origin, client->ps.vEyePos);
    client->ps.vEyePos[2] += client->ps.viewheight;

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        for (int i = 1; i <= 4; i++) {
            Event *ev = new Event(EV_SetViewangles);
            ev->AddVector(p->angles);
            PostEvent(ev, level.frametime * i);
        }
    }

    if (p->m_bDeleteOnSpawn) {
        delete p;
    } else {
        p->Unregister(STRING_SPAWN);
        m_pLastSpawnpoint = p;
    }
}

void Player::EndLevel(Event *ev)
{
    if (IsDead()) {
        ScriptError("cannot do player.endlevel if the player is dead");
        return;
    }

    InitPowerups();
    if (health > max_health) {
        health = max_health;
    }

    if (health < 1) {
        health = 1;
    }
}

void Player::Respawn(Event *ev)
{
    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        bool bOldVoted;

        if (health <= 0.0f) {
            DeadBody(NULL);
            hideModel();
        }

        respawn_time = level.time;
        PA_WeapState(entnum).respawnAt = 0;
        PA_WeapState(entnum).respawnShown = -1;

        FreeInventory();

        // Save the previous vote value
        bOldVoted = client->ps.voted;
        Init();
        client->ps.voted = bOldVoted;
        client->ps.pm_flags |= PMF_RESPAWNED;

        SetInvulnerable();

        // Clear the center message
        gi.centerprintf(edict, " ");
        m_bReadyToRespawn = false;
    } else {
#ifdef __SWITCH__
        /* Saving is disabled on the Switch, so g_lastsave still holds a stale
         * save name from another level -- loadlastgame would warp the player to
         * the wrong map on death. Restart the current level instead. */
        gi.SendConsoleCommand("restart\n");
#else
        if (g_lastsave->string && *g_lastsave->string) {
            gi.SendConsoleCommand("loadlastgame\n");
        } else {
            gi.SendConsoleCommand("restart\n");
        }
#endif

        logfile_started = qfalse;
    }

    //
    // Added in OPM
    //
    Unregister(STRING_RESPAWN);
}

void Player::SetDeltaAngles(void)
{
    int i;

    // Use v_angle since we may be in a camera
    for (i = 0; i < 3; i++) {
        client->ps.delta_angles[i] = ANGLE2SHORT(v_angle[i]);
    }
}

void Player::Obituary(Entity *attacker, Entity *inflictor, int meansofdeath, int iLocation)
{
    str      s1;
    str      s2;
    qboolean bDispLocation;

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }

    s1            = "x";
    s2            = "x";
    bDispLocation = qfalse;

    if (attacker == this) {
        //
        // Player killed themselves
        //
        switch (meansofdeath) {
        case MOD_SUICIDE:
            s1 = "took himself out of commision";
            break;
        case MOD_LAVA:
            s1 = "was burned to a crisp";
            break;
        case MOD_SLIME:
            s1 = "was melted to nothing";
            break;
        case MOD_FALLING:
            s1 = "cratered";
            break;
        case MOD_EXPLOSION:
            s1 = "blew himself up";
            break;
        case MOD_GRENADE:
            if (G_Random() >= 0.5f) {
                s1 = "played catch with himself";
            } else {
                s1 = "tripped on his own grenade";
            }
            break;
        case MOD_ROCKET:
            s1 = "rocketed himself";
            break;
        case MOD_BULLET:
            if (iLocation > -1) {
                s1 = "shot himself";
            } else {
                s1            = "shot himself in the";
                bDispLocation = qtrue;
            }
            break;
        case MOD_FAST_BULLET:
            if (iLocation == HITLOC_GENERAL || iLocation == HITLOC_MISS) {
                s1 = "shot himself";
            } else {
                s1            = "shot himself in the";
                bDispLocation = qtrue;
            }
            break;
        case MOD_LANDMINE:
            s1 = "was hoist on his own pitard";
            break;
        default:
            s1 = "died";
            break;
        }

        if (bDispLocation && g_obituarylocation->integer) {
            str szConv2 = s2 + " in the " + G_LocationNumToDispString(iLocation);

            G_PrintfClient(edict, "%s\n", szConv2.c_str());

            G_PrintDeathMessage(s1, szConv2.c_str(), "x", client->pers.netname, this, "s");
        } else {
            G_PrintfClient(edict, "%s\n", s1.c_str());

            G_PrintDeathMessage(s1.c_str(), s2.c_str(), "x", client->pers.netname, this, "s");
        }
    } else if (attacker && attacker->client) {
        //
        // Killed by another player
        //
        Weapon *pAttackerWeap = NULL;

        if (attacker->IsSubclassOfPlayer()) {
            pAttackerWeap = ((Player *)attacker)->GetActiveWeapon(WEAPON_MAIN);
        }

        switch (meansofdeath) {
        case MOD_CRUSH:
        case MOD_CRUSH_EVERY_FRAME:
            s1 = "was crushed by";
            break;
        case MOD_TELEFRAG:
            s1 = "was telefragged by";
            break;
        case MOD_LAVA:
        case MOD_FIRE:
        case MOD_ON_FIRE:
            s1 = "was burned up by";
            break;
        case MOD_SLIME:
            s1 = "was melted by";
            break;
        case MOD_FALLING:
            s1 = "was pushed over the edge by";
            break;
        case MOD_EXPLOSION:
            s1 = "was blown away by";
            break;
        case MOD_GRENADE:
            if (G_Random() >= 0.5f) {
                s1 = "tripped on";
                s2 = "'s grenade";
            } else {
                s1 = "is picking";
                s2 = "'s shrapnel out of his teeth";
            }
            break;
        case MOD_ROCKET:
            s1 = "took";
            if (G_Random() >= 0.5f) {
                s2 = "'s rocket right in the kisser";
            } else {
                s2 = "'s rocket in the face";
            }
            break;
        case MOD_IMPACT:
            s1 = "was knocked out by";
            break;
        case MOD_BULLET:
        case MOD_FAST_BULLET:
            s1 = "was shot by";

            if (pAttackerWeap) {
                if (pAttackerWeap->GetWeaponClass() & WEAPON_CLASS_PISTOL) {
                    s1 = "was gunned down by";
                } else if (pAttackerWeap->GetWeaponClass() & WEAPON_CLASS_RIFLE) {
                    if (pAttackerWeap->GetZoom()) {
                        s1 = "was sniped by";
                    } else {
                        s1 = "was rifled by";
                    }
                } else if (pAttackerWeap->GetWeaponClass() & WEAPON_CLASS_SMG) {
                    s1 = "was perforated by";
                    s2 = "'s' SMG";
                } else if (pAttackerWeap->GetWeaponClass() & WEAPON_CLASS_MG) {
                    s1 = "was machine-gunned by";
                }
            }

            if (iLocation > -1) {
                bDispLocation = qtrue;
            }
            break;
        case MOD_VEHICLE:
            s1 = "was run over by";
            break;
        case MOD_IMPALE:
            s1 = "was impaled by";
            break;
        case MOD_BASH:
            if (G_Random() >= 0.5f) {
                s1 = "was bashed by";
            } else {
                s1 = "was clubbed by";
            }
            break;
        case MOD_SHOTGUN:
            if (G_Random() >= 0.5f) {
                s1 = "was hunted down by";
            } else {
                s1 = "was pumped full of buckshot by";
            }
            break;
        case MOD_LANDMINE:
            s1 = "stepped on";
            s2 = "'s landmine";
            break;
        default:
            s1 = "was killed by";
            break;
        }

        if (bDispLocation && g_obituarylocation->integer) {
            str szConv2 = s2 + " in the " + G_LocationNumToDispString(iLocation);

            G_PrintDeathMessage(
                s1.c_str(), szConv2.c_str(), attacker->client->pers.netname, client->pers.netname, this, "p"
            );

            if (dedicated->integer) {
                str szLoc1, szLoc2;

                szLoc1 = gi.LV_ConvertString(s1.c_str());
                if (s2 == 'x') {
                    G_PrintfClient(edict, "%s %s\n", szLoc1.c_str(), attacker->client->pers.netname);
                } else {
                    szLoc2 = gi.LV_ConvertString(szConv2.c_str());
                    G_PrintfClient(edict, "%s %s%s\n", szLoc1.c_str(), attacker->client->pers.netname, szLoc2.c_str());
                }
            }
        } else {
            G_PrintDeathMessage(
                s1.c_str(), s2.c_str(), attacker->client->pers.netname, client->pers.netname, this, "p"
            );

            if (dedicated->integer) {
                str szLoc1, szLoc2;

                szLoc1 = gi.LV_ConvertString(s1.c_str());
                if (s2 == 'x') {
                    G_PrintfClient(edict, "%s %s\n", szLoc1.c_str(), attacker->client->pers.netname);
                } else {
                    szLoc2 = gi.LV_ConvertString(s2.c_str());
                    G_PrintfClient(edict, "%s %s%s\n", szLoc1.c_str(), attacker->client->pers.netname, szLoc2.c_str());
                }
            }
        }
    } else {
        //
        // No attacker and not self
        //
        switch (meansofdeath) {
        case MOD_LAVA:
            s1 = "was burned to a crisp";
            break;
        case MOD_SLIME:
            s1 = "was melted to nothing";
            break;
        case MOD_FALLING:
            s1 = "cratered";
            break;
        case MOD_EXPLOSION:
            s1 = "blew up";
            break;
        case MOD_GRENADE:
            s1 = "caught some shrapnel";
            break;
        case MOD_ROCKET:
            s1 = "caught a rocket";
            break;
        case MOD_BULLET:
        case MOD_FAST_BULLET:
            if (iLocation == HITLOC_GENERAL || iLocation == HITLOC_MISS) {
                s1 = "was shot";
            } else {
                s1            = "was shot in the";
                bDispLocation = qtrue;
            }
            break;
        case MOD_LANDMINE:
            s1 = "stepped on a land mine";
            break;
        default:
            s1 = "died";
            break;
        }

        if (bDispLocation && g_obituarylocation->integer) {
            str szConv2 = s2 + " in the " + G_LocationNumToDispString(iLocation);

            G_PrintDeathMessage(s1.c_str(), szConv2.c_str(), "x", client->pers.netname, this, "w");
        } else {
            G_PrintDeathMessage(s1.c_str(), s2.c_str(), "x", client->pers.netname, this, "w");
        }

        G_PrintfClient(edict, "%s\n", gi.LV_ConvertString(s1.c_str()));
    }
}

void Player::Dead(Event *ev)
{
    if (deadflag == DEAD_DEAD) {
        return;
    }

    health   = 0;
    deadflag = DEAD_DEAD;

    edict->s.renderfx &= ~RF_SHADOW;
    server_new_buttons = 0;

    CancelEventsOfType(EV_Player_Dead);

    // stop animating
    StopPartAnimating(legs);

    // pause the torso anim
    PausePartAnim(torso);

    partAnim[torso] = "";

    if (m_fPainBlend != 0) {
        // Clear pain blend
        StopAnimating(ANIMSLOT_PAIN);
        edict->s.frameInfo[ANIMSLOT_PAIN].weight = 0;
        m_fPainBlend                             = 0;
        animdone_Pain                            = false;
    }

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        if (PA_IsPacificMap()
            && PA_WeapState(entnum).respawnAt > 0) {
            /* click path gated to the retail countdown too */
            respawn_time = PA_WeapState(entnum).respawnAt;
        } else if (dmManager.AllowRespawn()) {
            respawn_time = level.time + 1.0f;
        } else {
            respawn_time = level.time + 2.0f;
        }
    } else if (level.current_map && *level.current_map) {
        G_BeginIntermission(level.current_map, TRANS_LEVEL);
    } else {
        respawn_time = level.time + 1.f;
    }

    ZoomOff();

    if (ShouldForceSpectatorOnDeath()) {
        m_bDeathSpectator = true;

        Spectator();
        SetPlayerSpectateRandom();
    }
}

void Player::Killed(Event *ev)
{
    Entity *attacker;
    Entity *inflictor;
    int     meansofdeath;
    int     location;
    Event  *event;

    //
    // Added in OPM
    // This one is openmohaa-specific
    //  Custom killed event will do the job
    //
    if (m_killedLabel.IsSet()) {
        event = new Event(0, ev->NumArgs());
        for (int i = 1; i <= ev->NumArgs(); i++) {
            event->AddValue(ev->GetValue(i));
        }
        m_killedLabel.Execute(this, event);
        delete event;

        Unregister(STRING_DEATH);
        return;
    }

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        current_team->AddDeaths(this, 1);
    } else {
        AddDeaths(1);
    }

    attacker     = ev->GetEntity(1);
    inflictor    = ev->GetEntity(3);
    meansofdeath = ev->GetInteger(9);
    location     = ev->GetInteger(10);

    if (attacker && inflictor) {
        Obituary(attacker, inflictor, meansofdeath, location);
    }

    RemoveFromVehiclesAndTurrets();

    if (g_gametype->integer != GT_SINGLE_PLAYER && attacker && attacker->IsSubclassOfPlayer()) {
        static_cast<Player *>(attacker)->KilledPlayerInDeathmatch(this, (meansOfDeath_t)meansofdeath);
    }

    /* PA death: retail anims_shared.hag selects the death
       anim by stance/speed/hit location/shot direction
       (front/back/head/arm/leg/crouch/running sets); we
       played one generic finalshot for every death and
       the corpse kept the standing bbox, so bodies fell
       through/hovered and settled wrong.  Pack the variant
       for the renderer, shrink to a lying bbox, and give
       the toss body the shot impulse.  PA maps only. */
    if (g_gametype->integer != GT_SINGLE_PLAYER && PA_IsPacificMap()) {
        PAWeaponState &dw = PA_WeapState(entnum);
        Vector dir = ev->GetVector(5);
        Vector fwd;
        v_angle.AngleVectors(&fwd, NULL, NULL);
        float facing = fwd.x * dir.x + fwd.y * dir.y;
        float speed = velocity.length();
        int variant;
        if (m_iMovePosFlags & MPF_POSITION_PRONE) {
            variant = 14;
        } else if (m_iMovePosFlags & MPF_POSITION_CROUCHING) {
            variant = location == HITLOC_HEAD
                          || location == HITLOC_HELMET ? 12 : 13;
        } else if (location == HITLOC_HEAD
                   || location == HITLOC_HELMET
                   || location == HITLOC_NECK) {
            variant = 3;
        } else if (location == HITLOC_L_ARM_UPPER
                   || location == HITLOC_L_ARM_LOWER
                   || location == HITLOC_L_HAND) {
            variant = 4;
        } else if (location == HITLOC_R_ARM_UPPER
                   || location == HITLOC_R_ARM_LOWER
                   || location == HITLOC_R_HAND) {
            variant = 5;
        } else if (location == HITLOC_L_LEG_UPPER
                   || location == HITLOC_L_LEG_LOWER
                   || location == HITLOC_L_FOOT) {
            variant = 6;
        } else if (location == HITLOC_R_LEG_UPPER
                   || location == HITLOC_R_LEG_LOWER
                   || location == HITLOC_R_FOOT) {
            variant = 7;
        } else if (location == HITLOC_PELVIS) {
            variant = 8;
        } else if (speed > 120.0f) {
            variant = facing > 0 ? 10 : 11;
        } else if (facing > 0.3f) {
            variant = 1; /* shot from back */
        } else if (facing < -0.3f) {
            variant = 2; /* shot from front */
        } else {
            variant = 0; /* generic finalshot */
        }
        dw.deathVariant = variant;
        if (dw.mgIndex >= 0) {
            pa_mgs[dw.mgIndex].userEnt = -1;
            dw.mgIndex = -1;
        }
        gi.Printf("PA_Death: %s variant=%i loc=%i facing=%.2f "
                  "speed=%.0f mod=%i\n",
                  client ? client->pers.netname : "?",
                  variant, location, facing, speed, meansofdeath);
        /* Retail auto respawn: g_respawn_time (server cfg
           default 10, vote options 0/10/20/30/45/60/90/120)
           counts down from death, then respawns without a
           click -- player and bots alike.  Was AA click-to-
           respawn after 1s, so PA deaths sat dead. */
        {
            float interval = gi.Cvar_Get("g_respawn_time", "10",
                                         CVAR_SERVERINFO)->value;
            if (interval < 0) interval = 0;
            dw.respawnAt = level.time + interval;
            dw.respawnShown = -1;
            gi.Printf("PA_Respawn: %s countdown %.0fs auto at %.1f\n",
                      client ? client->pers.netname : "?",
                      interval, dw.respawnAt);
        }
        /* retail backpack death drop (mp_backpack.scr);
           incapacitated was already cleared by tap-out /
           finishing move, a direct kill drops too */
        dw.incapacitated = false;
        PA_DropBackpack(this, true);
        PA_SyncClassVars(this);
    }

    deadflag = DEAD_DYING;
    health   = 0;

    event = new Event(EV_Pain, 10);

    event->AddEntity(attacker);
    event->AddFloat(ev->GetFloat(2));
    event->AddEntity(inflictor);
    event->AddVector(ev->GetVector(4));
    event->AddVector(ev->GetVector(5));
    event->AddVector(ev->GetVector(6));
    event->AddInteger(ev->GetInteger(7));
    event->AddInteger(ev->GetInteger(8));
    event->AddInteger(ev->GetInteger(9));
    event->AddInteger(ev->GetInteger(10));

    ProcessEvent(event);

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        if (HasItem("Binoculars")) {
            takeItem("Binoculars");
        }

        PostEvent(EV_Player_DMDeathDrop, 0.1f);
        edict->s.eFlags |= EF_DEAD;
        edict->s.eFlags &= ~EF_PA_FIRING;
    }

    edict->clipmask = MASK_DEADSOLID;
    setContents(CONTENTS_CORPSE);
    setSolidType(SOLID_NOT);
    setMoveType(MOVETYPE_TOSS);
    if (g_gametype->integer != GT_SINGLE_PLAYER && PA_IsPacificMap()) {
        /* lying corpse: authored death anims end prone/
           supine ~16u thick; standing 92u bbox made the
           toss body snag/float on terrain and props */
        setSize(Vector(-16, -16, 0), Vector(16, 16, 24));
        Vector dir = ev->GetVector(5);
        float kb = ev->GetInteger(7);
        if (kb > 0 && dir.length() > 0.01f) {
            velocity += dir * (kb * 0.35f);
            if (velocity.z < 40.0f) velocity.z = 40.0f;
        }
    }

    angles.x = 0;
    angles.z = 0;
    setAngles(angles);

    //
    // change music
    //
    ChangeMusic("failure", "normal", true);

    takedamage = DAMAGE_NO;

    // Post a dead event just in case
    PostEvent(EV_Player_Dead, 5.0f);
    ZoomOff();

    if (g_voiceChat->integer) {
        if (m_voiceType == PVT_ALLIED_MANON) {
            //
            // manon_death doesn't exist in 2.0 anymore.
            // The code is left just in case
            //
            Sound("manon_death", CHAN_VOICE, -1.0f, 160, NULL, -1.0f, 1, 0, 1, 1200);
        } else {
            Sound("player_death");
        }
    } else {
        Sound("player_death");
    }

    if (m_fPainBlend) {
        //
        // 2.0: No more pain animation after death
        //
        animdone_Pain = true;
    }

    //
    // Added in OPM
    //  Scripted events
    //
    event = new Event(0, 11);

    event->AddEntity(ev->GetEntity(1));
    event->AddFloat(ev->GetFloat(2));
    event->AddEntity(ev->GetEntity(3));
    event->AddVector(ev->GetVector(4));
    event->AddVector(ev->GetVector(5));
    event->AddVector(ev->GetVector(6));
    event->AddInteger(ev->GetInteger(7));
    event->AddInteger(ev->GetInteger(8));
    event->AddInteger(ev->GetInteger(9));
    event->AddInteger(ev->GetInteger(10));
    event->AddEntity(this);

    scriptDelegate_kill.Trigger(this, *event);
    scriptedEvents[SE_KILL].Trigger(event);

    Unregister(STRING_DEATH);
}

void Player::EventDMDeathDrop(Event *ev)
{
    Weapon   *weapon = GetActiveWeapon(WEAPON_MAIN);
    SpawnArgs args;
    ClassDef *cls;

    if (!m_bDontDropWeapons && weapon && weapon->IsSubclassOfWeapon()) {
        weapon->Drop();
    }

    args.setArg("model", "models/items/dm_50_healthbox.tik");

    cls = args.getClassDef();
    if (cls) {
        Item *item = (Item *)cls->newInstance();
        if (item) {
            if (item->IsSubclassOfItem()) {
                item->setModel("models/items/dm_50_healthbox.tik");

                item->SetOwner(this);
                item->ProcessPendingEvents();
                item->Drop();
            } else {
                // useless and not pickupable, delete it
                delete item;
            }
        }
    }

    FreeInventory();
}

void Player::EventStopwatch(Event *ev)
{
    stopWatchType_t eType = SWT_NORMAL;

    int iDuration = ev->GetInteger(1);
    if (iDuration < 0) {
        ScriptError("duration < 0");
    }

    if (ev->NumArgs() > 1) {
        eType = static_cast<stopWatchType_t>(ev->GetInteger(2));
    } else {
        eType = SWT_NORMAL;
    }

    SetStopwatch(iDuration, eType);
}

void Player::SetStopwatch(int iDuration, stopWatchType_t type)
{
    int  iStartTime;
    char szCmd[256];

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        if (type != SWT_NORMAL) {
            iStartTime = (int)(level.svsFloatTime * 1000.f);
        } else {
            iStartTime = 0;
            if (iDuration) {
                iStartTime = ceil(level.svsFloatTime * 1000.f);
            }
        }

        Com_sprintf(szCmd, sizeof(szCmd), "stopwatch %i %i %i", iStartTime, iDuration, type);
    } else {
        iStartTime = 0;
        if (iDuration) {
            iStartTime = (int)level.svsFloatTime;
        }

        Com_sprintf(szCmd, sizeof(szCmd), "stopwatch %i %i", iStartTime, iDuration);
    }

    gi.SendServerCommand(edict - g_entities, szCmd);
}

void Player::KilledPlayerInDeathmatch(Player *killed, meansOfDeath_t meansofdeath)
{
    DM_Team *pDMTeam;

    pDMTeam = killed->GetDM_Team();

    if (meansofdeath == MOD_TELEFRAG) {
        //
        // Added in OPM
        //  Telefrag isn't the fault of anyone
        //  so don't count any kill
        //
        return;
    }

    if (killed == this) {
        pDMTeam->AddKills(this, -1);
        gi.SendServerCommand(
            edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", gi.LV_ConvertString("You killed yourself")
        );

        return;
    }

    if (pDMTeam == GetDM_Team() && g_gametype->integer >= GT_TEAM) {
        //
        // A teammate was killed
        //
        current_team->AddKills(this, -1);
        num_team_kills++;
    } else {
        current_team->AddKills(this, 1);
    }

    gi.SendServerCommand(
        edict - g_entities,
        "print \"" HUD_MESSAGE_WHITE "%s %s\n\"",
        gi.LV_ConvertString("You killed"),
        killed->client->pers.netname
    );
}

void Player::Pain(Event *ev)
{
    float   damage, yawdiff;
    Entity *attacker;
    int     meansofdeath;
    Vector  dir, pos, attack_angle;
    int     iLocation;

    attacker     = ev->GetEntity(1);
    damage       = ev->GetFloat(2);
    pos          = ev->GetVector(4);
    dir          = ev->GetVector(5);
    meansofdeath = ev->GetInteger(9);
    iLocation    = ev->GetInteger(10);

    if (!damage && !knockdown) {
        return;
    }

    client->ps.stats[STAT_LAST_PAIN] = damage;

    // Determine direction
    attack_angle = dir.toAngles();
    yawdiff      = angles[YAW] - attack_angle[YAW] + 180;
    yawdiff      = AngleNormalize180(yawdiff);

    if (yawdiff > -45 && yawdiff < 45) {
        pain_dir = PAIN_FRONT;
    } else if (yawdiff < -45 && yawdiff > -135) {
        pain_dir = PAIN_LEFT;
    } else if (yawdiff > 45 && yawdiff < 135) {
        pain_dir = PAIN_RIGHT;
    } else {
        pain_dir = PAIN_REAR;
    }

    pain_type     = (meansOfDeath_t)meansofdeath;
    pain_location = iLocation;

    // Only set the regular pain level if enough time since last pain has passed
    if (((level.time > nextpaintime) && take_pain) || IsDead()) {
        pain = damage;
    }

    // add to the damage inflicted on a player this frame
    // the total will be turned into screen blends and view angle kicks
    // at the end of the frame
    damage_blood += damage;
    damage_from += dir * damage;
    damage_yaw = dir.toYaw() * 10.0f;

    if (damage_yaw == client->ps.stats[STAT_DAMAGEDIR]) {
        if (damage_yaw < 1800.0f) {
            damage_yaw += 1.0f;
        } else {
            damage_yaw -= 1.0f;
        }
    }

    if (g_gametype->integer != GT_SINGLE_PLAYER && attacker && attacker->client && attacker != this) {
        gi.MSG_SetClient(attacker->edict - g_entities);
        if (IsDead()) {
            gi.MSG_StartCGM(BG_MapCGMToProtocol(g_protocol, CGM_NOTIFY_KILL));
        } else {
            gi.MSG_StartCGM(BG_MapCGMToProtocol(g_protocol, CGM_NOTIFY_HIT));
        }
        gi.MSG_EndCGM();
    }

    if (IsDead()) {
        return;
    }

    if (g_voiceChat->integer) {
        if (m_voiceType == PVT_ALLIED_MANON) {
            //
            // Removed in 2.0
            //  manon voice was removed in 2.0 but it's still allowed in OPM
            //
            Sound("manon_pain", CHAN_DIALOG, -1, 160, NULL, -1, 1, 0, 1, 1200);
        } else {
            Sound("player_pain");
        }
    } else {
        Sound("player_pain");
    }
}

void Player::DoUse(Event *ev)
{
    gentity_t *hit;
    int        touch[MAX_GENTITIES];
    int        num;
    int        i;
    bool       bWasInTurretOrVehicle;

    if (g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator()) {
        // Prevent using stuff while spectating
        return;
    }

    if (IsDead()) {
        // Dead players mustn't use
        return;
    }

    if (edict->r.svFlags & SVF_NOCLIENT) {
        // Fixed in OPM
        //  Clients that are not sent to other clients cannot use objects.
        //  Some mods make players non-solid, hide them and turn physics off
        //  as a way to spectate other players or for cinematics.
        //  This prevent players to use objects such as doors
        return;
    }

    bWasInTurretOrVehicle = m_pVehicle || m_pTurret;

    if (bWasInTurretOrVehicle) {
        RemoveFromVehiclesAndTurretsInternal();
        return;
    }

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        if ((buttons & BUTTON_ATTACKLEFT) || (buttons & BUTTON_ATTACKRIGHT)) {
            //
            // Added in 2.0
            //  Only allow use if the player isn't holding attack buttons
            //
            return;
        }
    }

    num = getUseableEntities(touch, MAX_GENTITIES, true);

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        // Fixed in 2.0
        //  The loop stops when the player uses a turret
        //  this prevents the turret from being deleted
        //  after being attached to the player
        //
        for (i = 0; i < num; i++) {
            hit = &g_entities[touch[i]];

            if (!hit->inuse) {
                continue;
            }

            Event *event = new Event(EV_Use);
            event->AddListener(this);

            hit->entity->ProcessEvent(event);

            if (m_pVehicle || m_pTurret) {
                break;
            }
        }
    } else {
        //
        // Backward compatibility
        // It still allows 1.11 SP to work properly
        // Such as in m1l1 when the player must man the mounted machine gun
        for (i = 0; i < num; i++) {
            hit = &g_entities[touch[i]];

            if (!hit->inuse) {
                continue;
            }

            Event *event = new Event(EV_Use);
            event->AddListener(this);

            hit->entity->ProcessEvent(event);
        }
    }

    if (!bWasInTurretOrVehicle && m_pVehicle) {
        //
        // Added in 2.30
        //  Make the vehicle also invincible if the player is invincible
        //
        if (flags & FL_GODMODE) {
            m_pVehicle->flags |= FL_GODMODE;
        } else {
            m_pVehicle->flags &= ~FL_GODMODE;
        }
    }
}

void Player::TouchStuff(pmove_t *pm)
{
    gentity_t *other;
    Event     *event;
    int        i;
    int        j;

    //
    // clear out any conditionals that are controlled by touching
    //
    toucheduseanim = NULL;

    if (getMoveType() != MOVETYPE_NOCLIP) {
        G_TouchTriggers(this);
    }

    // touch other objects
    for (i = 0; i < pm->numtouch; i++) {
        other = &g_entities[pm->touchents[i]];

        for (j = 0; j < i; j++) {
            gentity_t *ge = &g_entities[j];

            if (ge == other) {
                break;
            }
        }

        if (j != i) {
            // duplicated
            continue;
        }

        // Don't bother touching the world
        if ((!other->entity) || (other->entity == world)) {
            continue;
        }

        event = new Event(EV_Touch);
        event->AddEntity(this);
        other->entity->ProcessEvent(event);

        event = new Event(EV_Touch);
        event->AddEntity(other->entity);
        ProcessEvent(event);
    }
}

void Player::GetMoveInfo(pmove_t *pm)
{
    moveresult = pm->moveresult;

    // Changed in OPM
    //  When dead, allow the player to rotate in noclip mode
    if ((deadflag == DEAD_NO || getMoveType() == MOVETYPE_NOCLIP) || (g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator())) {
        v_angle[0] = pm->ps->viewangles[0];
        v_angle[1] = pm->ps->viewangles[1];
        v_angle[2] = pm->ps->viewangles[2];

        if (moveresult == MOVERESULT_TURNED) {
            angles.y = v_angle[1];
            setAngles(angles);
            SetViewAngles(angles);
        }
    }

    setOrigin(Vector(pm->ps->origin[0], pm->ps->origin[1], pm->ps->origin[2]));

    if (pm->ps->groundEntityNum != ENTITYNUM_NONE) {
        float backoff;
        float change;
        int   i;

        backoff = DotProduct(pm->ps->groundTrace.plane.normal, pm->ps->velocity);

        for (i = 0; i < 3; i++) {
            change = pm->ps->groundTrace.plane.normal[i] * backoff;
            pm->ps->velocity[i] -= change;
        }
    }

    // Set the ground entity
    groundentity = NULL;
    if (pm->ps->groundEntityNum != ENTITYNUM_NONE) {
        groundentity = &g_entities[pm->ps->groundEntityNum];
        airspeed     = 200;

        if (!groundentity->entity || groundentity->entity->getMoveType() == MOVETYPE_NONE) {
            m_vPushVelocity = vec_zero;
        }

        //
        // Fixed in OPM
        //  Disable predictions when the groundentity is moving up/down, looks like shaky otherwise
        if (groundentity->entity && groundentity->entity != this && groundentity->entity->velocity[2] != 0) {
            pm->ps->pm_flags |= PMF_NO_PREDICTION;
        }
    } else if (m_pGlueMaster) {
        // Added in OPM
        //  Use the glue master for the ground entity to make the viewmodel will stay still
        pm->ps->groundEntityNum = m_pGlueMaster->entnum;
    }

    velocity = Vector(pm->ps->velocity[0], pm->ps->velocity[1], pm->ps->velocity[2]);

    if ((client->ps.pm_flags & PMF_FROZEN) || (client->ps.pm_flags & PMF_NO_MOVE)) {
        velocity = vec_zero;
    } else {
        setSize(pm->mins, pm->maxs);
        viewheight = pm->ps->viewheight;
    }

    // water type and level is set in the predicted code
    waterlevel = pm->waterlevel;
    watertype  = pm->watertype;
}

void Player::SetMoveInfo(pmove_t *pm, usercmd_t *ucmd)
{
    Vector move;

    // set up for pmove
    memset(pm, 0, sizeof(pmove_t));

    velocity.copyTo(client->ps.velocity);

    pm->ps = &client->ps;

    if (ucmd) {
        pm->cmd = *ucmd;
    }

    if (sv_drawtrace->integer <= 1) {
        pm->trace = gi.trace;
    } else {
        pm->trace = &G_PMDrawTrace;
    }

    pm->tracemask     = MASK_PLAYERSOLID;
    pm->pointcontents = gi.pointcontents;

    pm->ps->origin[0] = origin.x;
    pm->ps->origin[1] = origin.y;
    pm->ps->origin[2] = origin.z;

    /*
    pm->mins[0] = mins.x;
    pm->mins[1] = mins.y;
    pm->mins[2] = mins.z;

    pm->maxs[0] = maxs.x;
    pm->maxs[1] = maxs.y;
    pm->maxs[2] = maxs.z;
    */

    pm->ps->velocity[0] = velocity.x;
    pm->ps->velocity[1] = velocity.y;
    pm->ps->velocity[2] = velocity.z;

    pm->pmove_fixed = pmove_fixed->integer;
    pm->pmove_msec  = pmove_msec->integer;

    if (pmove_msec->integer < 8) {
        pm->pmove_msec = 8;
    } else if (pmove_msec->integer > 33) {
        pm->pmove_msec = 33;
    }

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        if (g_gametype->integer != GT_SINGLE_PLAYER) {
            //
            // Added in 2.0
            // In multiplayer mode, specify if the player can lean while moving
            //
            if (dmflags->integer & DF_ALLOW_LEAN_MOVEMENT) {
                pm->alwaysAllowLean = qtrue;
            } else {
                pm->alwaysAllowLean = qfalse;
            }
        } else {
            pm->alwaysAllowLean = qfalse;
        }

        pm->leanMax          = 45.f;
        pm->leanAdd          = 6.f;
        pm->leanRecoverSpeed = 8.5f;
        pm->leanSpeed        = 2.f;
    } else {
        pm->alwaysAllowLean = qtrue;
        if (g_gametype->integer != GT_SINGLE_PLAYER) {
            pm->leanMax = 40.f;
        } else {
            // Don't allow lean in single-player, like in the original game
            pm->leanMax = 0;
        }

        pm->leanAdd          = 10.f;
        pm->leanRecoverSpeed = 15.f;
        pm->leanSpeed        = 4.f;
    }

    pm->protocol = g_protocol;

    if (PA_IsPacificMap()) {
        // PA-gated: retail terrain (Bataan median slope 24deg,
        // 11% past AA's 45.6deg walk limit) needs a steeper
        // walk limit and a taller step; AA maps keep 0.7/18.
        // Cvars so John can A/B the feel against retail.
        pm->walkNormal = gi.Cvar_Get("pa_walk_normal", "0.45", 0)->value;
        pm->stepSize   = gi.Cvar_Get("pa_step_size", "32", 0)->value;
    }

    // Added in OPM
    //  Initialize the ground entity
    pm->ps->groundEntityNum = ENTITYNUM_NONE;
}

pmtype_t Player::GetMovePlayerMoveType(void)
{
    if (getMoveType() == MOVETYPE_NOCLIP || IsSpectator()) {
        return PM_NOCLIP;
    } else if (deadflag) {
        return PM_DEAD;
    } else if (movecontrol == MOVECONTROL_CLIMBWALL) {
        return PM_CLIMBWALL;
    } else {
        return PM_NORMAL;
    }
}

void Player::CheckGround(void)
{
    pmove_t pm;

    SetMoveInfo(&pm, current_ucmd);
    Pmove_GroundTrace(&pm);
    GetMoveInfo(&pm);
}

qboolean Player::AnimMove(Vector& move, Vector *endpos)
{
    Vector  up;
    Vector  down;
    trace_t trace;
    int     mask;
    Vector  start(origin);
    Vector  end(origin + move);

    mask = MASK_PLAYERSOLID;

    // test the player position if they were a stepheight higher
    trace = G_Trace(start, mins, maxs, end, this, mask, true, "AnimMove");
    if (trace.fraction < 1) {
        if ((movecontrol == MOVECONTROL_HANGING) || (movecontrol == MOVECONTROL_CLIMBWALL)) {
            up = origin;
            up.z += move.z;
            trace = G_Trace(origin, mins, maxs, up, this, mask, true, "AnimMove");
            if (trace.fraction < 1) {
                if (endpos) {
                    *endpos = origin;
                }
                return qfalse;
            }

            origin = trace.endpos;
            end    = origin;
            end.x += move.x;
            end.y += move.y;

            trace = G_Trace(origin, mins, maxs, end, this, mask, true, "AnimMove");
            if (endpos) {
                *endpos = trace.endpos;
            }

            return (trace.fraction > 0);
        } else {
            return TestMove(move, endpos);
        }
    } else {
        if (endpos) {
            *endpos = trace.endpos;
        }

        return qtrue;
    }
}

qboolean Player::TestMove(Vector& move, Vector *endpos)
{
    trace_t trace;
    Vector  pos(origin + move);

    trace = G_Trace(origin, mins, maxs, pos, this, MASK_PLAYERSOLID, true, "TestMove");
    if (trace.allsolid) {
        // player is completely trapped in another solid
        if (endpos) {
            *endpos = origin;
        }
        return qfalse;
    }

    if (trace.fraction < 1.0f) {
        Vector up(origin);
        up.z += STEPSIZE;

        trace = G_Trace(origin, mins, maxs, up, this, MASK_PLAYERSOLID, true, "TestMove");
        if (trace.fraction == 0.0f) {
            if (endpos) {
                *endpos = origin;
            }
            return qfalse;
        }

        Vector temp(trace.endpos);
        Vector end(temp + move);

        trace = G_Trace(temp, mins, maxs, end, this, MASK_PLAYERSOLID, true, "TestMove");
        if (trace.fraction == 0.0f) {
            if (endpos) {
                *endpos = origin;
            }
            return qfalse;
        }

        temp = trace.endpos;

        Vector down(trace.endpos);
        down.z = origin.z;

        trace = G_Trace(temp, mins, maxs, down, this, MASK_PLAYERSOLID, true, "TestMove");
    }

    if (endpos) {
        *endpos = trace.endpos;
    }

    return qtrue;
}

float Player::TestMoveDist(Vector& move)
{
    Vector endpos;

    TestMove(move, &endpos);
    endpos -= origin;

    return endpos.length();
}

static Vector vec_up = Vector(0, 0, 1);

void Player::CheckMoveFlags(void)
{
    trace_t trace;
    Vector  start;
    Vector  end;
    float   oldsp;
    Vector  olddir(oldvelocity.x, oldvelocity.y, 0);

    //
    // Check if moving forward will cause the player to fall
    //
    start = origin + yaw_forward * 52.0f;
    end   = start;
    end.z -= STEPSIZE * 2;

    trace   = G_Trace(start, mins, maxs, end, this, MASK_PLAYERSOLID, true, "CheckMoveFlags");
    canfall = (trace.fraction >= 1.0f);

    if (!groundentity && !(client->ps.walking)) {
        falling      = true;
        hardimpact   = false;
        mediumimpact = false;
    } else {
        falling      = false;
        mediumimpact = oldvelocity.z <= -180.0f;
        hardimpact   = oldvelocity.z < -400.0f;
    }

    // check for running into walls
    oldsp = VectorNormalize(olddir);
    if ((oldsp > 220.0f) && (velocity * olddir < 2.0f)) {
        moveresult = MOVERESULT_HITWALL;
    }

    move_forward_vel  = DotProduct(yaw_forward, velocity);
    move_backward_vel = -move_forward_vel;

    if (move_forward_vel < 0.0f) {
        move_forward_vel = 0.0f;
    }

    if (move_backward_vel < 0.0f) {
        move_backward_vel = 0.0f;
    }

    move_left_vel  = DotProduct(yaw_left, velocity);
    move_right_vel = -move_left_vel;

    if (move_left_vel < 0.0f) {
        move_left_vel = 0.0f;
    }

    if (move_right_vel < 0.0f) {
        move_right_vel = 0.0f;
    }

    move_up_vel   = DotProduct(vec_up, velocity);
    move_down_vel = -move_up_vel;

    if (move_up_vel < 0.0f) {
        move_up_vel = 0.0f;
    }

    if (move_down_vel < 0.0f) {
        move_down_vel = 0.0f;
    }
}

qboolean Player::CheckMove(Vector& move, Vector *endpos)
{
    return AnimMove(move, endpos);
}

float Player::CheckMoveDist(Vector& move)
{
    Vector endpos;

    CheckMove(move, &endpos);
    endpos -= origin;

    return endpos.length();
}

void Player::ClientMove(usercmd_t *ucmd)
{
    pmove_t pm;
    Vector  move;

#ifdef OPM_FEATURES
    int  touch[MAX_GENTITIES];
    int  num        = getUseableEntities(touch, MAX_GENTITIES, true);
    bool bHintShown = false;

    for (int i = 0; i < num; i++) {
        Entity *entity = g_entities[touch[i]].entity;
        if (entity && entity->m_HintString.length()) {
            entity->ProcessHint(edict, true);
            bHintShown     = true;
            m_bShowingHint = true;
            break;
        }
    }

    if (!bHintShown && m_bShowingHint) {
        m_bShowingHint = false;

        // FIXME: delete
        if (sv_specialgame->integer) {
            gi.MSG_SetClient(edict - g_entities);

            // Send the hint string once
            gi.MSG_StartCGM(CGM_HINTSTRING);
            gi.MSG_WriteString("");
            gi.MSG_EndCGM();
        }
    }
#endif

    oldorigin = origin;

    client->ps.pm_type = GetMovePlayerMoveType();
    // set move flags
    client->ps.pm_flags &=
        ~(PMF_FROZEN | PMF_NO_PREDICTION | PMF_NO_MOVE | PMF_DUCKED | PMF_TURRET | PMF_VIEW_PRONE | PMF_VIEW_DUCK_RUN
          | PMF_VIEW_JUMP_START);

    if (level.playerfrozen || m_bFrozen) {
        client->ps.pm_flags |= PMF_FROZEN;
    }

    if ((flags & FL_IMMOBILE) || (flags & FL_PARTIAL_IMMOBILE)) {
        client->ps.pm_flags |= PMF_NO_MOVE;
        client->ps.pm_flags |= PMF_NO_PREDICTION;
    }

    if (m_pGlueMaster) {
        //
        // Added in 2.0.
        // Disable movement prediction/movement if the player is glued to something
        //
        client->ps.pm_flags |= PMF_NO_PREDICTION;
        client->ps.pm_flags |= PMF_NO_MOVE;
    }

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        // Changed in 2.30
        //  Only crouch or jump start is possible
        if (maxs.z == CROUCH_MAXS_Z) {
            client->ps.pm_flags |= PMF_DUCKED;
        } else if (viewheight == JUMP_START_VIEWHEIGHT) {
            client->ps.pm_flags |= PMF_VIEW_JUMP_START;
        }
    } else {
        if (maxs.z == CROUCH_RUN_MAXS_Z) {
            client->ps.pm_flags |= PMF_DUCKED;
        } else if (maxs.z == CROUCH_MAXS_Z) {
            client->ps.pm_flags |= PMF_DUCKED | PMF_VIEW_PRONE;
        } else if (maxs.z == PRONE_MAXS_Z) {
            client->ps.pm_flags |= PMF_VIEW_PRONE;
        } else if (maxs.z == (CROUCH_MAXS_Z-1)) {
            client->ps.pm_flags |= PMF_VIEW_DUCK_RUN;
        } else if (viewheight == JUMP_START_VIEWHEIGHT) {
            client->ps.pm_flags |= PMF_VIEW_JUMP_START;
        }
    }

    switch (movecontrol) {
    case MOVECONTROL_USER:
    case MOVECONTROL_LEGS:
    case MOVECONTROL_USER_MOVEANIM:
        break;

    case MOVECONTROL_CROUCH:
        client->ps.pm_flags |= PMF_NO_PREDICTION | PMF_DUCKED | PMF_VIEW_PRONE;
        break;

    default:
        client->ps.pm_flags |= PMF_NO_PREDICTION;
    }

    if (movetype == MOVETYPE_NOCLIP) {
        if (!(last_ucmd.buttons & BUTTON_RUN)) {
            client->ps.speed = sv_runspeed->value * sv_walkspeedmult->value;
        } else {
            client->ps.speed = sv_runspeed->value;
        }
    } else if (!groundentity) {
        client->ps.speed = airspeed;
    } else {
        Weapon *pWeap;

        if (last_ucmd.buttons & BUTTON_RUN) {
            client->ps.speed = GetRunSpeed();
        } else {
            client->ps.speed = sv_runspeed->value * sv_walkspeedmult->value;
        }

        if (m_iMovePosFlags & MPF_POSITION_CROUCHING) {
            client->ps.speed = (float)client->ps.speed * sv_crouchspeedmult->value;
        } else if (m_iMovePosFlags & MPF_POSITION_PRONE) {
            // PA prone crawl: slower than crouch (tunable).
            client->ps.speed = (float)client->ps.speed
                               * gi.Cvar_Get("pa_pronespeedmult", "0.35", 0)->value;
        }

        pWeap = GetActiveWeapon(WEAPON_MAIN);
        if (pWeap) {
            //
            // Also use the weapon movement speed
            //
            if (!IsZoomed()) {
                client->ps.speed = (float)client->ps.speed * pWeap->GetMovementSpeed();
            } else {
                client->ps.speed = (float)client->ps.speed * pWeap->GetZoomMovement();
            }
        } else if (g_gametype->integer != GT_SINGLE_PLAYER
                   && PA_IsPacificMap()) {
            /* PA guns have no Weapon entity: authored dm
               movementspeed (Colt 1.35, Nambu 1.45, carbine
               1.3, BAR 0.94) / zoommovement scoped.  Was
               1.0 for every weapon.  Mounted MG locks
               origin in PA_TickMachineGun regardless. */
            PAWeaponState &pw2 = PA_WeapState(entnum);
            const PAWeaponDef &d2 = pa_defs[pw2.cur];
            float ms = (pw2.aiming && d2.zoomFov > 0
                        && d2.zoomMoveSpeed > 0)
                           ? d2.zoomMoveSpeed
                           : d2.moveSpeed;
            if (ms > 0 && pw2.mgIndex < 0) {
                client->ps.speed = (float)client->ps.speed * ms;
            }
        }
    }

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        client->ps.speed = (int)((float)client->ps.speed * sv_dmspeedmult->value);
    }

    //====
    // Added in OPM
    for (int i = 0; i < MAX_SPEED_MULTIPLIERS; i++) {
        client->ps.speed = (int)((float)client->ps.speed * speed_multiplier[i]);
    }
    //====

    client->ps.gravity = sv_gravity->value * gravity;

    if ((movecontrol != MOVECONTROL_ABSOLUTE) && (movecontrol != MOVECONTROL_PUSH)
        && (movecontrol != MOVECONTROL_CLIMBWALL)) {
        Vector oldpos(origin);

        SetMoveInfo(&pm, ucmd);
        Pmove(&pm);
        GetMoveInfo(&pm);

        if (!g_playerStacking->integer // Changed in OPM: determine if standing on another player's head is allowed
            && g_gametype->integer != GT_SINGLE_PLAYER && groundentity && groundentity->entity
            && groundentity->entity->IsSubclassOfSentient()) {
            //
            // Added in 2.0
            // If the player is on another sentient, try to make it fall off
            //
            velocity -= Vector(orientation[0]) * (random() * 20.f);
            velocity -= Vector(orientation[1]) * (random() * 10.f);
        }

        ProcessPmoveEvents(pm.pmoveEvent);

        // if we're not moving, set the blocked flag in case the user is trying to move
        if ((ucmd->forwardmove || ucmd->rightmove) && ((oldpos - origin).length() < 0.005f)) {
            moveresult = MOVERESULT_BLOCKED;
        }
        if (client->ps.walking && moveresult >= MOVERESULT_BLOCKED) {
            setOrigin(oldpos);
            VectorCopy(origin, client->ps.origin);
        }
    } else {
        if (movecontrol == MOVECONTROL_CLIMBWALL) {
            PM_UpdateViewAngles(&client->ps, ucmd);
            v_angle = client->ps.viewangles;
        } else if (!deadflag) {
            v_angle = client->ps.viewangles;
        }

        // should collect objects to touch against
        memset(&pm, 0, sizeof(pmove_t));

        // keep the command time up to date or else the next PMove we run will try to catch up
        client->ps.commandTime = ucmd->serverTime;

        velocity = vec_zero;
    }

    if ((getMoveType() != MOVETYPE_NOCLIP) && (client->ps.pm_flags & PMF_NO_PREDICTION)) {
        if ((movecontrol == MOVECONTROL_ABSOLUTE) || (movecontrol == MOVECONTROL_CLIMBWALL)) {
            velocity = vec_zero;
        }

        if ((movecontrol == MOVECONTROL_ANIM) || (movecontrol == MOVECONTROL_CLIMBWALL)
            || (movecontrol == MOVECONTROL_USEANIM) || (movecontrol == MOVECONTROL_LOOPUSEANIM)
            || (movecontrol == MOVECONTROL_USER_MOVEANIM)) {
            Vector delta = vec_zero;
            PlayerAnimDelta(delta);

            // using PM_NOCLIP for a smooth move
            //client->ps.pm_type = PM_NOCLIP;

            if (delta != vec_zero) {
                float mat[3][3];
                AngleVectors(angles, mat[0], mat[1], mat[2]);
                MatrixTransformVector(delta, mat, move);
                AnimMove(move, &origin);
                setOrigin(origin);
                CheckGround();
            }
        }
    }

    m_fLastDeltaTime = level.time;

    TouchStuff(&pm);
}

void Player::VehicleMove(usercmd_t *ucmd)
{
    if (!m_pVehicle) {
        return;
    }

    oldorigin = origin;

    client->ps.pm_type = GetMovePlayerMoveType();

    // set move flags
    client->ps.pm_flags &=
        ~(PMF_FROZEN | PMF_NO_PREDICTION | PMF_NO_MOVE | PMF_DUCKED | PMF_TURRET | PMF_VIEW_PRONE | PMF_VIEW_DUCK_RUN
          | PMF_VIEW_JUMP_START);

    // disable prediction
    client->ps.pm_flags |= PMF_TURRET | PMF_NO_PREDICTION;

    if (level.playerfrozen || m_bFrozen) {
        client->ps.pm_flags |= PMF_FROZEN;
    }

    client->ps.gravity = gravity * sv_gravity->value;

    if (m_pVehicle->Drive(current_ucmd)) {
        client->ps.commandTime = ucmd->serverTime;
        // Added in OPM
        //  The player can't walk while attached to a vehicle
        client->ps.groundEntityNum = ENTITYNUM_NONE;
        client->ps.walking         = false;
    } else {
        ClientMove(ucmd);
    }
}

void Player::TurretMove(usercmd_t *ucmd)
{
    if (!m_pTurret) {
        return;
    }

    oldorigin = origin;

    client->ps.pm_type = GetMovePlayerMoveType();

    // set move flags
    client->ps.pm_flags &=
        ~(PMF_FROZEN | PMF_NO_PREDICTION | PMF_NO_MOVE | PMF_DUCKED | PMF_TURRET | PMF_VIEW_PRONE | PMF_VIEW_DUCK_RUN
          | PMF_VIEW_JUMP_START);

    // disable prediction
    client->ps.pm_flags |= PMF_TURRET | PMF_NO_PREDICTION;
    if (getMoveType() == MOVETYPE_PORTABLE_TURRET) {
        client->ps.pm_flags |= PMF_TURRET;
    }

    if (level.playerfrozen || m_bFrozen) {
        client->ps.pm_flags |= PMF_FROZEN;
    }

    client->ps.gravity = gravity * sv_gravity->value;

    if (m_pVehicle) {
        // Added in 2.30
        m_pVehicle->PathDrive(current_ucmd);
    }

    if (m_pTurret->IsSubclassOfTurretGun() && m_pTurret->UserAim(current_ucmd)) {
        client->ps.commandTime = ucmd->serverTime;
        // Added in OPM
        //  The player can't walk while attached to a turret
        client->ps.groundEntityNum = ENTITYNUM_NONE;
        client->ps.walking         = false;
    } else {
        ClientMove(ucmd);
    }
}

void Player::ClientInactivityTimer(void)
{
    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }

    // Pacific Assault shell is the main menu: idling there must
    // never warn, spectate-move or kick (retail shell entry is
    // frame-driven and has no match running).  Keep the timer
    // fresh so leaving the shell does not inherit stale idle.
    if (G_IsShellMap()) {
        client->lastActiveTime = level.inttime;
        client->activeWarning  = 0;
        return;
    }

    if (g_inactivekick->integer && g_inactivekick->integer < 60) {
        gi.cvar_set("g_inactiveKick", "60");
    }

    // Retail PA floors g_inactiveSpectate at 15, AA at 20.
    if (g_inactivespectate->integer && g_inactivespectate->integer < (G_PADataMounted() ? 15 : 20)) {
        gi.cvar_set("g_inactiveSpectate", G_PADataMounted() ? "15" : "20");
    }

    // Fixed in OPM
    //  Make it possible to set g_teamkillkick to 0
    if (!g_teamkillkick->integer) {
        if (num_team_kills) {
            num_team_kills      = 0;
            m_iLastNumTeamKills = 0;
        }
    } else if (num_team_kills >= g_teamkillkick->integer) {
        //const str message = gi.LV_ConvertString("was removed from the server for killing too many teammates.");

        //
        // The player reached maximum team kills
        //
        //G_PrintToAllClients(va("%s %s\n", client->pers.netname, message.c_str()), 2);

        const str message = gi.LV_ConvertString("killing too many teammates.");

        if (Q_stricmp(Info_ValueForKey(client->pers.userinfo, "ip"), "localhost")) {
            //
            // Make sure to not kick the local host
            //
            gi.KickClientForReason(client->ps.clientNum, message.c_str());
        } else if (!m_bSpectator) {
            // if it's the host, put it back in spectator mode
            num_team_kills      = 0;
            m_iLastNumTeamKills = 0;

            PostEvent(EV_Player_Spectator, 0);
        }

        return;
    }

    // Fixed in OPM
    //  Make it possible to set g_teamkillwarn to 0
    if (g_teamkillwarn->integer && num_team_kills >= g_teamkillwarn->integer && num_team_kills > m_iLastNumTeamKills) {
        const str sWarning   = gi.LV_ConvertString("Warning:");
        const str sTeamKills = gi.LV_ConvertString("more team kill(s) and you will be removed from the server.");

        m_iLastNumTeamKills = num_team_kills;

        gi.centerprintf(
            edict, "%s %i %s", sWarning.c_str(), g_teamkillkick->integer - num_team_kills, sTeamKills.c_str()
        );
    }

    if (current_ucmd->buttons & BUTTON_ANY || (!g_inactivespectate->integer && !g_inactivekick->integer)
        || current_ucmd->forwardmove || current_ucmd->rightmove || current_ucmd->upmove
        || (m_bTempSpectator && client->lastActiveTime >= level.inttime - 5000)) {
        client->lastActiveTime = level.inttime;
        client->activeWarning  = 0;
        return;
    }

    if (g_inactivekick->integer && client->lastActiveTime < level.inttime - 1000 * g_inactivekick->integer) {
        const char *s = Info_ValueForKey(client->pers.userinfo, "ip");

        if (Q_stricmp(s, "localhost")) {
            gi.KickClientForReason(client->ps.clientNum, "inactivity");
            return;
        }

        if (m_bSpectator) {
            return;
        }

        PostEvent(EV_Player_Spectator, 0);
        return;
    }

    if (g_inactivespectate->integer && client->lastActiveTime < level.inttime - g_inactivespectate->integer * 1000
        && !m_bSpectator) {
        PostEvent(EV_Player_Spectator, 0);
        return;
    }

    if (g_inactivekick->integer) {
        static struct {
            int iLevel;
            int iTime;
        } warnkick[7] = {
            {1,  30},
            {8,  15},
            {9,  5 },
            {10, 4 },
            {11, 3 },
            {12, 2 },
            {13, 1 }
        };

        int iKickWait = g_inactivekick->integer - (level.inttime - client->lastActiveTime) / 1000 - 1;

        for (int i = 0; i < 7; i++) {
            if (client->activeWarning < warnkick[i].iLevel && iKickWait < warnkick[i].iTime) {
                const str sActionIn = gi.LV_ConvertString("You will be kicked for inactivity in");
                const str sSeconds  = gi.LV_ConvertString("seconds");

                client->activeWarning = warnkick[i].iLevel;

                gi.centerprintf(edict, "%s %i %s", sActionIn.c_str(), warnkick[i].iTime, sSeconds.c_str());

                return;
            }
        }
    }

    if (g_inactivespectate->integer && dm_team != TEAM_SPECTATOR) {
        static struct {
            int iLevel;
            int iTime;
        } warnspectate[6] = {2, 15, 3, 5, 4, 4, 5, 3, 6, 2, 7, 1};

        int iSpectateWait = g_inactivespectate->integer - (level.inttime - client->lastActiveTime) / 1000 - 1;

        for (int i = 0; i < 6; i++) {
            if (client->activeWarning < warnspectate[i].iLevel && iSpectateWait < warnspectate[i].iTime) {
                const str sActionIn = gi.LV_ConvertString("You will be moved to spectator for inactivity in");
                const str sSeconds  = gi.LV_ConvertString("seconds");

                client->activeWarning = warnspectate[i].iLevel;

                gi.centerprintf(edict, "%s %i %s", sActionIn.c_str(), warnspectate[i].iTime, sSeconds.c_str());

                return;
            }
        }
    }
}

void Player::UpdateEnemies(void)
{
    float  fFov;
    float  fMaxDist;
    float  fMaxCosSquared;
    Vector vLookDir;

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        return;
    }

    if (m_pNextSquadMate == this) {
        return;
    }

    fFov           = fov * 0.9f;
    fMaxDist       = world->farplane_distance * 0.7867f;
    fMaxCosSquared = 0.0f;

    AngleVectors(m_vViewAng, vLookDir, NULL, NULL);

    if (m_Enemy) {
        m_Enemy->m_iAttackerCount -= 3;
        m_Enemy = NULL;
    }

    for (Sentient *obj = level.m_HeadSentient[0]; obj != NULL; obj = obj->m_NextSentient) {
        Vector vDelta;
        float  fDot;
        float  fDotSquared;

        if (CanSee(obj, fFov, fMaxDist, false)) {
            obj->m_fPlayerSightLevel += level.frametime;

            vDelta      = obj->origin - origin;
            fDot        = DotProduct(vDelta, vLookDir);
            fDotSquared = fDot * fDot;

            if (fDotSquared > fMaxCosSquared * vDelta.lengthSquared()) {
                fMaxCosSquared = fDotSquared / vDelta.lengthSquared();
                m_Enemy        = obj;
            }
        } else {
            obj->m_fPlayerSightLevel = 0.0f;
        }
    }

    if (m_Enemy) {
        m_Enemy->m_iAttackerCount += 3;
    }
}

/*
==============
ClientThink

This will be called once for each client frame, which will
usually be a couple times for each server frame.
==============
*/
void Player::ClientThink(void)
{
    // sanity check the command time to prevent speedup cheating
    if (current_ucmd->serverTime > level.svsTime) {
        //
        // we don't want any future commands, these could be from the previous game
        //
        return;
    }

    if (current_ucmd->serverTime < level.svsTime - 1000) {
        current_ucmd->serverTime = level.svsTime - 1000;
    }

    if ((current_ucmd->serverTime - client->ps.commandTime) < 1) {
        return;
    }

    TickSprint();

    if (g_gametype->integer != GT_SINGLE_PLAYER && dm_team == TEAM_SPECTATOR && !IsSpectator()) {
        Spectator();
    }

    last_ucmd = *current_ucmd;

    if (g_gametype->integer != GT_SINGLE_PLAYER
        && PA_IsPacificMap()
        && PA_WeapState(entnum).incapacitated) {
        current_ucmd->forwardmove = 0;
        current_ucmd->rightmove = 0;
        current_ucmd->upmove = 0;
        velocity = vec_zero;
    }

    new_buttons = current_ucmd->buttons & ~buttons;
    if (new_buttons & G_GetWeaponCommandMask()) {
        // Fixed in OPM
        //  There can't be multiple weapon commands
        //  So clear the weapon commands and use the latest one
        server_new_buttons &= ~G_GetWeaponCommandMask();
    }
    server_new_buttons |= current_ucmd->buttons & ~buttons;
    buttons = current_ucmd->buttons;

    if (camera) {
        // Fixed in OPM
        //  Use the camera's offset for the view position
        m_vViewPos = camera->GetOriginWithOffset();
        m_vViewAng = camera->angles;
    } else {
        m_vViewPos[0] = (float)current_eyeinfo->ofs[0] + origin[0];
        m_vViewPos[1] = (float)current_eyeinfo->ofs[1] + origin[1];
        m_vViewPos[2] = (float)current_eyeinfo->ofs[2] + origin[2];

        m_vViewAng[0] = current_eyeinfo->angles[0];
        m_vViewAng[1] = current_eyeinfo->angles[1];
        m_vViewAng[2] = 0.0f;
    }

    VectorCopy(m_vViewPos, client->ps.vEyePos);

    if (!level.intermissiontime) {
        if (new_buttons & BUTTON_ATTACKRIGHT) {
            Weapon *weapon = GetActiveWeapon(WEAPON_MAIN);

            if (weapon && (weapon->GetZoom())) {
                ToggleZoom(weapon->GetZoom());
            }
        }

        if (new_buttons & BUTTON_USE) {
            DoUse(NULL);
        }

        moveresult = MOVERESULT_NONE;

        if (m_pTurret) {
            TurretMove(current_ucmd);
        } else if (m_pVehicle) {
            VehicleMove(current_ucmd);
        } else {
            ClientMove(current_ucmd);
        }

        // Save cmd angles so that we can get delta angle movements next frame
        client->cmd_angles[0] = SHORT2ANGLE(current_ucmd->angles[0]);
        client->cmd_angles[1] = SHORT2ANGLE(current_ucmd->angles[1]);
        client->cmd_angles[2] = SHORT2ANGLE(current_ucmd->angles[2]);

        if (g_gametype->integer != GT_SINGLE_PLAYER && g_smoothClients->integer) {
            VectorCopy(client->ps.velocity, edict->s.pos.trDelta);
            edict->s.pos.trTime = client->ps.commandTime;
        } else {
            VectorClear(edict->s.pos.trDelta);
            edict->s.pos.trTime = 0;
        }

        ClientInactivityTimer();
    } else {
        if (g_gametype->integer != GT_SINGLE_PLAYER) {
            client->ps.pm_flags |= PMF_FROZEN;
            client->ps.pm_flags |= PMF_INTERMISSION;
            VectorClear(client->ps.velocity);

            if (level.time - level.intermissiontime > 5.0f
                && (new_buttons & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT))) {
                level.exitintermission = true;
            }
        } else {
            if (level.intermissiontype == TRANS_MISSION_FAILED || IsDead()) {
                gi.cvar_set("g_success", "0");
                gi.cvar_set("g_failed", "1");
            } else {
                gi.cvar_set("g_success", "1");
                gi.cvar_set("g_failed", "0");
            }

            // prevent getting medals from cheats
            if (g_medal0->modificationCount > 1 || g_medal1->modificationCount > 1 || g_medal2->modificationCount > 1
                || g_medal3->modificationCount > 1 || g_medal4->modificationCount > 1 || g_medal5->modificationCount > 1
                || g_medalbt1->modificationCount > 1 || g_medalbt2->modificationCount > 1
                || g_medalbt3->modificationCount > 1 || g_medalbt4->modificationCount > 1
                || g_medalbt5->modificationCount > 1 || g_eogmedal0->modificationCount > 1
                || g_eogmedal1->modificationCount > 1 || g_eogmedal2->modificationCount > 1) {
                gi.cvar_set("g_gotmedal", "1");
            } else {
                gi.cvar_set("g_gotmedal", "0");
            }

            client->ps.pm_flags |= PMF_FROZEN;
            VectorClear(client->ps.velocity);

            if (level.time - level.intermissiontime > 4.0f) {
                switch (level.intermissiontype) {
                case TRANS_BSP:
                    level.exitintermission = true;
                    break;
                case TRANS_MISSION:
                case TRANS_LEVEL:
                default:
                    if ((new_buttons & BUTTON_ATTACKLEFT) || (new_buttons & BUTTON_ATTACKRIGHT)) {
                        g_medal0->modificationCount    = 1;
                        g_medal1->modificationCount    = 1;
                        g_medal2->modificationCount    = 1;
                        g_medal3->modificationCount    = 1;
                        g_medal4->modificationCount    = 1;
                        g_medal5->modificationCount    = 1;
                        g_medalbt0->modificationCount  = 1;
                        g_medalbt1->modificationCount  = 1;
                        g_medalbt2->modificationCount  = 1;
                        g_medalbt3->modificationCount  = 1;
                        g_medalbt4->modificationCount  = 1;
                        g_medalbt5->modificationCount  = 1;
                        g_eogmedal0->modificationCount = 1;
                        g_eogmedal1->modificationCount = 1;
                        g_eogmedal2->modificationCount = 1;
                        g_medal0->modified             = false;
                        g_medal1->modified             = false;
                        g_medal2->modified             = false;
                        g_medal3->modified             = false;
                        g_medal4->modified             = false;
                        g_medal5->modified             = false;
                        g_eogmedal0->modified          = false;
                        g_eogmedal1->modified          = false;
                        g_eogmedal2->modified          = false;

                        level.exitintermission = true;
                    }
                    break;
                case TRANS_MISSION_FAILED:
                    if ((new_buttons & BUTTON_ATTACKLEFT) || (new_buttons & BUTTON_ATTACKRIGHT)) {
                        G_MissionFailed();
                    }
                    break;
                }
            }
        }

        // Save cmd angles so that we can get delta angle movements next frame
        client->cmd_angles[0]  = SHORT2ANGLE(current_ucmd->angles[0]);
        client->cmd_angles[1]  = SHORT2ANGLE(current_ucmd->angles[1]);
        client->cmd_angles[2]  = SHORT2ANGLE(current_ucmd->angles[2]);
        client->ps.commandTime = current_ucmd->serverTime;
    }

    if (voteUpload) {
        //
        // Process pending vote upload
        //
        if (voteUpload->ClientThink()) {
            // Finished sending
            delete voteUpload;
            voteUpload = NULL;
        }
    }
}

void Player::Think(void)
{
    static cvar_t *g_aimLagTime = NULL;
    if (PA_IsPacificMap() && PA_WeapState(entnum).testButtons
        && !PA_WeapState(entnum).testPressed) {
        gi.Printf("PA_ClassTest: think gate spec=%i dead=%i "
                  "deadflag=%i activeWeap=%i time=%.1f hold=%.1f\n",
                  IsSpectator() ? 1 : 0, IsDead() ? 1 : 0,
                  (int)deadflag,
                  GetActiveWeapon(WEAPON_MAIN) ? 1 : 0,
                  level.time, PA_WeapState(entnum).testHoldUntil);
        PA_WeapState(entnum).testPressed = true;
    }

    int     m_iClientWeaponCommand;
    Event  *m_pWeaponCommand = NULL;
    Weapon *pWeap;

    if (whereami->integer && origin != oldorigin) {
        gi.DPrintf("x %8.2f y %8.2f z %8.2f area %2d\n", origin[0], origin[1], origin[2], edict->r.areanum);
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER && g_playermodel->modified) {
        setModel("models/player/" + str(g_playermodel->string) + ".tik");

        if (!edict->tiki) {
            setModel("models/player/american_army.tik");
        }

        g_playermodel->modified = qfalse;
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        m_bIsDisguised = false;

        if (m_bHasDisguise && !level.m_bAlarm) {
            pWeap = GetActiveWeapon(WEAPON_MAIN);

            if (!pWeap || pWeap->IsSubclassOfInventoryItem()) {
                m_bIsDisguised = true;

                for (Sentient *pSent = level.m_HeadSentient[0]; pSent != NULL; pSent = pSent->m_NextSentient) {
                    Actor *act = (Actor *)pSent;

                    if (pSent->m_Enemy == this && act->IsAttacking()) {
                        m_bIsDisguised = false;
                        break;
                    }
                }
            }
        }

        PathSearch::PlayerCover(this);
        UpdateEnemies();
    }

    if (movetype == MOVETYPE_NOCLIP) {
        StopPartAnimating(torso);
        SetPartAnim("idle");

        client->ps.walking = qfalse;
        groundentity       = 0;
    } else {
        CheckMoveFlags();
        if (!(client->ps.pm_flags & PMF_FROZEN)) {
            EvaluateState();
        }
        // PA stance commands are edges: consumed (or lost, like
        // retail +PRONE) after one state evaluation.
        m_iPAStancePending = 0;
    }

    oldvelocity = velocity;
    old_v_angle = v_angle;

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        if ((server_new_buttons & BUTTON_ATTACKLEFT) && (!GetActiveWeapon(WEAPON_MAIN)) && !IsDead()
            && !IsNewActiveWeapon() && !LoadingSavegame) {
            Event *ev = new Event("useweaponclass");
            ev->AddString("item1");

            ProcessEvent(ev);
        }
    } else {
        // Added in 2.0: Invulnerability and team spawn
        TickInvulnerable();
        TickTeamSpawn();

        /* PA retail respawn countdown + auto respawn */
        if (PA_IsPacificMap() && deadflag != DEAD_NO) {
            PAWeaponState &rw = PA_WeapState(entnum);
            if (rw.respawnAt > 0) {
                float remain = rw.respawnAt - level.time;
                if (remain > 0) {
                    int secs = (int)(remain + 0.999f);
                    if (secs != rw.respawnShown
                        && !G_IsBot(edict)) {
                        rw.respawnShown = secs;
                        if (secs == 1) {
                            gi.centerprintf(
                                edict, "Respawn in 1 second");
                        } else {
                            gi.centerprintf(
                                edict, "Respawn in %i seconds",
                                secs);
                        }
                    }
                } else if (deadflag == DEAD_DEAD
                           && dmManager.AllowRespawn()
                           && AllowTeamRespawn()
                           && !m_fSpawnTimeLeft) {
                    rw.respawnAt = 0;
                    rw.respawnShown = -1;
                    gi.Printf("PA_Respawn: %s auto respawn\n",
                              client ? client->pers.netname
                                     : "?");
                    if (!G_IsBot(edict)) {
                        gi.centerprintf(edict, " ");
                    }
                    EndSpectator();
                    PostEvent(EV_Player_Respawn, 0);
                }
            }
        }

        if (deadflag == DEAD_DEAD && level.time > respawn_time) {
            if (dmManager.AllowRespawn() && AllowTeamRespawn()) {
                if (((server_new_buttons & BUTTON_ATTACKLEFT) || (server_new_buttons & BUTTON_ATTACKRIGHT))
                    || (g_forcerespawn->integer > 0 && level.time > g_forcerespawn->integer + respawn_time)) {
                    // 2.0
                    //  Check for team respawn
                    //
                    if (!m_fSpawnTimeLeft) {
                        if (AllowTeamRespawn()) {
                            EndSpectator();
                            PostEvent(EV_Player_Respawn, 0);
                        }
                    } else {
                        m_bRespawnWhenReady = true;
                    }
                }
            } else if (!IsSpectator()) {
                BeginTempSpectator();
            }
        }

        if (IsSpectator()) {
            if (!m_bTempSpectator && level.time > respawn_time && (server_new_buttons & BUTTON_ATTACKLEFT)) {
                if (current_team && dm_team != TEAM_SPECTATOR) {
                    if (client->pers.dm_primary[0]) {
                        if ((g_gametype->integer == GT_FFA
                             || (g_gametype->integer >= GT_TEAM && dm_team > TEAM_FREEFORALL))
                            && deadflag != DEAD_DEAD) {
                            // 2.0
                            //  Check for team respawn
                            //
                            if (!m_fSpawnTimeLeft) {
                                if (AllowTeamRespawn()) {
                                    EndSpectator();
                                    PostEvent(EV_Player_Respawn, 0);
                                }
                            } else {
                                m_bRespawnWhenReady = true;
                            }
                        }
                    } else if (m_fWeapSelectTime < level.time) {
                        m_fWeapSelectTime = level.time + 1.0;
                        UserSelectWeapon(false);
                    }
                } else if (m_fWeapSelectTime < level.time) {
                    m_fWeapSelectTime = level.time + 1.0;
                    gi.SendServerCommand(edict - g_entities, "stufftext \"pushmenu_teamselect\"");
                }
            }
            // Removed in 2.0
            //else if (level.time > m_fWeapSelectTime + 10.0) {
            //    m_fWeapSelectTime = level.time;
            //    gi.centerprintf(edict, "\n\n\n%s", gi.LV_ConvertString("Press fire to join the battle!"));
            //}
        } else if (!IsPrimaryWeaponValid()) {
            Spectator();
            if (m_fWeapSelectTime < level.time) {
                m_fWeapSelectTime = level.time + 1.0;
                UserSelectWeapon(false);
            }
        }

        if (IsSpectator()) {
            if (g_protocol >= PROTOCOL_MOHTA_MIN) {
                if (m_iPlayerSpectating) {
                    if (last_ucmd.upmove) {
                        if (!m_bSpectatorSwitching) {
                            m_bSpectatorSwitching = true;

                            if (last_ucmd.upmove > 0) {
                                SetPlayerSpectate(true);
                            } else {
                                SetPlayerSpectate(false);
                            }
                        }
                    } else {
                        m_bSpectatorSwitching = false;
                    }
                } else if ((server_new_buttons & BUTTON_USE)) {
                    SetPlayerSpectateRandom();
                    server_new_buttons &= ~BUTTON_USE;
                }
            } else {
                if ((server_new_buttons & BUTTON_USE)) {
                    SetPlayerSpectate(true);
                }
            }

            if (g_gametype->integer >= GT_TEAM && g_forceteamspectate->integer && GetTeam() > TEAM_FREEFORALL) {
                if (!m_iPlayerSpectating) {
                    SetPlayerSpectateRandom();
                } else {
                    gentity_t *ent = g_entities + m_iPlayerSpectating - 1;

                    if (!ent->inuse || !ent->entity) {
                        // Invalid spectate entity
                        SetPlayerSpectateRandom();
                    } else if (ent->entity->deadflag >= DEAD_DEAD || static_cast<Player *>(ent->entity)->IsSpectator()
                               || !IsValidSpectatePlayer(static_cast<Player *>(ent->entity))) {
                        SetPlayerSpectateRandom();
                    }
                }
            } else {
                if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
                    // Changed in 2.0
                    //  Use = clear spectator
                    if (m_iPlayerSpectating && (server_new_buttons & BUTTON_USE)) {
                        m_iPlayerSpectating = 0;
                    }
                } else {
                    // On 1.11 and below, up = clear spectator
                    if (last_ucmd.upmove) {
                        m_iPlayerSpectating = 0;
                    }
                }

                if (m_iPlayerSpectating) {
                    gentity_t *ent = g_entities + m_iPlayerSpectating - 1;

                    if (!ent->inuse || !ent->entity) {
                        // Invalid spectate entity
                        SetPlayerSpectateRandom();
                    } else if (ent->entity->deadflag >= DEAD_DEAD || static_cast<Player *>(ent->entity)->IsSpectator()
                               || !IsValidSpectatePlayer(static_cast<Player *>(ent->entity))) {
                        SetPlayerSpectateRandom();
                    } else if (g_gametype->integer >= GT_TEAM && GetTeam() > TEAM_FREEFORALL
                               && static_cast<Player *>(ent->entity)->GetTeam() != GetTeam()) {
                        SetPlayerSpectateRandom();
                    }
                }
            }
        } else {
            m_iPlayerSpectating = 0;
        }
    }


    /* PA selectable-gun fire + selection (see PAWeaponState) */
    if (g_gametype->integer != GT_SINGLE_PLAYER && !IsSpectator()
        && !IsDead() && deadflag == DEAD_NO && !GetActiveWeapon(WEAPON_MAIN)
        && PA_IsPacificMap()) {
        PAWeaponState &pw = PA_WeapState(entnum);
        if (pw.testButtons && level.time < pw.testHoldUntil) {
            // pa_class_test press: staged button hold (cfg
            // +attack does not reach a spectate-follow client
            // in the sandbox; server path is identical).
            server_new_buttons |= pw.testButtons;
            buttons |= pw.testButtons;
        } else if (pw.testButtons) {
            pw.testButtons = 0;
        }
        PA_InitWeaponAmmo(pw, pw.cur);
        PA_TickExplosives();
        PA_TickBackpacks();
        PA_TickBleeding(this, pw);
        if (pw.incapacitated) {
            /* down: no fire/move/select (ClientThink zeroes
               movement); Use taps out.  Bots wait for a
               corpsman, then tap out after 20s so a team
               with no corpsman does not stall forever
               (bot behaviour, retail has no bots). */
            if ((server_new_buttons & BUTTON_USE)
                || (G_IsBot(edict)
                    && level.time - pw.incapSince > 20.0f)) {
                server_new_buttons &= ~BUTTON_USE;
                PA_TapOut(this);
            }
            return;
        }
        /* map MG mount/fire; while mounted the personal
           gun (fire/bash/reload/select) is suppressed */
        if (PA_TickMachineGun(this, pw, buttons,
                              server_new_buttons)) {
            server_new_buttons &= ~BUTTON_USE;
            return;
        }
        /* pa_weapon cvar: select by name substring (listen/test);
           per-player and never for bots, so a test thrower is the
           human and bot loadouts stay untouched */
        {
            cvar_t *sel = gi.Cvar_Get("pa_weapon", "", 0);
            if (sel->string[0] && PA_IsLocalClient(this)
                && Q_stricmp(sel->string, pw.lastPaWeapon)) {
                Q_strncpyz(pw.lastPaWeapon, sel->string,
                           sizeof(pw.lastPaWeapon));
                for (int i = 0; i < PA_NUM_WEAPONS; i++) {
                    if (strstr(pa_defs[i].name, sel->string)
                        || strstr(pa_weapons[i].hag, sel->string)) {
                        pw.owned |= (1u << i); /* dev grant */
                        PA_SelectWeapon(pw, i, "pa_weapon cvar");
                        break;
                    }
                }
            }
        }
        /* retail class keys cycle within class; next/prev all */
        {
            unsigned int cmd = G_GetWeaponCommand(server_new_buttons);
            const char  *type = NULL;
            int          dir  = 1;
            switch (cmd) {
            case WEAPON_COMMAND_USE_PISTOL:  type = "pistol"; break;
            case WEAPON_COMMAND_USE_RIFLE:   type = "rifle"; break;
            case WEAPON_COMMAND_USE_SMG:     type = "smg"; break;
            case WEAPON_COMMAND_USE_MG:      type = "mg"; break;
            case WEAPON_COMMAND_USE_HEAVY:   type = "heavy"; break;
            case WEAPON_COMMAND_USE_GRENADE: type = "grenade"; break;
            /* retail useweaponslot 1/3/4 (cgame): primary gun /
               class backpack item / binoculars (29) */
            case WEAPON_COMMAND_USE_ITEM2:     type = "primary"; break;
            case WEAPON_COMMAND_USE_ITEM3:     type = "class"; break;
            case WEAPON_COMMAND_USE_ITEM4:     type = "binoculars"; break;
            case WEAPON_COMMAND_USE_NEXT_WEAPON: break;
            case WEAPON_COMMAND_USE_PREV_WEAPON: dir = -1; break;
            default: cmd = 0; break;
            }
            if (cmd) {
                PA_CycleWeapon(pw, type, dir);
                server_new_buttons &= ~G_GetWeaponCommandMask();
            }
        }
        const PAWeaponDef &def = pa_defs[pw.cur];
        /* +playeraim (retail LALT): iron sights / scope.  Aiming
           is cancelled by reload; fov/pose are client-side from
           the authored aimedfov/zoom published in UpdateStats. */
        /* Binoculars (firetype clickitem): primary click
           raises, click again / secondary lowers (retail
           fps_anims_binoculars fire=raise, fire_secondary=
           putaway); +playeraim also raises while held.  The
           raised view is the authored aimedfov 30 through
           the normal ADS path (paAimFov/STAT_INZOOM), and
           cgame draws the binocular overlay for it. */
        /* clickitem is also the corpsman bag; only the
           binoculars item itself toggles the raised view --
           scoping this to the generic firetype would eat the
           heal press (nextFire) before PA_TickCorpsman. */
        bool clickItem = !Q_stricmp(def.firetype, "clickitem");
        bool binoc = pw.cur == PA_WEAPON_BINOCULARS;
        if (binoc && level.time >= pw.nextFire) {
            if (server_new_buttons & BUTTON_ATTACKLEFT) {
                pw.binocRaised = !pw.binocRaised;
                pw.nextFire = level.time + def.delay;
                PA_BumpLocalSeq(this, "pa_vm_kick_seq");
                gi.Printf("PA_Weapon: %s binoculars %s\n",
                          client ? client->pers.netname : "?",
                          pw.binocRaised ? "raised" : "lowered");
            } else if ((server_new_buttons & BUTTON_ATTACKRIGHT)
                       && pw.binocRaised) {
                pw.binocRaised = false;
                pw.nextFire = level.time + def.delay;
                gi.Printf("PA_Weapon: %s binoculars lowered (secondary)\n",
                          client ? client->pers.netname : "?");
            }
        }
        if (!binoc) {
            pw.binocRaised = false;
        }
        pw.aiming = (((buttons & BUTTON_AIM) != 0)
                     || (binoc && pw.binocRaised))
                    && !pw.reloadDone
                    && (def.aimedFov > 0 || def.zoomFov > 0);
        PA_TickReload(pw, this);
        /* Bot tactical reload, mirroring AA BotController::
           CheckReload + Weapon::CheckReload: partial clip,
           reserve available, cantpartial guns only from
           empty, and not within 2s of the last shot.  PA
           bots have no Weapon entity, so the check lives
           here instead of playerbot.cpp. */
        if (G_IsBot(edict) && !pw.reloadDone && !pw.chargeStart
            && def.clipsize > 0 && pw.clip[pw.cur] < def.clipsize
            && pw.reserve[pw.cur] > 0
            && (!def.cantpartial || pw.clip[pw.cur] <= 0)
            && level.time >= pw.lastShotTime + 2.0f) {
            PA_StartReload(pw, this, "bot tactical");
        }
        /* class backpack items: engineer mine spotting, bot
           class use, corpsman heal channel, ammotech throw */
        {
            Vector fwd, right, up;
            v_angle.AngleVectors(&fwd, &right, &up);
            PA_TickMineSpot(this, pw, fwd, m_iMovePosFlags);
            PA_TickDefuse(this, pw, buttons, server_new_buttons,
                          fwd, m_iMovePosFlags);
            PA_BotClassUse(this, pw, fwd);
            if (pw.cur == PA_WPN_CORPSMAN_BAG) {
                PA_TickCorpsman(this, pw, buttons,
                                server_new_buttons, fwd);
            } else if ((pw.cur == PA_WPN_AMMO_ALLIED
                        || pw.cur == PA_WPN_AMMO_AXIS)
                       && (server_new_buttons
                           & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT))
                       && level.time >= pw.nextFire
                       && !pw.reloadDone) {
                if ((server_new_buttons & BUTTON_ATTACKRIGHT)
                    && PA_TryMgSupply(this, pw)) {
                    /* supplied (or denied full) */
                } else if (pw.clip[pw.cur] > 0) {
                    PA_ThrowAmmoBox(this, pw, fwd);
                } else if (pw.reserve[pw.cur] > 0) {
                    PA_StartReload(pw, this, "equip");
                } else {
                    if (def.noAmmoSound[0]) {
                        Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f,
                              300.0f);
                    }
                    if (!G_IsBot(edict)) {
                        gi.centerprintf(edict, "No ammo boxes left");
                    }
                    pw.nextFire = level.time + 0.3f;
                    gi.Printf("PA_Class: %s ammo box dry\n",
                              client ? client->pers.netname : "?");
                }
            }
        }
        /* grenade/satchel charge-throw + landmine place/defuse */
        bool explosive = !Q_stricmp(def.firetype, "projectile")
                         || !Q_stricmp(def.firetype, "landmine");
        if (explosive && def.ok) {
            bool atkL = (buttons & BUTTON_ATTACKLEFT) != 0;
            bool atkR = (buttons & BUTTON_ATTACKRIGHT) != 0;
            bool newL = (server_new_buttons & BUTTON_ATTACKLEFT) != 0;
            bool newR = (server_new_buttons & BUTTON_ATTACKRIGHT) != 0;
            Vector fwd, right, up;
            v_angle.AngleVectors(&fwd, &right, &up);
            if (!Q_stricmp(def.firetype, "landmine")) {
                if (newL && level.time >= pw.nextFire && !pw.reloadDone) {
                    if (pw.clip[pw.cur] > 0) {
                        float range = def.maxRange > 0 ? def.maxRange : 120.0f;
                        Vector eye  = EyePosition();
                        trace_t tr  = G_Trace(eye, vec_zero, vec_zero,
                                              eye + fwd * range, this,
                                              MASK_PLAYERSOLID, false,
                                              "PA landmine place");
                        Vector at   = tr.endpos;
                        trace_t dn  = G_Trace(at + Vector(0, 0, 32),
                                              vec_zero, vec_zero,
                                              at - Vector(0, 0, 256), this,
                                              MASK_PLAYERSOLID, false,
                                              "PA landmine floor");
                        if (dn.fraction < 1.0f) at = dn.endpos;
                        /* retail script cap: 8 mines per player,
                           oldest is removed when placing a 9th */
                        int mineCount = 0;
                        PAExplosive *oldest = NULL;
                        for (int i = 0; i < 64; i++) {
                            PAExplosive *e2 = &pa_explosives[i];
                            if (e2->ent && e2->mine
                                && e2->ownerNum == entnum) {
                                mineCount++;
                                if (!oldest || e2->born < oldest->born) {
                                    oldest = e2;
                                }
                            }
                        }
                        if (mineCount >= 8 && oldest) {
                            gi.Printf("PA_Explosive: %s oldest landmine "
                                      "removed (8 cap)\n", def.name);
                            oldest->ent->PostEvent(EV_Remove, 0);
                            oldest->ent = NULL;
                        }
                        PAExplosive *ex = PA_SpawnExplosive(
                            this, pw.cur, def.proj,
                            at + Vector(0, 0, 4), vec_zero, 0, true);
                        if (ex) {
                            pw.clip[pw.cur]--;
                            pw.nextFire = level.time + def.delay;
                            if (pw.reserve[pw.cur] > 0) {
                                PA_StartReload(pw, this, "equip");
                            }
                            Sound("landmine_place", CHAN_WEAPON, 1.0f, 300.0f);
                            PA_BumpLocalSeq(this, "pa_vm_kick_seq");
                            gi.Printf("PA_Explosive: %s placed landmine at "
                                      "(%.0f %.0f %.0f) clip=%i reserve=%i "
                                      "arms in 1.2s\n",
                                      client ? client->pers.netname : "?",
                                      at.x, at.y, at.z, pw.clip[pw.cur],
                                      pw.reserve[pw.cur]);
                        }
                    } else {
                        if (def.noAmmoSound[0]) {
                            Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f, 300.0f);
                        }
                        pw.nextFire = level.time + 0.3f;
                        gi.Printf("PA_Weapon: %s dry (no ammo) %s\n",
                                  def.name, def.noAmmoSound);
                    }
                }
                /* mine defuse/bury is Use-held, any weapon
                   equipped (PA_TickDefuse above) */
            } else {
                if (!pw.chargeStart && (newL || newR)
                    && level.time >= pw.nextFire && !pw.reloadDone) {
                    if (pw.clip[pw.cur] > 0) {
                        pw.chargeStart     = level.time;
                        pw.chargeSecondary = newR && !newL;
                        PA_BumpLocalSeq(this, "pa_vm_charge_seq");
                        gi.Printf("PA_Explosive: %s charging %s%s\n",
                                  client ? client->pers.netname : "?",
                                  def.name,
                                  pw.chargeSecondary ? " (secondary)" : "");
                    } else if (pw.reserve[pw.cur] > 0) {
                        PA_StartReload(pw, this, "equip");
                    } else {
                        if (def.noAmmoSound[0]) {
                            Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f, 300.0f);
                        }
                        pw.nextFire = level.time + 0.3f;
                        gi.Printf("PA_Weapon: %s dry (no ammo) %s\n",
                                  def.name, def.noAmmoSound);
                    }
                }
                if (pw.chargeStart) {
                    bool  held   = pw.chargeSecondary ? atkR : atkL;
                    float charge = level.time - pw.chargeStart;
                    bool  overcook = def.cookTime > 0
                                     && charge >= def.cookTime;
                    if (overcook || !held) {
                        const PAProjDef &pr =
                            (pw.chargeSecondary && def.proj2.ok)
                                ? def.proj2 : def.proj;
                        float fraction = 0;
                        if (def.maxCharge > 0 && charge >= def.minCharge) {
                            fraction = charge / def.maxCharge;
                            if (fraction > 1) fraction = 1;
                        }
                        float speed = pr.minspeed
                                      + (pr.speed - pr.minspeed) * fraction;
                        float fuse = (pr.dmlife > 0 ? pr.dmlife : pr.life)
                                     * (1.0f - fraction);
                        if (fuse < pr.minlife) fuse = pr.minlife;
                        Vector pos = EyePosition() + fwd * 16.0f;
                        Vector vel = overcook ? vec_zero
                                              : fwd * speed
                                                    + Vector(0, 0, pr.addVelZ);
                        PAExplosive *ex = PA_SpawnExplosive(
                            this, pw.cur, pr, pos, vel,
                            overcook ? 0.01f : fuse, false);
                        pw.chargeStart = 0;
                        if (ex) {
                            pw.clip[pw.cur]--;
                            pw.nextFire  = level.time + 0.8f;
                            pw.fireUntil = level.time + 0.367f;
                            if (pw.reserve[pw.cur] > 0) {
                                PA_StartReload(pw, this, "equip");
                            }
                            if (def.sound[0]) {
                                Sound(def.sound, CHAN_WEAPON, 1.0f, 300.0f);
                            }
                            PA_BumpLocalSeq(this, "pa_vm_kick_seq");
                            gi.Printf("PA_Explosive: %s %s %s charge=%.2f "
                                      "fraction=%.2f speed=%.0f fuse=%.2f "
                                      "vel=(%.0f %.0f %.0f) clip=%i "
                                      "reserve=%i\n",
                                      client ? client->pers.netname : "?",
                                      overcook ? "overcooked" : "threw",
                                      def.name, charge, fraction, speed,
                                      fuse, vel.x, vel.y, vel.z,
                                      pw.clip[pw.cur], pw.reserve[pw.cur]);
                        }
                    }
                }
            }
        }
        /* Segmented/revolver early-out: a fresh trigger press
           with a round already granted (or still in the clip)
           cancels the rest of the reload and fires, like
           retail shotgun/sniper interrupt. */
        if (pw.reloadDone && !explosive
            && pa_weapons[pw.cur].reloadKind != PA_RELOAD_FULL
            && pw.clip[pw.cur] > 0
            && (server_new_buttons & BUTTON_ATTACKLEFT)
            && level.time >= pw.nextFire) {
            PA_CancelReload(pw, "early-out fire");
        }
        /* Right-click bash (retail secondary melee on every
           gun; axe/sword primary is already melee, explosives
           keep secondary throw/defuse above).  Was dead: the
           parser dropped the secondary block and no code read
           BUTTON_ATTACKRIGHT for guns.  Hit at the authored
           dm range/damage/knockback, MOD_BASH; FP arms play
           the fps *_melee anim (pa_vm_bash_seq), TP upper
           plays the class melee via PA_SKIN_BASH. */
        if (!explosive && !clickItem && def.hasBash && !pw.reloadDone
            && (server_new_buttons & BUTTON_ATTACKRIGHT)
            && level.time >= pw.nextBash
            && level.time >= pw.nextFire) {
            Vector fwd, right, up;
            float  delay = def.bashDelay > 0.2f ? def.bashDelay : 0.85f;
            v_angle.AngleVectors(&fwd, &right, &up);
            pw.nextBash  = level.time + delay;
            pw.nextFire  = level.time + delay * 0.7f;
            pw.bashUntil = level.time + delay;
            PA_StopFireLoop(pw, this, "bash");
            /* MeleeAttack, not BulletAttack: BulletAttack's
               range is only the spread reference, its trace
               runs 16216u, so bash/axe/sword hit across the
               map (and spawned bullet impacts).  AA FT_MELEE
               uses this bounded sweep. */
            float dealt = MeleeAttack(
                EyePosition(),
                EyePosition() + fwd * (def.bashRange > 0
                                           ? def.bashRange : 72.0f),
                def.bashDamage, this, MOD_BASH,
                8, -8, 8, def.bashKnockback, true, NULL)
                              ? def.bashDamage : 0.0f;
            Sound("melee_rifleswing_npc01", CHAN_WEAPON, 1.0f, 300.0f);
            if (dealt > 0) {
                Sound("melee_dirt01", CHAN_WEAPON, 1.0f, 300.0f);
            }
            PA_BumpLocalSeq(this, "pa_vm_bash_seq");
            gi.Printf("PA_Weapon: %s bash %s dealt=%.0f range=%.0f\n",
                      client ? client->pers.netname : "?",
                      def.name, dealt, def.bashRange);
        }
        bool wantFire = !explosive && !clickItem
                        && Q_stricmp(def.firetype, "ammobox")
                        && level.time >= pw.bashUntil
                        && (def.semiauto
                                ? (server_new_buttons & BUTTON_ATTACKLEFT) != 0
                                : (buttons & BUTTON_ATTACKLEFT) != 0);
        /* trigger released / weapon switched / reloading: end the
           loop with its decay, like retail's framed stopalias */
        if (pw.fireLoopWeapon >= 0
            && (pw.fireLoopWeapon != pw.cur || pw.reloadDone
                || !(buttons & BUTTON_ATTACKLEFT))) {
            PA_StopFireLoop(pw, this, "release");
        }
        if (wantFire && level.time >= pw.nextFire && !pw.reloadDone && def.ok) {
            pw.nextFire = level.time + def.delay;
            bool melee  = !Q_stricmp(def.firetype, "melee");
            if (melee || pw.clip[pw.cur] > 0) {
                Vector fwd, right, up;
                if (!melee) pw.clip[pw.cur]--;
                v_angle.AngleVectors(&fwd, &right, &up);
                {
                    float curSpread = PA_CurrentSpread(
                        pw, def, velocity.length(), m_iMovePosFlags, level.time);
                    if (pw.aiming && def.zoomFov > 0 && def.zoomSpreadMult > 0) {
                        curSpread *= def.zoomSpreadMult;
                    }
                    /* tracer cadence needs the persistent counter
                       (NULL counter = BulletAttack never emits a
                       tracer); barrel origin is muzzle-ish, not
                       the eye, so tracers leave the gun */
                    Vector barrel = EyePosition() + fwd * 32.0f - up * 3.0f
                                    + (pw.aiming ? vec_zero : right * 4.0f);
                    /* axe/sword: bounded MeleeAttack at the
                       authored dm range (96), not the 16216u
                       BulletAttack trace; guns keep
                       BulletAttack with authored bulletlarge
                       + meansofdeath (shotgun/bullet/bash) */
                    float dealt = melee
                        ? (MeleeAttack(
                               EyePosition(),
                               EyePosition() + fwd * def.range,
                               def.damage, this, MOD_BASH,
                               8, -8, 8, def.knockback, true, NULL)
                               ? def.damage : 0.0f)
                        : BulletAttack(
                              EyePosition(), barrel, fwd, right, up,
                              def.range, def.damage, def.bulletLarge,
                              def.knockback, 0,
                              def.meansOfDeath[0]
                                  ? PA_MeansOfDeath(def.meansOfDeath)
                                  : MOD_BULLET,
                              Vector(curSpread, curSpread, 0),
                              def.bulletcount, this, def.tracerfreq,
                              &pw.tracerCount, 0, 0, NULL, 0);
                    gi.Printf("PA_Weapon: %s fire %s dealt=%.0f clip=%i\n",
                              client ? client->pers.netname : "?",
                              def.name, dealt, pw.clip[pw.cur]);
                    for (int i = 0; i < game.maxclients; i++) {
                        gentity_t *e = &g_entities[i];
                        if (e->inuse && e->client && e->entity
                            && e->entity->IsSubclassOfPlayer()
                            && e->entity != this) {
                            Player *other = static_cast<Player *>(e->entity);
                            gi.Printf("PA_Weapon:   %s health=%.0f dead=%i\n",
                                      e->client->pers.netname, other->health,
                                      (int)other->IsDead());
                        }
                    }
                }
                /* fire-anim trigger for other clients: cgame packs
                   EF_PA_FIRING into the PA body marker, renderer
                   plays mrsai_Aim_Shoot (0.367s) while held */
                pw.fireUntil = level.time + 0.367f;
                /* firespreadmult: bloom for subsequent shots */
                pw.lastShotTime = level.time;
                pw.fireMultTime = level.time;
                pw.fireMult += def.fireAdd;
                if (def.fireCap > 0 && pw.fireMult > def.fireCap) {
                    pw.fireMult = def.fireCap;
                }
                if (pw.fireMult < 0) pw.fireMult = 0;
                if (!melee && pw.clip[pw.cur] == 0 && def.lastSound[0]) {
                    PA_StopFireLoop(pw, this, "last shot");
                    Sound(def.lastSound, CHAN_WEAPON, 1.0f, 300.0f);
                } else if (def.sound[0] && PA_IsLoopSound(def)) {
                    if (pw.fireLoopWeapon != pw.cur) {
                        PA_StartFireLoop(pw, this, pw.cur, def,
                                         300.0f);
                        gi.Printf("PA_Weapon: fire loop start %s %s\n",
                                  def.name, def.sound);
                    }
                } else if (def.sound[0]) {
                    Sound(def.sound, CHAN_WEAPON, 1.0f, 300.0f);
                }
                if (!melee && pw.clip[pw.cur] == 0 && def.pingSound[0]) {
                    Sound(def.pingSound, CHAN_WEAPON, 1.0f, 300.0f);
                }
                /* recoil bridge: authored entry viewkick params
                   for cgame (cg.viewkick) + magnitude for the
                   viewmodel.  Local client only -- remote humans
                   (and bots) used to kick the local viewmodel. */
                if (PA_IsLocalClient(this)) {
                    struct { const char *name; float v; } vk[] = {
                        {"pa_vk_pmin", def.vkPitchMin}, {"pa_vk_pmax", def.vkPitchMax},
                        {"pa_vk_ymin", def.vkYawMin},   {"pa_vk_ymax", def.vkYawMax},
                        {"pa_vk_recenter", def.vkRecenter},
                        {"pa_vk_pabs", def.vkPitchAbs}, {"pa_vk_yabs", def.vkYawAbs},
                        {"pa_vk_scatter", def.vkScatter},
                        {"pa_vk_pattern", def.vkPattern == 'V' ? 1.0f : 0.0f},
                        {"pa_vm_kick_mag", fabs(def.vkPitchMin)},
                    };
                    for (size_t vi = 0; vi < sizeof(vk) / sizeof(vk[0]); vi++) {
                        cvar_t *c = gi.Cvar_Get(vk[vi].name, "0", 0);
                        c->value = vk[vi].v; c->integer = (int)vk[vi].v;
                    }
                    cvar_t *clipC = gi.Cvar_Get("pa_vm_clip", "0", 0);
                    clipC->value = (float)pw.clip[pw.cur];
                    clipC->integer = pw.clip[pw.cur];
                    PA_BumpLocalSeq(this, "pa_vm_kick_seq");
                }
                gi.Printf("PA_Weapon: fire %s clip=%i reserve=%i\n",
                           def.name, pw.clip[pw.cur], pw.reserve[pw.cur]);
                if (!melee && pw.clip[pw.cur] == 0 && pw.reserve[pw.cur] > 0) {
                    PA_StartReload(pw, this, "empty");
                }
            } else if (pw.reserve[pw.cur] > 0) {
                PA_StartReload(pw, this, "empty click");
            } else {
                /* authored noammosound dry click, throttled so
                   a held auto trigger does not machine-gun it */
                if (def.noAmmoSound[0]) {
                    Sound(def.noAmmoSound, CHAN_WEAPON, 1.0f, 300.0f);
                }
                if (pw.nextFire < level.time + 0.3f) {
                    pw.nextFire = level.time + 0.3f;
                }
                gi.Printf("PA_Weapon: %s dry (no ammo) %s\n",
                          def.name, def.noAmmoSound);
            }
        }
        if (level.time < pw.fireUntil) {
            edict->s.eFlags |= EF_PA_FIRING;
        } else {
            edict->s.eFlags &= ~EF_PA_FIRING;
        }
    } else if (g_gametype->integer != GT_SINGLE_PLAYER && PA_IsPacificMap()) {
        // Dead / spectating / weapon entity took over: a loop
        // started while alive must not outlive the burst, and
        // a reload must not grant into the respawn.
        PAWeaponState &dw = PA_WeapState(entnum);
        /* fuses/mines keep ticking even if every player is
           dead/spectating (was: only alive think ticked) */
        PA_TickExplosives();
        PA_TickBackpacks();
        PA_StopFireLoop(dw, this, "death");
        PA_CancelReload(dw, "death");
        dw.chargeStart = 0;
        edict->s.eFlags &= ~EF_PA_FIRING;
    }

    if (g_logstats->integer) {
        if (!logfile_started) {
            ProcessEvent(EV_Player_LogStats);
            logfile_started = qtrue;
        }
    }

    if (!IsDead()) {
        m_iClientWeaponCommand = G_GetWeaponCommand(server_new_buttons);

        switch (m_iClientWeaponCommand) {
        case 0:
            // No command
            break;
        case WEAPON_COMMAND_USE_PISTOL:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("pistol");
            break;
        case WEAPON_COMMAND_USE_RIFLE:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("rifle");
            break;
        case WEAPON_COMMAND_USE_SMG:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("smg");
            break;
        case WEAPON_COMMAND_USE_MG:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("mg");
            break;
        case WEAPON_COMMAND_USE_GRENADE:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("grenade");
            break;
        case WEAPON_COMMAND_USE_HEAVY:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("heavy");
            break;
        case WEAPON_COMMAND_USE_ITEM1:
            m_pWeaponCommand = new Event(EV_Sentient_ToggleItemUse);
            break;
        case WEAPON_COMMAND_USE_ITEM2:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("item2");
            break;
        case WEAPON_COMMAND_USE_ITEM3:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("item3");
            break;
        case WEAPON_COMMAND_USE_ITEM4:
            m_pWeaponCommand = new Event(EV_Sentient_UseWeaponClass);
            m_pWeaponCommand->AddString("item4");
            break;
        case WEAPON_COMMAND_USE_PREV_WEAPON:
            m_pWeaponCommand = new Event(EV_Player_PrevWeapon);
            break;
        case WEAPON_COMMAND_USE_NEXT_WEAPON:
            m_pWeaponCommand = new Event(EV_Player_NextWeapon);
            break;
        case WEAPON_COMMAND_USE_LAST_WEAPON:
            m_pWeaponCommand = new Event(EV_Sentient_UseLastWeapon);
            break;
        case WEAPON_COMMAND_HOLSTER:
            m_pWeaponCommand = new Event(EV_Player_Holster);
            break;
        case WEAPON_COMMAND_DROP:
            m_pWeaponCommand = new Event(EV_Player_DropWeapon);
            break;
        default:
            gi.DPrintf("Unrecognized weapon command %d\n", m_iClientWeaponCommand);
        }

        if (m_pWeaponCommand) {
            PostEvent(m_pWeaponCommand, 0);
        }
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        if (!g_aimLagTime) {
            g_aimLagTime = gi.Cvar_Get("g_aimLagTime", "250", 0);
        }

        if (mLastTrailTime + g_aimLagTime->integer < level.inttime) {
            mLastTrailTime = level.inttime;

            mvTrail[0]        = centroid;
            mvTrailEyes[0]    = centroid;
            mvTrailEyes[0][0] = EyePosition()[0];
        }
    }
    UpdateFootsteps();

    //
    // Added in 2.0
    // Heal rate
    //
    if (m_fHealRate && !IsDead()) {
        float newrate;

        if (g_healrate->value && g_gametype->integer != GT_SINGLE_PLAYER) {
            newrate = max_health * (g_healrate->value / 100.f) * level.frametime;
            if (newrate >= m_fHealRate) {
                newrate     = m_fHealRate;
                m_fHealRate = 0;
            } else {
                m_fHealRate -= newrate;
            }
        } else {
            newrate     = m_fHealRate;
            m_fHealRate = 0;
        }

        // heal
        health += newrate;
        if (health > max_health) {
            // make sure it doesn't go above the maximum player health
            health = max_health;
        }
    }

    //
    // Added in 2.0: talk icon
    //
    if (buttons & BUTTON_TALK) {
        edict->s.eFlags |= EF_PLAYER_IN_MENU;
    } else {
        edict->s.eFlags &= ~EF_PLAYER_IN_MENU;
    }

    if (m_fTalkTime > level.time) {
        edict->s.eFlags |= EF_PLAYER_TALKING;
    } else {
        edict->s.eFlags &= ~EF_PLAYER_TALKING;
    }

#ifdef OPM_FEATURES
    //
    // Added in OPM
    //
    ThinkFPS();
#endif

    server_new_buttons = 0;

    edict->r.svFlags &= ~(SVF_SINGLECLIENT | SVF_NOTSINGLECLIENT);
}

void Player::InitLegsStateTable(void)
{
    animdone_Legs     = false;
    currentState_Legs = statemap_Legs->FindState("STAND");

    str legsAnim(currentState_Legs->getLegAnim(*this, &legs_conditionals));
    if (legsAnim == "") {
        StopPartAnimating(legs);
    } else if (legsAnim != "none") {
        SetPartAnim(legsAnim.c_str(), legs);
    }
}

void Player::InitTorsoStateTable(void)
{
    animdone_Torso = false;

    currentState_Torso = statemap_Torso->FindState("STAND");

    str torsoAnim(currentState_Torso->getActionAnim(*this, &torso_conditionals));
    if (torsoAnim == "") {
        StopPartAnimating(torso);
    } else if (torsoAnim != "none") {
        SetPartAnim(torsoAnim.c_str(), torso);
    }
}

void Player::LoadStateTable(void)
{
    int          i;
    Conditional *cond;

    statemap_Legs  = NULL;
    statemap_Torso = NULL;

    //
    // Free existing conditionals
    //
    for (i = legs_conditionals.NumObjects(); i > 0; i--) {
        cond = legs_conditionals.ObjectAt(i);
        delete cond;
    }
    legs_conditionals.FreeObjectList();

    for (i = torso_conditionals.NumObjects(); i > 0; i--) {
        cond = torso_conditionals.ObjectAt(i);
        delete cond;
    }
    torso_conditionals.FreeObjectList();

    statemap_Legs =
        GetStatemap(str(g_statefile->string) + "_Legs.st", (Condition<Class> *)m_conditions, &legs_conditionals, false);
    statemap_Torso = GetStatemap(
        str(g_statefile->string) + "_Torso.st", (Condition<Class> *)m_conditions, &torso_conditionals, false
    );

    movecontrol = MOVECONTROL_LEGS;

    InitLegsStateTable();
    InitTorsoStateTable();

    movecontrol = currentState_Legs->getMoveType();
    if (!movecontrol) {
        movecontrol = MOVECONTROL_LEGS;
    }

    for (int i = 1; i <= legs_conditionals.NumObjects(); i++) {
        Conditional *c = legs_conditionals.ObjectAt(i);

        if (Q_stricmp(c->getName(), "PAIN") && !c->parmList.NumObjects()) {
            m_pLegsPainCond = c;
            break;
        }
    }

    for (int i = 1; i <= torso_conditionals.NumObjects(); i++) {
        Conditional *c = torso_conditionals.ObjectAt(i);

        if (Q_stricmp(c->getName(), "PAIN") && !c->parmList.NumObjects()) {
            m_pTorsoPainCond = c;
            break;
        }
    }

    if ((movecontrol < (sizeof(MoveStartFuncs) / sizeof(MoveStartFuncs[0]))) && (MoveStartFuncs[movecontrol])) {
        (this->*MoveStartFuncs[movecontrol])();
    }

    SetViewAngles(v_angle);
}

void Player::ResetState(Event *ev)
{
    movecontrol = MOVECONTROL_LEGS;
    LoadStateTable();
}

void Player::StartPush(void)
{
    trace_t trace;
    Vector  end(origin + yaw_forward * 64.0f);

    trace = G_Trace(origin, mins, maxs, end, this, MASK_SOLID, true, "StartPush");
    if (trace.fraction == 1.0f) {
        return;
    }
    v_angle.y = vectoyaw(trace.plane.normal) - 180;
    SetViewAngles(v_angle);

    setOrigin(trace.endpos - yaw_forward * 0.4f);
}

void Player::StartClimbLadder(void)
{
    trace_t trace;
    Vector  end(origin + yaw_forward * 20.0f);

    trace = G_Trace(origin, mins, maxs, end, this, MASK_SOLID, true, "StartClimbLadder");
    if ((trace.fraction == 1.0f) || !(trace.surfaceFlags & SURF_LADDER)) {
        return;
    }

    v_angle.y = vectoyaw(trace.plane.normal) - 180;
    SetViewAngles(v_angle);

    setOrigin(trace.endpos - yaw_forward * 0.4f);
}

void Player::StartUseAnim(void)
{
    UseAnim *ua;
    Vector   neworg;
    Vector   newangles;
    str      newanim;
    str      state;
    str      camera;
    trace_t  trace;

    if (toucheduseanim) {
        ua = (UseAnim *)(Entity *)toucheduseanim;
    } else if (atobject) {
        ua = (UseAnim *)(Entity *)atobject;
    } else {
        return;
    }

    useitem_in_use = ua;
    toucheduseanim = NULL;
    atobject       = NULL;

    if (ua->GetInformation(this, &neworg, &newangles, &newanim, &useanim_numloops, &state, &camera)) {
        trace = G_Trace(origin, mins, maxs, neworg, this, MASK_PLAYERSOLID, true, "StartUseAnim");
        if (trace.startsolid || (trace.fraction < 1.0f)) {
            gi.DPrintf("Move to UseAnim was blocked.\n");
        }

        if (!trace.startsolid) {
            setOrigin(trace.endpos);
        }

        setAngles(newangles);
        v_angle.y = newangles.y;
        SetViewAngles(v_angle);

        movecontrol = MOVECONTROL_ABSOLUTE;

        if (state.length()) {
            State *newState;

            newState = statemap_Torso->FindState(state);
            if (newState) {
                EvaluateState(newState);
            } else {
                gi.DPrintf("Could not find state %s on UseAnim\n", state.c_str());
            }
        } else {
            if (currentState_Torso) {
                if (camera.length()) {
                    currentState_Torso->setCameraType(camera);
                } else {
                    currentState_Torso->setCameraType("behind");
                }
            }
            SetPartAnim(newanim, legs);
        }
    }
}

void Player::StartLoopUseAnim(void)
{
    useanim_numloops--;
}

void Player::FinishUseAnim(Event *ev)
{
    UseAnim *ua;

    if (!useitem_in_use) {
        return;
    }

    ua = (UseAnim *)(Entity *)useitem_in_use;
    ua->TriggerTargets(this);
    useitem_in_use = NULL;
}

void Player::SetupUseObject(void)
{
    UseObject *uo;
    Vector     neworg;
    Vector     newangles;
    str        state;
    trace_t    trace;

    if (atobject) {
        uo = (UseObject *)(Entity *)atobject;
    } else {
        return;
    }

    useitem_in_use = uo;

    uo->Setup(this, &neworg, &newangles, &state);
    {
        trace = G_Trace(neworg, mins, maxs, neworg, this, MASK_PLAYERSOLID, true, "SetupUseObject - 1");
        if (trace.startsolid || trace.allsolid) {
            trace = G_Trace(origin, mins, maxs, neworg, this, MASK_PLAYERSOLID, true, "SetupUseObject - 2");
            if (trace.startsolid || (trace.fraction < 1.0f)) {
                gi.DPrintf("Move to UseObject was blocked.\n");
            }
        }

        if (!trace.startsolid) {
            setOrigin(trace.endpos);
        }

        setAngles(newangles);
        v_angle.y = newangles.y;
        SetViewAngles(v_angle);

        movecontrol = MOVECONTROL_ABSOLUTE;

        if (state.length()) {
            State *newState;

            newState = statemap_Torso->FindState(state);
            if (newState) {
                EvaluateState(newState);
            } else {
                gi.DPrintf("Could not find state %s on UseObject\n", state.c_str());
            }
        }
    }
}

void Player::StartUseObject(Event *ev)
{
    UseObject *uo;

    if (!useitem_in_use) {
        return;
    }

    uo = (UseObject *)(Entity *)useitem_in_use;
    uo->Start();
}

void Player::FinishUseObject(Event *ev)
{
    UseObject *uo;

    if (!useitem_in_use) {
        return;
    }

    uo = (UseObject *)(Entity *)useitem_in_use;
    uo->Stop(this);
    useitem_in_use = NULL;
}

void Player::Turn(Event *ev)
{
    float  yaw;
    Vector oldang(v_angle);

    yaw = ev->GetFloat(1);

    v_angle[YAW] = (int)(anglemod(v_angle[YAW]) / 22.5f) * 22.5f;
    SetViewAngles(v_angle);

    if (!CheckMove(vec_zero)) {
        SetViewAngles(oldang);
        return;
    }

    CancelEventsOfType(EV_Player_TurnUpdate);

    ev = new Event(EV_Player_TurnUpdate);
    ev->AddFloat(yaw / 5.0f);
    ev->AddFloat(0.5f);
    ProcessEvent(ev);
}

void Player::TurnUpdate(Event *ev)
{
    float  yaw;
    float  timeleft;
    Vector oldang(v_angle);

    yaw      = ev->GetFloat(1);
    timeleft = ev->GetFloat(2);
    timeleft -= 0.1f;

    if (timeleft > 0) {
        ev = new Event(EV_Player_TurnUpdate);
        ev->AddFloat(yaw);
        ev->AddFloat(timeleft);
        PostEvent(ev, 0.1f);

        v_angle[YAW] += yaw;
        SetViewAngles(v_angle);
    } else {
        v_angle[YAW] = (int)(anglemod(v_angle[YAW]) / 22.5f) * 22.5f;
        SetViewAngles(v_angle);
    }

    if (!CheckMove(vec_zero)) {
        SetViewAngles(oldang);
    }
}

void Player::TurnLegs(Event *ev)
{
    float yaw;

    yaw = ev->GetFloat(1);

    angles[YAW] += yaw;
    setAngles(angles);
}

void Player::EvaluateState(State *forceTorso, State *forceLegs)
{
    int           count;
    State        *laststate_Legs;
    State        *laststate_Torso;
    State        *startstate_Legs;
    State        *startstate_Torso;
    movecontrol_t move;

    if (getMoveType() == MOVETYPE_NOCLIP) {
        return;
    }

    if (flags & FL_IMMOBILE) {
        // Don't evaluate state when immobile
        return;
    }

    if (getMoveType() == MOVETYPE_PORTABLE_TURRET) {
        // Added in 2.0
        //  Animations are handled hardcodedly
        currentState_Torso = NULL;
        currentState_Legs  = NULL;
        return;
    }

    // Evaluate the current state.
    // When the state changes, we reevaluate the state so that if the
    // conditions aren't met in the new state, we don't play one frame of
    // the animation for that state before going to the next state.
    startstate_Torso = laststate_Torso = currentState_Torso;
    count                              = 0;
    do {
        // since we could get into an infinite loop here, do a check
        // to make sure we don't.
        count++;
        if (count > 10) {
            gi.DPrintf("Possible infinite loop in state '%s'\n", currentState_Torso->getName());
            if (count > 20) {
                assert(0);
                gi.Error(ERR_DROP, "Stopping due to possible infinite state loop\n");
                break;
            }
        }

        laststate_Torso = currentState_Torso;

        if (currentState_Torso) {
            laststate_Torso = currentState_Torso;

            if (forceTorso) {
                currentState_Torso = forceTorso;
            } else {
                currentState_Torso = currentState_Torso->Evaluate(*this, &torso_conditionals);
            }
        } else {
            // Added in 2.0
            //  Switch to the default torso state if it's NULL
            if (forceTorso) {
                currentState_Torso = forceTorso;
            } else {
                currentState_Torso = statemap_Torso->FindState("STAND");
            }

            laststate_Torso = NULL;
        }

        if (currentState_Torso) {
            if (laststate_Torso) {
                // Process exit commands of the last state
                laststate_Torso->ProcessExitCommands(this);
            }

            // Process entry commands of the new state
            currentState_Torso->ProcessEntryCommands(this);

            if (waitForState.length() && (!waitForState.icmpn(currentState_Torso->getName(), waitForState.length()))) {
                waitForState = "";
            }

            move = currentState_Torso->getMoveType();

            // use the current movecontrol
            if (move == MOVECONTROL_NONE) {
                move = movecontrol;
            }

            str legsAnim;
            str torsoAnim(currentState_Torso->getActionAnim(*this, &torso_conditionals));

            if (move == MOVECONTROL_LEGS) {
                if (!currentState_Legs) {
                    animdone_Legs     = false;
                    currentState_Legs = statemap_Legs->FindState("STAND");
                    legsAnim          = currentState_Legs->getLegAnim(*this, &legs_conditionals);

                    if (legsAnim == "") {
                        StopPartAnimating(legs);
                    } else if (legsAnim != "none") {
                        SetPartAnim(legsAnim.c_str(), legs);
                    }
                }

                if (torsoAnim == "none") {
                    StopPartAnimating(torso);
                    animdone_Torso = true;
                } else if (torsoAnim != "") {
                    if (torsoAnim == partAnim[torso]) {
                        // Fixed in OPM
                        //  Stop the part if it's the same animation
                        //  so the new animation can play and make some action
                        //  like activate the new weapon.
                        StopPartAnimating(torso);
                    }
                    SetPartAnim(torsoAnim.c_str(), torso);
                }
            } else {
                if (torsoAnim == "none") {
                    StopPartAnimating(torso);
                    animdone_Torso = true;
                } else if (torsoAnim != "") {
                    if (torsoAnim == partAnim[torso]) {
                        // Fixed in OPM
                        //  See above
                        StopPartAnimating(torso);
                    }
                    SetPartAnim(torsoAnim.c_str(), torso);
                }

                legsAnim = currentState_Torso->getLegAnim(*this, &torso_conditionals);

                if (legsAnim == "none" || legsAnim == "") {
                    StopPartAnimating(legs);
                } else {
                    SetPartAnim(legsAnim.c_str(), legs);
                }

                // Fixed in OPM
                //  Clear the legs state, so the torso state can reset it to STAND
                //  in subsequent iterations.
                //  As the legs animation is stopped, there would be no anim to wait on.
                //
                //  This prevents the current legs state to be stuck
                //  when the move control is set to non-legs and then to legs
                //  in the same iteration before the legs state is being processed.
                currentState_Legs = NULL;
            }

            if (movecontrol != move) {
                movecontrol = move;
                if ((move < (sizeof(MoveStartFuncs) / sizeof(MoveStartFuncs[0]))) && (MoveStartFuncs[move])) {
                    (this->*MoveStartFuncs[move])();
                }

                if (movecontrol == MOVECONTROL_CLIMBWALL) {
                    edict->s.eFlags |= EF_CLIMBWALL;
                } else {
                    edict->s.eFlags &= ~EF_CLIMBWALL;
                }
            }

            SetViewAngles(v_angle);
        } else {
            currentState_Torso = laststate_Torso;
        }
    } while (laststate_Torso != currentState_Torso);

    // Evaluate the current state.
    // When the state changes, we reevaluate the state so that if the
    // conditions aren't met in the new state, we don't play one frame of
    // the animation for that state before going to the next state.
    startstate_Legs = laststate_Legs = currentState_Legs;
    if (movecontrol == MOVECONTROL_LEGS) {
        count = 0;
        do {
            // since we could get into an infinite loop here, do a check
            // to make sure we don't.
            count++;
            if (count > 10) {
                gi.DPrintf("Possible infinite loop in state '%s'\n", currentState_Legs->getName());
                if (count > 20) {
                    assert(0);
                    gi.Error(ERR_DROP, "Stopping due to possible infinite state loop\n");
                    break;
                }
            }

            if (currentState_Legs) {
                laststate_Legs = currentState_Legs;

                if (forceLegs) {
                    currentState_Legs = forceLegs;
                } else {
                    currentState_Legs = currentState_Legs->Evaluate(*this, &legs_conditionals);
                }
            } else {
                // Added in 2.0
                //  Switch to the default legs state if it's NULL
                if (forceLegs) {
                    currentState_Legs = forceLegs;
                } else if ((m_iMovePosFlags & MPF_POSITION_CROUCHING)) {
                    currentState_Legs = statemap_Legs->FindState("CROUCH_IDLE");
                } else {
                    currentState_Legs = statemap_Legs->FindState("STAND");
                }

                laststate_Legs = NULL;
            }

            if (currentState_Legs) {
                if (laststate_Legs) {
                    // Process exit commands of the last state
                    laststate_Legs->ProcessExitCommands(this);
                }

                // Process entry commands of the new state
                currentState_Legs->ProcessEntryCommands(this);

                if (waitForState.length()
                    && (!waitForState.icmpn(currentState_Legs->getName(), waitForState.length()))) {
                    waitForState = "";
                }

                str legsAnim(currentState_Legs->getLegAnim(*this, &legs_conditionals));

                if (legsAnim == "none") {
                    StopPartAnimating(legs);
                    animdone_Legs = true;
                } else if (legsAnim != "") {
                    float oldTime;

                    if (g_playeranim_legs_continous->integer && currentState_Legs == laststate_Legs) {
                        //
                        // Added in OPM
                        //  This allows different animations in the same state
                        //  to be continued at the same moment.
                        //  This is used to avoid "ghost walking" where the player
                        //  would switch weapons indefinitely to avoid footstep sounds
                        //

                        oldTime = GetTime(m_iPartSlot[legs]);
                        SetPartAnim(legsAnim, legs);

                        if (animtimes[m_iPartSlot[legs]] > 0) {
                            SetTime(m_iPartSlot[legs], fmod(oldTime, animtimes[m_iPartSlot[legs]]));
                        }
                    } else {
                        SetPartAnim(legsAnim, legs);
                    }
                }
            } else {
                currentState_Legs = laststate_Legs;
            }
        } while (laststate_Legs != currentState_Legs);
    } else {
        currentState_Legs = NULL;
    }

    if (g_showplayeranim->integer) {
        str sNewAnim;

        sNewAnim = AnimName(m_iPartSlot[legs]);
        if (last_leg_anim_name != sNewAnim) {
            gi.DPrintf("Legs anim change from %s to %s\n", last_leg_anim_name.c_str(), sNewAnim.c_str());
            last_leg_anim_name = sNewAnim;
        }

        sNewAnim = AnimName(m_iPartSlot[torso]);
        if (last_torso_anim_name != sNewAnim) {
            gi.DPrintf("Torso anim change from %s to %s\n", last_torso_anim_name.c_str(), sNewAnim.c_str());
            last_torso_anim_name = sNewAnim;
        }
    }

    if (g_showplayerstate->integer) {
        if (startstate_Legs != currentState_Legs) {
            gi.DPrintf(
                "Legs state change from %s to %s\n",
                startstate_Legs ? startstate_Legs->getName() : "NULL",
                currentState_Legs ? currentState_Legs->getName() : "NULL"
            );
        }

        if (startstate_Torso != currentState_Torso) {
            gi.DPrintf(
                "Torso state change from %s to %s\n",
                startstate_Torso ? startstate_Torso->getName() : "NULL",
                currentState_Torso ? currentState_Torso->getName() : "NULL"
            );
        }
    }

    // This is so we don't remember pain when we change to a state that has a PAIN condition
    pain = 0;
}

void Player::SelectPreviousItem(Event *ev)
{
    if (deadflag) {
        return;
    }

    Item *item = GetActiveWeapon(WEAPON_MAIN);

    item = PrevItem(item);

    if (item) {
        useWeapon((Weapon *)item, WEAPON_MAIN);
    }
}

void Player::SelectNextItem(Event *ev)
{
    if (deadflag) {
        return;
    }

    Item *item = GetActiveWeapon(WEAPON_MAIN);

    item = NextItem(item);

    if (item) {
        useWeapon((Weapon *)item, WEAPON_MAIN);
    }
}

void Player::SelectPreviousWeapon(Event *ev)
{
    Weapon *weapon;
    Weapon *initialWeapon;
    Weapon *activeWeapon;

    if (deadflag) {
        return;
    }

    activeWeapon = GetActiveWeapon(WEAPON_MAIN);
    if (activeWeapon && activeWeapon->IsSubclassOfInventoryItem()) {
        activeWeapon = NULL;
    }

    if (!activeWeapon) {
        activeWeapon = newActiveWeapon.weapon;
        if (activeWeapon && activeWeapon->IsSubclassOfInventoryItem()) {
            activeWeapon = NULL;
        }
    }

    if (activeWeapon) {
        // Fixed in OPM
        //  Fixes the bug that cause infinite loop when the last weapon has no ammo
        //  and the only weapon is an inventory item
        for (weapon = initialWeapon = PreviousWeapon(activeWeapon); weapon && weapon != activeWeapon;) {
            if (g_gametype->integer == GT_SINGLE_PLAYER || !weapon->IsSubclassOfInventoryItem()) {
                break;
            }

            weapon = PreviousWeapon(weapon);
            if (weapon == initialWeapon) {
                break;
            }
        }
    } else {
        weapon = BestWeapon();
    }

    if (weapon && weapon != activeWeapon) {
        useWeapon(weapon);
    }

    if (deadflag) {
        return;
    }
}

void Player::SelectNextWeapon(Event *ev)
{
    Weapon *weapon;
    Weapon *initialWeapon;
    Weapon *activeWeapon;

    if (deadflag) {
        return;
    }

    activeWeapon = GetActiveWeapon(WEAPON_MAIN);
    if (activeWeapon && activeWeapon->IsSubclassOfInventoryItem()) {
        activeWeapon = NULL;
    }

    if (!activeWeapon) {
        activeWeapon = newActiveWeapon.weapon;
        if (activeWeapon && activeWeapon->IsSubclassOfInventoryItem()) {
            activeWeapon = NULL;
        }
    }

    if (activeWeapon) {
        // Fixed in OPM
        //  Fixes the bug that cause infinite loop when the last weapon has no ammo
        //  and the only weapon is an inventory item
        for (weapon = initialWeapon = NextWeapon(activeWeapon); weapon && weapon != activeWeapon;) {
            if (g_gametype->integer == GT_SINGLE_PLAYER || !weapon->IsSubclassOfInventoryItem()) {
                break;
            }

            weapon = NextWeapon(weapon);
            if (weapon == initialWeapon) {
                break;
            }
        }
    } else {
        weapon = WorstWeapon();
    }

    if (weapon && weapon != activeWeapon) {
        useWeapon(weapon);
    }
}

void Player::DropCurrentWeapon(Event *ev)
{
    Weapon *weapon;
    Vector  forward;

    if (deadflag != DEAD_NO) {
        return;
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER
        // Added in 2.0
        //  Prevent dropping the weapon if realism mode is disabled
        //  on single-player
        && !g_realismmode->integer) {
        return;
    }

    weapon = GetActiveWeapon(WEAPON_MAIN);

    if (!weapon) {
        return;
    }

    // Added in OPM
    //  Don't drop the weapon if it isn't droppable
    if (!weapon->IsDroppable()) {
        return;
    }

    // Don't drop the weapon if we're charging
    if (charge_start_time) {
        return;
    }

    if ((weapon->GetWeaponClass() & WEAPON_CLASS_ITEM)
        // Added in 2.0
        //  Allow dropping carryable turrets even though they are item
        && !weapon->isSubclassOf(CarryableTurret)) {
        if (weapon->getName() == "Binoculars") {
            // Added in 2.11-final
            //  Prevent dropping the binoculars
            return;
        }

        SelectNextWeapon(NULL);
        takeItem(weapon->model);
    } else {
        if (weapon->GetCurrentAttachToTag() != "tag_weapon_right") {
            EventCorrectWeaponAttachments(NULL);
        }

        weapon->Drop();

        AngleVectors(m_vViewAng, forward, NULL, NULL);

        // make the weapon looks like it's thrown
        weapon->velocity = forward * 200.0f;

        edict->s.eFlags |= EF_UNARMED;

        SelectNextWeapon(NULL);

        if (holsteredWeapon == weapon) {
            holsteredWeapon = NULL;
        }
        if (lastActiveWeapon.weapon == weapon) {
            lastActiveWeapon.weapon = NULL;
        }
    }
}

void Player::GiveWeaponCheat(Event *ev)
{
    giveItem(ev->GetString(1));
}

void Player::GiveCheat(Event *ev)
{
    str name;

    if (deadflag) {
        return;
    }

    name = ev->GetString(1);

    if (!name.icmp("all")) {
        GiveAllCheat(ev);
        return;
    }
    EventGiveItem(ev);
}

void Player::GiveAllCheat(Event *ev)
{
    char *buffer;
    char *buf;
    char  com_token[MAX_STRING_CHARS];

    if (deadflag) {
        return;
    }

    if (gi.FS_ReadFile("global/giveall.scr", (void **)&buf, true) != -1) {
        buffer = buf;
        while (1) {
            Q_strncpyz(com_token, COM_ParseExt(&buffer, qtrue), sizeof(com_token));

            if (!com_token[0]) {
                break;
            }

            // Create the event
            ev = new Event(com_token);

            // get the rest of the line
            while (1) {
                Q_strncpyz(com_token, COM_ParseExt(&buffer, qfalse), sizeof(com_token));
                if (!com_token[0]) {
                    break;
                }

                ev->AddToken(com_token);
            }

            this->ProcessEvent(ev);
        }
        gi.FS_FreeFile(buf);
    }
}

void Player::GiveNewWeaponsCheat(Event *ev)
{
    char       *buffer;
    char       *current;
    const char *token;

    if (deadflag != DEAD_NO) {
        return;
    }

    if (gi.FS_ReadFile("global/givenewweapons.scr", (void **)&buffer, qtrue) != -1) {
        return;
    }

    current = buffer;
    for (;;) {
        Event *event;

        token = COM_ParseExt(&current, qtrue);
        if (!token[0]) {
            break;
        }

        event = new Event(token);

        for (;;) {
            token = COM_ParseExt(&current, qfalse);
            if (!token[0]) {
                break;
            }

            event->AddToken(token);
        }

        ProcessEvent(event);
    }

    gi.FS_FreeFile(buffer);
}

void Player::GodCheat(Event *ev)
{
    const char *msg;

    if (ev->NumArgs() > 0) {
        if (ev->GetInteger(1)) {
            flags |= FL_GODMODE;
            // Also enable the god mode for the vehicle
            if (m_pVehicle) {
                m_pVehicle->flags |= FL_GODMODE;
            }
        } else {
            flags &= ~FL_GODMODE;
            // Also disable the god mode for the vehicle
            if (m_pVehicle) {
                m_pVehicle->flags &= ~FL_GODMODE;
            }
        }
    } else {
        if (flags & FL_GODMODE) {
            flags &= ~FL_GODMODE;
            if (m_pVehicle) {
                m_pVehicle->flags &= ~FL_GODMODE;
            }
        } else {
            flags |= FL_GODMODE;
            if (m_pVehicle) {
                m_pVehicle->flags |= FL_GODMODE;
            }
        }
    }

    if (ev->isSubclassOf(ConsoleEvent)) {
        if (!(flags & FL_GODMODE)) {
            msg = "CHEAT: godmode OFF\n";
        } else {
            msg = "CHEAT: godmode ON\n";
        }

        gi.SendServerCommand(edict - g_entities, "print \"%s\"", msg);
    }
}

void Player::Kill(Event *ev)
{
    if ((level.time - respawn_time) < 5) {
        return;
    }

    flags &= ~FL_GODMODE;
    health = 1;
    Damage(this, this, 10, origin, vec_zero, vec_zero, 0, DAMAGE_NO_PROTECTION, MOD_SUICIDE);
}

void Player::NoTargetCheat(Event *ev)
{
    const char *msg;

    flags ^= FL_NOTARGET;
    if (!(flags & FL_NOTARGET)) {
        msg = "notarget OFF\n";
    } else {
        msg = "notarget ON\n";
    }

    gi.SendServerCommand(edict - g_entities, "print \"%s\"", msg);
}

void Player::NoclipCheat(Event *ev)
{
    const char *msg;

    if (m_pVehicle) {
        msg = "Must exit vehicle first\n";
    } else if (m_pTurret) {
        msg = "Must exit turret first\n";
    } else if (getMoveType() == MOVETYPE_NOCLIP) {
        setMoveType(MOVETYPE_WALK);
        msg = "noclip OFF\n";

        // reset the state machine so that his animations are correct
        ResetState(NULL);
        charge_start_time = 0;
    } else {
        client->ps.feetfalling = false;
        movecontrol            = MOVECONTROL_LEGS;

        setMoveType(MOVETYPE_NOCLIP);
        msg = "noclip ON\n";
    }

    gi.SendServerCommand(edict - g_entities, "print \"%s\"", msg);
}

void Player::GameVersion(Event *ev)
{
    gi.SendServerCommand(edict - g_entities, "print \"%s : %s\n\"", GAMEVERSION, __DATE__);
}

void Player::SetFov(float newFov)
{
    fov = newFov;

    if (fov < 1) {
        fov = 80;
    } else if (fov > 160) {
        fov = 160;
    }
}

void Player::EventSetSelectedFov(Event *ev)
{
    float fOldSelectedFov;

    if (ev->NumArgs() < 1) {
        gi.SendServerCommand(edict - g_entities, "print \"Fov = %d\n\"", (unsigned int)fov);
        return;
    }

    fOldSelectedFov = selectedfov;
    SetSelectedFov(ev->GetFloat(1));
    if (fov == fOldSelectedFov) {
        SetFov(selectedfov);
    }
}

void Player::SetSelectedFov(float newFov)
{
    selectedfov = newFov;

    if (selectedfov < 1) {
        selectedfov = 80;
    } else if (selectedfov > 160) {
        selectedfov = 160;
    }

    /*
    if( g_gametype->integer != GT_SINGLE_PLAYER && !developer->integer )
    {
        if( selectedfov < 80 )
        {
            selectedfov = 80;
        }
        else if( selectedfov > 80 )
        {
            selectedfov = 80;
        }
    }
    */
}

/*
===============
CalcRoll

===============
*/
float Player::CalcRoll(void)
{
    float  sign;
    float  side;
    float  value;
    Vector l;

    angles.AngleVectors(NULL, &l, NULL);
    side = velocity * l;
    sign = side < 0 ? 4 : -4;
    side = fabs(side);

    value = sv_rollangle->value;

    if (side < sv_rollspeed->value) {
        side = side * value / sv_rollspeed->value;
    } else {
        side = value;
    }

    return side * sign;
}

//
// PMove Events
//
void Player::ProcessPmoveEvents(int event)
{
    float damage;

    switch (event) {
    case EV_NONE:
        break;
    case EV_FALL_SHORT:
    case EV_FALL_MEDIUM:
    case EV_FALL_FAR:
    case EV_FALL_FATAL:
        if (event == EV_FALL_FATAL) {
            if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
                damage = 101;
            } else {
                damage = max_health + 1.0f;
            }
        } else if (event == EV_FALL_FAR) {
            if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
                damage = 25;
            } else {
                damage = 20;
            }
        } else if (event == EV_FALL_MEDIUM) {
            if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
                damage = 15;
            } else {
                damage = 10;
            }
        } else {
            damage = 5;
        }

        if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
            // Changed in 2.0
            //  Remove a percentage of the health
            damage = damage * (max_health / 100.0);
        }
        if (g_gametype->integer == GT_SINGLE_PLAYER || !DM_FLAG(DF_NO_FALLING)) {
            Damage(this, this, (int)damage, origin, vec_zero, vec_zero, 0, DAMAGE_NO_ARMOR, MOD_FALLING);
        }
        break;
    case EV_TERMINAL_VELOCITY:
        Sound("snd_fall", CHAN_VOICE);
        break;
    case EV_WATER_LEAVE: // foot leaves
        Sound("impact_playerleavewater", CHAN_AUTO);
        break;
    case EV_WATER_UNDER: // head touches
        Sound("impact_playersubmerge", CHAN_AUTO);
        break;
    case EV_WATER_CLEAR: // head leaves
        Sound("snd_gasp", CHAN_LOCAL);
        break;
    }
}

/*
=============
WorldEffects
=============
*/
void Player::WorldEffects(void)
{
    if (deadflag == DEAD_DEAD || getMoveType() == MOVETYPE_NOCLIP) {
        // if we are dead or no-cliping, no world effects
        return;
    }

    //
    // check for on fire
    //
    if (on_fire) {
        if (next_painsound_time < level.time) {
            next_painsound_time = level.time + 4;
            Sound("snd_onfire", CHAN_LOCAL);
        }
    }
}

/*
=============
AddBlend
=============
*/
void Player::AddBlend(float r, float g, float b, float a)
{
    float a2;
    float a3;

    if (a <= 0) {
        return;
    }

    // new total alpha
    a2 = blend[3] + (1 - blend[3]) * a;

    // fraction of color from old
    a3 = blend[3] / a2;

    blend[0] = blend[0] * a3 + r * (1 - a3);
    blend[1] = blend[1] * a3 + g * (1 - a3);
    blend[2] = blend[2] * a3 + b * (1 - a3);
    blend[3] = a2;
}

/*
=============
CalcBlend
=============
*/
void Player::CalcBlend(void)
{
    int    contents;
    Vector vieworg;

    client->ps.stats[STAT_ADDFADE] = 0;
    blend[0] = blend[1] = blend[2] = blend[3] = 0;

    // add for contents
    vieworg = m_vViewPos;

    contents = gi.pointcontents(vieworg, 0);

    if (contents & CONTENTS_SOLID) {
        // Outside of world
        //AddBlend( 0.8, 0.5, 0.0, 0.2 );
    } else if (contents & CONTENTS_LAVA) {
        AddBlend(level.lava_color[0], level.lava_color[1], level.lava_color[2], level.lava_alpha);
    } else if (contents & CONTENTS_WATER) {
        AddBlend(level.water_color[0], level.water_color[1], level.water_color[2], level.water_alpha);
    }

    // add for damage
    if (damage_alpha > 0) {
        AddBlend(damage_blend[0], damage_blend[1], damage_blend[2], damage_alpha);

        // drop the damage value
        damage_alpha -= 0.06f;
        if (damage_alpha < 0) {
            damage_alpha = 0;
        }
        client->ps.blend[0] = blend[0];
        client->ps.blend[1] = blend[1];
        client->ps.blend[2] = blend[2];
        client->ps.blend[3] = blend[3];
    }

    // Do the cinematic fading
    float alpha = 1;

    level.m_fade_time -= level.frametime;

    // Return if we are completely faded in
    if ((level.m_fade_time <= 0) && (level.m_fade_type == fadein)) {
        client->ps.blend[3] = 0 + damage_alpha;
        return;
    }

    // If we are faded out, and another fade out is coming in, then don't bother
    if ((level.m_fade_time_start > 0) && (level.m_fade_type == fadeout)) {
        if (client->ps.blend[3] >= 1) {
            return;
        }
    }

    if (level.m_fade_time_start > 0) {
        alpha = level.m_fade_time / level.m_fade_time_start;
    }

    if (level.m_fade_type == fadeout) {
        alpha = 1.0f - alpha;
    }

    if (alpha < 0) {
        alpha = 0;
    }

    if (alpha > 1) {
        alpha = 1;
    }

    if (level.m_fade_style == additive) {
        client->ps.blend[0]            = level.m_fade_color[0] * level.m_fade_alpha * alpha;
        client->ps.blend[1]            = level.m_fade_color[1] * level.m_fade_alpha * alpha;
        client->ps.blend[2]            = level.m_fade_color[2] * level.m_fade_alpha * alpha;
        client->ps.blend[3]            = level.m_fade_alpha * alpha;
        client->ps.stats[STAT_ADDFADE] = 1;
    } else {
        client->ps.blend[0]            = level.m_fade_color[0];
        client->ps.blend[1]            = level.m_fade_color[1];
        client->ps.blend[2]            = level.m_fade_color[2];
        client->ps.blend[3]            = level.m_fade_alpha * alpha;
        client->ps.stats[STAT_ADDFADE] = 0;
    }
}

/*
===============
P_DamageFeedback

Handles color blends and view kicks
===============
*/

void Player::DamageFeedback(void)
{
    float  realcount;
    float  count;
    vec3_t vDir;
    str    painAnim;
    int    animnum;

    // if we are dead, don't setup any feedback
    // Fixed in OPM
    //  Also clear for spectators
    if (IsDead() || IsSpectator()) {
        damage_count = 0;
        damage_blood = 0;
        damage_alpha = 0;
        VectorClear(damage_angles);
        return;
    }

    if (damage_count) {
        // decay damage_count over time
        damage_count *= 0.8f;
        damage_from *= 0.8f;
        damage_angles *= 0.8f;
        if (damage_count < 0.1f) {
            damage_count = 0;
            damage_from  = Vector(0, 0, 0);
        }
    }

    // total points of damage shot at the player this frame
    if (!damage_blood) {
        // didn't take any damage
        return;
    }

    VectorNormalize2(damage_from, vDir);

    damage_angles.x -=
        DotProduct(vDir, orientation[0]) * damage_blood * g_viewkick_pitch->value * g_viewkick_dmmult->value;
    damage_angles.x = Q_clamp_float(damage_angles.x, -30, 30);

    damage_angles.y -=
        DotProduct(vDir, orientation[1]) * damage_blood * g_viewkick_yaw->value * g_viewkick_dmmult->value;
    damage_angles.y = Q_clamp_float(damage_angles.y, -30, 30);

    damage_angles.z +=
        DotProduct(vDir, orientation[2]) * damage_blood * g_viewkick_roll->value * g_viewkick_dmmult->value;
    damage_angles.z = Q_clamp_float(damage_angles.z, -25, 25);

    damage_count += damage_blood;
    count     = damage_blood;
    realcount = count;
    if (count < 10) {
        // always make a visible effect
        count = 10;
    }

    // the total alpha of the blend is always proportional to count
    if (damage_alpha < 0) {
        damage_alpha = 0;
    }

    damage_alpha += count * 0.001;
    if (damage_alpha < 0.2f) {
        damage_alpha = 0.2f;
    }
    if (damage_alpha > 0.6f) {
        // don't go too saturated
        damage_alpha = 0.6f;
    }

    // the color of the blend will vary based on how much was absorbed
    // by different armors
    damage_blend = vec_zero;
    if (damage_blood) {
        damage_blend += (damage_blood / realcount) * bcolor;
    }

    if (g_target_game >= target_game_e::TG_MOHTA) {
        //
        // Added in 2.0
        //  try to find and play pain animation
        //
        if (getMoveType() == MOVETYPE_PORTABLE_TURRET) {
            // use mg42 pain animation
            painAnim = "mg42_tripod_";
        } else {
            Weapon     *pWeap;
            const char *itemName;
            // try to find an animation

            pWeap = GetActiveWeapon(WEAPON_MAIN);
            if (pWeap) {
                int weapon_class;

                weapon_class = pWeap->GetWeaponClass();
                if (weapon_class & WEAPON_CLASS_PISTOL) {
                    painAnim = "pistol_";
                } else if (weapon_class & WEAPON_CLASS_RIFLE) {
                    painAnim = "rifle_";
                } else if (weapon_class & WEAPON_CLASS_SMG) {
                    // get the animation name from the item name
                    itemName = pWeap->GetItemName();

                    if (!Q_stricmp(itemName, "MP40")) {
                        painAnim = "mp40_";
                    } else if (!Q_stricmp(itemName, "Sten Mark II")) {
                        painAnim = "sten_";
                    } else {
                        painAnim = "smg_";
                    }
                } else if (weapon_class & WEAPON_CLASS_MG) {
                    itemName = pWeap->GetItemName();

                    if (!Q_stricmp(itemName, "StG 44")) {
                        painAnim = "mp44_";
                    } else {
                        painAnim = "mg_";
                    }
                } else if (weapon_class & WEAPON_CLASS_GRENADE) {
                    itemName = pWeap->GetItemName();

                    // 2.30: use landmine animations
                    if (!Q_stricmp(itemName, "Minedetector")) {
                        painAnim = "minedetector_";
                    } else if (!Q_stricmp(itemName, "Minensuchgerat")) {
                        painAnim = "minedetectoraxis_";
                    } else if (!Q_stricmp(itemName, "LandmineAllies")) {
                        painAnim = "mine_";
                    } else if (!Q_stricmp(itemName, "LandmineAxis")) {
                        painAnim = "mine_";
                    } else if (!Q_stricmp(itemName, "LandmineAxis")) {
                        painAnim = "grenade_";
                    }
                } else if (weapon_class & WEAPON_CLASS_HEAVY) {
                    itemName = pWeap->GetItemName();

                    if (!Q_stricmp(itemName, "Shotgun")) {
                        painAnim = "shotgun_";
                    } else {
                        // Defaults to bazooka
                        painAnim = "bazooka_";
                    }
                } else {
                    itemName = pWeap->GetItemName();

                    if (!Q_stricmp(itemName, "Packed MG42 Turret")) {
                        painAnim = "mg42_";
                    } else {
                        // Default animation if not found
                        painAnim = "unarmed_";
                    }
                }
            } else {
                painAnim = "unarmed_";
            }

            // use the animation based on the movement
            if (m_iMovePosFlags & MPF_POSITION_CROUCHING) {
                painAnim += "crouch_";
            } else {
                painAnim += "stand_";
            }
        }

        painAnim += "hit_";

        if (pain_dir == PAIN_REAR || pain_location == HITLOC_TORSO_MID || HITLOC_TORSO_LOWER) {
            painAnim += "back";
        } else {
            switch (pain_location) {
            case HITLOC_HEAD:
            case HITLOC_HELMET:
            case HITLOC_NECK:
                painAnim += "head";
                break;
            case HITLOC_TORSO_UPPER:
            case HITLOC_TORSO_MID:
                painAnim += "uppertorso";
                break;
            case HITLOC_TORSO_LOWER:
            case HITLOC_PELVIS:
                painAnim += "lowertorso";
                break;
            case HITLOC_R_ARM_UPPER:
            case HITLOC_R_ARM_LOWER:
            case HITLOC_R_HAND:
                painAnim += "rarm";
                break;
            case HITLOC_L_ARM_UPPER:
            case HITLOC_L_ARM_LOWER:
            case HITLOC_L_HAND:
                painAnim += "larm";
                break;
            case HITLOC_R_LEG_UPPER:
            case HITLOC_L_LEG_UPPER:
            case HITLOC_R_LEG_LOWER:
            case HITLOC_L_LEG_LOWER:
            case HITLOC_R_FOOT:
            case HITLOC_L_FOOT:
                painAnim += "leg";
                break;
            default:
                painAnim += "uppertorso";
                break;
            }
        }

        animnum = gi.Anim_NumForName(edict->tiki, painAnim.c_str());
        if (animnum == -1) {
            gi.DPrintf("WARNING: Could not find player pain animation '%s'\n", painAnim.c_str());
        } else {
            NewAnim(animnum, EV_Player_AnimLoop_Pain, ANIMSLOT_PAIN);
            RestartAnimSlot(ANIMSLOT_PAIN);
            m_sPainAnim   = painAnim;
            m_fPainBlend  = 1.f;
            animdone_Pain = false;
        }
    }

    //
    // clear totals
    //
    damage_blood = 0;

    //
    // Added in 2.0
    //  Don't show damage when in god mode
    //
    if (flags & FL_GODMODE) {
        damage_count  = 0;
        damage_blood  = 0;
        damage_alpha  = 0;
        damage_angles = vec_zero;
    }
}

void Player::GetPlayerView(Vector *pos, Vector *angle)
{
    if (pos) {
        *pos = origin;
        pos->z += viewheight;
    }

    if (angle) {
        *angle = Vector(client->ps.viewangles);
    }
}

void Player::SetPlayerView(
    Camera *camera, Vector position, float cameraoffset, Vector ang, Vector vel, float camerablend[4], float camerafov
)
{
    VectorCopy(ang, client->ps.viewangles);
    client->ps.viewheight = cameraoffset;

    VectorCopy(position, client->ps.origin);
    VectorCopy(vel, client->ps.velocity);

    /*
    client->ps.blend[ 0 ] = camerablend[ 0 ];
    client->ps.blend[ 1 ] = camerablend[ 1 ];
    client->ps.blend[ 2 ] = camerablend[ 2 ];
    client->ps.blend[ 3 ] = camerablend[ 3 ];
    */

    client->ps.fov = camerafov;

    if (camera) {
        if (camera->IsSubclassOfCamera()) {
            VectorCopy(camera->angles, client->ps.camera_angles);
            VectorCopy(camera->origin, client->ps.camera_origin);

            Vector vOfs = camera->GetPositionOffset();
            VectorCopy(vOfs, client->ps.camera_posofs);

            client->ps.pm_flags |= PMF_CAMERA_VIEW;

            if (camera->ShowQuakes()) {
                client->ps.pm_flags |= PMF_DAMAGE_ANGLES;
            } else {
                client->ps.pm_flags &= ~PMF_DAMAGE_ANGLES;
            }

            //
            // clear out the flags, but preserve the CF_CAMERA_CUT_BIT
            //
            client->ps.camera_flags = client->ps.camera_flags & CF_CAMERA_CUT_BIT;
        } else {
            Vector vVec;

            if (camera->IsSubclassOfPlayer()) {
                Vector  vPos;
                Player *pPlayer = (Player *)camera;

                GetSpectateFollowOrientation(pPlayer, vPos, vVec);

                VectorCopy(vVec, client->ps.camera_angles);
                VectorCopy(vPos, client->ps.camera_origin);

                SetViewAngles(vVec);

                vPos[2] -= viewheight;
                setOrigin(vPos);

                vVec.setXYZ(0, 0, 0);
            } else {
                VectorCopy(ang, client->ps.camera_angles);
                VectorCopy(position, client->ps.camera_angles);

                vVec.setXYZ(0, 0, 0);
            }

            VectorCopy(vVec, client->ps.camera_posofs);
            client->ps.pm_flags |= PMF_CAMERA_VIEW;
            client->ps.camera_flags = client->ps.camera_flags & CF_CAMERA_CUT_BIT;
        }
    } else {
        client->ps.pm_flags &= ~PMF_CAMERA_VIEW;
        //
        // make sure the third person camera is setup correctly.
        //

        if (getMoveType() != MOVETYPE_NOCLIP) {
            qboolean do_cut;
            int      camera_type;

            if (currentState_Torso) {
                camera_type = currentState_Torso->getCameraType();
            } else {
                camera_type = CAMERA_BEHIND;
            }
            if (last_camera_type != camera_type) {
                //
                // clear out the flags, but preserve the CF_CAMERA_CUT_BIT
                //
                client->ps.camera_flags = client->ps.camera_flags & CF_CAMERA_CUT_BIT;
                do_cut                  = qtrue;
                switch (camera_type) {
                case CAMERA_TOPDOWN:
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_offset[PITCH] = -75;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    do_cut = qfalse;
                    break;
                case CAMERA_FRONT:
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    client->ps.camera_offset[YAW]   = 180;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                case CAMERA_SIDE:
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    // randomly invert the YAW
                    if (G_Random(1) > 0.5f) {
                        client->ps.camera_offset[YAW] = -90;
                    } else {
                        client->ps.camera_offset[YAW] = 90;
                    }
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                case CAMERA_SIDE_LEFT:
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    client->ps.camera_offset[YAW]   = 90;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                case CAMERA_SIDE_RIGHT:
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    client->ps.camera_offset[YAW]   = -90;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                case CAMERA_BEHIND_FIXED:
                    do_cut                          = qfalse;
                    client->ps.camera_offset[YAW]   = 0;
                    client->ps.camera_offset[PITCH] = 0;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_ALLOWOFFSET;
                    break;
                case CAMERA_BEHIND_NOPITCH:
                    do_cut = qfalse;
                    client->ps.camera_flags |= CF_CAMERA_ANGLES_IGNORE_PITCH;
                    client->ps.camera_offset[YAW]   = 0;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                case CAMERA_BEHIND:
                    do_cut                          = qfalse;
                    client->ps.camera_offset[YAW]   = 0;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                default:
                    do_cut                          = qfalse;
                    client->ps.camera_offset[YAW]   = 0;
                    client->ps.camera_offset[PITCH] = 0;
                    break;
                }
                last_camera_type = camera_type;
                if (do_cut) {
                    CameraCut();
                }
            }
        } else {
            client->ps.camera_flags = client->ps.camera_flags & CF_CAMERA_CUT_BIT;
        }

        //
        // these are explicitly not cleared so that when the client lerps it still has the last
        // camera position for reference. Additionally this causes no extra hits to the network
        // traffic.
        //
        //VectorClear( client->ps.camera_angles );
        //VectorClear( client->ps.camera_origin );
    }

#define EARTHQUAKE_SCREENSHAKE_PITCH 2
#define EARTHQUAKE_SCREENSHAKE_YAW   2
#define EARTHQUAKE_SCREENSHAKE_ROLL  3

    if (level.earthquake_magnitude != 0.0f) {
        client->ps.damage_angles[PITCH] = G_CRandom() * level.earthquake_magnitude * EARTHQUAKE_SCREENSHAKE_PITCH;
        client->ps.damage_angles[YAW]   = G_CRandom() * level.earthquake_magnitude * EARTHQUAKE_SCREENSHAKE_YAW;
        client->ps.damage_angles[ROLL]  = G_CRandom() * level.earthquake_magnitude * EARTHQUAKE_SCREENSHAKE_ROLL;
    } else if (damage_count) {
        client->ps.damage_angles[PITCH] = damage_angles[PITCH];
        client->ps.damage_angles[YAW]   = damage_angles[YAW];
        client->ps.damage_angles[ROLL]  = damage_angles[ROLL];
    } else {
        VectorClear(client->ps.damage_angles);
    }

    if (m_vViewVariation != vec_zero) {
        for (int i = 0; i < 3; i++) {
            if (m_vViewVariation[i] == 0.0f) {
                continue;
            }

            client->ps.damage_angles[i] += G_CRandom() * m_vViewVariation[i];

            m_vViewVariation[i] = m_vViewVariation[i] - m_vViewVariation[i] * level.frametime * 8.0f;

            if (m_vViewVariation[i] < 0.01f) {
                m_vViewVariation[i] = 0.0f;
            }
        }
    }
}

void Player::SetupView(void)
{
    // if we currently are not in a camera or the camera we are looking through is automatic, evaluate our camera choices

    if (actor_to_watch || actor_camera) {
        Vector   dir;
        Vector   watch_angles;
        float    dist = 0;
        Vector   focal_point;
        Vector   left;
        trace_t  trace;
        qboolean delete_actor_camera = false;
        Vector   camera_mins;
        Vector   camera_maxs;

        if (actor_to_watch) {
            dir  = actor_to_watch->origin - origin;
            dist = dir.length();
        }

        // See if we still want to watch this actor

        if (!actor_to_watch || dist > 150 || actor_to_watch->deadflag) {
            delete_actor_camera = true;
        } else {
            // Create the camera if we don't have one yet

            if (!actor_camera) {
                actor_camera = new Camera();

                if (G_Random() < .5) {
                    actor_camera_right          = true;
                    starting_actor_camera_right = true;
                } else {
                    actor_camera_right          = false;
                    starting_actor_camera_right = false;
                }
            }

            // Setup the new position of the actor camera

            // Go a little above the view height

            actor_camera->origin = origin;
            actor_camera->origin[2] += DEFAULT_VIEWHEIGHT + 10;

            // Find the focal point ( either the actor's watch offset or top of the bounding box)

            if (actor_to_watch->watch_offset != vec_zero) {
                MatrixTransformVector(actor_to_watch->watch_offset, actor_to_watch->orientation, focal_point);
                focal_point += actor_to_watch->origin;
            } else {
                focal_point    = actor_to_watch->origin;
                focal_point[2] = actor_to_watch->maxs[2];
            }

            // Shift the camera back just a little

            dir = focal_point - actor_camera->origin;
            dir.normalize();
            actor_camera->origin -= dir * 15;

            // Shift the camera a little to the left or right

            watch_angles = dir.toAngles();
            watch_angles.AngleVectors(NULL, &left);

            if (actor_camera_right) {
                actor_camera->origin -= left * 15;
            } else {
                actor_camera->origin += left * 15;
            }

            // Make sure this camera position is ok

            camera_mins = "-5 -5 -5";
            camera_maxs = "5 5 5";

            trace = G_Trace(
                actor_camera->origin,
                camera_mins,
                camera_maxs,
                actor_camera->origin,
                actor_camera,
                MASK_DEADSOLID,
                false,
                "SetupView"
            );

            if (trace.startsolid) {
                // Try other side

                if (actor_camera_right == starting_actor_camera_right) {
                    if (actor_camera_right) {
                        actor_camera->origin += left * 30;
                    } else {
                        actor_camera->origin -= left * 30;
                    }

                    actor_camera_right = !actor_camera_right;

                    trace = G_Trace(
                        actor_camera->origin,
                        camera_mins,
                        camera_maxs,
                        actor_camera->origin,
                        actor_camera,
                        MASK_DEADSOLID,
                        false,
                        "SetupView2"
                    );

                    if (trace.startsolid) {
                        // Both spots have failed stop doing actor camera
                        delete_actor_camera = true;
                    }
                } else {
                    // Both spots have failed stop doing actor camera
                    delete_actor_camera = true;
                }
            }

            if (!delete_actor_camera) {
                // Set the camera's position

                actor_camera->setOrigin(actor_camera->origin);

                // Set the camera's angles

                dir          = focal_point - actor_camera->origin;
                watch_angles = dir.toAngles();
                actor_camera->setAngles(watch_angles);

                // Set this as our camera

                SetCamera(actor_camera, .5);
            }
        }

        if (delete_actor_camera) {
            // Get rid of this camera

            actor_to_watch = NULL;

            if (actor_camera) {
                delete actor_camera;
                actor_camera = NULL;
                SetCamera(NULL, .5);
            }
        }
    } else if ((level.automatic_cameras.NumObjects() > 0) && (!camera || camera->IsAutomatic())) {
        int     i;
        float   score, bestScore;
        Camera *cam, *bestCamera;

        bestScore  = 999;
        bestCamera = NULL;
        for (i = 1; i <= level.automatic_cameras.NumObjects(); i++) {
            cam   = level.automatic_cameras.ObjectAt(i);
            score = cam->CalculateScore(this, currentState_Torso->getName());
            // if this is our current camera, scale down the score a bit to favor it.
            if (cam == camera) {
                score *= 0.9f;
            }

            if (score < bestScore) {
                bestScore  = score;
                bestCamera = cam;
            }
        }
        if (bestScore <= 1.0f) {
            // we have a camera to switch to
            if (bestCamera != camera) {
                float time;

                if (camera) {
                    camera->AutomaticStop(this);
                }
                time = bestCamera->AutomaticStart(this);
                SetCamera(bestCamera, time);
            }
        } else {
            // we don't have a camera to switch to
            if (camera) {
                float time;

                time = camera->AutomaticStop(this);
                SetCamera(NULL, time);
            }
        }
    }

    // If there is no camera, use the player's view
    if (!camera) {
        if (g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator() && m_iPlayerSpectating != 0) {
            gentity_t *ent = g_entities + m_iPlayerSpectating - 1;

            if (ent->inuse && ent->entity && ent->entity->deadflag <= DEAD_DYING) {
                Player *m_player = (Player *)ent->entity;
                Vector  vAngles;

                m_player->GetPlayerView(NULL, &vAngles);

                SetPlayerView(
                    (Camera *)m_player,
                    m_player->origin,
                    m_player->viewheight,
                    vAngles,
                    m_player->velocity,
                    blend,
                    m_player->fov
                );
            } else {
                SetPlayerView(NULL, origin, viewheight, v_angle, velocity, blend, fov);
            }
        } else {
            SetPlayerView(NULL, origin, viewheight, v_angle, velocity, blend, fov);
        }
    } else {
        SetPlayerView(camera, origin, viewheight, v_angle, velocity, blend, camera->Fov());
    }
}

Vector Player::GetAngleToTarget(Entity *ent, str tag, float yawclamp, float pitchclamp, Vector baseangles)
{
    assert(ent);

    if (ent) {
        Vector        delta, angs;
        orientation_t tag_or;

        int tagnum = gi.Tag_NumForName(edict->tiki, tag.c_str());

        if (tagnum < 0) {
            return Vector(0, 0, 0);
        }

        GetTagPositionAndOrientation(tagnum, &tag_or);

        delta = ent->centroid - tag_or.origin;
        delta.normalize();

        angs = delta.toAngles();

        AnglesSubtract(angs, baseangles, angs);

        angs[PITCH] = AngleNormalize180(angs[PITCH]);
        angs[YAW]   = AngleNormalize180(angs[YAW]);

        if (angs[PITCH] > pitchclamp) {
            angs[PITCH] = pitchclamp;
        } else if (angs[PITCH] < -pitchclamp) {
            angs[PITCH] = -pitchclamp;
        }

        if (angs[YAW] > yawclamp) {
            angs[YAW] = yawclamp;
        } else if (angs[YAW] < -yawclamp) {
            angs[YAW] = -yawclamp;
        }

        return angs;
    } else {
        return Vector(0, 0, 0);
    }
}

void Player::DebugWeaponTags(int controller_tag, Weapon *weapon, str weapon_tagname)
{
    int           i;
    orientation_t bone_or, tag_weapon_or, barrel_or, final_barrel_or;

    GetTagPositionAndOrientation(edict->s.bone_tag[controller_tag], &bone_or);
    //G_DrawCoordSystem( Vector( bone_or.origin ), Vector( bone_or.axis[0] ), Vector( bone_or.axis[1] ), Vector( bone_or.axis[2] ), 20 );

    GetTagPositionAndOrientation(gi.Tag_NumForName(edict->tiki, weapon_tagname), &tag_weapon_or);
    //G_DrawCoordSystem( Vector( tag_weapon_or.origin ), Vector( tag_weapon_or.axis[0] ), Vector( tag_weapon_or.axis[1] ), Vector( tag_weapon_or.axis[2] ), 40 );

    weapon->GetRawTag("tag_barrel", &barrel_or);
    VectorCopy(tag_weapon_or.origin, final_barrel_or.origin);

    for (i = 0; i < 3; i++) {
        VectorMA(final_barrel_or.origin, barrel_or.origin[i], tag_weapon_or.axis[i], final_barrel_or.origin);
    }

    MatrixMultiply(barrel_or.axis, tag_weapon_or.axis, final_barrel_or.axis);
    //G_DrawCoordSystem( Vector( final_barrel_or.origin ), Vector( final_barrel_or.axis[0] ), Vector( final_barrel_or.axis[1] ), Vector( final_barrel_or.axis[2] ), 80 );

#if 0
   if ( g_crosshair->integer )
      {
      trace_t trace;
      Vector  start,end,ang,dir,delta;
      vec3_t  mat[3];

      AnglesToAxis( v_angle, mat );

      dir   = mat[0];
      start = final_barrel_or.origin;
      end   = start + ( dir *  MAX_MAP_BOUNDS ); 

      G_DrawCoordSystem( start, Vector( mat[0] ), Vector( mat[1] ), Vector( mat[2] ), 80 );
      
      trace = G_Trace( start, vec_zero, vec_zero, end, this, MASK_PROJECTILE|MASK_WATER, qfalse, "Crosshair" );
      crosshair->setOrigin( trace.endpos );

      delta = trace.endpos - start;
      float length = delta.length();
      float scale  = g_crosshair_maxscale->value * length / MAX_MAP_BOUNDS;
      
      if ( scale < 1 )
         scale = 1;

      crosshair->setScale( scale );

      if ( trace.ent )
         {
         vectoangles( trace.plane.normal, ang );
         }
      else
         {
         vectoangles( dir, ang );
         }

      crosshair->setAngles( ang );
      }
#endif
}

void Player::AcquireTarget(void) {}

void Player::RemoveTarget(Entity *ent_to_remove) {}

void Player::AutoAim(void) {}

/*
===============
PlayerAngles
===============
*/
void Player::PlayerAngles(void)
{
    if (getMoveType() == MOVETYPE_PORTABLE_TURRET) {
        PortableTurret *portableTurret = static_cast<PortableTurret *>(m_pTurret.Pointer());
        angles[0]                      = portableTurret->GetGroundPitch();
        angles[1]                      = portableTurret->GetStartYaw();
    }

    PmoveAdjustAngleSettings(v_angle, angles, &client->ps, &edict->s);

    SetViewAngles(v_angle);
    setAngles(angles);
}

void Player::FinishMove(void)
{
    //
    // If the origin or velocity have changed since ClientThink(),
    // update the pmove values.  This will happen when the client
    // is pushed by a bmodel or kicked by an explosion.
    //
    // If it wasn't updated here, the view position would lag a frame
    // behind the body position when pushed -- "sinking into plats",
    //
    if (!(client->ps.pm_flags & PMF_FROZEN) && !(client->ps.pm_flags & PMF_NO_MOVE)) {
        origin.copyTo(client->ps.origin);
        velocity.copyTo(client->ps.velocity);
    }

    // This check is in mohaa but the animation will look bad
    if (!(client->ps.pm_flags & PMF_FROZEN)) {
        PlayerAngles();
        AdjustAnimBlends();
    }

    // burn from lava, etc
    WorldEffects();

    // determine the view offsets
    DamageFeedback();
    CalcBlend();

    if (g_gametype->integer != GT_SINGLE_PLAYER && g_smoothClients->integer) {
        VectorCopy(client->ps.velocity, edict->s.pos.trDelta);
        edict->s.pos.trTime = client->ps.commandTime;
    } else {
        VectorClear(edict->s.pos.trDelta);
        edict->s.pos.trTime = 0;
    }
}

void Player::CopyStats(Player *player)
{
    gentity_t *ent;
    int        i;

    origin = player->origin;
    SetViewAngles(player->GetViewAngles());

    client->ps.bobCycle = player->client->ps.bobCycle;

    client->ps.pm_flags |=
        player->client->ps.pm_flags & (PMF_DUCKED | PMF_VIEW_DUCK_RUN | PMF_VIEW_JUMP_START | PMF_VIEW_PRONE);

    memcpy(&client->ps.stats, &player->client->ps.stats, sizeof(client->ps.stats));
    memcpy(&client->ps.activeItems, &player->client->ps.activeItems, sizeof(client->ps.activeItems));
    memcpy(&client->ps.ammo_name_index, &player->client->ps.ammo_name_index, sizeof(client->ps.ammo_name_index));
    memcpy(&client->ps.ammo_amount, &player->client->ps.ammo_amount, sizeof(client->ps.ammo_amount));
    memcpy(&client->ps.max_ammo_amount, &player->client->ps.max_ammo_amount, sizeof(client->ps.max_ammo_amount));

    VectorCopy(player->client->ps.origin, client->ps.origin);
    VectorCopy(player->client->ps.velocity, client->ps.velocity);

    client->ps.iViewModelAnim        = player->client->ps.iViewModelAnim;
    client->ps.iViewModelAnimChanged = player->client->ps.iViewModelAnimChanged;

    client->ps.gravity = player->client->ps.gravity;
    client->ps.speed   = player->client->ps.speed;

    // copy angles
    memcpy(&client->ps.delta_angles, &player->client->ps.delta_angles, sizeof(client->ps.delta_angles));

    memcpy(&client->ps.blend, &player->client->ps.blend, sizeof(client->ps.blend));
    memcpy(&client->ps.damage_angles, &player->client->ps.damage_angles, sizeof(client->ps.damage_angles));
    memcpy(&client->ps.viewangles, &player->client->ps.viewangles, sizeof(client->ps.delta_angles));

    // copy camera stuff
    //memcpy( &client->ps.camera_origin, &player->client->ps.camera_origin, sizeof( client->ps.camera_origin ) );
    //memcpy( &client->ps.camera_angles, &player->client->ps.camera_angles, sizeof( client->ps.camera_angles ) );
    //memcpy( &client->ps.camera_offset, &player->client->ps.camera_offset, sizeof( client->ps.camera_offset ) );
    //memcpy( &client->ps.camera_posofs, &player->client->ps.camera_posofs, sizeof( client->ps.camera_posofs ) );
    //client->ps.camera_time = player->client->ps.camera_time;
    //client->ps.camera_flags = player->client->ps.camera_flags;

    client->ps.fLeanAngle = player->client->ps.fLeanAngle;
    client->ps.fov        = player->client->ps.fov;

    client->ps.viewheight      = player->client->ps.viewheight;
    client->ps.walking         = player->client->ps.walking;
    client->ps.groundPlane     = player->client->ps.groundPlane;
    client->ps.groundEntityNum = player->client->ps.groundEntityNum;
    memcpy(&client->ps.groundTrace, &player->client->ps.groundTrace, sizeof(trace_t));

    edict->s.eFlags &= ~EF_UNARMED;
    edict->r.svFlags &= ~SVF_NOCLIENT;
    edict->s.renderfx &= ~RF_DONTDRAW;

    player->edict->r.svFlags |= SVF_NOTSINGLECLIENT;
    player->edict->r.singleClient = client->ps.clientNum;

    edict->r.svFlags |= SVF_SINGLECLIENT;
    edict->r.singleClient = client->ps.clientNum;

    client->ps.pm_flags |= PMF_FROZEN | PMF_NO_MOVE | PMF_NO_PREDICTION;

    memcpy(&edict->s.frameInfo, &player->edict->s.frameInfo, sizeof(edict->s.frameInfo));

    DetachAllChildren(NULL);

    for (i = 0; i < MAX_MODEL_CHILDREN; i++) {
        Entity *dest;

        if (player->children[i] == ENTITYNUM_NONE) {
            continue;
        }

        ent = g_entities + player->children[i];

        if (!ent->inuse || !ent->entity) {
            continue;
        }

        dest = new Entity;

        CloneEntity(dest, ent->entity);

        dest->edict->s.modelindex   = ent->entity->edict->s.modelindex;
        dest->edict->tiki           = ent->entity->edict->tiki;
        dest->edict->s.actionWeight = ent->entity->edict->s.actionWeight;
        memcpy(&dest->edict->s.frameInfo, &ent->entity->edict->s.frameInfo, sizeof(dest->edict->s.frameInfo));
        dest->CancelPendingEvents();
        dest->attach(entnum, ent->entity->edict->s.tag_num);

        dest->PostEvent(EV_DetachAllChildren, level.frametime);
    }
}

void Player::UpdateStats(void)
{
    int    i, count;
    Vector vObjectiveLocation;
    float  healthfrac;
    float  healfrac;

    //
    // Health
    //

    if (g_spectatefollow_firstperson->integer && IsSpectator() && m_iPlayerSpectating != 0) {
        //
        // Added in OPM
        //  First-person spectate
        //
        gentity_t *ent = g_entities + (m_iPlayerSpectating - 1);

        if (ent->inuse && ent->entity && ent->entity->deadflag <= DEAD_DYING) {
            CopyStats((Player *)ent->entity);
            return;
        }
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        client->ps.stats[STAT_TEAM]              = TEAM_ALLIES;
        client->ps.stats[STAT_KILLS]             = 0;
        client->ps.stats[STAT_DEATHS]            = 0;
        client->ps.stats[STAT_HIGHEST_SCORE]     = 0;
        client->ps.stats[STAT_ATTACKERCLIENT]    = -1;
        client->ps.stats[STAT_INFOCLIENT]        = -1;
        client->ps.stats[STAT_INFOCLIENT_HEALTH] = 0;

        vObjectiveLocation = level.m_vObjectiveLocation;
    } else {
        client->ps.stats[STAT_TEAM] = dm_team;

        if (g_gametype->integer >= GT_TEAM && current_team != NULL) {
            client->ps.stats[STAT_KILLS]  = current_team->m_teamwins;
            client->ps.stats[STAT_DEATHS] = current_team->m_iDeaths;
        } else {
            client->ps.stats[STAT_KILLS]  = num_kills;
            client->ps.stats[STAT_DEATHS] = num_deaths;
        }

        if (g_gametype->integer < GT_TEAM) {
            gentity_t *ent;
            int        i;
            int        bestKills = -9999;

            // Get the best player
            for (i = 0, ent = g_entities; i < game.maxclients; i++, ent++) {
                if (!ent->inuse || !ent->client || !ent->entity) {
                    continue;
                }

                Player *p = (Player *)ent->entity;
                if (p->GetNumKills() > bestKills) {
                    bestKills = p->GetNumKills();
                }
            }

            client->ps.stats[STAT_HIGHEST_SCORE] = bestKills;
        } else {
            if (dmManager.GetTeamAxis()->m_teamwins > dmManager.GetTeamAllies()->m_teamwins) {
                client->ps.stats[STAT_HIGHEST_SCORE] = dmManager.GetTeamAxis()->m_teamwins;
            } else {
                client->ps.stats[STAT_HIGHEST_SCORE] = dmManager.GetTeamAllies()->m_teamwins;
            }
        }

        if (!pAttackerDistPointer) {
            client->ps.stats[STAT_ATTACKERCLIENT] = -1;
        } else if (fAttackerDispTime <= level.time && deadflag == DEAD_NO) {
            pAttackerDistPointer                  = NULL;
            client->ps.stats[STAT_ATTACKERCLIENT] = -1;
        } else {
            client->ps.stats[STAT_ATTACKERCLIENT] = pAttackerDistPointer->edict - g_entities;
        }

        client->ps.stats[STAT_INFOCLIENT]        = -1;
        client->ps.stats[STAT_INFOCLIENT_HEALTH] = 0;

        if (IsSpectator() || g_gametype->integer >= GT_TEAM) {
            if (m_iPlayerSpectating && IsSpectator()) {
                gentity_t *ent = g_entities + (m_iPlayerSpectating - 1);

                if (ent->inuse && ent->entity && deadflag < DEAD_DEAD) {
                    m_iInfoClient       = ent - g_entities;
                    m_iInfoClientHealth = ent->entity->health;
                    m_fInfoClientTime   = level.time;

                    float percent = ent->entity->health / ent->entity->max_health * 100.0f;

                    if (percent > 0.0f && percent < 1.0f) {
                        percent = 1.0f;
                    }

                    client->ps.stats[STAT_INFOCLIENT_HEALTH] = percent;
                }
            } else {
                Vector  vForward;
                trace_t trace;

                AngleVectors(m_vViewAng, vForward, NULL, NULL);

                Vector vEnd = m_vViewPos + vForward * 2048.0f;

                trace = G_Trace(m_vViewPos, vec_zero, vec_zero, vEnd, this, MASK_BEAM, qfalse, "infoclientcheck");

                if (trace.ent && trace.ent->entity->IsSubclassOfPlayer() && !(trace.ent->r.svFlags & SVF_NOCLIENT)) {
                    Player *p = static_cast<Player *>(trace.ent->entity);

                    if (IsSpectator() || p->GetTeam() == GetTeam()) {
                        m_iInfoClient       = trace.ent - g_entities;
                        m_iInfoClientHealth = p->health;
                        m_fInfoClientTime   = level.time;

                        float percent = trace.ent->entity->health / trace.ent->entity->max_health * 100.0f;

                        if (percent > 0.0f && percent < 1.0f) {
                            percent = 1.0f;
                        }

                        client->ps.stats[STAT_INFOCLIENT_HEALTH] = percent;
                    }
                }
            }

            if (m_iInfoClient != -1) {
                if (level.time <= m_fInfoClientTime + 1.5f) {
                    client->ps.stats[STAT_INFOCLIENT]        = m_iInfoClient;
                    client->ps.stats[STAT_INFOCLIENT_HEALTH] = m_iInfoClientHealth;
                } else {
                    m_iInfoClient = -1;
                }
            }
        }

        if (g_gametype->integer >= GT_TOW || level.m_bForceTeamObjectiveLocation) {
            if (GetTeam() == TEAM_AXIS) {
                vObjectiveLocation = level.m_vAxisObjectiveLocation;
            } else if (GetTeam() == TEAM_ALLIES) {
                vObjectiveLocation = level.m_vAlliedObjectiveLocation;
            }
        } else {
            vObjectiveLocation = level.m_vObjectiveLocation;
        }

        if (g_protocol < protocol_e::PROTOCOL_MOHTA_MIN && vObjectiveLocation == vec_zero) {
            //
            // try to use the nearest teammate instead.
            // the reason is that mohaa 1.11 and below doesn't have a radar
            // for teammates
            //
            if (g_gametype->integer > GT_FFA && !IsDead() && !IsSpectator()) {
                gentity_t *ent;
                int        i;
                Player    *p;
                float      fNearest = 9999.0f;
                float      fLength;

                // match the compass direction to the nearest player
                for (i = 0, ent = g_entities; i < game.maxclients; i++, ent++) {
                    if (!ent->inuse || !ent->client || !ent->entity || ent->entity == this) {
                        continue;
                    }

                    p = (Player *)ent->entity;
                    if (p->IsDead() || p->IsSpectator() || p->dm_team != dm_team) {
                        continue;
                    }

                    fLength = (p->centroid - centroid).length();

                    if (fLength < fNearest) {
                        fNearest           = fLength;
                        vObjectiveLocation = p->centroid;
                    }
                }
            }
        }
    }

    if (m_pVehicle && !m_pTurret) {
        client->ps.stats[STAT_VEHICLE_HEALTH]     = m_pVehicle->health;
        client->ps.stats[STAT_VEHICLE_MAX_HEALTH] = m_pVehicle->max_health;
    }

    //
    // Health fraction
    //
    healthfrac = (health / max_health * 100.0f);

    if (m_pVehicle && !m_pTurret) {
        if (!m_pVehicle->isSubclassOf(FixedTurret)) {
            healthfrac = (m_pVehicle->health / m_pVehicle->max_health * 100.f);
        }
    }

    if (healthfrac < 1 && healthfrac > 0) {
        healthfrac = 1;
    }
    if (healthfrac < 0) {
        healthfrac = 0;
    }

    client->ps.stats[STAT_HEALTH] = healthfrac;

    //
    // Healing
    //
    if (m_fHealRate && (!m_pVehicle || m_pTurret || m_pVehicle->isSubclassOf(FixedTurret))) {
        healfrac = (health + m_fHealRate) / max_health * 100.f;
    } else {
        healfrac = 0;
    }
    if (healfrac < 1 && healfrac > 0) {
        healfrac = 1;
    }
    if (healfrac < 0) {
        healfrac = 0;
    }

    client->ps.stats[STAT_NEXTHEALTH] = healfrac;
    client->ps.stats[STAT_MAXHEALTH]  = 100;

    Weapon *activeweap = GetActiveWeapon(WEAPON_MAIN);

    client->ps.stats[STAT_WEAPONS]         = 0;
    client->ps.stats[STAT_EQUIPPED_WEAPON] = 0;
    client->ps.stats[STAT_AMMO]            = 0;
    client->ps.stats[STAT_MAXAMMO]         = 0;
    client->ps.stats[STAT_CLIPAMMO]        = 0;
    client->ps.stats[STAT_MAXCLIPAMMO]     = 0;

    client->ps.activeItems[ITEM_AMMO]   = -1;
    client->ps.activeItems[ITEM_WEAPON] = -1;
    client->ps.activeItems[2]           = -1;
    client->ps.activeItems[3]           = -1;
    client->ps.activeItems[4]           = -1;
    client->ps.activeItems[5]           = -1;

    if (m_pTurret) {
        client->ps.activeItems[ITEM_WEAPON] = m_pTurret->getIndex();
        if (getMoveType() == MOVETYPE_PORTABLE_TURRET || getMoveType() == MOVETYPE_TURRET) {
            // Use the turret's ammo
            client->ps.stats[STAT_CLIPAMMO]    = m_pTurret->ammo_in_clip[FIRE_PRIMARY];
            client->ps.stats[STAT_MAXCLIPAMMO] = m_pTurret->ammo_clip_size[FIRE_PRIMARY];
        }
    } else if (activeweap) {
        if (activeweap->m_bSecondaryAmmoInHud) {
            client->ps.stats[STAT_AMMO]           = AmmoCount(activeweap->GetAmmoType(FIRE_SECONDARY));
            client->ps.stats[STAT_MAXAMMO]        = MaxAmmoCount(activeweap->GetAmmoType(FIRE_SECONDARY));
            client->ps.stats[STAT_SECONDARY_AMMO] = AmmoCount(activeweap->GetAmmoType(FIRE_PRIMARY));
        } else {
            client->ps.stats[STAT_AMMO]    = AmmoCount(activeweap->GetAmmoType(FIRE_PRIMARY));
            client->ps.stats[STAT_MAXAMMO] = MaxAmmoCount(activeweap->GetAmmoType(FIRE_PRIMARY));
        }

        client->ps.stats[STAT_CLIPAMMO]    = activeweap->ClipAmmo(FIRE_PRIMARY);
        client->ps.stats[STAT_MAXCLIPAMMO] = activeweap->GetClipSize(FIRE_PRIMARY);

        client->ps.activeItems[ITEM_AMMO] = AmmoIndex(activeweap->GetAmmoType(FIRE_PRIMARY));

        // grenade and rockets must match the number of ammo
        if (client->ps.stats[STAT_MAXCLIPAMMO] == 1) {
            client->ps.stats[STAT_MAXAMMO]++;
            client->ps.stats[STAT_AMMO] += client->ps.stats[STAT_CLIPAMMO];
        }

        if (!activeweap->IsSubclassOfInventoryItem()) {
            client->ps.stats[STAT_EQUIPPED_WEAPON] = activeweap->GetWeaponClass();
        }

        client->ps.activeItems[ITEM_WEAPON] = activeweap->getIndex();
    } else if (m_pVehicle) {
        Entity *pEnt = m_pVehicle->QueryTurretSlotEntity(0);
        if (pEnt && pEnt->IsSubclassOfVehicleTurretGun()) {
            VehicleTurretGun *vt = static_cast<VehicleTurretGun *>(pEnt);

            client->ps.activeItems[ITEM_WEAPON]   = vt->getIndex();
            client->ps.stats[STAT_CLIPAMMO]       = vt->ammo_in_clip[FIRE_PRIMARY];
            client->ps.stats[STAT_MAXCLIPAMMO]    = vt->ammo_clip_size[FIRE_PRIMARY];
            client->ps.stats[STAT_SECONDARY_AMMO] = vt->GetWarmupFraction() * 100.f;
        }
    }


    float paAimFov = 0.0f;
    /* PA FFA ammo HUD: no Weapon entity, feed stats directly */
    if (!activeweap && !m_pTurret && g_gametype->integer != GT_SINGLE_PLAYER
        && PA_IsPacificMap()) {
        PAWeaponState &pw                  = PA_WeapState(entnum);
        PA_InitWeaponAmmo(pw, pw.cur);
        client->ps.stats[STAT_AMMO]        = pw.reserve[pw.cur];
        client->ps.stats[STAT_MAXAMMO]     = 200;
        client->ps.stats[STAT_CLIPAMMO]    = pw.clip[pw.cur];
        client->ps.stats[STAT_MAXCLIPAMMO] = pa_defs[pw.cur].clipsize;
        if (pw.cur == PA_WPN_CORPSMAN_BAG) {
            /* retail hud_ammo_corpsmanbag: sulfa + morphine
               classstat counts on the clip/reserve HUD */
            client->ps.stats[STAT_CLIPAMMO] = pw.sulfa;
            client->ps.stats[STAT_MAXCLIPAMMO] =
                (int)PA_ClassCvar("dm_corpsmanMaxSulfa", 8);
            client->ps.stats[STAT_AMMO] = pw.morphine;
            client->ps.stats[STAT_MAXAMMO] =
                (int)PA_ClassCvar("dm_corpsmanMaxMorphine", 6);
        } else if (pw.cur == PA_WPN_AMMO_ALLIED
                   || pw.cur == PA_WPN_AMMO_AXIS) {
            /* hud_ammo_ammo satchel playerstat ammo = boxes */
            client->ps.stats[STAT_AMMO] =
                pw.clip[pw.cur] + pw.reserve[pw.cur];
            int boxes = (int)PA_ClassCvar("dm_ammoboxes_count_init",
                                          0);
            client->ps.stats[STAT_MAXAMMO] = boxes > 0 ? boxes : 10;
        }
        client->ps.stats[STAT_EQUIPPED_WEAPON] = pw.cur + 1;
        /* dynamic crosshair (ui_crosshair 2): current spread as
           milliradians so cgame can place the arms at the true
           angular offset for its FOV */
        {
            const PAWeaponDef &d = pa_defs[pw.cur];
            float cur = PA_CurrentSpread(pw, d, velocity.length(),
                                         m_iMovePosFlags, level.time);
            client->ps.stats[STAT_PA_SPREAD] =
                d.range > 0 ? (int)(cur * 1000.0f / d.range + 0.5f) : 0;
        }
        /* Third-person body state: skinNum is networked and
           unused for PA players (no .tik body), so pack weapon
           index+1 + stance + reloading + aim/charge + reload
           round count (bg_public.h PA_SKIN_*) for other
           clients' body renderer.  Stance from the movement
           position flags; air wins over crouch/prone. */
        {
            int stance = PA_STANCE_STAND;
            if (m_iMovePosFlags & MPF_POSITION_OFFGROUND) {
                stance = PA_STANCE_AIR;
            } else if (m_iMovePosFlags & MPF_POSITION_PRONE) {
                stance = PA_STANCE_PRONE;
            } else if (m_iMovePosFlags & MPF_POSITION_CROUCHING) {
                stance = PA_STANCE_CROUCH;
            }
            int packed = (pw.cur + 1)
                         | (stance << PA_SKIN_STANCE_SHIFT);
            if (pw.reloadDone) {
                int cnt = pw.reloadNeed;
                if (cnt > 15) cnt = 15;
                packed |= PA_SKIN_RELOADING
                          | (cnt << PA_SKIN_COUNT_SHIFT)
                          | (pw.reloadClipEmpty
                                 ? PA_SKIN_RELOAD_EMPTY : 0);
            }
            if (pw.aiming || pw.chargeStart) {
                packed |= PA_SKIN_AIMCHARGE;
            }
            if (level.time < pw.bashUntil) {
                packed |= PA_SKIN_BASH;
            }
            if (pw.mgIndex >= 0) {
                packed |= PA_SKIN_MG;
                /* MG clip on the HUD bullet stack */
                client->ps.stats[STAT_CLIPAMMO] =
                    pa_mgs[pw.mgIndex].clip;
                client->ps.stats[STAT_MAXCLIPAMMO] =
                    pa_mgs[pw.mgIndex].def.clipsize > 0
                        ? pa_mgs[pw.mgIndex].def.clipsize : 200;
                client->ps.stats[STAT_AMMO] = 0;
            }
            if (IsDead() || deadflag != DEAD_NO) {
                packed &= ~PA_SKIN_COUNT_MASK;
                packed |= (pw.deathVariant & 15)
                          << PA_SKIN_COUNT_SHIFT;
            }
            edict->s.skinNum = packed;
        }
        /* FP viewmodel state for the local client only:
           clip (idle_empty/fire_last/rechamber) and charge
           hold (grenade pull / satchel charge anims) */
        if (PA_IsLocalClient(this)) {
            cvar_t *clipC = gi.Cvar_Get("pa_vm_clip", "0", 0);
            cvar_t *chgC  = gi.Cvar_Get("pa_vm_charge_on", "0", 0);
            clipC->value = (float)pw.clip[pw.cur];
            clipC->integer = pw.clip[pw.cur];
            chgC->value = pw.chargeStart ? 1.0f : 0.0f;
            chgC->integer = pw.chargeStart ? 1 : 0;
        }
        /* ADS: authored aimedfov (45 rifle/60 smg/70 pistol) or
           sniper zoom (30) while +playeraim held; cgame eases
           FOV to it and renderer blends to aim_idle pose.
           STAT_INZOOM is set from m_iInZoomMode below, so the
           PA value is applied after that (see paAimFov). */
        paAimFov = pw.aiming
                       ? (pa_defs[pw.cur].zoomFov > 0
                              ? pa_defs[pw.cur].zoomFov
                              : pa_defs[pw.cur].aimedFov)
                       : 0.0f;
    }

    //
    // set boss health
    //
    client->ps.stats[STAT_BOSSHEALTH] = bosshealth->value * 100.0f;

    if (bosshealth->value * 100.0f > 0 && client->ps.stats[STAT_BOSSHEALTH] == 0) {
        client->ps.stats[STAT_BOSSHEALTH] = 1;
    }

    // Set cinematic stuff

    client->ps.stats[STAT_CINEMATIC] = 0;

    if (level.cinematic) {
        client->ps.stats[STAT_CINEMATIC] = (1 << 0);
    }

    if (actor_camera) {
        client->ps.stats[STAT_CINEMATIC] += (1 << 1);
    }

    count = inventory.NumObjects();

    int iItem = 0;

    for (i = 1; i <= count; i++) {
        int     entnum = inventory.ObjectAt(i);
        Weapon *weapon = (Weapon *)G_GetEntity(entnum);
        int     weapon_class;

        if (weapon->IsSubclassOfWeapon()) {
            if (weapon->IsSubclassOfInventoryItem()) {
                if (iItem > 3) {
                    weapon->SetItemSlot(0);
                } else {
                    client->ps.activeItems[iItem + 2] = weapon->getIndex();
                    weapon->SetItemSlot(WEAPON_CLASS_ITEM1 << iItem);

                    if (activeweap && weapon == activeweap) {
                        client->ps.stats[STAT_EQUIPPED_WEAPON] = WEAPON_CLASS_ITEM1 << iItem;
                    }

                    iItem++;
                }
            } else {
                weapon_class = weapon->GetWeaponClass();

                if (weapon_class & WEAPON_CLASS_GRENADE) {
                    if (weapon->HasAmmo(FIRE_PRIMARY)) {
                        client->ps.stats[STAT_WEAPONS] |= weapon_class;
                    }
                } else {
                    client->ps.stats[STAT_WEAPONS] |= weapon_class;
                }
            }
        }
    }

    // Go through all the player's ammo and send over the names/amounts
    memset(client->ps.ammo_amount, 0, sizeof(client->ps.ammo_amount));
    memset(client->ps.ammo_name_index, 0, sizeof(client->ps.ammo_name_index));
    memset(client->ps.max_ammo_amount, 0, sizeof(client->ps.max_ammo_amount));

    count = ammo_inventory.NumObjects();

    for (i = 1; i <= count; i++) {
        Ammo *ammo = ammo_inventory.ObjectAt(i);

        if (ammo) {
            client->ps.ammo_amount[i - 1]     = ammo->getAmount();
            client->ps.max_ammo_amount[i - 1] = ammo->getMaxAmount();
            client->ps.ammo_name_index[i - 1] = ammo->getIndex();
        }
    }

    if (m_iInZoomMode == -1) {
        client->ps.stats[STAT_INZOOM] = fov;
    } else {
        client->ps.stats[STAT_INZOOM] = 0;
    }
    if (paAimFov > 0) {
        client->ps.stats[STAT_INZOOM] = (int)paAimFov;
    }

    client->ps.stats[STAT_CROSSHAIR] =
        ((!client->ps.stats[STAT_INZOOM] || client->ps.stats[STAT_INZOOM] > 30)
         && (activeweap && !activeweap->IsSubclassOfInventoryItem() && activeweap->GetUseCrosshair()))
        || m_pTurret || (m_pVehicle && m_pVehicle->IsSubclassOfVehicleTank())
        /* PA: no Weapon entity; authored crosshair flag
           per .hag (guns/grenade/satchel 1, axe/sword/
           landmine none, most MG/mortar turrets 0).  Was on for everything alive. */
        || (!activeweap && !m_pTurret && !IsSpectator() && !IsDead()
            && deadflag == DEAD_NO
            && g_gametype->integer != GT_SINGLE_PLAYER
            && PA_IsPacificMap()
            && (PA_WeapState(entnum).mgIndex >= 0
                    ? pa_mgs[PA_WeapState(entnum).mgIndex].def.crosshair
                    : pa_defs[PA_WeapState(entnum).cur].crosshair));

    client->ps.stats[STAT_COMPASSNORTH] = ANGLE2SHORT(world->m_fNorth);

    if (VectorCompare(vObjectiveLocation, vec_zero)) {
        client->ps.stats[STAT_OBJECTIVELEFT]   = 1730;
        client->ps.stats[STAT_OBJECTIVERIGHT]  = 1870;
        client->ps.stats[STAT_OBJECTIVECENTER] = 1800;
    } else {
        Vector vDelta;
        float  yaw;
        float  fOffset;

        vDelta = vObjectiveLocation - centroid;
        yaw    = AngleSubtract(v_angle[1], vDelta.toYaw()) + 180.0f;

        vDelta  = yaw_left * 300.0f + yaw_forward * vDelta.length() + centroid - centroid;
        fOffset = AngleSubtract(vDelta.toYaw(), v_angle[1]);
        if (fOffset < 0.0f) {
            fOffset = -fOffset;
        }

        fOffset = 53.0f - fOffset + 7.0f;
        if (fOffset < 7.0f) {
            fOffset = 7.0f;
        }

        client->ps.stats[STAT_OBJECTIVELEFT] = anglemod(yaw - fOffset) * 10.0f;
        if (client->ps.stats[STAT_OBJECTIVELEFT] <= 0) {
            client->ps.stats[STAT_OBJECTIVELEFT] = 1;
        } else if (client->ps.stats[STAT_OBJECTIVELEFT] > 3599) {
            client->ps.stats[STAT_OBJECTIVELEFT] = 3599;
        }

        client->ps.stats[STAT_OBJECTIVERIGHT] = anglemod(yaw + fOffset) * 10.0f;
        if (client->ps.stats[STAT_OBJECTIVERIGHT] <= 0) {
            client->ps.stats[STAT_OBJECTIVERIGHT] = 1;
        } else if (client->ps.stats[STAT_OBJECTIVERIGHT] > 3599) {
            client->ps.stats[STAT_OBJECTIVERIGHT] = 3599;
        }

        client->ps.stats[STAT_OBJECTIVECENTER] = anglemod(yaw) * 10.0f;
        if (client->ps.stats[STAT_OBJECTIVECENTER] <= 0) {
            client->ps.stats[STAT_OBJECTIVECENTER] = 1;
        } else if (client->ps.stats[STAT_OBJECTIVECENTER] > 3599) {
            client->ps.stats[STAT_OBJECTIVECENTER] = 3599;
        }
    }

    client->ps.stats[STAT_DAMAGEDIR] = damage_yaw;
    if (client->ps.stats[STAT_DAMAGEDIR] < 0) {
        client->ps.stats[STAT_DAMAGEDIR] = 0;
    } else if (client->ps.stats[STAT_DAMAGEDIR] > 3600) {
        client->ps.stats[STAT_DAMAGEDIR] = 3600;
    }

    // Do letterbox

    // Check for letterbox fully out
    if ((level.m_letterbox_time <= 0) && (level.m_letterbox_dir == letterbox_in)) {
        client->ps.stats[STAT_LETTERBOX] = level.m_letterbox_fraction * MAX_LETTERBOX_SIZE;
        return;
    } else if ((level.m_letterbox_time <= 0) && (level.m_letterbox_dir == letterbox_out)) {
        client->ps.stats[STAT_LETTERBOX] = 0;
        return;
    }

    float frac;

    level.m_letterbox_time -= level.frametime;

    frac = level.m_letterbox_time / level.m_letterbox_time_start;

    if (frac > 1) {
        frac = 1;
    }
    if (frac < 0) {
        frac = 0;
    }

    if (level.m_letterbox_dir == letterbox_in) {
        frac = 1.0f - frac;
    }

    client->ps.stats[STAT_LETTERBOX] = (frac * level.m_letterbox_fraction) * MAX_LETTERBOX_SIZE;
}

void Player::UpdateMusic(void)
{
    if (music_forced) {
        client->ps.current_music_mood  = music_current_mood;
        client->ps.fallback_music_mood = music_fallback_mood;
    }

    // Copy music volume and fade time to player state
    client->ps.music_volume           = music_current_volume;
    client->ps.music_volume_fade_time = music_volume_fade_time;
}

void Player::SetReverb(int type, float level)
{
    reverb_type  = type;
    reverb_level = level;
}

void Player::SetReverb(str type, float level)
{
    reverb_type  = EAXMode_NameToNum(type);
    reverb_level = level;
}

void Player::SetReverb(Event *ev)
{
    if (ev->NumArgs() < 2) {
        return;
    }

    SetReverb(ev->GetInteger(1), ev->GetFloat(2));
}

void Player::UpdateReverb(void)
{
    client->ps.reverb_type  = reverb_type;
    client->ps.reverb_level = reverb_level;
}

void Player::UpdateMisc(void)
{
    //
    // clear out the level exit flag
    //
    client->ps.pm_flags &= ~PMF_LEVELEXIT;

    //
    // see if our camera is the level exit camera
    //
    if (camera && camera->IsLevelExit()) {
        client->ps.pm_flags |= PMF_LEVELEXIT;
    } else if (level.near_exit) {
        client->ps.pm_flags |= PMF_LEVELEXIT;
    }

    //
    // do anything special for respawns
    //
    if (client->ps.pm_flags & PMF_RESPAWNED) {
        //
        // change music
        //
        if (music_current_mood != mood_success) {
            ChangeMusic("success", "normal", false);
        }
    }
}

/*
=================
EndFrame

Called for each player at the end of the server frame
and right after spawning
=================
*/
void Player::EndFrame(void)
{
    FinishMove();
    UpdateStats();
    UpdateMusic();
    UpdateReverb();
    UpdateMisc();

    if (!g_spectatefollow_firstperson->integer || !IsSpectator() || !m_iPlayerSpectating) {
        SetupView();
    } else {
        gentity_t *ent = g_entities + m_iPlayerSpectating - 1;

        if (!ent->inuse || !ent->entity || ent->entity->deadflag >= DEAD_DEAD) {
            SetupView();
        }
    }
}

void Player::GotKill(Event *ev)
{
    /*
    Entity *victim;
   Entity *inflictor;
   float   damage;
   int     meansofdeath;
   qboolean gibbed;

   if ( deathmatch->integer )
        {
      return;
        }

    victim = ev->GetEntity( 1 );
    damage = ev->GetInteger( 2 );
    inflictor = ev->GetEntity( 3 );
    meansofdeath = ev->GetInteger( 4 );
    gibbed = ev->GetInteger( 5 );
*/
}

void Player::SetPowerupTimer(Event *ev)
{
    Event *event;

    poweruptimer = ev->GetInteger(1);
    poweruptype  = ev->GetInteger(2);
    event        = new Event(EV_Player_UpdatePowerupTimer);
    PostEvent(event, 1);
}

void Player::UpdatePowerupTimer(Event *ev)
{
    poweruptimer -= 1;
    if (poweruptimer > 0) {
        PostEvent(ev, 1);
    } else {
        poweruptype = 0;
    }
}

void Player::ChangeMusic(const char *current, const char *fallback, qboolean force)
{
    int current_mood_num;
    int fallback_mood_num;

    music_forced = force;

    if (current) {
        current_mood_num = MusicMood_NameToNum(current);
        if (current_mood_num < 0) {
            gi.DPrintf("current music mood %s not found", current);
        } else {
            music_current_mood = current_mood_num;
        }
    }

    if (fallback) {
        fallback_mood_num = MusicMood_NameToNum(fallback);
        if (fallback_mood_num < 0) {
            gi.DPrintf("fallback music mood %s not found", fallback);
            fallback = NULL;
        } else {
            music_fallback_mood = fallback_mood_num;
        }
    }
}

void Player::ChangeMusicVolume(float volume, float fade_time)
{
    music_volume_fade_time = fade_time;
    music_saved_volume     = music_current_volume;
    music_current_volume   = volume;
}

void Player::RestoreMusicVolume(float fade_time)
{
    music_volume_fade_time = fade_time;
    music_current_volume   = music_saved_volume;
    music_saved_volume     = -1.0;
}

void Player::addOrigin(Vector org)
{
    setLocalOrigin(localorigin + org);

    animspeed         = org.x * (1.f / level.frametime);
    airspeed          = org.y * (1.f / level.frametime);
    m_vPushVelocity.x = org.z * (1.f / level.frametime);
}

void Player::Jump(Event *ev)
{
    float maxheight;

    if (m_pTurret || m_pVehicle) {
        // Don't jump when inside a vehicle or turret
        return;
    }

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        // Added in 2.0
        //  Don't jump when on top of another sentient
        if (groundentity && groundentity->entity && groundentity->entity->IsSubclassOfSentient()) {
            return;
        }
    }

    maxheight = ev->GetFloat(1);

    if (maxheight > 16) {
        // v^2 = 2ad
        velocity[2] += sqrt(2 * sv_gravity->integer * maxheight);

        if (client->ps.groundEntityNum != ENTITYNUM_NONE) {
            velocity += m_vPushVelocity;
        }

        // make sure the player leaves the ground
        client->ps.walking = qfalse;

        // Added in 2.0
        m_bHasJumped = true;
    }
}

void Player::JumpXY(Event *ev)
{
    float forwardmove;
    float sidemove;
    float distance;
    float time;
    float speed;

    if (m_pTurret || m_pVehicle) {
        // Don't jump when inside a vehicle or turret
        return;
    }

    forwardmove = ev->GetFloat(1);
    sidemove    = ev->GetFloat(2);
    speed       = ev->GetFloat(3);

    velocity = yaw_forward * forwardmove - yaw_left * sidemove;
    distance = velocity.length();
    velocity *= speed / distance;
    time        = distance / speed;
    velocity[2] = sv_gravity->integer * time * 0.5f;

    if (client->ps.groundEntityNum != ENTITYNUM_NONE) {
        velocity += G_GetEntity(client->ps.groundEntityNum)->velocity;
    }

    airspeed = distance;

    // make sure the player leaves the ground
    client->ps.walking = qfalse;
}

void Player::SetViewAngles(Vector newViewangles)
{
    // set the delta angle
    client->ps.delta_angles[0] = ANGLE2SHORT(newViewangles.x - client->cmd_angles[0]);
    client->ps.delta_angles[1] = ANGLE2SHORT(newViewangles.y - client->cmd_angles[1]);
    client->ps.delta_angles[2] = ANGLE2SHORT(newViewangles.z - client->cmd_angles[2]);

    v_angle = newViewangles;
    // Fixed in OPM
    //  Normalize angles to the range (-180, +180)
    //  so interpolation is done properly client-side
    v_angle.EulerNormalize();

    // get the pitch and roll from our leg angles
    newViewangles.x = angles.x;
    newViewangles.z = angles.z;
    AnglesToMat(newViewangles, orientation);
    yaw_forward = orientation[0];
    yaw_left    = orientation[1];
}

void Player::SetTargetViewAngles(Vector angles)
{
    v_angle = angles;
}

void Player::DumpState(Event *ev)
{
    gi.DPrintf(
        "Legs: %s Torso: %s\n", currentState_Legs ? currentState_Legs->getName() : "NULL", currentState_Torso->getName()
    );
}

void Player::ForceTorsoState(Event *ev)
{
    State *ts = statemap_Torso->FindState(ev->GetString(1));
    EvaluateState(ts);
}

void Player::ForceLegsState(Event *ev)
{
    State *ls = statemap_Legs->FindState(ev->GetString(1));
    EvaluateState(NULL, ls);
}

void Player::TouchedUseAnim(Entity *ent)
{
    toucheduseanim = ent;
}

void Player::NextPainTime(Event *ev)
{
    float time = ev->GetFloat(1);

    nextpaintime = level.time + time;

    if (time >= 0.0f) {
        pain          = 0.0f;
        pain_type     = MOD_NONE;
        pain_location = HITLOC_MISS;

        m_pLegsPainCond->clearCheck();
        m_pTorsoPainCond->clearCheck();
    }
}

void Player::EnterVehicle(Event *ev)
{
    Entity *ent;

    ent = ev->GetEntity(1);
    if (ent && ent->IsSubclassOfVehicle()) {
        flags |= FL_PARTIAL_IMMOBILE;
        viewheight = STAND_EYE_HEIGHT;
        velocity   = vec_zero;
        m_pVehicle = (Vehicle *)ent;
        if (m_pVehicle->IsDrivable()) {
            setMoveType(MOVETYPE_VEHICLE);
        } else {
            setMoveType(MOVETYPE_NOCLIP);
        }

        SafeHolster(true);
    }
}

void Player::ExitVehicle(Event *ev)
{
    flags &= ~FL_PARTIAL_IMMOBILE;
    setMoveType(MOVETYPE_WALK);
    m_pVehicle = NULL;

    if (camera) {
        SetCamera(NULL, 0.5f);
        ZoomOff();
    }

    SafeHolster(false);
    takedamage = DAMAGE_YES;
    setSolidType(SOLID_BBOX);
}

void Player::EnterTurret(TurretGun *ent)
{
    flags |= FL_PARTIAL_IMMOBILE;
    viewheight = DEFAULT_VIEWHEIGHT;
    velocity   = vec_zero;
    m_pTurret  = ent;

    if (ent->inheritsFrom(PortableTurret::classinfostatic())) {
        // carryable turret
        setMoveType(MOVETYPE_PORTABLE_TURRET);
        StopPartAnimating(torso);
        SetPartAnim("mg42tripod_aim_straight_straight");
    } else {
        // standard turret
        setMoveType(MOVETYPE_TURRET);
    }

    SafeHolster(true);
}

void Player::EnterTurret(Event *ev)
{
    TurretGun *ent = (TurretGun *)ev->GetEntity(1);

    if (!ent) {
        return;
    }

    if (!ent->inheritsFrom(TurretGun::classinfostatic())) {
        return;
    }

    EnterTurret(ent);
}

void Player::ExitTurret(void)
{
    if (m_pTurret->inheritsFrom(PortableTurret::classinfostatic())) {
        StopPartAnimating(torso);
        SetPartAnim("mg42tripod_aim_straight_straight");
    }

    flags &= ~FL_PARTIAL_IMMOBILE;
    setMoveType(MOVETYPE_WALK);
    m_pTurret = NULL;

    SafeHolster(qfalse);

    new_buttons        = 0;
    server_new_buttons = 0;
}

void Player::ExitTurret(Event *ev)
{
    ExitTurret();
}

void Player::HolsterToggle(Event *ev)
{
    if (deadflag) {
        return;
    }

    if (WeaponsOut()) {
        // fucking compiler bug
        // it won't call the parent's override function
        ((Sentient *)this)->Holster(qtrue);
    } else {
        ((Sentient *)this)->Holster(qfalse);
    }
}

void Player::Holster(Event *ev)
{
    SafeHolster(ev->GetBoolean(1));
}

void Player::WatchActor(Event *ev)
{
    if (camera || currentState_Torso->getCameraType() != CAMERA_BEHIND) {
        return;
    }

    actor_to_watch = (Actor *)ev->GetEntity(1);
}

void Player::StopWatchingActor(Event *ev)
{
    Actor *old_actor;

    old_actor = (Actor *)ev->GetEntity(1);

    if (old_actor == actor_to_watch) {
        actor_to_watch = NULL;
    }
}

void Player::setAngles(Vector ang)
{
    // set the angles normally

    if (bindmaster) {
        ang -= bindmaster->angles;
    }

    Entity::setAngles(ang);
}

painDirection_t Player::Pain_string_to_int(str pain)
{
    if (!pain.icmp(pain, "Front")) {
        return PAIN_FRONT;
    } else if (!pain.icmp(pain, "Left")) {
        return PAIN_LEFT;
    } else if (!pain.icmp(pain, "Right")) {
        return PAIN_RIGHT;
    } else if (!pain.icmp(pain, "Rear")) {
        return PAIN_REAR;
    } else {
        return PAIN_NONE;
    }
}

void Player::ArchivePersistantData(Archiver& arc)
{
    str model_name;
    str name;

    Sentient::ArchivePersistantData(arc);

    model_name = g_playermodel->string;

    arc.ArchiveString(&model_name);

    if (arc.Loading()) {
        // set the cvar
        gi.cvar_set("g_playermodel", model_name.c_str());

        setModel("models/player/" + model_name + ".tik");
    }

    if (arc.Saving()) {
        if (holsteredWeapon) {
            name = holsteredWeapon->getName();
        } else {
            name = "none";
        }
    }

    arc.ArchiveString(&name);
    if (arc.Loading() && name != "none") {
        holsteredWeapon = (Weapon *)FindItem(name);
    }

    UpdateWeapons();

    // Force a re-evaluation of the player's state
    LoadStateTable();
}

void Player::VelocityModified(void) {}

int Player::GetKnockback(int original_knockback, qboolean blocked)
{
    int new_knockback;

    new_knockback = original_knockback - 50;

    // See if we still have enough knockback to knock the player down
    if (new_knockback >= 200 && take_pain) {
        knockdown = true;

        if (blocked) {
            float damage;

            damage = new_knockback / 50;

            if (damage > 10) {
                damage = 10;
            }

            Damage(world, world, damage, origin, vec_zero, vec_zero, 0, DAMAGE_NO_ARMOR, MOD_CRUSH);
        }
    }

    // Make sure knockback is still at least 0

    if (new_knockback < 0) {
        new_knockback = 0;
    }

    return new_knockback;
}

void Player::ResetHaveItem(Event *ev)
{
    str             fullname;
    ScriptVariable *var;

    fullname = str("playeritem_") + ev->GetString(1);

    var = game.vars->GetVariable(fullname.c_str());

    if (var) {
        var->setIntValue(0);
    }
}

void Player::ReceivedItem(Item *item) {}

void Player::RemovedItem(Item *item) {}

void Player::AmmoAmountChanged(Ammo *ammo, int ammo_in_clip)
{
    str             fullname;
    ScriptVariable *var;

    //
    // set our level variables
    //
    fullname = str("playerammo_") + ammo->getName();

    var = level.vars->GetVariable(fullname.c_str());
    if (!var) {
        level.vars->SetVariable(fullname.c_str(), ammo->getAmount() + ammo_in_clip);
    } else {
        var->setIntValue(ammo->getAmount() + ammo_in_clip);
    }
}

void Player::WaitForState(Event *ev)
{
    waitForState = ev->GetString(1);
}

void Player::SetDamageMultiplier(Event *ev)
{
    damage_multiplier = ev->GetFloat(1);
}

void Player::SetTakePain(Event *ev)
{
    take_pain = ev->GetBoolean(1);
}

void Player::Loaded(void)
{
    UpdateWeapons();
}

void Player::PlayerShowModel(Event *ev)
{
    Entity::showModel();
    UpdateWeapons();
}

void Player::showModel(void)
{
    Entity::showModel();
    UpdateWeapons();
}

Vector Player::EyePosition(void)
{
    return m_vViewPos;
}

void Player::ModifyHeight(Event *ev)
{
    str height = ev->GetString(1);

    if (!height.icmp("stand")) {
        viewheight   = DEFAULT_VIEWHEIGHT;
        maxs.z       = MAXS_Z;
        m_bHasJumped = false;
    } else if (!height.icmp("jumpstart")) {
        if (g_protocol < protocol_e::PROTOCOL_MOHTA_MIN) {
            viewheight = JUMP_START_VIEWHEIGHT;
        }
        maxs.z = MAXS_Z;
    } else if (!height.icmp("duck")) {
        viewheight = CROUCH_VIEWHEIGHT;
        maxs.z     = CROUCH_MAXS_Z;
    } else if (!height.icmp("duckrun")) {
        viewheight = CROUCH_RUN_VIEWHEIGHT;
        maxs.z     = CROUCH_RUN_MAXS_Z;
    } else if (!height.icmp("prone")) {
        //
        // Added in OPM
        //  (prone)
        viewheight = PRONE_VIEWHEIGHT;
        maxs.z     = PRONE_MAXS_Z;
    } else {
        gi.Printf("Unknown modheight '%s' defaulting to stand\n", height.c_str());
        viewheight = DEFAULT_VIEWHEIGHT;
        maxs.z     = MAXS_Z;
    }
}

// Specify the view height of the player and the height of his bounding box
void Player::ModifyHeightFloat(Event *ev)
{
    // params
    int   height;
    float max_z;

    height = ev->GetInteger(1);
    max_z  = ev->GetFloat(2);

    viewheight = height;

    if (max_z >= MAXS_Z) {
        max_z = MAXS_Z;
    } else if (max_z >= 74.0 && max_z < MAXS_Z) {
        max_z = CROUCH_MAXS_Z;
    } else if (max_z >= 30.0 && max_z < CROUCH_MAXS_Z) {
        max_z = PRONE_MAXS_Z;
    } else if (max_z <= PRONE_MAXS_Z) {
        max_z = PRONE_MAXS_Z;
    }

    maxs.z = max_z;

    client->ps.pm_flags &= ~(PMF_DUCKED | PMF_VIEW_PRONE | PMF_VIEW_DUCK_RUN | PMF_VIEW_JUMP_START);

    // FIXME...
    /*
    gi.MSG_SetClient(edict - g_entities);

    gi.MSG_StartCGM(CGM_MODHEIGHTFLOAT);
    gi.MSG_WriteLong(height);
    gi.MSG_WriteFloat(max_z);
    gi.MSG_EndCGM();
    */
}

void Player::SetMovePosFlags(Event *ev)
{
    str sParm;

    if (ev->NumArgs() <= 0) {
        Com_Printf("moveposflags command without any parameters\n");
        return;
    }

    sParm = ev->GetString(1);

    if (!sParm.icmp("crouching")) {
        m_iMovePosFlags = MPF_POSITION_CROUCHING;
    } else if (!sParm.icmp("prone")) {
        m_iMovePosFlags = MPF_POSITION_PRONE;
    } else if (!sParm.icmp("offground")) {
        m_iMovePosFlags = MPF_POSITION_OFFGROUND;
    } else {
        m_iMovePosFlags = MPF_POSITION_STANDING;
    }

    if (ev->NumArgs() > 1) {
        sParm = ev->GetString(2);

        if (
            !sParm.icmp("walking") || !sParm.icmp("walking\"") // there is a mistake in WALK_FORWARD
        ) {
            m_iMovePosFlags |= MPF_MOVEMENT_WALKING;
        } else if (!sParm.icmp("running")) {
            m_iMovePosFlags |= MPF_MOVEMENT_RUNNING;
        } else if (!sParm.icmp("falling")) {
            m_iMovePosFlags |= MPF_MOVEMENT_FALLING;
        }
    }
}

void Player::GetPositionForScript(Event *ev)
{
    if (m_iMovePosFlags & MPF_POSITION_CROUCHING) {
        ev->AddConstString(STRING_CROUCHING);
    } else if (m_iMovePosFlags & MPF_POSITION_PRONE) {
        ev->AddConstString(STRING_PRONE);
    } else if (m_iMovePosFlags & MPF_POSITION_OFFGROUND) {
        ev->AddConstString(STRING_OFFGROUND);
    } else {
        ev->AddConstString(STRING_STANDING);
    }
}

void Player::GetMovementForScript(Event *ev)
{
    if (m_iMovePosFlags & MPF_MOVEMENT_WALKING) {
        ev->AddConstString(STRING_WALKING);
    } else if (m_iMovePosFlags & MPF_MOVEMENT_RUNNING) {
        ev->AddConstString(STRING_RUNNING);
    } else if (m_iMovePosFlags & MPF_MOVEMENT_FALLING) {
        ev->AddConstString(STRING_FALLING);
    } else {
        ev->AddConstString(STRING_STANDING);
    }
}

void Player::ToggleZoom(int iZoom)
{
    if (iZoom && m_iInZoomMode == -1) {
        SetFov(selectedfov);
        m_iInZoomMode = 0;
    } else {
        SetFov(iZoom);
        m_iInZoomMode = -1;
    }
}

void Player::ZoomOff(void)
{
    SetFov(selectedfov);
    m_iInZoomMode = 0;
}

void Player::ZoomOffEvent(Event *ev)
{
    ZoomOff();
}

qboolean Player::IsZoomed(void)
{
    return m_iInZoomMode == -1;
}

void Player::SafeZoomed(Event *ev)
{
    if (ev->GetInteger(1)) {
        if (m_iInZoomMode > 0) {
            SetFov(m_iInZoomMode);
            m_iInZoomMode = -1;
        }
    } else {
        if (m_iInZoomMode == -1) {
            m_iInZoomMode = fov;
            SetFov(selectedfov);
        }
    }
}

void Player::AttachToLadder(Event *ev)
{
    Vector      vStart, vEnd, vOffset;
    trace_t     trace;
    FuncLadder *pLadder;

    if (deadflag) {
        return;
    }

    AngleVectors(m_vViewAng, vOffset, NULL, NULL);

    vStart = m_vViewPos - vOffset * 12.0f;
    vEnd   = m_vViewPos + vOffset * 128.0f;

    trace = G_Trace(vStart, vec_zero, vec_zero, vEnd, this, MASK_LADDER, qfalse, "Player::AttachToLadder");

    if (trace.fraction == 1.0f || !trace.ent || !trace.ent->entity || !trace.ent->entity->isSubclassOf(FuncLadder)) {
        return;
    }

    pLadder   = (FuncLadder *)trace.ent->entity;
    m_pLadder = pLadder;

    pLadder->PositionOnLadder(this);

    SetViewAngles(Vector(v_angle[0], angles[1], v_angle[2]));
}

void Player::UnattachFromLadder(Event *ev)
{
    m_pLadder = NULL;
}

void Player::TweakLadderPos(Event *ev)
{
    FuncLadder *pLadder = (FuncLadder *)m_pLadder.Pointer();

    if (pLadder) {
        pLadder->AdjustPositionOnLadder(this);
    }
}

void Player::EnsureOverLadder(Event *ev)
{
    FuncLadder *pLadder = (FuncLadder *)m_pLadder.Pointer();

    if (pLadder) {
        pLadder->EnsureOverLadder(this);
    }
}

void Player::EnsureForwardOffLadder(Event *ev)
{
    FuncLadder *pLadder = (FuncLadder *)m_pLadder.Pointer();

    if (pLadder) {
        pLadder->EnsureForwardOffLadder(this);
    }
}

void Player::EventForceLandmineMeasure(Event *ev)
{
    MeasureLandmineDistances();
}

str Player::GetCurrentDMWeaponType() const
{
    return m_sDmPrimary;
}

void Player::Score(Event *ev)
{
    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        // Of course useless in single-player mode
        return;
    }

    dmManager.Score(this);
}

// Was between 2.0 and 2.15
/*
nationality_t GetAlliedType(const char* name)
{
    if (!Q_stricmpn(name, "american", 8)) {
        return NA_AMERICAN;
    } else if (!Q_stricmpn(name, "allied_russian", 14)) {
        return NA_RUSSIAN;
    } else if (!Q_stricmpn(name, "allied_british", 14)) {
        return NA_BRITISH;
    } else if (!Q_stricmpn(name, "allied", 6)) {
        return NA_AMERICAN;
    } else {
        return NA_NONE;
    }
}
*/

// Commented out in OPM. See the other comment below.
/*
nationality_t GetPlayerTeamType(const char *name)
{
    if (!Q_stricmpn(name, "american", 8)) {
        return NA_AMERICAN;
    } else if (!Q_stricmpn(name, "allied_russian", 14)) {
        return NA_RUSSIAN;
    } else if (!Q_stricmpn(name, "allied_british", 14)) {
        return NA_BRITISH;
    } else if (!Q_stricmpn(name, "allied_sas", 10)) {
        return NA_BRITISH;
    } else if (!Q_stricmpn(name, "allied", 6)) {
        return NA_AMERICAN;
    } else if (!Q_stricmpn(name, "german", 6)) {
        return NA_GERMAN;
    } else if (!Q_stricmpn(name, "it", 2)) {
        return NA_ITALIAN;
    } else if (!Q_stricmpn(name, "sc", 2)) {
        return NA_ITALIAN;
    } else {
        return NA_NONE;
    }
}
*/

// Fixed in OPM.
//  This fixes the issue where the player can equip weapons
//  from the other team
nationality_t GetPlayerAxisTeamType(const char *name)
{
    if (G_PADataMounted()) {
        // PA axis side is not the AA German roster.
        return NA_NONE;
    }
    if (g_target_game < target_game_e::TG_MOHTA) {
        // Only american and german are supported on older versions of the game
        return NA_GERMAN;
    }

    if (!Q_stricmpn(name, "german", 6)) {
        return NA_GERMAN;
    }

    if (g_target_game < target_game_e::TG_MOHTT) {
        // Italian skins are supported only in mohaab
        return NA_GERMAN;
    }

    if (!Q_stricmpn(name, "it", 2)) {
        return NA_ITALIAN;
    } else if (!Q_stricmpn(name, "sc", 2)) {
        return NA_ITALIAN;
    }

    // fallback to german
    return NA_GERMAN;
}

nationality_t GetPlayerAlliedTeamType(const char *name)
{
    if (g_target_game < target_game_e::TG_MOHTA) {
        // Only american and german are supported on older versions of the game
        return NA_AMERICAN;
    }

    if (!Q_stricmpn(name, "american", 8)) {
        return NA_AMERICAN;
    } else if (!Q_stricmpn(name, "allied_russian", 14)) {
        return NA_RUSSIAN;
    } else if (!Q_stricmpn(name, "allied_british", 14)) {
        return NA_BRITISH;
    } else if (!Q_stricmpn(name, "allied_sas", 10)) {
        return NA_BRITISH;
    } else if (!Q_stricmpn(name, "allied", 6)) {
        return NA_AMERICAN;
    }

    // fallback to american
    return NA_AMERICAN;
}

void Player::InitDeathmatch(void)
{
    fAttackerDispTime    = 0.0f;
    pAttackerDistPointer = nullptr;
    m_iInfoClient        = -1;
    m_fWeapSelectTime    = level.time - 9.0f;

    if (!g_realismmode->integer) {
        m_fDamageMultipliers[HITLOC_HEAD]        = 2.0f;
        m_fDamageMultipliers[HITLOC_HELMET]      = 2.0f;
        m_fDamageMultipliers[HITLOC_NECK]        = 2.0f;
        m_fDamageMultipliers[HITLOC_TORSO_UPPER] = 1.0f;
        m_fDamageMultipliers[HITLOC_TORSO_MID]   = 0.95f;
        m_fDamageMultipliers[HITLOC_TORSO_LOWER] = 0.90f;
        m_fDamageMultipliers[HITLOC_PELVIS]      = 0.85f;
        m_fDamageMultipliers[HITLOC_R_ARM_UPPER] = 0.80f;
        m_fDamageMultipliers[HITLOC_L_ARM_UPPER] = 0.80f;
        m_fDamageMultipliers[HITLOC_R_LEG_UPPER] = 0.80f;
        m_fDamageMultipliers[HITLOC_L_LEG_UPPER] = 0.80f;
        m_fDamageMultipliers[HITLOC_R_ARM_LOWER] = 0.60f;
        m_fDamageMultipliers[HITLOC_L_ARM_LOWER] = 0.60f;
        m_fDamageMultipliers[HITLOC_R_LEG_LOWER] = 0.60f;
        m_fDamageMultipliers[HITLOC_L_LEG_LOWER] = 0.60f;
        m_fDamageMultipliers[HITLOC_R_HAND]      = 0.50f;
        m_fDamageMultipliers[HITLOC_L_HAND]      = 0.50f;
        m_fDamageMultipliers[HITLOC_R_FOOT]      = 0.50f;
        m_fDamageMultipliers[HITLOC_L_FOOT]      = 0.50f;
    }

    if (current_team) {
        if (AllowTeamRespawn()) {
            EndSpectator();

            if (dmManager.GetMatchStartTime() > 0.0f && !dmManager.AllowRespawn() && g_allowjointime->value > 0.0f
                && (level.time - dmManager.GetMatchStartTime()) > g_allowjointime->value) {
                m_bTempSpectator = true;
            }

            switch (g_gametype->integer) {
            case GT_TEAM_ROUNDS:
            case GT_OBJECTIVE:
            case GT_TOW:
            case GT_LIBERATION:
                if (!m_bTempSpectator) {
                    BeginFight();
                } else {
                    Spectator();
                }
                break;
            default:
                BeginFight();
                break;
            }
        }
    } else {
        if (client->pers.teamnum) {
            SetTeam(client->pers.teamnum);
        } else {
            SetTeam(TEAM_SPECTATOR);
        }
    }

    edict->s.eFlags &= ~(TEAM_ALLIES | TEAM_AXIS);

    if (GetTeam() == TEAM_ALLIES) {
        edict->s.eFlags |= TEAM_ALLIES;
    } else if (GetTeam() == TEAM_AXIS) {
        edict->s.eFlags |= TEAM_AXIS;
    }

    G_SetClientConfigString(edict);

    if (g_gametype->integer >= GT_TEAM_ROUNDS) {
        if (client->pers.round_kills) {
            num_deaths               = client->pers.round_kills;
            client->pers.round_kills = 0;
        }
    }

    ChooseSpawnPoint();
    EquipWeapons();

    if (current_team) {
        current_team->m_bHasSpawnedPlayers = qtrue;
    }
}

bool Player::QueryLandminesAllowed() const
{
    const char *mapname;

    if (g_target_game < target_game_e::TG_MOHTT) {
        return false;
    }

    if (dmflags->integer & DF_WEAPON_NO_LANDMINE) {
        return false;
    }

    if (dmflags->integer & DF_WEAPON_LANDMINE_ALWAYS) {
        return true;
    }

    mapname = level.mapname.c_str();

    if (!Q_stricmpn(mapname, "obj/obj_", 8u)) {
        return false;
    }
    if (!Q_stricmpn(mapname, "dm/mohdm", 8u)) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Bahnhof_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "obj/MP_Ardennes_TOW")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Bazaar_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "obj/MP_Berlin_TOW")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Brest_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "obj/MP_Druckkammern_TOW")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Gewitter_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "obj/MP_Flughafen_TOW")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Holland_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Malta_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Stadt_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Unterseite_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "DM/MP_Verschneit_DM")) {
        return false;
    }
    if (!Q_stricmp(mapname, "lib/mp_ship_lib")) {
        return false;
    }

    return true;
}

void Player::EnsurePlayerHasAllowedWeapons()
{
    int i;

    if (!client) {
        return;
    }

    if (!IsPrimaryWeaponValid()) {
        return;
    }

    for (i = 0; i < 7; i++) {
        if (!Q_stricmp(client->pers.dm_primary, "sniper")) {
            if (!(dmflags->integer & DF_WEAPON_NO_SNIPER)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "rifle", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "rifle")) {
            if (!(dmflags->integer & DF_WEAPON_NO_RIFLE)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "smg", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "smg")) {
            if (!(dmflags->integer & DF_WEAPON_NO_SMG)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "mg", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "mg")) {
            if (!(dmflags->integer & DF_WEAPON_NO_MG)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "shotgun", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "shotgun")) {
            if (!(dmflags->integer & DF_WEAPON_NO_SHOTGUN)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "heavy", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "heavy")) {
            if (!(dmflags->integer & DF_WEAPON_NO_ROCKET)) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "landmine", sizeof(client->pers.dm_primary));
        } else if (!Q_stricmp(client->pers.dm_primary, "landmine")) {
            if (QueryLandminesAllowed()) {
                return;
            }

            Q_strncpyz(client->pers.dm_primary, "sniper", sizeof(client->pers.dm_primary));
        }
    }

    gi.cvar_set("dmflags", va("%i", dmflags->integer & ~DF_WEAPON_NO_RIFLE));
    Com_Printf("No valid weapons -- re-allowing the rifle\n");
    Q_strncpyz(client->pers.dm_primary, "rifle", sizeof(client->pers.dm_primary));
}

void Player::EquipWeapons()
{
    Event *event;

    nationality_t nationality;

    if (IsSpectator()) {
        FreeInventory();
        return;
    }

    if (PA_IsPacificMap() && g_gametype->integer != GT_SINGLE_PLAYER) {
        /* Spawn loadout is the select-flow choice (fresh
           clip/reserve each spawn); FFA auto-join and bots
           have selWeapon set too, everyone else keeps the
           default Garand.  The .tik giveItem path below has
           no PA weapons to give. */
        PAWeaponState &st = PA_WeapState(entnum);
        PA_CancelReload(st, "spawn");
        st.chargeStart = 0;
        if (st.selDone && st.selWeapon >= 0) {
            PA_ApplySelection(entnum, "spawn", (int)GetTeam());
            gi.Printf("PA_Select: %s spawn class=%s weapon=%s team=%i\n",
                      client->pers.netname,
                      st.selClass >= 0 ? pa_classNames[st.selClass] : "infantry",
                      pa_defs[st.selWeapon].name, (int)GetTeam());
        } else {
            /* FFA / no select flow: default side kit */
            PA_GrantKit(st, (int)GetTeam(),
                        st.selClass >= 0 ? st.selClass : 0,
                        GetTeam() == TEAM_AXIS ? 8 : PA_DEFAULT_WEAPON,
                        "spawn-default");
        }
        /* Retail class health (dm_classMaxHealth_*: infantry
           125, corpsman/engineer/ammotech 100) in team modes
           with classes enabled; FFA keeps dm_ffaMaxHealth. */
        if ((g_gametype->integer == GT_TEAM
             || g_gametype->integer == GT_LIBERATION)
            && PA_ClassCvar("dm_combatClassesEnabled", 1) != 0) {
            int cls = st.selClass >= 0 ? st.selClass : 0;
            float mh = PA_ClassCvar(
                va("dm_classMaxHealth_%s", pa_classNames[cls]),
                cls == 0 ? 125 : 100);
            if (mh > 0 && mh != max_health) {
                bool wasFull = health >= max_health;
                max_health = mh;
                health = wasFull ? mh
                         : (health > mh ? mh : health);
                gi.Printf("PA_Class: %s class=%s maxhealth=%.0f "
                          "health=%.0f\n",
                          client->pers.netname, pa_classNames[cls],
                          max_health, health);
            }
        }
        PA_SyncClassVars(this);
        // PA loadout done (or default Garand state stands): the
        // AA .tik giveItem table below has no PA weapons and
        // must not run on a Pacific map.
        return;
    }

    // Fixed in OPM
    //  Old behavior was calling GetPlayerTeamType() regardless of the team
    if (GetTeam() == TEAM_AXIS) {
        nationality = GetPlayerAxisTeamType(client->pers.dm_playergermanmodel);
    } else {
        nationality = GetPlayerAlliedTeamType(client->pers.dm_playermodel);
    }

    event = new Event(EV_Sentient_UseItem);

    if (!m_sDmPrimary.length()) {
        // Set the primary weapon
        m_sDmPrimary = client->pers.dm_primary;
    }

    EnsurePlayerHasAllowedWeapons();

    if (!Q_stricmp(client->pers.dm_primary, "sniper") && !(dmflags->integer & DF_WEAPON_NO_SNIPER)) {
        switch (nationality) {
        case NA_BRITISH:
            if (g_target_game < target_game_e::TG_MOHTT) {
                giveItem("weapons/springfield.tik");
                event->AddString("Springfield '03 Sniper");
            } else {
                giveItem("weapons/Uk_W_L42A1.tik");
                event->AddString("Enfield L42A1");
            }
            break;
        case NA_RUSSIAN:
            if (g_target_game < target_game_e::TG_MOHTA || dmflags->integer & DF_OLD_SNIPER) {
                // Old snipers are forced older versions of the game
                giveItem("weapons/springfield.tik");
                event->AddString("Springfield '03 Sniper");
            } else {
                giveItem("weapons/svt_rifle.tik");
                event->AddString("SVT 40");
            }
            break;
        case NA_GERMAN:
            if (g_target_game < target_game_e::TG_MOHTA
                || dmflags->integer & DF_OLD_SNIPER
                // Added in OPM
                //  This was also a feature of Daven's fixes
                //  Use KAR98 for panzer skins
                || !Q_stricmpn(client->pers.dm_playergermanmodel, "german_panzer", 13)) {
                // Old snipers are forced older versions of the game
                giveItem("weapons/kar98sniper.tik");
                event->AddString("KAR98 - Sniper");
            } else {
                giveItem("weapons/g43.tik");
                event->AddString("G 43");
            }
            break;
        case NA_ITALIAN:
            giveItem("weapons/kar98sniper.tik");
            event->AddString("KAR98 - Sniper");
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/springfield.tik");
            event->AddString("Springfield '03 Sniper");
            break;
        }
    } else if (!Q_stricmp(client->pers.dm_primary, "smg") && !(dmflags->integer & DF_WEAPON_NO_SMG)) {
        switch (nationality) {
        case NA_BRITISH:
            giveItem("weapons/sten.tik");
            event->AddString("Sten Mark II");
            break;
        case NA_RUSSIAN:
            giveItem("weapons/ppsh_smg.tik");
            event->AddString("PPSH SMG");
            break;
        case NA_GERMAN:
            giveItem("weapons/mp40.tik");
            event->AddString("MP40");
            break;
        case NA_ITALIAN:
            giveItem("weapons/it_w_moschetto.tik");
            event->AddString("Moschetto");
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/thompsonsmg.tik");
            event->AddString("Thompson");
            break;
        }
    } else if (!Q_stricmp(client->pers.dm_primary, "mg") && !(dmflags->integer & DF_WEAPON_NO_MG)) {
        switch (nationality) {
        case NA_BRITISH:
            if (g_target_game < target_game_e::TG_MOHTT) {
                giveItem("weapons/bar.tik");
                event->AddString("BAR");
                break;
            } else {
                giveItem("weapons/Uk_W_Vickers.tik");
                event->AddString("Vickers-Berthier");
            }
            break;
        case NA_GERMAN:
            giveItem("weapons/mp44.tik");
            event->AddString("StG 44");
            break;
        case NA_ITALIAN:
            giveItem("weapons/It_W_Breda.tik");
            event->AddString("Breda");
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/bar.tik");
            event->AddString("BAR");
            break;
        }
    } else if (!Q_stricmp(client->pers.dm_primary, "heavy") && !(dmflags->integer & DF_WEAPON_NO_ROCKET)) {
        switch (nationality) {
        case NA_GERMAN:
        case NA_ITALIAN:
            giveItem("weapons/panzerschreck.tik");
            event->AddString("Panzerschreck");
            break;
        case NA_BRITISH:
            if (g_target_game < target_game_e::TG_MOHTT) {
                giveItem("weapons/bazooka.tik");
                event->AddString("Bazooka");
            } else {
                giveItem("weapons/Uk_W_Piat.tik");
                event->AddString("PIAT");
            }
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/bazooka.tik");
            event->AddString("Bazooka");
            break;
        }
    } else if (!Q_stricmp(client->pers.dm_primary, "shotgun") && !(dmflags->integer & DF_WEAPON_NO_SHOTGUN)) {
        switch (nationality) {
        case NA_BRITISH:
            if (g_target_game < target_game_e::TG_MOHTT) {
                giveItem("weapons/shotgun.tik");
                event->AddString("Shotgun");
            } else {
                giveItem("weapons/DeLisle.tik");
                event->AddString("DeLisle");
            }
            break;
        case NA_GERMAN:
            if (g_target_game < target_game_e::TG_MOHTA || dmflags->integer & DF_DISALLOW_KAR98_MORTAR) {
                // Fallback to shotgun
                // The shotgun is forced on older versions of the game
                giveItem("weapons/shotgun.tik");
                event->AddString("Shotgun");
            } else {
                giveItem("weapons/kar98_mortar.tik");
                event->AddString("Gewehrgranate");
            }
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/shotgun.tik");
            event->AddString("Shotgun");
            break;
        }
    } else if (!Q_stricmp(client->pers.dm_primary, "landmine") && QueryLandminesAllowed()) {
        //gi.Cvar_Get("g_rifles_for_sweepers", "0", 0);

        switch (nationality) {
        case NA_BRITISH:
            giveItem("weapons/US_W_Minedetector.tik");
            event->AddString("Minedetector");

            if (g_rifles_for_sweepers->integer) {
                // Give a lite version of the rifle
                giveItem("weapons/enfield_lite.tik");
            } else {
                // Just give some ammo for the pistol
                GiveAmmo("pistol", 12);
            }
            break;
        case NA_RUSSIAN:
            giveItem("weapons/US_W_Minedetector.tik");
            event->AddString("Minedetector");

            if (g_rifles_for_sweepers->integer) {
                // Give a lite version of the rifle
                giveItem("weapons/Mosin_Nagant_Rifle_lite.tik");
            } else {
                // Just give some ammo for the pistol
                GiveAmmo("pistol", 14);
            }
            break;
        case NA_GERMAN:
            giveItem("weapons/Gr_W_Minedetector.tik");
            event->AddString("Minensuchgerat");

            if (g_rifles_for_sweepers->integer) {
                // Give a lite version of the rifle
                giveItem("weapons/kar98_lite.tik");
            } else {
                // Just give some ammo for the pistol
                GiveAmmo("pistol", 16);
            }
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/US_W_Minedetector.tik");
            event->AddString("Minedetector");

            if (g_rifles_for_sweepers->integer) {
                // Give a lite version of the rifle
                giveItem("weapons/m1_garand_lite.tik");
            } else {
                // Just give some ammo for the pistol
                GiveAmmo("pistol", 14);
            }
            break;
        }
    } else if (!(dmflags->integer & DF_WEAPON_NO_RIFLE)) {
        switch (nationality) {
        case NA_BRITISH:
            giveItem("weapons/enfield.tik");
            event->AddString("Lee-Enfield");
            break;
        case NA_RUSSIAN:
            giveItem("weapons/Mosin_Nagant_Rifle.tik");
            event->AddString("Mosin Nagant Rifle");
            break;
        case NA_GERMAN:
            giveItem("weapons/kar98.tik");
            event->AddString("Mauser KAR 98K");
            break;
        case NA_ITALIAN:
            giveItem("weapons/it_w_carcano.tik");
            event->AddString("Carcano");
            break;
        case NA_AMERICAN:
        default:
            giveItem("weapons/m1_garand.tik");
            event->AddString("M1 Garand");
            break;
        }
    }

    if (g_target_game < target_game_e::TG_MOHTA) {
        // Removed in 2.0
        //  Before this version, the player always get binoculars regardless of the weapon.
        //  Since this version, players get binoculars from the primary weapon's startitem.
        giveItem("models/items/binoculars.tik");
    }

    // Make the player switch to the weapon some time after spawning
    PostEvent(event, 0.3f);

    //
    // Pistols and grenades
    //
    switch (nationality) {
    case NA_BRITISH:
        giveItem("weapons/mills_grenade.tik");
        if (g_target_game >= target_game_e::TG_MOHTA) {
            giveItem("weapons/M18_smoke_grenade.tik");
        }
        giveItem("weapons/Webley_Revolver.tik");
        break;
    case NA_RUSSIAN:
        giveItem("weapons/Russian_F1_grenade.tik");
        if (g_target_game >= target_game_e::TG_MOHTA) {
            giveItem("weapons/RDG-1_Smoke_grenade.tik");
        }
        giveItem("weapons/Nagant_revolver.tik");
        break;
    case NA_GERMAN:
        giveItem("weapons/steilhandgranate.tik");
        if (g_target_game >= target_game_e::TG_MOHTA) {
            giveItem("weapons/nebelhandgranate.tik");
        }
        giveItem("weapons/p38.tik");
        break;
    case NA_ITALIAN:
        giveItem("weapons/it_w_bomba.tik");
        if (g_target_game >= target_game_e::TG_MOHTA) {
            giveItem("weapons/it_w_bombabreda.tik");
        }
        giveItem("weapons/it_w_beretta.tik");
        break;
    default:
        giveItem("weapons/m2frag_grenade.tik");
        if (g_target_game >= target_game_e::TG_MOHTA) {
            giveItem("weapons/M18_smoke_grenade.tik");
        }
        giveItem("weapons/colt45.tik");
        break;
    }
}

void Player::EquipWeapons_ver8()
{
    // spectators should not have weapons
    if (IsSpectator()) {
        FreeInventory();
    } else {
        Event *ev = new Event("use");

        if (!Q_stricmp(client->pers.dm_primary, "rifle")) {
            if (dm_team == TEAM_ALLIES) {
                giveItem("models/weapons/m1_garand.tik");
                ev->AddString("models/weapons/m1_garand.tik");
            } else {
                giveItem("models/weapons/kar98.tik");
                ev->AddString("models/weapons/kar98.tik");
            }

            GiveAmmo("rifle", 100);
        } else if (!Q_stricmp(client->pers.dm_primary, "sniper")) {
            if (dm_team == TEAM_ALLIES) {
                giveItem("models/weapons/springfield.tik");
                ev->AddString("models/weapons/springfield.tik");
            } else {
                giveItem("models/weapons/kar98sniper.tik");
                ev->AddString("models/weapons/kar98sniper.tik");
            }
        } else if (!Q_stricmp(client->pers.dm_primary, "smg")) {
            if (dm_team == TEAM_ALLIES) {
                giveItem("models/weapons/thompsonsmg.tik");
                ev->AddString("models/weapons/thompsonsmg.tik");
            } else {
                giveItem("models/weapons/mp40.tik");
                ev->AddString("models/weapons/mp40.tik");
            }
        } else if (!Q_stricmp(client->pers.dm_primary, "mg")) {
            if (dm_team == TEAM_ALLIES) {
                giveItem("models/weapons/bar.tik");
                ev->AddString("models/weapons/bar.tik");
            } else {
                giveItem("models/weapons/mp44.tik");
                ev->AddString("models/weapons/mp44.tik");
            }
        } else if (!Q_stricmp(client->pers.dm_primary, "heavy")) {
            if (dm_team == TEAM_ALLIES) {
                giveItem("models/weapons/bazooka.tik");
                ev->AddString("models/weapons/bazooka.tik");
            } else {
                giveItem("models/weapons/panzerschreck.tik");
                ev->AddString("models/weapons/panzerschreck.tik");
            }
        } else if (!Q_stricmp(client->pers.dm_primary, "shotgun")) {
            giveItem("models/weapons/shotgun.tik");
            ev->AddString("models/weapons/shotgun.tik");
        }

        PostEvent(ev, 0.3f);

        if (dm_team == TEAM_ALLIES) {
            giveItem("models/weapons/colt45.tik");
            giveItem("models/weapons/m2frag_grenade.tik");
        } else {
            giveItem("models/weapons/p38.tik");
            giveItem("models/weapons/steilhandgranate.tik");
        }

        giveItem("models/items/binoculars.tik");
    }
}

void Player::Spectator(void)
{
    if (!IsSpectator()) {
        respawn_time = level.time + 1.0f;
    }

    RemoveFromVehiclesAndTurrets();

    // Added in OPM
    //  Prevent spectators from dying or dropping items
    CancelEventsOfType(EV_Player_DMDeathDrop);
    CancelEventsOfType(EV_Player_Dead);

    m_bSpectator        = !m_bTempSpectator;
    m_iPlayerSpectating = 0;
    takedamage          = DAMAGE_NO;
    deadflag            = DEAD_NO;
    health              = max_health;

    client->ps.feetfalling = 0;
    movecontrol            = MOVECONTROL_USER;
    client->ps.pm_flags |= PMF_SPECTATING;
    // Added in OPM
    //  Remove the dead flag from the entity
    edict->s.eFlags &= ~EF_DEAD;

    // Fixed in OPM
    //  Rebuild the state table instead of switching to STAND.
    //  Switching to a new state involves processing exit commands such as "dead",
    //  which would cause the spectator to die.
    LoadStateTable();
    //EvaluateState(statemap_Torso->FindState("STAND"), statemap_Legs->FindState("STAND"));

    setSolidType(SOLID_NOT);
    setMoveType(MOVETYPE_NOCLIP);

    FreeInventory();

    hideModel();

    SetPlayerSpectateRandom();
}

bool Player::IsValidSpectatePlayer(Player *pPlayer)
{
    if (g_gametype->integer <= GT_FFA) {
        return true;
    }

    if (GetTeam() <= TEAM_FREEFORALL) {
        return true;
    }

    if (g_forceteamspectate->integer) {
        if (!GetDM_Team()->NumLivePlayers()) {
            return true;
        }

        if (pPlayer->GetTeam() == GetTeam()) {
            return true;
        }

        return false;
    }

    return true;
}

void Player::SetPlayerSpectate(bool bNext)
{
    int        i;
    int        dir;
    int        num;
    gentity_t *ent;
    Player    *pPlayer;

    if (bNext) {
        dir = 1;
        num = m_iPlayerSpectating;
    } else {
        dir = -1;
        if (m_iPlayerSpectating) {
            num = m_iPlayerSpectating - 2;
        } else {
            num = game.maxclients - 1;
        }
    }

    for (i = num; i < game.maxclients && i >= 0; i += dir) {
        ent = &g_entities[i];
        if (!ent->inuse || !ent->entity) {
            continue;
        }

        pPlayer = (Player *)ent->entity;

        if (!pPlayer->IsDead() && !pPlayer->IsSpectator() && IsValidSpectatePlayer(pPlayer)) {
            m_iPlayerSpectating = i + 1;
            client->ps.camera_flags &= ~CF_CAMERA_CUT_BIT;
            client->ps.camera_flags |= (client->ps.camera_flags & CF_CAMERA_CUT_BIT) ^ CF_CAMERA_CUT_BIT;
            return;
        }
    }

    if (m_iPlayerSpectating) {
        m_iPlayerSpectating = 0;
        SetPlayerSpectate(bNext);
    }
}

void Player::SetPlayerSpectateRandom(void)
{
    Player *pPlayer;
    int     i;
    int     numvalid;
    int     iRandom;

    numvalid = 0;

    for (i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];
        if (!ent->inuse || !ent->entity) {
            continue;
        }

        pPlayer = static_cast<Player *>(ent->entity);
        if (!pPlayer->IsDead() && !pPlayer->IsSpectator() && IsValidSpectatePlayer(pPlayer)) {
            numvalid++;
        }
    }

    if (!numvalid) {
        // There is no valid player to spectate

        // Added in OPM.
        //  Clear the player spectating value
        m_iPlayerSpectating = 0;
        return;
    }

    iRandom = (int)(random() * numvalid);

    for (i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];
        if (!ent->inuse || !ent->entity) {
            continue;
        }

        pPlayer = static_cast<Player *>(ent->entity);
        if (!pPlayer->IsDead() && !pPlayer->IsSpectator() && IsValidSpectatePlayer(pPlayer)) {
            if (!iRandom) {
                m_iPlayerSpectating = i + 1;

                client->ps.camera_flags &= ~CF_CAMERA_CUT_BIT;
                client->ps.camera_flags |= (client->ps.camera_flags & CF_CAMERA_CUT_BIT) ^ CF_CAMERA_CUT_BIT;
                break;
            }

            iRandom--;
        }
    }
}

void Player::GetSpectateFollowOrientation(Player *pPlayer, Vector& vPos, Vector& vAng)
{
    Vector  forward, right, up;
    Vector  vCamOfs;
    Vector  start;
    trace_t trace;

    if (!g_spectatefollow_firstperson->integer) {
        // spectating a player
        vAng = pPlayer->GetVAngles();

        AngleVectors(vAng, forward, right, up);

        vCamOfs = pPlayer->origin;
        vCamOfs[2] += pPlayer->viewheight;

        vCamOfs += forward * g_spectatefollow_forward->value;
        vCamOfs += right * g_spectatefollow_right->value;
        vCamOfs += up * g_spectatefollow_up->value;

        if (pPlayer->client->ps.fLeanAngle != 0.0f) {
            vCamOfs += pPlayer->client->ps.fLeanAngle * 0.65f * right;
        }

        start = pPlayer->origin;
        start[2] += pPlayer->maxs[2] - 2.0;

        Vector vMins = Vector(-2, -2, 2);
        Vector vMaxs = Vector(2, 2, 2);

        trace =
            G_Trace(start, vMins, vMaxs, vCamOfs, pPlayer, MASK_SHOT, false, "Player::GetSpectateFollowOrientation");

        vAng[0] += g_spectatefollow_pitch->value * trace.fraction;
        vPos = trace.endpos;
    } else {
        vAng = pPlayer->angles;
        vPos = pPlayer->origin;
    }
}

void Player::Spectator(Event *ev)
{
    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        // Added in OPM
        //  No team in single player
        return;
    };

    client->pers.dm_primary[0] = 0;
    SetTeam(TEAM_SPECTATOR);
}

void Player::Leave_DM_Team(Event *ev)
{
    // Fixed in OPM
    //  FIXME: should it be permanently disabled ?
#if 0
    if (current_team)
    {
        dmManager.LeaveTeam(this);
    }
    else
    {
        gi.centerprintf(edict, gi.LV_ConvertString("You are not on a team"));
    }
#endif
}

void Player::Join_DM_Team(Event *ev)
{
    teamtype_t  team;
    str         teamname;
    const char *join_message;
    Entity     *ent;

    /* PA select flow: a blocked switch must not be a silent
       dead end. The retail team menu stuffs "join_team X;
       popmenu 0", so a block (switch delay, team balance,
       team change disabled) closed the menu with at most a
       console print -- team select appeared broken, while
       auto_join_team bypassed the checks and worked. Re-push
       the team menu so the player sees why and can retry. */
    auto paBlockedSwitch = [this](const char *why) {
        if (PA_SelectFlow() && !G_IsBot(edict)) {
            gi.Printf("PA_Select: %s team switch blocked (%s), team select re-pushed\n",
                      client->pers.netname, why);
            gi.SendServerCommand(edict - g_entities,
                                 "stufftext \"pushmenu_teamselect\"");
        }
    };

    if (ev->isSubclassOf(ConsoleEvent) && disable_team_change) {
        // Added in OPM
        paBlockedSwitch("team change disabled");
        return;
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        // Added in OPM
        //  No team in single player
        return;
    }

    teamname = ev->GetString(1);

    if (!teamname.icmp("allies")) {
        team = TEAM_ALLIES;
    } else if (!teamname.icmp("axis") || !teamname.icmp("german") || !teamname.icmp("nazi")) {
        team = TEAM_AXIS;
    } else {
        team = TEAM_AXIS;
    }

    if (current_team && current_team->m_teamnumber == team) {
        //
        // don't switch if on same team
        //
        if (PA_SelectFlow() && !G_IsBot(edict)) {
            /* Retail PA select flow: re-picking your own side in
               the team menu still opens the class/weapon menu
               (Esc -> Select Team -> same side was a dead end).
               The pending selection is kept; Start re-applies
               it, alive or spectating. */
            gi.Printf("PA_Select: %s re-picked %s, class select\n",
                      client->pers.netname, team == TEAM_AXIS ? "axis" : "allies");
            UserSelectWeapon(true);
        }
        return;
    }

    if (deadflag && deadflag != DEAD_DEAD) {
        // ignore team switching if the player is dying and not dead
        return;
    }

    if (ev->isSubclassOf(ConsoleEvent) && !CheckCanSwitchTeam(team)) {
        paBlockedSwitch("switch delay or team balance");
        return;
    }

    m_fTeamSelectTime = level.time;
    SetTeam(team);
    // Make sure to remove player from turret
    RemoveFromVehiclesAndTurrets();

    //
    // Added in 2.0
    //  Remove projectiles that the player own
    //
    RemoveOwnedProjectiles();

    if (PA_SelectFlow() && !G_IsBot(edict)) {
        /* Retail PA Team DM / Invasion: picking a side opens
           the combat-class menu; Start (classselectiondone)
           spawns.  A side switch invalidates the old side's
           weapon list, so the pending weapon is cleared.
           Bots and FFA keep auto-join below. */
        PAWeaponState &st = PA_WeapState(entnum);
        st.selDone        = false;
        st.selWeapon      = -1;
        client->pers.dm_primary[0] = 0;
        if (!IsSpectator()) {
            Spectator();
        }
        gi.Printf("PA_Select: %s joined %s, class select\n",
                  client->pers.netname, team == TEAM_AXIS ? "axis" : "allies");
        UserSelectWeapon(true);
    } else if (IsPrimaryWeaponValid()) {
        if (IsSpectator()) {
            if (m_fSpawnTimeLeft) {
                m_bRespawnWhenReady = true;
            } else if (AllowTeamRespawn()) {
                EndSpectator();

                if (deadflag) {
                    deadflag = DEAD_DEAD;
                }

                PostEvent(EV_Player_Respawn, 0);
                gi.centerprintf(edict, " ");
            }
        } else if (g_gametype->integer >= GT_TEAM) {
            client->pers.dm_primary[0] = 0;
            UserSelectWeapon(false);
            Spectator();
        } else {
            PostEvent(EV_Player_Respawn, 0);
        }
    } else if (IsSpectator()) {
        UserSelectWeapon(true);
    }

    if (g_gametype->integer >= GT_TEAM) {
        //
        // in team game modes, display a message to indicate
        // a player joined a team
        //
        if (GetTeam() == TEAM_ALLIES) {
            join_message = gi.LV_ConvertString("has joined the Allies");
        } else if (GetTeam() == TEAM_AXIS) {
            join_message = gi.LV_ConvertString("has joined the Axis");
        } else {
            return;
        }

        G_PrintfClient(edict, "%s\n", join_message);

        G_PrintToAllClients(va("%s %s\n", client->pers.netname, join_message), 2);
    }
}

void Player::Auto_Join_DM_Team(Event *ev)
{
    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        // Added in OPM
        //  No team in single player
        return;
    };

    Event event(EV_Player_JoinDMTeam, 1);

    teamtype_t autoTeam = dmManager.GetAutoJoinTeam();
    if (ev->isSubclassOf(ConsoleEvent) && PA_SelectFlow() && !G_IsBot(edict)
        && (GetTeam() == TEAM_ALLIES || GetTeam() == TEAM_AXIS)
        && autoTeam != GetTeam()
        && (disable_team_change || !CheckCanSwitchTeam(autoTeam))) {
        /* A human Auto Select click is a team switch like any
           other: it used to bypass the switch delay/balance
           checks manual join_team is subject to (the internal
           join event is not a ConsoleEvent), so auto worked
           while team select appeared broken. Bots and the
           initial auto-join from spectator are unaffected. */
        gi.Printf("PA_Select: %s auto team switch blocked, team select re-pushed\n",
                  client->pers.netname);
        gi.SendServerCommand(edict - g_entities,
                             "stufftext \"pushmenu_teamselect\"");
        return;
    }
    G_PA_AssignBotName(edict, autoTeam);
    if (G_IsBot(edict) && PA_IsPacificMap()) {
        /* Bots never see the select menus: infantry with the
           side's first listed gun, selection already done. */
        PAWeaponState &st = PA_WeapState(entnum);
        st.selClass       = 0;
        st.selWeapon      = autoTeam == TEAM_AXIS ? 8 : PA_DEFAULT_WEAPON;
        st.selDone        = true;
        PA_ApplySelection(entnum, "bot auto-join", autoTeam);
    }
    if (autoTeam == TEAM_AXIS) {
        event.AddString("axis");
    } else {
        event.AddString("allies");
    }

    ProcessEvent(event);
    if (G_IsBot(edict)) {
        gi.Printf("PA_Bot: %s auto-joined %s (gametype %i, team now %i, spectator %i)\n",
                  client->pers.netname,
                  autoTeam == TEAM_AXIS ? "axis" : "allies",
                  g_gametype->integer, (int)GetTeam(), (int)IsSpectator());
    }
}

teamtype_t Player::GetTeam() const
{
    return dm_team;
}

void Player::SetTeam(teamtype_t team)
{
    dmManager.JoinTeam(this, team);

    if (dm_team == TEAM_SPECTATOR) {
        Spectator();
    }
}

void Player::SetDM_Team(DM_Team *team)
{
    current_team = team;

    // clear the player's team
    edict->s.eFlags &= ~EF_ANY_TEAM;

    if (team) {
        dm_team = static_cast<teamtype_t>(team->getNumber());
        if (dm_team == TEAM_ALLIES) {
            edict->s.eFlags |= EF_ALLIES;
        } else if (dm_team == TEAM_AXIS) {
            edict->s.eFlags |= EF_AXIS;
        }
    } else {
        dm_team = TEAM_NONE;
    }

    client->pers.teamnum = dm_team;
    G_SetClientConfigString(edict);

    if (m_fTeamSelectTime != level.time && (edict->s.eFlags & (EF_ANY_TEAM))) {
        InitModel();
    }
}

DM_Team *Player::GetDM_Team()
{
    return current_team;
}

bool Player::IsSpectator(void)
{
    return (m_bSpectator || m_bTempSpectator);
}

void Player::BeginFight(void)
{
    m_bAllowFighting = true;
}

void Player::EndFight(void)
{
    m_bAllowFighting = false;
}

void Player::WarpToPoint(Entity *spawnpoint)
{
    if (spawnpoint) {
        setOrigin(spawnpoint->origin + Vector(0, 0, 1));
        setAngles(spawnpoint->angles);
        SetViewAngles(angles);
        client->ps.camera_flags &= ~CF_CAMERA_CUT_BIT;
        client->ps.camera_flags |= (client->ps.camera_flags & CF_CAMERA_CUT_BIT) ^ CF_CAMERA_CUT_BIT;
    }
}

void Player::UpdateStatus(const char *s)
{
    gi.SendServerCommand(edict - g_entities, "status \"%s\"", s);
}

void Player::HUDPrint(const char *s)
{
    gi.SendServerCommand(edict - g_entities, "hudprint \"%s\"\n", s);
}

void Player::GibEvent(Event *ev)
{
    qboolean hidemodel;

    hidemodel = !ev->GetInteger(1);

    if (com_blood->integer) {
        if (hidemodel) {
            gibbed     = true;
            takedamage = DAMAGE_NO;
            setSolidType(SOLID_NOT);
            hideModel();
        }

        CreateGibs(this, health, 0.75f, 3);
    }
}

void Player::ArmorDamage(Event *ev)
{
    int mod = ev->GetInteger(9);

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        // players that are not allowed fighting mustn't take damage
        if (!m_bAllowFighting && mod != MOD_TELEFRAG) {
            return;
        }

        Player *attacker = (Player *)ev->GetEntity(1);

        if (attacker && attacker->IsSubclassOfPlayer() && attacker != this) {
            if (g_gametype->integer >= GT_TEAM && attacker->GetDM_Team() == GetDM_Team() && mod != MOD_TELEFRAG) {
                // check for team damage
                if (g_teamdamage->integer & 2) {
                    // Reflective team-damage
                    attacker->ProcessEvent(*ev);
                }

                if (!(g_teamdamage->integer & 1)) {
                    // No effect on team mates
                    return;
                }
            }

            pAttackerDistPointer = attacker;
            fAttackerDispTime    = g_drawattackertime->value + level.time;
        }
    }

    m_iNumHitsTaken++;

    Sentient::ArmorDamage(ev);

    Event *event = new Event(0, 11);

    event->AddEntity(ev->GetEntity(1));
    event->AddFloat(ev->GetFloat(2));
    event->AddEntity(ev->GetEntity(3));
    event->AddVector(ev->GetVector(4));
    event->AddVector(ev->GetVector(5));
    event->AddVector(ev->GetVector(6));
    event->AddInteger(ev->GetInteger(7));
    event->AddInteger(ev->GetInteger(8));
    event->AddInteger(ev->GetInteger(9));
    event->AddInteger(ev->GetInteger(10));
    event->AddEntity(this);

    scriptDelegate_damage.Trigger(this, *event);
    scriptedEvents[SE_DAMAGE].Trigger(event);
}

void Player::Disconnect(void)
{
    Event *ev = new Event;
    ev->AddListener(this);

    scriptDelegate_disconnecting.Trigger(this, *ev);
    scriptedEvents[SE_DISCONNECTED].Trigger(ev);

    //     if (g_gametype->integer != GT_SINGLE_PLAYER) {
    //         dmManager.RemovePlayer(this);
    //     }
}

void Player::CallVote(Event *ev)
{
    str arg1;
    str arg2;
    int numVoters;

    if (g_gametype->integer == GT_SINGLE_PLAYER || G_IsShellMap()) {
        return;
    }

    if (!g_allowvote->integer) {
        HUDPrint(va("%s\n", gi.LV_ConvertString("Voting not allowed here.")));
        return;
    }

    if (level.m_voteTime != 0.0f) {
        HUDPrint(va("%s\n", gi.LV_ConvertString("A vote is already in progress.")));
        return;
    }

    if (votecount >= MAX_VOTE_COUNT) {
        if (m_fAllowVoteTime) {
            while (m_fAllowVoteTime < level.time && votecount > 0) {
                m_fAllowVoteTime += 60;
                votecount--;
            }
        }

        if (votecount >= MAX_VOTE_COUNT) {
            HUDPrint(
                va("%s %d %s.\n",
                   gi.LV_ConvertString("You cannot call another vote for"),
                   (unsigned int)(m_fAllowVoteTime - level.time + 1),
                   gi.LV_ConvertString("seconds"))
            );
            return;
        }
    }

    // Added in 2.0
    //  Spectators can no longer vote.
    //  if (m_bSpectator) {
    //      HUDPrint(va("%s\n", gi.LV_ConvertString("You are not allowed to call a vote as a spectator.")));
    //      return;
    //  }

    //
    // Changed in 2.15
    //  Spectators, team spectators and dead players can no longer vote.
    //  The Linux port from Icculus still has the old 2.0 check from the comment above.
    //  (certainly due to a partial source code merge).
    //
    // Removed in OPM
    //  Remove these restrictions
    //
#if 0
    if (IsSpectator() || IsDead()) {
        HUDPrint(va("%s\n", gi.LV_ConvertString("You are not allowed to call a vote as a spectator.")));
        return;
    }
#endif

    arg1 = ev->GetString(1);
    if (ev->NumArgs() > 1) {
        arg2 = ev->GetString(2);
    }

    if (!atoi(arg1.c_str())) {
        if (strchr(arg1.c_str(), ';') || strchr(arg2.c_str(), ';')) {
            HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote string.")));
            return;
        }

        /* PA callvote tree (retail ui/dm_voice_commands_
           voting*.urc, pak5): text-form votes, no callvote.cfg
           exists in PA data.  The .urc stuffcommands are
           callvote <name> <value> for the cvars below plus
           map/clientkick/restart/startnextmap/g_gametype.
           Retail names that differ from the absorbed AA cvars
           translate to the engine cvar the rules actually read
           (dm_teamdamage->g_teamdamage, healthdrop->
           g_healthdrop, g_teamautobalance->g_teambalance);
           the rest are registered under their retail names.
           Values are range-checked integers from the .urc
           menus, so a passed vote can only set what retail
           offers.  PA-gated: AA keeps its own vote set (plus
           timelimit, which its help text already promised). */
        static const struct {
            const char *vote;
            const char *engine;
            int         minVal, maxVal;
        } paVoteCvars[] = {
            {"dm_teamdamage", "g_teamdamage", 0, 1},
            {"healthdrop", "g_healthdrop", 0, 1},
            {"g_spectate_allow_full_chat", "g_spectate_allow_full_chat", 0, 1},
            {"g_respawn_time", "g_respawn_time", 0, 120},
            {"dm_attackeradvancedelay", "dm_attackeradvancedelay", 0, 60},
            {"g_teamautobalance", "g_teambalance", 0, 3},
            {"g_dowarmup", "g_doWarmup", 0, 1},
            {"g_warmup", "g_warmup", 0, 120},
            {NULL, NULL, 0, 0}
        };
        const char *paVoteEngine = NULL;
        if (G_PADataMounted()) {
            for (int i = 0; paVoteCvars[i].vote; i++) {
                if (!Q_stricmp(arg1.c_str(), paVoteCvars[i].vote)) {
                    char *end = NULL;
                    long  val = strtol(arg2.c_str(), &end, 10);
                    if (!end || *end || val < paVoteCvars[i].minVal
                        || val > paVoteCvars[i].maxVal) {
                        HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote string.")));
                        return;
                    }
                    paVoteEngine = paVoteCvars[i].engine;
                    arg2         = va("%ld", val);
                    break;
                }
            }
        }

        if (!paVoteEngine && Q_stricmp(arg1.c_str(), "restart") && Q_stricmp(arg1.c_str(), "nextmap")
            && Q_stricmp(arg1.c_str(), "map") && Q_stricmp(arg1.c_str(), "g_gametype")
            && Q_stricmp(arg1.c_str(), "kick") && Q_stricmp(arg1.c_str(), "clientkick")
            && Q_stricmp(arg1.c_str(), "fraglimit") && Q_stricmp(arg1.c_str(), "timelimit")
            && !(G_PADataMounted() && !Q_stricmp(arg1.c_str(), "startnextmap"))) {
            HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote string.")));
            HUDPrint(va(
                "%s restart, nextmap, map <mapname>, g_gametype <n>, fraglimit <n>, timelimit <n>, kick <player>, and "
                "clientkick <player #>.\n",
                gi.LV_ConvertString("Vote commands are:")
            ));

            return;
        }

        if (!Q_stricmp(arg1.c_str(), "kick")) {
            //
            // check for a valid player
            //
            gentity_t *ent;
            int        i;

            for (i = 0; i < game.maxclients; i++) {
                ent = &g_entities[i];

                if (!ent->inuse || !ent->client || !ent->entity) {
                    continue;
                }

                if (!Q_stricmp(ent->client->pers.netname, arg2.c_str())) {
                    // Prevent the player from kicking himself out
                    if (ent->entity == this) {
                        HUDPrint(va("%s\n", gi.LV_ConvertString("You are not allowed to kick yourself.")));
                        return;
                    }

                    break;
                }
            }

            if (i == game.maxclients) {
                HUDPrint(va("%s %s\n", arg2.c_str(), gi.LV_ConvertString("is not a valid player name to kick.")));
                return;
            }
        } else if (paVoteEngine) {
            /* set both spellings so retail cfg/console reads
               and the engine rule agree after the vote */
            level.m_voteString = va("set %s %s; set %s %s", arg1.c_str(), arg2.c_str(),
                                    paVoteEngine, arg2.c_str());
        } else if (!Q_stricmp(arg1.c_str(), "startnextmap")) {
            /* retail: advance the rotation now.  Compute the
               next sv_maplist entry the way G_ExitLevel does;
               no rotation = restart the current map. */
            char       buf[1024];
            const char *next = NULL;
            char       first[128] = "";
            Q_strncpyz(buf, sv_maplist->string, sizeof(buf));
            for (char *t = strtok(buf, " ,\n\r"); t; t = strtok(NULL, " ,\n\r")) {
                if (!first[0]) {
                    Q_strncpyz(first, t, sizeof(first));
                }
                if (!Q_stricmp(t, level.mapname.c_str())) {
                    next = strtok(NULL, " ,\n\r");
                    break;
                }
            }
            if (!next) {
                next = first[0] ? first : level.mapname.c_str();
            }
            if (!Q_stricmp(next, level.mapname.c_str())) {
                level.m_voteString = "restart";
            } else {
                level.m_voteString = va("gamemap \"%s\"", next);
            }
            gi.Printf("PA_Vote: startnextmap -> %s\n", level.m_voteString.c_str());
        } else if (!Q_stricmp(arg1.c_str(), "clientkick")) {
            int        num = atoi(arg2.c_str());
            gentity_t *ent = (num >= 0 && num < game.maxclients) ? &g_entities[num] : NULL;
            if (!ent || !ent->inuse || !ent->client || !ent->entity || ent->entity == this) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid client number for a vote.")));
                return;
            }
            level.m_voteString = va("clientkick %i", num);
        } else if (!Q_stricmp(arg1.c_str(), "map") && *sv_nextmap->string) {
            level.m_voteString = va("%s %s; set next map \"%s\"", arg1.c_str(), arg2.c_str(), arg2.c_str());
        } else {
            level.m_voteString = va("%s %s", arg1.c_str(), arg2.c_str());
        }

        if (level.m_nextVoteTime) {
            level.m_nextVoteTime = 0;
            gi.SendConsoleCommand(va("%s", level.m_voteString.c_str()));
        }

        if (!Q_stricmp(arg1.c_str(), "g_gametype")) {
            int gametypeNum;

            // get the gametype number
            gametypeNum = atoi(arg2.c_str());
            // PA has FFA / Team / Invasion (slot 6) only; the AA
            // round/objective/TOW slots 3-5 do not exist there.
            if (gametypeNum <= GT_SINGLE_PLAYER || gametypeNum >= GT_MAX_GAME_TYPE
                || (G_PADataMounted() && gametypeNum >= GT_TEAM_ROUNDS && gametypeNum <= GT_TOW)) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid gametype for a vote.")));
                return;
            }

            level.m_voteString = va("%s %i", arg1.c_str(), gametypeNum);

            switch (gametypeNum) {
            case GT_FFA:
                level.m_voteName = "Game Type Free-For-All";
                break;
            case GT_TEAM:
                level.m_voteName = "Game Type Match";
                break;
            case GT_TEAM_ROUNDS:
                level.m_voteName = "Game Type Round-Based-Match";
                break;
            case GT_OBJECTIVE:
                level.m_voteName = "Game Type Objective-Match";
                break;
            case GT_TOW:
                level.m_voteName = "Game Type Tug of War";
                break;
            case GT_LIBERATION:
                level.m_voteName = G_PADataMounted() ? "Game Type Invasion" : "Game Type Liberation";
                break;
            default:
                HUDPrint(va("%s %s %d\n", gi.LV_ConvertString("Game Type"), arg1.c_str(), gametypeNum));
                return;
            }
        } else if (!Q_stricmp(arg1.c_str(), "map")) {
            if (G_PADataMounted()) {
                /* retail map vote picks from cachemaplist
                   (maps/dm/*.bsp); reject anything else so a
                   passed vote cannot gamemap arbitrary paths */
                char mapPath[MAX_QPATH];
                Com_sprintf(mapPath, sizeof(mapPath), "maps/%s.bsp", arg2.c_str());
                if (strchr(arg2.c_str(), '"') || strstr(arg2.c_str(), "..")
                    || gi.FS_ReadFile(mapPath, NULL, qtrue) == -1) {
                    HUDPrint(va("%s %s\n", arg2.c_str(),
                                gi.LV_ConvertString("is not a valid map for a vote.")));
                    return;
                }
            }
            if (*sv_nextmap->string) {
                level.m_voteString = va("%s %s; set nextmap \"%s\"", arg1.c_str(), arg2.c_str(), sv_nextmap->string);
            } else {
                level.m_voteString = va("%s %s", arg1.c_str(), arg2.c_str());
            }

            level.m_voteName = va("Map %s", arg2.c_str());
        } else if (paVoteEngine || !Q_stricmp(arg1.c_str(), "startnextmap")
                   || !Q_stricmp(arg1.c_str(), "clientkick")) {
            /* m_voteString already built above (translated
               cvar pair / rotation advance / validated kick);
               the display name is the retail vote text */
            level.m_voteName = arg2.length() ? va("%s %s", arg1.c_str(), arg2.c_str())
                                             : arg1.c_str();
        } else {
            level.m_voteString = va("%s %s", arg1.c_str(), arg2.c_str());
            level.m_voteName   = level.m_voteString;
        }
    } else {
        int              voteIndex;
        int              subListIndex;
        str              voteOptionCommand;
        str              voteOptionSubCommand;
        str              voteOptionName;
        str              voteOptionSubName;
        voteoptiontype_t optionType;

        union {
            int   optionInteger;
            float optionFloat;
            int   optionClientNum;
        };

        gentity_t *ent;

        char buffer[64];

        voteIndex = atoi(arg1.c_str());
        if (!level.GetVoteOptionMain(voteIndex, &voteOptionCommand, &optionType)) {
            HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote option.")));
            return;
        }

        level.GetVoteOptionMainName(voteIndex, &voteOptionName);

        switch (optionType) {
        case VOTE_NO_CHOICES:
            level.m_voteString = voteOptionCommand;
            level.m_voteName   = voteOptionName;
            break;
        case VOTE_OPTION_LIST:
            subListIndex = atoi(arg2.c_str());

            if (!level.GetVoteOptionSub(voteIndex, subListIndex, &voteOptionSubCommand)) {
                HUDPrint(
                    va("%s %i %s \"%s\".\n",
                       gi.LV_ConvertString("Invalid vote choice"),
                       subListIndex,
                       gi.LV_ConvertString("for vote option"),
                       voteOptionName.c_str())
                );
                return;
            }

            level.m_voteString = va("%s %s", voteOptionCommand.c_str(), voteOptionSubCommand.c_str());
            // get the sub-option name
            level.GetVoteOptionSubName(voteIndex, subListIndex, &voteOptionSubName);
            level.m_voteName = va(
                "%s %s", gi.LV_ConvertString(voteOptionName.c_str()), gi.LV_ConvertString(voteOptionSubName.c_str())
            );
            break;
        case VOTE_OPTION_TEXT:
            if (strchr(arg2.c_str(), ';')) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote text entered.")));
                return;
            }

            level.m_voteString = va("%s %s", voteOptionCommand.c_str(), arg2.c_str());
            level.m_voteName   = va("%s %s", gi.LV_ConvertString(voteOptionName.c_str()), arg2.c_str());
            break;
        case VOTE_OPTION_INTEGER:
            optionInteger = atoi(arg2.c_str());
            Com_sprintf(buffer, sizeof(buffer), "%d", optionInteger);

            if (Q_stricmp(buffer, arg2.c_str())) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote integer entered.")));
                return;
            }

            level.m_voteString = va("%s %i", voteOptionCommand.c_str(), optionInteger);
            level.m_voteName   = va("%s %i", gi.LV_ConvertString(voteOptionName.c_str()), optionInteger);
            break;
        case VOTE_OPTION_FLOAT:
            optionFloat = atof(arg2.c_str());
            Com_sprintf(buffer, sizeof(buffer), "%f", optionFloat);

            if (Q_stricmp(buffer, arg2.c_str())) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid vote float entered.")));
                return;
            }

            level.m_voteString = va("%s %g", voteOptionCommand.c_str(), optionFloat);
            level.m_voteName   = va("%s %g", gi.LV_ConvertString(voteOptionName.c_str()), optionFloat);
            break;
        case VOTE_OPTION_CLIENT:
        case VOTE_OPTION_CLIENT_NOT_SELF:
            optionClientNum = atoi(arg2.c_str());
            if (optionClientNum < 0 || optionClientNum >= game.maxclients) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Invalid client number for a vote.")));
                return;
            }

            ent = &g_entities[optionClientNum];
            if (!ent->inuse || !ent->client || !ent->entity) {
                HUDPrint(va("%s\n", gi.LV_ConvertString("Client selected for the vote is not connected.")));
                return;
            }

            level.m_voteString = va("%s %i", voteOptionCommand.c_str(), optionClientNum);
            level.m_voteName   = va(
                "%s #%i: %s", gi.LV_ConvertString(voteOptionName.c_str()), optionClientNum, ent->client->pers.netname
            );
            break;
        default:
            level.GetVoteOptionMainName(voteIndex, &voteOptionName);
            gi.Printf(
                "ERROR: Vote option (\"%s\" \"%s\") with unknown vote option type\n",
                voteOptionName.c_str(),
                voteOptionCommand.c_str()
            );
            return;
        }
    }

    G_PrintfClient(edict, "called a vote (%s)\n", level.m_voteName.c_str());
    G_PrintToAllClients(va("%s %s.\n", client->pers.netname, gi.LV_ConvertString("called a vote")));

    level.m_voteTime = (level.svsFloatTime - level.svsStartFloatTime) * 1000;
    level.m_voteYes  = 1;
    level.m_voteNo   = 0;

    // Reset all player's vote
    numVoters = 0;

    for (int i = 0; i < game.maxclients; i++) {
        gentity_t *ent = &g_entities[i];

        if (!ent->client || !ent->inuse) {
            continue;
        }

        ent->client->ps.voted = false;
        numVoters++;
    }

    level.m_numVoters = numVoters;
    client->ps.voted  = true;
    voted             = true;
    votecount++;

    m_fAllowVoteTime = level.time + 60;

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        //
        // clients below version 2.0 don't support vote cs
        //
        gi.setConfigstring(CS_VOTE_TIME, va("%i", level.m_voteTime));
        gi.setConfigstring(CS_VOTE_STRING, level.m_voteName.c_str());
        gi.setConfigstring(CS_VOTE_YES, va("%i", level.m_voteYes));
        gi.setConfigstring(CS_VOTE_NO, va("%i", level.m_voteNo));
        gi.setConfigstring(CS_VOTE_UNDECIDED, va("%i", level.m_numVoters - (level.m_voteYes + level.m_voteNo)));
    }
}

void Player::Vote(Event *ev)
{
    str arg1;

    if (G_IsShellMap()) {
        return;
    }

    if (level.m_voteTime == 0.0f) {
        HUDPrint(gi.LV_ConvertString("No vote in progress."));
        return;
    }

    if (client->ps.voted) {
        HUDPrint(gi.LV_ConvertString("Vote already cast."));
        return;
    }

    if (ev->NumArgs() != 1) {
        HUDPrint(va("%s: vote <1|0|y|n>", gi.LV_ConvertString("Usage")));
        return;
    }

    HUDPrint(gi.LV_ConvertString("Vote cast."));
    client->ps.voted = true;

    arg1  = ev->GetString(1);
    voted = (arg1[0] == 'y') || (arg1[0] == 'Y') || (arg1[0] == '1');
}

void Player::RetrieveVoteOptions(Event *ev)
{
    if (m_fNextVoteOptionTime > level.time) {
        gi.SendServerCommand(edict - g_entities, "vo0 \"\"\n");
        gi.SendServerCommand(edict - g_entities, "vo2 \"\"\n");
    } else {
        m_fNextVoteOptionTime = level.time + 2.0;
        //level.SendVoteOptionsFile(edict);
        // Changed in OPM
        //  Use an improved way of sending vote options for unlimited length

        voteUpload = new VoteUpload(edict - g_entities);
        voteUpload->StartSending(level.GetVoteOptions());
    }
}

void Player::EventPrimaryDMWeapon(Event *ev)
{
    str  dm_weapon = ev->GetString(1);
    bool bIsBanned = false;

    if (!dm_weapon.length()) {
        // Added in OPM.
        //  Prevent the player from cheating by going into spectator
        return;
    }

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        // Added in OPM
        //  No primary weapon in single player
        return;
    }

    if (!str::icmp(dm_weapon, "shotgun")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_SHOTGUN);
    } else if (!str::icmp(dm_weapon, "rifle")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_RIFLE);
    } else if (!str::icmp(dm_weapon, "sniper")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_SNIPER);
    } else if (!str::icmp(dm_weapon, "smg")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_SMG);
    } else if (!str::icmp(dm_weapon, "mg")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_MG);
    } else if (!str::icmp(dm_weapon, "heavy")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_ROCKET);
    } else if (!str::icmp(dm_weapon, "landmine")) {
        bIsBanned = (dmflags->integer & DF_WEAPON_NO_LANDMINE) || !QueryLandminesAllowed();
    } else if (!str::icmp(dm_weapon, "auto")) {
        const char *primaryList[7];
        size_t      numPrimaries = 0;

        //
        // Added in OPM
        //  Choose a random allowed weapon
        //
        if (!(dmflags->integer & DF_WEAPON_NO_SHOTGUN)) {
            primaryList[numPrimaries++] = "shotgun";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_RIFLE)) {
            primaryList[numPrimaries++] = "rifle";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_SNIPER)) {
            primaryList[numPrimaries++] = "sniper";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_SMG)) {
            primaryList[numPrimaries++] = "smg";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_MG)) {
            primaryList[numPrimaries++] = "mg";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_ROCKET)) {
            primaryList[numPrimaries++] = "heavy";
        }
        if (!(dmflags->integer & DF_WEAPON_NO_LANDMINE) && QueryLandminesAllowed()) {
            primaryList[numPrimaries++] = "landmine";
        }

        if (numPrimaries) {
            dm_weapon = primaryList[rand() % numPrimaries];
        } else {
            bIsBanned = qtrue;
        }
    }

    if (bIsBanned) {
        gi.SendServerCommand(
            edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", "That weapon is currently banned."
        );
        return;
    }

    Q_strncpyz(client->pers.dm_primary, dm_weapon.c_str(), sizeof(client->pers.dm_primary));

    if (m_bSpectator) {
        if (current_team && (current_team->m_teamnumber == TEAM_AXIS || current_team->m_teamnumber == TEAM_ALLIES)) {
            if (m_fSpawnTimeLeft) {
                m_bRespawnWhenReady = true;
            } else if (AllowTeamRespawn()) {
                EndSpectator();

                if (deadflag) {
                    deadflag = DEAD_DEAD;
                }

                PostEvent(EV_Player_Respawn, 0);

                gi.centerprintf(edict, "");
            }
        } else {
            gi.SendServerCommand(edict - g_entities, "stufftext \"pushmenu_teamselect\"");
        }
    } else {
        gi.SendServerCommand(
            edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", "Will switch to new weapon next time you respawn"
        );
    }
}

/* Pacific Assault retail select flow: the class/weapon menus
   only record the pending choice; Start (classselectiondone)
   confirms it and spawns.  Console use is identical:
     join_team axis
     combatclassselect engineer
     secondaryselect arisaka
     classselectiondone
   FFA never requires this (auto-join), but the commands still
   work there to change the spawn gun. */
void Player::EventPACombatClassSelect(Event *ev)
{
    if (!PA_IsPacificMap() || g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }
    int cls = PA_ParseClass(ev->GetString(1));
    if (cls < 0) {
        gi.SendServerCommand(
            edict - g_entities, "print \"usage: combatclassselect infantry|corpsman|engineer|ammotech\\n\""
        );
        return;
    }
    PAWeaponState &st = PA_WeapState(entnum);
    st.selClass       = cls;
    gi.Printf("PA_Select: %s class=%s team=%i\n",
              client->pers.netname, pa_classNames[cls], (int)GetTeam());
}

void Player::EventPASecondarySelect(Event *ev)
{
    if (!PA_IsPacificMap() || g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }
    int idx = PA_ParseSelectWeapon(ev->GetString(1));
    if (idx < 0) {
        gi.SendServerCommand(
            edict - g_entities,
            "print \"usage: secondaryselect garand|m1Carbine|springfield|m1Sniper|thompson50|"
            "reising55|browning|riot|japan44|arisaka|model100smg|Model96LMG|JPNsniper\\n\""
        );
        return;
    }
    /* Team modes: only the side's retail variable-equip list.
       Without this, allies could spawn with axis guns (and vice
       versa) via console/menu stufftext.  FFA keeps both lists. */
    if (g_gametype->integer == GT_TEAM || g_gametype->integer == GT_LIBERATION) {
        static const int alliedGuns[] = {3, 4, 5, 6, 10, 11, 12, 14, 15, 17};
        static const int axisGuns[]   = {7, 8, 9, 13, 16};
        const int *list = GetTeam() == TEAM_AXIS ? axisGuns : alliedGuns;
        int count = GetTeam() == TEAM_AXIS
                        ? (int)(sizeof(axisGuns) / sizeof(axisGuns[0]))
                        : (int)(sizeof(alliedGuns) / sizeof(alliedGuns[0]));
        bool ok = false;
        for (int i = 0; i < count; i++) {
            if (list[i] == idx) ok = true;
        }
        if (!ok) {
            gi.SendServerCommand(
                edict - g_entities,
                "print \"That weapon is not available to your team\n\"");
            gi.Printf("PA_Select: %s weapon=%s [%i] denied team=%i\n",
                      client->pers.netname, pa_defs[idx].name, idx,
                      (int)GetTeam());
            return;
        }
    }
    PAWeaponState &st = PA_WeapState(entnum);
    st.selWeapon      = idx;
    gi.Printf("PA_Select: %s weapon=%s [%i] team=%i\n",
              client->pers.netname, pa_defs[idx].name, idx, (int)GetTeam());
}

void Player::EventPAClassSelectionDone(Event *ev)
{
    if (!PA_IsPacificMap() || g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }
    PAWeaponState &st = PA_WeapState(entnum);
    if (st.selClass < 0) {
        st.selClass = 0; /* infantry */
    }
    if (st.selWeapon < 0) {
        /* Start with no weapon clicked: side's first listed gun */
        st.selWeapon = GetTeam() == TEAM_AXIS ? 8 /* japan44 */ : PA_DEFAULT_WEAPON;
    }
    st.selDone = true;
    /* dm_primary is the generic "has a primary / may spawn"
       marker; the actual PA gun is selWeapon. */
    Q_strncpyz(client->pers.dm_primary, "rifle", sizeof(client->pers.dm_primary));
    /* Alive mid-match (Esc loadout): the new kit is pending until
       respawn (EquipWeapons re-applies it).  Applying it here
       instantly swapped the gun and refilled all ammo mid-life. */
    /* Bots roll their loadout at spawn/death (PA_RollLoadout),
       never from a menu, so applying alive is their first-life
       kit, not a mid-life refill. */
    if (IsSpectator() || deadflag != DEAD_NO || G_IsBot(edict)) {
        PA_ApplySelection(entnum, "classselectiondone", (int)GetTeam());
    } else {
        gi.SendServerCommand(
            edict - g_entities,
            "print \"New class/weapon will apply next time you respawn\n\"");
    }
    gi.Printf("PA_Select: %s done class=%s weapon=%s team=%i spectator=%i\n",
              client->pers.netname, pa_classNames[st.selClass],
              pa_defs[st.selWeapon].name, (int)GetTeam(), (int)IsSpectator());

    if (IsSpectator()) {
        if (current_team
            && (current_team->m_teamnumber == TEAM_AXIS
                || current_team->m_teamnumber == TEAM_ALLIES)) {
            if (m_fSpawnTimeLeft) {
                m_bRespawnWhenReady = true;
            } else if (AllowTeamRespawn()) {
                EndSpectator();
                if (deadflag) {
                    deadflag = DEAD_DEAD;
                }
                PostEvent(EV_Player_Respawn, 0);
                gi.centerprintf(edict, " ");
            } else {
                gi.Printf("PA_Select: %s spawn held (team respawn not allowed yet)\n",
                          client->pers.netname);
            }
        } else {
            /* Start before picking a side: back to team select */
            gi.SendServerCommand(edict - g_entities,
                                 "stufftext \"pushmenu_teamselect\"");
        }
    }
    /* Alive: selection already applied above and re-applies
       on every respawn (EquipWeapons). */
}

void Player::DeadBody(Event *ev)
{
    Body *body;

    if (knockdown) {
        return;
    }

    knockdown = true;

    body = new Body;
    body->setModel(model);

    for (int i = 0; i < MAX_FRAMEINFOS; i++) {
        body->edict->s.frameInfo[i] = edict->s.frameInfo[i];
    }

    body->edict->s.actionWeight = edict->s.actionWeight;
    body->edict->s.scale        = edict->s.scale;

    body->setOrigin(origin);
    body->setAngles(angles);

    body->edict->s.eFlags &= ~(EF_AXIS | EF_ALLIES);

    if (GetTeam() == TEAM_ALLIES) {
        body->edict->s.eFlags |= EF_ALLIES;
    } else if (GetTeam() == TEAM_AXIS) {
        body->edict->s.eFlags |= EF_AXIS;
    }
}

void Player::WonMatch(void)
{
    num_won_matches++;
}

void Player::LostMatch(void)
{
    num_lost_matches++;
}

void Player::ArmWithWeapons(Event *ev)
{
    EquipWeapons();
}

void Player::EventGetCurrentDMWeaponType(Event *ev)
{
    ev->AddString(GetCurrentDMWeaponType());
}

void Player::PhysicsOff(Event *ev)
{
    if (g_target_game > TG_MOH || g_gametype->integer != GT_SINGLE_PLAYER) {
        // Added in 2.0
        //  Reset the state to STAND before disabling physics
        EvaluateState(statemap_Torso->FindState("STAND"), statemap_Legs->FindState("STAND"));
    }

    flags |= FL_IMMOBILE;
}

void Player::PhysicsOn(Event *ev)
{
    flags &= ~FL_IMMOBILE;
    flags &= ~FL_PARTIAL_IMMOBILE;
}

void Player::PhysicsOffPartialImmobilize(Event *ev)
{
    flags |= FL_PARTIAL_IMMOBILE;
    gi.Printf("PA_Physics: physics_off_partial_immobilize -- player movement locked\n");
}

void Player::PhysicsOnPartialImmobilize(Event *ev)
{
    flags &= ~FL_PARTIAL_IMMOBILE;
    gi.Printf("PA_Physics: physics_on_partial_immobilize -- player movement released\n");
}

void Player::GetIsSpectator(Event *ev)
{
    ev->AddInteger(IsSpectator());
}

void Player::EventSetInJail(Event *ev)
{
    m_bIsInJail = ev->GetBoolean(1);
}

bool Player::IsInJail() const
{
    return m_bIsInJail;
}

void Player::EventGetInJail(Event *ev)
{
    ev->AddInteger(m_bIsInJail);
}

void Player::GetNationalityPrefix(Event *ev)
{
    nationality_t nationality;

    if (GetTeam() == TEAM_AXIS) {
        nationality = GetPlayerAxisTeamType(client->pers.dm_playergermanmodel);
    } else {
        nationality = GetPlayerAlliedTeamType(client->pers.dm_playermodel);
    }

    switch (nationality) {
    case NA_RUSSIAN:
        ev->AddString("dfrru");
        break;
    case NA_ITALIAN:
        ev->AddString("denit");
        break;
    case NA_BRITISH:
        ev->AddString("dfruk");
        break;
    case NA_AMERICAN:
        ev->AddString("dfr");
        break;

    case NA_NONE:
    default:
        ev->AddString("dfr");
        break;
    }
}

void Player::GetIsDisguised(Event *ev)
{
    ev->AddInteger(m_bIsDisguised);
}

void Player::GetHasDisguise(Event *ev)
{
    ev->AddInteger(m_bHasDisguise);
}

void Player::SetHasDisguise(Event *ev)
{
    m_bHasDisguise = ev->GetBoolean(1);
}

void Player::SetObjectiveCount(Event *ev)
{
    m_iObjectivesCompleted = ev->GetInteger(1);
    m_iNumObjectives       = ev->GetInteger(2);
}

void Player::Stats(Event *ev)
{
    char entry[2048];
    int  i;
    str  szPreferredWeapon;
    str  szGunneryEvaluation;
    int  iNumHeadShots;
    int  iNumTorsoShots;
    int  iNumLeftLegShots;
    int  iNumRightLegShots;
    int  iNumGroinShots;
    int  iNumLeftArmShots;
    int  iNumRightArmShots;
    int  iNumShotsFired;
    int  iNumHits;
    int  iBestNumHits;

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        // Only works in singleplayer
        return;
    }

    szPreferredWeapon   = "none";
    szGunneryEvaluation = "none";
    iNumHeadShots       = m_iNumHeadShots;
    iNumTorsoShots      = m_iNumTorsoShots;
    iNumLeftLegShots    = m_iNumLeftLegShots;
    iNumRightLegShots   = m_iNumRightLegShots;
    iNumGroinShots      = m_iNumGroinShots;
    iNumLeftArmShots    = m_iNumLeftArmShots;
    iNumRightArmShots   = m_iNumRightArmShots;
    iNumShotsFired      = m_iNumShotsFired;
    iNumHits            = m_iNumHits;
    iBestNumHits        = 0;

    for (i = 1; i <= inventory.NumObjects(); i++) {
        Entity *pEnt = G_GetEntity(inventory.ObjectAt(i));
        if (pEnt->IsSubclassOfWeapon()) {
            Weapon *pWeap = static_cast<Weapon *>(pEnt);

            iNumHeadShots += pWeap->m_iNumHeadShots;
            iNumTorsoShots += pWeap->m_iNumTorsoShots;
            iNumLeftLegShots += pWeap->m_iNumLeftLegShots;
            iNumRightLegShots += pWeap->m_iNumRightLegShots;
            iNumGroinShots += pWeap->m_iNumGroinShots;
            iNumLeftArmShots += pWeap->m_iNumLeftArmShots;
            iNumRightArmShots += pWeap->m_iNumRightArmShots;
            iNumShotsFired += pWeap->m_iNumShotsFired;
            iNumHits += pWeap->m_iNumHits;

            if (pWeap->m_iNumHits > iBestNumHits) {
                szPreferredWeapon = pWeap->item_name;
                iBestNumHits      = pWeap->m_iNumHits;
            }
        }
    }

    if (m_sPerferredWeaponOverride.length()) {
        szPreferredWeapon = m_sPerferredWeaponOverride;
    }

    if (iNumHits) {
        Com_sprintf(
            entry,
            sizeof(entry),
            "%i %i %i %i %.1f \"%s\" %i %i %i \"%.1f\" \"%.1f\" \"%.1f\" \"%.1f\" \"%.1f\" \"%.1f\" \"%.1f\" \"%s\" %i "
            "%i %i",
            m_iNumObjectives,
            m_iObjectivesCompleted,
            iNumShotsFired,
            iNumHits,
            ((float)iNumHits / (float)iNumShotsFired * 100.f),
            szPreferredWeapon.c_str(),
            m_iNumHitsTaken,
            m_iNumObjectsDestroyed,
            m_iNumEnemiesKilled,
            iNumHeadShots * 100.f / iNumHits,
            iNumTorsoShots * 100.f / iNumHits,
            iNumLeftLegShots * 100.f / iNumHits,
            iNumRightLegShots * 100.f / iNumHits,
            iNumGroinShots * 100.f / iNumHits,
            iNumLeftArmShots * 100.f / iNumHits,
            iNumRightArmShots * 100.f / iNumHits,
            szGunneryEvaluation.c_str(),
            g_gotmedal->integer,
            g_success->integer,
            g_failed->integer
        );
    } else {
        Com_sprintf(
            entry,
            sizeof(entry),
            "%i %i %i %i %i \"%s\" %i %i %i \"%i\" \"%i\" \"%i\" \"%i\" \"%i\" \"%i\" \"%i\" \"%s\" %i %i %i",
            m_iNumObjectives,
            m_iObjectivesCompleted,
            iNumShotsFired,
            0,
            0,
            szPreferredWeapon.c_str(),
            m_iNumHitsTaken,
            m_iNumObjectsDestroyed,
            m_iNumEnemiesKilled,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            szGunneryEvaluation.c_str(),
            g_gotmedal->integer,
            g_success->integer,
            g_failed->integer
        );
    }

    gi.SendServerCommand(edict - g_entities, "stats %s", entry);
}

void Player::EventStuffText(Event *ev)
{
    if (level.spawning) {
        Event *event = new Event(EV_Player_StuffText);
        event->AddValue(ev->GetValue(1));
        PostEvent(event, level.frametime, 0);
        return;
    }

    gi.SendServerCommand(edict - g_entities, "stufftext \"%s\"", ev->GetString(1).c_str());

    delegate_stufftext.Execute(ev->GetString(1));
}

void Player::EventSetVoiceType(Event *ev)
{
    str sVoiceName = ev->GetString(1);

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        if (!sVoiceName.icmp("american")) {
            m_voiceType = PVT_ALLIED_AMERICAN;
        } else if (!sVoiceName.icmp("british")) {
            m_voiceType = PVT_ALLIED_BRITISH;
        } else if (!sVoiceName.icmp("russian")) {
            m_voiceType = PVT_ALLIED_RUSSIAN;
        } else if (!sVoiceName.icmp("german")) {
            m_voiceType = PVT_AXIS_GERMAN;
        } else if (!sVoiceName.icmp("italian")) {
            m_voiceType = PVT_AXIS_ITALIAN;
        } else {
            m_voiceType = PVT_NONE_SET;
        }
    } else {
        if (!sVoiceName.icmp("airborne")) {
            m_voiceType = PVT_ALLIED_AIRBORNE;
        } else if (!sVoiceName.icmp("manon")) {
            m_voiceType = PVT_ALLIED_MANON;
        } else if (!sVoiceName.icmp("SAS")) {
            m_voiceType = PVT_ALLIED_SAS;
        } else if (!sVoiceName.icmp("pilot")) {
            m_voiceType = PVT_ALLIED_PILOT;
        } else if (!sVoiceName.icmp("army")) {
            m_voiceType = PVT_ALLIED_ARMY;
        } else if (!sVoiceName.icmp("ranger")) {
            m_voiceType = PVT_ALLIED_RANGER;
        } else if (!sVoiceName.icmp("axis1")) {
            m_voiceType = PVT_AXIS_AXIS1;
        } else if (!sVoiceName.icmp("axis2")) {
            m_voiceType = PVT_AXIS_AXIS2;
        } else if (!sVoiceName.icmp("axis3")) {
            m_voiceType = PVT_AXIS_AXIS3;
        } else if (!sVoiceName.icmp("axis4")) {
            m_voiceType = PVT_AXIS_AXIS4;
        } else if (!sVoiceName.icmp("axis5")) {
            m_voiceType = PVT_AXIS_AXIS5;
        } else {
            m_voiceType = PVT_NONE_SET;
        }
    }
}

void Player::GetTeamDialogPrefix(str& outPrefix)
{
    if (GetTeam() == TEAM_AXIS) {
        outPrefix = "axis_";
    } else {
        outPrefix = "allied_";
    }

    if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        switch (m_voiceType) {
        case PVT_ALLIED_AMERICAN:
            outPrefix += "american_";
            break;
        case PVT_ALLIED_BRITISH:
            outPrefix += "british_";
            break;
        case PVT_ALLIED_RUSSIAN:
            outPrefix += "russian_";
            break;
        case PVT_AXIS_START:
            outPrefix += "german_";
            break;
        case PVT_AXIS_ITALIAN:
            outPrefix += "italian_";
            break;
        default:
            if (GetTeam() == TEAM_AXIS) {
                outPrefix += "german_";
            } else {
                outPrefix += "american_";
            }
            break;
        }
    } else {
        switch (m_voiceType) {
        case PVT_ALLIED_AIRBORNE:
            outPrefix += "airborne_";
            break;

        case PVT_ALLIED_MANON:
            outPrefix += "manon_";
            break;

        case PVT_ALLIED_SAS:
            outPrefix += "sas_";
            break;

        case PVT_ALLIED_PILOT:
            outPrefix += "pilot_";
            break;

        case PVT_ALLIED_ARMY:
            outPrefix += "army_";
            break;

        case PVT_ALLIED_RANGER:
            outPrefix += "ranger_";
            break;

        case PVT_AXIS_AXIS1:
            outPrefix += "axis1_";
            break;

        case PVT_AXIS_AXIS2:
            outPrefix += "axis2_";
            break;

        case PVT_AXIS_AXIS3:
            outPrefix += "axis3_";
            break;

        case PVT_AXIS_AXIS4:
            outPrefix += "axis4_";
            break;

        case PVT_AXIS_AXIS5:
            outPrefix += "axis5_";
            break;

        default:
            if (dm_team != TEAM_AXIS) {
                outPrefix += "army_";
            } else {
                outPrefix += "axis4_";
            }
        }
    }
}

void Player::PlayInstantMessageSound(const char *name)
{
    str soundName;

    if (g_protocol < PROTOCOL_MOHTA_MIN) {
        gi.DPrintf2("Instant message sound isn't supported on protocol below version 15");
        return;
    }

    GetTeamDialogPrefix(soundName);

    soundName += name;

    gi.MSG_SetClient(client->ps.clientNum);
    gi.MSG_StartCGM(CGM_VOICE_CHAT);
    gi.MSG_WriteCoord(m_vViewPos[0]);
    gi.MSG_WriteCoord(m_vViewPos[1]);
    gi.MSG_WriteCoord(m_vViewPos[2]);
    gi.MSG_WriteBits(0, 1);
    gi.MSG_WriteBits(edict - g_entities, 6);
    gi.MSG_WriteString(soundName.c_str());
    gi.MSG_EndCGM();
}

void Player::EventDMMessage(Event *ev)
{
    static constexpr unsigned int MAX_SAY_TEXT_LENGTH = 400;

    int i;
    //int              iStringLength;
    int iMode = 0;
    str sToken;
    // Changed in OPM
    //  it's MAX_STRING_CHARS in mohaa
    // Add 1 character for the newline
    char             szPrintString[MAX_SAY_TEXT_LENGTH];
    const char      *pStartMessage = szPrintString;
    size_t           iStringLength;
    const char      *pTmpInstantMsg = "";
    qboolean         bInstaMessage  = qfalse;
    AliasListNode_t *pSoundAlias    = NULL;
    const char      *pszAliasname   = NULL;
    str              sAliasName;
    str              sRandomAlias;
    gentity_t       *ent;

    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }

    if (ev->NumArgs() <= 1) {
        return;
    }

    if (!Q_stricmp(client->pers.netname, "console")) {
        // Added in OPM
        //  Reserved name
        gi.Printf(
            "Client %d trying to send a message using a reserved name ('%s')\n",
            edict - g_entities,
            client->pers.netname
        );
        return;
    }

    sToken = ev->GetString(2);

    // Check for taunts
    if (sToken.length() == 3 && *sToken == '*' && sToken[1] > '0' && sToken[1] <= '9' && sToken[2] > '0'
        && sToken[2] <= '9') {
        unsigned int n1, n2;
        unsigned int globalTauntIndex;

        if (IsSpectator() || IsDead()) {
            // spectators or death players can't talk
            return;
        }

        if (edict->r.svFlags & SVF_NOCLIENT) {
            // Changed in OPM
            //  Don't send a voice chat message if the entity is not sent to client
            return;
        }

        if (!g_instamsg_allowed->integer) {
            // Added in OPM
            return;
        }

        if (g_instamsg_minDelay->integer > 0 && level.inttime < m_iInstantMessageTime + g_instamsg_minDelay->integer) {
            // Added in OPM
            return;
        }

        GetTeamDialogPrefix(sAliasName);
        if (g_target_game >= target_game_e::TG_MOHTT && sToken[1] == '6') {
            // Added in 2.30
            //  Liberation messages
            sAliasName += va("lib%c", (sToken[2] + '0'));
        } else {
            sAliasName += va("%c%c", (sToken[1] + '0'), (sToken[2] + '0'));
        }

        sRandomAlias = GetRandomAlias(sAliasName, &pSoundAlias);

        // find a random alias
        if (sRandomAlias.length() > 0) {
            pszAliasname = sRandomAlias.c_str();
        }

        if (!pszAliasname) {
            pszAliasname = gi.GlobalAlias_FindRandom(sAliasName, &pSoundAlias);
        }

        if (!pszAliasname || !pSoundAlias) {
            return;
        }

        n1 = sToken[1] - '1';
        n2 = sToken[2] - '1';

        if (g_protocol >= PROTOCOL_MOHTA_MIN) {
            if (n1 >= ARRAY_LEN(pInstantMsgEng) || n2 >= ARRAY_LEN(pInstantMsgEng[0])) {
                return;
            }

            pTmpInstantMsg   = pInstantMsgEng[n1][n2];
            globalTauntIndex = 4;
        } else {
            if (n1 >= ARRAY_LEN(pInstantMsgEng_ver6) || n2 >= ARRAY_LEN(pInstantMsgEng_ver6[0])) {
                return;
            }

            // fallback to old version
            pTmpInstantMsg   = pInstantMsgEng_ver6[n1][n2];
            globalTauntIndex = 3;
        }

        if (g_gametype->integer != GT_FFA) {
            if (n1 == globalTauntIndex) {
                // Taunts
                iMode = 0;
            } else {
                iMode = -1;
            }
        } else {
            iMode = 0;
        }

        bInstaMessage = qtrue;
    } else {
        if (!g_textmsg_allowed->integer) {
            // Added in OPM

            str errorString  = gi.LV_ConvertString("Message Error");
            str reasonString = gi.LV_ConvertString("Text chat is disabled on this server");

            gi.SendServerCommand(
                edict - g_entities,
                "print \"" HUD_MESSAGE_CHAT_WHITE "%s: %s.\n\"",
                errorString.c_str(),
                reasonString.c_str()
            );
            return;
        }

        if (g_textmsg_minDelay->integer > 0 && level.inttime < m_iTextChatTime + g_textmsg_minDelay->integer) {
            // Added in OPM
            return;
        }
    }

    if (bInstaMessage) {
        if (g_voiceChatTime->value > 0) {
            m_fTalkTime = g_voiceChatTime->value + level.time;
        }
        m_iInstantMessageTime = level.inttime;
    } else {
        iMode = ev->GetInteger(1);
        if (g_textChatTime->value > 0) {
            m_fTalkTime = g_textChatTime->value + level.time;
        }
        m_iTextChatTime = level.inttime;
    }

    Q_strncpyz(szPrintString, "print \"" HUD_MESSAGE_CHAT_WHITE, sizeof(szPrintString));

    if (m_bSpectator) {
        if (iMode <= 0) {
            Q_strcat(szPrintString, sizeof(szPrintString), gi.CL_LV_ConvertString("(spectator)"));
            Q_strcat(szPrintString, sizeof(szPrintString), " ");
        } else if (iMode <= game.maxclients) {
            ent = &g_entities[iMode - 1];

            if (ent->inuse && ent->entity && !static_cast<Player *>(ent->entity)->IsSpectator()) {
                str errorString = gi.LV_ConvertString("Message Error");
                str reasonString =
                    gi.LV_ConvertString("Spectators are not allowed to send private messages to non-spectators");

                gi.SendServerCommand(
                    edict - g_entities,
                    "print \"" HUD_MESSAGE_CHAT_WHITE "%s: %s.\n\"",
                    errorString.c_str(),
                    reasonString.c_str()
                );
                return;
            }
        }
    } else if (IsDead() || m_bTempSpectator) {
        if (iMode <= 0) {
            Q_strcat(szPrintString, sizeof(szPrintString), gi.CL_LV_ConvertString("(dead)"));
            Q_strcat(szPrintString, sizeof(szPrintString), " ");
        } else if (iMode <= game.maxclients) {
            ent = &g_entities[iMode - 1];

            if (ent->inuse && ent->entity && !static_cast<Player *>(ent->entity)->IsSpectator()) {
                str errorString = gi.LV_ConvertString("Message Error");
                str reasonString =
                    gi.LV_ConvertString("Dead players are not allowed to send private messages to active players");

                gi.SendServerCommand(
                    edict - g_entities,
                    "print \"" HUD_MESSAGE_CHAT_WHITE "%s: %s.\n\"",
                    errorString.c_str(),
                    reasonString.c_str()
                );
                return;
            }
        }
    } else if (iMode < 0) {
        Q_strcat(szPrintString, sizeof(szPrintString), gi.CL_LV_ConvertString("(team)"));
        Q_strcat(szPrintString, sizeof(szPrintString), " ");
    } else if (iMode > 0) {
        Q_strcat(szPrintString, sizeof(szPrintString), gi.CL_LV_ConvertString("(private)"));
        Q_strcat(szPrintString, sizeof(szPrintString), " ");
    } else {
        // Added in OPM
        //  Specify that the client is talking to everyone
        //  This was also a feature of Daven's fixes
        Q_strcat(szPrintString, sizeof(szPrintString), gi.CL_LV_ConvertString("(all)"));
        Q_strcat(szPrintString, sizeof(szPrintString), " ");
    }

    Q_strcat(szPrintString, sizeof(szPrintString), client->pers.netname);

    if (bInstaMessage) {
        Q_strcat(szPrintString, sizeof(szPrintString), ": ");
        Q_strcat(szPrintString, sizeof(szPrintString), gi.LV_ConvertString(pTmpInstantMsg));

        pStartMessage = pTmpInstantMsg;
    } else {
        bool met_comment = false;

        Q_strcat(szPrintString, sizeof(szPrintString), ":");

        // Added in OPM.
        //  Checks for comments in string (as COM_Parse will parse them)
        //  This was fixed in 2.0 but make the fix compatible with older versions
        if (g_protocol < protocol_e::PROTOCOL_MOHTA_MIN && strstr(client->pers.netname, "/*")) {
            met_comment = true;
        }

        pStartMessage = szPrintString + strlen(szPrintString);
        if (ev->NumArgs() > 1) {
            pStartMessage++;
        }

        for (i = 2; i <= ev->NumArgs(); i++) {
            sToken = ev->GetString(i);
            // Added in 2.40
            //  Special battle language tokens
            //  So players can easily tell their position, health, etc.
            sToken = TranslateBattleLanguageTokens(sToken);

            if (met_comment && strstr(sToken, "*/")) {
                // ignore messages containing comments
                return;
            }

            Q_strcat(szPrintString, sizeof(szPrintString), " ");
            Q_strcat(szPrintString, sizeof(szPrintString), gi.LV_ConvertString(sToken));

            iStringLength = strlen(szPrintString);
            if (iStringLength + sToken.length() > (ARRAY_LEN(szPrintString) - 1)) {
                break;
            }
        }
    }

    // ignore names containing comments
    if (g_protocol < protocol_e::PROTOCOL_MOHTA_MIN) {
        if (strstr(client->pers.netname, "//")
            || (strstr(client->pers.netname, "/*") && strstr(client->pers.netname, "*/"))) {
            return;
        }
    }

    if (iMode == 0) {
        //
        // everyone
        //

        if (!bInstaMessage) {
            Event          event;
            ScriptVariable result;
            // sent to everyone (not a team)
            event.AddString(pStartMessage);
            event.AddInteger(false);

            result = scriptDelegate_textMessage.Trigger(this, event);
            if (result.HasValue()) {
                // Filtered out by a script
                G_PrintfClient(edict, "says @all (filtered out): %s\n", pStartMessage);

                if (result.IsString()) {
                    const str value = result.stringValue();
                    gi.SendServerCommand(
                        edict - g_entities, "print \"" HUD_MESSAGE_CHAT_WHITE "Script reply: %s\n\"", value.c_str()
                    );
                    return;
                } else if (!result.booleanValue()) {
                    return;
                }
            }
        }

        // Added in OPM
        if (bInstaMessage) {
            G_PrintfClient(edict, "shouts @all: %s\n", pStartMessage);
        } else {
            G_PrintfClient(edict, "says @all: %s\n", pStartMessage);
        }

        if (!IsSpectator() || g_spectate_allow_full_chat->integer) {
            for (i = 0; i < game.maxclients; i++) {
                ent = &g_entities[i];

                if (!ent->inuse || !ent->entity) {
                    continue;
                }

                gi.SendServerCommand(i, "%s\n", szPrintString);

                if (bInstaMessage) {
                    gi.MSG_SetClient(i);
                    gi.MSG_StartCGM(BG_MapCGMToProtocol(g_protocol, CGM_VOICE_CHAT));
                    gi.MSG_WriteCoord(m_vViewPos[0]);
                    gi.MSG_WriteCoord(m_vViewPos[1]);
                    gi.MSG_WriteCoord(m_vViewPos[2]);
                    gi.MSG_WriteBits(qtrue, 1);
                    gi.MSG_WriteBits(edict - g_entities, 6);
                    gi.MSG_WriteString(sAliasName.c_str());
                    gi.MSG_EndCGM();
                }
            }
        } else {
            //
            // send a message to spectators
            //
            for (i = 0; i < game.maxclients; i++) {
                ent = &g_entities[i];

                if (!ent->inuse || !ent->entity) {
                    continue;
                }

                if (!static_cast<Player *>(ent->entity)->IsSpectator()) {
                    continue;
                }

                gi.SendServerCommand(i, "%s\n", szPrintString);
            }
        }
    } else if (iMode < 0) {
        //
        // team message
        //

        if (!bInstaMessage) {
            Event          event;
            ScriptVariable result;
            // sent to team
            event.AddString(pStartMessage);
            event.AddInteger(true);

            result = scriptDelegate_textMessage.Trigger(this, event);
            if (result.HasValue()) {
                // Filtered out by a script
                G_PrintfClient(edict, "says @team (filtered out): %s\n", pStartMessage);

                if (result.IsString()) {
                    const str value = result.stringValue();
                    gi.SendServerCommand(
                        edict - g_entities, "print \"" HUD_MESSAGE_CHAT_WHITE "Script reply: %s\n\"", value.c_str()
                    );
                    return;
                } else if (!result.booleanValue()) {
                    return;
                }
            }
        }

        // Added in OPM
        if (bInstaMessage) {
            G_PrintfClient(edict, "shouts @team: %s\n", pStartMessage);
        } else {
            G_PrintfClient(edict, "says @team: %s\n", pStartMessage);
        }

        if (IsSpectator()) {
            for (i = 0; i < game.maxclients; i++) {
                ent = &g_entities[i];

                if (!ent->inuse || !ent->entity) {
                    continue;
                }

                if (!static_cast<Player *>(ent->entity)->IsSpectator()) {
                    continue;
                }

                gi.SendServerCommand(i, "%s\n", szPrintString);
            }
        } else {
            for (i = 0; i < game.maxclients; i++) {
                bool bSameTeam;

                ent = &g_entities[i];

                if (!ent->inuse || !ent->entity) {
                    continue;
                }

                bSameTeam = static_cast<Player *>(ent->entity)->GetTeam() == GetTeam();
                if (bSameTeam) {
                    gi.SendServerCommand(i, "%s\n", szPrintString);
                }

                if (bInstaMessage) {
                    gi.MSG_SetClient(i);
                    gi.MSG_StartCGM(BG_MapCGMToProtocol(g_protocol, CGM_VOICE_CHAT));
                    gi.MSG_WriteCoord(m_vViewPos[0]);
                    gi.MSG_WriteCoord(m_vViewPos[1]);
                    gi.MSG_WriteCoord(m_vViewPos[2]);
                    gi.MSG_WriteBits(!bSameTeam, 1);
                    gi.MSG_WriteBits(edict - g_entities, 6);
                    gi.MSG_WriteString(sAliasName.c_str());
                    gi.MSG_EndCGM();
                }
            }
        }
    } else if (iMode <= game.maxclients) {
        ent = &g_entities[iMode - 1];

        if (!ent->inuse || !ent->entity) {
            str errorString  = gi.LV_ConvertString("Message Error");
            str reasonString = gi.LV_ConvertString("is not a connected client");

            gi.SendServerCommand(
                edict - g_entities,
                "print \"" HUD_MESSAGE_CHAT_WHITE "%s: %i %s.\n\"",
                errorString.c_str(),
                iMode,
                reasonString.c_str()
            );
            return;
        }

        // Added in OPM
        if (bInstaMessage) {
            G_PrintfClient(edict, "shouts @#%d: %s\n", iMode - 1, pStartMessage);
        } else {
            G_PrintfClient(edict, "says @#%d: %s\n", iMode - 1, pStartMessage);
        }

        gi.SendServerCommand(iMode - 1, "%s\n", szPrintString);

        if (ent->entity != this) {
            gi.SendServerCommand(
                edict - g_entities,
                "print \"" HUD_MESSAGE_CHAT_WHITE "%s %i:\n\"",
                gi.LV_ConvertString("Message to player"),
                iMode
            );
            gi.SendServerCommand(edict - g_entities, "%s\n", szPrintString);
        }
    } else {
        str errorString  = gi.LV_ConvertString("Message Error");
        str reasonString = gi.LV_ConvertString("is a bad client number");

        gi.SendServerCommand(
            edict - g_entities,
            "print \"" HUD_MESSAGE_CHAT_WHITE "%s: %i %s.\n\"",
            errorString.c_str(),
            iMode,
            reasonString.c_str()
        );
        return;
    }
}

str Player::GetBattleLanguageCondition() const
{
    int healthRatio;

    if (health <= 0) {
        return "dead";
    }

    if (health >= max_health) {
        return "just peachy";
    }

    healthRatio = (health * 5.f) / max_health;
    switch (healthRatio) {
    case 0:
        return "almost dead";
    case 1:
        return "severely wounded";
    case 2:
        return "wounded";
    case 3:
        return "slightly wounded";
    case 4:
    default:
        return "pretty good";
    }
}

str Player::GetBattleLanguageDirection() const
{
    int dir = ((m_vViewAng.y - world->m_fNorth) + 22.5f + 360.f) / 45.f;
    switch (dir % 8) {
    case 0:
        return "North";
    case 1:
        return "North West";
    case 2:
        return "West";
    case 3:
        return "South West";
    case 4:
        return "South";
    case 5:
        return "South East";
    case 6:
        return "East";
    case 7:
        return "North East";
    default:
        return "???";
    }
}

str Player::GetBattleLanguageLocation() const
{
    return gi.CL_LV_ConvertString(level.GetDMLocation(m_vViewPos).c_str());
}

str Player::GetBattleLanguageLocalFolks()
{
    static char buf[256];
    char       *p;
    char       *curP;
    size_t      remaining;
    size_t      length;
    Player     *pPlayer;
    Player     *pFolk;
    gentity_t  *ent;
    int         i;

    remaining = ARRAY_LEN(buf) - 1;
    p         = buf;
    curP      = NULL;
    pFolk     = NULL;

    for (i = 0; i < game.maxclients; i++) {
        ent = &g_entities[i];
        if (!ent->inuse || !ent->entity) {
            continue;
        }

        pPlayer = static_cast<Player *>(ent->entity);
        if (pPlayer != this && pPlayer->GetTeam() == GetTeam() && CanSee(pPlayer, 360, 1600, false)) {
            if (p != buf) {
                if (remaining < 2) {
                    // No more space remaining
                    break;
                }

                Q_strncpyz(p, ", ", sizeof(buf) - (p - buf));
                p += 2;
                curP = p;
                remaining -= 2;
            }

            length = strlen(client->pers.netname);
            if (remaining < length) {
                break;
            }

            Q_strncpyz(p, client->pers.netname, sizeof(buf) - (p - buf));
            p += length;
            remaining -= length;
            pFolk = pPlayer;
        }
    }

    if (curP && remaining >= 2) {
        Q_strncpyz(curP, "and ", sizeof(buf) - (curP - buf));
        Q_strncpyz(curP + strlen(curP), pFolk->client->pers.netname, sizeof(buf) - (curP + strlen(curP) - buf));
    } else if (!pFolk) {
        return "nobody";
    }

    return buf;
}

str Player::GetBattleLanguageWeapon() const
{
    return GetCurrentDMWeaponType().c_str();
}

str Player::GetBattleLanguageDistance() const
{
    Vector  vStart, vEnd;
    Vector  vForward;
    trace_t trace;
    float   dist;

    vStart = m_vViewPos;
    AngleVectors(m_vViewAng, vForward, NULL, NULL);

    vEnd = vStart + vForward * 10240;

    trace = G_Trace(
        vStart,
        vec_zero,
        vec_zero,
        vEnd,
        static_cast<const Entity *>(this),
        MASK_BATTLELANGUAGE,
        qfalse,
        "Player::GetBattleLanguageDistance"
    );

    dist = (vStart - trace.endpos).length();

    if (g_qunits_to_feet->integer) {
        return GetBattleLanguageDistanceFeet(dist);
    } else {
        return GetBattleLanguageDistanceMeters(dist);
    }
}

str Player::GetBattleLanguageDistanceMeters(float dist) const
{
    int meters;

    meters = (int)((dist + 26.f) / 52.f);
    if (meters >= 5) {
        if (meters < 21) {
            meters = 5 * ((meters + 2) / 5);
        } else if (meters < 101) {
            meters = 10 * ((meters + 5) / 10);
        } else {
            meters = 25 * ((meters + 12) / 25);
        }
    }

    return va("%d meters", meters);
}

str Player::GetBattleLanguageDistanceFeet(float dist) const
{
    int ft;

    ft = (int)((dist + 26.f) / 52.f);
    if (ft >= 11) {
        if (ft < 51) {
            ft = 5 * ((ft + 2) / 5);
        } else if (ft < 251) {
            ft = 10 * ((ft + 5) / 10);
        } else {
            ft = 25 * ((ft + 12) / 25);
        }
    }

    return va("%d feet", ft);
}

str Player::GetBattleLanguageTarget() const
{
    Vector  vStart, vEnd;
    Vector  vForward;
    trace_t trace;

    vStart = m_vViewPos;
    AngleVectors(m_vViewAng, vForward, NULL, NULL);

    vEnd = vStart + vForward * 10240;

    trace = G_Trace(
        vStart,
        vec_zero,
        vec_zero,
        vEnd,
        static_cast<const Entity *>(this),
        MASK_BATTLELANGUAGE,
        qfalse,
        "Player::GetBattleLanguageDistance"
    );

    if (!trace.ent) {
        return "something";
    }

    if (!trace.ent->entity || trace.ent->entity == world) {
        return "something";
    }

    if (trace.ent->entity->IsSubclassOfPlayer()) {
        Player *pPlayer = static_cast<Player *>(trace.ent->entity);
        return pPlayer->client->pers.netname;
    }

    if (trace.ent->entity->IsSubclassOfSentient()) {
        return "someone";
    }

    return "something";
}

str Player::TranslateBattleLanguageTokens(const char *string)
{
    str token;
    int type;

    if (!g_chat_expansions->integer) {
        return string;
    }

    if (!string) {
        return str();
    }

    if (string[0] != '$') {
        return string;
    }

    type = string[1];
    if (!type || string[2]) {
        return string;
    }

    switch (type) {
    case 'a':
        token = GetBattleLanguageTarget();
        break;
    case 'c':
        token = GetBattleLanguageCondition();
        break;
    case 'd':
        token = GetBattleLanguageDirection();
        break;
    case 'l':
        token = GetBattleLanguageLocation();
        break;
    case 'n':
        token = GetBattleLanguageLocalFolks();
        break;
    case 'r':
        token = GetBattleLanguageDistance();
        break;
    case 'w':
        token = GetBattleLanguageWeapon();
        break;
    default:
        return string;
    }

    return gi.LV_ConvertString(token);
}

void Player::EventIPrint(Event *ev)
{
    str      sString = ev->GetString(1);
    qboolean iBold   = qfalse;

    if (ev->NumArgs() > 1) {
        iBold = ev->GetInteger(2);
    }

    if (iBold) {
        gi.SendServerCommand(
            edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", gi.LV_ConvertString(sString.c_str())
        );
    } else {
        gi.SendServerCommand(
            edict - g_entities, "print \"" HUD_MESSAGE_YELLOW "%s\n\"", gi.LV_ConvertString(sString.c_str())
        );
    }
}

void Player::SetViewangles(Event *ev)
{
    SetViewAngles(ev->GetVector(1));
}

void Player::GetViewangles(Event *ev)
{
    ev->AddVector(GetVAngles());
}

void Player::EventGetUseHeld(Event *ev)
{
    ev->AddInteger((buttons & BUTTON_USE) ? true : false);
}

void Player::EventGetFireHeld(Event *ev)
{
    ev->AddInteger(buttons & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT) ? qtrue : qfalse);
}

void Player::EventGetPrimaryFireHeld(Event *ev)
{
    ev->AddInteger(buttons & BUTTON_ATTACKLEFT ? true : false);
}

void Player::EventGetSecondaryFireHeld(Event *ev)
{
    ev->AddInteger(buttons & BUTTON_ATTACKRIGHT ? true : false);
}

void Player::BeginTempSpectator(void)
{
    m_bTempSpectator = true;
    Spectator();
}

void Player::EndSpectator(void)
{
    m_bSpectator     = false;
    m_bTempSpectator = false;

    client->ps.pm_flags &= ~(PMF_SPECTATING | PMF_SPECTATE_FOLLOW);
}

void Player::EventGetReady(Event *ev)
{
    ev->AddInteger(m_bReady);
}

void Player::EventSetReady(Event *ev)
{
    if (m_bReady) {
        return;
    }

    m_bReady = true;
    gi.Printf("%s is ready\n", client->pers.netname);
}

void Player::EventSetNotReady(Event *ev)
{
    if (!m_bReady) {
        return;
    }

    m_bReady = false;
    gi.Printf("%s is not ready\n", client->pers.netname);
}

void Player::EventGetDMTeam(Event *ev)
{
    if (dm_team == TEAM_FREEFORALL) {
        ev->AddConstString(STRING_FREEFORALL);
    } else if (dm_team == TEAM_AXIS) {
        ev->AddConstString(STRING_AXIS);
    } else if (dm_team == TEAM_ALLIES) {
        ev->AddConstString(STRING_ALLIES);
    } else if (dm_team == TEAM_SPECTATOR) {
        ev->AddConstString(STRING_SPECTATOR);
    } else {
        ScriptError("dmteam is invalid in single player");
    }
}

void Player::EventGetNetName(Event *ev)
{
    ev->AddString(client->pers.netname);
}

void Player::EventSetViewModelAnim(Event *ev)
{
    str      anim;
    int      force_restart = 0;
    qboolean bfullanim     = 0;

    anim = ev->GetString(1);

    if (ev->NumArgs() > 1) {
        force_restart = ev->GetInteger(2);
    }

    if (ev->NumArgs() > 2) {
        bfullanim = ev->GetInteger(3);
    }

    ViewModelAnim(anim, force_restart, bfullanim);
}

void Player::FullHeal(Event *ev)
{
    if (IsDead()) {
        if (!ev->IsFromScript()) {
            HUDPrint("TESTING:  Cannot resurrect yourself with the fullheal.\n");
        }
    } else {
        if (!ev->IsFromScript()) {
            HUDPrint("TESTING:  You used the fullheal.\n");
        }

        health = max_health;
    }
}

void Player::RemoveFromVehiclesAndTurretsInternal(void)
{
    if (m_pVehicle) {
        Event *event;

        m_pVehicle->flags &= ~FL_GODMODE;

        event = new Event(EV_Use);
        event->AddEntity(this);
        m_pVehicle->ProcessEvent(event);
    } else if (m_pTurret) {
        m_pTurret->TurretUsed(this);
    }
}

void Player::RemoveFromVehiclesAndTurrets(void)
{
    Weapon *activeWeap = GetActiveWeapon(WEAPON_MAIN);
    if (activeWeap && activeWeap->IsCarryableTurret()) {
        CarryableTurret *pTurret = static_cast<CarryableTurret *>(activeWeap);
        pTurret->DropTurret(NULL);
    }

    if (!m_pVehicle && !m_pTurret) {
        return;
    }

    if (m_pVehicle && m_pVehicle->isLocked()) {
        m_pVehicle->UnLock();

        if (m_pTurret && m_pTurret->IsSubclassOfVehicleTurretGun()) {
            VehicleTurretGun *turret = (VehicleTurretGun *)m_pTurret.Pointer();

            if (turret->isLocked()) {
                turret->UnLock();
                RemoveFromVehiclesAndTurretsInternal();
                turret->Lock();
            } else {
                RemoveFromVehiclesAndTurretsInternal();
            }
        } else {
            RemoveFromVehiclesAndTurretsInternal();
        }

        // the vehicle might have been modified
        if (m_pVehicle) {
            m_pVehicle->Lock();
        }
    } else if (m_pTurret && m_pTurret->IsSubclassOfVehicleTurretGun()) {
        VehicleTurretGun *turret = (VehicleTurretGun *)m_pTurret.Pointer();

        if (turret->isLocked()) {
            turret->UnLock();
            RemoveFromVehiclesAndTurretsInternal();

            // the turret might have been modified
            if (m_pTurret) {
                turret->Lock();
            }
        } else {
            RemoveFromVehiclesAndTurretsInternal();
        }
    } else {
        RemoveFromVehiclesAndTurretsInternal();
    }
}

void Player::EventEnterIntermission(Event *ev)
{
    if (!level.intermissiontime) {
        return;
    }

    if (level.intermissiontype == TRANS_BSP) {
        G_HideScores(this);
        return;
    }

    G_DisplayScores(this);

    if (level.intermissiontype == TRANS_MISSION_FAILED || IsDead()) {
        gi.cvar_set("g_success", "0");
        gi.cvar_set("g_failed", "1");
    } else {
        gi.cvar_set("g_success", "1");
        gi.cvar_set("g_failed", "0");
    }
}

bool Player::BlocksAIMovement()
{
    return false;
}

void Player::EventSetPerferredWeapon(Event *ev)
{
    m_sPerferredWeaponOverride = ev->GetString(1);
}

void Player::SetMouthAngle(Event *ev)
{
    int    tag_num;
    float  angle_percent;
    Vector mouth_angles;

    angle_percent = ev->GetFloat(1);

    if (angle_percent < 0) {
        angle_percent = 0;
    }

    if (angle_percent > 1) {
        angle_percent = 1;
    }

    tag_num = gi.Tag_NumForName(edict->tiki, "tag_mouth");

    if (tag_num != -1) {
        SetControllerTag(MOUTH_TAG, tag_num);

        mouth_angles        = vec_zero;
        mouth_angles[PITCH] = max_mouth_angle * angle_percent;

        SetControllerAngles(MOUTH_TAG, mouth_angles);
    }
}

int Player::GetMoveResult(void)
{
    return moveresult;
}

qboolean Player::CheckCanSwitchTeam(teamtype_t team)
{
    float startTime;

    startTime = dmManager.GetMatchStartTime();

    if (startTime >= 0.0f && (level.time - startTime) > 30.0
        && (level.time - m_fTeamSelectTime) < g_teamswitchdelay->integer) {
        int seconds = g_teamswitchdelay->integer - (level.time - m_fTeamSelectTime);

        gi.SendServerCommand(
            edict - g_entities,
            "print \"" HUD_MESSAGE_WHITE "%s %i %s\n\"",
            gi.LV_ConvertString("Cannot change teams again for another"),
            seconds + 1,
            gi.LV_ConvertString("seconds")
        );
        if (PA_SelectFlow()) {
            /* The team menu already popped itself; a console
               print alone reads as "team select does nothing". */
            gi.centerprintf(
                edict, "%s %i %s",
                gi.LV_ConvertString("Cannot change teams again for another"),
                seconds + 1, gi.LV_ConvertString("seconds"));
        }
        return qfalse;
    }

    // Added in OPM
    //  Check and prevent joining the team with the highest number of players
    if (g_teambalance->integer && g_gametype->integer >= GT_TEAM && !dmManager.WaitingForPlayers()) {
        DM_Team *pNewTeam = dmManager.GetTeam(team);
        int      i;

        for (i = 0; i < 2; i++) {
            DM_Team *pTeam          = dmManager.GetTeam((teamtype_t)(TEAM_ALLIES + i));
            int      numTeamPlayers = pTeam->m_players.NumObjects();

            if (pTeam->m_players.IndexOfObject(this)) {
                // Don't count the current player
                numTeamPlayers--;
            }

            if (pNewTeam->m_players.NumObjects() > numTeamPlayers) {
                const char *message =
                    gi.LV_ConvertString("This team is full. Choose the team that has the lowest number of players.");

                gi.SendServerCommand(edict - g_entities, "print \"" HUD_MESSAGE_WHITE "%s\n\"", message);
                gi.centerprintf(edict, message);

                gi.PrintfClient(edict - g_entities, "cannot join a full team (%s)\n", pTeam->m_teamname.c_str());
                return qfalse;
            }
        }
    }

    return qtrue;
}

qboolean Player::ViewModelAnim(str anim, qboolean force_restart, qboolean bFullAnim)
{
    Unregister(STRING_VIEWMODELANIM_DONE);

    if (client == NULL) {
        return true;
    }

    int            viewModelAnim;
    playerState_t *playerState = &client->ps;
    Weapon        *weapon;

    if (!anim.length()) {
        anim = "";
    }

    // Copy the item prefix and the anim name
    weapon = GetActiveWeapon(WEAPON_MAIN);

    if (!Q_stricmp(anim, "charge")) {
        viewModelAnim = VM_ANIM_CHARGE;
    } else if (!Q_stricmp(anim, "fire")) {
        viewModelAnim = VM_ANIM_FIRE;
    } else if (!Q_stricmp(anim, "fire_secondary")) {
        viewModelAnim = VM_ANIM_FIRE_SECONDARY;
    } else if (!Q_stricmp(anim, "rechamber")) {
        viewModelAnim = VM_ANIM_RECHAMBER;
    } else if (!Q_stricmp(anim, "reload")) {
        viewModelAnim = VM_ANIM_RELOAD;
    } else if (!Q_stricmp(anim, "reload_single")) {
        viewModelAnim = VM_ANIM_RELOAD_SINGLE;
    } else if (!Q_stricmp(anim, "reload_end")) {
        viewModelAnim = VM_ANIM_RELOAD_END;
    } else if (!Q_stricmp(anim, "pullout")) {
        viewModelAnim = VM_ANIM_PULLOUT;
    } else if (!Q_stricmp(anim, "putaway")) {
        viewModelAnim = VM_ANIM_PUTAWAY;
    } else if (!Q_stricmp(anim, "ladderstep")) {
        viewModelAnim = VM_ANIM_LADDERSTEP;
    } else {
        if (!Q_stricmp(anim, "idle")) {
            viewModelAnim = VM_ANIM_IDLE;
        } else if (!Q_stricmp(anim, "idle0")) {
            viewModelAnim = VM_ANIM_IDLE_0;
        } else if (!Q_stricmp(anim, "idle1")) {
            viewModelAnim = VM_ANIM_IDLE_1;
        } else if (!Q_stricmp(anim, "idle2")) {
            viewModelAnim = VM_ANIM_IDLE_2;
        } else {
            // Defaults to idle
            viewModelAnim = VM_ANIM_IDLE;
        }

        //
        // check the fire movement speed if the weapon has a max fire movement
        //
        if (weapon && weapon->m_fMaxFireMovement < 1) {
            float length;

            length = velocity.length();
            if (length / sv_runspeed->value > ((weapon->m_fMaxFireMovement * weapon->m_fMovementSpeed) + 0.1f)) {
                // Set the view model animation to disabled
                viewModelAnim = VM_ANIM_DISABLED;
            }
        }
    }

    if (viewModelAnim != playerState->iViewModelAnim || force_restart) {
        playerState->iViewModelAnimChanged = (playerState->iViewModelAnimChanged + 1) & 3;
    }

    playerState->iViewModelAnim = viewModelAnim;

    if (!weapon) {
        weapon = newActiveWeapon.weapon;
    }

#ifdef OPM_FEATURES
    if (weapon) {
        m_sVMAcurrent = GetItemPrefix(weapon->getName()) + str("_") + anim;
    } else {
        m_sVMAcurrent = "unarmed_" + anim;
    }

    m_sVMcurrent = anim;

    if (m_fpsTiki && gi.Anim_NumForName(m_fpsTiki, m_sVMAcurrent) < 0) {
        //gi.DPrintf("WARNING: Invalid view model anim \"%s\"\n", m_sVMAcurrent.c_str());
    }

    animDoneVM = false;

    m_fVMAtime = 0;
#endif

    return true;
}

void Player::FindAlias(str& output, str name, AliasListNode_t **node)
{
    const char *alias = gi.Alias_FindRandom(edict->tiki, name, node);

    if (alias == NULL) {
        alias = gi.GlobalAlias_FindRandom(name, node);
    }

    if (alias != NULL) {
        output = alias;
    }
}

bool Player::HasVotedYes() const
{
    return voted;
}

bool Player::HasVotedNo() const
{
    return !voted;
}

void Player::TickSprint()
{
    if (last_ucmd.buttons & BUTTON_RUN && last_ucmd.forwardmove) {
        if (!m_fLastSprintTime) {
            m_fLastSprintTime = level.time;
        }
    } else {
        m_fLastSprintTime = 0;
    }

    if (last_ucmd.rightmove || last_ucmd.upmove) {
        m_fLastSprintTime = 0;
    }
}

float Player::GetRunSpeed() const
{
    float sprintTime;
    float sprintMult;

    sprintTime = sv_sprinttime->value;
    sprintMult = sv_sprintmult->value;
    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        sprintTime = sv_sprinttime_dm->value;
        sprintMult = sv_sprintmult_dm->value;
    }

    if (sv_sprinton->integer == 1 && m_fLastSprintTime && (level.time - m_fLastSprintTime) > sprintTime) {
        return sv_runspeed->value * sprintMult;
    } else {
        return sv_runspeed->value;
    }
}

void Player::FireWeapon(int number, firemode_t mode)
{
    if (m_pVehicle || m_pTurret) {
        return;
    }

    if (G_GetWeaponCommand(last_ucmd.buttons)) {
        // Added in OPM
        //  If there is a weapon command (like DROP), then just don't fire
        //  this prevent tricky behaviors, like silent firing
        return;
    }

    Sentient::FireWeapon(number, mode);

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        //
        // Make sure to remove the player's invulnerability
        //
        CancelInvulnerable();
    }
}

void Player::SetInvulnerable()
{
    if (IsInvulnerable()) {
        return;
    }

    if (!sv_invulnerabletime->integer) {
        return;
    }

    if (gi.Cvar_Get("g_invulnoverride", "0", 0)->integer == 1) {
        return;
    }

    if (IsDead()) {
        return;
    }

    if (IsSpectator() || GetTeam() == TEAM_SPECTATOR) {
        return;
    }

    //
    // The player can now be invulnerable
    //
    takedamage                   = DAMAGE_NO;
    m_iInvulnerableTimeRemaining = sv_invulnerabletime->integer;
    m_fLastInvulnerableTime      = level.time;
    m_fInvulnerableTimeElapsed   = level.time;

    TickInvulnerable();
}

void Player::TickInvulnerable()
{
    if (m_iInvulnerableTimeRemaining >= 0 && level.time >= m_fInvulnerableTimeElapsed) {
        if (m_iInvulnerableTimeRemaining) {
            m_fInvulnerableTimeElapsed++;
        } else {
            SetVulnerable();
            m_fInvulnerableTimeElapsed = 0;
        }

        m_iInvulnerableTimeRemaining--;
    }
}

void Player::SetVulnerable()
{
    if (IsInvulnerable()) {
        takedamage              = DAMAGE_AIM;
        m_fLastInvulnerableTime = 0;
    }
}

bool Player::IsInvulnerable()
{
    return m_fLastInvulnerableTime != 0;
}

void Player::CancelInvulnerable()
{
    if (IsInvulnerable()) {
        SetVulnerable();
        m_iInvulnerableTimeRemaining = -1;
        gi.centerprintf(edict, " ");
    }
}

void Player::InitInvulnerable()
{
    m_fLastInvulnerableTime      = 0;
    m_iInvulnerableTimeRemaining = -1;
}

void Player::TickTeamSpawn()
{
    int timeLeft;

    if (!IsSpectator() && !IsDead()) {
        // Player is alive
        return;
    }

    if (GetTeam() == TEAM_SPECTATOR) {
        // Didn't join a team
        return;
    }

    //
    // Fixed in 2.30
    //  Players can spawn only with a valid primary weapon
    //
    if (!IsPrimaryWeaponValid()) {
        return;
    }

    timeLeft = dmManager.GetTeamSpawnTimeLeft();
    if (timeLeft == -1) {
        // No spawn interval
        m_fSpawnTimeLeft = 0;
        return;
    }

    if (timeLeft == m_fSpawnTimeLeft) {
        return;
    }

    //
    // A new second was elapsed
    //

    if (m_bReadyToRespawn) {
        // The player can now spawn at any time
        m_fSpawnTimeLeft = 0;
        return;
    }

    m_fSpawnTimeLeft = timeLeft;
    if (timeLeft) {
        if (AllowTeamRespawn()) {
            const char *string;

            if (timeLeft == 1) {
                string = va("Next respawn in 1 second");
            } else {
                string = va("Next respawn in %d seconds", timeLeft);
            }

            gi.centerprintf(edict, string);
        }
    } else if (m_bRespawnWhenReady && AllowTeamRespawn()) {
        m_bRespawnWhenReady = false;
        m_bDeathSpectator   = false;
        EndSpectator();

        PostEvent(EV_Player_Respawn, 0);
    } else {
        m_bReadyToRespawn = true;
    }
}

bool Player::ShouldForceSpectatorOnDeath() const
{
    return dmManager.GetTeamSpawnTimeLeft() > 0;
}

bool Player::HasVehicle() const
{
    return m_pVehicle != NULL;
}

void Player::setContentsSolid()
{
    edict->r.contents = CONTENTS_BODY;
}

void Player::UserSelectWeapon(bool bWait)
{
    nationality_t nationality;
    char          buf[256];

    if (PA_IsPacificMap() && g_gametype->integer != GT_SINGLE_PLAYER) {
        /* Retail PA class+weapon menu for the player's side
           (SelectCombatClass / SelectCombatClass_axis in
           pak5 dm_combatclassselect[_axis].urc).  Also tell
           the client which side, for the generic
           pushmenu_weaponselect translation. */
        gi.SendServerCommand(
            edict - g_entities,
            "stufftext \"set ui_player_team_axis %i; set ui_player_team_allies %i; "
            "pushmenu %s\"",
            GetTeam() == TEAM_AXIS ? 1 : 0,
            GetTeam() == TEAM_AXIS ? 0 : 1,
            GetTeam() == TEAM_AXIS ? "SelectCombatClass_axis" : "SelectCombatClass");
        return;
    }

    if (g_protocol < PROTOCOL_MOHTA_MIN) {
        //
        // nationality was first introduced in 2.0
        //
        if (bWait) {
            gi.SendServerCommand(edict - g_entities, "stufftext \"wait 250;pushmenu_weaponselect\"");
        } else {
            gi.SendServerCommand(edict - g_entities, "stufftext \"pushmenu_weaponselect\"");
        }
        return;
    }

    if (GetTeam() == TEAM_AXIS) {
        nationality = GetPlayerAxisTeamType(client->pers.dm_playergermanmodel);
    } else {
        nationality = GetPlayerAlliedTeamType(client->pers.dm_playermodel);
    }

    if (bWait) {
        Q_strncpyz(buf, "stufftext \"wait 250;pushmenu ", sizeof(buf));
    } else {
        Q_strncpyz(buf, "stufftext \"pushmenu ", sizeof(buf));
    }

    if (dmflags->integer & DF_WEAPON_NO_RIFLE && dmflags->integer & DF_WEAPON_NO_SNIPER
        && dmflags->integer & DF_WEAPON_NO_SMG && dmflags->integer & DF_WEAPON_NO_MG
        && dmflags->integer & DF_WEAPON_NO_ROCKET && dmflags->integer & DF_WEAPON_NO_SHOTGUN
        && dmflags->integer & DF_WEAPON_NO_LANDMINE && !QueryLandminesAllowed()) {
        gi.cvar_set("dmflags", va("%i", dmflags->integer & ~DF_WEAPON_NO_RIFLE));
        Com_Printf("No valid weapons -- re-allowing the rifle\n");
        Q_strncpyz(client->pers.dm_primary, "rifle", sizeof(client->pers.dm_primary));
    }

    switch (nationality) {
    case NA_BRITISH:
        Q_strcat(buf, sizeof(buf), "SelectPrimaryWeapon_british\"");
        break;
    case NA_RUSSIAN:
        Q_strcat(buf, sizeof(buf), "SelectPrimaryWeapon_russian\"");
        break;
    case NA_GERMAN:
        Q_strcat(buf, sizeof(buf), "SelectPrimaryWeapon_german\"");
        break;
    case NA_ITALIAN:
        Q_strcat(buf, sizeof(buf), "SelectPrimaryWeapon_italian\"");
        break;
    default:
        Q_strcat(buf, sizeof(buf), "SelectPrimaryWeapon\"");
        break;
    }

    gi.SendServerCommand(edict - g_entities, buf);
}

void Player::PickWeaponEvent(Event *ev)
{
    if (g_gametype->integer == GT_SINGLE_PLAYER) {
        return;
    }

    UserSelectWeapon(false);
}

bool Player::AllowTeamRespawn() const
{
    // If team respawn is disabled, only dead teammates may respawn.
    // New players joining the team will stay as spectators.
    if (m_bSpectator && !m_bDeathSpectator
        && (!dmManager.AllowTeamRespawn(TEAM_ALLIES) || !dmManager.AllowTeamRespawn(TEAM_AXIS))) {
        return false;
    }

    if (GetTeam() > TEAM_AXIS || GetTeam() < TEAM_ALLIES) {
        return false;
    }

    return dmManager.AllowTeamRespawn(GetTeam());
}

void Player::EventUseWeaponClass(Event *ev)
{
    if (m_pTurret || (client->ps.pm_flags & PMF_FROZEN)) {
        return;
    }

    Sentient::EventUseWeaponClass(ev);
}

void Player::EventAddKills(Event *ev)
{
    SafePtr<DM_Team> pTeam = GetDM_Team();
    if (pTeam) {
        // Add kills to the team
        pTeam->AddKills(this, ev->GetInteger(1));
    }
}

bool Player::CanKnockback(float minHealth) const
{
    if (m_pTurret || m_pVehicle) {
        return minHealth >= health;
    } else {
        return 1;
    }
}

void Player::EventKillAxis(Event *ev)
{
    float radius = 0;

    if (ev->NumArgs() >= 1) {
        radius = ev->GetFloat(1);
    }

    for (Sentient *pSent = level.m_HeadSentient[TEAM_GERMAN]; pSent; pSent = pSent->m_NextSentient) {
        if (radius > 0) {
            Vector delta = pSent->origin - origin;
            if (radius < delta.length()) {
                continue;
            }
        }

        pSent->Damage(this, this, pSent->max_health + 25, origin, vec_zero, vec_zero, 0, 0, MOD_NONE);
    }
}

void Player::EventGetTurret(Event *ev)
{
    ev->AddEntity(m_pTurret);
}

void Player::EventGetVehicle(Event *ev)
{
    ev->AddEntity(m_pVehicle);
}

bool Player::IsReady(void) const
{
    return m_bReady && !IsDead();
}

void Player::Spawned(void)
{
    delegate_spawned.Execute();

    Event *ev = new Event;
    ev->AddEntity(this);

    scriptDelegate_spawned.Trigger(this, *ev);
    scriptedEvents[SE_SPAWN].Trigger(ev);
}

void Player::RemoveOwnedProjectiles()
{
    Entity *ent;

    for (ent = G_NextEntity(NULL); ent; ent = G_NextEntity(ent)) {
        // Fixed in OPM
        //  2.0 accidentally use the player's ownerNum which is always ENTITYNUM_NONE.
        //  It causes projectiles with no owner to be deleted.
        if (ent->IsSubclassOfProjectile() && ent->edict->r.ownerNum == entnum) {
            ent->PostEvent(EV_Remove, 0);
        }
    }
}

void Player::AddKills(int num)
{
    num_kills += num;
}

void Player::AddDeaths(int num)
{
    num_deaths += num;
}

////////////////////////////
//
// Added in OPM
//
////////////////////////////

void Player::ResetClient()
{
    client->pers.teamnum       = GetTeam();
    client->pers.dm_primary[0] = 0;

    //
    // Initialize important information about the client
    // and put it back into spectator
    //

    InitClient();

    if (g_gametype->integer != GT_SINGLE_PLAYER) {
        Spectator();
    }
}

qboolean Player::canUse()
{
    int touch[MAX_GENTITIES];
    int num = getUseableEntities(touch, MAX_GENTITIES);

    return num ? true : false;
}

qboolean Player::canUse(Entity *entity, bool requiresLookAt)
{
    gentity_t *hit;
    int        touch[MAX_GENTITIES];
    int        num;
    int        i;

    num = getUseableEntities(touch, MAX_GENTITIES, requiresLookAt);

    for (i = 0; i < num; i++) {
        hit = &g_entities[touch[i]];

        if (!hit->inuse || hit->entity == NULL) {
            continue;
        }

        if (hit->entity == entity) {
            return true;
        }
    }

    return false;
}

int Player::getUseableEntities(int *touch, int maxcount, bool requiresLookAt)
{
    Vector  end;
    Vector  start;
    trace_t trace;
    Vector  offset;
    Vector  max;
    Vector  min;

    if ((g_gametype->integer != GT_SINGLE_PLAYER && IsSpectator()) || IsDead()) {
        return 0;
    }

    if (m_pTurret) {
        *touch = m_pTurret->entnum;
        return 1;
    }

    if (m_pTurret) {
        return 0;
    }

    AngleVectors(m_vViewAng, offset, NULL, NULL);

    start = m_vViewPos;

    if (requiresLookAt) {
        min = Vector(-4.f, -4.f, -4.f);
        max = Vector(4.f, 4.f, 4.f);

        end[0] = start[0] + (offset[0] * 64.f);
        end[1] = start[1] + (offset[1] * 64.f);

        if (m_vViewAng[0] > 0) {
            end[2] = start[2] + (offset[2] * 88.f);
        } else {
            end[2] = start[2] + (offset[2] * 40.f);
        }

        trace = G_Trace(start, min, max, end, this, MASK_USE, false, "Player::getUseableEntity");

        offset = trace.endpos;

        min = offset - Vector(16.f, 16.f, 16.f);
        max = offset + Vector(16.f, 16.f, 16.f);
    } else {
        min = start - Vector(31.f, 31.f, 31.f);
        max = start + Vector(31.f, 31.f, 31.f);
    }

    return gi.AreaEntities(min, max, touch, maxcount);
}

bool Player::IsPrimaryWeaponValid() const
{
    return client->pers.dm_primary[0] != 0;
}

void Player::PostAnimate(void)
{
    if (client->ps.pm_flags & PMF_FROZEN) {
        return;
    }

    Sentient::PostAnimate();
}

void Player::Postthink(void)
{
    if (bindmaster) {
        SetViewAngles(GetViewAngles() + Vector(0, bindmaster->avelocity[YAW] * level.frametime, 0));
    }
}

void Player::AdminRights(Event *ev)
{
    // FIXME: Admin manager ?
    ev->AddInteger(0);
    UNIMPLEMENTED();
}

void Player::IsAdmin(Event *ev)
{
    // FIXME: Admin manager ?
    ev->AddInteger(0);
    UNIMPLEMENTED();
}

void Player::BindWeap(Event *ev)
{
    Entity   *ent = ev->GetEntity(1);
    Listener *scriptOwner;

    //
    // FIXME: deprecate and use something else instead
    //  like implement this in the Item class directly
    //  this is dangerous to use especially if the weapon
    //  is a VehicleTurretGun, could easily mess up the camera

    if (ent) {
        scriptOwner = ent->GetScriptOwner();

        if (scriptOwner != this) {
            ent->SetScriptOwner(this);
        } else {
            ent->SetScriptOwner(NULL);
        }
    }
}

void Player::AddDeaths(Event *ev)
{
    AddDeaths(ev->GetInteger(1));
}

void Player::Dive(Event *ev)
{
    float height, airborne_duration, speed;

    Vector forwardvector = orientation[0];

    height = ev->GetFloat(1);

    if (ev->NumArgs() < 2 || ev->IsNilAt(2)) {
        airborne_duration = 1;
    } else {
        airborne_duration = ev->GetFloat(2);
    }

    speed = height * airborne_duration;

    velocity[0] += height * forwardvector[0] * (speed / 16);
    velocity[1] += height * forwardvector[1] * (speed / 16);
    velocity[2] += height * speed / 6.80f;
}

void Player::EventSetTeam(Event *ev)
{
    str        team_name;
    teamtype_t teamType;

    team_name = ev->GetString(1);
    if (!team_name.length()) {
        ScriptError("Invalid team name !");
        return;
    }

    if (Q_stricmp(team_name, "none") == 0) {
        teamType = TEAM_NONE;
    } else if (Q_stricmp(team_name, "spectator") == 0) {
        teamType = TEAM_SPECTATOR;
    } else if (Q_stricmp(team_name, "freeforall") == 0) {
        teamType = TEAM_FREEFORALL;
    } else if (Q_stricmp(team_name, "allies") == 0) {
        teamType = TEAM_ALLIES;
    } else if (Q_stricmp(team_name, "axis") == 0) {
        teamType = TEAM_AXIS;
    } else {
        ScriptError("Unknown team name \"%s\"\n", team_name.c_str());
        return;
    }

    SetTeam(teamType);

    gi.DPrintf("Player::SetTeam : Player is now on team \"%s\"\n", team_name.c_str());
}

void Player::FreezeControls(Event *ev)
{
    m_bFrozen = ev->GetBoolean(1);
}

void Player::GetConnState(Event *ev)
{
    // Assume CS_ACTIVE
    ev->AddInteger(4);

    gi.DPrintf(
        "getconnstate is deprecated and will always return 4 (CS_ACTIVE).\nThe player is created only when the client "
        "begins (CS_ACTIVE state).\n"
    );
}

void Player::GetDamageMultiplier(Event *ev)
{
    ev->AddFloat(damage_multiplier);
}

void Player::GetDeaths(Event *ev)
{
    ev->AddInteger(num_deaths);
}

void Player::GetKillHandler(Event *ev)
{
    if (m_killedLabel.IsSet()) {
        m_killedLabel.GetScriptValue(&ev->GetValue());
    } else {
        ev->AddNil();
    }
}

void Player::GetKills(Event *ev)
{
    ev->AddInteger(num_kills);
}

void Player::GetMoveSpeedScale(Event *ev)
{
    ev->AddFloat(speed_multiplier[0]);
}

void Player::GetLegsState(Event *ev)
{
    const char *name;

    if (currentState_Legs != NULL) {
        name = currentState_Legs->getName();
    } else {
        name = "none";
    }

    ev->AddString(name);
}

void Player::GetStateFile(Event *ev)
{
    int clientNum = G_GetClientNumber(this);

    if (m_sStateFile.length()) {
        ev->AddString(m_sStateFile);
    } else {
        ev->AddString(g_statefile->string);
    }
}

void Player::GetTorsoState(Event *ev)
{
    const char *name;

    if (currentState_Torso != NULL) {
        name = currentState_Torso->getName();
    } else {
        name = "none";
    }

    ev->AddString(name);
}

void Player::GetUserInfo(Event *ev)
{
    ev->AddString(client->pers.userinfo);
}

void Player::HideEntity(Event *ev)
{
    // FIXME: todo
    UNIMPLEMENTED();
}

void Player::ShowEntity(Event *ev)
{
    // FIXME: REDO
    UNIMPLEMENTED();
}

void Player::Inventory(Event *ev)
{
    Entity         *ent = NULL;
    ScriptVariable *ref = new ScriptVariable, *array = new ScriptVariable;
    int             i = 0;

    ref->setRefValue(array);

    for (i = 0; i < inventory.NumObjects(); i++) {
        ent = G_GetEntity(inventory[i]);

        if (ent == NULL) {
            continue;
        }

        ScriptVariable *index = new ScriptVariable, *value = new ScriptVariable;

        index->setIntValue(i + 1);
        value->setListenerValue((Listener *)ent);

        ref->setArrayAt(*index, *value);
    }

    ev->AddValue(*array);
}

void Player::InventorySet(Event *ev)
{
    ScriptVariable  array;
    ScriptVariable *value;
    Entity         *ent;
    int             arraysize;

    if (ev->IsNilAt(1)) {
        // Just clear the inventory
        inventory.ClearObjectList();
        return;
    }

    // Retrieve the array
    array = ev->GetValue(1);

    // Cast the array
    array.CastConstArrayValue();
    arraysize = array.arraysize();

    // Detach all active weapons and free the inventory

    if (inventory.NumObjects() > 0) {
        inventory.FreeObjectList();
    }

    if (arraysize < 1) {
        return;
    }

    // Allocate an inventory
    for (int i = 1; i <= arraysize; i++) {
        // Retrieve the value from the array
        value = array[i];

        // Get the entity from the value
        ent = (Entity *)value->entityValue();

        if (ent == NULL || !ent->edict->inuse) {
            continue;
        }

        // Add the entity to the inventory
        inventory.AddObject(ent->entnum);
    }

    // Clear the variable
    array.Clear();
}

void Player::LeanLeftHeld(Event *ev)
{
    Player *player     = NULL;
    int     buttonheld = 0;

    player = (Player *)this;

    buttonheld = !!(player->buttons & BUTTON_LEAN_LEFT);

    ev->AddInteger(buttonheld);
}

void Player::LeanRightHeld(Event *ev)
{
    Player *player     = NULL;
    int     buttonheld = 0;

    player = (Player *)this;

    buttonheld = !!(player->buttons & BUTTON_LEAN_RIGHT);

    ev->AddInteger(buttonheld);
}

void Player::PlayLocalSound(Event *ev)
{
    str      soundName = ev->GetString(1);
    qboolean loop      = false;
    float    time;

    if (ev->NumArgs() > 1) {
        loop = ev->GetBoolean(2);
    }

    if (ev->NumArgs() > 2) {
        time = ev->GetFloat(3);
    } else {
        time = 0.0f;
    }

    AliasListNode_t *alias = NULL;

    const char *found = gi.GlobalAlias_FindRandom(soundName, &alias);

    if (found == NULL) {
        gi.DPrintf("ERROR: Player::PlayLocalSound: %s needs to be aliased - Please fix.\n", soundName.c_str());
        return;
    }

#ifdef OPM_FEATURES
    gi.MSG_SetClient(client->ps.clientNum);

    gi.MSG_StartCGM(CGM_PLAYLOCALSOUND);
    gi.MSG_WriteString(found);
    gi.MSG_WriteBits(!!loop, 1);
    gi.MSG_WriteFloat(time);
    gi.MSG_WriteFloat(alias->volume);
    gi.MSG_EndCGM();

    return;
#endif

    if (loop) {
        edict->s.loopSound        = gi.soundindex(found, alias->streamed);
        edict->s.loopSoundVolume  = 1.0f;
        edict->s.loopSoundMinDist = 0;
        edict->s.loopSoundMaxDist = 96;
        edict->s.loopSoundPitch   = 1.0f;
        edict->s.loopSoundFlags   = 1; // local sound
    } else {
        gi.Sound(&edict->s.origin, entnum, CHAN_LOCAL, found, 1.0f, 0, 1.0f, 96, alias->streamed);
    }
}

void Player::RunHeld(Event *ev)
{
    Player *player     = NULL;
    int     buttonheld = 0;

    player = (Player *)this;

    buttonheld = !!(player->buttons & BUTTON_RUN);

    ev->AddInteger(buttonheld);
}

void Player::SecFireHeld(Event *ev)
{
    Player *player     = NULL;
    int     buttonheld = 0;

    player = (Player *)this;

    buttonheld = !!(player->buttons & BUTTON_ATTACKRIGHT);

    ev->AddInteger(buttonheld);
}

void Player::SetAnimSpeed(Event *ev)
{
    float   speed;
    Player *player = (Player *)this;

    speed = ev->GetFloat(1);

    if (speed < 0.0f) {
        speed = 0.0f;
    }

    UNIMPLEMENTED();
}

void Player::SetKillHandler(Event *ev)
{
    if (ev->IsNilAt(1) || (ev->IsStringAt(1) && !ev->GetString(1).icmp("none"))) {
        m_killedLabel.Clear();
    } else {
        m_killedLabel.SetScript(ev->GetValue(1));
    }
}

void Player::SetSpeed(Event *ev)
{
    float   speed;
    Player *player    = (Player *)this;
    int     clientNum = G_GetClientNumber(this);
    int     index     = 0;

    speed = ev->GetFloat(1);

    if (speed < 0.0f) {
        speed = 0.0f;
    }

    if (ev->NumArgs() > 1) {
        index = ev->GetInteger(2);

        /* Reserve a space for moveSpeedScale */
        if (index < 1 || index > MAX_SPEED_MULTIPLIERS) {
            gi.Printf("Player::SetSpeed : invalid index %d. Index must be between 1-%d\n", index, speed_multiplier);

            return;
        }
    }

    speed_multiplier[index] = speed;
}

void Player::SetStateFile(Event *ev)
{
    int      clientNum = G_GetClientNumber(this);
    qboolean bRemove   = false;
    str      string;

    if (ev->NumArgs() <= 0) {
        bRemove = true;
    } else {
        string = ev->GetString(1);

        if (!string) {
            bRemove = true;
        }
    }

    if (bRemove) {
        m_sStateFile = "";
    } else {
        m_sStateFile = string;
    }
}

void Player::StopLocalSound(Event *ev)
{
    str   soundName = ev->GetString(1);
    float time;

    if (ev->NumArgs() > 1) {
        time = ev->GetFloat(2);
    } else {
        time = 0.0f;
    }

    AliasListNode_t *alias = NULL;
    const char      *found = gi.GlobalAlias_FindRandom(soundName, &alias);

    if (found == NULL) {
        gi.DPrintf("ERROR: Player::StopLocalSound: %s needs to be aliased - Please fix.\n", soundName.c_str());
        return;
    }

    edict->s.loopSound = 0;
    gi.StopSound(entnum, CHAN_LOCAL);
}

void Player::Userinfo(Event *ev)
{
    if (!client) {
        ScriptError("Entity is probably not of player type - userinfo\n");
        return;
    }

    ev->AddString(client->pers.userinfo);
}

int Player::GetNumKills(void) const
{
    return num_kills;
}

int Player::GetNumDeaths(void) const
{
    return num_deaths;
}

#ifdef OPM_FEATURES

void Player::InitModelFps(void)
{
    char  model_name[MAX_STRING_TOKENS];
    char *model_replace;

    Q_strncpyz(model_name, model.c_str(), sizeof(model_name));
    size_t len = strlen(model_name);

    model_replace = model_name + len - 4;

    Q_strncpyz(model_replace, "_fps.tik", sizeof(model_name) - (model_replace - model_name));

    m_fpsTiki = gi.modeltiki(model_name);
}

void Player::ThinkFPS(void)
{
    if (!animDoneVM) {
        int    index;
        float  anim_time;
        vma_t *vma = vmalist.find(m_sVMcurrent);

        index = m_fpsTiki == NULL ? -1 : gi.Anim_NumForName(m_fpsTiki, m_sVMAcurrent);

        if (index >= 0) {
            anim_time = gi.Anim_Time(m_fpsTiki, index);

            if (m_fVMAtime < anim_time) {
                if (vma) {
                    m_fVMAtime += level.frametime * vma->speed;
                } else {
                    m_fVMAtime += level.frametime;
                }
            } else {
                animDoneVM = true;
                m_fVMAtime = 0;

                Unregister(STRING_VIEWMODELANIM_DONE);
            }
        } else {
            animDoneVM = true;
            m_fVMAtime = 0;

            Unregister(STRING_VIEWMODELANIM_DONE);
        }
    }
}

void Player::EventGetViewModelAnim(Event *ev)
{
    ev->AddString(m_sVMcurrent);
}

void Player::EventGetViewModelAnimFinished(Event *ev)
{
    ev->AddInteger(animDoneVM);
}

void Player::EventGetViewModelAnimValid(Event *ev)
{
    str  anim_name = ev->GetString(1);
    str  fullanim;
    bool bFullAnim = false;

    if (ev->NumArgs() > 1) {
        bFullAnim = ev->GetBoolean(2);
    }

    if (!bFullAnim) {
        // Copy the item prefix and the anim name
        Item *item = GetActiveWeapon(WEAPON_MAIN);

        if (!item) {
            item = (Item *)newActiveWeapon.weapon.Pointer();
        }

        if (item) {
            fullanim = GetItemPrefix(item->getName()) + str("_") + anim_name;
        } else {
            fullanim = "unarmed_" + anim_name;
        }
    } else {
        fullanim = anim_name;
    }

    if (!m_fpsTiki || gi.Anim_NumForName(m_fpsTiki, fullanim.c_str()) < 0) {
        ev->AddInteger(0);
    } else {
        ev->AddInteger(1);
    }
}

void Player::EventEarthquake(Event *ev)
{
    float    duration    = ev->GetFloat(1);
    float    magnitude   = ev->GetFloat(2);
    qboolean no_rampup   = ev->GetBoolean(3);
    qboolean no_rampdown = ev->GetBoolean(4);

    // full realistic, smooth earthquake
    if (ev->NumArgs() > 4) {
        Vector location = ev->GetVector(5);
        float  radius   = 1.0f;

        if (ev->NumArgs() > 5) {
            radius = ev->GetFloat(6);
        }

        gi.SendServerCommand(
            edict - g_entities,
            "eq %f %f %d %d %f %f %f %f",
            duration,
            magnitude,
            no_rampup,
            no_rampdown,
            location[0],
            location[1],
            location[2],
            radius
        );
    } else {
        gi.SendServerCommand(edict - g_entities, "eq %f %f %d %d", duration, magnitude, no_rampup, no_rampdown);
    }
}

void Player::SetClientFlag(Event *ev)
{
    str name = ev->GetString(1);

    gi.SendServerCommand(client->ps.clientNum, "cf %s", name.c_str());
}

void Player::SetEntityShader(Event *ev)
{
    Entity  *entity     = ev->GetEntity(1);
    str      shadername = ev->GetString(2);
    qboolean fReset     = false;

    if (entity == NULL) {
        ScriptError("Invalid entity !");
    }

    if (!shadername.length()) {
        shadername = "default";
        fReset     = true;
    }

    gi.SendServerCommand(edict - g_entities, "setshader %d %s %d", entity->entnum, shadername.c_str(), fReset);
}

void Player::SetLocalSoundRate(Event *ev)
{
    str   name = ev->GetString(1);
    float rate = ev->GetFloat(2);
    float time;

    if (ev->NumArgs() > 2) {
        time = ev->GetFloat(3);
    } else {
        time = 0.0f;
    }

    AliasListNode_t *alias = NULL;
    const char      *found = gi.GlobalAlias_FindRandom(name, &alias);

    if (found == NULL) {
        gi.DPrintf("ERROR: Player::SetLocalSoundRate: %s needs to be aliased - Please fix.\n", name.c_str());
        return;
    }

    gi.MSG_SetClient(client->ps.clientNum);

    // FIXME...
    /*
    gi.MSG_StartCGM( CGM_SETLOCALSOUNDRATE );
        gi.MSG_WriteString( found );
        gi.MSG_WriteFloat( rate );
        gi.MSG_WriteFloat( time );
    gi.MSG_EndCGM();
    */
}

void Player::SetVMASpeed(Event *ev)
{
    str   name  = ev->GetString(1);
    float speed = ev->GetFloat(2);

    if (!client || !sv_specialgame->integer) {
        return;
    }

    vma_t *vma = &vmalist[name];

    if (speed < 0.0f) {
        speed = 0.0f;
    }

    vma->name  = name;
    vma->speed = speed;

    // FIXME...
    /*
    gi.MSG_SetClient( edict - g_entities );

    gi.MSG_StartCGM( CGM_SETVMASPEED );
        gi.MSG_WriteString( name );
        gi.MSG_WriteFloat( speed );
    gi.MSG_EndCGM();
    */
}

void Player::VisionGetNaked(Event *ev)
{
    // return the global vision
    if (!m_sVision.length()) {
        ev->AddString(vision_current);
    } else {
        ev->AddString(m_sVision);
    }
}

void Player::VisionSetBlur(Event *ev)
{
    float blur_level = ev->GetFloat(1);
    float fade_time;

    if (ev->NumArgs() > 1) {
        fade_time = ev->GetFloat(2);
    } else {
        fade_time = 0.0f;
    }

    gi.SendServerCommand(edict - g_entities, "vsb %f %f", blur_level, fade_time);
}

void Player::VisionSetNaked(Event *ev)
{
    str   vision = ev->GetString(1);
    float fade_time;
    float phase;

    if (ev->NumArgs() > 1) {
        fade_time = ev->GetFloat(2);
    } else {
        fade_time = 0.0f;
    }

    if (ev->NumArgs() > 2) {
        phase = ev->GetFloat(3);
    } else {
        phase = 0.0f;
    }

    if (!vision.length()) {
        vision = vision_current;
    }

    if (vision.length() >= MAX_STRING_TOKENS) {
        ScriptError("vision_name exceeds the maximum vision name limit (256) !\n");
    }

    m_sVision = vision;

    gi.SendServerCommand(edict - g_entities, "vsn %s %f %f", vision.c_str(), fade_time, phase);
}
#endif
