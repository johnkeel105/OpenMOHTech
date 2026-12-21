# Pacific Assault string-less game segments: identity hypotheses (2026-12-20)

Clean-room, metadata only. Tool:
`docs/research/pacific-assault/tools/pa_stringless_segments.py`
(reference-only, not shipped; Capstone cross-references only, no EA
code/pseudocode). Inputs: retail `mohpa.exe` (user-supplied study
binary), the classified CSV behind FUNCTION-CLASSIFICATION.md
(75,208 candidates, 62,149 real, 48,164 unknown), and
`ledgers/pa-event-definitions.csv`. Every count below is computed by
the tool (`ledgers/pa-stringless-segments.csv`,
`ledgers/pa-stringless-segments-summary.json`); re-running it
reproduces both files byte-for-byte.

This is UNKNOWN-MASS-QUEUE.md priority 1: the four named segments
(0x770000, 0x490000, 0x6a0000, 0x930000) plus every other
game-region segment with >=89.5% of real functions unknown and
>=43,000 unknown core bytes (0x710000, 0x760000, 0x7d0000,
0x800000, 0x870000, 0x8b0000). Together: **6,488 unknown functions,
489,499 unknown core bytes** — 13.5% of unknown functions, 10.2% of
unknown bytes. Identities are **inference** at segment level;
confidence is stated per segment. **No individual unknown function
was relabelled**, and no "% ported" follows from any of this.
Single-player is not separated: several segments below are plausibly
SP-heavy, but nothing here proves SP-only.

## Method notes (read before the table)

- Neighbourhood area composition uses **direct-tier anchors only**.
  Propagated/locality labels poison it: on this binary they label
  global hubs (event registration, allocator/string helpers with
  thousands of callers) as e.g. `ui_menu`, so a callee profile built
  from all tiers mostly measures hub labels. Hub edges (callee with
  >200 distinct callers) are counted separately in the ledger.
- **Event-response tables decode.** Morpheus response tables are
  12-byte records {event_object*, handler, flags}; a data dword
  equal to a catalogued event object immediately before a function
  pointer identifies a handler for that named event. Globally:
  3,602 records, 3,139 handler functions, **2,666 of them currently
  unknown**. Consistency check: where the handler already has a
  direct area and the event has a topic, they agree 54 of 68 times
  (79%; the topic is itself a string-rule label, so this is not
  ground truth). This batch uses handler counts/names as segment
  evidence only; turning it into per-function labels is a separate
  batch that still needs a proper held-out validation.
- Vtable runs merge adjacent vtables. Splitting at code-referenced
  starts gives 2,262 chunks, 417 containing a class-name getter,
  375 of those still containing >1 getter name — so named-class
  slot counts are upper bounds, useful as "base-class methods live
  here" evidence, not as exact class attribution.
- Client-vs-server presence is normalized-hash presence in
  `mohpa_server.exe`, byte-weighted here. It is inflated for tiny
  functions (hash duplicates: 46–85% of unknowns in these segments
  share a hash group), so the client-only >=200-byte count is the
  more meaningful client signal.
- Import usage is direct IAT operands plus `ff25` IAT thunks only
  (46 resolved). The other ~910 census "import thunks" are `e9`
  incremental-link jumps to real code; following them would
  attribute CRT imports to arbitrary callers.

## Summary (all identities inference)

| Segment | Unknown fns / bytes | Identity hypothesis | Confidence |
|---|---:|---|---|
| 0x490000 | 400 / 53,835 | Client-game command manager + TIKI client commands / client effects | High |
| 0x6a0000 | 479 / 53,322 | NPC AI dialog (AID) + squad/actor AI, path-node/fauna methods | High |
| 0x710000 | 443 / 44,844 | Vehicle classes (drivable/flyable/tank) event handlers + runtime | High |
| 0x760000 | 1,004 / 45,213 | Morpheus `Property*` type classes + archive/container templates | High |
| 0x770000 | 361 / 55,415 | Morpheus core: Persistent/Listener base virtuals, MetaClass reflection | High |
| 0x7d0000 | 1,178 / 45,046 | Game-physics runtime glue (ragdoll/buoyancy/kick) + tiny templates | Medium-high |
| 0x800000 | 540 / 50,425 | Split: physics collision/MOPP + vehicle data (low), water/shore renderer (high) | Medium-high |
| 0x870000 | 671 / 49,619 | Split: font/dynamic-mesh renderer (low), terrain/WorldDB (high) | Medium-high |
| 0x8b0000 | 688 / 43,847 | Core engine utilities: memory/string managers, math helpers | Medium |
| 0x930000 | 724 / 47,933 | Havok hkbase library start — middleware, not game code | High |

