# Pacific Assault Morpheus event ownership / handler mapping (2026-12-20)

Clean-room, metadata only. Tool:
`docs/research/pacific-assault/tools/pa_event_ownership.py`
(reference-only, not shipped; no EA code/pseudocode — it decodes
static-initializer stub immediates and reads pointer-table entries).
Inputs: retail `mohpa.exe` (user-supplied study binary), the prior
event catalog + class-name ledgers, the classified-function CSV, and
OpenMoHAA/OpenMOHTech `code/` vocabulary. Every count below is computed
by the tool (`ledgers/pa-event-ownership-summary.json`).

**Result: ownership is recoverable, directly.** PA keeps the Morpheus
shape from OpenMoHAA (`corepp/class.h` `ResponseDef` tables +
`CLASS_DECLARATION`), in a slimmer form. The callback thunk in the
definition stub is only the Event destructor (its `mov ecx` global is
the event object itself); the handler lives in the class response
table, as the inventory batch predicted.

## Structures found

- **Event definition stubs** — `push type; push description; push
  argspec; push typespec; push flags; push name; mov ecx,event_object;
  call Event-ctor (0x509f90); push destructor_thunk; call atexit`.
  Argument position matches OpenMoHAA `listener.h`
  `Event(command, flags, formatspec, argument_names, documentation,
  type)`. **Correction to SCRIPT-SYSTEM-INVENTORY.md:** the catalog's
  `flags` column is the event *type* and its `flag2` column is the
  *flags* value (see flag semantics below).
- **Class registration stubs** — `push classID|0; push classname;
  push responses_table; mov ecx,classinfo_object; call 0x512d50`.
  The ctor was found by shape (262 of its stubs name a known
  class-name getter; runner-up ctor scores 0). Unlike OpenMoHAA's
  `CLASS_DECLARATION(parent, class, id)`, PA's ctor takes **no
  superclass, newInstance, or class size** — inheritance is not in
  this structure and is not recovered here.
- **Response tables** — 12-byte entries `{Event *event; handler;
  EventDef *def}` in `.data`, terminated by `{NULL,NULL,NULL}`; the
  `def` field is NULL in every file entry (filled at runtime). A
  table pointing into BSS (zero in the file) is an empty table: that
  class registers no responses of its own. 266 of 267 tables are
  referenced exactly once in `.text` (their registration stub;
  `ConsoleHider` twice).

## Counts

- Event definitions: **3,532** Event-ctor call sites — the prior
  catalog's 3,444 **plus 88 recovered** definitions the classifier
  had kinded as ordinary functions (common-word names such as `cut`,
  `new`, `add`, `owner`, `fov`, `exec`, `end`). Unique names:
  2,671 case-insensitive (was 2,608). The catalog CSV itself was not
  regenerated in this batch; `in_prior_catalog` flags the difference
  in the new ledgers.
- Registered classes: **267** unique names, 128 with a classID
  (spawn name, e.g. `Camera`/`func_camera`, `CoverNodeLeft`/
  `info_cover_left`); 173 with a non-empty response table, **94 with
  an empty (BSS) table** (e.g. PathNode/CoverNode variants, several
  UI classes — they rely on inherited responses). Largest tables:
  `Actor` 552, `Player` 259, `Entity` 197, `ScriptThread` 196,
  `VehicleRidablePlane` 171, `Sentient` 169, `Level` 156.
- Response entries: **3,863**, covering 3,428 of 3,532 definitions
  (97.1%); 3,271 distinct (class, event-name) pairs. 15 entries have
  a NULL handler — explicit no-response (mostly `doTouch` on
  triggers/doors, `triggereffect`/`item_pickup` on turret guns),
  matching OpenMoHAA's `{&EV_X, NULL}` idiom. Every entry's event
  object is a decoded definition; every non-NULL handler (3,848
  entries, 3,326 unique) points into `.text`, and 3,692 (95.9%) land
  exactly on a classified function start (the other 156 fall inside
  a classified function — census boundary misses, recorded as such).
- Definitions with **no response entry: 104**
  (`ledgers/pa-event-unresponded.csv`) — defined but answered by no
  registered class (posted/waittill/script-side use is the likely
  role; not proven per event). Ownership for these stays unknown.
- Shared definitions: most definitions have exactly 1 entry (3,178);
  211 have 2, and a few are answered by many classes (max 23) — e.g.
  the single `killed`/`doTouch` event objects are answered by
  `Entity`, `Actor`, triggers, etc. with different handlers. So
  "owning class" is per-entry (responding class), not per-definition.
