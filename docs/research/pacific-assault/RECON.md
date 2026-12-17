# Medal of Honor: Pacific Assault — MOH-Tech binary recon

Source: John's EA App install, `MOHPA.Except.Main.zip` (sha256 `41af45a4…`, verified by parent),
extracted at `extracted/`, 47 files, 66 MB. `Main/` game data excluded.
Version: cvar `version = "Medal of Honor Pacific Assault 1.2"`, PE ProductVersion `1, 2, 1, 280`,
build-date string `Mar 23 2005`, `win-x86`.
Method: hand-written PE parser (`pe.py`), strings census restricted to `.rdata`+`.data`
(`census.py`, `*.rdata.txt`), cvar-registration extraction by scanning call sites to the
`Cvar_Get`-equivalent (`cvars.py` → `mohpa.exe.cvars.txt`, `mohpa_server.exe.cvars.txt`),
targeted `objdump -d` around string xrefs. Extracted files not modified.

## 0. Headline verdict

MOH-Tech is **not** LithTech and **not** a fresh engine. It is the **MoHAA codebase**
(id Tech 3 → Ritual ÜberTools → 2015/EA MoHAA) carried forward and heavily extended:
source path `z:\mohpc\mohaa\newmohpa\` is compiled into the filesystem code, the
console/cvar/command system, `.pk3` FS, BSP collision (`CM_LoadMap`, BSP v19–21),
snapshot netcode (`svc_*`), and the fgame Listener/Event script system
(`ScriptThread`, `waittill`, class/event dump) are all MoHAA/id heritage.
On top of that EA LA replaced the renderer wholesale (Direct3D 9, no OpenGL anywhere),
replaced skeletal animation with Granny (`.hag`/`.gr2`, `mohpa_hag.dll`), added
Havok physics/ragdoll/vehicles, Miles 6.6a audio, Bink video, a terrain/worlddb
world layer with antiportals and "prain", and EA's FESL online stack beside GameSpy.
"LithTech Jupiter" is wrong: zero LithTech/Monolith/Jupiter/Talon strings, no `.dtx/.ltb`,
no LithTech DLLs. The one `.rez` hit is real but it is EA's own archive support in the FS
(`ERROR: Rez file is using an unsupported compression codec %s`, magic string `MOPA`),
which is probably how the LithTech rumour started.

This EA App copy is also **post-patched**: GameSpy hostnames read `*.openspy.net`
(`mohpa.openspy.net`, `peerchat.openspy.net`, `gpcm.openspy.net`, motd URLs) — a
same-length string patch (`gamespy`→`openspy`, `.com`→`.net`) applied long after 2005,
and the client PE header has been compacted/scrubbed (see §2.1). DSLauncher is
additionally wrapped in EA's Origin OOA DRM (see §1, §2.5).

## 1. Inventory (47 files)

Sizes in bytes; md5 truncated to 8 hex (full md5s reproducible with `md5sum`).

| File | Size | md5 |
|---|---:|---|
| `00000000.016` | 124920 | `7c0d00c8` |
| `00000000.256` | 250680 | `7a2920d2` |
| `00000001.016` | 249724 | `61fd4867` |
| `00000001.256` | 250660 | `25ea4806` |
| `Core/Activation.dll` | 615704 | `131ab43e` |
| `Core/Activation64.dll` | 874776 | `4d0bc727` |
| `Core/ActivationUI.exe` | 1660184 | `0e05035d` |
| `Core/QtCore4.dll` | 2923008 | `332c820c` |
| `Core/QtGui4.dll` | 9671168 | `9cd4ed74` |
| `Core/QtNetwork4.dll` | 1226752 | `6a53c75d` |
| `Core/QtWebKit4.dll` | 18627072 | `f6a59c66` |
| `Core/QtXml4.dll` | 411648 | `1e25ad0a` |
| `Core/QtXmlPatterns4.dll` | 3514368 | `84dee752` |
| `Core/codecs/qcncodecs4.dll` | 143872 | `becc64bc` |
| `Core/codecs/qjpcodecs4.dll` | 172544 | `166f1cb7` |
| `Core/codecs/qkrcodecs4.dll` | 79872 | `fe9e3f73` |
| `Core/codecs/qtwcodecs4.dll` | 158208 | `700135a4` |
| `Core/imageformats/qgif4.dll` | 28672 | `3205167b` |
| `Core/imageformats/qico4.dll` | 32256 | `781ef5f9` |
| `Core/imageformats/qjpeg4.dll` | 211968 | `c3debf16` |
| `Core/libeay32.dll` | 1148928 | `b16b46de` |
| `Core/phonon4.dll` | 328704 | `56cb079c` |
| `Core/ssleay32.dll` | 269312 | `d0e18903` |
| `DSLauncher.exe` | 296880 | `10b64ece` |
| `Support/EA Help/Technical Support.en_US.rtf` | 62711 | `02a05458` |
| `Support/Read Me.lnk` | 1082 | `5c39ebd2` |
| `Support/eula/en_US_eula.htm` | 145474 | `be8a7917` |
| `Support/mnfst.txt` | 12413 | `67b78465` |
| `Support/readme/readme.txt` | 48705 | `71f9ac4c` |
| `binkw32.dll` | 351232 | `09bdd1bb` |
| `gp.info` | 3 | `10400c6f` |
| `ippFFTWater.dll` | 159744 | `56837cb3` |
| `mohpa.exe` | 9708214 | `9aa24463` |
| `mohpa_hag.dll` | 333312 | `0bfe71ab` |
| `mohpa_server.exe` | 8894384 | `b4869b45` |
| `mohpa_setup.exe` | 4050944 | `ae157a2a` |
| `msvcr70.dll` | 344064 | `9972a6ed` |
| `snddrivers/mss32.dll` | 372864 | `fea390c0` |
| `snddrivers/mssa3d.m3d` | 100352 | `c42a3b9f` |
| `snddrivers/mssds3d.m3d` | 83456 | `fb398027` |
| `snddrivers/mssdsp.flt` | 111104 | `e351dd46` |
| `snddrivers/mssdx7.m3d` | 92160 | `679cd027` |
| `snddrivers/msseax.m3d` | 118272 | `9b02a6cb` |
| `snddrivers/mssmp3.asi` | 149504 | `c6bf2dd9` |
| `snddrivers/mssrsx.m3d` | 372224 | `d34ca9a0` |
| `snddrivers/msssoft.m3d` | 79360 | `59b35eb0` |
| `snddrivers/mssvoice.asi` | 214528 | `b6bcba8d` |

### Roles

- **`mohpa.exe`** (9,708,214; md5 `9aa24463d465745f5339ae17c1504ecd`) — the whole game,
  monolithic: engine + renderer + fgame + UI + client + listen server. No game DLLs.
- **`mohpa_server.exe`** (8,894,384; md5 `b4869b45…`) — same monolith built as dedicated
  server (`dedicated` defaults 1 vs 0). Still contains renderer/UI code (imports d3d9/bink).
- **`mohpa_setup.exe`** (4,050,944; md5 `ae157a2a…`) — MFC 7.0 static "Setup Utility"
  (OriginalFilename `Launcher.exe`): video/audio options, hardware detection, safe-mode
  dialog; 3.78 MB of its 4.05 MB is `.rsrc` (dialogs/bitmaps, many languages).
- **`mohpa_hag.dll`** (333,312; md5 `0bfe71ab…`) — Granny runtime, built by EA from source
  (`z:\mohpa\granny\source\contain.inl`, `./source/granny_*.cpp` assert paths), renamed.
  635 exports, **all** `Granny*`. No Havok in it (Havok is static in the exes).
- **`DSLauncher.exe`** (296,880) — dedicated-server setup GUI
  (FileDescription `PacificAssault_Server_Setup`, "Created by Stuart Fullmer",
  PDB `z:\mohpa\source\DSLauncher\Release\DSLauncher-main.pdb`). Writes `server.cfg`,
  launches `mohpa_server.exe +exec server.cfg`. In this release it is OOA-wrapped (§2.5).
- **`binkw32.dll`** (351,232) — RAD Bink 1.5y (2003-09-24). Game imports 9 Bink functions
  incl. `_BinkDX9SurfaceType@4`.
- **`ippFFTWater.dll`** (159,744) — Intel IPP FFT subset, 5 exports
  (`ippiFFTInitAlloc_C_32fc` etc.), loaded dynamically by the exe
  (`No ipp matching to CPU was found during the Waterfall`) for FFT ocean water.
  Only consumer of `msvcr70.dll`.
- **`msvcr70.dll`** (344,064) — MSVC 7.0 CRT (7.00.9466.0), shipped for ippFFTWater;
  the game exes static-link their CRT (no `msvcr*` import).
- **`snddrivers/`** (10 files) — Miles Sound System 6.6a (RAD, 2004-04-02):
  `mss32.dll` (372,864; 364 exports) + 3D providers (`mssds3d/mssdx7/msseax/mssa3d/
  mssrsx/msssoft.m3d`), `mssdsp.flt`, `mssmp3.asi`, `mssvoice.asi`.
  Loaded at runtime via `s_milesdriver`; not in the exe import table.
- **`Core/`** (19 files, ~41 MB) — EA Origin/EA App DRM ("OOA" 4.10.0.680, 2015-08-31):
  `Activation.dll`/`Activation64.dll` ("EA DRM Helper"), `ActivationUI.exe` (Qt4 UI),
  Qt 4.8.2/4.9.2 DLLs + codecs/imageformats/phonon, OpenSSL 1.0.1h
  (`libeay32/ssleay32`). Not part of the 2004 game; only DSLauncher references it.
- **`00000000.016/.256`, `00000001.016/.256`** — Windows BMPs, 640×390:
  `.016` = 4bpp (16-colour), `.256` = 8bpp (256-colour) variants of two splash images.
  No filename references in any exe string table (probably setup/installer splash
  fallback picked by colour depth, or leftovers).
- **`gp.info`** — 3 bytes: `2\r\n`. Probably a GameSpy/registration or patch-level marker;
  no string reference found.
- **`Support/`** — readme (48,705), EULA, tech-support RTF, `mnfst.txt` (EA installer
  manifest listing files incl. ones not in this zip), `Read Me.lnk`.

Not present: `Main/` + `mainmp/` data (pk3/rez archives, maps, models, scripts, shaders),
PunkBuster binaries (`pb/`), any editor.

## 2. PE analysis

All game binaries: PE32 i386, GUI subsystem, linker **7.10 = Visual Studio .NET 2003
(VC7.1)**, OS/subsystem version 4.0, no ASLR/DEP flags (`DllCharacteristics` 0 except hag
`0x0400` NO_SEH), relocations stripped in exes (fixed base `0x400000`), RTTI effectively
off in the game exes (only 10 `.?AV` names: std exceptions + `ScriptException`, `ComErr`).

### 2.1 mohpa.exe — header-compacted/scrubbed by the digital re-release

| Section | VA (RVA) | VSize | Raw size | Chars |
|---|---|---:|---:|---|
| `.text` | `0x1000` | `0x7b4000` | 8,074,137 | `0xe0000020` (RWX) |
| `.rdata` | `0x7b5000` | `0x134000` | 1,260,049 | `0xc0000040` (RW) |
| `.data` | `0x8e9000` | `0x1347000` | 301,609 | `0xc0000040` (RW) |
| `.tls` | `0x1c30000` | `0x1000` | 9 | RW |
| `.rsrc` | `0x1c31000` | `0x112b6` | 70,326 | R |

Anomalies vs the server exe (which is a pristine 2004 link): `FileAlignment 0x200`
(server `0x1000`), raw section sizes trimmed to exact bytes (no alignment padding),
`BaseOfData = 0xc`, `SizeOfImage = 0x1c422b6` (unaligned), PE timestamp
`5653828` = 1970-03-07 (garbage/zeroed-ish), checksum 0, no certificate, no bound-import
or IAT directory, `.text` RWX and `.rdata` writable, an **export directory with 32
exports whose names and RVAs are all zeroed**, and a CodeView debug entry whose
`RSDS` signature/GUID/PDB path are zeroed (debug timestamp survives: 2005-03-23,
matching the `Mar 23 2005` build string). Section entropy is normal
(`.text` 6.53, `.rdata` 5.50) — **not packed/encrypted**; somebody (EA's digital
pipeline) ran a PE-compaction/scrub pass over it. `.data` virtual size 20.2 MB is
mostly BSS (raw 0.3 MB) — big static tables (cvar/class/entity arrays).
Entry `0x7017ef`. Imports: 437 functions / 15 DLLs (full list in `pe-main.txt`):
`kernel32` 164, `user32` 64, `wsock32` 30, `winmm` 11, `tapi32` 9 (modem-era dial-up
code still linked), `advapi32` 8 (registry), `gdi32` 7, `binkw32` 9, `mohpa_hag` 129
(≈124 unique Granny), `d3d9` 1 (`Direct3DCreate9` only — everything else via COM),
plus `netapi32` (Netbios), `psapi` (EmptyWorkingSet), `shell32`, `shfolder`,
`ws2_32` (WSAIoctl). No OpenGL, no DirectInput/DirectSound imports (Win32 messages +
Miles), no `msvcr*`.

### 2.2 mohpa_server.exe — pristine

`.text` 7,426,048 raw (`0x60000020` RX), `.rdata` 1,142,784 (R), `.data` vsize
`0x132de1c`, `.tls`, `.rsrc` 73,728. Timestamp **2004-12-14 03:19:53Z**, checksum
`0x889e68`, Authenticode certificate overlay 6,064 B, intact CodeView:
`Z:\MOHPA\game\mohpa_server.pdb`. So the server binary in the 1.2 package is a
Dec-2004 link (resource version still bumped to 1.2.1.280) while the client is
Mar-2005. Imports: 433 / same 15 DLLs; wsock32 by ordinal (30), hag 128.

### 2.3 mohpa_setup.exe

`.text` 200,704; `.rdata` 53,248; `.data` 12,288; `.rsrc` 3,780,608. Timestamp
2004-10-20. Unicode MFC 7.0 static (`AfxWnd70su`, RTTI class names present:
`CLauncherApp`, `CVideoOptions`, `CAudioOptions`, `CSystemOptions`,
`CSafeModeDialog`, `CLauncherPropertyPage`). Imports 358: user32 128, kernel32 144,
gdi32 33, ole32/oleaut32/comctl32 (property sheets), advapi32 12, `d3d9`
(`Direct3DCreate9`, for adapter enumeration), shfolder/shlwapi/comdlg32/winspool.
Load-config + delay-import directories present. No debug directory.

### 2.4 mohpa_hag.dll — pure Granny

`.text` 263,168; `.rdata` 38,912; `.data` 17,920; `.CRT`; `.reloc`. Base `0x10000000`,
timestamp 2004-10-27, linker 7.10. Imports only kernel32 (20) + user32 MessageBoxA.
**635 exports, every one `Granny*`** (functions stdcall-decorated, plus data exports
like `GrannyAnimationType`, `GrannyIdentityTrackMask`, pixel-format structs).
Includes the full file-builder/texture-compression side (`GrannyBeginFile`,
`GrannyBinkCompressTexture`, S3TC, Oodle0/1, NGC swizzles) — i.e. a complete Granny
SDK build, not a trimmed runtime. Assert paths `./source/granny_*.cpp` (49 files) and
`z:\mohpa\granny\source\contain.inl` show EA compiled it themselves into this DLL.
**HAG** is EA's model system name, not Havok: `.hag` is the model-definition format
(successor to `.tik`; extension lists `.tik;.skd;.moh;.gr2;.hag`), `models/uberhag.csv`
is the model registry, cvars `cg_disable_hag_interp`, `r_haglog`, `sv_reload_hags_on_restart`,
errors like `Unable to load Hag model '%s'`, `model '%s' cannot be an actor - please fix
the .hag file`. So `mohpa_hag.dll` = "the Granny runtime the Hag model system links".
No expansion of the acronym found in strings. Granny version: no version string in the
DLL (`GrannyGetVersion`/`GrannyGetVersionString` exported; file-format revision is a
code constant) — pinning it needs the `.gr2` data or disassembly of the version check.

### 2.5 DSLauncher.exe — OOA-wrapped

Normal-looking sections but `.text`/`.data` entropy **7.998/7.954** (encrypted payload),
extra `.ooa` section containing the entry point (`0x4a000`), and its **only import is
`Core/Activation.dll` ordinal 100**. Original PDB string and server.cfg template text
survive in `.rdata`. This is EA Origin Access (OOA) DRM applied to the server-setup tool;
the game exes themselves are not OOA-encrypted (client only header-scrubbed, server
untouched). No SecuROM/SafeDisc strings anywhere; original disc protection is gone in
this release. CD-key check remains in-game (`cl_cdkey`, registry
`SOFTWARE\Electronic Arts\EA Games\Medal of Honor Pacific Assaulttm\ergc`).


## 3. Strings census — mohpa.exe

`.rdata`+`.data`: 30,736 strings ≥3 chars, 25,833 unique. (`.text` strings are mostly
false positives; not counted.)

### 3.1 Cvars and commands

Extracting every call site of the cvar-registration function (`0x8a7de0`, pattern
`push flags; push default; push name; call`) yields **1,738 call sites, 1,496 unique
cvars** with defaults and flags (`mohpa.exe.cvars.txt`); renderer cvars additionally
register from a static table in `.data`. Prefix census of the 1,493 named cvars:
`g_` 433, `cg_` 206, `dm_` 169, `ui_` 164, `sv_` 123, `cl_` 56, `com_` 33, `r_` 27
(+~110 table-registered), `ai_` 24, `vm_` 23, `s_` 18, `net_` 12, `cam_` 10.
Flag values are id-heritage: 1 = archive (260 cvars), 512 = cheat (241, exactly Q3's
`CVAR_CHEAT`), 64, 8, 16, 256, plus new high bits 16384/65536/2049.
Notable defaults, read from the registration sites:

- **`com_maxfps = "85"`** (flags 1) — Q3's exact default. Any ~91 FPS ceiling seen in
  play is frame pacing on top of this, not a hard-coded cap replacing the cvar.
- `sv_fps = "20"`, `cl_maxpackets = "30"`, `rate = "5000"`, `snaps = "20"` — Q3 net defaults.
- Resolution is **`r_screenwidth = "640"` / `r_screenheight = "480"`** (table-registered,
  defaults adjacent in `.rdata`), `r_fullscreen = "1"`, plus `r_refreshrate`, `r_vsync`,
  `r_multisample_quality`. `r_mode` exists only as a lookup string (legacy), no
  mode-table registration found — width/height are free-form, so widescreen resolutions
  are settable; whether FOV/aspect follows is a renderer question.
- Viewmodel FOV: **`r_first_person_fov_x = "70.0"`, `r_first_person_fov_y = "56.0"`**
  (4:3 pair). No `cg_fov`. `cam_fov`, `auto_maxfov` exist.
- `version = "Medal of Honor Pacific Assault 1.2"` (flags 68), `mapname = "nomap"`,
  `dedicated = "0"`, `developer = "0"`, `cheats = "1"`, `cl_punkbuster = "0"`,
  `sv_punkbuster = "0"`, `com_machinespeed_mhz` default `2800`, `com_machinespec`,
  `com_performanceratio` (written by setup, §5).
- Renderer: `r_picmip`, `r_lodbias`, `r_dds`, `r_postfx`/`r_postfx_mode_tweak`,
  `r_bloom_*`, `r_cc_*` (colour correction), `r_sepia_fade`, `r_mono_blur`,
  `r_drawterrain/sky/water/shadows/characters/replicants/naturals/brushes/entities`,
  `r_ps_generation`/`r_vs_generation` (DX8 vs DX9 shader generation),
  `r_softwarevertex`, `r_hardwareonly`, `r_multithread`, `r_minimize_render_lag`.
- Hag/anim: `cg_disable_hag_interp`, `com_no_anim_on_demand`, `com_gr2_crc`,
  `viewhag_*` (71 tokens — model viewer), `xgranny_*` (13).

Console commands are the Q3 set plus MoHAA/fgame: `exec`, `vstr`, `wait`, `cmdlist`,
`cvarlist`, `set/seta/sets/setu`, `toggle`, `reset`, `add/subtract/scale/append`,
`alias`, `bind` family, `map`, `devmap`-style flow, `record/playdemo/timedemo`
(demos `demos/%s.dm3`, `.dm_%d`), `rcon`, `getstatus/getinfo/getchallenge`,
`writeconfig` (writes `configs/unnamedsoldier.cfg`, header `// generated by moh:pa`),
`cl_dumpallclasses`, `cl_eventlist`, `cl_classevents` (fgame introspection),
`scan_script`, `editscript`, `debugscript`, `scriptlist`, `vidmode`, `tiki`,
`gfxinfo`, `modelist/modellist`, `perfanalyze`, `farplane_info`, `journal`
(`journal.dat`), `crash`/`error`/`freeze` (dev), `launchgamespy`.
Config exec order strings: `default.cfg`, `buildver.cfg`, `menu.cfg`, `warnings.cfg`,
**`newconfig.cfg`** (setup-written), `localize.cfg`, `configs/%s`
(`unnamedsoldier.cfg`), `localized.cfg`, `autoexec.cfg`. `+set` command-line cvars and
`command.ln` also supported. Savegames: `SV_ArchiveLevelFile/PersistantFile/StatsFile`,
"Invalid or Old Server SaveGame Version", `Com_WipeSaveGame` — MoHAA-style archiving.

