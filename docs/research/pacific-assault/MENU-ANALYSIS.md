# Pacific Assault menu/UI analysis (for OpenMOHTech)

2026-12-11. Analysis + samples only; repo untouched, no game assets copied into it.
Samples: extracted menu samples (not included) (main-menu family .urc + .inc includes, shell scripts,
fonts + atlases, `localization/mohpa.csf`, `csf-menu-labels.tsv`, and
`all-urc/` = all 293 unique .urc, highest-pak-wins). Tools kept here:
`csf.py` (CSF decoder), `urc_census.py` (+ `urc-census.txt`).
Pak resolution assumed highest-number-wins (REZ.md); that matters: pak9
overrides `shell_mainmenu_sp{,_cont,_difficulty}` and `shell_mainmenu_intell`,
pak6 is the **localization pak** (older csf, `localize.cfg`, localized
sign/button textures incl. the main-menu button art), pak10 the final csf.

## Headlines

1. **The shipped main menu is image buttons, not text.** `ui/shell_mainmenu.urc`
   (pak0, 4,564 B) has no `title`/`font` at all: logo + 5 buttons are DDS art
   with the words baked in (localized copies in pak6). A first render needs
   **no font and no CSF** — it needs the .rez FS, DDS shader fallback, and
   three missing uilib properties (below).
2. **The .urc dialect is MoHAA's, extended.** Same `menu/resource/{}/end.`
   grammar, same widget names for the common cases (Label/Button/Field/
   CheckBox/Slider/PulldownMenuContainer = 2,900 of 2,968 resources).
   PA additions that block the main menu: `virtualdim` (347 uses),
   `selectedshader` (101), `fghighlightcolor` (286), `disabledcvar` (6).
3. **Geometry is two virtual spaces at once**: menu container dims/align in
   MoHAA's 640×480 virtual space, child `rect`s in per-widget
   `virtualdim 1024 768`. This is the single biggest layout delta.
4. **Strings are CSF label keys** (`title "Shell:Quit"`), not MoHAA's
   English-ref-string table and not `$$token$$` (zero `$` in 1,313 titles).
   776 of 783 colon titles resolve in mohpa.csf (rest are emitter/dev).
5. **RitualFont is already supported** by the repo renderer, format-identical.
   Only the atlas is DDS instead of TGA, plus one misplaced page file.
6. **Background is both**: a live 3D shell map (tent interior, animated NPCs,
   camera flying between named hover targets) *plus* 2D panel/logo/button art
   over it. The 2D layer alone over black already reads as the PA menu.

## 1. The main menu and its family

Entry point is script, not engine hardcode: `shell/0_1_shell_hovermenu.scr`
(pak9 version) `G_init_hover_operations` sets `shellmenu_root_menu
"shell_mainmenu"` and `$player stufftext "pushmenu shell_mainmenu"`.
Exe strings also carry bare `shell_mainmenu` (fallback/MP return path).
`ui/shell_mainmenu_fonts.urc` is a dead text-button variant (no exe or script
reference; it is where the `Shell:SinglePlayer` titles + `hovercommand`
camera moves live — shipped menu moves the camera on **click**, not hover).
`ui/game_mainmenu.urc` is the in-game variant (same art, `gamesub/gameconfig`
slots, Multiplayer/Intelligence route to `game_confirm_shell`);
`ui/mainmohpa.urc` is the pause menu (text buttons, 640×480, no virtualdim).

`shell_mainmenu.urc` structure (`menu "shell_mainmenu" 192 192 NONE 0`,
`align left top`, `virtualres 1`, `fadein .75`, no includes):

