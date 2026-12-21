# Pacific Assault script-system inventory: Morpheus events + class names (2026-12-20)

Clean-room, metadata only. Tool:
`docs/research/pacific-assault/tools/pa_event_class_catalog.py`
(reference-only, not shipped; no EA code/pseudocode — it decodes the
immediate operands of the registration stubs found by
`pe_function_classify.py` and records the interface strings they
reference: event name, argument spec, type spec, description).
Inputs: retail `mohpa.exe` (user-supplied study binary), the classified
CSV from FUNCTION-CLASSIFICATION.md, OpenMoHAA/OpenMOHTech `code/`
vocabulary (1,593 files), and the locally extracted retail `.scr`
scripts (24 files — a subset, so script presence is a lower bound).
Every count below is computed by the tool
(`ledgers/pa-event-class-summary.json`).

## Morpheus event definitions

- Candidates from classification: **3,447**. Canonical registration
  stubs: **3,444 (99.9%)** — identical shape: push flags, description,
  argspec, typespec, flag2, name; `mov ecx,event_object`; call the same
  Event constructor (`0x509f90`); push a per-event callback thunk; call
  the same register function (`0xafbd50`). The 3 non-canonical
  candidates (`0x431b40`, `0x6d4470`, `0x6d44a0`) are shape-alikes
  (cvar-style / script-label pairs), excluded from the catalog.
- Unique event names: **2,608** case-insensitive (2,619 case-sensitive;
  Morpheus lookup is case-insensitive, so 2,608 is the vocabulary).
  489 names are defined more than once (same event registered by
  several classes; max 12 definitions, `speed`), so definitions ≠
  vocabulary — the per-class registration is the thing to reproduce.
- With arguments: 2,384 definitions (69.2%); no-argument: 1,060
  (30.8%). Commonest type specs: `f` 538, `s` 437, `i` 402, `b` 188,
  `e` (entity) 106, `ii` 77, `v` (vector) 75.
- Raw flag values (semantics not yet derived — recorded, not guessed):
  first flag 0×2,508 / 2×469 / 3×342 / 1×125; second flag −1×3,214,
  2×123, 1×94, other×13.
- Callback thunks: 3,444 unique; 3,423 are `mov ecx,<global>; jmp
  0x50a020` (one common target — dispatch through the global, not a
  per-event handler address); 21 have a static-init-guard shape.
  Handler identity therefore does **not** come from the stub; it must
  come from the class event tables / vtable side. That is the next
  script-system batch.
- Topic area (from the classifier's string rules, where they fired):
  known for only 696 definitions (20.2%) — npc_ai 153,
  weapons_combat 116, granny_animation 94, ui_menu 66, audio 59,
  mp_game 53, renderer 40, rest ≤26 each. The other 79.8% stay
  unlabelled rather than guessed. Name families are mostly bare
  (3,323); prefixed: `dm_*` 79, `set_*` 12, `is_*` 9, `can_*` 7.
- Cross-check vs OpenMoHAA source vocabulary: **1,444 of 2,608 names
  (55.4%)** appear as identifiers in `code/`; 1,864 of 3,444
  definitions (54.1%). The other ~44.6% of the vocabulary is
  Pacific-specific (or renamed) — that is the script-compat work list,
  in `ledgers/pa-event-names.csv` (`in_source=0`).
- Cross-check vs locally extracted retail scripts: 305 names (11.7%)
  appear in the 24 `.scr` files on hand. Lower bound only; full pak
  script extraction would raise it. Vocabulary presence in source is
  not behaviour equivalence.

Ledgers: `ledgers/pa-event-definitions.csv` (3,444 rows: address,
name, argspec, typespec, description, flags, event object, callback
thunk/target, topic, source/script presence) and
`ledgers/pa-event-names.csv` (2,608 deduped names with definition
count, case variants, topic votes, arg-form count).

## Class-name inventory

- Candidates: **811**. Real `mov eax,class_name; ret` getters: **803**;
  8 are 15-byte census fragments of event stubs (in the
  `0xb9xxxx` registration tail), excluded and listed in the summary
  JSON.
- Unique class names: **422**. Getter count per name is a rough
  inheritance/instantiation signal, not a class count: `Persistent`
  60, `UIWidget` 33, `Listener` 31, `Property` 22, `Entity` 17,
  `Trigger` 17, `PathNode` 15, `Animate` 14, `PathNodeNavHint` 14,
  `GamePhysicsComponentData` 12, `WorldDBClientEntity` 12.
- Families (name-shape grouping): `UI*` 67, `(other)` 203,
  `Vehicle*` 19, `Trigger*` 18, `Path*` 16, `Script*` 14,
  `Cover*` 11, `*ComponentData` 10, `Turret*` 8, `Player*`/`World*` 7.
  The Vehicle/ComponentData/CoverNode families are Pacific additions
  with no Allied Assault counterpart — consistent with the Havok
  vehicle layer and the cover system.
- Cross-check vs `code/`: **226 of 422 names (53.6%)** appear in
  source; by getters 540 of 803 (67.2%) — the inherited Morpheus/UI
  core is absorbed-vocabulary, the Pacific-specific half is the
  reimplementation surface. 31 names appear in the extracted scripts.

Ledger: `ledgers/pa-class-names.csv` (422 rows).

## What this does not claim

- No event is graded implemented/matched; this is the inventory the
  `.st`/Morpheus execution work grades against.
- Flags semantics, per-class event ownership, and handler functions
  are not derived yet (see callback note above).
- `in_source` is identifier presence in the fork's `code/` (which
  includes Pacific work already done), not upstream OpenMoHAA alone.

## Regenerate

```sh
python3 docs/research/pacific-assault/tools/pa_event_class_catalog.py \
  --exe mohpa.exe --classified functions_classified.csv \
  --source-root code --scripts-root study/ \
  --out-dir docs/research/pacific-assault/ledgers/
```

No third-party dependencies. Retail binary, classified CSV, and
extracted scripts are user-supplied study inputs, not in this repo.