### 3.2 File extensions (mentions in `.rdata`, ranked)

`.scr` 256 (script paths baked in), `.tga` 72, `.hag` 57, `.tik` 36, `.dll` 34,
`.cpp` 29, `.txt` 22, `.cfg` 16, `.net` 13, `.xml` 13, `.moh` 10, `.spr` 10,
`.csv` 9, `.wav` 7, `.log` 7, `.gr2` 6, `.fxo` 6, `.bik` 5, `.mp3` 4, `.asp` 4
(GameSpy motd), `.state` 4, `.hat` 4, `.jpg` 3, `.pk3` 3, `.bsp` 2, `.skd` 2,
`.dmat` 2, `.xmat`, `.mte`, `.cmp`, `.csf`, `.wld`, `.cvx`, `.til`, `.rez`, `.dm3`.
Formats implied: `.pk3` (zip) **and** `.rez` (EA `MOPA` archive) in the FS;
`maps/%s.bsp` + `maps/%s.wld`; models `.hag`/`.tik`/`.moh`/`.skd` definitions over
`.gr2` Granny geometry; shaders `shaders/shaders.cmp`, `shaders/metamaterials.mte`,
compiled `shaders/*.fxo` (`post_bloom.fxo`, `post_sepia.fxo`, `post_colorcorrect.fxo`,
`post_radialblur.fxo`, `dx8_post_radialblur.fxo`); materials `.dmat` (decals),
`.xmat`; textures `.tga/.dds/.jpg/.png/.bmp` (`r_dds`, `textures/common/notexture.tga`);
localisation `localization/mohpa.csf`; fonts `fonts/%s.RitualFont` (!);
`models/uberhag.csv`, `uberlod.csv`, `ubermirror.csv`; `data/ragdoll_data.xml`,
`data/vehicle_database.xml`, `Collision_Materials/collision_materials.xml`;
`main/Metaclass Definitions/MetaClassDefs.xml`; AI `.state` files (`g_statefile`).

