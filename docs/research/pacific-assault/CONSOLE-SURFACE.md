# Pacific Assault console surface: cvars + commands (2026-12-20)

Clean-room, metadata only. Tool:
`docs/research/pacific-assault/tools/pa_console_surface.py`
(reference-only, not shipped; Capstone cross-references only —
call targets and the immediate operands pushed before each call;
no EA code/pseudocode). Inputs: retail `mohpa.exe` +
`mohpa_server.exe` (string presence only), the classified-function
ledger from FUNCTION-CLASSIFICATION.md (75,208 candidate functions,
171,474 call sites scanned), and OpenMoHAA/OpenMOHTech `code/`
vocabulary (2,219 files). Every count below is computed by the tool
(`ledgers/pa-console-summary.json`). This is a *registration*
inventory, not behaviour grading and not a % ported claim:
a name here says retail registers it, nothing about whether our
implementation matches.

## How the registrars were identified (pattern + anchors)

Registration-shaped call patterns were ranked by frequency over
all call sites, then validated with anchors rather than trusted
by shape:

| Shape | Target | Pattern sites | Distinct names | Total calls |
|---|---|---:|---:|---:|
| cvar (flags, default, name) | `direct:0x8a7de0` | 1581 | 1395 | 1825 |
| cvar (flags, default, name) | `slot:0x1f04b60` | 121 | 121 | 125 |
| cvar (flags, default, name) | `struct:0x94` | 20 | 20 | 148 |
| cvar (flags, default, name) | `struct:0xc` | 17 | 4 | 677 |
| command (handler, name) | `direct:0x504000` | 362 | 359 | 459 |
| command (handler, name) | `direct:0x8b2ce0` | 24 | 24 | 25 |
| command (handler, name) | `direct:0x9d5550` | 11 | 10 | 11 |
| command (handler, name) | `slot:0x1f04b6c` | 4 | 4 | 4 |

- Cvar registrar: `direct:0x8a7de0` — its own diagnostic strings name it
  (`Cvar_Get: NULL parameter`; `Cvar_Get: cvar flagged with both CVAR_ARCHIVE and CVAR_SAVEGAME`).
  Plus indirect slot `slot:0x1f04b60` (renderer refimport table).
- Command registrar: `direct:0x504000` — registers `cmdlist`, `exec`, `vstr`, `echo`, `wait`, `alias` from one init function.
  Plus indirect slot `slot:0x1f04b6c`, exactly +0xc from the cvar slot —
  the refimport layout Cvar_Get / Cvar_Set / Cvar_SetDefault /
  Cmd_AddCommand, cross-checked against source vocabulary.
- Shape-alikes excluded (pattern alone would have merged them):
  - `struct:0x94` cvar-shaped: 20 sites, 20 distinct names, e.g. `totalAlliedMostAccurate`, `totalAlliedMostHelpful`, `totalAlliedMostLethal`, `totalAlliedMostValuable`; defaults e.g. `0`.
  - `struct:0xc` cvar-shaped: 17 sites, 4 distinct names, e.g. `delim`, `false`, `mSender`, `src`; defaults e.g. `..\include\fesl/fesl.h`, `..\include\fesl/internal/util.h`.
  - `direct:0x8b2ce0` command-shaped: 24 sites, 24 distinct names, e.g. `ActionLog_Spawn`, `ActivateAction`, `Actor_SafeSetOrigin`, `ClearAllTransformOverrides`.
  - `direct:0x9d5550` command-shaped: 11 sites, 10 distinct names, e.g. `Broadphase`, `CentreOfMass`, `Constraint`, `ContactPoints`.
  These are, by name/default shape and containing area, the
  Morpheus event registrar, Havok debug registration, a FESL
  assert (file-path defaults), and stats-object vtable getters
  (`call [reg+offset]`, `ecx`=this, name+default — a profile
  key/value lookup, not console registration). They are listed
  here and in the summary JSON, not in the cvar/command ledgers.

## Cvars

- Distinct cvar names registered in `mohpa.exe`: **1640** from
  **1950** registration sites (1919 with the name statically
  resolved; the rest are dynamic-name/unresolved sites in
  `ledgers/pa-console-ambiguous.csv`). Site patterns: exact 1701, flags_unresolved 144, default_unresolved 67, name_dynamic 22, unresolved_other 9, default_conditional 7.
- 181 names are registered at more than one site; 52 have more
  than one distinct static default across sites (all defaults
  recorded per name — first registration wins in Q3-family
  semantics, so site order matters and is in the sites ledger);
  Every catalogued name has at least one static default;
  conditional/dynamic-default sites are recorded as such
  alongside it, never guessed.
- In-server (exact name string present in `mohpa_server.exe`):
  **1414 (86.2%)**; client-only by that measure: **226**. String
  presence is not proof the server registers it — shared
  strings inflate it — but absence is a strong client-only
  signal.
- Source cross-check: 658 names (40.1%) appear as identifiers in
  `code/`; 561 (34.2%) are already registered by a literal
  `Cvar_Get("...")` in source (source registers 1387 cvar names
  in total, including names retail does not register here).
  Vocabulary presence is not behaviour equivalence.
- Prefix families: `g_*` 437, `cg_*` 199, `ui_*` 191, `dm_*` 175, `r_*` 130, `sv_*` 123, `(bare)` 91, `cl_*` 55, `com_*` 33, `ai_*` 24, `s_*` 19, `net_*` 12, `vm_*` 11, `cam_*` 10.

## Commands

- Distinct command names registered: **458** from **463** sites
  (461 name-resolved). Site patterns: handler_func 366, handler_null 95, name_dynamic 2.
- 363 names have a real handler function pointer; 95 are
  registered with a NULL handler (the Q3-family convention for
  commands forwarded to the game/server or handled elsewhere —
  e.g. `give`, `god`, the `alog_*` family). Both are real
  console surface; they are kept separate in the ledger.
- In-server string presence: **341 (74.5%)**; client-only: **117**.
- Source cross-check: 341 names (74.5%) in `code/` vocabulary;
  268 (58.5%) already registered by a literal
  `Cmd_AddCommand("...")` in source (source total 383).
- Prefix families: `(bare)` 356, `viewhag_*` 26, `alog_*` 18, `ui_*` 17, `cg_*` 11, `cl_*` 9, `preconnect_*` 4, `cvar_*` 2, `pushmenu_*` 2, `verify_*` 2, `cmgs_*` 1, `farplane_*` 1, `in_*` 1, `join_*` 1.

## Used but not registered here (reference surface)