| widget | rect (1024×768) | art (`shader`/`hovershader`/`selectedshader`) |
|---|---|---|
| Label `background` | 37 58 256 512 | `textures/shell/FE_Box_01` (pak4, 256×512 DXT5) |
| Label `MOHPA_LOGO` | 69 32 182 104 | `textures/shell/MOHPA_LOGO_a` (pak6 wins over pak5, 184×104) |
| Button `SinglePlayer` ×2 | 43 143 256 32 | `textures/shell/B_01_Single_Player{,_over,_sel}` (pak6, 256×32) |
| Button `Multiplayer` | 43 176 256 32 | `B_01_Multiplayer*` (pak6) |
| Button `Options` | 43 209 256 32 | `B_01_Options*.tga` (file is .dds, pak6) |
| Button `Intelligence` | 43 242 256 32 | `B_01_Intelligence*.tga` (pak6) |
| Button `Quit` | 43 275 256 32 | `B_01_Quit*.tga` (pak6) |

- The duplicate `SinglePlayer` pair is the Continue/New Game switch:
  one has `enabledcvar "ui_allowContinue"` (→ `shell_mainmenu_sp_cont`),
  the other `disabledcvar "ui_allowContinue"` (→ `shell_mainmenu_sp`).
  `Multiplayer` has `disabledcvar "cl_previewBuild"`.
- Sounds: `hoversound "sound/menu/scroll.wav"`, `clicksound
  "sound/menu/apply.wav"` (pak2).
- Commands (all in `stuffcommand`, `;`-separated): `showmenucvar <menu>
  shellmenu_sub|shellmenu_config` (submenu/config slots; `back` = clear
  slot), `set ui_hovertarget <cam_pos>`, `setselected shell_mainmenu
  <widget>`, plus `setuiname; choosewelcome` (Multiplayer) and
  `set ui_quitscreen 1; pushmenu shell_mainmenu_quit` (Quit).
- Submenus (`shell_mainmenu_sp/_cont/_option/_intell`, all
  `menu … 192 261`, `align left bottom`, `unlock`, `fadein .75`): FE_Box_02
  panel (pak4) + B_02_* image buttons at rect y 15…180, Back at y 325 —
  see §2 geometry. Config level (`shell_mainmenu_sp_difficulty`,
  `shell_mainmenu_option_*` → postinclude `ui/options_*.inc`) is the
  right-hand FE_Box_03 panel with real text (`title`/`font Arial-14`),
  `linkcvar`, and a `rendermodel` marine.
- Quit (`shell_mainmenu_quit`, 640×490 left top): FE_Box_01_Quit + logo +
  `title "Shell:ConfirmQuit"` Arial-16 + B_05_Yes/No image buttons
  (`quit` / `popmenu 0`), plus an invisible `egg` button (`set ui_egg 1`).
- Includes: 70 `include`/`postinclude` across the corpus, 15 distinct files
  (`ui/options_*.inc`, `ui/mp_*.inc`, `ui/loadingbar.txt`, …), all present in
  paks. Main-menu family itself uses none except option config pages.

