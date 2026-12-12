# Medal of Honor: Pacific Assault — function census + subsystem breakdown

Binaries: `extracted/mohpa.exe` (client 1.2), `mohpa_server.exe`, `mohpa_hag.dll`
(Granny), `mohpa_setup.exe` (optional, rough). Context: `RECON.md`.
Per-function data: `mohpa-functions.csv`, `mohpa_server-functions.csv`,
`mohpa_hag-functions.csv` (address, size estimate, evidence, tier, class, thunk flag,
subsystem, attribution kind + evidence, insns, rets, string/import refs).
Scripts: `func_census.py` (linear census), `func_census3.py` (traversal),
`func_attribute.py` (anchors), `func_final.py` (attribution v3 + CSV + `func-stats.json`).
Capstone 5.0.7 in `pylibs/` (workspace-local); main disassembly via `objdump -M intel`.

## Headline numbers

| Binary | .text | Functions | Tier A referenced | Tier B boundary-only | Tier C prologue-only | Median size | Mean |
|---|---:|---:|---:|---:|---:|---:|---:|
| mohpa.exe (client) | 8,074,137 | **80,278** | 52,554 | 25,260 | 2,464 | 30 B | 93.5 B |
| mohpa_server.exe | 7,426,048 | **74,072** | 47,602 | 24,141 | 2,329 | 30 B | 93.2 B |
| mohpa_hag.dll (Granny) | 263,168 | **1,689** | 1,626 | 49 | 14 | 45 B | 149 B |
| mohpa_setup.exe (MFC, rough) | 200,704 | ~1,646 | — | — | — | — | — |

This **supersedes RECON.md's "~16k upper bound"**, which counted only direct-call
targets preceded by int3 padding. The real population is ~5× that: MOH-Tech is a
C++-template-heavy monolith (fgame class/event system, Havok, STL, D3DX) where most
functions are tiny — 26,687 client functions are ≤16 bytes, 42,143 ≤32 bytes.
For scale, Navy SEALs' ledger was 12,494 functions (OBJECT+CSHELL); Pacific Assault
client alone is ~6.4× that count in ~8 MB of .text. Even excluding compiler-generated
material (below), it is a much larger reimplementation surface than Navy.