### 3.3 Source-path leaks (reconstructed tree)

Release build: asserts mostly compiled out; only 29 `.cpp` paths survive, but they map
the tree:

- `Z:\MOHPA\source\fgame\` — `entity.cpp`, `worlddb_server_ent.cpp` (+ `player_mp.cpp`
  in error strings)
- `Z:\MOHPA\source\renderer\` — `terrain.cpp`
- `Z:\MOHPA\source\worlddblib\` — `ClientEntityGroup.cpp`, `antiportal.cpp`,
  `brushes.cpp`, `granny_prefab.cpp`, `prain.cpp`, `worlddb_water.cpp`
- `Z:\MOHPA\source\me2physics\` — `WaterInfinitePlane.cpp` ("me2" = ? physics glue)
- `Z:\MOHPA\source\systemlib\` — `xgranny.cpp` (Granny wrapper)
- `Z:\MOHPA\Havok\sdk\include\hkbase\…` — Havok SDK headers compiled in
  (`hkError.cpp`, `hkDefaultMonitorFactory.cpp`, `hkBsdSocket.cpp`, `.\world\hkWorld.cpp`)
- `\views\palantir-branch\jabba\fesl\source\` — EA FESL: `ariesudp.cpp`, `debug.cpp`,
  `demangler.cpp`, `gamebrowser.cpp`, `hubsingle.cpp`, `naming.cpp`, `servicehub.cpp`,
  `statemachine.cpp`, `transactor.cpp`, `transactorpacketize{peer,lanbrowser}conn.cpp`;
  headers `..\include\fesl\fesl.h`
- `z:\mohpc\mohaa\newmohpa\` — in filesystem code: the MoHAA tree this was forked from
- `Z:\MOHPA\Game\main\`, `Z:\MOHPA\Game\mainmp\`, `Z:\MOHPA\Game` — dev data paths
- `Z:\MOHPA\game\mohpa.pdb` (known), `z:\mohpa\source\DSLauncher\…`,
  `z:\mohpa\granny\source\contain.inl`
- Setup: `.\config_reader.cpp`, `.\ConfigTest.cpp`, `.\win_sysinfo.cpp`

### 3.4 Middleware

- **Havok**: statically linked; 161 `hk*` reflection class names
  (`hkWorld`, `hkRigidBody`, `hkPoweredRagdollConstraint`, `hkMoppBvTreeShape`,
  `hkCharacterProxy`, `hkHavokVehicle`, vehicle components…), "Havok world has
  back-stepping enabled" — consistent with Havok 3.x era; **no version string**
  (`sdkversion` absent), so exact SDK rev is unpinned from strings.
  Ragdoll/vehicle data is EA XML (`ragdoll_data.xml`, `vehicle_database.xml`,
  `GamePhysics*Data` reflection names with full field lists in strings).
  `.cvx` convex-hull files under `havok/`.
- **Granny**: via `mohpa_hag.dll` (§2.4); exe imports ~124 unique functions;
  `xgranny_*` wrapper cvars; `.gr2` models, `com_gr2_crc`.
- **Miles 6.6a**: `s_milesdriver`, providers incl. EAX 2/3, DirectSound3D,
  "Miles Fast 2D Positional Audio"; MP3 via `mssmp3.asi`.
- **Bink 1.5y**: `.bik` cinematics, `cinematic Intel_logo.bik noskip`, DX9 surface copy.
- **zlib 1.1.3** (version string + inflate error strings) — pk3/rez decompression.
- **PunkBuster**: integrated client/server (`pb_` commands, `cl_/sv_punkbuster`,
  kick strings) but PB binaries not in this zip.
- **GameSpy**: master/peerchat/gpcm/motd, NAT negotiation (`natneg`), CD-key auth
  (`authorizeThis`, `challengeResponse`), stats (`SV_Community`, `communityId`) —
  hostnames string-patched to `openspy.net` in this release.
- **FESL** (EA online): game browser, peer/LAN transactors, Aries UDP — parallel to
  GameSpy; `.fesl` string present.
- **Intel IPP**: FFT water (§1). No libpng version string (png listed among image
  extensions only); JPEG via Miles/Qt? not in exe imports — texture loading is internal.

### 3.5 Script system and classes

The MoHAA **fgame Listener/Event** system, intact and expanded:
`Event system initialized: %d classes %d events`, `Listener::ExecuteThread`,
`ScriptThread/ScriptSlave/ScriptClass/ScriptVariableList`, commands `thread`,
`waitthread`, `waitexec`, `waitTill`, `register/unregister`, `broadcast`, `throw`,
typed event args (Boolean/String/Float/Integer/Vector/Entity) with range specs,
HTML class/event dump (`allclasses.html`, `cl_events.txt`) — the game can dump its own
class/event registry at runtime, which is gold for reimplementation.
256 baked `.scr` paths (e.g. `anim/navterrain.scr::JumpUpLarge`,
`collision_materials/collision_material_responses.scr`).
Class names visible in registration tables (sample): `World`, `Entity`, `Animate`,
`Actor`, `Sentient`, `Player`, `ScriptModel`, `ScriptOrigin`, `ScriptDoor`,
`NormalDoor`, `RotatingDoor`, `SlidingDoor`, `FixedTurret`, `CarryableTurret`,
`DrivableVehicle`, `PhysicsVehicle`, `VehicleTurret`, `InventoryItem`, `DynItem`,
`AmmoEntity`, `EffectEntity`, `AntiPortalEntity`, `AntiAntiPortalEntity`,
`WorldDBServerEntity`, `WorldDBClientEntity`, `WorldDBObject`, `ActorSquad`,
`SquadPathNode`, `DynamicCoverNode`, `PathNode`, `BasicTrigger`, `TriggerVehicle`,
`TriggerSquadNode`, `PlaneRepellerTrigger`, `TOWObjective`, `ShellCamera`,
`VehicleCamera`, `SimpleActor`, `MetaClass`. Entity classnames are Quake-style:
`func_door`, `func_rotatingdoor`, `func_ladder`, `func_vehiclecamera`,
`trigger_multiple/once/use/hurt/landmine/save/plane/dropzone/moraleon/moraleoff`,
`info_player_start/allied/axis/intermission`, `info_pathnode*` (with nav hints:
`jump_up_64`, `crouchconnect`, `proneconnect`…), `info_cover_*` (stand/crouch/prone/
left/right/grass/crate…), `info_splinepath`, `script_model/object/origin/vehicle/door`,
`target_plane`. AI is squad/cover based (`squad_*` 35 tokens, `cover_*`, `aid_*` 79,
`emotion_*` 15 — morale system), state files + `.scr`.

### 3.6 Net protocol

Q3-lineage snapshot protocol, extended: server ops `svc_bad, svc_nop, svc_gamestate,
svc_configstring, svc_baseline, svc_serverCommand, svc_download, svc_snapshot,
svc_centerprint, svc_locprint, svc_cgameMessage` (+ `svc_lightstyle`);
`CL_ParseGamestate/ParseSnapshot/ParsePacketEntities`, delta frames, baselines,
configstrings (`CL_ConfigString: bad index`), usercmds (`CL_GetUserCmd`,
`SV_GetUsercmd`), `qport`/`net_qport`, challenge/connect handshake
(`getchallenge`, `challengeResponse`, `connectResponse`, `getinfo/getstatus`,
`infoResponse/statusResponse`, "Server uses protocol version…", `protocol` cvar set
from a format string — numeric protocol version not in strings, needs disassembly or
a capture), pure-server pak checks (`sv_paks`, `sv_pakNames`, `sv_referencedPaks`,
`%s.%08x.pk3` CRC naming), downloads (`nextdl/stopdl/donedl`), rcon, demo recording.
Entity states carry parent/child hierarchy (`CL_GetSnapshot: entity %d with parent %d`)
— new vs Q3. CD-key + GameSpy preauth + FESL peer connection for community games.

### 3.7 Map / world format

`CM_LoadMap` reads a 236-byte header (59 dwords, byte-swapped if flagged) and accepts
**BSP version 19–21** (disassembly at `0x4fa520`: `cmp 0x13 / cmp 0x15`); lumps include
shaders, models (submodels, `MAX_SUBMODELS`), brushes/brush sides (`shaderNum`),
leafs, planes, leafbrushes, "sideequations" — the MoHAA BSP dialect, extended.
`maps/%s.wld` companion file. World layer on top: **worlddb** (brushes, antiportals,
client entity groups, granny prefabs, water), **terrain** (heightfield, `.til` files,
`terrain/%s.tga`, terrain lightmaps 1–3, shadow-map "insets" 1–3 with extents,
`r_useinsets`), **prain** (precipitation? `cg_rain_drawcoverage`, `rain` — file
`worlddblib\prain.cpp`), foliage/"naturals", replicants (instanced vegetation,
`r_max_replicant_vertices`, `models/uberhag.csv` replicant counts per map),
decals (`.dmat`), sky fog, post-FX per level (`main\maps\postfx_scripts`,
generated `_postfx` scripts). Editor code is compiled into the exe (terrain paint/
height tools, "Sync Heightfield to Mesh", texture paint strings) — the world editor
was evidently the game exe with a mode flag, MoHAA-style.
Renderer is a D3D9 packet renderer (`MasterRenderListPackets`, render targets:
`ShadowBuffer`, `ReflectedBuffer`, `RippleBuffer`, `BlurTarget`, bloom/sepia/
colour-correct post chain, `r_ps_generation` DX8 fallback path with
`dx8_post_radialblur.fxo`), vertex formats `PNT/PNTTBG/PW4NDTBG/PDSTT(terrain)…`,
metamaterials (`.mte`), `shaders.cmp` compiled shader cache.


## 4. Client vs server

Same codebase, two links of one monolith; the server is **not** a stripped engine.

- Size: client 9,708,214 vs server 8,894,384 (`.text` raw 8,074,137 vs 7,426,048;
  ~648 KB of client-only code).
- Strings (`.rdata`+`.data` unique): client 25,833, server 23,461, common 22,086;
  client-only 3,747 (front-end: `ui_` 226, `hud_` 29, `mp_` 27, `ia_` 15, `moho_` 11,
  shell/statbar/bind), server-only 1,375 (mostly table garbage/shifted data, almost no
  real server-only vocabulary).
- Cvars extracted: client 1,496 unique, server 1,309; 194 client-only, 7 server-only.
  `dedicated` default 0 (client) vs 1 (server). Server still registers `cg_*` (228
  tokens), `r_*` (130), `ui_` (53) and imports d3d9 + bink + hag — renderer and
  animation code are linked in, just not driven.
- Imports: identical 15 DLLs; differences are trivial (client +4 user32 window/clipboard
  functions; hag import set differs by 2 vs 5 Granny pose functions; wsock32 named vs
  ordinal). Both import tapi32/netapi32 modem/LAN legacy.
- Client can spawn the server (`%s +set g_gametype %d +set password "%s" +map "%s"
  +set sv_maxclients %d` → `mohpa_server`) and relaunch itself; DSLauncher writes
  `server.cfg` for the server exe.
- Build dates differ: client Mar 23 2005 (1.2), server Dec 14 2004 (resource version
  bumped to 1.2.1.280, code apparently not relinked for 1.2), setup Oct 20 2004,
  hag Oct 27 2004, DSLauncher Dec 11 2004.

## 5. mohpa_setup.exe and the launcher handshake

Setup is a hardware-profiling options launcher, not an installer:
property-sheet tabs Video/Audio/(System), resolution list enumerated from D3D9
(`%d x %d (%d hz)`, fallback `640 x 480`), speaker setup (2/4/5.1/7.1/headphones),
sound quality, Miles driver choice (DirectSound3D/EAX/EAX2/EAX3/Miles Fast 2D),
GPU vendor/family detection (strings `NVidia`, `Intel`, `fx5200`, `fx5600`),
CPU MHz + system/video memory measurement, machine-spec classification
(`lowmachine/mediummachine/highmachine`, `lowmemory…veryhighmemory`, `largevideomem`),
shader-generation selection (`dx9c/dx9` → `r_ps_generation`/`r_vs_generation`).
It writes **`newconfig.cfg`** (in `EA Games\Medal of Honor Pacific Assault(tm)` under
the user profile, alongside `settings.ini`) as Quake-style lines. Keys it writes
(from strings): `r_screenwidth`, `r_screenheight`, `r_refreshrate`, `r_vsync`,
`r_picmip`, `r_largetextures`, `r_dds`, `r_drawdecals`, `r_postfx_enable`,
`r_ps_generation`, `r_vs_generation`, `r_video_memory`, `com_machinespec`,
`com_machinespeed_mhz`, `com_performanceratio`, `s_khz`, `s_speaker_type`,
`s_milesdriver`, plus `set`/`seta` lines and a header comment block
(`// Video Card Name:`, `// CPU Clock Rate:`, `// Default config selection:`…).
The game `exec`s `newconfig.cfg` during startup (§3.1), so setup choices are just
cvars — MOHAACL's Apply-All approach of writing the same file is exactly the
supported mechanism. Safe Mode: `CSafeModeDialog`, "Play in Safe Mode (Recommended)"
vs "Play in Normal Mode", `safemode` key.