- Class-name getters vs registration: 262 of 267 registered classes
  are among the 422 getter names; 5 are not (`AID`, `Camera`,
  `FlightBoundary`, `SimpleEntity`, `UIWindowManager`). **160 getter
  names have no registration** through this ctor (many
  `*ComponentData`/physics/UI names) — they belong to other class
  systems or never answer script events; no ownership is claimed
  for them.

## Flag semantics (derived, validated below)

- Type (first-pushed): 0 normal ×2,575; 1 return ×132; 2 getter
  ×481; 3 setter ×344 — exactly OpenMoHAA `EV_NORMAL/RETURN/GETTER/
  SETTER`. Corroboration from argument shape: a typespec is present
  for 94.5% of setters and 80.3% of returns, but only 27.4% of
  getters (a getter normally takes no argument) and 72.4% of normals.
- Flags (fifth-pushed): −1 `EV_DEFAULT` ×3,287; 1 `EV_CONSOLE` ×99;
  2 `EV_CHEAT` ×124; 4 `EV_CODEONLY` ×10; 8 `EV_CACHE` ×6; 0 ×6.
  No `EV_TIKIONLY`/`EV_SCRIPTONLY`/`EV_SERVERCMD` values occur.

## Validation (held-out vocabulary check)

Against `code/` `CLASS_DECLARATION` blocks and `Event` definitions,
excluding PA-added stubs (`EV_PA_*` symbols / "PA stub" documentation,
62 pairs) so the check is not circular; the checkout is stale and may
contain other PA work, so agreement is an upper bound, and genuine
PA-vs-AA divergence lowers it:

- Source (class,event) pairs where both class and event exist in PA:
  1,630; present in the PA tables: **1,594 (97.8%)**.
- PA pairs where both exist in source: 1,652; present in a source
  declaration: **1,594 (96.5%)**.
- Event names in both: 1,312; (type,flags) set identical for
  **1,260 (96.0%)**, source set a subset of PA's for 1,279 (97.5%).

A shifted or misread table would score near zero; the residual few
percent is consistent with real divergence between the games.

## Registration-stub locality

Definition stubs occupy 0x00b687b0–0x00b9c0a0 in link order (median
gap 48 bytes, only 48 gaps over 0x100). An entry's definition stub
sits a median 2,736 bytes (p90 20,592) from its responding class's
registration stub, and 95.8% are within 0x10000 — stubs are grouped
by compilation unit/class, as expected. But locality alone is a weak
classifier: across 0x4000-byte stub blocks the dominant responding
class averages only 55.6% purity. The tables make locality
unnecessary for ownership; it remains a useful prior for the 104
unresponded definitions and the 160 unregistered getter names.

## Evidence tiers

- `A-table-entry` / `A-table-entry-null` (3,863 entries): class name
  and classID from the registration stub, event identity from the
  definition stub, handler address from the table entry — all direct
  metadata, no inference.
- Empty-table classes (94): inferred empty from BSS placement + single
  xref; no entries claimed.
- Unresponded definitions (104) and unregistered getter names (160):
  ownership unknown, listed, not guessed.
- Handler *identity* is an address only; no method names are claimed.
  Superclass/inheritance is not in the registration structure and
  remains open (vtable/classinfo side is the next place to look).

## Ledgers

- `ledgers/pa-event-ownership.csv` — 3,863 entries: class, classID,
  table, index, event name/type/flags/typespec/argspec, event object,
  definition stub, handler address + classified area/kind, tier.
- `ledgers/pa-event-classes.csv` — 267 registered classes.
- `ledgers/pa-event-unresponded.csv` — 104 definitions with no entry.
- `ledgers/pa-event-ownership-summary.json` — all counts above.

## Regenerate

```sh
python3 docs/research/pacific-assault/tools/pa_event_ownership.py \
  --exe mohpa.exe \
  --catalog docs/research/pacific-assault/ledgers/pa-event-definitions.csv \
  --class-names docs/research/pacific-assault/ledgers/pa-class-names.csv \
  --classified functions_classified.csv \
  --source-root code \
  --out-dir docs/research/pacific-assault/ledgers/
```

No third-party dependencies. Retail binary, classified CSV, and
source vocabulary are study inputs, not in this repo.
