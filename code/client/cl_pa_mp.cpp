/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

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

// cl_pa_mp.cpp : Pacific Assault multiplayer menu commands, no-login.
//
// Retail flow (pak5 ui/mp_*.urc census): the shell Multiplayer button
// runs setuiname + choosewelcome. In retail that led to
// ui/mp_account_login.urc (EA Member Name + password; "LAN Only" was
// the only way past it without an account, and Internet servers,
// buddy list, medals/ranking and stat tracking were login-gated).
// The welcome tabs (choosefind / choosecreate / choosechat /
// choosemedal), the create wizard's choosePageFourMenu /
// choosePageSixMenu and swapmenu were engine commands that picked a
// screen variant by login state (mp_findgame_basic vs _vet,
// mp_create_wizard_6_login vs _nologin).
//
// EA/GameSpy account services are gone, so there is no account
// login here. User design: the retail login page is repurposed as
// just a name field. Cvar name_only_login (default 1) selects that
// variant -- call-sign field only, no password/account/Register,
// Play button straight to the welcome screen. With
// name_only_login 0 the retail login page is preserved as-is
// (EA Member Name + password + Register + LAN Only; the EA backend
// behind Login is dead, LAN Only is the way through, as in retail).
// Every MP tab is reachable with the local call sign only. The call
// sign (ui_name, the Field in ui/mp_setup_initial.urc) was already
// independent of the EA profile in retail; it is persisted locally
// (archived cvar + pa_profile.cfg via pa_saveprofile) and mirrored
// into the player "name" cvar used in game. Create/Join/LAN keep
// the retail screens, cvars and map names, so maps and multiplayer
// code compatibility are unchanged; only the account gate is gone.
// Screens that were pure account services (buddy list, stat
// tracking) open but have no backend behind them.

#include "cl_ui.h"
#include "../uilib/uimenu.h"

// Defined in cl_ui.cpp; not declared in cl_ui.h.
void UI_PopMenu(qboolean restore_cvars);

/*
====================
PA_MP_SwapMenu

swapmenu <name>: replace the current menu-stack top with <name>.
The PA MP screens navigate this way (wizard Back/Next, tabs); the
shell root menu underneath is a shown menu, not a stack entry, so
popping the MP screen returns to the tent. Implemented as a push:
MenuManager::PopMenu locks the menu system for the outgoing
motion time, so a pop-then-push loses the push (black screen);
PushMenu already hides the current head. The stack grows by one
per swap; exitMenu pops the whole MP stack.
====================
*/
static void PA_MP_SwapMenu(const char *name)
{
    UI_PushMenu(name);
    Com_Printf("swapmenu: %s\n", name);
}

static void PA_MP_SwapMenu_f(void)
{
    if (Cmd_Argc() <= 1) {
        Com_Printf("Usage: swapmenu <menuname>\n");
        return;
    }
    PA_MP_SwapMenu(Cmd_Argv(1));
}

/*
====================
PA_MP_SyncCallSign

Make the local call sign authoritative: ui_name (menu field) and
name (in-game player name) mirror each other, defaulting to
UnnamedSoldier. Returns the call sign.
====================
*/
static const char *PA_MP_SyncCallSign(void)
{
    const char *name = Cvar_VariableString("ui_name");

    Cvar_Get("ui_name", "", CVAR_ARCHIVE);
    if (!name || !*name) {
        name = Cvar_VariableString("name");
    }
    if (!name || !*name) {
        name = "UnnamedSoldier";
    }
    Cvar_Set("ui_name", name);
    Cvar_Set("name", name);
    return Cvar_VariableString("ui_name");
}

static void PA_MP_ShowWelcome(const char *why)
{
    const char *name = PA_MP_SyncCallSign();

    Cvar_Set("ui_Welcome_message", va("Welcome, %s", name));
    PA_MP_SwapMenu("mp_Welcome_vet");
    Com_Printf("%s: no login required, welcome '%s'\n", why, name);
}

// Welcome tab (from Find/Create/Community/Medals screens).
static void PA_MP_ChooseWelcomeInternal_f(void)
{
    PA_MP_ShowWelcome("chooseWelcomeInternal");
}

// Find Game tab. Retail picked mp_findgame_vet (Internet/GameSpy)
// when logged in and mp_findgame_basic (LAN) otherwise; the basic
// screen is the one that works without an account.
static void PA_MP_ChooseFind_f(void)
{
    PA_MP_SyncCallSign();
    Cvar_SetValue("ui_using_advanced_find", 0);
    PA_MP_SwapMenu("mp_findgame_basic");
    Com_Printf("choosefind: LAN/server browser, no login required\n");
}