Cvar set/get/find-shaped and command-removal-shaped call sites
(targets in the registrars' locality with >=10 distinct names:
`direct:0x8a7a40` 1332, `direct:0x8a7500` 38, `direct:0x8a7aa0` 38, `direct:0x8a7560` 63, `direct:0x8a7580` 91, `direct:0x5040a0` 84, `direct:0x8a7c50` 31) reference **736** distinct names over 1677 sites. **154** of
those names are never registered by either registrar in this
binary — they are set/read as if they exist (registered by
scripts/config, the server, a module, or not at all). Full list:
`ledgers/pa-console-references.csv` (`registered_as_cvar=0` and
`registered_as_command=0`). Target identities here are
pattern/locality labels (`cvar_set_like` etc.), not proven
function names.

## Ambiguous / unresolved

- 33 registrar call sites could not be fully resolved
  (dynamic name, unresolved handler):
  `ledgers/pa-console-ambiguous.csv`. They are counted in site
  totals, excluded from name catalogs, and not forced into
  either ledger.
- Conditional defaults (branch-selected string, e.g.
  `r_first_person_z_near`) and dynamic defaults are recorded
  with their alternatives / as unresolved in `pa-cvars.csv`.
- Static-table scan: no console registration table found.
  `.rdata`: 128 name+handler dword pairs scattered, longest
  stride-2 run 21 (e.g. `english-uk`, `english-us`, `english-usa` — locale/state-name tables, not
  console); 18 name+default+flags triples.
  `.data`: 249 name+handler dword pairs scattered, longest
  stride-2 run 144 (e.g. `default`, `CHANCE`, `HEALTH` — locale/state-name tables, not
  console); 72 name+default+flags triples.
  Registration is call-site driven in this binary, as far as
  this scan can tell.

## Validation

- Known cvars from prior derived-value work:
  - `r_first_person_fov_x`: found=True, expected `70.0`, catalogued `70.0`.
  - `r_first_person_fov_y`: found=True, expected `56.0`, catalogued `56.0`.
  - `r_first_person_z_far`: found=True, expected `1000.0`, catalogued `1000.0`.
  - `r_znear`: found=True, expected `0.5`, catalogued `0.5`.
  - `fastload`: found=True, expected `0`, catalogued `0`.
  - `r_first_person_z_near`: found=True, expected `0.5/2.5`, catalogued `0.5|2.5`.
- Known commands: `cmdlist`=True, `exec`=True, `vstr`=True, `echo`=True, `wait`=True, `alias`=True, `modellist`=True, `screenshot`=True, `+statistics`=True, `give`=True, `god`=True.
- Deterministic sample (every Nth name, alphabetical) for
  eyeball precision audit — cvars:
  - `activeAction` default `""` (exact:1)
  - `cg_forceModel` default `0` (exact:2)
  - `cg_te_dietouch` default `0` (exact:1)
  - `cg_viewmodelanimblend` default `0` (exact:1)
  - `com_maxfps` default `85` (exact:1)
  - `dm_dmviewkickmult` default `0.75` (exact:1)
  - `dm_ptppr_maxyaw` default `0.0` (exact:1)
  - `g_AIAutoMachineGun` default `1` (exact:1)
  - `g_AIMoraleEnable` default `1` (exact:1)
  - `g_bouyancyscale` default `1.0` (exact:1)
  - `g_invobjno` default `"";0` (exact:2)
  - `g_realismmode` default `0` (exact:1)
  - `g_VODYaw` default `45` (flags_unresolved:2)
  - `net_socksUsername` default `""` (exact:1)
  - `r_fullscreen` default `1` (exact:2)
  - `s_khz` default `44` (exact:1)
  - `sv_maxkills` default `0` (exact:1)
  - `turret_safety_radius` default `1` (exact:1)
  - `ui_LeftArmShots` default `0` (exact:1)
  - `ui_subtitle_fontname_small` default `Arial-14` (exact:1)
  Commands:
  - `+attack` handler `0x4e24d0` (handler_func:1)
  - `+leanleft` handler `0x4e2530` (handler_func:1)
  - `-back` handler `0x4e2440` (handler_func:1)
  - `-lookup` handler `0x4e2460` (handler_func:1)
  - `alias` handler `0x5047a0` (handler_func:1)
  - `altMenuWidgetCommand` handler `0x40dec0` (handler_func:1)
  - `cg_eventhelp` handler `0x4920e0` (handler_func:1)
  - `cl_pendingevents` handler `0x4e1770` (handler_func:1)
  - `defaultrestrictions` handler `0x405f80` (handler_func:1)
  - `enlist` handler `0x40b9c0` (handler_func:1)
  - `heartbeat` handler `0x537140` (handler_func:1)
  - `loademitter` handler `0x4c3f60` (handler_func:1)
  - `notarget` handler `none` (handler_null:1)
  - `pushmenu_sp` handler `0x410340` (handler_func:1)
  - `screenshot` handler `0x891990` (handler_func:1)
  - `soundinfo` handler `0x52b580` (handler_func:1)
  - `tmstop` handler `0x533970` (handler_func:1)
  - `unaltbind` handler `0x4e4700` (handler_func:1)
  - `viewhag_detach` handler `none` (handler_null:1)
  - `viewpitch` handler `none` (handler_null:1)
- Precision proxies: registrar anchors above; the excluded
  shape-alikes show what the pattern alone would have
  admitted; source-registration overlap (34.2% of cvars, 58.5% of
  commands already literal-registered in our source) is
  consistent with a real console vocabulary, not noise.
  Remaining false-positive risk is concentrated in
  `flags_unresolved` / `default_unresolved` sites and in
  names registered only from UI/menu code paths.

## Pacific-specific compat work list (not in source vocabulary)

Names retail registers that do not appear as identifiers in
`code/` at all — the console-compat queue, grouped by prefix.
Full per-name detail (default, sites, area, server presence)
is in the ledgers with `in_source_vocab=0`.

### Cvars (982)

