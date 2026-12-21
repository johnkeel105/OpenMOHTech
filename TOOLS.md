# OpenMOHTech — tools noted

Convention (2026-12-13, see vita-porting-guide `docs/decompilation.md`):
every decompilation/reimplementation project notes its tools — what was
used, for what, and whether it is reference-only or part of the shipped
work. Update this file in the same change that adds a tool. Name the tool
next to any count or claim it produced. Planned tools are listed as planned.

## Ours (written for this project)
- `tools/dxt_pak.py`, `tools/snd_pak.py` — pak helpers; `tools/vita-bench/` — Vita benchmark.
- Pacific Assault support in the engine itself (clean-room, shipped):
  MOPA `.rez` mount with LZSS/RLE decompression (`code/qcommon/files.cpp`),
  `.wld`/`.lum` world parser (`code/qcommon/pa_wld.c`), Granny `.gr2`
  static loader incl. clean-room Oodle1 section decompression
  (`code/qcommon/pa_gr2.c`), PA world renderer draw, terrain/water,
  shell menu UI/camera and shell audio (`code/renderergl1/tr_pa_world.c`,
  `code/uilib/`, `code/client/`).
- `docs/research/pacific-assault/tools/pe_function_classify.py` — clean-room
  `mohpa.exe` function area classification (reference-only, not shipped;
  Capstone cross-references only, no EA code/pseudocode). Produces
  `docs/research/pacific-assault/FUNCTION-CLASSIFICATION.md` counts and
  `ledgers/pa-function-*.csv` (2026-12-20).
- `docs/research/pacific-assault/tools/pa_event_class_catalog.py` —
  clean-room Morpheus event-definition + class-name catalog and
  unknown-mass segment queue from the classifier output
  (reference-only, not shipped; stub immediate operands / interface
  strings only, no EA code/pseudocode; no third-party deps). Produces
  `SCRIPT-SYSTEM-INVENTORY.md`, `UNKNOWN-MASS-QUEUE.md`, and
  `ledgers/pa-event-*.csv` / `pa-class-names.csv` /
  `pa-unknown-segments.csv` (2026-12-20).
- `docs/research/pacific-assault/tools/pa_stringless_segments.py` —
  clean-room identity evidence for string-less 64 KB segments of
  `mohpa.exe`: direct-anchor call-graph neighbourhood, vtable
  co-membership, Morpheus event-response-table handler decode,
  imports, client/server hash presence, shape stats
  (reference-only, not shipped; Capstone cross-references only, no
  EA code/pseudocode; no per-function relabelling). Produces
  `docs/research/pacific-assault/STRINGLESS-SEGMENTS.md` counts and
  `ledgers/pa-stringless-segments.csv` /
  `pa-stringless-segments-summary.json` (2026-12-20).
- `docs/research/pacific-assault/tools/pa_event_ownership.py` —
  clean-room Morpheus event ownership/handler mapping: decodes
  class-registration stubs (classname/classID/responses table) and
  12-byte response-table entries {event, handler, def} in `mohpa.exe`
  (reference-only, not shipped; stub immediates / pointer-table
  metadata only, no EA code/pseudocode; no third-party deps).
  Produces `EVENT-OWNERSHIP.md` and
  `ledgers/pa-event-ownership.csv` / `pa-event-classes.csv` /
  `pa-event-unresponded.csv` / `pa-event-ownership-summary.json`
  (2026-12-20).
- `docs/research/pacific-assault/tools/pa_console_surface.py` —
  clean-room console-surface inventory of `mohpa.exe`: cvar/command
  registration sites found by call-target frequency + push-operand
  shape, validated with registrar anchors (`Cvar_Get:` diagnostic
  strings; cmdlist/exec/vstr/echo/wait/alias registration; refimport
  slot offsets), plus set/get/remove reference names, ambiguous
  sites, a static-table scan, server string presence, and source
  vocabulary cross-check (reference-only, not shipped; Capstone
  cross-references only, no EA code/pseudocode). Produces
  `docs/research/pacific-assault/CONSOLE-SURFACE.md` counts and
  `ledgers/pa-cvars.csv` / `pa-cvar-sites.csv` / `pa-commands.csv` /
  `pa-command-sites.csv` / `pa-console-references.csv` /
  `pa-console-ambiguous.csv` / `pa-console-summary.json`
  (2026-12-20).
- Study tools (not shipped): clean-room REZ lister/decoder
  (`rez_list.py`, `rez_decompress.py`, verified 2026-12-13 against
  pak0.rez: 2,840/2,840 entries), `.gr2`/`.xmat`/`.ter` dumpers, and the
  function/system ledger.

## Reference / research (studied, not copied, not shipped)
- OpenMoHAA upstream — the foundation this fork diffs against; Pacific
  systems are absorbed, reimplemented clean-room, or intentionally different.
- QuickBMS `mohlzss`/`mohrle` and the published Medal of Honor Heroes .rez
  script — reference confirming the compression family only; the REZ
  decoder was derived from known-plaintext files, not copied.
- opengr2 (Rust, MIT) — clean structural reference for the `.gr2` format;
  Oodle1 decoder reimplemented from MIT-licensed sources (blendergranny
  lineage), attributed in `code/qcommon/pa_gr2.c`.
- Quake3e (GPL-2.0) — Vulkan renderer surveyed as reference/interim
  option; scaffold only (`BUILD_RENDERER_VULKAN`, off by default).
  Long-term renderer target is SDL_GPU (SDL3); GL1 remains the baseline
  and PS Vita path.
- vita-porting-guide `docs/decompilation.md` — workflow; OpenLT
  `docs/function-counts.md` — ledger/counting method.
- MOHAACL — later cross-check for Pacific Assault config/settings behaviour.
- `mohpa_setup.exe` — studied for its options only; not ported, settings
  fold into OpenMOHTech config.
- Retail Pacific Assault binaries/data — behaviour and format study only;
  no decompiled EA code, retail data stays untouched and user-supplied.

## Build / analysis
- CMake/Ninja, SDL2, OpenAL Soft (Release build verified headless
  2026-12-13/14); PS Vita port (see `VITA.md`, `docs/PORTING-VITA.md`).
- Build speed (2026-12-14): `CMakePresets.json` — `dev-linux` /
  `dev-win64` (-O1, LTO off, tests/QVMs off, `-j3`, link pool 1) for
  iteration, `release-linux` / `release-win64` (-O3 + LTO) for shipped
  zips. ccache wired as compiler launcher when found (`USE_CCACHE`,
  5 GiB cap on the build VM; wraps native gcc and MinGW-w64 alike).
  MinGW toolchain in `cmake/mingw64-toolchain.cmake`. Two persistent
  dev trees (`.cmake-linux`, `.cmake-win64-dev`) + release trees
  (`.cmake`, `.cmake-win64` packaging) replace per-thread trees.
  Timings in workspace `BUILD_SPEED.md`.
- Headless verification: Xvfb + software GL (llvmpipe), ffmpeg x11grab
  screenshots, OpenAL Soft wave-file capture for shell audio.
- Planned: Ghidra census of `mohpa.exe`/`mohpa_hag.dll` for targeted
  clean-room reimplementation where data/scripts don't carry behaviour.