Why the game demands it present (disassembly, client `0x55dcc0` WinMain path):
the exe scans its command line for **`nolauncher`/`NOLAUNCHER`**; setup launches the
game with ` nolauncher` appended (string in setup). A flag byte (set during early
init, which also touches `newconfig.cfg` and a crash-semaphore file **`sm.013`**)
decides whether the launcher must run first; if so the game builds the command line
**`mohpa_setup.exe s`** and `CreateProcess`es it (wrapper at `0x55da80`), exiting
itself; on failure it MessageBoxes **"No Launcher found. Reinstall."**
Single-instance is enforced with a `Global\…` mutex ("Another user is playing
Pacific Assault.\nNote: Launcher failed. Please reinstall."). So renaming
`mohpa_setup.exe` away breaks the first-run/crash-recovery path by design; launching
`mohpa.exe nolauncher` is the built-in bypass. The server exe contains the
`nolauncher` strings but not the "No Launcher found" path.

## 6. Lineage verdict

**Inherited from MoHAA / id Tech 3 codebase (code heritage, not marketing):**
`z:\mohpc\mohaa\newmohpa\` in the FS; console + cvar system with id flag values
(archive=1, cheat=512) and Q3 defaults (`com_maxfps 85`, `sv_fps 20`, `rate 5000`);
command buffer, aliases, `+set`, journal; `.pk3` zip FS with pure-server CRC paks,
`fs_basepath/fs_game`, `main/`+`mainmp/`; zone/tag memory (`TAG_BOTLIB`, `Z_TagMalloc`,
`Q_strncpyz`, `Com_sprintf`); BSP collision model `CM_LoadMap` v19–21 with
brushes/leafs/planes/sideequations; snapshot netcode (`svc_*`, configstrings,
baselines, delta entities, usercmds, qport, challenge handshake, demos `.dm3`);
fgame Listener/Event/ScriptThread system with `.scr`, `waittill`, class registry;
`.tik` model definitions still supported; `fonts/%s.RitualFont` and `UIFAKK*` class
names (Ritual ÜberTools/FAKK lineage); "Persistant data from newer version %d of
MOHAA"; `mohaa.exe`/`mohaab` strings; entity classname conventions.

**New in MOH-Tech (EA LA):**
Direct3D 9 renderer from scratch (packet render lists, render targets, bloom/post-FX,
DX8.1 fallback shader generation, metamaterials `.mte`, compiled `.fxo`, `shaders.cmp`);
worlddb world layer (terrain heightfields + `.til`, antiportals, insets/shadow maps,
replicants/naturals, prain, granny prefabs, water with IPP FFT ocean);
Granny skeletal animation + `.hag` model definitions + uberhag registry;
Havok physics/ragdoll/vehicles with EA XML data; Miles 6.6a audio (MoHAA used Miles
too, but this is a newer integration with EAX3/speaker configs);
squad/cover/morale AI (`info_cover_*`, `squad_*`, `emotion_*`, nav-hint pathnodes);
`.rez`/`MOPA` archive support beside pk3; FESL online + GameSpy community/stats;
CD-key auth; setup/launcher hardware profiling; in-exe world editor tools.

**LithTech: no evidence at all.** No LithTech/Monolith/Jupiter/Talon strings, no
`.dtx/.ltb/.lto`, no ServerDE/Object DLL split (it is one monolithic exe), no `.rez`
in the LithTech sense — the `.rez` support present is EA's own (`MOPA` magic).
Database claims of "LithTech Jupiter" (and our old note) are simply wrong; claims of
"id Tech 3" are half-right (heritage, not the shipped renderer/world/animation);
EA's "completely new engine" was marketing — the skeleton is MoHAA's.

## 7. Reimplementation scope estimate

Code size: client `.text` 8.07 MB, **80,278 functions** (server 74,072, hag 1,689) —
full census + subsystem breakdown in `FUNCTIONS.md`, which supersedes the earlier
~16k direct-call-target estimate. For scale, OpenLT's Navy SEALs census was 12,494
functions — PA client is ~6.4× that count, and that excludes Miles/Bink (external),
with Havok/D3DX/FESL/GameSpy stacks inside the 8 MB.
Census anchors: ~1,500 cvars, 25.8k unique strings, 161 Havok reflection classes,
256 baked script paths, event/class registry dumpable at runtime
(`cl_dumpallclasses`/`cl_eventlist` — do this first on a real install; it is the
fgame API surface for free).

Subsystems to reimplement, roughly in dependency order:
1. Platform/FS/console/cvar/command/config (Q3-like; smallest, most documented by heritage)
2. `.pk3` + `.rez`/`MOPA` archives, `main/`+`mainmp/` search paths, pure checks
3. BSP v19–21 collision + `.wld`, terrain/`.til`, worlddb (antiportals, insets, replicants)
4. D3D9-class renderer (materials `.mte/.dmat/.xmat`, `shaders.cmp`, `.fxo` post chain,
   terrain/water/sky, decals, particles) — reimplement on modern API, not D3D9 literal
5. Hag/Granny model+animation (`.hag` defs over `.gr2`; uberhag/uberlod/ubermirror CSVs)
6. fgame: Listener/Event/ScriptThread `.scr` interpreter, entity classes, squad/cover AI,
   weapons, vehicles, triggers, objectives, savegame archiving
7. Physics: Havok-equivalent (ragdoll, vehicles, rigid bodies) from EA XML data
8. Audio: Miles-equivalent (positional, EAX presets are just reverb), Bink video
9. Net: snapshot protocol client+server, GameSpy/FESL replacement (OpenSpy strings
   already in this build), PunkBuster stub
10. Front-end UI (`ui_` 250 tokens, shell menus), HUD, setup/launcher equivalent

Still needed before any of this is real: **the `Main/` (and `mainmp/`) data** — pk3/rez
archives with maps (`.bsp/.wld`), models (`.hag/.gr2`), scripts (`.scr/.state`),
shaders (`.fxo/.cmp/.mte`), textures, sounds, `localization/mohpa.csf`, configs.
Without it, formats 2/3/5 cannot even be censused. Also useful: a runtime
class/event dump, `newconfig.cfg`/`unnamedsoldier.cfg` samples, and a retail
(non-scrubbed) `mohpa.exe` for header/PDB-path comparison.

Biggest unknowns/risks:
- **Havok + Granny are proprietary middleware** with no source; behaviour-exact
  ragdoll/vehicle/animation is the hardest fidelity problem, same class as OpenLT's
  middleware gaps but larger. Granny `.gr2` format revision unpinned (no data yet).
- **`.rez`/`MOPA` archive format** and **BSP v19–21 lump layout** are undocumented;
  both need the data files to reverse.
- **Shader pipeline**: `.fxo` are compiled D3D9 shader objects + `shaders.cmp` cache;
  metamaterial definitions must be understood to reproduce materials.
- **FESL/GameSpy/PunkBuster**: dead services; multiplayer needs a replacement
  master/stats/auth story (OpenSpy patch shows the community route).
- **Protocol version + entity-state layout** not in strings; needs disassembly/capture.
- The EA App client is header-scrubbed and string-patched; treat the server exe
  (pristine, signed, PDB path intact) as the cleaner reference binary where they overlap.
- Scale: this is a multi-year, OpenLT-sized-or-larger programme if done whole;
  the sane first slice is FS+console+BSP/terrain viewer once `Main/` data is in hand,
  exactly the OpenLT viewer-first pattern.

## Appendix: artefacts in this folder

`pe.py` (PE parser), `census.py`, `cvars.py`; outputs `pe-main.txt`, `pe-hag.txt`,
`pe-misc.txt`, `mohpa.exe.rdata.txt`, `mohpa_server.exe.rdata.txt`,
`mohpa.exe.cvars.txt` (1,496 cvars w/ defaults+flags), `mohpa_server.exe.cvars.txt`,
`client-only-strings.txt`, `server-only-strings.txt`, `setup-utf16.txt`,
`setup-ascii.txt`, `hag-strings.txt`, `dslauncher-strings.txt`, `inventory-table.md`.
