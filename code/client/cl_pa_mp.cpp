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
// login here. User design (2026-12-14, simplified): Multiplayer
// from the shell main menu goes straight to the MP tabs
// (Welcome/Find Game/...); there is no call-sign or login
// intermediate menu. The call sign is editable in MP Settings
// (retail Player Setup field, ui_name). The retail login
// page code below is kept only for the pa_mp_login console
// command / name_only_login 0 archaeology; nothing in the
// normal flow shows it. Every MP tab is reachable with the
// local call sign only. The call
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
#include "../uilib/uilabel.h"
#include "../uilib/uilistbox.h"
#include "../uilib/uiwinman.h"
#include "../qcommon/localization.h"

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

/*
====================
Bots row on Create wizard page 3

Retail PA had no bots and Punkbuster is a dead backend, so the
wizard page 3 Punkbuster row (question label, "Punkbuster:"
label, pulldown, value label) is repurposed in place -- the
retail .urc is untouched, same approach as the name-only login
page. One pulldown covers on/off, count and fill mode, stored
in archived ui_numbots: 0 = no bots, N = N bots, -1 = fill
the server (bots backfill empty slots as humans come and go).
UI_StartDMMap_f translates it to sv_numbots / sv_maxbots /
sv_minPlayers before the map loads. Applied on every show of
the page, so it is idempotent.
====================
*/
static void PA_MP_ApplyBotsRow(void)
{
    static const struct {
        int         value;
        const char *text;
    } options[] = {
        {0, "No Bots"},   {1, "1 Bot"},    {2, "2 Bots"},   {3, "3 Bots"},
        {4, "4 Bots"},    {6, "6 Bots"},   {8, "8 Bots"},   {12, "12 Bots"},
        {16, "16 Bots"},  {-1, "Fill Server With Bots"}, {0, NULL}
    };
    Menu                     *menu = menuManager.FindMenu("mp_create_wizard_3");
    UIPulldownMenuContainer  *pull = NULL;
    UILabel                  *value = NULL;
    float                     pullY = -1.0f;
    int                       i;

    if (!menu) {
        return;
    }
    Cvar_Get("ui_numbots", "0", CVAR_ARCHIVE);
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();

        if (!Q_stricmp(title, "SHELL:SW3Text3")) {
            wid->setTitle("Would you like bots to fill out your server?");
        } else if (!Q_stricmp(title, "SHELL:SW3Menu3")) {
            wid->setTitle("Bots:");
        } else if ((!Q_stricmp(cvar, "punkbuster") || !Q_stricmp(cvar, "ui_numbots"))
                   && wid->isSubclassOf(UILabel)) {
            value = static_cast<UILabel *>(wid);
        } else if (wid->isSubclassOf(UIPulldownMenuContainer)
                   && wid->getFrame().pos.y > pullY) {
            // Bottom-most pulldown on the page is the Punkbuster one.
            pull  = static_cast<UIPulldownMenuContainer *>(wid);
            pullY = wid->getFrame().pos.y;
        }
    }
    if (!pull || !value) {
        Com_Printf("pa_mp_bots: wizard_3 bots row widgets not found\n");
        return;
    }

    pull->ClearPopups();
    value->ClearLinkStrings();
    value->LinkCvar("ui_numbots");
    for (i = 0; options[i].text; i++) {
        Event *ev = new Event("addpopup");
        Event *ls = new Event("linkstring");

        ev->AddString("MENU");
        ev->AddString(options[i].text);
        ev->AddString("command");
        ev->AddString(va("set ui_numbots %d", options[i].value));
        pull->ProcessEvent(ev);

        ls->AddString(va("%d", options[i].value));
        ls->AddString(options[i].text);
        value->ProcessEvent(ls);
    }
    Com_Printf("pa_mp_bots: ui_numbots %d\n", Cvar_VariableIntegerValue("ui_numbots"));
}

/*
====================
PA_MP_HidePunkBuster

DEVIATION (user decision, 2026-12-14): PunkBuster is gone --
dead backend, no anti-cheat service to enable. Its remaining
retail widgets (MP Settings checkbox + "Enable Punkbuster"
label, Create Advanced Options checkbox + label; wizard page 3
was already repurposed to Bots) are hidden and disabled on
every show, retail .urc untouched, same approach as the
name-only login page. Disable, not just hide: Menu::ShowMenu
re-shows every enabled widget. The punkbuster cvar is forced
off so an archived 1 from an old config cannot resurrect it;
ui_switch_punkbuster_on stays as a no-backend stub because the
retail .urc checked_commands still name it.
====================
*/
static void PA_MP_HidePunkBuster(const char *name)
{
    Menu *menu = menuManager.FindMenu(name);
    int   i, hidden = 0;

    Cvar_SetValue("punkbuster", 0);
    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *wname = wid->getName();
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();

        if (!strnicmp(wname, "PunkBuster", 10) || !Q_stricmp(cvar, "punkbuster")
            || !Q_stricmp(title, "SHELL:PSCheckBox2")
            || !Q_stricmp(title, "SHELL:SSOptEnabPunk")) {
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    if (hidden) {
        Com_Printf("pa_mp: hid %d PunkBuster widget(s) on %s\n", hidden, name);
    }
}

/*
====================
Find Game tab / IP Connect basic screen

User decision 2026-12-14, revised: the tab label is back to the
retail baked-texture "Find Game" so all tabs match (an interim
"Server List" title in a different font did not), and the tab
opens the server list (mp_findgame_vet, PA_MP_ApplyServerList
below) with IP Connect on top, no GameSpy/filters. The basic
screen (mp_findgame_basic, PA_MP_ApplyIPConnect below) is the
stripped IP-only variant: no search options, no search results,
just a connect-to-IP field and a Connect button (plus the tabs
and EXIT). Retail .urc untouched, reshaped in place on every
show like the name-only login page.
====================
*/
static void PA_MP_SetWidgetRect(UIWidget *wid, float authoredWidth, float x, float y, float w, float h)
{
    UIRect2D frame = wid->getFrame();
    float    scale = authoredWidth > 0 ? frame.size.width / authoredWidth : 1.0f;
    Event   *ev    = new Event("rect");

    ev->AddFloat(x * scale);
    ev->AddFloat(y * scale);
    ev->AddFloat(w * scale);
    ev->AddFloat(h * scale);
    wid->ProcessEvent(ev);
}

static void PA_MP_AlignSelectedTab(const char *name)
{
    Menu *menu = menuManager.FindMenu(name);
    int   i;

    if (!menu) {
        return;
    }
    // The Find Game tab keeps its retail baked-texture label
    // (B_04_Find_Game*) so all tabs match; it still opens the
    // server list (mp_findgame_vet via choosefind).
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget *wid      = menu->m_itemlist.ObjectAt(i);
        str       material = wid->getMaterialName();

        if (strstr(material.c_str(), "B_04_") && strstr(material.c_str(), "_sel")) {
            // Selected-tab textures (B_04_Welcome_sel,
            // B_04_Find_Game_sel, etc.) bake their text ~5 virtual
            // px higher than the unselected tabs, so the selected
            // tab sits high against the others. Drop the selected
            // tab widget to authored y=80 (tabs are 105x20 at y=75)
            // so all tab text shares one baseline. Absolute y, so
            // re-shows stay idempotent.
            UIRect2D frame = wid->getFrame();
            float    scale = frame.size.width / 105.0f;
            float    x     = scale > 0 ? frame.pos.x / scale : 28.0f;

            PA_MP_SetWidgetRect(wid, 105.0f, x, 80.0f, 105.0f, 20.0f);
            Com_Printf("pa_mp: aligned selected tab %s x=%.1f\n", material.c_str(), x);
        }
    }
}

static void PA_MP_ApplyIPConnect(void)
{
    Menu *menu = menuManager.FindMenu("mp_findgame_basic");
    int   i, hidden = 0;

    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();
        str         cmdStr   = wid->getCommand();
        const char *cmd      = cmdStr.c_str();
        str         material = wid->getMaterialName();

        if (!Q_stricmp(title, "SHELL:CPIPConnect")) {
            // "Connect to IP Address" label, centred over the field.
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 281.0f, 179.0f, 205.0f, 281.0f, 20.0f);
        } else if (!Q_stricmp(cvar, "ia_ip")) {
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 281.0f, 179.0f, 235.0f, 281.0f, 20.0f);
        } else if (strstr(cmd, "acceptserver")) {
            // Play -> Connect, centred under the field.
            wid->Enable();
            wid->setShow(true);
            wid->setTitle("Connect");
            PA_MP_SetWidgetRect(wid, 105.0f, 267.0f, 275.0f, 105.0f, 24.0f);
        } else if (!Q_stricmp(title, "SHELL:CPSearchOptions")
                   || !Q_stricmp(title, "SHELL:CPSearchResults")
                   || !Q_stricmp(title, "SHELL:CPGameType")
                   || !Q_stricmp(title, "SHELL:CPMap")
                   || !Q_stricmp(title, "SHELL:CPPlayers")
                   || !Q_stricmp(title, "SHELL:CPConnection")
                   || !Q_stricmp(cvar, "ia_servername") || !Q_stricmp(cvar, "ia_gametype")
                   || !Q_stricmp(cvar, "ia_map") || !Q_stricmp(cvar, "ia_maxplayers")
                   || !Q_stricmp(cvar, "ia_ping") || strstr(cvar, "_found")
                   || wid->isSubclassOf(UIPulldownMenuContainer)
                   || strstr(cmd, "mp_findgame_vet") || strstr(cmd, "ia_refresh")
                   || strstr(cmd, "bookmark") || strstr(cmd, "rejectserver")
                   || strstr(material.c_str(), "box_buttons")
                   || (!*title && !*cvar && !*cmd && !material.length()
                       && wid->getFrame().size.width <= 8.0f)) {
            // Search options/results, filter pulldowns, found-server
            // labels, Server List/Refresh/Bookmark/Find Another
            // buttons, spacers and the empty bottom bar. Disable,
            // not just hide: ShowMenu re-shows enabled widgets.
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    Com_Printf("pa_mp: IP Connect screen, hid %d search widget(s)\n", hidden);
}