**Confidence:** client **80,278 ± ~4%** (roughly 77,800–83,500). Tier A+B (77,814)
is solid: referenced targets plus clean int3-boundary functions that disassemble to a
ret. Tier C (2,464 prologue-scan finds in unvisited gaps) is mixed — sampled finds
include real frame-pointer functions in the D3DX/Havok sparse-codegen regions and
some mid-function x87 blocks. Missed functions hide in the 449,809 unvisited non-CC
bytes (5.6% of .text: switch-case blocks behind indirect jumps, exception handlers,
jump-table/data-in-.text, and desync in the sparse regions); at mean function size
that bounds the miss at a few thousand, partly offset by Tier C false positives.
ICF (identical COMDAT folding) merges some source functions into one address
(e.g. hag's 543 code exports resolve to 533 unique addresses), so source-level
function count is slightly higher than address count. Functions reached only via
computed pointers with no boundary/call/pointer evidence are the residual blind spot.

## Method

1. **Boundary sweep.** MSVC VC7.1 `/Gy` code is 16-byte aligned with int3 padding:
   70,041 client addresses follow an int3 run (≥1) ending on a 16-byte boundary
   (66,585 with run ≥2). Byte before the padding is overwhelmingly `ret`/`ret imm`.
   Plus ret-adjacent aligned starts (previous function ends exactly on the boundary,
   e.g. `ret 4` = `c2 04 00` — this is what the "zero padding" in hag.dll actually is).
2. **Pointer sweep.** Aligned dwords in `.rdata`/`.data` pointing into `.text`:
   36,542 unique client targets (vtables, registration tables, jump tables — the
   unaligned/mid-function ones are mostly switch tables and were not seeded).
3. **Call sweep.** Linear disassembly (objdump) call/jmp/imm targets:
   18,501 client direct-call targets.
4. **Recursive traversal.** FIFO from strong seeds (entry, exports, call, aligned
   pointer/imm) then boundary candidates, following conditional branches, enqueueing
   call targets as new functions, stopping at ret/int3/tail-jmp/next candidate.
   Client visited 7,055,417 bytes (87.4% of .text; most of the rest is int3 padding,
   568,911 B). Zero-instruction candidates pruned (1,163 client).
5. **Gap scan.** Prologue patterns in unvisited non-padding runs (sparse-codegen
   regions: D3DX/Havok/MFC), iterated with traversal. Tier C.
6. **Calibration on hag.dll exports** (ground truth): 635 exports, 543 code exports,
   533 unique addresses — all captured. Boundary-only (int3 ≥2) alone recalls only
   343/533 exports; the full candidate union recalls 533/533. Hag total 1,689 with
   only 49 boundary-only + 14 prologue-only, visited 93.9% — the method is tight
   where codegen is uniform, looser in the client's sparse regions.
7. **Size estimate** = next function start minus trailing int3 padding.
   Client size buckets (≤ bytes): 8:12,746 · 16:26,687 · 32:42,143 · 64:57,091 ·
   128:66,577 · 256:73,975 · 1024:79,500. Largest: 14,160 B at `0xa68f70`
   (D3DX region; same 14,160 B function in server at `0x9da330` — shared code at
   shifted addresses, as are the other largest functions).

### Classes (client)

| Class | Count | Note |
|---|---:|---|
| normal (>16 B) | 47,434 | |
| tiny (≤16 B) | 25,649 | getters/setters/virtual stubs |
| SEH funclets (`6a ff 68…`) | 4,692 | exception-handling prologues |
| adjustor thunks (`mov ecx,[ebp-0x10]; add ecx,N; jmp`) | 1,513 | MI this-adjustment, mostly in tail region |
| jmp thunks (≤8 B) | 990 | |
| **thunks total** | **2,503** | |

"Substantive" count excluding SEH funclets + thunks: **73,083** client / 68,114 server.
Excluding tiny ≤16 B as well: 47,434 normal functions — still ~3.8× Navy's total.

## Subsystem breakdown (client)

Attribution: **anchored** = string xrefs / import call sites / cvar-registration
prefixes vote directly (4,975 functions); **propagated** = vtable-adjacency (±8 slots
in a pointer-table run) or thunk-target votes ≥70% purity; **range-inferred** =
link-order region (below) or 4 KB window with ≥65% anchor purity. Call-graph
propagation was tried and rejected: it over-assigns fgame (fgame calls everything).
Unattributed is stated honestly — mostly the mixed early regions
(UI/net/platform/fgame interleaved, `0x401000–0x581000` and `0x891000–0x931000`).

| Subsystem | Functions | % | .text bytes | Thunks | Anchored | Propagated | Range-inferred |
|---|---:|---:|---:|---:|---:|---:|---:|
| fgame (entities/AI/script) | 21,270 | 26.5% | 2,204,973 | 350 | 2,562 | 5,689 | 13,019 |
| unattributed | 16,499 | 20.6% | 1,541,485 | 270 | — | — | — |
| registration/thunks/static-init | 14,577 | 18.2% | 388,105 | 1,519 | — | — | 14,577 |
| Havok (middleware) | 7,007 | 8.7% | 815,527 | 50 | 134 | 26 | 6,847 |
| Granny glue/model | 6,972* | 8.7% | 497,959 | 131 | 224 | 260 | 6,488 |
| renderer | 6,266 | 7.8% | 503,763 | 103 | 365 | 247 | 5,654 |
| D3DX+zlib/libpng (middleware) | 2,913* | 3.6% | 768,780 | 7 | 59 | — | 2,830 |
| FESL/net/CRT (mixed region) | 2,163 | 2.7% | 303,977 | 16 | — | — | 2,163 |
| UI/HUD/front-end | 795 | 1.0% | 145,805 | 7 | 406 | 310 | 79 |
| platform/FS/console | 451 | 0.6% | 85,630 | 4 | 296 | 136 | 19 |
| Miles/audio | 363 | 0.5% | 48,325 | 1 | 222 | 141 | — |
| CRT/STL (middleware, anchored part) | 273 | 0.3% | 65,594 | 0 | 156 | 117 | — |
| net/protocol | 266 | 0.3% | 93,363 | 44 | 213 | 9 | 44 |
| worlddb/terrain | 203 | 0.3% | 22,556 | 0 | 90 | 113 | — |
| physics glue | 155 | 0.2% | 19,141 | 1 | 133 | 22 | — |
| editor tools | 72 | 0.1% | 7,624 | 0 | 61 | 11 | — |
| FESL (middleware, anchored) | 24 | 0.0% | 5,110 | 0 | 21 | 3 | — |
| GameSpy (middleware) | 15 | 0.0% | 5,693 | 0 | 15 | — | — |
| Bink glue | 10 | 0.0% | 1,984 | 0 | 10 | — | — |
| PunkBuster (middleware) | 7 | 0.0% | 1,651 | 0 | 7 | — | — |
| setup/launcher handshake | 1 | 0.0% | 145 | 0 | 1 | — | — |

\* Granny glue/model = region bucket (6,475) + anchored/propagated "Granny glue" (497);
D3DX+zlib/libpng = region bucket (2,830) + anchored D3DX (37) + zlib/libpng (22).
Small anchored buckets (net, platform, UI, worlddb, physics glue, editor) are
**floors, not totals** — most of their code sits in the mixed/unattributed regions
and in fgame-range windows. Region buckets are ceilings for their subsystem.

### Link-order region map (client)

Anchor profiles per 64 KB make the link order obvious; boundaries are where the
dominant anchor bucket changes. This is the range-inference basis.

| Region | Functions | Bytes | Identity (anchor evidence) |
|---|---:|---:|---|
| `0x401000–0x451000` | 2,577 | 308,326 | UI/front-end + fgame mixed |
| `0x451000–0x4c1000` | 2,953 | 437,701 | net/platform/UI mixed |
| `0x4c1000–0x581000` | 7,217 | 729,825 | fgame/net/audio mixed |
| `0x581000–0x781000` | 17,774 | 1,962,966 | **fgame** (1,044/1,283 anchors fgame) |
| `0x781000–0x801000` | 6,156 | 474,317 | **renderer** (+ physics glue anchors) |
| `0x801000–0x891000` | 7,061 | 533,649 | **Granny glue/model (hag system)** |
| `0x891000–0x931000` | 6,183 | 608,561 | renderer/platform/UI/worlddb mixed |
| `0x931000–0xa01000` | 6,863 | 802,704 | **Havok** (almost no string anchors — hk reflection names are referenced from the tail registration region, not from Havok code itself) |
| `0xa01000–0xac1000` | 2,919 | 785,301 | **D3DX effect compiler + zlib/libpng** (sparse codegen, large functions, count is a floor) |
| `0xac1000–0xb11000` | 2,215 | 317,516 | FESL/net/CRT |
| `0xb11000–0xbb4399` | 18,360 | 546,324 | **registration/thunks/static-init**: fgame class/event + metamaterial + Havok reflection registration, adjustor thunks, atexit stubs (1,919 anchors, mostly fgame) |

Middleware mass (client, region+anchored): Havok ~7,007 funcs/816 KB,
D3DX+png/zlib ~2,913/769 KB, Granny runtime proper is hag.dll (1,689 funcs/263 KB
.text) plus ~6,972 glue/model functions in the exe, FESL/GameSpy/PunkBuster/Bink
anchored floors are tiny (their bulk is in the FESL/net/CRT region and unattributed),
Miles is external (`snddrivers/`, glue only here), CRT/STL is spread throughout
(anchored floor 273; template instantiations are a large share of the tiny-function
population everywhere). EA-written code (fgame + renderer + worlddb + platform + UI +
net + glue) is roughly 55–65% of functions; middleware + compiler-generated
registration/thunks is the rest.

### Client vs server

Server: 74,072 functions (−6,206 vs client), same structure shifted earlier
(fgame region `0x501000–0x701000`, renderer `0x701000–0x781000`,
Granny/physics `0x781000–0x881000`, Havok `0x8c1000–0x981000`,
D3DX `0x981000–0xa41000`, FESL `0xa41000–0xa81000`, registration `0xa81000–`end).
Bucket deltas match expectations: UI/HUD/front-end 795→206 anchored/propagated,
net/protocol anchored similar, fgame essentially equal (21,270 vs 20,623),
Havok 7,007 vs 5,732, registration 14,577 vs 12,951. The ~648 KB client-only code
(RECON §4) is front-end + client-side fgame/renderer paths; the server still links
renderer/Granny/D3DX/Havok wholesale. Largest functions are byte-size-identical
between the two (shared code, shifted addresses).

### hag.dll breakdown

1,689 functions: Granny (middleware) 1,671 (1,502 range + 169 anchored/propagated),
Bink texture compression 10, renderer-labelled 6, UI-labelled 2 (string-rule noise).
635 exports / 533 unique code addresses; median 45 B. This is a full Granny SDK
build including file-builder/texture-compression, not a trimmed runtime.

## What this means

- **The mass is fgame + compiler-generated registration.** fgame region + tail
  registration alone are ~39,600 functions (49%) but only ~2.75 MB — thousands of
  tiny class/event/property registration functions, getters, adjustor thunks and
  SEH funclets generated by the Listener/Event class system. A reimplementation
  does not hand-write these; it regenerates them from the class/event registry
  (dumpable at runtime via `cl_dumpallclasses`, RECON §3.5). Ledger-wise they
  should be counted (they are functions) but flagged compiler-generated, as here.
- **Middleware is ~1/3 of the binary by bytes**: Havok 816 KB + D3DX/png 769 KB +
  Granny glue/model 498 KB + hag.dll 263 KB + FESL/CRT region 304 KB. Havok and
  D3DX are the fidelity walls; D3DX effect-compiler code in particular is dead
  weight a reimplementation would not reproduce (compiled `.fxo` in, shaders out).
- **EA's own engine/game code is the smaller half by count, larger by bytes**:
  fgame 2.2 MB, renderer 0.5 MB, plus most of the 1.54 MB unattributed mixed
  regions (UI/net/platform/worlddb). That is the actual reimplementation target:
  roughly 35–45k substantive EA functions, vs Navy's 12,494 total. Still
  OpenLT-programme scale or larger, consistent with RECON §7 — but the honest
  denominator for a ledger is ~80k, not ~16k.
- **Attribution confidence**: anchored 4,975 (6.2%) is high-confidence;
  propagated ~7k medium; range-inferred ~52k is region-level truth, not
  per-function truth (mixed regions deliberately left unattributed: 16,499, 20.6%).
  Per-function subsystem in the CSV carries its attribution kind so a ledger can
  filter to anchored-only where it matters.
