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
   radius -- again no authored numbers here.  Still excluded:
   flamethrower, corpsman/ammo satchels, packed mortars/Lewis/
   Boys, binoculars, psyman. */
#ifndef PA_WEAPONS_H
#define PA_WEAPONS_H

typedef struct paWeaponEntry_s {
	const char *hag;	/* models/weapons/<hag> */
	const char *armsIdle;	/* JO_gun/JO_eyes idle pose .gr2 */
} paWeaponEntry_t;

static const paWeaponEntry_t pa_weapons[] = {
	/* pistol */
	{ "US_Colt45.hag", "models/characters/player/arms/US_Colt45/US_Colt45_idle.gr2" },
	{ "US45.hag", "models/characters/player/arms/US45/US45_idle.gr2" },
	{ "nambu_pistol.hag", "models/characters/player/arms/Nambu/nambu_idle.gr2" },
	/* rifle (Garand = default, index 3) */
	{ "US_Garand.hag", "models/characters/player/arms/US_Garand/US_Garand_idle.gr2" },
	{ "m1_carbine.hag", "models/characters/player/arms/m1carbine/m1carbine_idle.gr2" },
	{ "US_Springfield.hag", "models/characters/player/arms/US_Springfield/US_Springfield_idle.gr2" },
	{ "springfield_M1903_sniper.hag", "models/characters/player/arms/US_SpringfieldSniper/US_SpringfieldSniper_idle.gr2" },
	{ "m38_arisaka.hag", "models/characters/player/arms/arisaka/arisaka_idle.gr2" },
	{ "JPN_44.hag", "models/characters/player/arms/JPN_44/JPN_44_idle.gr2" },
	{ "model97_sniper.hag", "models/characters/player/arms/Model97_Sniper/model97sniper_idle.gr2" },
	/* smg */
	{ "thompson.hag", "models/characters/player/arms/Thompson/thompson_idle.gr2" },
	{ "US_Thompson_30.hag", "models/characters/player/arms/Thompson30/thompson30_idle.gr2" },
	{ "Reising.hag", "models/characters/player/arms/reising/reising_idle.gr2" },
	{ "type100_smg.hag", "models/characters/player/arms/type100smg/type100smg_idle.gr2" },
	{ "johnson.hag", "models/characters/player/arms/US_Johnson/us_johnson_idle.gr2" },
	/* mg */
	{ "US_bar.hag", "models/characters/player/arms/US_BAR/us_bar_idle.gr2" },
	{ "JPN_Model96LMG.hag", "models/characters/player/arms/JPN_model96LMG/jpn_model96LMG_idle.gr2" },
	/* heavy */
	{ "US_Riot.hag", "models/characters/player/arms/US_Riot/us_riot_idle.gr2" },
	/* melee */
	{ "US_Axe.hag", "models/characters/player/arms/US_Axe/us_axe_idle.gr2" },
	{ "sword.hag", "models/characters/player/arms/US_Axe/us_axe_idle.gr2" },
	/* grenade class (retail grenade key cycles these) */
	{ "m2frag_grenade.hag", "models/characters/player/arms/grenade/grenade_idle.gr2" },
	{ "JPNfrag_grenade.hag", "models/characters/player/arms/JPNgrenade/JPNgrenade_idle.gr2" },
	{ "training_grenade.hag", "models/characters/player/arms/grenade/grenade_idle.gr2" },
	/* dm_ satchel is the MP variant (dm projectile, 15s fuse) */
	{ "dm_satchel_charge_base.hag", "models/characters/player/arms/satchelCharge/satchelCharge_idle.gr2" },
	/* no landmine arms set ships; grenade arms pose is the fallback */
	{ "landmine_allied.hag", "models/characters/player/arms/grenade/grenade_idle.gr2" },
	{ "landmine_axis.hag", "models/characters/player/arms/grenade/grenade_idle.gr2" },
};
#define PA_NUM_WEAPONS ((int)(sizeof(pa_weapons) / sizeof(pa_weapons[0])))
#define PA_DEFAULT_WEAPON 3 /* M1 Garand */

#endif
