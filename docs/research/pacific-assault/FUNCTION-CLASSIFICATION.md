# Pacific Assault `mohpa.exe` function classification (2026-12-20)

Clean-room, metadata only. Tool: `docs/research/pacific-assault/tools/pe_function_classify.py`
(Capstone disassembly for cross-references only; no EA code, pseudocode,
or decompiled logic is produced or copied). Inputs: the 2026-12-15 census
ledger (75,208 candidate functions in `mohpa.exe`), referenced strings,
import thunks/IAT, direct-call graph, vtable co-membership, address
locality, normalized-hash client/server presence, and OpenMoHAA source
vocabulary. Every count below is computed by the tool
(`ledgers/pa-function-classification-summary.json`); per-function rows are
regenerable with the command at the end and are not committed (13 MB).

## Relation to FUNCTIONS.md (read this first)

`FUNCTIONS.md` on main already carries a census of **80,278** client
functions with subsystem attribution (anchored 4,975, propagated,
range-inferred; 16,499 unattributed). This pass is a second,
independent classification over the earlier 75,208-candidate census
ledger, built to *validate* attribution methods rather than replace
that denominator: it adds structural-kind detection (event-definition
stubs, EH funclets, adjustor thunks, class-name getters), held-out
precision measurement for each inference tier, finer areas, and a
client/server cross-check. Where the two disagree on totals, the
difference is candidate generation (boundary/prologue tiers), not
behaviour. Region identities agree: fgame, renderer, Granny glue,
Havok, D3DX, FESL/CRT, and the tail registration region land at the
same addresses in both passes. Range-inferred labels in FUNCTIONS.md
are region-level truth; the tiers below are per-function evidence with
measured precision, and deliberately leave more unknown.

## Headline (plain percentages)

- Candidate functions: **75,208** (core 7,506,659 bytes).
- Structural non-functions identified: **13,059** — import thunks,
  adjustor thunks, EH cleanup funclets, Morpheus event-definition stubs,
  and class-name getters. These inflate the census denominator; they are
  not game logic to reimplement.
- Real functions: **62,149**.
- Area-classified: **13,985** = **22.5% of real
  functions**, **32.6% of core bytes**.
- Still unknown: **48,164 real functions**. Unknown stays unknown;
  no area was guessed to fill the table.
- This is *area* classification, not matched/partial/missing/deviation.
  Behaviour grading remains the checklist's job; a function in an area
  says where to decompile next, not that retail behaviour is matched.
- Single-player is not separated yet except `sp_campaign` direct anchors
  (19 classified); SP-only code inside
  shared areas (npc/script/world) remains mixed in, per the open
  classification gap. Do not read area totals as MP-only totals.

## Structural kinds (denominator correction)

| Kind | Candidates | % candidates | % core bytes |
|---|---:|---:|---:|
| adjustor_thunk | 4,326 | 5.75% | 0.58% |
| class_name_getter | 811 | 1.08% | 0.07% |
| eh_funclet | 3,495 | 4.65% | 0.79% |
| event_definition | 3,447 | 4.58% | 2.03% |
| function | 62,149 | 82.64% | 96.47% |
| import_thunk | 980 | 1.30% | 0.07% |

Patterns (byte-shape + reference-shape): event definitions are core
40/46-byte stubs with >=2 strings and exactly 2 calls (the strings name
the Morpheus event; topic is recorded separately in the full CSV);
class-name getters are core 6/15 with one identifier string; adjustor
thunks are `mov ecx,imm32`/`lea ecx,[ebp-x]` + tail jump, core <=12;
EH funclets are `mov/lea ecx,[ebp-x]` + jump/call, core <=30, no strings.

## Evidence tiers and held-out validation

| Tier | Functions | % candidates | % core bytes |
|---|---:|---:|---:|
| direct | 3,521 | 4.68% | 17.35% |
| locality | 6,461 | 8.59% | 6.04% |
| propagated | 1,937 | 2.58% | 7.13% |
| unknown | 61,223 | 81.40% | 67.43% |
| vtable | 2,066 | 2.75% | 2.05% |

Validation masks every 5th direct anchor, predicts it from the rest, and
measures precision. Only tiers clearing 70% held-out precision are applied:

| Method | Held out | Recovered | Precision | Applied |
|---|---:|---:|---:|---|
| vtable siblings (>=2 labelled, >=75% agree) | 705 | 82 | 90.2% | yes |
| address locality (2 KB window, margin x2) | 705 | 351 | 92.3% | yes |
| call-neighbour vote (>=2 agreeing, margin >=2) | 705 | 62 | 72.6% | yes |
| iterative call-graph flood | 705 | 660 | 61.7% | **no** |

Two measured traps, now avoided in the tool:

1. **Hash pooling is invalid.** Identical normalized hashes mask absolute
   addresses, so template instantiations referencing different strings
   share a hash (largest groups: 1,188 and 1,316). Pooling labelled
   thousands of stubs with one member's topic. Hash is a duplicate flag
   and client/server presence signal only.
2. **Substring rules lie.** `ping` in "overlapping", `window` in zlib
   text, `register` in `ConstantRegisterVariable`, `makin` in "making"
   all produced false areas. Rules are word-boundary/prefix/class-name
   based; generic words (entity, server, player, stats, angle) were
   removed after sample audits.

Cross-check: classifying `mohpa_server.exe` independently with the same
tool gives the expected shape (ui_menu collapses from
2,031 to 262;
granny/renderer stay large because the server is not headless-stripped).
On 4,938 unique-hash classified client/server pairs, area agreement is
99.1% — consistency of method, not independent proof of truth.