/*
====================
Welcome panel without Instant Play

User decision 2026-12-14: the welcome main panel loses the
Instant Play junk (label, lower box, found-game info labels,
Find Another / PLAY buttons, the InstantAction widget behind
them). The upper Welcome box expands down to where the lower
box ended (authored y 121+166 -> bottom 396 = 323+73) and the
NewsBuffer area inside it expands with it, leaving one big
panel. The four found-game labels are repurposed as the
info text (version / state / goal, below). Retail .urc
untouched, reshaped in place on
every show. Disable, not just hide: ShowMenu re-shows enabled
widgets. Rect targets keep authored widths so
PA_MP_SetWidgetRect stays idempotent across re-shows.
====================
*/
static void PA_MP_ApplyWelcomePanel(void)
{
    Menu *menu = menuManager.FindMenu("mp_Welcome_vet");
    int   i, hidden = 0, infoLine = 0;
    static const char *infoText[] = {
        "OpenMOHTech Pacific Assault v.09",
        "Goal: playable online - host or join, no account needed.",
        "Community chat is back: #mohaacl on the Community tab.",
        "Find Game lists LAN + internet servers. Create Game hosts.",
    };

    if (!menu) {
        return;
    }
    for (i = 0; i < 4; i++) {
        Cvar_Set(va("ui_welcome_info%d", i + 1), infoText[i]);
    }
    if (!Q_stricmp(Cvar_VariableString("ui_name"), "UnnamedSoldier")
        || !*Cvar_VariableString("ui_name")) {
        Cvar_Set("ui_welcome_info4", "Set your call sign in Player Setup (MP Settings).");
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();
        str         material = wid->getMaterialName();

        if (strstr(material.c_str(), "Welcome_upper_box")) {
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 574.0f, 34.0f, 121.0f, 574.0f, 275.0f);
        } else if (!Q_stricmp(wid->getName(), "chatBuffer")) {
            // NewsBuffer info area, expanded with the box.
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 558.0f, 48.0f, 157.0f, 558.0f, 231.0f);
        } else if (infoLine < 4 && !strnicmp(cvar, "ia_", 3)
                   && wid->isSubclassOf(UILabel)) {
            // Found-game labels repurposed as info lines inside
            // the expanded panel, in authored order.
            UILabel *label = static_cast<UILabel *>(wid);
            Event   *fg    = new Event("fgcolor");

            label->ClearLinkStrings();
            label->LinkCvar(va("ui_welcome_info%d", infoLine + 1));
            fg->AddFloat(0.85f);
            fg->AddFloat(0.85f);
            fg->AddFloat(0.85f);
            fg->AddFloat(1.0f);
            wid->ProcessEvent(fg);
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 360.0f, 48.0f, 184.0f + 28.0f * infoLine, 360.0f, 16.0f);
            infoLine++;
        } else if (!Q_stricmp(title, "SHELL:IPLabel") || !Q_stricmp(title, "SHELL:IPFind")
                   || !Q_stricmp(title, "SHELL:IPPlay")
                   || !Q_stricmp(wid->getName(), "vetWelcomeIA")
                   || strstr(material.c_str(), "Welcome_lower_box")
                   || !strnicmp(cvar, "ia_", 3)) {
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    Com_Printf("pa_mp: welcome panel expanded, hid %d Instant Play widget(s)\n", hidden);
}

/*
====================
PA_MP_ApplyServerList

Server List page (user decision 2026-12-14, revised): the vet
browser is the default Find Game view (tab keeps its retail
Find Game baked label so the tabs match).
Powered by GameSpy logo removed, Filter Set row replaced by the
IP Connect label (field + Connect button injected in
uilayout.cpp above the list), Custom Play and the bottom
Filters button removed (no filter UI on the small-community
server list; mp_filters code stays unreachable from here) and
the remaining bottom buttons centred in the bar
(Refresh/Bookmark/Play at authored x 161/259/357, bar 112-511).
====================
*/
static void PA_MP_ApplyServerList(const char *name)
{
    Menu *menu = menuManager.FindMenu(name);
    int   i, hidden = 0;

    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid      = menu->m_itemlist.ObjectAt(i);
        const char *title    = wid->getTitle();
        const char *cvar     = wid->getCvarName();
        str         material = wid->getMaterialName();

        if (!Q_stricmp(title, "SHELL:SBFilterSet")) {
            wid->Enable();
            wid->setShow(true);
            wid->setTitle("IP Connect");
            PA_MP_SetWidgetRect(wid, 72.0f, 43.0f, 122.0f, 80.0f, 20.0f);
        } else if (!Q_stricmp(title, "SHELL:SBButtonRefresh")) {
            PA_MP_SetWidgetRect(wid, 96.0f, 161.0f, 432.0f, 96.0f, 21.0f);
        } else if (!Q_stricmp(title, "SHELL:SBButtonBookmark")
                   || !Q_stricmp(title, "SHELL:SBButtonRemove")) {
            PA_MP_SetWidgetRect(wid, 96.0f, 259.0f, 432.0f, 96.0f, 21.0f);
        } else if (!Q_stricmp(title, "SHELL:IPPlay")) {
            PA_MP_SetWidgetRect(wid, 105.0f, 357.0f, 432.0f, 105.0f, 21.0f);
        } else if (strstr(material.c_str(), "powered_by_gamespy")
                   || !strnicmp(wid->getName(), "FilterSetPulldown", 17)
                   || !Q_stricmp(cvar, "ui_filter_set_name")
                   || !Q_stricmp(title, "SHELL:SBButtonFilters")
                   || !Q_stricmp(title, "SHELL:SBButtonCustomPlay")
                   || (!*title && !*cvar && !material.length()
                       && wid->getFrame().size.width <= 8.0f)) {
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    Com_Printf("pa_mp: Server List screen, hid %d widget(s)\n", hidden);
}

void CL_PA_MP_ApplySettings(void);
static void PA_MP_ShowDisplayModel(int allies);

/*
====================
Create wizard page 5 is the last page

User decision 2026-12-15: the enlist-for-stat-tracking screen
(retail wizard page 6, login and nologin variants) is gone.
Stats are local only (pa_profile.cfg); there is no EA account
to enlist with and no ranking service. Page 5 already has a
Finish button that starts the server, so its Next button --
which only led to page 6 -- is hidden/disabled on every show,
retail .urc untouched. choosePageSixMenu below also starts
the server directly, so no stuffed command can resurrect the
screen.
====================
*/
static void PA_MP_ApplyWizard5(void)
{
    Menu *menu = menuManager.FindMenu("mp_create_wizard_5");
    int   i, hidden = 0;

    Cvar_SetValue("ui_stat_tracking", 0);
    Cvar_SetValue("ui_stattracking", 0);
    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();
        str         cmd   = wid->getCommand();

        if (!Q_stricmp(title, "SHELL:SWButtonNext")
            || strstr(cmd.c_str(), "choosePageSixMenu")
            || (!*title && !*cvar && !cmd.length()
                && !wid->getMaterialName().length()
                && wid->getFrame().size.width <= 8.0f)) {
            // Next button and the bottom-bar spacers around it.
            // Disable, not just hide: ShowMenu re-shows enabled
            // widgets.
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    Com_Printf("pa_mp: wizard 5 is last page, hid %d Next widget(s)\n", hidden);
}

/*
====================
Community screen without buddies

User decision 2026-12-18: no buddies section -- the chat
window pulls over the space it occupied (retail mp_buddies.urc:
ChatBuffer 35,142 392x236, BuddyList 428,142 178x236, so chat
becomes 571 wide, ending where the buddy list ended). The
room picker stays visible, but #mohaacl is the only room in
it: the shared DynamicPulldown widget stuffs server-browser
choices (LAN/Internet/Bookmarks) into every pulldown, so the
ChatRoomList popups are rebuilt here with the single room.
Buddy buttons (Ignore/Remove/Find/Add/Join), the Whisper
checkbox (it whispered to the selected buddy) and the bottom
spacers are hidden/disabled on every show, retail .urc
untouched; Send moves to the Join slot at the bar's right end
and the message field stretches under the widened chat.
Disable, not just hide: ShowMenu re-shows enabled widgets.
Rect scale comes from the untouched chatbox background label
(authored 574 wide), so re-shows stay idempotent even though
the chat/field widths change.
====================
*/
void CL_PA_MP_ApplyCommunity(void)
{
    Menu *menu = menuManager.FindMenu("mp_buddies");
    int   i, hidden = 0;
    float scale = 1.0f;

    Cvar_Set("ui_chat_channel", "#mohaacl");
    Cvar_Set("pa_chat_channel", "#mohaacl");
    Cvar_SetValue("moho_whisper", 0);
    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget *wid = menu->m_itemlist.ObjectAt(i);
        if (!Q_stricmp(wid->getName(), "chatbox")) {
            scale = wid->getFrame().size.width / 574.0f;
            break;
        }
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid   = menu->m_itemlist.ObjectAt(i);
        const char *title = wid->getTitle();
        const char *cvar  = wid->getCvarName();
        str         cmd   = wid->getCommand();

        if (!Q_stricmp(wid->getName(), "chatBuffer")
            || !Q_stricmp(cvar, "moho_chatroom_message")) {
            // Chat window / message field pulled over the old
            // buddy-list space.
            Event *ev = new Event("rect");
            bool   chat = !Q_stricmp(wid->getName(), "chatBuffer");

            ev->AddFloat((chat ? 35.0f : 34.0f) * scale);
            ev->AddFloat((chat ? 142.0f : 390.0f) * scale);
            ev->AddFloat((chat ? 571.0f : 572.0f) * scale);
            ev->AddFloat((chat ? 236.0f : 16.0f) * scale);
            wid->ProcessEvent(ev);
            if (chat) {
                // ListBox scrollbar is laid out from the frame
                // width at FrameInitialized; redo it at the
                // widened width or it strands mid-window.
                static_cast<UIListBox *>(wid)->FrameInitialized();
            }
            wid->Enable();
            wid->setShow(true);
        } else if (!Q_stricmp(wid->getName(), "ChatRoomList")
                   && wid->isSubclassOf(UIPulldownMenuContainer)) {
            // Picker stays, one room only.
            UIPulldownMenuContainer *pull =
                static_cast<UIPulldownMenuContainer *>(wid);
            Event *ev = new Event("addpopup");

            pull->ClearPopups();
            ev->AddString("MENU");
            ev->AddString("#mohaacl");
            ev->AddString("command");
            ev->AddString("set ui_chat_channel #mohaacl; set pa_chat_channel #mohaacl");
            pull->ProcessEvent(ev);
            wid->Enable();
            wid->setShow(true);
        } else if (!Q_stricmp(title, "SHELL:BuddyButtonSend")) {
            wid->Enable();
            wid->setShow(true);
            PA_MP_SetWidgetRect(wid, 84.0f, 524.0f, 432.0f, 84.0f, 21.0f);
        } else if (!Q_stricmp(wid->getName(), "buddyList")
                   || !Q_stricmp(title, "SHELL:BuddyButtonIgnore")
                   || !Q_stricmp(title, "SHELL:BuddyButtonRemove")
                   || !Q_stricmp(title, "SHELL:BuddyButtonFind")
                   || !Q_stricmp(title, "SHELL:BuddyButtonAdd")
                   || !Q_stricmp(title, "SHELL:BuddyButtonJoin")
                   || !Q_stricmp(title, "SHELL:BuddyCheckBox1")
                   || !Q_stricmp(cvar, "moho_whisper")
                   || strstr(cmd.c_str(), "mp_popup_buddy")
                   || strstr(wid->getMaterialName().c_str(), "box_buttons")
                   || (!*title && !*cvar && !cmd.length()
                       && !wid->getMaterialName().length()
                       && wid->getFrame().size.width <= 8.0f * scale)) {
            wid->Disable();
            wid->setShow(false);
            hidden++;
        }
    }
    Com_Printf("pa_mp: community chat only (#mohaacl), hid %d buddies widget(s)\n", hidden);
}

static void PA_MP_SwapMenu(const char *name)
{
    // The stat-tracking/enlist screens never show, however a
    // stuffed command names them.
    if (!Q_stricmp(name, "mp_setup_instantplay")) {
        // Instant Play is off; no stuffed command resurrects it.
        Com_Printf("swapmenu: mp_setup_instantplay removed (Instant Play off)\n");
        name = "mp_setup_Settings";
    }
    if (!Q_stricmp(name, "mp_create_wizard_6_login")
        || !Q_stricmp(name, "mp_create_wizard_6_nologin")) {
        Cvar_SetValue("ui_stat_tracking", 0);
        Cvar_SetValue("ui_stattracking", 0);
        Com_Printf("swapmenu: %s removed (local stats only), starting server\n", name);
        Cbuf_AddText("ui_startdmmap\n");
        return;
    }
    UI_PushMenu(name);
    if (!Q_stricmp(name, "mp_create_wizard_3")) {
        PA_MP_ApplyBotsRow();
    }
    if (!Q_stricmp(name, "mp_create_wizard_5")) {
        PA_MP_ApplyWizard5();
    }
    if (!Q_stricmp(name, "mp_findgame_basic")) {
        PA_MP_ApplyIPConnect();
    }
    if (!Q_stricmp(name, "mp_findgame_vet")
        || !Q_stricmp(name, "mp_findgame_vet_expanded")) {
        PA_MP_ApplyServerList(name);
    }
    if (!Q_stricmp(name, "mp_Welcome_vet")) {
        PA_MP_ApplyWelcomePanel();
    }
    if (!Q_stricmp(name, "mp_setup_Settings")) {
        CL_PA_MP_ApplySettings();
    }
    if (!Q_stricmp(name, "mp_medals")) {
        extern void CL_PA_MP_ApplyMedals(void);
        CL_PA_MP_ApplyMedals();
    }
    PA_MP_AlignSelectedTab(name);
    PA_MP_HidePunkBuster(name);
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
    // Community chat connects as soon as the MP Welcome tab is
    // reached, not only when the Community tab is opened, so
    // rooms/announcements are live while browsing servers.
    // PA_Chat_Connect is phase-guarded; re-shows are no-ops.
    {
        extern void CL_PA_Chat_AutoConnect(void);
        CL_PA_Chat_AutoConnect();
    }
    Com_Printf("%s: no login required, welcome '%s'\n", why, name);
}

// MP entry from the shell main menu (choosewelcome): straight
// to the Welcome tab, no call-sign/login intermediate menu.
void CL_PA_MP_Enter(void)
{
    PA_MP_ShowWelcome("choosewelcome");
}

// MP Settings on show (pushmenu from the Setup button, or
// swapmenu): PunkBuster row is gone, call sign field is the
// retail Player Setup one, and Enlist -- creating an EA
// profile -- becomes Save: sync call sign + persist profile,
// stay on the page.
void CL_PA_MP_ApplySettings(void)
{
    Menu *menu = menuManager.FindMenu("mp_setup_Settings");
    int   i;

    PA_MP_HidePunkBuster("mp_setup_Settings");
    PA_MP_AlignSelectedTab("mp_setup_Settings");
    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid      = menu->m_itemlist.ObjectAt(i);
        const char *title    = wid->getTitle();
        const char *cvar     = wid->getCvarName();
        str         material = wid->getMaterialName();

        if (strstr(wid->getCommand().c_str(), "mp_setup_instantplay")) {
            // Instant Play is off (user decision): its settings
            // tab is gone; Find Game / Create Game replace it.
            wid->Disable();
            wid->setShow(false);
        }
        if (!Q_stricmp(wid->getName(), "settingsEnlist")) {
            wid->setTitle("Save");
            wid->LinkCommand("applySettings");
        }
        // Content rows sat up in the header/tab band (Call Sign
        // at authored y=104, other MP pages start content at
        // y~121). Shift the settings rows down 14 authored units
        // clear of the header; model box/display shrink by the
        // same amount so their bottoms and the model arrows
        // below stay put. Absolute rects, idempotent on re-show.
        if (!Q_stricmp(title, "SHELL:PSCallSign")) {
            PA_MP_SetWidgetRect(wid, 95.0f, 354.0f, 118.0f, 95.0f, 16.0f);
        } else if (!Q_stricmp(cvar, "ui_name")) {
            PA_MP_SetWidgetRect(wid, 161.0f, 448.0f, 118.0f, 161.0f, 16.0f);
        } else if (!Q_stricmp(title, "SHELL:PSText1")) {
            PA_MP_SetWidgetRect(wid, 278.0f, 33.0f, 139.0f, 278.0f, 34.0f);
        } else if (!Q_stricmp(title, "SHELL:PSMenu1")) {
            PA_MP_SetWidgetRect(wid, 85.0f, 54.0f, 191.0f, 85.0f, 16.0f);
        } else if (!Q_stricmp(wid->getName(), "ratelist")) {
            PA_MP_SetWidgetRect(wid, 16.0f, 138.0f, 191.0f, 16.0f, 16.0f);
        } else if (!Q_stricmp(cvar, "rate")) {
            PA_MP_SetWidgetRect(wid, 160.0f, 153.0f, 191.0f, 160.0f, 15.0f);
        } else if (!Q_stricmp(cvar, "ui_tut_disable")) {
            PA_MP_SetWidgetRect(wid, 16.0f, 137.0f, 223.0f, 16.0f, 16.0f);
        } else if (!Q_stricmp(title, "SHELL:PSCheckBox1")) {
            PA_MP_SetWidgetRect(wid, 127.0f, 156.0f, 223.0f, 127.0f, 16.0f);
        } else if (strstr(material.c_str(), "box_280_300")) {
            PA_MP_SetWidgetRect(wid, 279.0f, 330.0f, 139.0f, 279.0f, 256.0f);
        } else if (!Q_stricmp(wid->getName(), "model_display")) {
            PA_MP_SetWidgetRect(wid, 280.0f, 330.0f, 149.0f, 280.0f, 246.0f);
        } else if (!Q_stricmp(title, "SHELL:PSAllies")) {
            PA_MP_SetWidgetRect(wid, 100.0f, 359.0f, 149.0f, 100.0f, 16.0f);
        } else if (!Q_stricmp(wid->getName(), "preProfileAllies")) {
            PA_MP_SetWidgetRect(wid, 16.0f, 338.0f, 149.0f, 16.0f, 16.0f);
        } else if (!Q_stricmp(title, "SHELL:PSAxis")) {
            PA_MP_SetWidgetRect(wid, 100.0f, 359.0f, 171.0f, 100.0f, 16.0f);
        } else if (!Q_stricmp(wid->getName(), "preProfileAxis")) {
            PA_MP_SetWidgetRect(wid, 16.0f, 338.0f, 171.0f, 16.0f, 16.0f);
        }
    }
    Com_Printf("pa_mp: MP Settings, call sign '%s' editable\n",
               PA_MP_SyncCallSign());
    // Player Setup model preview: the dm_main Setup button
    // stuffs initDisplayModel, the Settings tab swap does not.
    PA_MP_ShowDisplayModel(Cvar_VariableValue("ui_showmodel_allies") != 0
                           || !*Cvar_VariableString("ui_showmodel_allies"));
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
    PA_MP_SwapMenu("mp_findgame_vet");
    Com_Printf("choosefind: Find Game -> server list, no login required\n");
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
    // Keep the rotation filter in step with the selected mode
    // (a stale AA "ffa" filter listed the wrong rotation).
    Cvar_Set(
        "g_maprotation_filter",
        Cvar_VariableIntegerValue("ui_gametype") == 6 ? "inv"
            : Cvar_VariableIntegerValue("ui_gametype") == 2 ? "team"
                                                            : "ffa"
    );
    PA_MP_SwapMenu("mp_create_wizard_1");
    Com_Printf("choosecreate: create wizard, no login required\n");
}