Corpus census (293 .urc, 2,968 resources): Label 1914, Button 553, Field 235,
CheckBox 77, Slider 69, PulldownMenuContainer 52, then a long tail of
PA-only types (§2). Top-level tokens are MoHAA's (`menu/align/fgcolor/
bgcolor/virtualres/fadein/unlock/fullscreen/bgfill/dontlocalize/include/
postinclude`) plus `fadeout` (2) and bare `end` instead of `end.` (42 files).

## 2. PA dialect vs `code/uilib` parser

Parser: `code/uilib/uilayout.cpp` `UILayout::ProcessCommands` — line-oriented
(args = rest of line via `Script::TokenAvailable(false)`), `resource <Type>`
→ `UI<Type>` class lookup (with `Label→FakkLabel` translation in
`code/client/cl_ui.cpp:3727` `TranslateWidgetName`), properties dispatched as
Events; `code/client/cl_ui.cpp` (~5540) loads **all** `ui/*.urc` at startup.
That architecture carries over unchanged. Deltas, main-menu first:

**Geometry — `virtualdim`.** No such event in uilib. PA shell widgets declare
`virtualdim 1024 768` (347 uses; 2× `800 600`) and their `rect` is in that
space, while the container (`menu` w/h + `align`) still lives in MoHAA's
640×480 virtual space (`UIWidget::SetVirtualScale`, uiwidget.cpp:2490:
`vid/640, vid/480`). Evidence: submenu container 192×261 `align left bottom`
puts its origin at y = 768 − 261·(768/480) ≈ 350 on a 1024×768 screen, so
buttons at rect-y 15…180 land at 365…530 (just under the root buttons ending
at 307) and Back (325) at 675 — exactly the stacked left column. Root
container is at 0,0 so its children are absolute. Implementation: store
per-widget design size; scale widget frame by `vid/virtualdim` instead of
the 640 base, container unchanged. Widgets without `virtualdim`
(pause menu, most HUD) keep current behaviour. Note `rect` may overflow the
container freely (difficulty background is 1024×1024 at x 0 in a right-aligned
441-wide container) — current Display does not clip children to parent, good.

**Selected state — `selectedshader` + `setselected`.** uilib has
shader/hovershader/pressedshader only (`UIWidget::Display`, uiwidget.cpp:1915,
draws pressed-else-hover over base). PA needs a third, persistent state:
`selectedshader` property, `setselected <menu> <widget>` command (sets that
widget selected, clears siblings; exe usage string confirms), and
`resetactivestates <menu>`. Draw order: selected vs hover precedence to pin
(hover presumably wins while moused over). `fghighlightcolor` (286) is the
text counterpart: title colour while hovered/selected (yellow `1 1 0 1` on
image buttons — likely only affects title text, invisible here, but quit/
difficulty text needs it). Related later: `inactiveshader` (26),
`bghighlightcolor`, list `sel*color` family.

**`disabledcvar`.** Inverse of existing `enabledcvar`
(`UIWidget::isEnabled`, uiwidget.cpp:1632; disabled = not drawn, not
clickable — exactly what the duplicate-SinglePlayer trick needs).
`visiblecvar` (55) is the visible-but-maybe-inert sibling, needed by HUD/MP.

**`borderstyle "RAISED"` / `"OUTLINE_IN"`.** `LayoutBorderStyle`
(uiwidget.cpp:1283) knows NONE/3D_BORDER/INDENT_BORDER; PA uses RAISED 527×,
OUTLINE_IN 64×. Unknown style currently leaves the default (`border_indent`
for widgets, none for buttons) — a 3D box drawn over button art. Map RAISED
→ none-or-raised and OUTLINE_IN → outline after a visual check; do not leave
the indent default.

**Parser robustness (needed because all 293 files load at startup):**
- Unknown property: `ProcessCommands` doesn't consume its args, so each arg
  is retried as a property name — mostly harmless, but an arg equal to a
  valid event name misfires. Consume rest-of-line on unknown properties.
- Unknown resource type: `break` aborts the whole file (partial menu, leaked
  widget). PA-only types with no `UI<class>`: RadioButton, SelectionLabel,
  LabelWordWrap (8 each), Scoreboard, PasswordField, DynamicPulldown,
  ServerBrowser, MapListBox, BigText, ChatBox, BuddyList, ModBrowser,
  FilterList, PlayerInfo,
  ServerInfo, MPStatList, NewsBuffer, Profiler, WinScreenChatbox, ModInfoBox,
  ObjectiveStatus, StatusBox, ChatBuffer, FAKKLoadGameClass (1–5 each).
  None are in the main-menu family. Skip-the-block + warn is the right
  fallback; implement types as their menus come into scope.
- `/* … */` block comments (11 .urc + `loadingbar.txt`'s `/** **/`):
  `Script::AtComment` (code/corepp/script.cpp:285) only knows `//` and `;`.
  Main menu doesn't use them; loadsave/pr_hero do.
- Bare `end` (42 files): currently falls through to EOF, harmless unless a
  postinclude follows. Accept as `end.`.
