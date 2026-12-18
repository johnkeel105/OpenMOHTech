/*
===========================================================================
Copyright (C) 2015 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include "ui_local.h"
#include "../script/scriptexception.h"

#include <initializer_list>
#include <utility>

Event EV_Layout_Menu
(
    "menu",
    EV_DEFAULT,
    "sffsF",
    "name width height direction motion_time",
    "Sets up the layout of the menu."
);

CLASS_DECLARATION(Listener, UILayout, NULL) {
    {&EV_Layout_Menu, &UILayout::CreateWidgetContainer},
    {NULL,            NULL                            }
};

UILayout::UILayout()
{
    BogusFunction();
    m_script   = NULL;
    m_filename = NULL;
}

UILayout::UILayout(const char *filename)
{
    BogusFunction();
    m_script   = NULL;
    m_filename = filename;

    if (filename) {
        Load(filename, true);
    }
}

void UILayout::BogusFunction(void) {}

void UILayout::CreateWidgetContainer(Event *ev)
{
    str   name;
    str   direction;
    float w, h;

    name = ev->GetString(1);

    if (!name.length()) {
        return;
    }

    w         = ev->GetFloat(2);
    h         = ev->GetFloat(3);
    direction = ev->GetString(4);

    m_currentcontainer = new UIWidgetContainer;
    m_currentcontainer->setName(name);

    if (!stricmp(direction, "from_bottom")) {
        m_currentcontainer->setDirection(D_FROM_BOTTOM);
    } else if (!stricmp(direction, "from_top")) {
        m_currentcontainer->setDirection(D_FROM_TOP);
    } else if (!stricmp(direction, "from_left")) {
        m_currentcontainer->setDirection(D_FROM_LEFT);
    } else if (!stricmp(direction, "from_right")) {
        m_currentcontainer->setDirection(D_FROM_RIGHT);
    } else {
        m_currentcontainer->setDirection(D_NONE);
    }

    if (ev->NumArgs() > 4) {
        m_currentcontainer->setMotionTime(ev->GetFloat(5));
    }

    m_currentcontainer->setAlwaysOnBottom(true);
    m_currentcontainer->InitFrame(NULL, 0, 0, w, h);
    m_currentcontainer->m_layout = this;
    m_currentwidget              = m_currentcontainer;
}

void UILayout::ProcessCommands(bool bFullLoad)
{
    const char *token;
    Event      *ev;
    UIWidget   *widget;
    str         postinclude;

    try {
        while (m_script->TokenAvailable(true)) {
            token = m_script->GetToken(true);

            if (!strcmp(token, "end.")) {
                break;
            } else if (!strcmp(token, "include")) {
                if (m_script->TokenAvailable(false)) {
                    m_scriptstack.Push(m_script);
                    Load(m_script->GetToken(false), bFullLoad);
                    m_script = m_scriptstack.Pop();
                }
            } else if (!strcmp(token, "postinclude")) {
                if (m_script->TokenAvailable(false)) {
                    token       = m_script->GetToken(false);
                    postinclude = token;
                }
            } else if (!strcmp(token, "resource")) {
                ClassDef   *cls;
                str         cl;
                const char *newname;

                token = m_script->GetToken(true);

                // find the class resource
                newname = uii.Client_TranslateWidgetName(token);
                if (!newname) {
                    newname = token;
                }

                cl = "UI";
                cl += newname;
                cls = getClass(cl);
                if (!cls) {
                    // Pacific Assault .urc files use widget classes this
                    // codebase does not have (PasswordField, ModInfoBox...).
                    // Skip the one widget block and keep loading the menu
                    // instead of abandoning the whole file.
                    Com_Printf("UI: skipping unknown resource type '%s'\n", token);
                    int depth = 0;
                    while (m_script->TokenAvailable(true)) {
                        const char *skip = m_script->GetToken(true);
                        if (!strcmp(skip, "{")) {
                            depth++;
                        } else if (!strcmp(skip, "}")) {
                            depth--;
                            if (depth <= 0) {
                                break;
                            }
                        } else if (depth == 0 && !strcmp(skip, "end.")) {
                            break;
                        }
                    }
                    continue;
                }

                widget = (UIWidget *)cls->newInstance();

                token = m_script->GetToken(true);
                if (*token == '{') {
                    widget->InitFrame(m_currentcontainer, 0, 0, 128, 64, -1, "verdana-12");

                    if (m_currentcontainer->m_bVirtual) {
                        ev = new Event(EV_Layout_VirtualRes);
                        ev->AddInteger(1);
                        widget->ProcessEvent(ev);
                    }

                    token = m_script->GetToken(true);
                    while (1) {
                        if (!strcmp(token, "}")) {
                            break;
                        }

                        if (widget->ValidEvent(token)) {
                            ev = new Event(token);

                            while (m_script->TokenAvailable(false)) {
                                token = m_script->GetToken(false);
                                ev->AddToken(token);
                            }

                            widget->ProcessEvent(ev);
                        }

                        if (!m_script->TokenAvailable(true)) {
                            break;
                        }

                        token = m_script->GetToken(true);
                    }
                }
            } else {
                if (ValidEvent(token)) {
                    ev = new Event(token);

                    while (m_script->TokenAvailable(false)) {
                        token = m_script->GetToken(false);
                        ev->AddToken(token);
                    }

                    ProcessEvent(ev);
                } else if (m_currentwidget && m_currentwidget->ValidEvent(token)) {
                    ev = new Event(token);

                    while (m_script->TokenAvailable(false)) {
                        token = m_script->GetToken(false);
                        ev->AddToken(token);
                    }

                    m_currentwidget->ProcessEvent(ev);
                }
            }
        }
    } catch (ScriptException& exc) {
        uii.Sys_Printf("UI EXCEPTION : %s\n", exc.string.c_str());
    }

    // process post-includes
    if (postinclude.length()) {
        m_scriptstack.Push(m_script);
        Load(postinclude, bFullLoad);
        m_script = m_scriptstack.Pop();
    }

    // Pacific Assault config absorption: the retail Settings panel
    // (options_settings.inc, rows end at y=337) has no menu-models
    // toggle -- that is ours, a user-facing performance option
    // (r_pa_bodies, archived; applies at PA world bake). Inject
    // one row below Invert Mouse Flight instead of shipping a
    // modified copy of the retail .inc.
    // Server List page (user decision 2026-12-14): IP Connect field
    // + Connect button injected at the top, above the server list,
    // instead of shipping a modified retail .urc. The GameSpy logo
    // and Filter Set row are hidden in cl_pa_mp.cpp on show.
    if (m_currentcontainer
        && (!stricmp(m_currentcontainer->getName(), "mp_findgame_vet")
            || !stricmp(m_currentcontainer->getName(),
                        "mp_findgame_vet_expanded"))) {
        static UIWidgetContainer *injectedFor[2] = {NULL, NULL};
        int slot = !stricmp(m_currentcontainer->getName(),
                            "mp_findgame_vet_expanded") ? 1 : 0;
        if (injectedFor[slot] != m_currentcontainer) {
            injectedFor[slot] = m_currentcontainer;
            auto makeWidget = [this](const char *clsName) -> UIWidget * {
                ClassDef *cls = getClass(clsName);
                if (!cls) {
                    return NULL;
                }
                UIWidget *widget = (UIWidget *)cls->newInstance();
                widget->InitFrame(m_currentcontainer, 0, 0, 128, 64, -1,
                                  "verdana-12");
                if (m_currentcontainer->m_bVirtual) {
                    Event *ev = new Event(EV_Layout_VirtualRes);
                    ev->AddInteger(1);
                    widget->ProcessEvent(ev);
                }
                return widget;
            };
            auto send = [](UIWidget *widget, const char *name,
                           std::initializer_list<const char *> args) {
                if (!widget || !widget->ValidEvent(name)) {
                    return;
                }
                Event *ev = new Event(name);
                for (const char *arg : args) {
                    ev->AddToken(arg);
                }
                widget->ProcessEvent(ev);
            };

            UIWidget *field = makeWidget("UIField");
            send(field, "name", {"pa_ip_field"});
            send(field, "rect", {"129", "122", "281", "20"});
            send(field, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
            send(field, "bgcolor", {"0.00", "0.00", "0.00", "0.00"});
            send(field, "borderstyle", {"NONE"});
            send(field, "shader", {"textures/shell/box_160_16"});
            send(field, "font", {"Arial-12"});
            send(field, "linkcvar", {"ia_ip"});

            UIWidget *button = makeWidget("UIButton");
            send(button, "name", {"pa_ip_connect"});
            send(button, "title", {"Connect"});
            send(button, "rect", {"420", "122", "96", "20"});
            send(button, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
            send(button, "bgcolor", {"0.00", "0.00", "0.00", "0.00"});
            send(button, "borderstyle", {"NONE"});
            send(button, "shader", {"textures/shell/box_160_16"});
            send(button, "hovershader", {"textures/shell/box_160_16"});
            send(button, "hoversound", {"sound/menu/scroll.wav"});
            send(button, "clicksound", {"sound/menu/apply.wav"});
            send(button, "font", {"Arial-12"});
            send(button, "textalign", {"centerx"});
            send(button, "stuffcommand", {"pa_ip_connect"});
            Com_Printf("UI: injected IP Connect field into %s\n",
                       m_currentcontainer->getName());
        }
    }
    if (m_currentcontainer
        && !stricmp(m_currentcontainer->getName(),
                    "shell_mainmenu_option_settings")) {
        static UIWidgetContainer *injectedFor = NULL;
        if (injectedFor != m_currentcontainer) {
            injectedFor = m_currentcontainer;
            auto makeWidget = [this](const char *clsName) -> UIWidget * {
                ClassDef *cls = getClass(clsName);
                if (!cls) {
                    return NULL;
                }
                UIWidget *widget = (UIWidget *)cls->newInstance();
                widget->InitFrame(m_currentcontainer, 0, 0, 128, 64, -1,
                                  "verdana-12");
                if (m_currentcontainer->m_bVirtual) {
                    Event *ev = new Event(EV_Layout_VirtualRes);
                    ev->AddInteger(1);
                    widget->ProcessEvent(ev);
                }
                return widget;
            };
            auto send = [](UIWidget *widget, const char *name,
                           std::initializer_list<const char *> args) {
                if (!widget || !widget->ValidEvent(name)) {
                    return;
                }
                Event *ev = new Event(name);
                for (const char *arg : args) {
                    ev->AddToken(arg);
                }
                widget->ProcessEvent(ev);
            };

            // Align the retail grey arrow bars with their rows: bars
            // are authored in 1024x768 (y 156, pitch 54) while text/
            // boxes are 640x480 (y 100, pitch ~34), and both now
            // render at the inherited 1024 scale, leaving every row
            // sitting above its band. Centre each bar (h 34) on its
            // text row (h 16): bar y = text y - 9.
            {
                static const struct {
                    const char *bar;
                    const char *y;
                } bars[] = {
                    {"SquadCommandsBar", "91"},   {"PlayerBleedingBar", "125"},
                    {"AimToggleBar", "158"},       {"CrosshairBar", "193"},
                    {"AlliedIconBar", "226"},      {"HudBar", "260"},
                    {"InvertMouseBar", "294"},     {"InvertMouseFlightBar", "328"},
                };
                for (const auto& b : bars) {
                    UIWidget *bar = m_currentcontainer->FindWidget(b.bar);
                    send(bar, "rect", {"43", b.y, "584", "34"});
                }
            }

            // Injected On/Off rows below the retail rows (33 virtual
            // px pitch), each with its own grey arrow bar centred on
            // the row like the retail ones above.
            auto addRow = [&](const char *name, const char *title,
                              const char *y, const char *cvar,
                              const char *sel0 = "Shell:Off",
                              const char *sel1 = "Shell:On") {
                UIWidget *bar = makeWidget("UILabel");
                send(bar, "name", {va("%sBar", name)});
                send(bar, "rect", {"43", va("%d", atoi(y) - 9), "584", "34"});
                send(bar, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(bar, "bgcolor", {"0.50", "0.50", "0.50", "0.00"});
                send(bar, "borderstyle", {"NONE"});
                send(bar, "shader", {"textures/shell/text_backup_off"});
                send(bar, "hovershader", {"textures/shell/text_backup_over"});

                UIWidget *label = makeWidget("UILabel");
                send(label, "name", {va("%sText", name)});
                send(label, "title", {title});
                send(label, "rect", {"45", y, "160", "16"});
                send(label, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(label, "bgcolor", {"1.00", "1.00", "1.00", "0.00"});
                send(label, "borderstyle", {"NONE"});
                send(label, "font", {"Arial-12"});
                send(label, "textalign", {"left"});

                UIWidget *box = makeWidget("UISelectionLabel");
                send(box, "name", {va("%sBox", name)});
                send(box, "rect", {"262", y, "118", "15"});
                send(box, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(box, "bgcolor", {"0.50", "0.50", "0.50", "0.00"});
                send(box, "borderstyle", {"NONE"});
                send(box, "shader", {"textures/shell/text_box_off"});
                send(box, "hovershader", {"textures/shell/text_box_sel"});
                send(box, "hoversound", {"sound/menu/scroll.wav"});
                send(box, "clicksound", {"sound/menu/apply.wav"});
                send(box, "font", {"Arial-12"});
                send(box, "selectioncvar", {cvar});
                send(box, "addselection", {sel0, "0"});
                send(box, "addselection", {sel1, "1"});
            };
            addRow("MenuModels", "Menu Models", "371", "r_pa_bodies");
            // Console: ui_console, default On (cl_ui.cpp); Off hides
            // the tilde console (MP chat unaffected).
            addRow("Console", "Console", "404", "ui_console");
            // Compass corner (John, 2026-12-17): retail is fixed
            // top-left; ui_compass_position 1 moves it top-right,
            // applied live (cl_ui.cpp) and archived.
            addRow("CompassPos", "Compass Position", "437",
                   "ui_compass_position", "Top-Left", "Top-Right");
            Com_Printf("UI: injected Menu Models (r_pa_bodies) + "
                       "Console (ui_console) + Compass Position "
                       "(ui_compass_position) rows into "
                       "shell_mainmenu_option_settings, grey bars "
                       "aligned to rows\n");
        }
    }
    // Controls page (user: "totally broken", 2026-12-14): same
    // mixed-coordinate authoring as Settings -- grey bars in
    // 1024x768 (y 156/210/264), text/boxes/bindlist in 640x480
    // (y 100/134/168, bindlist 30,212,355,176) -- but everything
    // renders at the inherited 1024 scale, so rows sat above their
    // bars and the bind list was a narrow strip in the top half of
    // the panel with the bottom half empty. Centre bars on rows
    // (bar y = text y - 9, as Settings) and stretch the bind list
    // to the bar width and down to the Default button; its columns
    // stretch to the frame in UIFakkBindList. Retail .inc untouched.
    if (m_currentcontainer
        && !stricmp(m_currentcontainer->getName(),
                    "shell_mainmenu_option_control")) {
        static UIWidgetContainer *injectedFor = NULL;
        if (injectedFor != m_currentcontainer) {
            injectedFor = m_currentcontainer;
            auto sendRect = [](UIWidget *widget, const char *x, const char *y,
                               const char *w, const char *h) {
                if (!widget || !widget->ValidEvent("rect")) {
                    return;
                }
                Event *ev = new Event("rect");
                ev->AddToken(x);
                ev->AddToken(y);
                ev->AddToken(w);
                ev->AddToken(h);
                widget->ProcessEvent(ev);
            };
            sendRect(m_currentcontainer->FindWidget("SmoothMouseBar"),
                     "43", "91", "584", "34");
            sendRect(m_currentcontainer->FindWidget("MouseSensitivityBar"),
                     "43", "125", "584", "34");
            sendRect(m_currentcontainer->FindWidget("AlwaysRunBar"),
                     "43", "159", "584", "34");
            // Height 448 = header + 27 rows at the authored 16px
            // row height exactly; 458 left a clipped 28th row
            // spilling over the Default strip.
            sendRect(m_currentcontainer->FindWidget("bindlist"),
                     "43", "202", "584", "448");
            Com_Printf("UI: Controls page bars aligned, bindlist "
                       "stretched to panel\n");
        }
    }
    // Separate Video settings (user, 2026-12-14): retail Video
    // panel (options_video.inc) only has gamma/brightness/
    // contrast/subtitles; the display options lived in
    // mohpa_setup.exe / launcher flags. Inject them into the
    // empty arrow bands below Subtitles (y=371, 33px pitch),
    // retail .inc untouched. All bind archived engine cvars;
    // most are CVAR_LATCH, so the Apply button vid_restarts.
    // Resolution binds r_mode (modern modes 12-17 in tr_init.c;
    // -1 = launcher/custom size). VSync binds the PA name
    // r_vsync, translated to r_swapInterval at renderer init.
    if (m_currentcontainer
        && !stricmp(m_currentcontainer->getName(),
                    "shell_mainmenu_option_video")) {
        static UIWidgetContainer *injectedFor = NULL;
        if (injectedFor != m_currentcontainer) {
            injectedFor = m_currentcontainer;
            auto makeWidget = [this](const char *clsName) -> UIWidget * {
                ClassDef *cls = getClass(clsName);
                if (!cls) {
                    return NULL;
                }
                UIWidget *widget = (UIWidget *)cls->newInstance();
                widget->InitFrame(m_currentcontainer, 0, 0, 128, 64, -1,
                                  "verdana-12");
                if (m_currentcontainer->m_bVirtual) {
                    Event *ev = new Event(EV_Layout_VirtualRes);
                    ev->AddInteger(1);
                    widget->ProcessEvent(ev);
                }
                return widget;
            };
            auto send = [](UIWidget *widget, const char *name,
                           std::initializer_list<const char *> args) {
                if (!widget || !widget->ValidEvent(name)) {
                    return;
                }
                Event *ev = new Event(name);
                for (const char *arg : args) {
                    ev->AddToken(arg);
                }
                widget->ProcessEvent(ev);
            };
            // Spacing (user, 2026-12-15): Resolution and below stay
            // exactly where they are; the whole upper block --
            // calibration instructions, greyscale bar, and the
            // gamma/brightness/contrast/subtitles rows -- moves up
            // with even spacing. Retail authoring mixes scales:
            // calibration_box and the grey bars are 1024x768
            // (box y 173 h 217, bars y 426+ pitch 54) while text/
            // sliders are 640x480 (instructions y 120-182, rows
            // y 270+ pitch 33), and everything renders at one
            // scale, so the box sat low with its greyscale strip
            // (bottom ~20% of the FE_Box_03_Calibration texture)
            // overlapping the Subtitles row, the instruction
            // labels (w 100) clipped their text, and a huge empty
            // box separated the instructions from Gamma. Now:
            // instructions compact at the top of the panel and
            // widened so the full text shows, the box shrunk to
            // h 96 so its strip lands at y ~182-201 just above
            // Gamma, and the four rows at an even 33px pitch
            // (220/253/286/319) with each grey bar re-centred on
            // its row (bar y = text y - 9, as Settings). Retail
            // .inc untouched. The instruction labels all share
            // the name "PopupText", so they are matched by title;
            // the "Monitor Calibration" title stays in the header.
            {
                static const struct {
                    const char *name;
                    const char *x;
                    const char *y;
                    const char *w;
                    const char *h;
                } upper[] = {
                    {"calibration_box", "43", "108", "584", "96"},
                    {"GammaBar", "43", "211", "584", "34"},
                    {"GammaText", "45", "220", "100", "16"},
                    {"GammaSlider", "273", "219", "100", "15"},
                    {"BrightnessBar", "43", "244", "584", "34"},
                    {"BrightnessBarText", "45", "253", "100", "16"},
                    {"BrightnessSlider", "273", "253", "100", "15"},
                    {"ContrastBar", "43", "277", "584", "34"},
                    {"ContrastText", "45", "286", "100", "16"},
                    {"ContrastSlider", "273", "287", "100", "15"},
                    {"SubtitlesBar", "43", "310", "584", "34"},
                    {"SubtitlesText", "45", "319", "100", "16"},
                    {"SubtitlesBox", "262", "319", "118", "15"},
                };
                for (const auto &u : upper) {
                    send(m_currentcontainer->FindWidget(u.name), "rect",
                         {u.x, u.y, u.w, u.h});
                }
                static const struct {
                    const char *title;
                    const char *x;
                    const char *y;
                    const char *w;
                } instructions[] = {
                    {"Shell:AdjustGamma1", "45", "115", "560"},
                    {"Shell:AdjustGamma2", "60", "129", "545"},
                    {"Shell:AdjustBrightness", "45", "145", "560"},
                    {"Shell:AdjustContrast", "45", "161", "560"},
                };
                for (UIWidget *wid = m_currentcontainer->getFirstChild();
                     wid; wid = wid->getNextSibling()) {
                    if (stricmp(wid->getName(), "PopupText")) {
                        continue;
                    }
                    for (const auto &ins : instructions) {
                        if (!stricmp(wid->getTitle(), ins.title)) {
                            send(wid, "rect",
                                 {ins.x, ins.y, ins.w, "16"});
                        }
                    }
                }
            }
            auto addRow = [&](const char *name, const char *title,
                              const char *y, const char *cvar,
                              std::initializer_list<
                                  std::pair<const char *, const char *>>
                                  selections) {
                // Own grey arrow bar centred on the row (the retail
                // bars that used to band these rows moved up with
                // gamma..subtitles above).
                UIWidget *bar = makeWidget("UILabel");
                send(bar, "name", {va("%sBar", name)});
                send(bar, "rect", {"43", va("%d", atoi(y) - 9), "584", "34"});
                send(bar, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(bar, "bgcolor", {"0.50", "0.50", "0.50", "0.00"});
                send(bar, "borderstyle", {"NONE"});
                send(bar, "shader", {"textures/shell/text_backup_off"});
                send(bar, "hovershader", {"textures/shell/text_backup_over"});

                UIWidget *label = makeWidget("UILabel");
                send(label, "name", {va("%sText", name)});
                send(label, "title", {title});
                send(label, "rect", {"45", y, "190", "16"});
                send(label, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(label, "bgcolor", {"1.00", "1.00", "1.00", "0.00"});
                send(label, "borderstyle", {"NONE"});
                send(label, "font", {"Arial-12"});
                send(label, "textalign", {"left"});

                UIWidget *box = makeWidget("UISelectionLabel");
                send(box, "name", {va("%sBox", name)});
                send(box, "rect", {"262", y, "118", "15"});
                send(box, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
                send(box, "bgcolor", {"0.50", "0.50", "0.50", "0.00"});
                send(box, "borderstyle", {"NONE"});
                send(box, "shader", {"textures/shell/text_box_off"});
                send(box, "hovershader", {"textures/shell/text_box_sel"});
                send(box, "hoversound", {"sound/menu/scroll.wav"});
                send(box, "clicksound", {"sound/menu/apply.wav"});
                send(box, "font", {"Arial-12"});
                send(box, "selectioncvar", {cvar});
                for (auto &sel : selections) {
                    send(box, "addselection", {sel.first, sel.second});
                }
            };
            addRow("Resolution", "Resolution", "404", "r_mode",
                   {{"Custom", "-1"},
                    {"1024 x 768", "6"},
                    {"1280 x 720", "12"},
                    {"1366 x 768", "13"},
                    {"1600 x 900", "14"},
                    {"1920 x 1080", "15"},
                    {"2560 x 1440", "16"},
                    {"3840 x 2160", "17"}});
            addRow("Fullscreen", "Fullscreen", "437", "r_fullscreen",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});
            addRow("MSAA", "Anti-Aliasing (MSAA)", "470",
                   "r_ext_multisample",
                   {{"Off", "0"}, {"2x", "2"}, {"4x", "4"}, {"8x", "8"}});
            addRow("TextureQuality", "Texture Quality", "503", "r_picmip",
                   {{"High", "0"}, {"Medium", "1"}, {"Low", "2"}});
            addRow("Anisotropy", "Anisotropic Filtering", "536",
                   "r_ext_max_anisotropy",
                   {{"Off", "1"},
                    {"2x", "2"},
                    {"4x", "4"},
                    {"8x", "8"},
                    {"16x", "16"}});
            addRow("VSync", "VSync", "569", "r_vsync",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});
            // Show FPS moved here from Settings (cg_drawFPS,
            // default On in cl_main.cpp; applies immediately).
            addRow("ShowFPS", "Show FPS", "602", "cg_drawFPS",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});

            UIWidget *apply = makeWidget("UIButton");
            send(apply, "name", {"pa_video_apply"});
            send(apply, "title", {"Apply"});
            send(apply, "rect", {"45", "635", "118", "32"});
            send(apply, "fgcolor", {"1.00", "1.00", "1.00", "1.00"});
            send(apply, "bgcolor", {"0.00", "0.00", "0.00", "0.00"});
            send(apply, "borderstyle", {"NONE"});
            send(apply, "shader", {"textures/shell/text_box_off"});
            send(apply, "hovershader", {"textures/shell/text_box_sel"});
            send(apply, "hoversound", {"sound/menu/scroll.wav"});
            send(apply, "clicksound", {"sound/menu/apply.wav"});
            send(apply, "font", {"Arial-12"});
            send(apply, "textalign", {"centerx"});
            send(apply, "stuffcommand", {"vid_restart"});
            Com_Printf("UI: injected Video rows (resolution/"
                       "fullscreen/MSAA/texture/anisotropy/VSync/"
                       "Show FPS + Apply) into "
                       "shell_mainmenu_option_video\n");
        }
    }
}

void UILayout::Load(const char *filename, bool bFullLoad)
{
    m_bLoaded = true;

    // Pacific Assault .urc files include .inc files that live in a
    // different pak than the includer (e.g. pak9 menus include
    // ui/mp_background.inc from pak5). A missing include must not
    // drop the client: warn and skip it, like unknown widgets.
    if (FS_ReadFileEx(filename, NULL, qtrue) == -1) {
        Com_Printf("UI: skipping missing layout file '%s'\n", filename);
        m_bLoaded = bFullLoad;
        return;
    }

    m_script = new Script;
    m_script->LoadFile(filename);

    ProcessCommands(bFullLoad);

    m_bLoaded = bFullLoad;

    delete m_script;
    m_script = NULL;
}

int UILayout::ForceLoad(void)
{
    if (m_bLoaded) {
        return 0;
    }

    Load(m_filename, true);

    return true;
}