## Per segment

### 0x770000 — Morpheus core (priority; 361 unk, 55,415 B, 87.8% unknown)

Not a string-less subsystem in the game-logic sense: it is the
script/object-system core everything else sits on. Evidence:
class-name getters in-segment are `Persistent` (5), `Property` (2),
`MetaClass`, `MetaClassSerialize`, `PropertyArray`,
`PropertyDynamicArray`, `VirtualPersistent`,
`ConstantRegisterVariable`; identifier strings referenced by
unknowns are dominated by `PropertyDynamicArray` (19 functions),
`PropertyArray`, and the `Property*` type names. Only 96 distinct
functions occupy 3,014 vtable slots (2,982 in named-class chunks:
Persistent/UIWidget/Listener/Property/Trigger/Entity/PathNode…,
upper-bound counts per the merging caveat) — the signature of
base-class virtuals inherited by hundreds of classes. Largest
median unknown size of the set (98 B), 693 internal call edges
(densest), 321 callee edges into 0x760000 (the Property types
below), x87 only 0.3% of instructions. External callers are
renderer/physics/granny/world direct anchors — everyone, as
expected for a base layer. 45 client-only unknowns >=200 B
(18,933 B) vs 57.9% of unknown bytes hash-present in the server:
shared core with a client-only tail, consistent with UIWidget-side
virtuals. Queue implication: reimplement once as Morpheus core
infrastructure; do not diff per game system.

### 0x760000 — Property type classes (extra; 1,004 unk, 45,213 B, 93.3%)

The other half of the reflection system, found by the selection
rule rather than the queue. 60 class-name getters in-segment,
`Property` ×20 plus one per `Property*` type (Bool/Byte/Int/Float/
Vector/Matrix/Quat/RefPtr/EmbString…); 274 vtable slots, 258 in
named chunks, `Property` accounting for 254 (upper bound). Shape is
template-like: median 17 B, 496 unknowns <=16 B, 84.5% hash
duplicates, 973/1,004 hash-present in server. 314 caller edges from
0x770000 and 237 callee edges back — 0x760000/0x770000 are one
subsystem split by the 64 KB grid. Together they are 1,365 unknown
functions / 100,628 B of Morpheus reflection/archive core.

### 0x490000 — client-game commands / effects (priority; 400 unk, 53,835 B, 91.3%)

`ClientGameCommandManager` getter in-segment; 146 event-handler
functions (144 unknown) for TIKI/client-command events
(`tagspawn`, `originemitter`, `alpha`, `bouncefactor`, …; sample
names in the ledger). 162 unknowns are reached only via data
pointers (the response/command tables), 287 have no direct callers
at all. Direct anchors are client_game/ui_menu; external callers
come from 0x4a0000/0x4b0000 (client game / client special effects
neighbourhood). The top 8 KB bin (0x49e000) carries the net/ui
direct anchors and is probably the next TU bleeding in. Caveat on
client-only reading: 63.5% of unknown bytes are hash-present in
the server binary, but 30 client-only unknowns >=200 B (16,402 B)
include the segment's largest functions — shared TIKI parsing code
plus genuinely client-side command/effects logic. SP/MP not
separated by this evidence.

### 0x6a0000 — AI dialog + squad/actor AI (priority; 479 unk, 53,322 B, 92.7%)