// Create Game tab: first wizard page (server name/password).
static void PA_MP_ChooseCreate_f(void)
{
    const char *name = PA_MP_SyncCallSign();

    if (!*Cvar_VariableString("ui_hostname")) {
        Cvar_Set("ui_hostname", va("%s's Server", name));
    }
    if (!Cvar_VariableIntegerValue("ui_gametype")) {
        Cvar_SetValue("ui_gametype", 6); // Invasion, PA's flagship mode
    }
    if (!*Cvar_VariableString("ui_dmmap")) {
        Cvar_Set("ui_dmmap", "dm/mp_airfield_inv");
    }
    PA_MP_SwapMenu("mp_create_wizard_1");
    Com_Printf("choosecreate: create wizard, no login required\n");
}

// Community tab: buddy list/chat screen. It was an EA account
// service; the screen opens, there is no backend behind it.
static void PA_MP_ChooseChat_f(void)
{
    PA_MP_SyncCallSign();
    PA_MP_SwapMenu("mp_buddies");
    Com_Printf("choosechat: community screen (no account backend)\n");
}

// Medals tab: local medals screen, no ranking service needed.
static void PA_MP_ChooseMedal_f(void)
{
    PA_MP_SyncCallSign();
    PA_MP_SwapMenu("mp_medals");
    Com_Printf("choosemedal: medals screen, no login required\n");
}

// Create wizard page 4 variant by gametype (wizard_2 pulldown:
// 1 FFA, 2 Team DM, 6 Invasion).
static void PA_MP_ChoosePageFour_f(void)
{
    const char *menu;

    switch (Cvar_VariableIntegerValue("ui_gametype")) {
    case 1:
        menu = "mp_create_wizard_4_ffa";
        break;
    case 2:
        menu = "mp_create_wizard_4_teamdm";
        break;
    case 6:
    default:
        menu = "mp_create_wizard_4_inv";
        break;
    }
    PA_MP_SwapMenu(menu);
    Com_Printf("choosePageFourMenu: gametype %d -> %s\n", Cvar_VariableIntegerValue("ui_gametype"), menu);
}

// Create wizard page 6: stat tracking/ranking was the enlisted
// (logged-in) variant; without accounts the nologin page is the
// honest one, and its Finish button starts the server as before.
static void PA_MP_ChoosePageSix_f(void)
{
    Cvar_SetValue("ui_stat_tracking", 0);
    PA_MP_SwapMenu("mp_create_wizard_6_nologin");
    Com_Printf("choosePageSixMenu: no account, stat tracking off\n");
}

/*
====================
Login page, repurposed as a name field

name_only_login 1 (default): reshape the retail
mp_account_login menu in place -- hide password field/label,
remember-password checkbox/label, Register button/link, LAN Only
button, the EA account text and the empty dark panel/bar labels
behind them (clean panel: title, instruction, Call Sign field,
Play, EXIT only); relabel EA Member Name to
Call Sign, rebind the field from moho_user_nick to ui_name, and
the Login button becomes Play. The name-only panel is drawn at
half size, centered (user request; the full-screen retail panel
is mostly empty once the account text is gone) -- panel scale
0.5 on every widget, container AlignPosition centers it.
Welcome/create screens keep retail full-screen proportions.
name_only_login 0 restores every widget/title/binding and the
full-size panel to retail. Applied each time the page is
shown, so toggling the cvar takes effect on next MP entry.
====================
*/
static bool PA_MP_NameOnlyLogin(void)
{
    Cvar_Get("name_only_login", "1", CVAR_ARCHIVE);
    return Cvar_VariableIntegerValue("name_only_login") != 0;
}

