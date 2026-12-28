/* Pacific Assault selectable guns (2026-12-14).
   Inventory only: .hag filename + arms idle anim (from
   data/weapon_mapping.xml AnimPrefix -> arms/<prefix> idle .gr2).
   All stats (damage/delay/clip/spread/range/startammo/semi-auto)
   and the viewmodel mesh path are parsed at runtime from the
   retail .hag definition by both fgame and the GL1 renderer, so
   this table carries no authored numbers.  Order is the shared
   weapon index (STAT_EQUIPPED_WEAPON = index + 1 on PA maps).
   Grenades/satchel/landmines (indices 20+, appended so the gun
   indices above never move) are projectile/landmine firetypes:
   fgame parses their weapon .hag for charge/cook/ammo, the
   referenced models/projectiles/*.hag for speed/fuse/gravity/
   explosionmodel, and that explosion .tik for dm radiusdamage/
   radius -- again no authored numbers here.  Class backpack
   items are indices 26-28 (corpsman bag / ammo satchels;
   engineer mines are 24-25, ammotech satchel charge 23).
   Binoculars (index 29, appended after the class items) are
   the retail clickitem weapon (models/items/binoculars.hag,
   aimedfov 30, Default=1 in weapon_mapping.xml): primary
   click toggles the raised view.  Still excluded:
   flamethrower (unfinished retail data: no weapon_mapping
   record, no arms/HUD, placeholder stats), psyman.  Packed Lewis/
   Boys are CarryableTurret statweapons, not entries here;
   they run through the map-MG registry in fgame/player.cpp.

   Reload timing (2026-12-18) is the exception: the authored
   arms reload-anim durations are not in any .hag text the
   server can parse (they live in the .gr2), and the old
   renderer->fgame cvar bridge left bots/dedicated/remote
   players on a flat 2.0s.  reloadDur/reloadFill are the retail
   arms reload .gr2 duration and its framed clip_fill point
   (anims_*.hag frame / 30fps; ~75-87% for most guns, the
   Carbine's authored fill really is frame 35).  Segmented
   guns (PA_RELOAD_SEGMENTED: Riot, Springfield sniper) reload
   as start + per-round single (clip_add 1) + end; the
   revolver (PA_RELOAD_REVOLVER) is dump + one (clip_add 3) or
   two (clip_add 6).  reloadDur2/reloadFill2 are the shorter
   not-empty reload2 (Colt/Nambu, no slide release).  Rates
   from fps_anims_*.hag are already folded in (Riot segments
   rate 1.5: single 0.800/1.5 = 0.533s).  tpClass selects the
   retail third-person anim set (anims_rifle/smg/pistol/
   grenade/misc.hag) and tpReload is the standing TP reload
   basename under models/characters/player/3rdperson (stance
   char at [2]: s/c/p; NULL = equip anim of the class). */
#ifndef PA_WEAPONS_H
#define PA_WEAPONS_H
#include <stdio.h>
#include <string.h>

enum {
	PA_TP_RIFLE = 0,
	PA_TP_SMG,
	PA_TP_PISTOL,
	PA_TP_GRENADE,
	PA_TP_MISC
};
enum {
	PA_RELOAD_FULL = 0,	/* one anim, grant at reloadFill */
	PA_RELOAD_SEGMENTED,	/* start + single/round + end */
	PA_RELOAD_REVOLVER	/* dump + one(3)/two(6) */
};

typedef struct paWeaponEntry_s {
	const char *hag;	/* models/weapons/<hag> */
	const char *armsIdle;	/* JO_gun/JO_eyes idle pose .gr2 */
	float reloadDur;	/* full, or segmented start/dump */
	float reloadFill;	/* clip_fill offset, full only */
	float reloadSeg;	/* per-round single / revolver one */
	float reloadEnd;	/* end segment / revolver two */
	float reloadDur2;	/* not-empty reload2, 0 = same */
	float reloadFill2;
	int reloadKind;		/* PA_RELOAD_* */
	int tpClass;		/* PA_TP_* */
	const char *tpReload;	/* standing TP reload basename */
} paWeaponEntry_t;

