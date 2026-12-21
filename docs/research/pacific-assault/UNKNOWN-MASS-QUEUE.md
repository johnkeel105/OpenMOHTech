# Pacific Assault unknown-mass targeting queue (2026-12-20)

Clean-room, metadata only, computed from the classified CSV of
FUNCTION-CLASSIFICATION.md by
`docs/research/pacific-assault/tools/pa_event_class_catalog.py`
(`ledgers/pa-unknown-segments.csv`,
`ledgers/pa-event-class-summary.json`). Region labels below are
**inference** from 64 KB segment anchor composition and candidate
density, with the basis stated per region; no unknown function was
given an area label.

## The unknown mass

- Real functions: 62,149. Still unknown: **48,164 (77.5%)**,
  4,796,376 core bytes (66.2% of real core bytes).
- Split by inferred region:

| Region (inference) | Range | Unknown fns | % unknown | Unknown bytes | % unk. bytes | Basis |
|---|---|---:|---:|---:|---:|---|
| game code, mixed areas | 0x400000–0x93ffff | 34,341 | 71.3% | 3,022,483 | 63.0% | dense direct anchors (ui/net/world/npc/script/…) throughout |
| likely Havok library | 0x940000–0xa2ffff | 5,710 | 11.9% | 894,795 | 18.7% | near-zero anchors; physics_havok fringe only; string-less |
| likely template/EH instantiations | 0xb30000–0xb6ffff | 4,092 | 8.5% | 128,735 | 2.7% | ~2,000 candidates/segment, tiny mean size, ~no anchors |
| likely FESL/GameSpy/CRT | 0xac0000–0xb2ffff | 2,398 | 5.0% | 284,354 | 5.9% | net_online anchors 0xae0000–0xaf0000, string-less tail after |
| likely D3DX/shader compiler | 0xa30000–0xabffff | 818 | 1.7% | 443,552 | 9.2% | largest mean function size; renderer/compression fringe |
| adjustor-thunk tail (residual) | 0xba0000–0xbbffff | 454 | 0.9% | 13,404 | 0.3% | structural kinds dominate the segments |
| event-registration tail (residual) | 0xb70000–0xb9ffff | 351 | 0.7% | 9,053 | 0.2% | event_definition stubs dominate the segments |

## Reading

- **28.7% of unknown functions (13,823) are probably not game logic
  to reimplement**: Havok + D3DX/shader-compiler + FESL/GameSpy/CRT +
  template/EH + tail residuals. By bytes they are 37.0% of the
  unknown mass — the byte-heavy part is middleware (Havok 18.7%,
  D3DX 9.2%), which matches the settled strategy: replace/strip
  middleware (Jolt/Bullet behind an abstraction later, GL1 renderer,
  LAN/IP-connect instead of FESL/GameSpy), don't decompile it.
- The real decompilation queue is the **34,341 unknown functions /
  3.0 MB in the game-code region** — but even there, unknown ≠
  Pacific-specific: much is inherited OpenMoHAA-family code the
  classifier couldn't anchor (string-less helpers, template bodies).
  Diff-against-OpenMoHAA remains the first move per system, per the
  settled method.
- Densest unknown game segments by bytes (anchor hints in the
  ledger): 0x770000 (361 fns, 55,415 B, almost no anchors — likely a
  string-less subsystem, worth identifying first), 0x490000
  (400 / 53,835, client_game fringe), 0x6a0000 (479 / 53,322, npc_ai
  neighbourhood), 0x800000 (540 / 50,425, renderer fringe),
  0x870000 (671 / 49,619, world fringe), 0x720000 (371 / 48,708,
  physics/audio fringe), 0x510000 (408 / 48,259, net fringe),
  0x6e0000 (387 / 48,169, weapons neighbourhood), 0x930000
  (724 / 47,933, pre-Havok fringe).

## Prioritized queue

1. **Classify next (cheap, high yield):** identify the string-less
   game segments with near-zero anchors (0x770000, 0x490000,
   0x6a0000, 0x930000) by call-graph/vtable neighbourhood against the
   event/class catalogs — the 3,444 event definitions and 422 class
   names now give named entry points into exactly this code.
2. **Reimplement/diff next:** game-region unknowns adjacent to
   MP-relevant anchors (mp_game, weapons_combat, player_movement,
   npc_ai neighbourhoods 0x580000–0x6d0000), following the approved
   depth order (MP movement/collision, weapons/bots, menus).
3. **Middleware replace/strip, do not decompile:** Havok region
   (5,710 fns), D3DX/shader-compiler (818), FESL/GameSpy part of
   0xac0000–0xb2ffff. Keep only the glue interfaces.
4. **Library, not game code:** template/EH region (4,092 fns,
   2.7% of unknown bytes) and CRT part of the FESL/CRT range;
   tail residuals (805 fns) are census noise around structural
   stubs.
5. **SP separation still open:** nothing here separates
   single-player-only code inside the game region; area/region
   totals must not be read as MP-only.

## What this does not claim

- Region boundaries are segment-granular inference; individual
  functions near a boundary can belong to the neighbouring region,
  and game glue code sits inside middleware ranges (and vice versa).
- No "% ported" follows from this: unknown-mass share is a targeting
  denominator, not a progress grade.