static void PA_MP_ApplyLoginVariant(void)
{
    Menu *menu = menuManager.FindMenu("mp_account_login");
    bool  nameOnly = PA_MP_NameOnlyLogin();
    int   i;

    if (!menu) {
        Com_Printf("pa_mp_login: mp_account_login menu not loaded\n");
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();
        const char *cmd   = wid->getCommand().c_str();

        wid->setPanelScale(nameOnly ? 0.5f : 1.0f);
        if (!nameOnly) {
            // Restore retail page.
            wid->setShow(true);
            if (!Q_stricmp(cvar, "ui_name") && !Q_stricmp(wid->getName(), "user nick")) {
                wid->LinkCvar("moho_user_nick");
            } else if (!Q_stricmp(title, "Call Sign")) {
                wid->setTitle("SHELL:AccountLoginField1");
            } else if (!Q_stricmp(title, "Play")) {
                wid->setTitle("SHELL:AccountLoginButton3");
            } else if (!Q_stricmp(title, "Enter your call sign, then click Play. No account or password needed.")) {
                wid->setTitle("SHELL:AccountLoginText1");
            }
            continue;
        }

        // Empty decoration: the three unnamed/untitled dark panel
        // labels (bgcolor 0 0 0 .6, no shader) and the box_buttons
        // bar behind EXIT. They framed the retail account text;
        // with that gone they are just stray dark boxes. The logo
        // (unnamed, MOHPA_Logo shader) and background (named) stay.
        if (!*wid->getName() && !*title && !*cmd
            && (!*wid->getMaterialName().c_str()
                || !Q_stricmp(wid->getMaterialName().c_str(), "textures/shell/box_buttons"))) {
            wid->setShow(false);
        } else if (!Q_stricmp(cvar, "moho_user_password") || !Q_stricmp(cvar, "ui_remember_password")
            || !Q_stricmp(cmd, "runereg") || !Q_stricmp(cmd, "lanonly")
            || !Q_stricmp(title, "SHELL:AccountLoginField2")
            || !Q_stricmp(title, "SHELL:AccountLoginCheckbox1")
            || !Q_stricmp(title, "SHELL:AccountLoginText2")
            || !Q_stricmp(title, "SHELL:AccountLoginText3")
            || !Q_stricmp(title, "SHELL:AccountLoginText5")
            || !Q_stricmp(title, "SHELL:AccountLoginWeblink1")) {
            wid->setShow(false);
        } else if (!Q_stricmp(cvar, "moho_user_nick")) {
            wid->LinkCvar("ui_name");
            wid->setShow(true);
        } else if (!Q_stricmp(title, "SHELL:AccountLoginField1")) {
            wid->setTitle("Call Sign");
            wid->setShow(true);
        } else if (!Q_stricmp(title, "SHELL:AccountLoginText1")) {
            wid->setTitle("Enter your call sign, then click Play. No account or password needed.");
            wid->setShow(true);
        } else if (!Q_stricmp(cmd, "accountLogin") && !Q_stricmp(title, "SHELL:AccountLoginButton3")) {
            wid->setTitle("Play");
            wid->setShow(true);
        }
    }
    // Apply the panel scale: container realigns first (halved
    // frame, centered), then children halve relative to it.
    // Idempotent -- scaleFrameVirtualRes tracks the current scale,
    // so re-showing the page does not shrink it again.
    menu->RealignWidgets();
    Com_Printf("pa_mp_login: %s login page\n", nameOnly ? "name-only half-size" : "retail");
}

// MP entry (choosewelcome, existing profile): show the login page
// variant selected by name_only_login.
void CL_PA_MP_Login(void)
{
    PA_MP_SyncCallSign();
    UI_PushMenu("mp_account_login");
    // After push: Menu::ShowMenu re-shows every enabled widget.
    PA_MP_ApplyLoginVariant();
}

static void PA_MP_Login_f(void)
{
    CL_PA_MP_Login();
}

static void PA_MP_AccountLogin_f(void)
{
    if (PA_MP_NameOnlyLogin()) {
        // Play button on the name-only page.
        PA_MP_SyncCallSign();
        Cbuf_AddText("pa_saveprofile\n");
        PA_MP_ShowWelcome("accountLogin");
    } else {
        // Retail behaviour preserved: Login needs the EA account
        // backend, which no longer exists. Stay on the page;
        // LAN Only is the way through, as it was in retail.
        Com_Printf("accountLogin: EA account login unavailable (name_only_login 0); use LAN Only\n");
    }
}

static void PA_MP_LanOnly_f(void)
{
    PA_MP_ShowWelcome("lanonly");
}

static void PA_MP_RunReg_f(void)
{
    Com_Printf("runereg: EA registration is gone; no account is needed to play\n");
}