106 event-handler functions (104 unknown), overwhelmingly `aid_*`
events (`aid_sight`, `aid_death`, `aid_ff`, `aid_generic`, …) —
the AI-dialog/chatter system. Identifier strings are dialog
vocabulary (speaker names, `SQCOVERFIRE`, `EMYADVANCE`,
`EMYRETREAT`, squad-order tokens); the 0x6a2000 bin is
string-dense (47 unknowns with strings) while 0x6a6000–0x6a9fff is
string-less with the segment's largest client-only functions —
likely actor/squad state logic under the dialog layer, but that
sub-identity is inference from shape only. Vtable slots name
PathNode/PathNodeNavHint/Fauna/Bird/Animate (upper bounds).
Callers concentrate in 0x6b0000/0x690000 (cover/pathfinding and
squad neighbourhoods); direct caller anchors are npc_ai. x87 11.8%
fits movement/visibility math. Plausibly SP-heavy; not proven
SP-only, and MP bots may share squad code — do not deprioritise on
an SP assumption.

### 0x710000 — vehicles (extra; 443 unk, 44,844 B, 89.9%)

158 event-handler functions (146 unknown, 212 records — handlers
registered by several vehicle classes), vtable slots naming
DrivableVehicle/VehicleRidablePlane/VehicleTank/PhysicsVehicle/
VehicleFlyablePlane (upper bounds), identifier strings are flight
state tokens (`ATTACK_PLANE`, `FLYTO`, `EVADE`, …) and tag names.
317 unknowns reachable via data pointers, 357 with no direct
callers — a handler-table-driven class cluster. Callers mostly
0x720000 (turret/flying-vehicle neighbourhood). Lowest hash-
duplicate rate of the set (19.4%): real, specific code, not
templates. Indirect calls 0.56/unknown, x87 13.0%.

### 0x930000 — Havok hkbase, not game code (priority; 724 unk, 47,933 B, 91.7%)

The queue's "pre-Havok fringe" is Havok itself. Identifier strings
include an `hkbase\error\hkError.cpp` source path, CPU-name table
(Pentium/Athlon/Cyrix…), refcount-error vocabulary; imports are
kernel32 critical-section/timer/debug-output only. 869 external
caller edges, mostly from the known Havok region
(0x9d0000/0x940000/0x9e0000/0x9f0000/0x950000), and only 37 callee
edges out — a library being called, not game code calling out.
584 vtable slots / 162 distinct functions, none Morpheus-named.
Indirect calls 0.56/unknown. The first 8 KB bin is mixed
(config/memory direct anchors, one 2,128 B client-only unknown),
so the boundary is ~0x932000 rather than exactly 0x930000, but
the segment as a whole belongs with the middleware
replace/strip queue, not the game decompilation queue. This
moves ~48 KB of "game-region" unknown bytes out of that queue's
denominator (region inference in UNKNOWN-MASS-QUEUE.md should be
revised accordingly; not done in this batch).

### 0x7d0000 — game-physics runtime glue (extra; 1,178 unk, 45,046 B, 96.6%)

The most string-less segment in the game region: 1 unknown of
1,178 references any string (`rescue_ragdoll`). Identity rests on
neighbourhood: direct anchors are game_server physics cvars
(buoyancy/ragdoll/kick-phantom-force scale settings) and
`GamePhysicsVehicleDatabase`/`RagdollData` at the tail; top
external callers are ragdoll creation and player/physics code in
0x7e0000 (133 edges) plus template-tail instantiations
(0xb50000, 82); callees go to allocator/core hubs and into Havok
(0x940000: 44, 0x930000: 39). Shape is tiny-template-heavy
(median 17 B, 578 <=16 B, 82.2% hash duplicates, `ret 12`
dominant) with 261 vtable slots / 148 distinct functions, none
Morpheus-named — consistent with game-side physics component/
collision helper classes and their container instantiations,
sitting between renderer metamaterials (0x7c0000) and
GamePhysics vehicle/component data (0x7e0000/0x7f0000). 88.6% of
unknown bytes hash-present in server. Medium-high confidence:
the physics-glue reading is strong, but how much is glue vs
generic math/container templates is not separated. Under the
settled physics strategy this is interface/glue to replace behind
the abstraction, not Havok internals to decompile.

### 0x800000 — split segment (extra; 540 unk, 50,425 B, 89.9%)

