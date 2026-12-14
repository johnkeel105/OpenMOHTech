# OpenMOHTech — tools noted

Convention (2026-12-13, see vita-porting-guide `docs/decompilation.md`):
every decompilation/reimplementation project notes its tools — what was
used, for what, and whether it is reference-only or part of the shipped
work. Update this file in the same change that adds a tool. Name the tool
next to any count or claim it produced. Planned tools are listed as planned.

## Ours (written for this project, in `tools/`)
- `tools/dxt_pak.py`, `tools/snd_pak.py` — pak helpers; `tools/vita-bench/` — Vita benchmark.
- Pacific Assault work (in progress, not yet in this repo): clean-room REZ
  lister/decoder (`rez_list.py`, `rez_decompress.py`, verified 2026-12-13
  against pak0.rez: 2,840/2,840 entries) and the function ledger — move
  their entries here when they land in the repo.

## Reference / research (studied, not copied, not shipped)
- OpenMoHAA upstream — the foundation this fork diffs against; Pacific
  systems are absorbed, reimplemented clean-room, or intentionally different.
- QuickBMS `mohlzss`/`mohrle` and the published Medal of Honor Heroes .rez
  script — reference confirming the compression family only; the REZ
  decoder was derived from known-plaintext files, not copied.
- vita-porting-guide `docs/decompilation.md` — workflow; OpenLT
  `docs/function-counts.md` — ledger/counting method.
- MOHAACL — later cross-check for Pacific Assault config/settings behaviour.
- `mohpa_setup.exe` — studied for its options only; not ported, settings
  fold into OpenMOHTech config.

## Build / analysis
- CMake/Ninja, SDL2, OpenAL (Release build verified headless 2026-12-13);
  PS Vita port (see `VITA.md`, `docs/PORTING-VITA.md`).
- Planned: Ghidra census of `mohpa.exe`/`mohpa_hag.dll`, PE inventory,
  reference captures — list as planned until run, then record counts here.