- `g_*` (309): `g_AIAccuracyEasy`, `g_AIAccuracyEnemyCrouchMod`, `g_AIAccuracyEnemyProneMod`, `g_AIAccuracyHard`, `g_aiAccuracyHitMaxOffsetHeight`, `g_aiAccuracyHitMaxOffsetWidth`, `g_aiAccuracyHitMinOffsetHeight`, `g_aiAccuracyHitMinOffsetWidth`, `g_AIAccuracyMedium`, `g_aiAccuracyMissMaxOffsetHeight`, `g_aiAccuracyMissMaxOffsetWidth`, `g_aiAccuracyMissMinOffsetHeight`, `g_aiAccuracyMissMinOffsetWidth`, `g_aiAccuracyOutOfRangeModifier`, `g_AIAccuracyOverrideAllies`, `g_AIAccuracyOverrideAxis`, `g_AIAccuracyRealistic`, `g_aiAccuracySniperModifier`, `g_AIAutoMachineGun`, `g_AIAutoPlayerSquadDest`, `g_AIChaseAlliesRadius`, `g_AIChaseAxisRadius`, `g_AIChasePlayerRadius`, `g_AICombatSwivelAngle`, `g_AICoverGrassPenalty`, `g_AICoverLongAttackMax`, `g_AICoverLongAttackMin`, `g_AICoverMinPeekInterval`, `g_AICoverPeekChance`, `g_AICoverQuickAttackChance`, `g_AICoverQuickAttackMax`, `g_AICoverQuickAttackMin`, `g_AID_HitsDelay`, `g_AIDAlliedDelay`, `g_AIDAxisDelay`, `g_AIDCombatDelay`, `g_AIDDeathDelay`, `g_AIDDelay`, `g_AIDDisable`, `g_AIDEnemySightedDelay`, `g_AIDEnemySquadSpammerDelay`, `g_AIDFriendlyFireDelay`, `g_AIDGrenadeChatter`, `g_AIDisconnectMountedCoverNodes`, `g_AIDiveAngle`, `g_AIDiveDist`, `g_AIDKilledEnemyDelay`, `g_AIDMedFarDist`, `g_aiDoWaterCheck`, `g_AIDPlayerAdvanceDelay`, `g_aiDrawEnemyLine`, `g_AIDShowCommands`, `g_AIDSquadChatter`, `g_AIDSquadSpammerDelay`, `g_AIEnableFastMove`, `g_AIFastMoveStepSize`, `g_AIFastValidateCover`, `g_AIForceFaceMotion`, `g_AIForceTurretThinker`, `g_aiFullyAnimatedTurns`, `g_AIGrenadeAwarenessEasy`, `g_AIGrenadeAwarenessHard`, `g_AIGrenadeAwarenessMedium`, `g_AIGrenadeAwarenessRealistic`, `g_aiGrenadeMinThrowDist`, `g_AIHealthModifierEasy`, `g_AIHealthModifierHard`, `g_AIHealthModifierMedium`, `g_AIHealthModifierRealistic`, `g_aiHunterWaitTimeMax`, `g_aiHunterWaitTimeMin`, `g_aiInWaterLevel`, `g_AIMeleeAlliedBoost`, `g_aiMeleeAttack`, `g_aiMeleeAttackDist_Bayonet`, `g_aiMeleeAttackDist_MachineGun`, `g_aiMeleeAttackDist_Pistol`, `g_aiMeleeAttackDist_Rifle`, `g_aiMeleeAttackDist_Sword`, `g_aiMeleeAttackHitFactor`, `g_aiMeleeAttackMissFactor`, `g_aiMeleeRunAttackDist_Bayonet`, `g_aiMeleeRunAttackDist_MachineGun`, `g_aiMeleeRunAttackDist_Pistol`, `g_aiMeleeRunAttackDist_Rifle`, `g_aiMeleeRunAttackDist_Sword`, `g_AIMinStayAtCoverTime`, `g_AIMinUpdateEnemyInterval`, `g_AIMoraleCheckIntervalMax`, `g_AIMoraleCheckIntervalMin`, `g_AIMoraleDebug`, `g_AIMoraleDriftInterval`, `g_AIMoraleDropCaptainDied`, `g_AIMoraleDropFriendlyDied`, `g_AIMoraleDropSquadmateDied`, `g_AIMoraleEnable`, `g_AIMoraleInitialWaitAggressive`, `g_AIMoraleInitialWaitNormal`, `g_AIMoraleInitialWaitTimid`, `g_AIMoraleLiftCoverReached`, `g_AIMoraleLiftFriendKilledEnemy`, `g_AIMoraleLiftKilledCaptain`, `g_AIMoraleLiftKilledEnemy`, `g_AIMoraleLiftKilledSquad`, `g_AIMoraleLiftRetreatComplete`, `g_AIMoraleRetryInterval`, `g_aiNoLongPain`, `g_AINoticeScaleEasy`, `g_AINoticeScaleHard`, `g_AINoticeScaleMedium`, `g_AINoticeScaleRealistic`, `g_aiOutOfCoverModifierMax`, `g_aiOutOfCoverModifierMin`, `g_aiOutOfCoverTimeMax`, `g_aiOutOfCoverTimeMin`, `g_AIPainRestartInterval`, `g_AIPlayerSquadTeleportDist`, `g_aiPointBlankDist`, `g_AIReportMissingAlias`, `g_AIShootInMotionAccuracyMod`, `g_AISlowAdvanceAnglePenalty`, `g_AISquadAdvanceMaxDist`, `g_AISquadAdvanceMinDist`, `g_AISquadAdvanceMinEnemyDist`, `g_AISquadCoverFireTimeMax`, `g_AISquadCoverFireTimeMin`, `g_AISquadFallbackMaxAngle`, `g_AISquadFallbackMaxDist`, `g_AISquadFallbackMinDist`, `g_AISquadFlankMaxAngle`, `g_AISquadFlankMaxDist`, `g_AISquadFlankMaxEnemyDist`, `g_AISquadFlankMinAngle`, `g_AISquadFlankMinDist`, `g_AISquadFlankMinEnemyDist`, `g_AISquadForceAdvanceDist`, `g_AISquadmateAvoidance`, `g_AISquadMergeDistance`, `g_AISquadMergeInterval`, `g_AISquadMergeSquadmateCount`, `g_AISquadMinPlayerOrderWait`, `g_AISquadPlayerAssembleRecheckTime`, `g_AISquadPlayerOrderDelayTime`, `g_AISquadPlayerOrderIgnoreBusySquadmates`, `g_AISquadPlayerOrderInterruptPct`, `g_AISquadProcessThreat`, `g_AISquadProcessThreatInterval`, `g_AISquadRetreatMaxAngle`, `g_AISquadRetreatMaxDist`, `g_AISquadRetreatMinDist`, `g_AIUndeadHealth`, `g_aiUseStandingTurnAnimations`, `g_AIWallAvoidance`, `g_AIWritheChance`, `g_AIWrithingTimeLimit`, `g_AmmoFullnessHighGiveMax`, `g_AmmoFullnessHighGiveMin`, `g_AmmoFullnessHighHas`, `g_AmmoFullnessLowGiveMax`, `g_AmmoFullnessLowGiveMin`, `g_AmmoFullnessLowHas`, `g_AmmoFullnessMedGiveMax`, `g_AmmoFullnessMedGiveMin`, `g_AmmoFullnessMedHas`, `g_ammomulteasy`, `g_ammomulthard`, `g_ammomultmedium`, `g_ammomultrealism`, `g_autorestart`, `g_BounceDampening`, `g_bouyancyscale`, `g_bouyancyweight`, `g_BulletDamageScalarEasy`, `g_BulletDamageScalarHard`, `g_BulletDamageScalarMedium`, `g_BulletDamageScalarRealistic`, `g_bulletwakeall`, `g_clnocon`, `g_copy_update_list`, `g_CrouchRunNoisePercent`, `g_CrouchWalkNoisePercent`, `g_debugai`, `g_debugcaptain`, `g_debugDisconnectpaths`, `g_deterministic`, `g_director_edition`, `g_disableplaneshooting`, `g_disableSquadCommands`, `g_do_vrp_traces`, `g_DoubletapTime`, `g_drawBadPlaces`, `g_drawphysics`, `g_drawPlayerBullets`, `g_drawvehiclesoundstate`, `g_droppedweaponlife`, `g_droppedweaponremovedistance`, `g_edicttest`, `g_enable_pophelmet`, `g_enableDisconnectpaths`, `g_enableIK`, `g_enablephysics`, `g_enableSentientPathUpdate`, `g_flight_3rdperson`, `g_flybysounddistance`, `g_flymoveinfo`, `g_footstepdecals`, `g_forceanim`, `g_ForceAnimationReload`, `g_havok_enable_backstepping`, `g_havok_min_mass`, `g_havok_world_bounds_override`, `g_havok_world_maxs`, `g_havok_world_mins`, `g_havokbullet`, `g_headshotKnockback`, `g_headtracking`, `g_helmet_damage_percent_actor`, `g_helmet_damage_percent_player`, `g_hudmap`, `g_invalliedspawnpool`, `g_invaxisspawnpool`, `g_kick_phantom_scaling_speed`, `g_knockback_angle_mult`, `g_knockback_snapto_mult`, `g_lastsave_mission`, `g_max_bullet_distance`, `g_max_corpses`, `g_max_impulse_threshold`, `g_max_ragdolls`, `g_min_impulse_threshold`, `g_MinMassToDisconnectPaths`, `g_minpainsoundtime`, `g_MinSizeToDisconnectPaths`, `g_MovementNoiseRadius`, `g_MultiKillDelay`, `g_NewEnemyHeightDifferential`, `g_nocover`, `g_non_physical_bodies`, `g_nonplayerhavokbulletrange`, `g_obfuscation_blown_time`, `g_obfuscation_crouch_mult`, `g_obfuscation_enable`, `g_obfuscation_min_distance`, `g_obfuscation_mult`, `g_obfuscation_prone_mult`, `g_obfuscation_stand_mult`, `g_obj1_attackers`, `g_obj1_defenders`, `g_obj2_attackers`, `g_obj2_defenders`, `g_obj3_attackers`, `g_obj3_defenders`, `g_obj4_attackers`, `g_obj4_defenders`, `g_object_kick_phantom_force`, `g_peace`, `g_peace_warmup`, `g_physicsbulletstrength`, `g_PhysicsCollisionDamageMult`, `g_PhysicsCollisionKnockbackMult`, `g_physicsexplosionscale`, `g_PhysicsMeleeKnockbackScalar`, `g_physvehicledamageaccelmod`, `g_physvehicledamagesteermod`, `g_PlacedTurretDimensions`, `g_plane_ai`, `g_playeraimwaistbend`, `g_playerBadPlaceDuration`, `g_playerBadPlaceRadius`, `g_playerGrenadeDamageAdjust_Crouch`, `g_playerGrenadeDamageAdjust_Prone`, `g_playerInvisible`, `g_playermedicdelay`, `g_playerpathhistory`, `g_playerPerfectShot`, `g_PV_usesmoothedspeed`, `g_ragdoll_kick_phantom_force`, `g_ragdollanimstrength`, `g_ragdollbulletstrength`, `g_ragdollcurrentscale`, `g_ragdollexplosionscale`, `g_readymajority`, `g_respawn_time`, `g_retreat_cost`, `g_retreat_delay`, `g_retreat_enable`, `g_retreat_respawn`, `g_retreat_time`, `g_RollVelocity`, `g_showdroptraces`, `g_showHitLocations`, `g_ShowNoiseRadius`, `g_showplanedest`, `g_showplanethinker`, `g_showplayerweaponswapprompt`, `g_spawnmultiple`, `g_taxiingplanesoundscale`, `g_teamautobalance`, `g_teamkillbanduration`, `g_teamkillwarn_message`, `g_TimeBeforeCarryWeaponAtHip`, `g_unlimitedammo`, `g_UprightWalkNoisePercent`, `g_use_voted_gametype`, `g_VehicleThinkGrenadeFrequency`, `g_VODPitchDown`, `g_VODPitchUp`, `g_VODYaw`, `g_wingman_debug`
- `dm_*` (168): `dm_admin_email`, `dm_admin_name`, `dm_aimassistZoom`, `dm_aimassistZoomTime`, `dm_alliesFrags`, `dm_allSecondaries`, `dm_ammoboxes_count_init`, `dm_ammoboxes_count_max`, `dm_ammotechSecondaries`, `dm_artilleryAmmoTime`, `dm_artilleryInternalAmmo`, `dm_artilleryMaxHealth`, `dm_artillerySupplyCount`, `dm_artillerySupplyMaxCount`, `dm_artillerySupplySize`, `dm_attackerAdvanceDelay`, `dm_axisFrags`, `dm_bandagespeed`, `dm_bleedtodeath`, `dm_bodytime_max`, `dm_bodytime_min`, `dm_chat_spam_time`, `dm_classesDeathDropBackpack`, `dm_classesDeathDropHealth`, `dm_classMaxHealth_ammotech`, `dm_classMaxHealth_corpsman`, `dm_classMaxHealth_engineer`, `dm_classMaxHealth_infantry`, `dm_clNoReticule`, `dm_combatClassesEnabled`, `dm_combatclassesenabled`, `dm_cornucopiaAmmo`, `dm_corpsmanAttentionDist`, `dm_corpsmanHealAmount`, `dm_corpsmanHealTime`, `dm_corpsmanMaxMorphine`, `dm_corpsmanMaxSulfa`, `dm_corpsmanReviveTime`, `dm_corpsmanSecondaries`, `dm_custom_TBP_ammoAssist`, `dm_custom_TBP_chargeDefuse`, `dm_custom_TBP_corpsmanHeal`, `dm_custom_TBP_corpsmanRevive`, `dm_custom_TBP_mineDetect`, `dm_custom_TBP_numPlayerBase`, `dm_custom_TBP_objective`, `dm_custom_TBP_reloadAssist`, `dm_custom_TBP_spotAssist`, `dm_custom_TBP_teamKill`, `dm_custom_TBP_weaponAssist`, `dm_deadmansammo`, `dm_deathDropWeapon`, `dm_def_cc_add`, `dm_def_cc_mul`, `dm_def_cc_sat`, `dm_def_mono_blur`, `dm_disabledClasses`, `dm_disabledWeapons`, `dm_dmviewkickmult`, `dm_dump_community_stats`, `dm_effectscontroller`, `dm_engineerDisarmExplSpeedup`, `dm_engineerMaxExplosives`, `dm_engineerPlantExplSpeedup`, `dm_engineerSecondaries`, `dm_explosivesArmTime`, `dm_explosivesDamage`, `dm_explosivesDisarmTime`, `dm_explosivesFuseTime`, `dm_explosivesRadius`, `dm_ffaAlliedPistol`, `dm_ffaMaxHealth`, `dm_ffaSecondaries`, `dm_finishingmovedist`, `dm_fullRestockAmmo`, `dm_grenade_count_init`, `dm_grenade_count_max`, `dm_grenades_loadout`, `dm_grenadesAllowed`, `dm_HeadShotAlwaysKillFOV`, `dm_HelmetDamageMultiplier`, `dm_incapacitatedMaxHealth`, `dm_infantrySecondaries`, `dm_infoThreshhold`, `dm_knockback_coeff`, `dm_landmineDefuseTime`, `dm_landmineDefuseTimeEngineer`, `dm_landmineMaxSpotDistance`, `dm_landmines_count_init`, `dm_landmines_count_max`, `dm_landminesAllowed`, `dm_landmineSpotMultCrouch`, `dm_landmineSpotMultProne`, `dm_landmineSpotMultStand`, `dm_landmineSpottingNarrowness`, `dm_largePlayerCount`, `dm_maxbodies`, `dm_mg_ammo_init`, `dm_mg_ammo_max`, `dm_mgAmmoTime`, `dm_mgCoolRate`, `dm_mgHeatRate`, `dm_mgInternalAmmo`, `dm_mgJamTime`, `dm_mgMaxHealth`, `dm_mgSupplyCount`, `dm_mgSupplyMaxCount`, `dm_mgSupplySize`, `dm_mgUserDistance`, `dm_modificationList`, `dm_objective_taken_string`, `dm_online_TBP_ammoAssist`, `dm_online_TBP_chargeDefuse`, `dm_online_TBP_corpsmanHeal`, `dm_online_TBP_corpsmanRevive`, `dm_online_TBP_mineDetect`, `dm_online_TBP_numPlayerBase`, `dm_online_TBP_objective`, `dm_online_TBP_reloadAssist`, `dm_online_TBP_spotAssist`, `dm_online_TBP_teamKill`, `dm_online_TBP_weaponAssist`, `dm_pistol_ammo_init`, `dm_pistol_ammo_max`, `dm_pistolsEnabled`, `dm_playerPostEffect`, `dm_playerPostEffectDisable`, `dm_playerspawn_method`, `dm_playerspawn_method_alt`, `dm_playerspawn_poisontime`, `dm_playerspawn_threshhold`, `dm_postroundwaittime`, `dm_ptppr_maxdamage`, `dm_ptppr_maxpitch`, `dm_ptppr_maxroll`, `dm_ptppr_maxyaw`, `dm_ptppr_restorevel`, `dm_ptppr_scheme`, `dm_reset_scores`, `dm_rifle_ammo_init`, `dm_rifle_ammo_max`, `dm_satchelcharges_count_init`, `dm_satchelcharges_count_max`, `dm_satchelChargesAllowed`, `dm_secondsLeftInMatch`, `dm_serverDesc`, `dm_smg_ammo_init`, `dm_smg_ammo_max`, `dm_sniperWobbleAzAmplitude`, `dm_sniperWobbleAzPeriod`, `dm_sniperWobbleDuration`, `dm_sniperWobbleIncAmplitude`, `dm_sniperWobbleIncPeriod`, `dm_statusThreshhold`, `dm_teamdamage`, `dm_unhealthyIconThreshold`, `dm_use_custom_TBP`, `dm_useHagInitialBulletCount`, `dm_vod_cc_add`, `dm_vod_cc_mul`, `dm_vod_cc_sat`, `dm_vod_mono_blur`, `dm_voice_spam_time`, `dm_volatileAmmo`, `dm_votemajority`, `dm_voting_kick_page`, `dm_voting_map_page`, `dm_waitfortransitionflag`
- `r_*` (102): `r_auto_replicants`, `r_bloom_color`, `r_bloom_intensity`, `r_bloom_scene`, `r_bloom_threshold`, `r_bulletdecalbasesize`, `r_bulletdecaloffset`, `r_bulletdecalzoffset`, `r_cc_add`, `r_cc_mul`, `r_cc_radialBlur`, `r_cc_sat`, `r_constregtest`, `r_disable_hag_replicants`, `r_disable_proc_anim`, `r_draw_server_hag`, `r_draw_skel`, `r_draw_skel_names`, `r_draw_skel_size`, `r_drawcharacters`, `r_drawcliententities`, `r_drawcollmeshes`, `r_drawflares`, `r_drawnaturals`, `r_drawparticles`, `r_drawreplicants`, `r_drawshore`, `r_drawshorenormals`, `r_drawsky`, `r_drawwater`, `r_drawworldaxes`, `r_dumpdecals`, `r_dumpentities`, `r_findcracks`, `r_first_person_zclear`, `r_flare_back_size`, `r_flare_fade`, `r_flare_fp_occlusion`, `r_flare_occlusion_scale`, `r_flare_show_occlusion`, `r_flare_size`, `r_footstepdecalsize`, `r_footstepdistance`, `r_forcesync`, `r_haglog`, `r_hardwareonly`, `r_HSVCorrection`, `r_infinite_farplane_mul`, `r_load_biased_lods`, `r_lockable_backbuffer`, `r_lod_debug`, `r_lod_draw_distance`, `r_lod_draw_names`, `r_lod_draw_ratio`, `r_lod_nolodsonly`, `r_max_replicant_vertices`, `r_max_replicant_vtx_buf_size`, `r_minimize_render_lag`, `r_mono_blur`, `r_multithread`, `r_no_alpha`, `r_overdraw`, `r_overdraw_color`, `r_perfanalyze`, `r_perfcount`, `r_postfx`, `r_postfx_mode_tweak`, `r_postfx_reload`, `r_postfx_save`, `r_ps_generation`, `r_radial_scale`, `r_reflect_particles`, `r_reloadshaders`, `r_replicant_divide`, `r_resetdecals`, `r_scene_color`, `r_sepia_fade`, `r_shear`, `r_sky_fog_far`, `r_sky_fog_near`, `r_slideshow_black`, `r_slideshow_fadein`, `r_slideshow_fadeout`, `r_slideshow_loadingbar_virtual_width`, `r_slideshow_loadingbar_virtual_x_offset`, `r_slideshow_sustain`, `r_slideshow_sustain_mp`, `r_slideshow_underbar_virtual_width`, `r_slideshow_underbar_virtual_ypos`, `r_softwarevertex`, `r_sw_tracers`, `r_test_fadein`, `r_test_fadeout`, `r_use_infinite_farplane`, `r_useinsets`, `r_uselods`, `r_vs_generation`, `r_wdb_bounds_dist`, `r_xmax_factor`, `r_xmin_factor`, `r_ymax_factor`, `r_ymin_factor`
- `cg_*` (82): `cg_adjust_bullet_tracers`, `cg_allied_side`, `cg_allies_icon_maxdist`, `cg_allies_icon_maxscale`, `cg_allies_icon_minscale`, `cg_allies_icon_offset`, `cg_bullet_tracer_external_radius`, `cg_bullet_tracer_internal_radius`, `cg_crosshair_dot`, `cg_crosshair_friend_dot`, `cg_crosshair_friend_horizontal`, `cg_crosshair_friend_vertical`, `cg_crosshair_horizontal`, `cg_crosshair_vertical`, `cg_cull_factor`, `cg_disable_hag_interp`, `cg_draw_allies_icon_current`, `cg_footstepsdisabled`, `cg_grenades_loadout`, `cg_hudTextOutline`, `cg_introMapDisabled`, `cg_invobjno`, `cg_lodrange_a`, `cg_lodrange_b`, `cg_lodrange_c`, `cg_maximum_number_of_bulletimpacts`, `cg_npc_height_offset`, `cg_num_objectives`, `cg_obj1_attackers`, `cg_obj1_defenders`, `cg_obj2_attackers`, `cg_obj2_defenders`, `cg_obj3_attackers`, `cg_obj3_defenders`, `cg_obj4_attackers`, `cg_obj4_defenders`, `cg_particle_cull_radius`, `cg_playeraimwaistbend`, `cg_showeffects`, `cg_showviewmodelanim`, `cg_te_animtexframelock`, `cg_te_animtexframerate`, `cg_te_animtexnumframes`, `cg_te_blur`, `cg_te_count2`, `cg_te_deathbounce`, `cg_te_deathmodel`, `cg_te_globalscale`, `cg_te_life_rnd`, `cg_te_lockscale`, `cg_te_noise`, `cg_te_particle_filter`, `cg_te_randomtextureanimation`, `cg_te_scale_y`, `cg_te_scalecap`, `cg_te_scalecap_y`, `cg_te_scalemax_y`, `cg_te_scalemin_y`, `cg_te_scalerate_y`, `cg_te_spawncull`, `cg_te_spawnfactor_lod1`, `cg_te_spawnfactor_lod2`, `cg_te_spawnfactor_lod3`, `cg_te_sprite_lighting`, `cg_te_sprite_orientation`, `cg_te_sprite_origin_x`, `cg_te_sprite_origin_y`, `cg_te_texturevolumetric`, `cg_te_uscale`, `cg_te_uscalecap`, `cg_te_uscalerate`, `cg_te_uspeed`, `cg_te_uspeed_max`, `cg_te_uvrot`, `cg_te_vscale`, `cg_te_vscalecap`, `cg_te_vscalerate`, `cg_te_vspeed`, `cg_te_vspeed_max`, `cg_triggertrace`, `cg_viewmodelanimblend`, `cg_viewoffset`
- `sv_*` (70): `sv_ablegroupname`, `sv_abort_map_rotation`, `sv_aimingspeedmult`, `sv_allow_network_tunneling`, `sv_allowed_allied_skins`, `sv_allowed_allied_skins_save`, `sv_allowed_axis_skins`, `sv_allowed_axis_skins_save`, `sv_amaphasloaded`, `sv_bakergroupname`, `sv_bandagingspeedmult`, `sv_clientguidip`, `sv_clienttracer`, `sv_community`, `sv_communitystats`, `sv_crouchrunspeedmult`, `sv_crouchwalkspeedmult`, `sv_debugspawnpoints`, `sv_debugspawnpointsskip`, `sv_disablebleeding`, `sv_dmaimingspeedmult`, `sv_dmholsteredspeedmult`, `sv_dumpGameState`, `sv_entitystatesperclient`, `sv_kickrestrict`, `sv_ladenspeedmult`, `sv_master2`, `sv_master3`, `sv_master4`, `sv_master5`, `sv_maxkills`, `sv_maxteambonus`, `sv_maxtimeonline`, `sv_minkills`, `sv_minteambonus`, `sv_mintimeonline`, `sv_netReport`, `sv_netReportInterval`, `sv_newsOfTheDayURL`, `sv_nocull`, `sv_nosave`, `sv_pingrestrict`, `sv_playerKnockDamageMult`, `sv_playerKnockEnable`, `sv_playerlimpenable`, `sv_playerShellShockEnable`, `sv_playerWaterDepth`, `sv_postthink`, `sv_pronespeedmult`, `sv_punkbuster`, `sv_referencedMods`, `sv_reload_hags_on_restart`, `sv_rented`, `sv_restrict_ammotech`, `sv_restrict_closerange`, `sv_restrict_corpsman`, `sv_restrict_engineer`, `sv_restrict_infantry`, `sv_restrict_mg`, `sv_restrict_rifle`, `sv_restrict_smg`, `sv_restrict_sniperrifle`, `sv_shellshockspeedmult`, `sv_showdeeptraceshapes`, `sv_textfilter`, `sv_textfiltersourcefile`, `sv_timeout_maptrans`, `sv_waterRunSpeed`, `sv_waterWalkSpeed`, `sv_weaponmovementmult`
- `ui_*` (65): `ui_bigtext`, `ui_combatclass`, `ui_compass_flight`, `ui_crosshair_debug`, `ui_csc_advance`, `ui_csc_assemble`, `ui_csc_cover`, `ui_csc_fallback`, `ui_disable_sepia_on_pause`, `ui_dmhud`, `ui_drawdebug`, `ui_entering_mp`, `ui_first_time_makin_shell`, `ui_first_time_mp`, `ui_flight`, `ui_flight_activebomb`, `ui_flight_damage`, `ui_flight_damage_front`, `ui_flight_damage_left`, `ui_flight_damage_right`, `ui_flight_damage_tail`, `ui_flight_maxbombs`, `ui_flight_vehicle_health`, `ui_force_stance`, `ui_gametypestring`, `ui_hand_signal`, `ui_hudmedic`, `ui_ignoremodtext`, `ui_logged_in`, `ui_maplist`, `ui_mod_commit`, `ui_moddlserveraction`, `ui_moddlservertext`, `ui_moddlurlaction`, `ui_moddlurltext`, `ui_model_is_allowed`, `ui_models_show_all`, `ui_modincompattext`, `ui_moviesubtitle`, `ui_nevada_hud`, `ui_numDeaths`, `ui_NumHiddenComplete`, `ui_NumHiddenObjectives`, `ui_player_rank`, `ui_playing_in_engine_cinematic`, `ui_popupfact`, `ui_secondary`, `ui_shell_first_time`, `ui_showmedals`, `ui_showmodel_allies`, `ui_skip_teenratingscreen`, `ui_stance`, `ui_subtitle_chars_per_primetime`, `ui_subtitle_fadeintime`, `ui_subtitle_fadeouttime`, `ui_subtitle_fontname`, `ui_subtitle_fontname_small`, `ui_subtitle_primetime`, `ui_teenrating_fadein`, `ui_teenrating_fadeout`, `ui_teenrating_stay`, `ui_usekey_binding`, `ui_using_advanced_create`, `ui_visible_mission1`, `ui_wv_hud`
- `(bare)` (30): `actorkickobject`, `allowmissinganims`, `consolekey`, `debugmessages`, `dodeeptrace`, `dontreadconfig`, `drawPosition`, `fastload`, `freelook`, `gameconfig`, `gamesub`, `getsurfacetype`, `havokactormove`, `havokcapsules`, `havokmonitors`, `havokplayermove`, `havokvdb`, `modbase`, `pagememory`, `playerkickobject`, `subtitleAlpha`, `viewheadmodel`, `viewheadskin`, `viewmodelblend`, `viewmodelsyncrate`, `viewweapon`, `wakewithvehicle`, `xcam`, `ycam`, `zcam`
- `com_*` (24): `com_assert`, `com_autodialdata`, `com_cinematic_running`, `com_directorsedition`, `com_disable_player_waist_bend`, `com_fpu_exception_level`, `com_gr2_crc`, `com_groupallieswins`, `com_groupaxiswins`, `com_hag_trace_player_snap`, `com_hag_trace_snapshot`, `com_inv_obj_2`, `com_inv_obj_3`, `com_inv_obj_4`, `com_machinespec`, `com_machinespeed_mhz`, `com_memclear`, `com_no_anim_on_demand`, `com_no_autocache_read`, `com_no_autocache_write`, `com_performanceratio`, `com_petrify_entities`, `com_pose_lod_bias`, `com_weapandclass_restrictions`
- `cl_*` (20): `cl_attract_mode_time`, `cl_avidemo`, `cl_clnocon`, `cl_damagefeedback`, `cl_enableGameSpyAuxiliaryQuery`, `cl_force_attract`, `cl_icon_max_scale`, `cl_icon_min_scale`, `cl_icon_scale_range`, `cl_maxpacketsforce`, `cl_mohoconnect_timeout`, `cl_preconnect_timeout`, `cl_previewBuild`, `cl_profiler_cull_zeros`, `cl_punkbuster`, `cl_rentedRanges`, `cl_sku`, `cl_textfilter`, `cl_timeout_maptrans`, `cl_widescoreboard`
- `ai_*` (11): `ai_actorAvoidTime`, `ai_actorscollide`, `ai_aimangleLR`, `ai_forcerebuild`, `ai_navturndebug`, `ai_norebuild`, `ai_playerlastattackerthreatbonus`, `ai_prefer_dynamiccovernode_distancesqr`, `ai_printbadnodes`, `ai_show_turretcantarget`, `ai_showaiminfo`
- `viewhag_*` (9): `viewhag_animmode`, `viewhag_cameradistance`, `viewhag_camerayaw`, `viewhag_forceloop`, `viewhag_motionmode`, `viewhag_showjoints`, `viewhag_usecamera`, `viewhag_useikonblend`, `viewhag_weapon`
- `aim_*` (8): `aim_eyelimitD`, `aim_eyelimitL`, `aim_eyelimitR`, `aim_eyelimitU`, `aim_headlimitD`, `aim_headlimitL`, `aim_headlimitR`, `aim_headlimitU`
- `in_*` (7): `in_debugjoystick`, `in_disablealttab`, `in_joyBallScale`, `in_midi`, `in_midichannel`, `in_mididevice`, `in_winxp`
- `path_*` (5): `path_drawcovernodes`, `path_drawexcludedlinks`, `path_drawincludedlinks`, `path_drawmapcells`, `path_drawpathnodes`
- `s_*` (5): `s_audiotypepriority`, `s_disabled_streamed`, `s_max3dchannels`, `s_numobjects_per_frame`, `s_soundchannelpriority`
- `water_*` (5): `water_damping`, `water_maxamplitude`, `water_maxtick`, `water_maxvelocity`, `water_restoration`
- `global_*` (4): `global_light_ambientcolor`, `global_light_ambientdirectionalcolor`, `global_light_color`, `global_light_shadow_direction`
- `l_*` (4): `l_eventlimit`, `l_eventstats`, `l_showevents`, `l_timeevents`
- `wdb_*` (4): `wdb_distancecull`, `wdb_lock_visibility`, `wdb_usefrustumcull`, `wdb_usemanvis`
- `moho_*` (3): `moho_buddy_add_response`, `moho_nick`, `moho_password`
- `net_*` (3): `net_multiLANpackets`, `net_noipx`, `net_noudp`
- `perf_*` (3): `perf_report`, `perf_report_percentages`, `perf_report_sorted`
- `tut_*` (3): `tut_disable`, `tut_post_time`, `tut_source_file`
- `vod_*` (3): `vod_override`, `vod_rand_heal`, `vod_rand_kill`
- `win_*` (3): `win_dedicated_sleep`, `win_hinstance`, `win_wndproc`
- `alog_*` (2): `alog_loop`, `alog_path`
- `draw_*` (2): `draw_physics_vehicle_info`, `draw_physics_vehicle_wheels`
- `ia_*` (2): `ia_game_info_text_1`, `ia_game_info_text_2`
- `screenpos_*` (2): `screenpos_x`, `screenpos_y`
- `showceginfo_*` (2): `showceginfo_angle`, `showceginfo_dist`
- `SquadData_*` (2): `SquadData_Medic_Experience`, `SquadData_NumCarryOverActors`
- `vid_*` (2): `vid_xpos`, `vid_ypos`
- `cm_*` (1): `cm_collisionresponse`
- `community_*` (1): `community_ignorelist`
- `filter_*` (1): `filter_enabled`
- `force_*` (1): `force_hag_register`
- `fs_*` (1): `fs_cdpath`
- `gs_*` (1): `gs_sbbt`
- `hack_*` (1): `hack_verify_class_map`
- `havok_*` (1): `havok_ragdoll_max_soft_blend_time`
- `m_*` (1): `m_up`
- `material_*` (1): `material_debug`
- `medic_*` (1): `medic_maxwaterhealheight`
- `pb_*` (1): `pb_uiprintenabled`
- `physics_*` (1): `physics_wakeonload`
- `profiler_*` (1): `profiler_dump_directory`
- `rescue_*` (1): `rescue_ragdoll`
- `shellmenu_*` (1): `shellmenu_root_menu`
- `track_*` (1): `track_memory`
- `turret_*` (1): `turret_safety_radius`