// Community tab: buddy list/chat screen. It was an EA account
// service; chat now runs on the MOHAACL chat room code (plain
// IRC, #mohaacl on GameSurge, no login -- cl_pa_chat.cpp), the
// same room as the MOHAACL launcher's Chat tab.
static void PA_MP_ChooseChat_f(void)
{
    extern void CL_PA_Chat_AutoConnect(void);
    PA_MP_SyncCallSign();
    PA_MP_SwapMenu("mp_buddies");
    CL_PA_Chat_AutoConnect();
    Com_Printf("choosechat: community screen (MOHAACL chat room, no login)\n");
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

// Create wizard page 6 was the enlist-for-stat-tracking screen
// (login/nologin variants). Removed 2026-12-15: stats are local
// only, so page 5's Next/Finish starts the server directly and
// no enlist screen is ever shown.
static void PA_MP_ChoosePageSix_f(void)
{
    Cvar_SetValue("ui_stat_tracking", 0);
    Cvar_SetValue("ui_stattracking", 0);
    Com_Printf("choosePageSixMenu: enlist screen removed, local stats only, starting server\n");
    Cbuf_AddText("ui_startdmmap\n");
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
            // Retail page, minus the dead EA registration flow
            // (user decision): the "If you don't have an EA
            // Member Name yet, please click Register..." text,
            // the Register button and weblink, and the "Although
            // Registration is not required..." text with its box
            // are removed entirely. The remaining two buttons
            // (LAN Only left, Login right) are centered in their
            // halves of the panel (authored x 106 / 426 of 640).
            static int s_darkBoxCount;
            if (i == 1) {
                s_darkBoxCount = 0;
            }
            if (!Q_stricmp(cmd, "runereg") || !Q_stricmp(title, "SHELL:AccountLoginText2")
                || !Q_stricmp(title, "SHELL:AccountLoginText3")
                || !Q_stricmp(title, "SHELL:AccountLoginWeblink1")) {
                wid->setShow(false);
                continue;
            }
            if (!*wid->getName() && !*title && !*cmd && !*wid->getMaterialName().c_str()) {
                // Unnamed dark boxes in authored order: welcome
                // text, "although registration" (removed), forgot
                // password. Hide only the second.
                s_darkBoxCount++;
                wid->setShow(s_darkBoxCount != 2);
                continue;
            }
            wid->setShow(true);
            if (!Q_stricmp(cvar, "ui_name") && !Q_stricmp(wid->getName(), "user nick")) {
                wid->LinkCvar("moho_user_nick");
            } else if (!Q_stricmp(title, "Call Sign")) {
                wid->setTitle("SHELL:AccountLoginField1");
            } else if (!Q_stricmp(title, "Play")) {
                wid->setTitle("SHELL:AccountLoginButton3");
            } else if (!Q_stricmp(title, "SHELL:AccountLoginText1")
                       || !Q_stricmp(title, "Enter your call sign, then click Play. No account or password needed.")) {
                wid->setTitle(
                    "Welcome to Medal of Honor Pacific Assault(tm) Multiplayer.\nPlease enter your Profile Information below and then click Login to proceed."
                );
            }
            if (!Q_stricmp(cmd, "lanonly") || !Q_stricmp(cmd, "accountLogin")) {
                // Center each remaining button in its half.
                UIRect2D frame  = wid->getFrame();
                float    scale  = frame.size.width / 109.0f;
                float    target = !Q_stricmp(cmd, "lanonly") ? 106.0f : 426.0f;
                Event   *ev     = new Event("rect");

                ev->AddFloat(target * scale);
                ev->AddFloat(frame.pos.y);
                ev->AddFloat(frame.size.width);
                ev->AddFloat(frame.size.height);
                wid->ProcessEvent(ev);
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
        } else if (!Q_stricmp(cmd, "accountLogin")
                   && (!Q_stricmp(title, "SHELL:AccountLoginButton3") || !Q_stricmp(title, "Play"))) {
            UIRect2D frame = wid->getFrame();
            float    scale = frame.size.width / 109.0f;
            Event   *ev    = new Event("rect");

            wid->setTitle("Play");
            wid->setShow(true);
            // Sole remaining button: centered (the retail variant
            // moves it right; keep toggling idempotent).
            ev->AddFloat(265.0f * scale);
            ev->AddFloat(frame.pos.y);
            ev->AddFloat(frame.size.width);
            ev->AddFloat(frame.size.height);
            wid->ProcessEvent(ev);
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
// creating/logging into the EA profile for stat tracking. That
// screen is removed and stats are local only; this command is
// kept so retail .urc stuffcommands don't error. It records
// the call sign locally and never shows a stat-tracking page.
static void PA_MP_Enlist_f(void)
{
    const char *next = Cvar_VariableString("ui_post_enlist_menu");

    PA_MP_SyncCallSign();
    Cvar_SetValue("ui_enlisted", 0);
    Cvar_SetValue("ui_stat_tracking", 0);
    Cvar_SetValue("ui_stattracking", 0);
    Cbuf_AddText("pa_saveprofile\n");
    if (next && *next && !strstr(next, "wizard_6")) {
        PA_MP_SwapMenu(next);
    } else {
        PA_MP_ShowWelcome("enlist");
    }
    Com_Printf("enlist: no EA account, stats local only\n");
}

// Pre-connect login popup hooks: nothing to log into.
static void PA_MP_PreconnectLogin_f(void)
{
    Com_Printf("preconnect_mohologin: no login required\n");
}

// EXIT button on MP screens: pop the whole MP menu stack back to
// the shell main menu -- the actual menu the player came from,
// not the previous MP tab. Every tab/wizard swap pushes, so the
// stack can be arbitrarily deep. PopMenusTo does it in one go:
// repeated PopMenu calls only ever popped one tab, because
// PopMenu locks the menu system for the outgoing motion time
// and silently no-ops while locked.
static void PA_MP_ExitMenu_f(void)
{
    int   popped;
    Menu *menu;

    UI_DeactiveFloatingWindows();
    popped = menuManager.PopMenusTo("shell_mainmenu");

    menu = menuManager.CurrentMenu();
    if (!menu && menuManager.FindMenu("shell_mainmenu")) {
        // MP was entered without the shell menu underneath
        // (console): land on the main menu, not on no menu.
        menuManager.Unlock(NULL);
        UI_PushMenu("shell_mainmenu");
        menu = menuManager.CurrentMenu();
    }
    Com_Printf(
        "exitMenu: popped %d MP screen(s), now on %s\n",
        popped,
        menu ? menu->m_name.c_str() : "(no menu)"
    );
}

// applySettings (setup_initial Done, setup Enlist): the fields are
// linkcvar-bound already; sync the call sign and persist profile.
static void PA_MP_ApplySettings_f(void)
{
    const char *name = PA_MP_SyncCallSign();

    Cbuf_AddText("pa_saveprofile\n");
    Com_Printf("applySettings: call sign '%s' saved locally\n", name);
}

// Player Setup model picker (ui/mp_background_setup.inc):
// rendermodel Label linkcvar ui_disp_playermodel, name Label
// linkcvar ui_dm_playermodel, Allies/Axis radios linkcvar
// ui_showmodel_allies with checked_command switchDisplayTeam,
// arrows stuffcommand "switchDisplayModel 0/1" (retail exe:
// "Proper usage: switchDisplayModel <0/1> 0 = previous,
// 1 = next"). Roster is the retail MP .hag set in
// models/characters/player (allied_*_mp / axis_*_MP, fps
// variants excluded); defaults allied_marine1_MP /
// axis_marineofficer_MP are the retail exe's own fallbacks.
// The preview Label draws ui_disp_playermodel through the
// normal rendermodel path (.hag loads via the tiki cache).
static int pa_display_index[2] = {-1, -1}; // [allies, axis]

static int PA_MP_DisplayRoster(int allies, char names[][64], int maxNames)
{
    char **filenames;
    int    numfiles;
    int    i;
    int    count = 0;

    filenames = FS_ListFiles("models/characters/player", ".hag", qfalse, &numfiles);
    for (i = 0; i < numfiles && count < maxNames; i++) {
        const char *base = strrchr(filenames[i], '/');
        char        name[64];
        size_t      len;

        base = base ? base + 1 : filenames[i];
        Q_strncpyz(name, base, sizeof(name));
        len = strlen(name);
        if (len > 4 && !Q_stricmp(name + len - 4, ".hag")) {
            name[len - 4] = 0;
            len -= 4;
        }
        if (len > 4 && !Q_stricmp(name + len - 4, "_fps")) {
            continue;
        }
        if (allies ? Q_stricmpn(name, "allied_", 7) : Q_stricmpn(name, "axis_", 5)) {
            continue;
        }
        Q_strncpyz(names[count++], name, 64);
    }
    FS_FreeFileList(filenames);

    // FS order is pak order; sort for a stable cycle.
    for (i = 0; i < count; i++) {
        int j;
        for (j = i + 1; j < count; j++) {
            if (Q_stricmp(names[i], names[j]) > 0) {
                char tmp[64];
                Q_strncpyz(tmp, names[i], sizeof(tmp));
                Q_strncpyz(names[i], names[j], 64);
                Q_strncpyz(names[j], tmp, 64);
            }
        }
    }
    return count;
}

static void PA_MP_ShowDisplayModel(int allies)
{
    static char names[32][64];
    int         count = PA_MP_DisplayRoster(allies, names, 32);
    int         slot  = allies ? 0 : 1;
    const char *fallback = allies ? "allied_marine1_mp" : "axis_marineofficer_MP";
    int         i;

    if (!count) {
        Com_Printf("initDisplayModel: no %s player models in data\n", allies ? "allied" : "axis");
        Cvar_SetValue("ui_model_is_allowed", 0);
        return;
    }

    if (pa_display_index[slot] < 0 || pa_display_index[slot] >= count) {
        const char *cur = Cvar_VariableString(allies ? "dm_playermodel" : "dm_playergermanmodel");

        pa_display_index[slot] = 0;
        for (i = 0; i < count; i++) {
            if (!Q_stricmp(names[i], cur) || !Q_stricmp(names[i], fallback)) {
                pa_display_index[slot] = i;
                if (!Q_stricmp(names[i], cur)) {
                    break;
                }
            }
        }
    }

    Cvar_SetValue("ui_showmodel_allies", allies ? 1 : 0);
    Cvar_Set("ui_disp_playermodel", va("models/characters/player/%s.hag", names[pa_display_index[slot]]));
    Cvar_Set("ui_dm_playermodel", names[pa_display_index[slot]]);
    Cvar_Set("ui_dm_playermodel_temp", names[pa_display_index[slot]]);
    Cvar_Set(allies ? "dm_playermodel" : "dm_playergermanmodel", names[pa_display_index[slot]]);
    Cvar_SetValue("ui_model_is_allowed", 1);
    Com_Printf(
        "displayModel: %s %d/%d %s\n",
        allies ? "allies" : "axis",
        pa_display_index[slot] + 1,
        count,
        names[pa_display_index[slot]]
    );
}

static void PA_MP_InitDisplayModel_f(void)
{
    PA_MP_ShowDisplayModel(Cvar_VariableValue("ui_showmodel_allies") != 0 || !*Cvar_VariableString("ui_showmodel_allies"));
}

static void PA_MP_SwitchDisplayTeam_f(void)
{
    PA_MP_ShowDisplayModel(Cvar_VariableValue("ui_showmodel_allies") != 0);
}

// Player Setup model arrows (mp_background_setup.inc).
static void PA_MP_SwitchDisplayModel_f(void)
{
    static char names[32][64];
    int         allies = Cvar_VariableValue("ui_showmodel_allies") != 0;
    int         slot   = allies ? 0 : 1;
    int         count;
    int         dir;

    if (Cmd_Argc() < 2) {
        Com_Printf("Proper usage:  switchDisplayModel <0/1> 0 = previous, 1 = next\n");
        return;
    }
    dir   = atoi(Cmd_Argv(1)) ? 1 : -1;
    count = PA_MP_DisplayRoster(allies, names, 32);
    if (!count) {
        return;
    }
    if (pa_display_index[slot] < 0) {
        PA_MP_ShowDisplayModel(allies);
    }
    pa_display_index[slot] = (pa_display_index[slot] + dir + count) % count;
    PA_MP_ShowDisplayModel(allies);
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
    Cvar_SetValue("ui_numbots", 0);
    Cvar_SetValue("ui_timelimit", 0);
    Cvar_SetValue("ui_fraglimit", 0);
    Com_Printf("defaultServerSettings: reset\n");
}

/*
====================
Create Game map rotation (wizard page 5 / advanced rotation)

Retail commands the PA .urc files stuff but the absorbed AA code
never had: placedmmapinrotation (wizard page 2 gametype/map
pulldowns), addtorotation / removefromrotation /
moveupinrotation / movedowninrotation (page 5 buttons),
assemblemaplist (Next/Finish), addgametypetorotation and
ui_setgamemode (advanced rotation radio buttons). Without them
the rotation list could not be edited and Finish started FFA
regardless of the selected mode.

Rotation storage is the per-filter ui_maplist_* cvar
(ui_maplist_inv/team/ffa for PA), entries "dm/mp_<name>_inv".
The advanced screen's parallel gametype list is stored in
ui_rotation_gametypes. assemblemaplist copies the rotation to
sv_maplist and makes its first entry ui_dmmap, which is what
ui_startdmmap launches.
====================
*/
static const char *PA_MP_RotationCvarName(void)
{
    const char *filter = Cvar_VariableString("g_maprotation_filter");

    if (!Q_stricmp(filter, "inv")) {
        return "ui_maplist_inv";
    } else if (!Q_stricmp(filter, "team")) {
        return "ui_maplist_team";
    }
    return "ui_maplist_ffa";
}

static UIListBox *PA_MP_FindList(const char *name)
{
    UIWidget *widget = name ? uWinMan.FindWidget(name) : NULL;
    return widget && widget->isSubclassOf(UIListBox) ? static_cast<UIListBox *>(widget) : NULL;
}

// Write a rotation list widget back to its cvar (dm/ prefix kept).
static void PA_MP_StoreRotation(UIListBox *rotation)
{
    str stored;
    int i;

    for (i = 1; i <= rotation->getNumItems(); i++) {
        str text = rotation->getItemText(i);

        if (!strstr(text.c_str(), "/")) {
            stored += "dm/";
        }
        stored += text;
        stored += " ";
    }
    Cvar_Set(PA_MP_RotationCvarName(), stored);
    Com_Printf("pa_mp_rotation: %s = \"%s\"\n", PA_MP_RotationCvarName(), stored.c_str());
}

static void PA_MP_PlaceDMMapInRotation_f(void)
{
    // Gametype or start map changed on wizard page 2: make sure
    // the chosen start map is in the rotation (first), seeding
    // the default all-invasion-maps rotation when empty (the
    // rotation list widget seeds on show; do it here too so the
    // cvar is right even if page 5 is skipped via Finish).
    const char *dmmap = Cvar_VariableString("ui_dmmap");
    const char *cvar  = PA_MP_RotationCvarName();
    str         stored;

    if (!*Cvar_VariableString(cvar)) {
        char **filenames;
        int    numfiles;
        int    i;

        filenames = FS_ListFiles("maps/dm/", ".bsp", qfalse, &numfiles);
        for (i = 0; i < numfiles; i++) {
            char   mapName[256];
            size_t len;

            Q_strncpyz(mapName, filenames[i], sizeof(mapName));
            mapName[strlen(mapName) - 4] = 0;
            len                          = strlen(mapName);
            if (len <= 4 || Q_stricmp(mapName + len - 4, "_inv") || !COM_IsMapValid(mapName)) {
                continue;
            }
            stored += "dm/";
            stored += mapName;
            stored += " ";
        }
        FS_FreeFileList(filenames);
        Cvar_Set(cvar, stored);
    }

    if (*dmmap && !strstr(Cvar_VariableString(cvar), dmmap)) {
        Cvar_Set(cvar, va("%s %s", dmmap, Cvar_VariableString(cvar)));
    }
    Com_Printf("placedmmapinrotation: %s = \"%s\"\n", cvar, Cvar_VariableString(cvar));
}

static void PA_MP_AddToRotation_f(void)
{
    UIListBox *maps     = PA_MP_FindList(Cmd_Argv(1));
    UIListBox *rotation = PA_MP_FindList(Cmd_Argv(2));
    int        item     = maps ? maps->getCurrentItem() : 0;
    int        i;

    if (!maps || !rotation || !item) {
        Com_Printf("addtorotation: select a map first\n");
        return;
    }
    for (i = 1; i <= rotation->getNumItems(); i++) {
        if (!Q_stricmp(rotation->getItemText(i).c_str(), va("dm/%s", maps->getItemText(item).c_str()))) {
            Com_Printf("addtorotation: %s already in rotation\n", maps->getItemText(item).c_str());
            return;
        }
    }
    rotation->AddItem(va("dm/%s", maps->getItemText(item).c_str()), NULL);
    rotation->setCurrentItem(rotation->getNumItems());
    PA_MP_StoreRotation(rotation);
}

static void PA_MP_RemoveFromRotation_f(void)
{
    UIListBox *rotation = PA_MP_FindList(Cmd_Argv(1));
    int        item     = rotation ? rotation->getCurrentItem() : 0;

    if (!rotation || !item) {
        Com_Printf("removefromrotation: select a rotation entry first\n");
        return;
    }
    rotation->DeleteItem(item);
    if (rotation->getNumItems()) {
        rotation->setCurrentItem(item <= rotation->getNumItems() ? item : rotation->getNumItems());
    }
    PA_MP_StoreRotation(rotation);
}

static void PA_MP_MoveInRotation_f(int direction)
{
    UIListBox *rotation = PA_MP_FindList(Cmd_Argv(1));
    int        item     = rotation ? rotation->getCurrentItem() : 0;
    int        other    = item + direction;
    str        text;

    if (!rotation || !item || other < 1 || other > rotation->getNumItems()) {
        return;
    }
    text = rotation->getItemText(item);
    rotation->DeleteItem(item);
    rotation->InsertItem(text, other);
    rotation->setCurrentItem(other);
    PA_MP_StoreRotation(rotation);
}

static void PA_MP_MoveUpInRotation_f(void)
{
    PA_MP_MoveInRotation_f(-1);
}

static void PA_MP_MoveDownInRotation_f(void)
{
    PA_MP_MoveInRotation_f(1);
}

static void PA_MP_AssembleMapList_f(void)
{
    // assemblemaplist <rotation> [gametypelist]: publish the
    // rotation as sv_maplist, first entry becomes the start map.
    UIListBox *rotation = PA_MP_FindList(Cmd_Argv(1));

    if (rotation && rotation->getNumItems()) {
        PA_MP_StoreRotation(rotation);
    }
    PA_MP_PlaceDMMapInRotation_f();
    Cvar_Set("sv_maplist", Cvar_VariableString(PA_MP_RotationCvarName()));
    if (*Cvar_VariableString("sv_maplist")) {
        char first[256];

        Q_strncpyz(first, Cvar_VariableString("sv_maplist"), sizeof(first));
        strtok(first, " ");
        Cvar_Set("ui_dmmap", first);
    }
    Com_Printf(
        "assemblemaplist: sv_maplist = \"%s\", start %s, gametype %d\n",
        Cvar_VariableString("sv_maplist"),
        Cvar_VariableString("ui_dmmap"),
        Cvar_VariableIntegerValue("ui_gametype")
    );
}

static void PA_MP_AddGametypeToRotation_f(void)
{
    // Advanced rotation: stamp the selected gametype onto the
    // parallel gametype list at the rotation's current entry.
    UIListBox *types = PA_MP_FindList(Cmd_Argv(1));
    int        gametype = Cvar_VariableIntegerValue("ui_gametype");
    str        stored;
    int        i;

    if (types) {
        int item = types->getCurrentItem();

        if (item >= 1 && item <= types->getNumItems()) {
            types->DeleteItem(item);
            types->InsertItem(gametype == 6 ? "Invader" : gametype == 2 ? "Team DM" : "Free For All", item);
            types->setCurrentItem(item);
        }
        for (i = 1; i <= types->getNumItems(); i++) {
            str text = types->getItemText(i);
            stored += !Q_stricmp(text.c_str(), "Invader") ? "6 " : !Q_stricmp(text.c_str(), "Team DM") ? "2 " : "1 ";
        }
        Cvar_Set("ui_rotation_gametypes", stored);
    }
    Com_Printf("addgametypetorotation: gametype %d\n", gametype);
}

static void PA_MP_SetGameMode_f(void)
{
    // ui_setgamemode <invader|teamdeathmatch|freeforall> <list>:
    // advanced-rotation radio buttons. Also keeps the wizard
    // filter in step so page 5 lists the same rotation.
    const char *mode = Cmd_Argv(1);
    int         gametype;
    const char *filter;

    if (!Q_stricmp(mode, "invader")) {
        gametype = 6;
        filter   = "inv";
    } else if (!Q_stricmp(mode, "teamdeathmatch")) {
        gametype = 2;
        filter   = "team";
    } else {
        gametype = 1;
        filter   = "ffa";
    }
    Cvar_SetValue("ui_gametype", gametype);
    Cvar_Set("g_maprotation_filter", filter);
    PA_MP_PlaceDMMapInRotation_f();
    Com_Printf("ui_setgamemode: %s (ui_gametype %d, filter %s)\n", mode, gametype, filter);
}

/*
====================
Server-setup selections (wizard + advanced)

Every pulldown/checkbox/slider/field on the create screens binds
a ui_* cvar. Without registered defaults those cvars were empty:
value labels beside the pulldowns drew blank, restriction sliders
sat at 0, and Start clamped maxclients to 1. Register the retail
defaults (archived, so a user's picks persist) and implement the
remaining stuffed commands the screens use.
====================
*/
static void PA_MP_ServerDefaults(void)
{
    static const struct {
        const char *name;
        const char *value;
    } defaults[] = {
        {"ui_maxclients", "16"},          {"ui_timelimit", "0"},
        {"ui_numbots", "0"},
        {"ui_fraglimit", "0"},            {"ui_gametype", "6"},
        {"ui_dmmap", "dm/mp_airfield_inv"}, {"g_maprotation_filter", "inv"},
        {"ui_dedicated", "0"},            {"ui_teamdamage", "0"},
        {"ui_teamautobalance", "0"},      {"ui_voting", "1"},
        {"ui_votemajority", "51"},        {"ui_mutespectators", "0"},
        {"ui_use_all_skins", "0"},        {"ui_healthdrop", "0"},
        {"ui_effectscontroller", "0"},    {"ui_stattracking", "0"},
        {"ui_stat_tracking", "0"},        {"sv_communitypublic", "0"},
        {"ui_pure", "0"},
        {"ui_direct_download", "0"},      {"ui_welcomemessage", ""},
        {"ui_ablegroupname", "Allies"},   {"ui_bakergroupname", "Axis"},
        {"ui_spawnmultiple", "-1"},       {"ui_warmup_interval", "0"},
        {"ui_spawnadvancementdelay", "0"}, {"ui_nodamage", "0"},
        {"ui_team_spawn_interval", "0"},  {"ui_inactivespectate", "0"},
        {"ui_inactivekick", "0"},         {"ui_teamkillwarning", "0"},
        {"ui_teamkillkick", "0"},         {"ui_kickduration", "0"},
        {"ui_noclasses", "0"},            {"ui_percent_soldier", "100"},
        {"ui_percent_medic", "100"},      {"ui_percent_demolitions", "100"},
        {"ui_percent_munitions", "100"},  {"ui_percent_closerange", "100"},
        {"ui_percent_rifle", "100"},      {"ui_percent_smg", "100"},
        {"ui_percent_machinegun", "100"}, {"ui_percent_sniperrifle", "100"},
        {"ui_pingrestrict", "0"},         {"ui_minteambonus", "0"},
        {"ui_maxteambonus", "0"},         {"ui_minkills", "0"},
        {"ui_maxkills", "0"},             {"ui_mintimeonline", "0"},
        {"ui_maxtimeonline", "0"},        {"ui_kickrestrict", "0"},
        {NULL, NULL}
    };
    int i;

    for (i = 0; defaults[i].name; i++) {
        Cvar_Get(defaults[i].name, defaults[i].value, CVAR_ARCHIVE);
    }
}

// verify_class_restrictions / verify_weapon_restrictions <cvar>
// [value]: restriction sliders stuff this on every change; keep
// the percentage in range.
static void PA_MP_VerifyRestrictions_f(void)
{
    const char *cvar = Cmd_Argv(1);
    int         value;

    if (!*cvar) {
        return;
    }
    value = Cmd_Argc() > 2 ? atoi(Cmd_Argv(2)) : Cvar_VariableIntegerValue(cvar);
    if (value < 0) {
        value = 0;
    } else if (value > 100) {
        value = 100;
    }
    Cvar_SetValue(cvar, value);
}

static void PA_MP_DefaultRestrictions_f(void)
{
    static const char *percents[] = {
        "ui_percent_soldier", "ui_percent_medic", "ui_percent_demolitions",
        "ui_percent_munitions", "ui_percent_closerange", "ui_percent_rifle",
        "ui_percent_smg", "ui_percent_machinegun", "ui_percent_sniperrifle", NULL
    };
    int i;

    for (i = 0; percents[i]; i++) {
        Cvar_SetValue(percents[i], 100);
    }
    Cvar_SetValue("ui_noclasses", 0);
    Cvar_SetValue("ui_pingrestrict", 0);
    Com_Printf("defaultrestrictions: reset\n");
}

static void PA_MP_ClearRotationList_f(void)
{
    UIListBox *list = PA_MP_FindList(Cmd_Argv(1));

    if (list) {
        while (list->getNumItems()) {
            list->DeleteItem(1);
        }
    }
    if (Cmd_Argc() > 1 && strstr(Cmd_Argv(1), "Gametype")) {
        Cvar_Set("ui_rotation_gametypes", "");
    } else {
        Cvar_Set(PA_MP_RotationCvarName(), "");
    }
    Com_Printf("clearrotationlist: %s cleared\n", Cmd_Argv(1));
}

static void PA_MP_DefaultRotation_f(void)
{
    // defaultrotation <rotation> <gametypelist>: reseed the
    // all-invasion-maps rotation and refresh both lists.
    Cvar_Set(PA_MP_RotationCvarName(), "");
    PA_MP_PlaceDMMapInRotation_f();
    Cbuf_AddText("widgetcommand advancedRotation RefreshRotationList\n");
    Cbuf_AddText("widgetcommand advancedRotationGametype RefreshGametypeRotationList\n");
    Com_Printf("defaultrotation: reseeded\n");
}

static void PA_MP_AddLocalizedStringToRotation_f(void)
{
    // Swap Teams marker row in the rotation/gametype lists.
    UIListBox *list = PA_MP_FindList(Cmd_Argv(2));

    if (list) {
        list->AddItem(strstr(Cmd_Argv(1), "Dashes") ? "-----" : "Swap Teams", NULL);
        list->setCurrentItem(list->getNumItems());
    }
    Com_Printf("addlocalizedstringtorotation: %s\n", Cmd_Argv(1));
}

static void PA_MP_NoBackend_f(void)
{
    // launchbrowser / applymods / ui_switch_*_on: EA services and
    // the mod-download backend are gone; log instead of
    // "Unknown command" so the screens stay usable.
    Com_Printf("%s: not available (EA backend gone)\n", Cmd_Argv(0));
}

// Advanced Mod Browser widgets: no mod backend, but the screen
// must render and its radio/checkbox selections must work.
class UIModInfoBox : public UILabel
{
public:
    CLASS_PROTOTYPE(UIModInfoBox);
    UIModInfoBox() {}
    void SetDirectDownload(Event *ev)
    {
        Cvar_SetValue("ui_direct_download", ev->GetInteger(1));
    }
};

Event EV_ModInfoBox_SetDirectDownload("setdirectdownload", EV_DEFAULT, "i", "mode", "Mod download mode");

CLASS_DECLARATION(UILabel, UIModInfoBox, NULL) {
    {&EV_ModInfoBox_SetDirectDownload, &UIModInfoBox::SetDirectDownload},
    {NULL, NULL}
};

class UIModBrowser : public UIListBox
{
public:
    CLASS_PROTOTYPE(UIModBrowser);
    UIModBrowser() {}
    void SetDescBox(Event *ev) {}
    void RefreshModList(Event *ev) {}
};

Event EV_ModBrowser_SetDescBox("setdescbox", EV_DEFAULT, "s", "name", "Description box widget");
Event EV_ModBrowser_Refresh("refreshmodlist", EV_DEFAULT, NULL, NULL, "Refresh mod list");

CLASS_DECLARATION(UIListBox, UIModBrowser, NULL) {
    {&EV_ModBrowser_SetDescBox, &UIModBrowser::SetDescBox},
    {&EV_ModBrowser_Refresh,    &UIModBrowser::RefreshModList},
    {NULL, NULL}
};

/*
====================
Team / class / weapon select (retail PA menus)

Pak5 ships the full retail flow: ui/dm_teamselect.urc
(Dm_SelectTeam), ui/inv_teamselect.urc (Inv_SelectTeam),
ui/dm_combatclassselect[_axis].urc (SelectCombatClass[_axis]:
combatclassselect + secondaryselect + classselectiondone on
Start) and ui/dm_primaryselect[_axis].urc
(SelectPrimaryWeapon[_axis], weapon list only).  The engine
and cgame still ask for the Allied Assault names (SelectTeam /
ObjSelectTeam / SelectPrimaryWeapon), so UI_PushMenu
translates them here when PA data is mounted, the same way
the scoreboard names are translated.  FFA auto-join is
server-side and unchanged; SelectFFAModel is already the
retail PA menu name.

The menus bind cvars retail's engine maintained
(com_groupalliesname/axisname, cg_*_side_string,
cg_teamautobalance, ui_enable_<class>, ui_desc,
ui_combatclass_desc, ui_grenade_count); seed them on show so
buttons are enabled and labels are not blank.  Note our
enabledcvar only tests != 0 (retail's extra range arguments
are not modelled), hence cg_teamautobalance 1 here regardless
of the server autobalance setting -- team balance is still
enforced server-side on join_team.
====================
*/
const char *CL_PA_MP_TranslateSelectMenu(const char *name)
{
    if (!menuManager.FindMenu("shell_mainmenu")) {
        return NULL; /* Allied Assault data: keep AA menus */
    }
    int gametype = Cvar_VariableIntegerValue("g_gametype");
    if (!Q_stricmp(name, "SelectTeam") || !Q_stricmp(name, "ObjSelectTeam")) {
        const char *pa = gametype == 6 ? "Inv_SelectTeam" : "Dm_SelectTeam";
        return menuManager.FindMenu(pa) ? pa : NULL;
    }
    if (!Q_stricmp(name, "SelectPrimaryWeapon")) {
        const char *pa = Cvar_VariableIntegerValue("ui_player_team_axis")
                             ? "SelectCombatClass_axis"
                             : "SelectCombatClass";
        return menuManager.FindMenu(pa) ? pa : NULL;
    }
    if (!Q_stricmp(name, "SelectPrimaryWeapon_axis")
        || !Q_stricmp(name, "SelectPrimaryWeapon_german")) {
        return menuManager.FindMenu("SelectCombatClass_axis")
                   ? "SelectCombatClass_axis"
                   : NULL;
    }
    return NULL;
}

void CL_PA_MP_ApplySelectMenu(const char *name)
{
    static const char *selectMenus[] = {
        "Dm_SelectTeam", "Inv_SelectTeam", "SelectTeam", "SelectFFAModel",
        "SelectCombatClass", "SelectCombatClass_axis",
        "SelectPrimaryWeapon", "SelectPrimaryWeapon_axis", NULL
    };
    bool isSelect = false;
    for (int i = 0; selectMenus[i]; i++) {
        if (!Q_stricmp(name, selectMenus[i])) {
            isSelect = true;
            break;
        }
    }
    if (!isSelect || !menuManager.FindMenu("shell_mainmenu")) {
        return;
    }
    const char *allies = Cvar_VariableString("ui_ablegroupname");
    const char *axis   = Cvar_VariableString("ui_bakergroupname");
    Cvar_Set("com_groupalliesname", *allies ? allies : "Allies");
    Cvar_Set("com_groupaxisname", *axis ? axis : "Axis");
    Cvar_Set("cg_allied_side_string", "Allies");
    Cvar_Set("cg_axis_side_string", "Axis");
    Cvar_SetValue("cg_teamautobalance", 1);
    /* All four classes selectable; ui_percent_* restriction
       percentages from the create wizard are not enforced
       yet (server records the class either way). */
    Cvar_SetValue("ui_enable_infantry", 1);
    Cvar_SetValue("ui_enable_corpsman", 1);
    Cvar_SetValue("ui_enable_engineer", 1);
    Cvar_SetValue("ui_enable_ammotech", 1);
    if (!*Cvar_VariableString("ui_combatclass_desc")) {
        Cvar_Set("ui_combatclass_desc", "infantry");
    }
    /* Weapon description key must belong to this side's
       linkstring table, or the label draws the raw key. */
    if (!Q_stricmp(name, "SelectCombatClass_axis")
        || !Q_stricmp(name, "SelectPrimaryWeapon_axis")) {
        Cvar_Set("ui_desc", "japan44");
    } else if (!Q_stricmp(name, "SelectCombatClass")
               || !Q_stricmp(name, "SelectPrimaryWeapon")) {
        Cvar_Set("ui_desc", "garand");
    }
    if (!*Cvar_VariableString("ui_grenade_count")) {
        Cvar_Set("ui_grenade_count", "2");
    }
    /* Selected highlight: the class/weapon buttons' selectedshader
       was never turned on. Seed it from the last click
       (ui_pa_sel_class/ui_pa_sel_weapon, set in
       UIButtonBase::Action), defaulting to infantry + the side's
       first listed gun (garand/japan44, matching ui_desc above
       and the server's Start-with-no-click default). A stored
       weapon from the other side is not in this menu, so it
       falls back to the default. */
    {
        Menu       *menu       = menuManager.FindMenu(name);
        const char *selClass   = Cvar_VariableString("ui_pa_sel_class");
        const char *selWeapon  = Cvar_VariableString("ui_pa_sel_weapon");
        const char *defWeapon  = (!Q_stricmp(name, "SelectCombatClass_axis")
                                  || !Q_stricmp(name, "SelectPrimaryWeapon_axis"))
                                     ? "japan44"
                                     : "garand";
        bool        weaponSeen = false;
        int         i;

        if (!*selClass) {
            selClass = "infantry";
        }
        if (menu) {
            for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
                str cmd = menu->m_itemlist.ObjectAt(i)->getCommand();
                if (!Q_stricmp(cmd.c_str(), va("secondaryselect %s", selWeapon))) {
                    weaponSeen = true;
                }
            }
            if (!weaponSeen) {
                selWeapon = defWeapon;
            }
            for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
                UIWidget *wid = menu->m_itemlist.ObjectAt(i);
                str       cmd = wid->getCommand();

                if (!Q_stricmp(cmd.c_str(), va("combatclassselect %s", selClass))
                    || !Q_stricmp(cmd.c_str(), va("secondaryselect %s", selWeapon))) {
                    wid->setSelected(true);
                } else if (!Q_stricmpn(cmd.c_str(), "combatclassselect ", 18)
                           || !Q_stricmpn(cmd.c_str(), "secondaryselect ", 16)) {
                    wid->setSelected(false);
                }
            }
        }
    }
    Com_Printf("pa_select: menu %s gametype %i axis %i\n", name,
               Cvar_VariableIntegerValue("g_gametype"),
               Cvar_VariableIntegerValue("ui_player_team_axis"));
}

/*====================
CL_PA_MP_ApplyEscMenu

Esc menu (dm_mainmohpa), its Options submenu (mp_options) and
the exit dialog (dm_areyousure), on show.

dm_mainmohpa/mp_options declare a 150x300 container but author
200x400 of content (background 0,0,200,400, buttons to y 275),
so AlignPosition centring the declared size left the panel
off-centre by (200-150)/2, (400-300)/2 authored px (+52/+104
physical at 1920x1080). Resize the container to the content
size and realign; children are container-relative and the
resize is in current-scale terms, so re-shows and vid_restart
stay idempotent.

dm_areyousure's Confirm label ("Return to Base?", Shell:
ConfirmLoadShell) is authored 267,402,108x16 -- about 120px
of text in a 108px centred rect, so it clipped/shifted.
Widen/recentre to 237,402,168x16 (same centre x 321); the
string is untouched.
====================*/
void CL_PA_MP_ApplyEscMenu(const char *name)
{
    Menu *menu;

    if (!menuManager.FindMenu("shell_mainmenu")) {
        return; /* Allied Assault data */
    }
    if (!Q_stricmp(name, "dm_mainmohpa") || !Q_stricmp(name, "mp_options")) {
        menu = menuManager.FindMenu(name);
        if (menu) {
            UIWidget *container = menu->GetContainerWidget();
            if (container) {
                UIRect2D frame = container->getFrame();
                float    scale = container->getVirtualScale()[0];

                if (scale > 0) {
                    frame.size.width  = 200.0f * scale;
                    frame.size.height = 400.0f * scale;
                    container->setFrame(frame);
                    container->Realign();
                }
            }
        }
    } else if (!Q_stricmp(name, "dm_areyousure")) {
        menu = menuManager.FindMenu(name);
        if (menu) {
            UIWidget *confirm = menu->GetNamedWidget("Confirm");
            if (confirm) {
                float  scale = confirm->getVirtualScale()[0];
                Event *ev    = new Event("rect");

                ev->AddFloat(237.0f * scale);
                ev->AddFloat(402.0f * scale);
                ev->AddFloat(168.0f * scale);
                ev->AddFloat(16.0f * scale);
                confirm->ProcessEvent(ev);
            }
        }
    }
}

/* uidescselect: hover/mouseaway command in the class menus.
   "uidescselect <weapon>" shows that weapon's name/description
   (ui_desc linkstring table in the .urc); bare "uidescselect"
   is the backpack button; "uidescselect <cvar> <fromcvar>"
   restores a description cvar from the selected value. */
static void PA_MP_UiDescSelect_f(void)
{
    if (Cmd_Argc() > 2) {
        const char *value = Cvar_VariableString(Cmd_Argv(2));
        if (*value) {
            Cvar_Set(Cmd_Argv(1), value);
        }
    } else if (Cmd_Argc() > 1) {
        Cvar_Set("ui_desc", Cmd_Argv(1));
    } else {
        const char *cls = Cvar_VariableString("ui_combatclass_desc");
        Cvar_Set("ui_desc", va("backpack_%s", *cls ? cls : "infantry"));
    }
}


/*
====================
Medals tab: Allied/Axis rank & medals, local only

Retail commands the .urc stuffs but nothing implemented:
showmedals <0/1> (Allied/Axis radio buttons), describemedal
<0-9> (medal hover: 0-4 Allied, 5-9 Axis), and the medal
click stuffcommand (altmenuwidgetcommand + pushmenu
mp_medals_viewer). User decision: medal clicks do not open
the viewer submenu -- a click just describes the medal, same
as hover. The Allied/Axis buttons toggle which side's five
medals show and which local rank is listed.

Rank is local storage only (pa_rank_allied / pa_rank_axis,
archived, 0-16 into the retail MOHO:AlliedRankN /
MOHO:AxisRankN names in the CSF). Retail rank/medal earning
was EA stat tracking; no earning thresholds ship in the held
data (CSF medal text is historical description only), so
nothing here invents criteria or grants medals/rank -- the
stored rank is displayed, and ui_medals_message says the
medals are not earned yet rather than faking a collection.
====================
*/
static const char *paAlliedRanks[] = {
    "Private", "Private 1st Class", "Corporal", "Sergeant",
    "Platoon Sergeant", "Gunnery Sergeant", "Sergeant Major",
    "2nd Lieutenant", "1st Lieutenant", "Captain", "Major",
    "Lieutenant Colonel", "Colonel", "Brigadier General",
    "Major General", "Lieutenant General", "General",
};
static const char *paAxisRanks[] = {
    "Nito-Hei", "Itto-Hei", "Joto-Hei", "Heicho", "Gocho",
    "Gunso", "Socho", "Juni", "Shoi", "Chui", "Taii",
    "Shosa", "Chusa", "Taisa", "Shosho", "Chujo", "Taisho",
};

static void PA_MP_DescribeMedal(int which)
{
    const char *nameKey, *descKey;

    if (which < 0 || which > 9) {
        Com_Printf("Usage: describemedal <which>\n");
        return;
    }
    if (which < 5) {
        // Retail key really is MedalNameAllisdN (sic).
        nameKey = va("SHELL:MedalNameAllisd%d", which + 1);
        descKey = va("SHELL:MedalDescAllied%d", which + 1);
    } else {
        nameKey = va("SHELL:MedalNameAxis%d", which - 4);
        descKey = va("SHELL:MedalDescAxis%d", which - 4);
    }
    Cvar_Set("ui_medal_name", Sys_LV_CL_ConvertString(nameKey));
    Cvar_Set("ui_medal_desc", Sys_LV_CL_ConvertString(descKey));
}

static void PA_MP_DescribeMedal_f(void)
{
    if (Cmd_Argc() <= 1) {
        Com_Printf("Usage: describemedal <which>\n");
        return;
    }
    PA_MP_DescribeMedal(atoi(Cmd_Argv(1)));
}

void CL_PA_MP_ApplyMedals(void)
{
    Menu *menu = menuManager.FindMenu("mp_medals");
    int   i, axis, rank;

    Cvar_Get("ui_showmedals", "0", CVAR_ARCHIVE);
    Cvar_Get("pa_rank_allied", "0", CVAR_ARCHIVE);
    Cvar_Get("pa_rank_axis", "0", CVAR_ARCHIVE);
    axis = Cvar_VariableIntegerValue("ui_showmedals") ? 1 : 0;
    rank = Cvar_VariableIntegerValue(axis ? "pa_rank_axis" : "pa_rank_allied");
    if (rank < 0) {
        rank = 0;
    } else if (rank > 16) {
        rank = 16;
    }
    Cvar_Set("ui_player_rank", axis ? paAxisRanks[rank] : paAlliedRanks[rank]);
    Cvar_Set("ui_medals_message", Sys_LV_CL_ConvertString("SHELL:NoMedalsMessage"));
    if (!menu) {
        return;
    }
    for (i = 1; i <= menu->m_itemlist.NumObjects(); i++) {
        UIWidget   *wid  = menu->m_itemlist.ObjectAt(i);
        const char *name = wid->getName();
        bool        isAxisMedal = !strnicmp(name, "axis", 4);
        bool        isAlliedMedal = !strnicmp(name, "allied", 6);

        if (!isAxisMedal && !isAlliedMedal) {
            continue;
        }
        // Click describes, never opens the viewer submenu.
        {
            static const char *medalNames[] = {
                "alliedExpertRifle", "alliedUnitCitation", "alliedSilverStar",
                "alliedMarineCorps", "alliedNavyService", "axisSharpShooter",
                "axisRisingSun", "axisSacredTreasure", "axisRibbon", "axisKite",
            };
            int m;
            for (m = 0; m < 10; m++) {
                if (!Q_stricmp(name, medalNames[m])) {
                    wid->LinkCommand(va("describemedal %d", m));
                    break;
                }
            }
        }
        if (isAxisMedal == (axis != 0)) {
            wid->Enable();
            wid->setShow(true);
        } else {
            wid->Disable();
            wid->setShow(false);
        }
    }
    PA_MP_DescribeMedal(axis ? 5 : 0);
    Com_Printf("pa_mp: medals %s, rank %s (local)\n",
               axis ? "Axis" : "Allied", Cvar_VariableString("ui_player_rank"));
}

static void PA_MP_ShowMedals_f(void)
{
    if (Cmd_Argc() <= 1) {
        Com_Printf("Usage: showmedals <0/1>\n");
        return;
    }
    Cvar_SetValue("ui_showmedals", atoi(Cmd_Argv(1)) ? 1 : 0);
    CL_PA_MP_ApplyMedals();
}


/*
====================
PA callvote menu helpers (retail dm_voice_commands_voting*)

The voting .urc tree stuffs fixed "callvote <cvar> <value>"
commands for most options (server side: Player::CallVote),
but the map and kick submenus are paged lists the engine
fills: cachemaplist scans maps/dm, dm_voting_map_page_inc/
dec + dm_voting_map_choose_item <1-8> walk it, and the
dm_voting_kick_* trio does the same over connected clients.
Retail strings: titles "~%d - %s", choices stuff
"callvote map dm/%s" / "callvote clientkick %d", page in
dm_voting_map_page / dm_voting_kick_page, item cvars
dm_voting_map_item%d / dm_voting_kick_item%d.
====================
*/
#define PA_VOTE_PAGE_ITEMS 8
#define PA_VOTE_MAX_MAPS   128

static char pa_voteMaps[PA_VOTE_MAX_MAPS][64];
static int  pa_voteNumMaps = 0;
static int  pa_voteKickClients[64];
static int  pa_voteNumKick = 0;
static int  pa_voteMapShown = 0;
static int  pa_voteKickShown = 0;

static void PA_VoteCacheMapList(void)
{
    char **filenames;
    int    numfiles;
    int    i, j;

    pa_voteNumMaps = 0;
    filenames      = FS_ListFiles("maps/dm/", ".bsp", qfalse, &numfiles);
    for (i = 0; i < numfiles && pa_voteNumMaps < PA_VOTE_MAX_MAPS; i++) {
        char   mapName[64];
        size_t len;

        Q_strncpyz(mapName, filenames[i], sizeof(mapName));
        len = strlen(mapName);
        if (len > 4 && !Q_stricmp(mapName + len - 4, ".bsp")) {
            mapName[len - 4] = 0;
        }
        if (!COM_IsMapValid(mapName)) {
            continue;
        }
        for (j = 0; j < pa_voteNumMaps; j++) {
            if (!Q_stricmp(pa_voteMaps[j], mapName)) {
                break;
            }
        }
        if (j < pa_voteNumMaps) {
            continue; /* same map in several paks */
        }
        Q_strncpyz(pa_voteMaps[pa_voteNumMaps], mapName, sizeof(pa_voteMaps[0]));
        pa_voteNumMaps++;
    }
    FS_FreeFileList(filenames);
    Com_Printf("cachemaplist: %d maps in maps/dm\n", pa_voteNumMaps);
}

static void PA_VoteRefreshItems(const char *pageCvar, int page, int count,
                                const char *itemCvarFmt)
{
    int i;

    /* retail page cvar holds the NEXT page to show: the
       voting menu presets it to 0 and the submenu entry
       stuffs page_inc, which must display page 0 first */
    Cvar_SetValue(pageCvar, page + 1);
    for (i = 1; i <= PA_VOTE_PAGE_ITEMS; i++) {
        int       idx   = page * PA_VOTE_PAGE_ITEMS + (i - 1);
        UIWidget *wid   = uWinMan.FindWidget(va("item%d", i));
        char      title[128];

        if (idx < count) {
            if (!Q_stricmp(pageCvar, "dm_voting_map_page")) {
                Com_sprintf(title, sizeof(title), "~%d - %s", i, pa_voteMaps[idx]);
                Cvar_Set(va(itemCvarFmt, i), pa_voteMaps[idx]);
            } else {
                const char *name = Info_ValueForKey(
                    CL_ConfigString(CS_PLAYERS + pa_voteKickClients[idx]), "name");
                Com_sprintf(title, sizeof(title), "~%d - %s", i, name);
                Cvar_SetValue(va(itemCvarFmt, i), pa_voteKickClients[idx]);
            }
        } else {
            title[0] = 0;
            Cvar_Set(va(itemCvarFmt, i), "");
        }
        if (wid) {
            wid->setTitle(title);
        }
    }
}

static void PA_VoteMapPage(int delta)
{
    int page;
    int maxPage;

    if (!pa_voteNumMaps) {
        PA_VoteCacheMapList();
    }
    maxPage = pa_voteNumMaps > 0 ? (pa_voteNumMaps - 1) / PA_VOTE_PAGE_ITEMS : 0;
    /* inc shows the preset/next page, dec shows the one
       before the last shown */
    page = delta > 0 ? Cvar_VariableIntegerValue("dm_voting_map_page")
                     : pa_voteMapShown - 1;
    if (page > maxPage) {
        page = 0; /* NextPage wraps, retail menu has no end stop */
    }
    if (page < 0) {
        page = maxPage;
    }
    pa_voteMapShown = page;
    PA_VoteRefreshItems("dm_voting_map_page", page, pa_voteNumMaps, "dm_voting_map_item%d");
    Com_Printf("dm_voting_map_page %d/%d (%d maps)\n", page, maxPage, pa_voteNumMaps);
}

static void PA_VoteKickPage(int delta)
{
    int page;
    int maxPage;
    int i;

    pa_voteNumKick = 0;
    for (i = 0; i < MAX_CLIENTS && pa_voteNumKick < 64; i++) {
        const char *info = CL_ConfigString(CS_PLAYERS + i);
        const char *name = info ? Info_ValueForKey(info, "name") : "";

        if (!name || !*name || i == cl.snap.ps.clientNum) {
            continue;
        }
        pa_voteKickClients[pa_voteNumKick++] = i;
    }
    maxPage = pa_voteNumKick > 0 ? (pa_voteNumKick - 1) / PA_VOTE_PAGE_ITEMS : 0;
    page    = delta > 0 ? Cvar_VariableIntegerValue("dm_voting_kick_page")
                        : delta < 0 ? pa_voteKickShown - 1
                                    : pa_voteKickShown;
    if (page > maxPage) {
        page = delta == 0 ? maxPage : 0;
    }
    if (page < 0) {
        page = maxPage;
    }
    pa_voteKickShown = page;
    PA_VoteRefreshItems("dm_voting_kick_page", page, pa_voteNumKick, "dm_voting_kick_item%d");
    Com_Printf("dm_voting_kick_page %d/%d (%d clients)\n", page, maxPage, pa_voteNumKick);
}

static void PA_MP_CacheMapList_f(void)
{
    PA_VoteCacheMapList();
}

static void PA_MP_VotingMapPageInc_f(void)
{
    PA_VoteMapPage(1);
}

static void PA_MP_VotingMapPageDec_f(void)
{
    PA_VoteMapPage(-1);
}

static void PA_MP_VotingMapChooseItem_f(void)
{
    int item = atoi(Cmd_Argv(1));
    int idx  = pa_voteMapShown * PA_VOTE_PAGE_ITEMS + (item - 1);

    if (!pa_voteNumMaps) {
        PA_VoteCacheMapList();
    }
    if (item < 1 || item > PA_VOTE_PAGE_ITEMS || idx < 0 || idx >= pa_voteNumMaps) {
        Com_Printf("Item %d is not an option\n", item);
        return;
    }
    Com_Printf("dm_voting_map_choose_item %d: callvote map dm/%s\n", item, pa_voteMaps[idx]);
    Cbuf_AddText(va("callvote map dm/%s\n", pa_voteMaps[idx]));
}

static void PA_MP_VotingKickPageInc_f(void)
{
    PA_VoteKickPage(1);
}

static void PA_MP_VotingKickPageDec_f(void)
{
    PA_VoteKickPage(-1);
}

static void PA_MP_VotingKickChooseItem_f(void)
{
    int item = atoi(Cmd_Argv(1));
    int idx;

    /* refresh first so the page the menu shows is the page
       the choice indexes (clients may have come/gone) */
    PA_VoteKickPage(0);
    idx = pa_voteKickShown * PA_VOTE_PAGE_ITEMS + (item - 1);
    if (item < 1 || item > PA_VOTE_PAGE_ITEMS || idx < 0 || idx >= pa_voteNumKick) {
        Com_Printf("Item %d is not an option\n", item);
        return;
    }
    Com_Printf("dm_voting_kick_choose_item %d: callvote clientkick %d\n",
               item, pa_voteKickClients[idx]);
    Cbuf_AddText(va("callvote clientkick %d\n", pa_voteKickClients[idx]));
}

void CL_PA_MP_InitCommands(void)
{
    // Name-only login page by default; 0 = retail EA login page.
    Cvar_Get("name_only_login", "1", CVAR_ARCHIVE);
    PA_MP_ServerDefaults();
    // Local stats only: an archived stat-tracking 1 from the
    // removed enlist screen must not resurrect it.
    Cvar_SetValue("ui_stat_tracking", 0);
    Cvar_SetValue("ui_stattracking", 0);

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
    Cmd_AddCommand("switchDisplayModel", PA_MP_SwitchDisplayModel_f);
    Cmd_AddCommand("switchDisplayTeam", PA_MP_SwitchDisplayTeam_f);
    Cmd_AddCommand("placedmmapinrotation", PA_MP_PlaceDMMapInRotation_f);
    Cmd_AddCommand("addtorotation", PA_MP_AddToRotation_f);
    Cmd_AddCommand("removefromrotation", PA_MP_RemoveFromRotation_f);
    Cmd_AddCommand("moveupinrotation", PA_MP_MoveUpInRotation_f);
    Cmd_AddCommand("movedowninrotation", PA_MP_MoveDownInRotation_f);
    Cmd_AddCommand("assemblemaplist", PA_MP_AssembleMapList_f);
    Cmd_AddCommand("addgametypetorotation", PA_MP_AddGametypeToRotation_f);
    Cmd_AddCommand("ui_setgamemode", PA_MP_SetGameMode_f);
    Cmd_AddCommand("defaultServerSettings", PA_MP_DefaultServerSettings_f);
    Cmd_AddCommand("defaultoptions", PA_MP_DefaultServerSettings_f);
    Cmd_AddCommand("verify_class_restrictions", PA_MP_VerifyRestrictions_f);
    Cmd_AddCommand("verify_weapon_restrictions", PA_MP_VerifyRestrictions_f);
    Cmd_AddCommand("defaultrestrictions", PA_MP_DefaultRestrictions_f);
    Cmd_AddCommand("clearrotationlist", PA_MP_ClearRotationList_f);
    Cmd_AddCommand("defaultrotation", PA_MP_DefaultRotation_f);
    Cmd_AddCommand("addlocalizedstringtorotation", PA_MP_AddLocalizedStringToRotation_f);
    Cmd_AddCommand("launchbrowser", PA_MP_NoBackend_f);
    Cmd_AddCommand("applymods", PA_MP_NoBackend_f);
    Cmd_AddCommand("ui_switch_punkbuster_on", PA_MP_NoBackend_f);
    Cmd_AddCommand("ui_switch_stattracking_on", PA_MP_NoBackend_f);
    // Retail class-menu hover descriptions (client-side only;
    // combatclassselect/secondaryselect/classselectiondone
    // deliberately stay unregistered here so they forward to
    // the server, like join_team).
    Cmd_AddCommand("uidescselect", PA_MP_UiDescSelect_f);
    Cmd_AddCommand("showmedals", PA_MP_ShowMedals_f);
    // PA callvote paged map/kick lists (dm_voice_commands_voting*)
    Cmd_AddCommand("cachemaplist", PA_MP_CacheMapList_f);
    Cmd_AddCommand("dm_voting_map_page_inc", PA_MP_VotingMapPageInc_f);
    Cmd_AddCommand("dm_voting_map_page_dec", PA_MP_VotingMapPageDec_f);
    Cmd_AddCommand("dm_voting_map_choose_item", PA_MP_VotingMapChooseItem_f);
    Cmd_AddCommand("dm_voting_kick_page_inc", PA_MP_VotingKickPageInc_f);
    Cmd_AddCommand("dm_voting_kick_page_dec", PA_MP_VotingKickPageDec_f);
    Cmd_AddCommand("dm_voting_kick_choose_item", PA_MP_VotingKickChooseItem_f);
    Cmd_AddCommand("describemedal", PA_MP_DescribeMedal_f);

    // Find Game server browser: LAN + direct IP/bookmarks, master
    // placeholder, no login (cl_pa_browser.cpp).
    extern void CL_PA_Browser_InitCommands(void);
    CL_PA_Browser_InitCommands();
}