- Case: PA is sloppy (`Fgcolor`, `Font`, `Popmenu`, `SetMaxChars`,
  `SelectedValue`); event lookup should be case-insensitive for PA mode
  (check `ValidEvent` — MoHAA data is consistent, PA isn't).

**Commands.** Existing: `pushmenu/popmenu/showmenu/hidemenu/forcemenu/
togglemenu/loadmenu/widgetcommand` (cl_ui.cpp:5406+). Missing, main-menu
critical: `showmenucvar <menu> <cvar>` (75 uses; slots `shellmenu_sub/
shellmenu_config`, in-game `gamesub/gameconfig`; `back`/`none` clear).
Semantics to pin from the binary: the hovermenu script *also* polls those
cvars (`TrackMenuChanges`) and does its own hidemenu/showmenu, so the engine
command may be little more than "set cvar" — but in-game `game_mainmenu`
has no script tracker, so engine-side hide-old/show-new is the safer
reading; script re-show is idempotent. Also missing: `setselected`,
`resetactivestates`, `swapmenu <menu> <npop>` (37, MP), `jigglemenu` (14),
`choosewelcome/choosefind/choosecreate` (MP entry), `setuiname`,
`ui_update_difficulty`, `loadshell` (2; pause-menu Exit → `map Shell_Start`
equivalent), `finishloadingscreen`. Cvars the menu reads/writes that must
exist: `ui_allowContinue`, `cl_previewBuild`, `ui_displayhero`,
`ui_hovertarget`, `ui_quitscreen`, `ui_egg`, `shellmenu_*`.

**Later-corpus properties** (not main menu, ordered by count): `setalpha`
135, `dontlinkcvar2localizedstring` 78, `fadeout` 59, `shadowtext` 32,
`text` 22, `croptext` 21, `addselection` 18 (SelectionLabel),
`linkcvardimension` 17, `wraptext` 16, `SetMaxChars` 16, list colours,
`fontdrop/fontdropcolor` 5 (only the dead fonts variant), `dmnotvisible`,
`linkcvar2`, `textpadding`. Already supported and heavily used: `linkcvar`
747, `linkstring` 522, `addpopup` 421, `playerstat` 163, `statbar*`,
`checked/unchecked_shader`, `hovercommand` 114, `mouseawaycommand` 57,
`outlinedtext`, `dontlocalize` 68. Difficulty screen's
`rendermodel/modelanim/modelscale/modeloffset/modelangles` exist in
`cl_uistd.cpp` UIFakkLabel; only `modelspin` is missing.

**Shader/image resolution.** PA shader names are extensionless
(`textures/shell/FE_Box_01`) or lie (`.tga` for a .dds file). Repo path:
`UIWindowManager::RegisterShader` → `R_FindShader` default map `name.tga` →
`R_LoadImage` (renderergl1/tr_image.c:2605) tries `.dds` **only if**
`glConfig.textureCompression` is S3TC, else .jpg/.tga. PA needs .dds tried
unconditionally (LoadDDS already exists, tr_image.c:1552, DXT1/3/5).
Same for font atlases (§4) and `sound/menu/*.wav` (pak2, plain WAV).

## 3. Localization: CSF label keys

`localization/mohpa.csf` (pak10, 983,025 B; pak6 copy is older/smaller):
Westwood CSF v3, language 0, **6,518 labels / 6,518 strings**, exactly one
string per label, 6 empty, max 816 chars. `csf.py` decodes it fully
(header `' FSC'`, `' LBL'` name + `' RTS'` UTF-16LE XOR 0xFFFF; asserts
exact EOF). Prefix census: SUBTITLE 2853, PopupFact 1068, SHELL 358 +
Shell 153, Key 258, MOHO 134, VOTING 126, TUTORIAL 76, Binding 55,
WeaponName 55, VOICECMD 52, … Menu-relevant dump (1,222 labels):
`csf-menu-labels.tsv (generated locally, not included)`.

Reference style: `title "Shell:ConfirmQuit"` → `Quit?`; the dead fonts
variant's `Shell:SinglePlayer/Multiplayer/Options/Intelligence/Quit` →
`Single Player/Multiplayer/Options/Intelligence/Quit`. Lookup is
case-insensitive in practice (SHELL:/Shell:/shell: all used). Placeholders
are `&1`…`&4` (348 strings use `&1`), newlines are real `\n` in the string.
`linkcvar` + `dontlinkcvar2localizedstring` implies cvar values are also
run through label lookup unless opted out; `dontlocalize` (68) opts a
widget's title out. Dynamic text (medals/stats/hero) is fed via cvars set
from script (`ui_medal_textbox` etc.), values presumably CSF keys too.

Contrast MoHAA: `code/sys/win_localization.cpp` `cLocalization::LoadFile`
(:251) reads `global/localization*.txt` `{ "English ref" "localized" }`
pairs; `ConvertString` (:481) exact-matches the **English string** (with
`&&&` argument splicing), called via `Sys_LV_CL_ConvertString`
(qcommon/localization.h) at every title draw (uibutton.cpp:213,
uilabel.cpp:306, uiwidget.cpp:887). PA delta: a CSF loader feeding the same
`ConvertString` entry point, keyed by label instead of English text, with
`&1` substitution; non-key titles (361 of 1,313, mostly emitter/dev and
literal labels) pass through unchanged. UTF-16 → the engine's byte strings:
only 7 strings are non-ASCII (smart quotes in subtitles), so Latin-1
folding is fine for menus; keep UTF-8 internally if the font path allows
(CharTable is Unicode-keyed, §4).

## 4. RitualFont: already supported

Text format, two layers (29 files: 13 list + 13 page + facfont/marlett/
verdanadebug single-page; Trajan family in pak5, rest pak0):

- `fonts/Arial-14.RitualFont` = `RitFontList / CodePage 8 / Chars 192 /
  Pages 1 / RitFontName { Arial-14-0 } / CharTable { {unicode page
  glyphIndex advance} ×192 }` — Unicode codepoints incl. € (8364), ™ (8482).
- `fonts/Arial-14-0.RitualFont` = `RitFont / height 16 / aspect 2 /
  indirections {256 ints, -1 = unused} / locations {256 × {x y w h} px}`.
- Atlas: `gfx/fonts/Arial-14-0.dds` (256×128 DXT3; aspect 2 because
  locations are in 256-space). Trajan-18: 256×256 DXT5, aspect 1.

Repo: `code/renderergl1/tr_font.cpp` `R_LoadFont` (:668) parses RitFontList/
CharTable, `R_LoadFont_sgl` (:493) indirections/locations/height/aspect,
`R_LoadFontShader` (:882) registers `gfx/fonts/<pagename>` — **identical
format and paths**; uilib `UIFont` (uifont.cpp:297) loads by the .urc
`font "Arial-14"` name. Rendering PA menu text therefore needs only:
(a) .dds atlas fallback as in §2, (b) `fonts/ArialShadow-14-0.RitualFont`
is misplaced in `gfx/fonts/` (its list file points at it; loader looks in
`fonts/`) — one-path fallback or FS alias, (c) CodePage 8 is not a DBCS
page, so `DBCSIsLeadByte` stays off and CharTable Unicode lookup does the
work — but `R_DrawString` feeds it bytes, so CSF strings must arrive as
Latin-1/UTF-8-decoded-to-codepoints consistently. Font usage in corpus:
Arial-12/16/10/14/20, facfont-20 (HUD), BookAntiqua-20, Trajan-14/16/18
(MP/shell accents), Verdana-12. Main menu proper uses none; quit/difficulty
use Arial-14/16. `fontdrop "typewriter14_glow"` (dead variant only) has no
repo equivalent — ignore unless that variant is ever wanted.

## 5. Background: 3D shell scene + 2D art

Both. The 2D layer (§1) is panels/logo/buttons over a live map:
`maps/shell_start` (pak0; 5 shell maps total, one per mission act).
Not a beach: a **tent interior** — player origin set "inside tent"
(`shell_global.scr`), NPCs Willy (on cot reading magazine, `laydownreadingcycle`),
Jimmy (writing letter), Frank (situp cycle), MP1/MP2 (playing cards, randomized
idle/reaction anim loops), coffee-steam FX, radio playlist
(`shell_radio_playlist.scr`), random planes overhead, ambient
`Shell_PEARL_AMB.mp3` via `music/shell_start.mus`, postfx colour grade
(`shell_START_postfx.scr`: mode 7, cc_mul 0.63/0.548/0.548).

Camera: BSP entities `func_shellcamera $shell_camera` + named positions
`singleplayer_cam_pos_0/1`, `multiplayer_cam_pos_0`, `options_cam_pos_0`,
`intelligence_cam_pos_0`, `quit_cam_pos_0`, `camera_idle_pos`, hero positions,
each with a `lookat_*` target. Menu clicks set `ui_hovertarget`;
`0_1_shell_hovermenu.scr` polls it (30-frame hover timer, 500-frame idle →
`camera_idle_pos`), `0_1_shell_camera.scr` `smoothflytoentity` + `cameraidle`
sway. `Shell_Start.scr::shell_run` fades in 3.5 s, spawns NPCs, deletes the
cut jeep-ride objects, calls `InitializeGlobalShellState` (drawhud 0,
`cv_shell_running 1`, hover init, pushmenu). So a faithful menu needs the
script VM + shell scripts + Granny NPCs eventually; a first milestone can
render the 2D menu over a static shell_start frame/black and add camera
targets as the map renderer lands. Note `cv_shell_running`, `drawhud`,
`cuecamera`, `smoothflytoentity`, `cameraidle` are engine/script surface
beyond uilib.

## 6. Delta list, ordered by necessity (main menu parse + draw + click)

1. **FS**: .rez (MOPA) reader in the engine FS, highest-pak-wins,
   case-insensitive; `.dds` tried for extensionless/`.tga` shader names
   regardless of S3TC setting. (Unblocks everything; art is pak4/pak6 DDS.)
2. **`virtualdim` event + per-widget virtual scaling** (container stays
   640×480). Without it the menu is 1.6× too big and submenus misplace.
3. **Parser hardening**: consume args of unknown properties; skip unknown
   resource blocks instead of aborting the file; `/* */` comments; bare
   `end`; case-insensitive property names.
4. **`selectedshader` + `setselected`/`resetactivestates`** and
   **`fghighlightcolor`** (hover/selected title colour).
5. **`disabledcvar`** (inverse `enabledcvar`); create the shell cvars
   (`ui_allowContinue` etc.) with sane defaults.
6. **`showmenucvar`** command (slot hide/show + cvar set, `back`/`none`
   clear) — pin exact semantics against hovermenu script polling.
   `choosewelcome`/`setuiname` can stub to the MP welcome menu initially.
7. **`borderstyle RAISED/OUTLINE_IN`** mapping (visual check vs stock).
8. **CSF loader** behind `Sys_LV_CL_ConvertString` (label-keyed, `&1`
   args) — needed for quit/difficulty/options text, not the root menu.
9. **Font atlas DDS** (§4a/b) — same change as 1, listed for the text menus.
10. **Shell scene**: load `shell_start`, run shell scripts, camera hover
    targets; `loadshell` command. Largest item, separable from 1–9.
11. Later corpus: `visiblecvar`, `setalpha`, `fadeout`, `shadowtext`,
    `inactiveshader`, SelectionLabel/RadioButton/LabelWordWrap and the
    MP/HUD widget tail, `swapmenu`, `jigglemenu`.

Open questions: exact `showmenucvar`/`setselected` semantics and
selected-vs-hover draw precedence (binary or stock capture); RAISED border
look; whether `fghighlightcolor` tints image buttons or only text;
`ui_allowContinue` producer (save-game scan) and `choosewelcome` flow.
