# OpenMOHTech build baseline (2026-12-11)

Repo: `<repo>`, branch `max/pa-menu` @ `5506201`, **unmodified**
(no source edits, no commits; `git status` clean apart from parallel work's
untracked `docs/PACIFIC-ASSAULT.md`). Build dir outside repo:
`<build-dir>/` (`build/`, `shims/`, `plain/`, `smoke/`).

Environment: Ubuntu 24.04 x86_64, gcc/g++ 13.3.0, cmake 3.28.3 (system),
ninja 1.12.1 (`~/workspace/tools/ninja-bin`), 4 cores. No apt/pip installs used.

## Result: client + server + GL1 renderer BUILD AND RUN (headless smoke)

| Target | Result | Path (under build-baseline/build/) | Size |
|---|---|---|---|
| Client (GL1 renderer linked in, `USE_RENDERER_DLOPEN=OFF` as CI) | ✅ | `RelWithDebInfo/openmohaa` | 18,503,608 B |
| Dedicated server | ✅ | `RelWithDebInfo/omohaaded` | 5,574,776 B |
| Launchers ×3 (base/spearhead/breakthrough) | ✅ | `launch_openmohaa_*` | ~393 KB each |
| Game libraries (cgame/game/ui .so) | ❌ not attempted — flex/bison missing | — | — |
| Game QVMs | ❌ not attempted — same + needs game sources | — | — |
| GL2 renderer | off (upstream default + CI) | — | — |

Build: 604 ninja steps, **5m04s** wall (`--parallel 4`, LTO on per upstream
default), 0 errors, 16,603 warnings (mostly `-Wshadow` 7,860,
`-Wstrict-prototypes` 5,961 — upstream noise, not blockers).
Internal libs used as-is (`USE_INTERNAL_LIBS=ON` default): zlib, jpeg, ogg,
vorbis, opus, libmad, recastnavigation, gamespy gcd libs. OpenAL + cURL:
internal headers fallback + dlopen at runtime (`USE_OPENAL_DLOPEN=ON` default;
no dev packages needed). Client links only libm/libstdc++/libc + system
`libSDL2-2.0.so.0` directly.

## Blockers (precise)

1. **flex + bison absent** — the only hard blocker. `cmake/libraries/flex_bison.cmake`
   does `find_package(BISON 3 REQUIRED)` / `find_package(FLEX REQUIRED)`
   unconditionally, and `cmake/basegame.cmake` generates the Morpheus script
   lexer/parser (`code/parser/generated/yyLexer.cpp`, `yyParser.cpp`, gitignored)
   from `lex_source.txt`/`bison_source.txt`. No flex/bison binary exists anywhere
   on the box (searched /usr, /opt, ~/workspace/tools); the checked-in
   `code/parser/lex.yy.cpp`/`y.tab.cpp` are small hand files, **not** generated
   equivalents. Consequence: game libraries + QVMs cannot build until real
   flex ≥2.6.4 / bison ≥3.5.1 are installed (documented apt line in
   `docs/markdown/04-coding/01-compiling.md`). Workaround used for this baseline:
   version-only stub scripts in `shims/bin/` so configure passes, with
   `BUILD_GAME_LIBRARIES=OFF BUILD_GAME_QVMS=OFF` so generation never runs.
   The stubs fail loudly if invoked.
2. **No SDL2 dev package** (`libsdl2-dev` absent: no `/usr/include/SDL2`, no
   `SDL2Config.cmake`; only runtime `libSDL2-2.0.so.0` 2.30.0). On Linux the
   internal SDL is Windows/macOS-only (`cmake/libraries/sdl.cmake`), so plain
   configure fails at `find_package(SDL2 REQUIRED)` — see `plain/configure-plain.log`.
   Workaround: `shims/SDL2/SDL2Config.cmake` pointing includes at the repo's
   vendored `code/thirdparty/SDL2-2.32.8/include` and the library at the system
   `.so.0`. Header/runtime skew (2.32.8 vs 2.30.0) linked and ran fine.
   Proper fix is just installing `libsdl2-dev` (CI builds SDL 2.32.8 from source).
3. Not blockers despite CI installing them: Qt5 (launcher is plain C++),
   pulse/alsa/jack/pipewire/dbus dev (only needed to build SDL/OpenAL from
   source), libopenal-dev / libcurl dev (internal-header + dlopen fallback),
   GL dev headers (renderer uses its own headers + dlopen).

## Reproduce

```sh
export PATH=~/workspace/tools/ninja-bin:$PATH
cmake -G Ninja -S <repo> -B <build-dir>/build \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DSDL2_DIR=<build-dir>/shims/SDL2 \
  -DBISON_EXECUTABLE=<build-dir>/shims/bin/bison \
  -DFLEX_EXECUTABLE=<build-dir>/shims/bin/flex \
  -DBUILD_GAME_LIBRARIES=OFF -DBUILD_GAME_QVMS=OFF \
  -DUSE_RENDERER_DLOPEN=OFF -DBUILD_RENDERER_GL2=OFF
cmake --build <build-dir>/build --parallel 4
```

(With flex/bison + libsdl2-dev installed, drop the three shim `-D`s and the two
`BUILD_GAME_*=OFF` flags for the full upstream build incl. game libs/QVMs.)

## Runtime smoke (no game data, headless)

Both binaries start, print `OpenMoHAA 0.83.0-unstable+0.5506201 linux-x86_64`,
init the filesystem, then exit 3 gracefully on missing data
(`0 files in pk3 files` / `Couldn't load default.cfg`) — expected without
MoHAA data. Logs in `smoke/server-smoke.log`, `smoke/client-smoke.log`.

```sh
cd <build-dir>/smoke
timeout 10 ../build/RelWithDebInfo/omohaaded +set dedicated 1 +set fs_basepath . +version +quit
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy timeout 10 ../build/RelWithDebInfo/openmohaa +set fs_basepath . +version +quit
```

Launcher smoke: `launch_openmohaa_base` runs and looks for a sibling `openmohaa`
binary in its own directory (build tree puts client in `RelWithDebInfo/`, so
`posix_spawn` ENOENT; `cmake --install` colocates them — not run here).

## Notes for PA menu work

- Incremental rebuilds will be fast; full clean build ~5 min on 4 cores.
- Anything touching game modules (fgame/cgame/ui) is blocked on flex/bison.
  Client/renderer/server work is unblocked today.
- Version string still says OpenMoHAA 0.83.0 (identity.cmake untouched).