### Commands (117)

- `(bare)` (60): `+cameralook`, `+togglemouse`, `+tutorial`, `-cameralook`, `addPersonToIgnoreListResponse`, `addstringtorotation`, `allowshellmapload`, `altMenuWidgetCommand`, `applysettings`, `bookmarkcurrentserver`, `bookmarkthisserver`, `browsemissingmodurl`, `cancelpreconnect`, `choosefile`, `clearfilters`, `clientban`, `closePopup`, `continuepreconnect`, `cvarspawnlist`, `debugscript`, `describemedal`, `downloadmissingmod`, `downloadscomplete`, `dumprestrictions`, `dumpskins`, `executeCvar`, `gameinfo`, `getpatch`, `gogetpatch`, `hidetutorial`, `ignoremissingmod`, `jigglemenu`, `joinRoom`, `launchbrowsershutdown`, `leaveRoom`, `loadshell`, `loadstats`, `midiinfo`, `mohodisconnect`, `popupfactsaction`, `ProfileScrollDown`, `ProfileScrollUp`, `removePersonFromListResponse`, `rescanmissingmods`, `resetactivestates`, `respondToAddRequest`, `scriptlist`, `setaliasdistances`, `setaliasvolume`, `setByCvar`, `showmedals`, `startnextmap`, `stopslideshow`, `switchDisplayModel`, `switchDisplayTeam`, `viewhagattachlist`, `viewhagspawnlist`, `viewscrub`, `viewsetanim2`, `weaplist`
- `viewhag_*` (26): `viewhag_action`, `viewhag_addactiontosequence`, `viewhag_angles`, `viewhag_animate`, `viewhag_attach`, `viewhag_blend`, `viewhag_blendcurrandprev`, `viewhag_delete`, `viewhag_deleteall`, `viewhag_detach`, `viewhag_detachall`, `viewhag_fakemap`, `viewhag_listactions`, `viewhag_nexthag`, `viewhag_origin`, `viewhag_pickaction`, `viewhag_pickbone`, `viewhag_playsequence`, `viewhag_prevhag`, `viewhag_randomsequence`, `viewhag_removeactionfromsequence`, `viewhag_scale`, `viewhag_setmodel`, `viewhag_setupsequence`, `viewhag_spawn`, `viewhag_spawnceg`
- `alog_*` (18): `alog_begin`, `alog_begin_end`, `alog_clear`, `alog_clock`, `alog_dump`, `alog_end`, `alog_exclude`, `alog_hint`, `alog_include`, `alog_include_client_ents`, `alog_load`, `alog_pause`, `alog_pick`, `alog_play`, `alog_play_stop`, `alog_save`, `alog_stop`, `alog_usage`
- `ui_*` (4): `ui_closefact`, `ui_displayfact`, `ui_update_difficulty`, `ui_update_moviepreview`
- `cg_*` (2): `cg_choosespawntag`, `cg_reseteffectcmdcvars`
- `cmgs_*` (1): `cmgs_dumpgrandtotals`
- `cvar_*` (1): `cvar_savegame_restart`
- `post_*` (1): `post_fx`
- `preconnect_*` (1): `preconnect_enablepunkbuster`
- `r_*` (1): `r_perfanalyze`
- `reboot_*` (1): `reboot_game`
- `tut_*` (1): `tut_reload`

