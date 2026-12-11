![OpenMOHTech logo](misc/openmohtech-banner.png)


# OpenMoHAA

[![Build](https://github.com/openmoh/openmohaa/actions/workflows/branches-build.yml/badge.svg?branch=main)](https://github.com/openmoh/openmohaa/actions/workflows/branches-build.yml) [![Release](https://img.shields.io/github/v/release/openmoh/openmohaa)](https://github.com/openmoh/openmohaa/releases) [![Downloads](https://img.shields.io/github/downloads/openmoh/openmohaa/total)](https://github.com/openmoh/openmohaa/releases)

![License](https://img.shields.io/github/license/openmoh/openmohaa) ![Commits](https://img.shields.io/github/commit-activity/t/openmoh/openmohaa)

![Discord](https://img.shields.io/discord/596049712579215361?logo=discord&logoColor=white&color=5865F2)

## What is OpenMoHAA?

OpenMoHAA is an open-source project aimed at preserving and enhancing **Medal of Honor: Allied Assault** (including Spearhead and Breakthrough expansions) by providing more features and bugfixes, across modern platforms and architectures.

Powered by [ioquake3](https://github.com/ioquake/ioq3) and the [F.A.K.K SDK](https://code.idtech.space/ritual/fakk2-sdk), OpenMoHAA provides:
- Full compatibility with the original game: assets, scripts and multiplayer
- Better support for modern systems
- Cross-platform support (Linux, Windows, macOS)
- Support for both single-player and multiplayer modes
- Includes all fixes from Spearhead 2.15 and Breakthrough 2.40b
- More fixes and features, such as bots and a ban system

*OpenMoHAA is an independent project and is not affiliated with or endorsed by Electronic Arts.*

## OpenMOHTech Goal

OpenMOHTech is a fork of OpenMoHAA. The goal is one unified, open-source engine that runs **Medal of Honor: Allied Assault**, its expansions (Spearhead and Breakthrough), and **Medal of Honor: Pacific Assault**.

### MOH Tech: Promises vs. Reality vs. Open-Source Fixes

| System / Area | What MOH Tech Promised (2003–2004 PR) | How It Failed / Bottlenecked | How Open Source (OpenMOHTech) Fixes It |
|---|---|---|---|
| **Core Architecture** | A "brand-new" next-gen engine built from the ground up for large-scale WWII battles. | Remained tethered to a single-threaded id Tech 3 core, choking modern and 2004 CPUs alike during massive set pieces like Pearl Harbor. | OpenMoHAA / ioquake3 foundation with decoupled multithreading for rendering, audio, and game logic. |
| **Graphics & Shaders** | Cutting-edge DirectX 9 water, dynamic shadows, per-pixel lighting, and dense jungle foliage. | Heavy shader overhead caused severe framerate drops at launch and now suffers from broken fog, shadow bugs, and stuttering on modern GPUs. | Vulkan / OpenGL 4.6 renderer (or DXVK translation layer) with native widescreen FOV and crisp HUD scaling. |
| **Physics & Destruction** | Realistic Havok ragdolls, destructible cover, weight-based objects, and vehicle physics. | Proprietary havok.dll tied simulation ticks to framerate, causing physics glitches above 60 FPS and blocking community engine ports. | Jolt Physics or Bullet Physics wrapped in a clean-room abstraction layer matching original collision and ragdoll behavior. |
| **Scale & Level Streaming** | Massive island maps (like Tarawa) up to 5x larger than Allied Assault with seamless terrain. | Brutally long load times, memory fragmentation, and aggressive pop-in caused by legacy asset streaming. | Modern 64-bit memory addressing, asynchronous background asset streaming, and native .rez archive caching. |
| **Squad AI & Scripting** | Ground-up tactical squad AI, corpsman healing mechanics, and cinematic Morpheus scripting. | Scripted triggers frequently soft-locked when frame times spiked, and EA never released the C++ game-logic SDK. | OpenMoHAA's Morpheus VM paired with Ghidra-reconstructed gamex86 / cgamex86 logic and fixed tick-rate timers. |
| **Audio** | Immersive EAX 3.0 7.1 surround sound for chaotic Pacific combat. | Hardware EAX died with Windows Vista, leaving modern players with flat stereo or missing directional audio. | OpenAL Soft with built-in HRTF binaural 3D audio and EAX environmental reverb emulation. |

### Why This Blueprint Works

- **No Proprietary Dead Ends:** Every closed-source middleware component EA relied on in 2004 (DirectX 8.1/9.0, Havok, EAX 3.0) now has a mature, permissively licensed or GPL-compatible open-source replacement.
- **Preserves the Art & Design:** By keeping the retail .rez data files untouched and replacing only the engine executable and DLL layers, Pacific Assault's campaign, voice acting, and atmosphere remain 100% intact while running smoothly on modern hardware.

## Getting started

- 📦 [Installing OpenMoHAA](docs/markdown/01-intro/01-installation.md)
- ▶️ [How to play: Launching the game, expansions & file locations](docs/markdown/02-running/01-running.md)
- ❓ [FAQ & Troubleshooting](docs/markdown/02-running/03-faq.md)
- 🌐 [Setting up a game server](docs/markdown/02-running/02-running-server.md)

## Reporting Issues

> [!NOTE]
> OpenMoHAA hasn't hit version 1.0.0 yet. Think of it like a beta build from the golden age of LAN parties. Features are being added, bugs are getting squashed, and more things are being tweaked. Things might change, break, or get even better over time.
> 
> If that sounds like your kind of mission, gear up, frag some bots, and help level up OpenMoHAA!

If you encounter a bug or a problem, you can do one of the following:
- Submit an [issue](https://github.com/openmoh/openmohaa/issues) on GitHub (use the template).
- Join the [OpenMoHAA Discord](https://discord.gg/NYtH58R) for a quick help.

## Additional documentation

- 📖 [Documentation](https://openmoh.github.io/openmohaa)
- ⚙️ [Game settings & configuration](docs/markdown/03-configuration/01-configuration.md)
- 📝 [Code & Scripting reference](docs/markdown/04-coding/02-coding.md)
- 📜 [Contributing guidelines](CONTRIBUTING.md)

## Current state

- 🧰 [List of differences](docs/markdown/01-intro/04-differences.md)

### Single-player

The entire single-player campaign should work (Allied Assault, Spearhead and Breakthrough). If you encounter any bug, please create a new [GitHub issue](https://github.com/openmoh/openmohaa/issues) describing them.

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

You can host your own [OpenMoHAA server](docs/markdown/02-running/02-running-server.md#) or join others using OpenMoHAA.

## Screenshots

|                                                                                   |                                                                            |
|-----------------------------------------------------------------------------------|----------------------------------------------------------------------------|
| ![](docs/assets/images/v0.60.0-x86_64/mohdm1_1.png)                                      | ![](docs/assets/images/v0.60.0-x86_64/training_1.png)                               |
| ![](docs/assets/images/v0.60.0-x86_64/flughafen_1.png)                                   | ![](docs/assets/images/v0.60.0-x86_64/flughafen_2.png)                            |
| ![](docs/assets/images/v0.60.0-x86_64/mohdm2_1.png "Playing Freeze-Tag mode with bots")  | ![](docs/assets/images/v0.60.0-x86_64/training_3.png "Single-Player training")    |

*More screenshots [here](docs/assets/images)*

## Development & Compiling

- 💻 [Building from source](docs/markdown/04-coding/01-compiling.md)

## Third party librairies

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

- 🔗 [GitHub Repository](https://github.com/openmoh/openmohaa/)
- 🌐 [MOH-DB](https://www.moh-db.com/)
- 🕹️ [333networks](https://333networks.com/)
- 📂 [ModDB](https://www.moddb.com/games/medal-of-honor-allied-assault)
- 📂 [GameBanana](https://gamebanana.com/games/720)
- 💬 [Join us on Discord](https://discord.gg/NYtH58R)