## Areas

| Area | Functions | % candidates | % core | direct | vtable | locality | neighbour | client-only |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| audio | 446 | 0.59% | 1.29% | 139 | 10 | 211 | 86 | 127 |
| bink_video | 33 | 0.04% | 0.06% | 10 | 0 | 20 | 3 | 7 |
| client_game | 240 | 0.32% | 1.04% | 75 | 0 | 143 | 22 | 103 |
| compression_image | 19 | 0.03% | 0.41% | 7 | 0 | 4 | 8 | 16 |
| config_console | 201 | 0.27% | 0.75% | 53 | 0 | 91 | 57 | 68 |
| crt_stl | 881 | 1.17% | 1.92% | 232 | 0 | 506 | 143 | 121 |
| filesystem | 415 | 0.55% | 1.43% | 96 | 36 | 209 | 74 | 94 |
| game_server | 1,124 | 1.49% | 2.43% | 137 | 655 | 168 | 164 | 188 |
| granny_animation | 1,510 | 2.01% | 3.42% | 364 | 155 | 789 | 202 | 249 |
| input_platform | 55 | 0.07% | 0.12% | 25 | 0 | 29 | 1 | 15 |
| memory_system | 130 | 0.17% | 0.53% | 37 | 0 | 48 | 45 | 56 |
| mp_game | 227 | 0.30% | 0.67% | 97 | 2 | 110 | 18 | 98 |
| net_online | 1,149 | 1.53% | 2.72% | 285 | 96 | 510 | 258 | 229 |
| npc_ai | 540 | 0.72% | 1.26% | 156 | 78 | 226 | 80 | 97 |
| physics_havok | 1,075 | 1.43% | 1.98% | 337 | 191 | 468 | 79 | 123 |
| player_movement | 206 | 0.27% | 0.44% | 75 | 29 | 93 | 9 | 52 |
| profile_medals | 105 | 0.14% | 0.15% | 31 | 0 | 65 | 9 | 22 |
| renderer | 1,397 | 1.86% | 3.92% | 299 | 251 | 636 | 211 | 255 |
| script | 572 | 0.76% | 1.00% | 122 | 105 | 263 | 82 | 149 |
| sp_campaign | 19 | 0.03% | 0.06% | 14 | 0 | 5 | 0 | 11 |
| ui_menu | 2,031 | 2.70% | 3.88% | 513 | 98 | 1166 | 254 | 1090 |
| unknown | 61,223 | 81.40% | 67.43% | 0 | 0 | 0 | 0 | 5753 |
| weapons_combat | 420 | 0.56% | 1.13% | 129 | 9 | 223 | 59 | 84 |
| world_bsp_terrain | 1,190 | 1.58% | 1.99% | 288 | 351 | 478 | 73 | 163 |

Reading: the classified core is dominated by ui_menu, granny_animation,
renderer, world, net_online, game_server and physics anchors plus their
locality/vtable neighbours. The unknown remainder is concentrated in
string-less code: the statically linked Havok library
(approx. 0x940000-0xa30000, almost no anchors), the shader-compiler /
D3DX-like region (approx. 0xa40000-0xab0000, largest unknown functions),
FESL/GameSpy/CRT (approx. 0xac0000-0xb20000), and template/EH regions
(0xb30000-0xb5ffff, 0xba0000 adjustors). See
`ledgers/pa-function-segments.csv` for the 64 KB segment map with top direct
anchors per segment — that is the decompilation targeting map.

## Client vs server, absorbed candidates

- Hash present in server: 66,038 candidates;
  client-only by hash: 9,170. Duplicate
  hashes make this an upper/lower-bound signal, not identity.
- Absorbed candidate (referenced string tokens >=80% present in
  OpenMoHAA `code/` vocabulary): see `ledgers/pa-function-areas.csv` per area.
  Vocabulary overlap is not behaviour equivalence.
- Dispositions in the full CSV: structural kinds, `sp_skip_candidate`,
  `middleware_replace_or_strip` (bink/havok/granny/net_online),
  `library_not_game_code` (crt_stl), `absorbed_candidate`,
  `reimplement_or_diff`, `unknown`.

## What this does not claim

- No "% ported" and no matched-retail percentage at function level.
- Direct anchors are only as good as their strings/imports; sample
  audits found and removed the worst false-positive classes, but
  individual anchors can still be wrong (e.g. a function mentioning a
  weapon is not necessarily weapon logic).
- Locality/vtable/neighbour labels are ~73-92% precise on held-out
  anchors; on systematically string-less unknowns precision will be
  lower. Treat them as targeting hints, flip to behaviour grades only
  with checklist evidence.
- Boundary-tier candidates may still include aligned basic blocks;
  structural-kind detection removes the measured thunk/funclet classes,
  not every fragment.

## Regenerate

```sh
pip install capstone   # reference-only analysis dependency
python3 docs/research/pacific-assault/tools/pe_function_classify.py \
  --exe mohpa.exe --server mohpa_server.exe \
  --ledger functions.csv --source-root code --out-dir out/
```

Retail binaries and the census ledger are user-supplied study inputs and
are not in this repo. Outputs: `functions_classified.csv` (full rows),
`classification_summary.json` (committed here as
`ledgers/pa-function-classification-summary.json`), plus the committed
`ledgers/pa-function-areas.csv`, `ledgers/pa-function-segments.csv`, and
`ledgers/pa-function-anchors.csv` (direct anchors only).