static const paWeaponEntry_t pa_weapons[] = {
	/* pistol */
	{ "US_Colt45.hag", "models/characters/player/arms/US_Colt45/US_Colt45_idle.gr2",
	  2.967f, 2.333f, 0, 0, 2.633f, 2.333f, PA_RELOAD_FULL, PA_TP_PISTOL, "mpsxx_reload_colt45" },
	{ "US45.hag", "models/characters/player/arms/US45/US45_idle.gr2",
	  1.400f, 0, 2.133f, 3.600f, 0, 0, PA_RELOAD_REVOLVER, PA_TP_PISTOL, "mpsxx_reload_dump_one_sw45" },
	{ "nambu_pistol.hag", "models/characters/player/arms/Nambu/nambu_idle.gr2",
	  3.267f, 3.267f, 0, 0, 2.367f, 1.833f, PA_RELOAD_FULL, PA_TP_PISTOL, "mpsxx_reload_nambu" },
	/* rifle (Garand = default, index 3) */
	{ "US_Garand.hag", "models/characters/player/arms/US_Garand/US_Garand_idle.gr2",
	  2.867f, 2.500f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_garand" },
	{ "m1_carbine.hag", "models/characters/player/arms/m1carbine/m1carbine_idle.gr2",
	  3.133f, 1.167f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_carbine" },
	{ "US_Springfield.hag", "models/characters/player/arms/US_Springfield/US_Springfield_idle.gr2",
	  4.033f, 3.500f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_springfield" },
	{ "springfield_M1903_sniper.hag", "models/characters/player/arms/US_SpringfieldSniper/US_SpringfieldSniper_idle.gr2",
	  1.467f, 0, 0.967f, 1.133f, 0, 0, PA_RELOAD_SEGMENTED, PA_TP_RIFLE, "mrsxx_reload_springsniper" },
	{ "m38_arisaka.hag", "models/characters/player/arms/arisaka/arisaka_idle.gr2",
	  4.133f, 2.933f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_arisaka" },
	{ "JPN_44.hag", "models/characters/player/arms/JPN_44/JPN_44_idle.gr2",
	  4.300f, 3.667f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_44carbine" },
	{ "model97_sniper.hag", "models/characters/player/arms/Model97_Sniper/model97sniper_idle.gr2",
	  4.233f, 3.500f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_RIFLE, "mrsxx_reload_97sniper" },
	/* smg */
	{ "thompson.hag", "models/characters/player/arms/Thompson/thompson_idle.gr2",
	  3.767f, 3.000f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_thompson" },
	{ "US_Thompson_30.hag", "models/characters/player/arms/Thompson30/thompson30_idle.gr2",
	  3.733f, 3.000f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_thompson" },
	{ "Reising.hag", "models/characters/player/arms/reising/reising_idle.gr2",
	  3.267f, 2.600f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_reising" },
	{ "type100_smg.hag", "models/characters/player/arms/type100smg/type100smg_idle.gr2",
	  3.533f, 2.667f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_type100" },
	{ "johnson.hag", "models/characters/player/arms/US_Johnson/us_johnson_idle.gr2",
	  3.700f, 2.667f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_johnson" },
	/* mg */
	{ "US_bar.hag", "models/characters/player/arms/US_BAR/us_bar_idle.gr2",
	  3.933f, 2.833f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_bar" },
	{ "JPN_Model96LMG.hag", "models/characters/player/arms/JPN_model96LMG/jpn_model96LMG_idle.gr2",
	  5.200f, 4.200f, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_SMG, "mmsxx_reload_model96" },
	/* heavy: Riot segments at rate 1.5 (fps_anims_rifle.hag);
	   start/end raw 0.533/1.133, single raw 0.800 */
	{ "US_Riot.hag", "models/characters/player/arms/US_Riot/us_riot_idle.gr2",
	  0.356f, 0, 0.533f, 0.756f, 0, 0, PA_RELOAD_SEGMENTED, PA_TP_SMG, "mmsxx_reload_shotgun" },
	/* melee */
	{ "US_Axe.hag", "models/characters/player/arms/US_Axe/us_axe_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	{ "sword.hag", "models/characters/player/arms/US_Axe/us_axe_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	/* grenade class (retail grenade key cycles these) */
	{ "m2frag_grenade.hag", "models/characters/player/arms/grenade/grenade_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_GRENADE, NULL },
	{ "JPNfrag_grenade.hag", "models/characters/player/arms/JPNgrenade/JPNgrenade_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_GRENADE, NULL },
	{ "training_grenade.hag", "models/characters/player/arms/grenade/grenade_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_GRENADE, NULL },
	/* dm_ satchel is the MP variant (dm projectile, 15s fuse) */
	{ "dm_satchel_charge_base.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	/* landmine idle is the satchel arms pose (fps_anims_misc
	   landmine_idle = satchelcharge_idle); equip is
	   corpsman_equip, fire is engineer_toss */
	{ "landmine_allied.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	{ "landmine_axis.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	/* class backpack items (26-28): corpsman heal (clickitem)
	   and ammotech ammo-box throw (ammobox); arms poses are
	   the retail 1stperson corpsman / satchel-charge idles */
	{ "corpsman_bag.hag", "models/characters/player/1stperson/corpsman/sulpha_heal.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	{ "ammo_satchel.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	{ "ammo_satchel_axis.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
	/* binoculars (29): hag is a full path (models/items/, not
	   models/weapons/); see PA_WeaponHagPath below */
	{ "models/items/binoculars.hag", "models/characters/player/arms/binoculars/binoculars_idle.gr2",
	  0, 0, 0, 0, 0, 0, PA_RELOAD_FULL, PA_TP_MISC, NULL },
};
#define PA_WEAPON_BINOCULARS 29 /* after class items 26-28 */
/* hag field: bare filename = models/weapons/<hag>; a field
   containing '/' is already a full path.  out must hold
   MAX_QPATH; snprintf is used so this header stays usable
   from both C (renderer) and C++ (fgame). */
static void PA_WeaponHagPath( int idx, char *out, int outSize )
{
	const char *hag = pa_weapons[idx].hag;
	if ( strchr( hag, '/' ) ) {
		snprintf( out, outSize, "%s", hag );
	} else {
		snprintf( out, outSize, "models/weapons/%s", hag );
	}
}
#define PA_NUM_WEAPONS ((int)(sizeof(pa_weapons) / sizeof(pa_weapons[0])))
#define PA_DEFAULT_WEAPON 3 /* M1 Garand */
/* class-item indices (slot 3, "Equip Explosives") */
enum {
	PA_WPN_SATCHEL = 23,	/* ammotech explosive satchel */
	PA_WPN_MINE_ALLIED = 24,
	PA_WPN_MINE_AXIS = 25,
	PA_WPN_CORPSMAN_BAG = 26,
	PA_WPN_AMMO_ALLIED = 27,
	PA_WPN_AMMO_AXIS = 28,
	PA_WPN_BINOCULARS = 29	/* slot 4, not a class item */
};

/* PA player-body skinNum packing (canonical comment in
   fgame/bg_public.h; duplicated here because the renderer
   does not include bg_public.h) */
#ifndef PA_SKIN_WEAPON_MASK
#define PA_SKIN_WEAPON_MASK   0x001F
#define PA_SKIN_STANCE_SHIFT  5
#define PA_SKIN_STANCE_MASK   0x0060
#define PA_SKIN_RELOADING     0x0080
#define PA_SKIN_AIMCHARGE     0x0100
#define PA_SKIN_COUNT_SHIFT   9
#define PA_SKIN_COUNT_MASK    0x1E00
#define PA_SKIN_RELOAD_EMPTY  0x2000
#define PA_SKIN_BASH          0x4000
#define PA_SKIN_MG            0x8000
#define PA_STANCE_STAND  0
#define PA_STANCE_CROUCH 1
#define PA_STANCE_PRONE  2
#define PA_STANCE_AIR    3
#endif

/* Total reload time for `need` rounds (segmented/revolver
   phase sums; full = reloadDur, or reloadDur2 when the clip
   was not empty and the gun has a reload2).  Shared by the
   server timer and the FP/TP anim sequencers so they cannot
   drift apart. */
static float PA_ReloadTotalDur( int idx, int need, int clipWasEmpty )
{
	const paWeaponEntry_t *w = &pa_weapons[idx];
	if ( w->reloadKind == PA_RELOAD_SEGMENTED ) {
		return w->reloadDur + w->reloadSeg * ( need > 0 ? need : 1 )
		       + w->reloadEnd;
	}
	if ( w->reloadKind == PA_RELOAD_REVOLVER ) {
		return w->reloadDur + ( need > 3 ? w->reloadEnd : w->reloadSeg );
	}
	if ( !clipWasEmpty && w->reloadDur2 > 0.0f ) {
		return w->reloadDur2;
	}
	return w->reloadDur;
}

#endif