Two subsystems share the segment. Low part (~0x800000–0x80b000):
physics-facing — direct anchors include Havok MOPP collision
build and `GamePhysicsGroundVehicleData`; identifier strings
`getsurfacetype`, `draw_physics_vehicle_info/wheels`; direct
caller anchors are game_server/weapons_combat (trace/bullet
neighbourhood); callees into 0x7f0000 (40), 0x7d0000 (36),
0x930000 (23). High part (~0x80b000+): water/shore/horizon
renderer — renderer direct anchors concentrate in the top bins,
getters `HorizonRenderPlane`/`WorldDBClientEntity`, event
handlers `show_water`/`hide_water` (the segment's only two).
x87 16.5% of instructions, the highest here, fits both halves.
Treat as two queue items split near 0x80b000; the exact boundary
is bin-granular inference.

### 0x870000 — split segment (extra; 671 unk, 49,619 B, 90.4%)

Low part (~0x870000–0x87c000): font/text and dynamic-mesh
renderer — identifier strings `RitFont`, `CharTable`,
`DynamicMeshes`, `DynamicMeshVerts`; the segment's largest
unknowns are client-only and font-related; callers from
0x890000/0x4a0000/0x880000 (renderer/client/granny-terrain).
High part (0x87c000+): terrain/WorldDB — world_bsp_terrain
direct anchors concentrate in the top two bins, getters
`WorldDBClientEntity`/`WorldDBObject`/`WorldDBTerrainProxy`.
Only 31 unknowns reachable via data pointers and indirect calls
0.06/unknown: plain called code, not handler/vtable driven.
Queue as renderer-font work and terrain work separately; do not
read the segment's world anchors as covering the font half.

### 0x8b0000 — core engine utilities (extra; 688 unk, 43,847 B, 90.4%)

Called from everywhere: 846 external caller edges (most of the
set), direct caller anchors spread across audio/game_server/
client_game/weapons/ui/granny/filesystem/net — the profile of a
core utility layer (memory/string management; direct anchors
crt_stl/filesystem/config_console/memory_system, imports
VirtualAlloc/VirtualFree/OutputDebugStringA/WideCharToMultiByte).
x87 14.3% suggests a math-helper component mixed in. Medium
confidence: "core utilities" is well supported, the internal
split (memory vs string vs math) is not separated here. Like
0x760000/0x770000, this is infrastructure to reimplement once,
and its unknown count overstates game-logic work remaining.

## What this changes in the queue

- 0x930000 (~48 KB unknown) leaves the game queue for
  middleware replace/strip; the Havok region effectively starts
  ~0x932000.
- 0x760000+0x770000 (~101 KB) and 0x8b0000 (~44 KB) are
  Morpheus/core infrastructure: one reimplementation each,
  unblocking everything, not per-system decompilation.
- 0x7d0000 and low 0x800000 are game-physics glue: keep the
  interface, replace behind the physics abstraction.
- 0x490000, 0x6a0000, 0x710000 are real game logic with named
  entry points now: 144 + 104 + 146 unknown event handlers
  respectively. The event-handler table decode (2,666 unknown
  handlers globally) is the obvious next labelling batch, with
  held-out validation before any label is written.
- Largest remaining game segments by unknown bytes not covered
  here are 0x720000 (48,708 B, 86.3% unknown), 0x510000
  (48,259 B, 82.6%), and 0x6e0000 (48,169 B, 66.7%) — all below
  this batch's 89.5% unknown floor, i.e. they have usable anchor
  density already (`ledgers/pa-unknown-segments.csv`).

## What this does not claim

- Segment identity is inference from metadata neighbourhoods;
  individual functions near boundaries can belong to neighbouring
  subsystems, and split points (0x80b000, 0x87c000, 0x932000) are
  8 KB-bin granular.
- No function was relabelled; handler/class names are evidence,
  not area labels. No "% ported" or matched-retail claim.
- SP-only code is not separated in any segment above.
- Client/server hash presence is not proof a function runs on
  the server (tiny-function hash duplicates), and absence is not
  proof of client-only behaviour for shared TUs.
