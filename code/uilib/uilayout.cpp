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
                if (*token != '{') {
                    // Empty resource block with no body (retail PA
                    // mp_create_wizard_4_teamdm.urc has three bare
                    // "resource Label" lines): the token just read
                    // is the next resource's keyword. Eating it
                    // desynced every following widget in the menu
                    // (blocks applied to the previous widget), so
                    // the TDM wizard page rendered off-screen /
                    // unreadable. Put it back and drop the widget.
                    m_script->UnGetToken();
                    delete widget;
                    continue;
                }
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

            // Retail bars need no repositioning: bars are authored
            // in 1024x768 (virtualdim, y 156, pitch 54) and text/
            // boxes in 640x480 (y 100, pitch ~34), and with PA
            // widgets keeping their own authored scale
            // (SetVirtualScale) the two land on the same physical
            // row. Injected rows follow the same mixed authoring:
            // label/box in 640x480, bar virtualdim 1024x768 at
            // bar y = text y * 1.6 - 4 (retail: 100 -> 156,
            // 337 -> 534).
            //
            // Three injected rows at the retail 33px pitch run to
            // y 437+16, past the retail Default button (virtualdim
            // rect 472,675, i.e. 422 in 640 terms), so Default
            // drops to the panel foot (733/1.6 = 458, ends 478).
            send(m_currentcontainer->FindWidget("DefaultConfig"), "rect",
                 {"472", "733", "172", "32"});

            // Injected On/Off rows below the retail rows (33px
            // pitch in 640 terms), each with its own grey arrow
            // bar centred on the row like the retail ones above.
            auto addRow = [&](const char *name, const char *title,
                              const char *y, const char *cvar,
                              const char *sel0 = "Shell:Off",
                              const char *sel1 = "Shell:On") {
                UIWidget *bar = makeWidget("UILabel");
                send(bar, "name", {va("%sBar", name)});
                send(bar, "virtualdim", {"1024", "768"});
                send(bar, "rect",
                     {"43", va("%d", (int)(atoi(y) * 1.6f - 4.0f + 0.5f)), "584", "34"});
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
                       "shell_mainmenu_option_settings\n");
        }
    }
    // Controls page: same mixed-coordinate authoring as Settings
    // -- grey bars in 1024x768 (y 156/210/264), text/boxes/
    // bindlist in 640x480 (y 100/134/168, bindlist 30,212,355,176)
    // -- and with PA widgets keeping their own authored scale the
    // retail rows sit on their bars untouched. Only the bind
    // list is stretched (in 640 terms): to the bars' physical
    // width (43..627 at 1024 scale = 27..392 at 640) and from
    // below Always Run (ends 184) down to the Default button
    // (422 in 640 terms); its columns stretch to the frame in
    // UIFakkBindList. Retail .inc untouched.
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
            // Height 224 = header + 13 rows at the authored 16px
            // row height exactly, so no clipped row spills over
            // the Default strip; the rest scroll.
            sendRect(m_currentcontainer->FindWidget("bindlist"),
                     "27", "192", "365", "224");
            Com_Printf("UI: Controls page bindlist stretched to "
                       "panel\n");
        }
    }
    // Separate Video settings (user, 2026-12-14): retail Video
    // panel (options_video.inc) only has gamma/brightness/
    // contrast/subtitles; the display options lived in
    // mohpa_setup.exe / launcher flags. Inject them below
    // Subtitles, compacting the panel to fit (below), retail
    // .inc untouched. All bind archived engine cvars;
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
            // Layout in true authored terms (640x480 text/boxes,
            // 1024x768 virtualdim bars/box; PA widgets keep their
            // own scale, SetVirtualScale): the retail panel ends
            // at Subtitles y 371 with Default at 422, leaving no
            // room for seven injected rows below at the retail
            // 33px pitch, so the whole panel compacts to a 23px
            // row pitch -- instructions at the top, calibration
            // box shrunk (greyscale strip is the bottom ~20% of
            // its texture, landing at y ~184-192), eleven rows
            // 200..430, Apply/Default on the panel foot. Bars sit
            // at bar y = text y * 1.6 - 4 like retail. Retail
            // .inc untouched. The instruction labels all share
            // the name "PopupText", so they are matched by title;
            // the "Monitor Calibration" title stays at y 85.
            {
                static const struct {
                    const char *name;
                    const char *x;
                    const char *y;
                    const char *w;
                    const char *h;
                } upper[] = {
                    {"calibration_box", "43", "256", "584", "64"},
                    {"GammaBar", "43", "316", "584", "34"},
                    {"GammaText", "45", "200", "160", "16"},
                    {"GammaSlider", "273", "200", "100", "15"},
                    {"BrightnessBar", "43", "353", "584", "34"},
                    {"BrightnessBarText", "45", "223", "160", "16"},
                    {"BrightnessSlider", "273", "223", "100", "15"},
                    {"ContrastBar", "43", "390", "584", "34"},
                    {"ContrastText", "45", "246", "160", "16"},
                    {"ContrastSlider", "273", "246", "100", "15"},
                    {"SubtitlesBar", "43", "426", "584", "34"},
                    {"SubtitlesText", "45", "269", "160", "16"},
                    {"SubtitlesBox", "262", "269", "118", "15"},
                    {"DefaultConfig", "472", "723", "172", "32"},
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
                    {"Shell:AdjustGamma1", "45", "100", "345"},
                    {"Shell:AdjustGamma2", "60", "113", "330"},
                    {"Shell:AdjustBrightness", "45", "126", "345"},
                    {"Shell:AdjustContrast", "45", "139", "345"},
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
                // Own grey arrow bar centred on the row, authored
                // like the retail bars (virtualdim 1024x768).
                UIWidget *bar = makeWidget("UILabel");
                send(bar, "name", {va("%sBar", name)});
                send(bar, "virtualdim", {"1024", "768"});
                send(bar, "rect",
                     {"43", va("%d", (int)(atoi(y) * 1.6f - 4.0f + 0.5f)), "584", "34"});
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
            addRow("Resolution", "Resolution", "292", "r_mode",
                   {{"Custom", "-1"},
                    {"1024 x 768", "6"},
                    {"1280 x 720", "12"},
                    {"1366 x 768", "13"},
                    {"1600 x 900", "14"},
                    {"1920 x 1080", "15"},
                    {"2560 x 1440", "16"},
                    {"3840 x 2160", "17"}});
            addRow("Fullscreen", "Fullscreen", "315", "r_fullscreen",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});
            addRow("MSAA", "Anti-Aliasing (MSAA)", "338",
                   "r_ext_multisample",
                   {{"Off", "0"}, {"2x", "2"}, {"4x", "4"}, {"8x", "8"}});
            addRow("TextureQuality", "Texture Quality", "361", "r_picmip",
                   {{"High", "0"}, {"Medium", "1"}, {"Low", "2"}});
            addRow("Anisotropy", "Anisotropic Filtering", "384",
                   "r_ext_max_anisotropy",
                   {{"Off", "1"},
                    {"2x", "2"},
                    {"4x", "4"},
                    {"8x", "8"},
                    {"16x", "16"}});
            addRow("VSync", "VSync", "407", "r_vsync",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});
            // Show FPS moved here from Settings (cg_drawFPS,
            // default On in cl_main.cpp; applies immediately).
            addRow("ShowFPS", "Show FPS", "430", "cg_drawFPS",
                   {{"Shell:Off", "0"}, {"Shell:On", "1"}});

            UIWidget *apply = makeWidget("UIButton");
            send(apply, "name", {"pa_video_apply"});
            send(apply, "title", {"Apply"});
            send(apply, "rect", {"45", "452", "118", "20"});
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
