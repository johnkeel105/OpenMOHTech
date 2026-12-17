# Pacific Assault — basic modern fix list (draft, 2026-12-11)

John's read: "Probably with some basic bug fixes. It would run really good today. and look great."
Basis: RECON.md census + community-fix research. Nothing here is built; exe-fix work
was parked 2026-11-17 and this list does not unpark it.

## Why it should fly today
- It was heavy in 2004 (DX9 shaders/PS3.0, Havok ragdolls, terrain, post-processing);
  modern hardware is orders of magnitude past it.
- Resolution is already free-form: `r_screenwidth`/`r_screenheight` cvars (640x480 default),
  `r_refreshrate`, FSAA via `r_multisample_quality` (1.2+).
- FPS cap is a cvar: `com_maxfps` (91 default in practice; Q3-heritage default "85" in binary).

## The fix list
1. **Launch straight in** — `mohpa.exe nolauncher` is a built-in bypass (RECON §5).
   No setup detour, no stand-in exe.
2. **Widescreen FOV** — resolution forces fine, FOV does not. Known byte patterns
   (PCGW) for 16:10/16:9/21:9; MedalFixer (ASI, GOG-tested) does it dynamically.
   A native/exe fix should compute FOV from aspect, incl. viewmodel FOV
   (`r_first_person_fov_x/y`, stock 70x56).
3. **HUD/2D scaling** — stretched at widescreen, tiny at 4K. MedalFixer scales
   per-element; stock does not.
4. **Cutscene/pause black bars + FMV aspect** — MedalFixer removes/fixes; stock bars.
5. **FPS/update rate** — uncap or raise `com_maxfps`; MedalFixer also raises
   gameplay update rate (fixes choppy training-dummy animation) — check what
   breaks at high FPS (Havok timestep, script timing) before uncapping blindly.
6. **Intro skip** — `+set cl_playintro 0` already known (MOHAACL uses it).
7. **Multiplayer master server** — GameSpy dead; this EA App exe is already
   string-patched to openspy.net. mohPA.net revival + xNULL MOHGSFixer precedent.
   Coordinate, don't duplicate.
8. **Avoid bad 1.2 exes** — circulating alternate 1.2 executables cause ragdoll
   CTDs (mission 1/bootcamp); official exes don't. Any fix set must start from a
   verified official 1.2 binary and say which one (retail vs GOG vs EA App differ).
9. **Mouse** — 1.1 fixed input lag; accel toggle exists in options. Verify raw
   input feel on modern Windows before touching.

## Open questions before any exe work
- Exact identity of retail 1.2 vs GOG vs EA App exes (binary compare).
- High-FPS behaviour of Havok/script/AI tick.
- Whether MedalFixer loads on EA App build (reportedly may refuse) — if not,
  that's the gap a native fix fills.
- Main/ data + MDK 1.1 in hand (John supplying Main files).
