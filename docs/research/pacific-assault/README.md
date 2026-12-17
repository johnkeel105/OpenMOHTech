# Pacific Assault research

Reverse-engineering notes, format specifications, function ledgers, and analysis
tools produced while adding Medal of Honor: Pacific Assault (MOH-Tech) support to
OpenMOHTech (December 2026). Everything here was derived from analysing retail
game binaries and data files owned by the project author. **No game data,
binaries, extracted assets, or screenshots are included** — bring your own copy
of the game. The analysis tools in `tools/` are GPL-2, like the rest of the
project; the documents describe formats and behaviour (facts), not copied code.

## Documents

| File | What it is |
|---|---|
| [RECON.md](RECON.md) | Binary reconnaissance of `mohpa.exe` / `mohpa_server.exe` / `mohpa_hag.dll` / `mohpa_setup.exe`: engine lineage verdict (MoHAA/id Tech 3 descendant, not LithTech), imports, cvar/command census, source-path reconstruction, launcher handshake (`nolauncher`), reimplementation scope |
| [FUNCTIONS.md](FUNCTIONS.md) | Function census: 80,278 functions in the client (±~4%), subsystem breakdown, method and calibration |
| [REZ.md](REZ.md) | `.rez` (MOPA) archive format specification — header, entries, NONE/RLE/LZSS compression — plus a census of all 30,791 entries across the 10 pak files (all decompress exactly) |
| [MENU-FUNCTIONS.md](MENU-FUNCTIONS.md) | Function scope for just the live-render main menu (test-build ledger): MUST 3,498 + SHOULD 12,981 of 80,278, acceptance checklist |
| [MENU-ANALYSIS.md](MENU-ANALYSIS.md) | How the shell menu works: `.urc` dialect, hovermenu script, camera fly-to (`ui_hovertarget`), the named guys on the beach |
| [SHELL-RENDER.md](SHELL-RENDER.md) | The shell_start backdrop scene: `.ter` terrain format, `.wld` XML world, Granny prefabs/instances, camera poses |
| [GR2.md](GR2.md) | Granny `.gr2` models: public format knowledge, full census (8,346 entries, all format 6; 204 Oodle1-compressed winners tracked), beach-asset probe (SDK 2.4.0.6, external textures, Model_Data XML), plan — Oodle1 since solved on main (`code/qcommon/pa_gr2.c`) |
| [PA-SUPPORT.md](PA-SUPPORT.md) | First-slice implementation status: `openmohpa` exe, `.rez` filesystem, menu-2D stage, blockers to the live beach |
| [BUILD-BASELINE.md](BUILD-BASELINE.md) | Baseline build notes for the fork (Linux, dependencies, shims) |
| [FIXES.md](FIXES.md) | Candidate modern-PC bug fixes for stock Pacific Assault (draft list, nothing built) |
| [inventory-table.md](inventory-table.md) | Inventory of the analysed install files (sizes/hashes) |

## Ledgers (`ledgers/`)

Per-function census CSVs (address, size, evidence, tier, class, subsystem,
attribution): `mohpa-functions.csv` (80,278 rows),
`mohpa_server-functions.csv`, `mohpa_hag-functions.csv`, and
`menu-functions.csv` (the 16,479-row menu-scope subset). Plus
`gr2-census.csv`: every `.gr2` entry in all 10 paks with format version
and per-section compression (filter `winner=1, compressed=1` for the
204 Oodle1-compressed winning files). The client and
server ledgers are stored split into `.part1`–`.part4` chunks (upload size
limit); reassemble with
`cat mohpa-functions.csv.part* > mohpa-functions.csv` (likewise for the
server ledger).

## Tools (`tools/`)

Python analysis tools used to produce the above; they operate on a retail
install you supply:

- `rez.py` — `.rez` list/extract/verify/census (the format reference implementation)
- `pe.py`, `census.py`, `cvars.py` — PE inspection, string/cvar census
- `func_*.py` — function census, attribution, validation pipeline
- `menu_scope.py` — derives the menu ledger from the census
- `csf.py` — localization `.csf` string-table reader
- `urc_census.py` — `.urc` menu dialect census
- `shell_preview.py` — offline shell_start terrain/scene prototype renderer
- `gr2_census.py`, `gr2_probe.py` — `.gr2` corpus census and type-tree probe

Some tools expect extracted sample files or local paths from the original
analysis session; adjust paths before running.

## Roadmap context

Phase 1 was the live-render main menu (beach scene + UI); phase 2 was
getting the multiplayer maps running (9 Invader maps — 8 in `pak5.rez`,
Corregidor only in patch `pak9.rez`, so the full set needs a patched
install). Both landed on main Dec 14–15, 2026 (shell scene, `.gr2` world
with clean-room Oodle1, MP through v.05); these notes are the research
record behind that work. See `docs/PACIFIC-ASSAULT.md` for current status.