## Caveats

- Only statically-visible registration in `mohpa.exe` is
  catalogued. Cvars/commands registered from scripts, configs,
  the dedicated server binary, or dynamically-named sites are
  absent or in the reference/ambiguous lists, not the catalogs.
- Flags are recorded raw; flag-bit semantics (archive, server
  info, cheat, etc.) are not derived here.
- Handler addresses are retail addresses for cross-reference
  against the classification ledger (area per registration
  function is in the ledgers); they identify where retail
  behaviour lives, not code to copy.
- Case: names are catalogued case-sensitively as registered;
  Q3-family lookup is case-insensitive, so case-variant
  duplicates, if any, are separate rows pointing at one cvar.

## Ledgers

- `ledgers/pa-cvars.csv` — one row per cvar name: defaults,
  flags, sites, patterns, registration functions + areas,
  server/source presence.
- `ledgers/pa-cvar-sites.csv` — one row per registration site.
- `ledgers/pa-commands.csv` / `pa-command-sites.csv` — same
  for commands (handler addresses, NULL-handler split).
- `ledgers/pa-console-references.csv` — set/get/remove
  reference names, incl. never-registered-here flags.
- `ledgers/pa-console-ambiguous.csv` — unresolved registrar
  sites.
- `ledgers/pa-console-summary.json` — every count above.

Regenerate:

```
pa_console_surface.py --exe mohpa.exe --server mohpa_server.exe \
    --classified functions_classified.csv \
    --source-root OpenMOHTech/code \
    --out-dir docs/research/pacific-assault
```