// Enlist buttons (setup screens, wizard page 6): enlisting was
// creating/logging into the EA profile. Locally it just records
// the call sign and continues to the screen the .urc named.
static void PA_MP_Enlist_f(void)
{
    const char *next = Cvar_VariableString("ui_post_enlist_menu");

    PA_MP_SyncCallSign();
    Cvar_SetValue("ui_enlisted", 1);
    Cbuf_AddText("pa_saveprofile\n");
    if (next && *next) {
        PA_MP_SwapMenu(next);
    } else {
        PA_MP_ShowWelcome("enlist");
    }
    Com_Printf("enlist: local call sign only, no EA account\n");
}

// Pre-connect login popup hooks: nothing to log into.
static void PA_MP_PreconnectLogin_f(void)
{
    Com_Printf("preconnect_mohologin: no login required\n");
}

// EXIT button on MP screens: pop the MP menu stack back to the
// shell tent (or to no menu).
static void PA_MP_ExitMenu_f(void)
{
    int i;

    for (i = 0; i < 16; i++) {
        Menu *menu = menuManager.CurrentMenu();

        if (!menu || !Q_stricmp(menu->m_name, "shell_mainmenu")) {
            break;
        }
        UI_PopMenu(qfalse);
    }
    Com_Printf("exitMenu: back to shell\n");
}

// applySettings (setup_initial Done, setup Enlist): the fields are
// linkcvar-bound already; sync the call sign and persist profile.
static void PA_MP_ApplySettings_f(void)
{
    const char *name = PA_MP_SyncCallSign();

    Cbuf_AddText("pa_saveprofile\n");
    Com_Printf("applySettings: call sign '%s' saved locally\n", name);
}

// Player Setup model preview: not implemented (no .hag skin swap
// yet); the setup screens themselves work without it.
static void PA_MP_InitDisplayModel_f(void)
{
    Com_Printf("initDisplayModel: player model preview not implemented yet\n");
}

// Wizard/advanced Reset buttons.
static void PA_MP_DefaultServerSettings_f(void)
{
    const char *name = PA_MP_SyncCallSign();

    Cvar_Set("ui_hostname", va("%s's Server", name));
    Cvar_Set("ui_server_password", "");
    Cvar_SetValue("ui_gametype", 6);
    Cvar_Set("ui_dmmap", "dm/mp_airfield_inv");
    Cvar_SetValue("ui_maxclients", 16);
    Cvar_SetValue("ui_timelimit", 0);
    Cvar_SetValue("ui_fraglimit", 0);
    Com_Printf("defaultServerSettings: reset\n");
}

void CL_PA_MP_InitCommands(void)
{
    // Name-only login page by default; 0 = retail EA login page.
    Cvar_Get("name_only_login", "1", CVAR_ARCHIVE);

    Cmd_AddCommand("pa_mp_login", PA_MP_Login_f);
    Cmd_AddCommand("swapmenu", PA_MP_SwapMenu_f);
    Cmd_AddCommand("chooseWelcomeInternal", PA_MP_ChooseWelcomeInternal_f);
    Cmd_AddCommand("choosefind", PA_MP_ChooseFind_f);
    Cmd_AddCommand("choosecreate", PA_MP_ChooseCreate_f);
    Cmd_AddCommand("choosechat", PA_MP_ChooseChat_f);
    Cmd_AddCommand("choosemedal", PA_MP_ChooseMedal_f);
    Cmd_AddCommand("choosePageFourMenu", PA_MP_ChoosePageFour_f);
    Cmd_AddCommand("choosePageSixMenu", PA_MP_ChoosePageSix_f);
    Cmd_AddCommand("accountLogin", PA_MP_AccountLogin_f);
    Cmd_AddCommand("lanonly", PA_MP_LanOnly_f);
    Cmd_AddCommand("runereg", PA_MP_RunReg_f);
    Cmd_AddCommand("enlist", PA_MP_Enlist_f);
    Cmd_AddCommand("preconnect_mohologin", PA_MP_PreconnectLogin_f);
    Cmd_AddCommand("preconnect_forcemouseon", PA_MP_PreconnectLogin_f);
    Cmd_AddCommand("preconnect_forcemouseoff", PA_MP_PreconnectLogin_f);
    Cmd_AddCommand("exitMenu", PA_MP_ExitMenu_f);
    Cmd_AddCommand("applySettings", PA_MP_ApplySettings_f);
    Cmd_AddCommand("initDisplayModel", PA_MP_InitDisplayModel_f);
    Cmd_AddCommand("defaultServerSettings", PA_MP_DefaultServerSettings_f);
    Cmd_AddCommand("defaultoptions", PA_MP_DefaultServerSettings_f);
}
