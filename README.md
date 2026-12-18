![OpenMOHTech logo](misc/openmohtech-logo-banner.png)

# OpenMOHTech

[![Build](https://github.com/johnkeel105/OpenMOHTech/actions/workflows/branches-build.yml/badge.svg?branch=main)](https://github.com/johnkeel105/OpenMOHTech/actions/workflows/branches-build.yml) ![License](https://img.shields.io/github/license/johnkeel105/OpenMOHTech) ![Commits](https://img.shields.io/github/commit-activity/t/johnkeel105/OpenMOHTech)

## What is OpenMOHTech?

OpenMOHTech is an open-source engine project that aims to run every game built on EA's "MOH Tech" lineage from one codebase:

- **Medal of Honor: Allied Assault** (2002)
- **Spearhead** and **Breakthrough** expansions
- **Medal of Honor: Pacific Assault** (2004)

It is a fork of [OpenMoHAA](https://github.com/openmoh/openmohaa), which already runs Allied Assault and its expansions on modern systems, powered by [ioquake3](https://github.com/ioquake/ioq3) and the [F.A.K.K SDK](https://code.idtech.space/ritual/fakk2-sdk). OpenMOHTech builds on that foundation and extends it toward Pacific Assault, and includes an early PS Vita port.

You still need your own copy of the original games. OpenMOHTech replaces only the engine executable and DLL layers, never the retail game data.

*OpenMOHTech is an independent project and is not affiliated with or endorsed by Electronic Arts.*

![Pacific Assault shell menu running in OpenMOHTech](docs/images/pa_menu_default.png)

*The Pacific Assault shell (main menu) tent running in OpenMOHTech, rendered from the retail game data — bring your own copy; no retail assets are included in this repository.*

## Status

| Game | Status |
|---|---|
| Allied Assault | Playable (inherited from OpenMoHAA) |
| Spearhead | Playable (inherited from OpenMoHAA) |
| Breakthrough | Playable (inherited from OpenMoHAA) |
| Pacific Assault | In progress — shell (main menu) scene running: `.rez` mount, `.wld`/`.gr2` world, terrain/water, menu UI/camera, shell audio. Campaign not yet playable. This is the main goal of the project |
| PS Vita build | Early port merged from [HenryKun55's Vita port](https://github.com/HenryKun55/openmohaa/tree/vita-port), Allied Assault only. See [VITA.md](VITA.md) |

## Project Goal

### MOH Tech: Promises vs. Reality vs. Open-Source Fixes

| System / Area | What MOH Tech Promised (2003–2004 PR) | How It Failed / Bottlenecked | How Open Source (OpenMOHTech) Fixes It | Current Status |
|---|---|---|---|---|
| **Core Architecture** | A "brand-new" next-gen engine built from the ground up for large-scale WWII battles. | Remained tethered to a single-threaded id Tech 3 core, choking modern and 2004 CPUs alike during massive set pieces like Pearl Harbor. | OpenMoHAA / ioquake3 foundation with decoupled multithreading for rendering, audio, and game logic. | Pacific Assault shell menu and multiplayer free-for-all run on the OpenMoHAA/ioquake3 base from one executable; retail `.rez` data mounts beside Allied Assault data. Still single-main-threaded — decoupled threading not yet done. |
| **Graphics & Shaders** | Cutting-edge DirectX 9 water, dynamic shadows, per-pixel lighting, and dense jungle foliage. | Heavy shader overhead caused severe framerate drops at launch and now suffers from broken fog, shadow bugs, and stuttering on modern GPUs. | Vulkan / OpenGL 4.6 renderer (or DXVK translation layer) with native widescreen FOV and crisp HUD scaling. | GL1 is the working baseline across all games: textured/lightmapped `.gr2` world, terrain, animated water, sky, projected static shadows, full-resolution textures, MSAA and aspect-preserving menus. Per-pixel/DX9-class effects (normal-map specular, dynamic shadowmaps, HDR/bloom, FFT ocean) wait for the optional SDL3/SDL_GPU high tier. |
| **Physics & Destruction** | Realistic Havok ragdolls, destructible cover, weight-based objects, and vehicle physics. | Proprietary havok.dll tied simulation ticks to framerate, causing physics glitches above 60 FPS and blocking community engine ports. | Jolt Physics or Bullet Physics wrapped in a clean-room abstraction layer matching original collision and ragdoll behavior. | Havok is stubbed/off by design while the rest is built — retail placement data shows physics was opt-in and used in few scenes. Terrain collision works for multiplayer. Jolt/Bullet behind a clean-room abstraction comes later, only where a scene demands it; no ragdolls or destruction yet. |
| **Scale & Level Streaming** | Massive island maps (like Tarawa) up to 5x larger than Allied Assault with seamless terrain. | Brutally long load times, memory fragmentation, and aggressive pop-in caused by legacy asset streaming. | Modern 64-bit memory addressing, asynchronous background asset streaming, and native .rez archive caching. | All retail `.rez` archives mount and decompress; shell variants and all nine multiplayer invasion maps load with terrain, skyboxes and placed models, and a dedicated server runs them. Load/bake times are still long and there is no asynchronous streaming or `.rez` caching yet. |
| **Squad AI & Scripting** | Ground-up tactical squad AI, corpsman healing mechanics, and cinematic Morpheus scripting. | Scripted triggers frequently soft-locked when frame times spiked, and EA never released the C++ game-logic SDK. | OpenMoHAA's Morpheus VM paired with clean-room rewritten gamex86 / cgamex86 logic (behavior documented from the retail game, no decompiled EA code) and fixed tick-rate timers. | Multiplayer bots (an optional addition — retail had none) spawn, move over terrain, target, shoot with authored weapon stats, take damage, die and respawn, with skinned idle/run/fire/death animation and weapons in hand. Campaign squad AI, corpsman mechanics and Morpheus objective scripting are not yet implemented, so Invasion objectives and the campaign don't run. |
| **Audio** | Immersive EAX 3.0 7.1 surround sound for chaotic Pacific combat. | Hardware EAX died with Windows Vista, leaving modern players with flat stereo or missing directional audio. | OpenAL Soft with built-in HRTF binaural 3D audio and EAX environmental reverb emulation. | OpenAL Soft is the one audio system for all games, with HRTF and EFX reverb replacing Miles/EAX; shell ambience, radio, flybys, UI sounds and weapon fire are wired from retail sound definitions. Campaign audio is untested because the campaign doesn't run yet. |

*Current Status as of 2026-12-14. Pacific Assault campaign gameplay is not yet supported; the shell menu and multiplayer free-for-all/team modes are the playable parts today.*

### Why This Blueprint Works

- **No Proprietary Dead Ends:** Every closed-source middleware component EA relied on in 2004 (DirectX 8.1/9.0, Havok, EAX 3.0) now has a mature, permissively licensed or GPL-compatible open-source replacement.
- **Preserves the Art & Design:** By keeping the retail .rez data files untouched and replacing only the engine executable and DLL layers, Pacific Assault's campaign, voice acting, and atmosphere remain 100% intact while running smoothly on modern hardware.

## Getting started

**Pacific Assault:** put the executable in your Pacific Assault install
folder (next to `main/pak*.rez`) and run it — no launcher `.bat` or
command-line arguments needed. It boots straight into the shell menu at
1920x1080 with 16x anisotropic filtering on first launch; change either
in Options and it persists. (A `.bat` that passes `+set` video options
will override your saved settings on every launch — remove those.)


- 📦 [Installing (OpenMoHAA guide)](docs/markdown/01-intro/01-installation.md)
- ▶️ [How to play: Launching the game, expansions & file locations](docs/markdown/02-running/01-running.md)
- ❓ [FAQ & Troubleshooting](docs/markdown/02-running/03-faq.md)
- 🌐 [Setting up a game server](docs/markdown/02-running/02-running-server.md)

## Reporting Issues

> [!NOTE]
> OpenMOHTech is early in development. Allied Assault support comes from OpenMoHAA, and Pacific Assault support is still being built, so expect things to change and break along the way.

If you encounter a bug or a problem, you can do one of the following:
- Submit an [issue](https://github.com/johnkeel105/OpenMOHTech/issues) on GitHub (use the template).
- For bugs that also happen in upstream OpenMoHAA, report them to [OpenMoHAA](https://github.com/openmoh/openmohaa/issues) as well.

## Additional documentation

- 📖 [OpenMoHAA documentation](https://openmoh.github.io/openmohaa)
- ⚙️ [Game settings & configuration](docs/markdown/03-configuration/01-configuration.md)
- 📝 [Code & Scripting reference](docs/markdown/04-coding/02-coding.md)
- 📜 [Contributing guidelines](CONTRIBUTING.md)

## Current state

- 🧰 [List of differences](docs/markdown/01-intro/04-differences.md)

### Single-player (Allied Assault, Spearhead, Breakthrough)

The entire single-player campaign should work (Allied Assault, Spearhead and Breakthrough). If you encounter any bug, please create a new [GitHub issue](https://github.com/johnkeel105/OpenMOHTech/issues) describing them.

### Multiplayer

- Almost fully stable
- All official game modes are supported, including those from Spearhead and Breakthrough:
  - Free-For-All
  - Team-Deathmatch
  - Round-based match
  - Objective match
  - Tug-of-War (Spearhead)
  - Liberation (Breakthrough)
- Popular mods like **Freeze-Tag** are supported
- Built-in bots for offline practice and for testing
  - 🔧 [Setting up bots](docs/markdown/02-running/01-running.md#Playing-with-bots)

You can host your own [server](docs/markdown/02-running/02-running-server.md#) or join others using OpenMoHAA.

## Screenshots

|                                                                                   |                                                                            |
|-----------------------------------------------------------------------------------|----------------------------------------------------------------------------|
| ![](docs/assets/images/v0.60.0-x86_64/mohdm1_1.png)                                      | ![](docs/assets/images/v0.60.0-x86_64/training_1.png)                               |
| ![](docs/assets/images/v0.60.0-x86_64/flughafen_1.png)                                   | ![](docs/assets/images/v0.60.0-x86_64/flughafen_2.png)                            |
| ![](docs/assets/images/v0.60.0-x86_64/mohdm2_1.png "Playing Freeze-Tag mode with bots")  | ![](docs/assets/images/v0.60.0-x86_64/training_3.png "Single-Player training")    |

*More screenshots [here](docs/assets/images)*

## Facts and Education

OpenMOHTech is also a study of how *Pacific Assault* actually
works. The retail data — archives, scripts, materials and
metadata — lets us read the game as it shipped, not as later
memory or the marketing would have it. The notes below are
the lessons; behaviour is documented from the data, with no
decompiled EA code.

### The data

Pacific Assault ships as `pak0.rez`–`pak10.rez` — there is
no pak7, and there never was. The `.rez` format (header
`MOPA`) mixes stored, LZSS and RLE entries; a clean-room
decoder reproduces every entry exactly. The tent you see in
the shell menu is not BSP geometry: the BSP is mostly a
collision/entity skeleton, while the visible scene is placed
from an XML `.wld` file — 318 objects in `shell_start`, the
tent itself a single model, most of the rest vegetation.

Models are Granny 2 (`.gr2`, authored in 3ds Max 5, Z-up
centimetres). The mysterious `mohpa_hag.dll` is simply the
Granny runtime renamed — 635 exports, all `Granny*`, no EA
game logic. The `.hag` files are EA's own model-definition
layer on top: weapon stats, animation sets and material
overrides all live there, in plain text.

### The renderer that was tiered

Retail Pacific Assault was sold as a DirectX 9 game, but the
data tells a tiered story: of 13,561 metamaterial records,
about 45% are DirectX 8 / pixel-shader 1.x fallbacks. The
48 material templates include HDR, bloom, shadowmaps and
an FFT ocean at the high end — and a fixed-function path
underneath that a GL1 renderer can approximate. That is why
OpenMOHTech's baseline is GL1 across all four games, with a
modern high tier planned as an option rather than a
replacement.

### Physics that was pinned on

Havok was a headline feature, yet every one of the 107,081
`havoc` placement properties across the game's 41 `.wld`
files is set to 0. Physics is opt-in per entity and per
script, used in few scenes; most of Pacific Assault is
scripting and animation. The script surface is write-only —
twelve `havok_*` commands and no physics queries at all.
So OpenMOHTech builds with physics stubbed off and will add
a modern solver only where a scene actually demands it.

### Sound and menus

The shell menu is a real 3D scene with a flying camera,
ambient radio (a 71-track playlist), Hellcat flybys on
authored routes, coffee steam, and a DUKW by the pier that
gently rocks — its float animation ships in the data, roll
up to about 7°, no vertical bob. Menus are the same `.urc`
widget system Allied Assault used, extended with Pacific
widgets; localization is a Westwood `.csf` file with 6,510
labels. Sound definitions carry weighted variant pools —
repeated alias names are not duplicates but choices.

### Multiplayer, as shipped

The headline mode was Invasion; the eight invasion maps
became nine with the Corregidor map in the patch data.
Retail had no bots, and Internet play was gated behind an
EA account login (LAN was not). The call sign was always
independent of that login. OpenMOHTech keeps the maps and
modes, drops the login gate, and adds optional bots named
for Japanese and USMC Pacific aces — an admitted deviation,
toggleable in Create Game.

### Tidbits

- The cut first-time jeep ride into camp still ships its
  script in `pak0.rez`. Restoring it is on the list.
- Weapon placement is in the data: the first-person idle
  animation's `JO_gun`/`JO_eyes` tags give the exact
  viewmodel transform, and the aim animation centres the
  sights on the eye tag — aim-down-sights was authored, not
  guessed.
- One weapon texture path in the retail data points at an
  absolute `Z:/MOHPA/...` developer drive.
- `mohpa.exe` imports exactly one Direct3D function,
  `Direct3DCreate9`; Miles audio, DirectInput and PunkBuster
  were all loaded dynamically. The game is monolithic —
  there is no `gamex86`/`cgamex86` pair to port.
- Client and server binaries share 97.8% of their strings;
  the client-only remainder is concentrated in UI, shell,
  medals and stats — which is exactly where Pacific Assault
  diverged from Allied Assault.

## Development & Compiling

- 💻 [Building from source](docs/markdown/04-coding/01-compiling.md)

## Third party libraries

The following third party tools and libraries are used by the project

- [Flex](https://github.com/westes/flex)
- [Bison](https://savannah.gnu.org/projects/bison/)
- [SDL](http://www.libsdl.org/)
- [OpenAL](https://www.openal.org/)
- [LibMAD](http://www.underbit.com/products/mad/)
- [cURL](https://curl.se/)
- [Libogg](https://github.com/gcp/libogg)
- [Libvorbis](https://xiph.org/vorbis/)
- [Libopus](https://opus-codec.org/)

## Resources

- 🔗 [OpenMOHTech on GitHub](https://github.com/johnkeel105/OpenMOHTech)
- 🔗 [OpenMoHAA (upstream)](https://github.com/openmoh/openmohaa/)
- 🌐 [MOH-DB](https://www.moh-db.com/)
- 🕹️ [333networks](https://333networks.com/)
- 📂 [ModDB](https://www.moddb.com/games/medal-of-honor-allied-assault)
- 📂 [GameBanana](https://gamebanana.com/games/720)
- 💬 [OpenMoHAA Discord](https://discord.gg/NYtH58R)

## Credits & License

OpenMOHTech exists thanks to the [OpenMoHAA](https://github.com/openmoh/openmohaa) team and contributors, [ioquake3](https://github.com/ioquake/ioq3), id Software's Quake III Arena source release, and Ritual Entertainment's F.A.K.K SDK.

The PS Vita port is the work of [HenryKun55](https://github.com/HenryKun55), brought in from his [openmohaa Vita port](https://github.com/HenryKun55/openmohaa/tree/vita-port) with its full commit history and authorship intact. Thank you, Henry!

OpenMOHTech is licensed under the GNU General Public License v2.0, the same as OpenMoHAA. See [COPYING.txt](COPYING.txt).
