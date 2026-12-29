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

// cl_pa_browser.cpp : Pacific Assault Find Game server browser.
//
// Retail screens (pak5/pak9 ui/mp_findgame_*.urc):
//   basic (Custom Play): InstantAction filters + one found server,
//     Refresh / Find Another / Play, direct-IP field, Bookmark,
//     "Server List" button to the vet screen. Handled in
//     cl_instantAction.cpp (LAN mode for the basicFindIA widget).
//   vet / vet_expanded (Server List): ServerBrowser list with
//     ServerInfo + PlayerInfo boxes, FilterSet DynamicPulldown,
//     Filters / Refresh / Bookmark / Play (joingame) buttons, and a
//     hidden 0x0 FAKKServerList the retail widget relied on.
//   mp_filters: FilterList + ui_hide_* checkboxes + ui_max_ping.
//
// None of ServerBrowser / ServerInfo / PlayerInfo / DynamicPulldown
// / FilterList existed in this codebase, so the vet screen rendered
// as empty boxes and the list never populated.
//
// What works now, with no account/login of any kind:
//   * LAN browse: broadcast getinfo scan (CL_LocalServers_f, ports
//     PORT_SERVER..+3) merged into the list as replies arrive.
//   * The local listen server (when hosting) is listed too.
//   * Direct IP + bookmarks: pa_bookmarks (archived, ";" separated
//     host[:port] list) merged into the list; Bookmark toggles the
//     selected server (or the ia_ip field on the basic screen).
//   * Join: Play button / double-click / Enter connects to the
//     selected server; selection fills ServerInfo and queries
//     getstatus for the PlayerInfo box.
//   * Filters: ui_hide_empty/full/invader/tdm/ffa + ui_max_ping.
//
// Internet master: retail used GameSpy (gamename "mohpa") behind
// the EA login. cl_pa_master.cpp implements the GameSpy master
// protocol (TCP list + UDP status query) against the pa_master_*
// cvars, no login. 333networks serves mohaa/mohaas/mohaab today
// but not mohpa yet, so the default master will honestly report
// no mohpa servers (or reject the query) until a community
// master serves it; LAN, bookmarks and direct IP keep working
// either way, and no results are faked.

#include "cl_ui.h"
#include "cl_pa_browser.h"
#include "cl_pa_master.h"
#include "cl_pa_social.h"
#include "../uilib/uilistctrl.h"
#include "../uilib/uipulldownmenucontainer.h"

#include <vector>

// Defined in cl_uilangame.cpp ("joingame").
extern Event EV_LANGame_JoinGame;

struct PABrowserServer {
    str  name;
    str  map;
    str  gametype;
    str  address;     // display host:port
    str  joinAddress; // what CL_Connect gets
    int  clients;
    int  maxClients;
    int  ping; // -1 unknown
    int  gameType;
    bool bookmark;
    bool local; // own listen server
    bool needpass;
    bool dedicated;
    bool pure;
    str  source; // LAN / Internet / Bookmark / This server
};

static std::vector<PABrowserServer> g_servers;
static int                          g_selected    = -1;
static int                          g_version     = 0; // bumped on rebuild/selection
static bool                         g_scanning    = false;
static int                          g_scanStart   = 0;
static int                          g_lastLanCount = -1;
static str                          g_status;

static void PA_Browser_SetStatus(const char *status)
{
    g_status = status;
    Cvar_Set("pa_browser_status", status);
    Cvar_Set("dm_serverstatus", status);
    Cvar_Set("cl_langamerefreshstatus", status);
}

static void PA_Browser_Defaults(void)
{
    Cvar_Get("pa_bookmarks", "", CVAR_ARCHIVE);
    Cvar_Get("pa_browser_status", "", 0);
    // Internet master (cl_pa_master.cpp): no login.
    CL_PA_Master_Defaults();
    // Filter screen cvars (mp_filters.urc checkboxes/pulldown).
    Cvar_Get("ui_filter_set_name", "LAN Servers", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_invader", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_tdm", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_ffa", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_demo", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_locked", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_empty", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_full", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_non_dedicated", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_pure", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_restricted", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_modded", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_tracked", "0", CVAR_ARCHIVE);
    Cvar_Get("ui_hide_internet", "1", CVAR_ARCHIVE);
    Cvar_Get("ui_max_ping", "0", CVAR_ARCHIVE);
    // Basic screen (InstantAction) filter/found cvars.
    Cvar_Get("ia_servername", "", CVAR_ARCHIVE);
    Cvar_Get("ia_gametype", "0", CVAR_ARCHIVE);
    Cvar_Get("ia_map", "no_preference", CVAR_ARCHIVE);
    Cvar_Get("ia_maxplayers", "0", CVAR_ARCHIVE);
    Cvar_Get("ia_ping", "0", CVAR_ARCHIVE);
    Cvar_Get("ia_ip", "", CVAR_ARCHIVE);
    Cvar_Get("ia_servername_found", "", 0);
    Cvar_Get("ia_gametype_found", "", 0);
    Cvar_Get("ia_map_found", "", 0);
    Cvar_Get("ia_players_found", "", 0);
    Cvar_Get("ia_ping_found", "", 0);
}

static bool PA_Browser_IsBookmarked(const char *address)
{
    const char *list = Cvar_VariableString("pa_bookmarks");
    str         needle = va(";%s;", address);
    str         haystack = va(";%s;", list);

    return strstr(haystack.c_str(), needle.c_str()) != NULL;
}

static void PA_Browser_SetBookmarked(const char *address, bool bookmark)
{
    std::vector<str> kept;
    const char      *list = Cvar_VariableString("pa_bookmarks");
    char             buf[1024];
    char            *tok;
    str              out;
    size_t           i;

    Q_strncpyz(buf, list, sizeof(buf));
    for (tok = strtok(buf, ";"); tok; tok = strtok(NULL, ";")) {
        if (Q_stricmp(tok, address)) {
            kept.push_back(tok);
        }
    }
    if (bookmark) {
        kept.push_back(address);
    }
    for (i = 0; i < kept.size(); i++) {
        if (i) {
            out += ";";
        }
        out += kept[i];
    }
    Cvar_Set("pa_bookmarks", out.c_str());
}

static bool PA_Browser_Filtered(const PABrowserServer& server)
{
    int maxPing = Cvar_VariableIntegerValue("ui_max_ping");

    // "Bookmarks" filter set means bookmarks only (it used to
    // refresh the full list, so the set did nothing).
    if (!Q_stricmp(Cvar_VariableString("ui_filter_set_name"), "Bookmarks")
        && !server.bookmark && !server.local) {
        return true;
    }
    if (server.bookmark || server.local) {
        return false; // explicit entries always show
    }
    if (Cvar_VariableIntegerValue("ui_hide_internet")
        && !Q_stricmp(server.source.c_str(), "Internet")) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_locked") && server.needpass) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_non_dedicated") && !server.dedicated) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_pure") && server.pure) {
        return true;
    }
    // ui_hide_demo/modded/restricted/tracked: servers advertise
    // no such fields (retail GameSpy rules carried none either),
    // so those checkboxes remain no-ops rather than hiding all.
    if (Cvar_VariableIntegerValue("ui_hide_empty") && server.clients <= 0) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_full") && server.maxClients > 0
        && server.clients >= server.maxClients) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_invader") && server.gameType == 6) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_tdm") && server.gameType == 2) {
        return true;
    }
    if (Cvar_VariableIntegerValue("ui_hide_ffa") && server.gameType == 1) {
        return true;
    }
    if (maxPing > 0 && server.ping > maxPing) {
        return true;
    }
    return false;
}

// Merge LAN replies + bookmarks + own listen server into g_servers.
static void PA_Browser_Rebuild(void)
{
    str selectedAddress;
    int i;

    if (g_selected >= 0 && g_selected < (int)g_servers.size()) {
        selectedAddress = g_servers[g_selected].address;
    }
    g_servers.clear();

    // Own listen server first, so a host can see/join their game
    // even where broadcast loopback does not come back.
    if (Cvar_VariableIntegerValue("sv_running")
        && Cvar_VariableIntegerValue("g_gametype") != 0) {
        PABrowserServer server;

        server.name       = Cvar_VariableString("sv_hostname");
        if (!server.name.length()) {
            server.name = "Local Server";
        }
        server.name += " (this server)";
        server.map        = Cvar_VariableString("mapname");
        server.gametype   = Cvar_VariableString("g_gametypestring");
        server.address    = va("127.0.0.1:%d", Cvar_VariableIntegerValue("net_port"));
        server.joinAddress = "localhost";
        server.clients    = -1;
        server.maxClients = Cvar_VariableIntegerValue("sv_maxclients");
        server.ping       = 0;
        server.gameType   = Cvar_VariableIntegerValue("g_gametype");
        server.bookmark   = false;
        server.local      = true;
        server.needpass   = *Cvar_VariableString("password") != 0;
        server.dedicated  = Cvar_VariableIntegerValue("dedicated") != 0;
        server.pure       = Cvar_VariableIntegerValue("sv_pure") != 0;
        server.source     = "This server";
        g_servers.push_back(server);
    }

    for (i = 0; i < cls.numlocalservers; i++) {
        const serverInfo_t& info = cls.localServers[i];
        PABrowserServer     server;

        server.name        = info.hostName[0] ? info.hostName : "(unnamed server)";
        server.map         = info.mapName;
        server.gametype    = info.gameTypeString;
        server.address     = NET_AdrToStringwPort(info.adr);
        server.joinAddress = server.address;
        server.clients     = info.clients;
        server.maxClients  = info.maxClients;
        server.ping        = info.ping;
        server.gameType    = info.gameType;
        server.bookmark    = PA_Browser_IsBookmarked(server.address.c_str());
        server.local       = false;
        server.needpass    = info.needpass;
        server.dedicated   = info.dedicated;
        server.pure        = info.pure;
        server.source      = "LAN";
        // Directed loopback getinfo also answers for our own
        // listen server, already listed first.
        if (!g_servers.empty() && g_servers[0].local
            && !Q_stricmp(g_servers[0].address.c_str(), server.address.c_str())) {
            continue;
        }
        if (!PA_Browser_Filtered(server)) {
            g_servers.push_back(server);
        }
    }

    // Internet master results (real replies only; dedup vs LAN).
    {
        const std::vector<PAInternetServer>& internet = CL_PA_Master_Servers();
        size_t                               j;

        for (j = 0; j < internet.size(); j++) {
            bool            found = false;
            size_t          k;
            PABrowserServer server;

            for (k = 0; k < g_servers.size(); k++) {
                if (!Q_stricmp(g_servers[k].address.c_str(), internet[j].address.c_str())
                    || !Q_stricmp(
                           g_servers[k].joinAddress.c_str(), internet[j].joinAddress.c_str()
                       )) {
                    found = true;
                    break;
                }
            }
            if (found) {
                continue;
            }
            server.name        = internet[j].name.c_str();
            server.map         = internet[j].map.c_str();
            server.gametype    = internet[j].gametype.c_str();
            server.address     = internet[j].address.c_str();
            server.joinAddress = internet[j].joinAddress.c_str();
            server.clients     = internet[j].clients;
            server.maxClients  = internet[j].maxClients;
            server.ping        = internet[j].ping;
            server.gameType    = internet[j].gameType;
            server.bookmark    = PA_Browser_IsBookmarked(server.address.c_str());
            server.local       = false;
            server.needpass    = internet[j].needpass;
            server.dedicated   = internet[j].dedicated;
            server.pure        = internet[j].pure;
            server.source      = "Internet";
            if (!PA_Browser_Filtered(server)) {
                g_servers.push_back(server);
            }
        }
    }

    // Bookmarks that did not answer the LAN scan (direct-IP entries).
    {
        char  buf[1024];
        char *tok;

        Q_strncpyz(buf, Cvar_VariableString("pa_bookmarks"), sizeof(buf));
        for (tok = strtok(buf, ";"); tok; tok = strtok(NULL, ";")) {
            bool found = false;
            size_t j;

            for (j = 0; j < g_servers.size(); j++) {
                if (!Q_stricmp(g_servers[j].address.c_str(), tok)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                PABrowserServer server;

                server.name        = "Bookmarked server";
                server.map         = "-";
                server.gametype    = "-";
                server.address     = tok;
                server.joinAddress = tok;
                server.clients     = -1;
                server.maxClients  = -1;
                server.ping        = -1;
                server.gameType    = 0;
                server.bookmark    = true;
                server.local       = false;
                server.needpass    = false;
                server.dedicated   = false;
                server.pure        = false;
                server.source      = "Bookmark";
                g_servers.push_back(server);
            }
        }
    }

    g_selected = -1;
    for (i = 0; i < (int)g_servers.size(); i++) {
        if (selectedAddress.length()
            && !Q_stricmp(g_servers[i].address.c_str(), selectedAddress.c_str())) {
            g_selected = i;
            break;
        }
    }
    if (g_selected < 0 && !g_servers.empty()) {
        g_selected = 0;
    }
    g_version++;
    Com_Printf(
        "pa_browser: %d server(s) listed (%d LAN, %d Internet), selected %d\n",
        (int)g_servers.size(),
        cls.numlocalservers,
        (int)CL_PA_Master_Servers().size(),
        g_selected
    );
}

void CL_PA_Browser_Refresh(void)
{
    PA_Browser_Defaults();
    // LAN broadcast scan; replies land in cls.localServers.
    CL_LocalServers_f();
    // Directed getinfo to bookmarks + loopback server ports:
    // broadcast does not reliably loop back to a dedicated
    // server on this machine, and a bookmarked server off the
    // LAN (or on a nonstandard port) was never queried at
    // all -- it listed forever as "Bookmarked server - -".
    // Replies take the same CL_ServerInfoPacket path while
    // pingUpdateSource is AS_LOCAL.
    {
        const char *message = "\377\377\377\377\x02getinfo xxx";
        char        buf[1024];
        char       *tok;
        int         j;

        for (j = 0; j < NUM_SERVER_PORTS; j++) {
            netadr_t to;
            if (NET_StringToAdr(va("127.0.0.1:%d", PORT_SERVER + j), &to, NA_UNSPEC)) {
                NET_SendPacket(NS_CLIENT, strlen(message), message, to);
            }
        }
        Q_strncpyz(buf, Cvar_VariableString("pa_bookmarks"), sizeof(buf));
        for (tok = strtok(buf, ";"); tok; tok = strtok(NULL, ";")) {
            netadr_t to;
            if (NET_StringToAdr(tok, &to, NA_UNSPEC)) {
                NET_SendPacket(NS_CLIENT, strlen(message), message, to);
                NET_SendPacket(NS_CLIENT, strlen(message), message, to);
            }
        }
    }
    // Internet master query (no login); results merge in Rebuild
    // as CL_PA_Master_Poll reports them. Skipped when the filter
    // hides Internet servers or pa_master_enabled is 0.
    CL_PA_Master_Start();
    g_scanning     = true;
    g_scanStart    = cls.realtime;
    g_lastLanCount = -1;
    PA_Browser_Rebuild();
    PA_Browser_SetStatus(
        va("Searching LAN... %s", CL_PA_Master_Status())
    );
    Com_Printf("pa_browser: LAN scan started; %s\n", CL_PA_Master_Status());
}

// Poll scan progress; called from the browser widget Draw.
static void PA_Browser_Poll(void)
{
    if (CL_PA_Master_Poll()) {
        PA_Browser_Rebuild();
        if (!g_scanning) {
            PA_Browser_SetStatus(CL_PA_Master_Status());
        }
    }
    if (!g_scanning) {
        return;
    }
    if (cls.numlocalservers != g_lastLanCount) {
        g_lastLanCount = cls.numlocalservers;
        PA_Browser_Rebuild();
    }
    if (cls.realtime - g_scanStart > 3000 && !CL_PA_Master_Active()) {
        g_scanning = false;
        PA_Browser_Rebuild();
        if (g_servers.empty()) {
            PA_Browser_SetStatus(
                va("No servers found. Host a game, bookmark an IP, or Refresh. (%s)",
                   CL_PA_Master_Status())
            );
        } else {
            PA_Browser_SetStatus(
                va("%d server(s) found. Select one and click Play. (%s)",
                   (int)g_servers.size(), CL_PA_Master_Status())
            );
        }
        Com_Printf("pa_browser: scan done, %s\n", g_status.c_str());
    }
}

void CL_PA_Browser_Frame(void)
{
    PA_Browser_Poll();
}

static const PABrowserServer *PA_Browser_Selected(void)
{
    if (g_selected < 0 || g_selected >= (int)g_servers.size()) {
        return NULL;
    }
    return &g_servers[g_selected];
}

static void PA_Browser_JoinSelected(void)
{
    const PABrowserServer *server = PA_Browser_Selected();
    const char            *ip     = Cvar_VariableString("ia_ip");

    if (!server && ip && *ip) {
        Com_Printf("pa_browser: joining direct IP %s\n", ip);
        UI_SetReturnMenuToCurrent();
        CL_Connect(ip, netadrtype_t::NA_UNSPEC);
        return;
    }
    if (!server) {
        PA_Browser_SetStatus("No server selected. Refresh, or enter an IP on Custom Play.");
        Com_Printf("pa_browser: join with no server selected\n");
        return;
    }
    if (server->needpass && !server->local) {
        const char *pw = Cvar_VariableString("ui_server_password");
        if (pw && *pw) {
            Cvar_Set("password", pw);
        } else if (!*Cvar_VariableString("password")) {
            PA_Browser_SetStatus(
                "That server is password-protected: set ui_server_password (Create page 1 field) or password in console, then Play."
            );
            Com_Printf("pa_browser: join locked %s with no password set\n", server->address.c_str());
            return;
        }
    }
    Com_Printf(
        "pa_browser: joining %s (%s, %s)\n",
        server->address.c_str(),
        server->name.c_str(),
        server->map.c_str()
    );
    UI_SetReturnMenuToCurrent();
    CL_Connect(server->joinAddress.c_str(), netadrtype_t::NA_UNSPEC);
}

static void PA_Browser_ToggleBookmark(void)
{
    const PABrowserServer *server = PA_Browser_Selected();
    const char            *ip     = Cvar_VariableString("ia_ip");
    str                    address;

    if (server && !server->local) {
        address = server->address;
    } else if (ip && *ip) {
        address = ip;
        if (!strchr(address.c_str(), ':')) {
            address += va(":%d", PORT_SERVER);
        }
    }
    if (!address.length()) {
        PA_Browser_SetStatus("Select a server or enter an IP to bookmark it.");
        return;
    }
    bool now = !PA_Browser_IsBookmarked(address.c_str());

    PA_Browser_SetBookmarked(address.c_str(), now);
    Com_Printf("pa_browser: %s %s\n", now ? "bookmarked" : "unbookmarked", address.c_str());
    PA_Browser_SetStatus(va("%s %s", now ? "Bookmarked" : "Removed bookmark", address.c_str()));
    PA_Browser_Rebuild();
}

// ------------------------------------------------------------------
// List item
// ------------------------------------------------------------------

class PABrowserItem : public UIListCtrlItem
{
    str m_strings[6];

public:
    int m_serverIndex; // g_servers index, -1 for info rows
    PABrowserItem(const PABrowserServer& server, int serverIndex)
        : m_serverIndex(serverIndex)
    {
        m_strings[0] = server.bookmark && !server.local
            ? str(va("* %s", server.name.c_str()))
            : server.name;
        m_strings[1] = server.map;
        m_strings[2] = server.clients >= 0
            ? va("%d/%d", server.clients, server.maxClients)
            : va("-/%d", server.maxClients > 0 ? server.maxClients : 0);
        m_strings[3] = server.gametype;
        m_strings[4] = server.ping >= 0 ? str(va("%d", server.ping)) : str("-");
        m_strings[5] = server.address;
    }
    PABrowserItem(const char *a, const char *b)
        : m_serverIndex(-1)
    {
        m_strings[0] = a;
        m_strings[1] = b;
    }

    griditemtype_t getListItemType(int) const override
    {
        return griditemtype_t::TYPE_STRING;
    }
    int getListItemValue(int i) const override
    {
        return atoi(m_strings[i].c_str());
    }
    str getListItemString(int i) const override
    {
        return m_strings[i];
    }
    void DrawListItem(int, const UIRect2D&, bool, UIFont *) override {}
    qboolean IsHeaderEntry() const override
    {
        return qfalse;
    }
};

// Accept-and-ignore handlers for the retail colour/layout props.
class PABrowserListBase : public UIListCtrl
{
protected:
    void IgnoreProp(Event *) {}
    void SetHeaderFontProp(Event *ev)
    {
        setHeaderFont(ev->GetString(1));
    }
    void SetRowColors(Event *ev)
    {
        // colorroweven/colorrowtext land here via distinct events;
        // approximate with the list background/foreground.
        UColor color(ev->GetFloat(1), ev->GetFloat(2), ev->GetFloat(3), ev->GetFloat(4));

        if (!Q_stricmp(ev->getName(), "colorrowtext")) {
            setForegroundColor(color);
        } else if (!Q_stricmp(ev->getName(), "colorroweven")) {
            setBackgroundColor(color, true);
        }
    }
};

static Event EV_PA_HeaderBorderSize("headerbordersize", EV_DEFAULT, "f", "size", "Header border");
static Event EV_PA_ColorHeaderBox("colorheaderbox", EV_DEFAULT, "ffff", "r g b a", "Header colour");
static Event EV_PA_ColorHeaderBoxText("colorheaderboxtext", EV_DEFAULT, "ffff", "r g b a", "Header text colour");
static Event EV_PA_ColorRowOdd("colorrowodd", EV_DEFAULT, "ffff", "r g b a", "Odd row colour");
static Event EV_PA_ColorRowEven("colorroweven", EV_DEFAULT, "ffff", "r g b a", "Even row colour");
static Event EV_PA_ColorRowText("colorrowtext", EV_DEFAULT, "ffff", "r g b a", "Row text colour");
static Event EV_PA_ColorRowSelected("colorrowselected", EV_DEFAULT, "ffff", "r g b a", "Selected row colour");
static Event EV_PA_ColorRowSelectedText(
    "colorrowselectedtext", EV_DEFAULT, "ffff", "r g b a", "Selected row text colour"
);
static Event EV_PA_SetHeaderFont("setheaderfont", EV_DEFAULT, "s", "font", "Header font");
static Event EV_PA_InfoWidget("infowidget", EV_DEFAULT, "s", "name", "Server info widget");
static Event EV_PA_NetBrowser("netbrowser", EV_DEFAULT, "s", "name", "Hidden FAKK list");
static Event EV_PA_PlayerInfoWidget("playerinfowidget", EV_DEFAULT, "s", "name", "Player info widget");
static Event EV_PA_Refresh("refresh", EV_DEFAULT, NULL, NULL, "Refresh server list");
static Event EV_PA_Bookmark("bookmark", EV_DEFAULT, NULL, NULL, "Bookmark selected server");

// ------------------------------------------------------------------
// ServerBrowser (browserShort / browserTall)
// ------------------------------------------------------------------

class UIServerBrowser : public PABrowserListBase
{
    int m_seenVersion;

public:
    CLASS_PROTOTYPE(UIServerBrowser);
    UIServerBrowser()
        : m_seenVersion(-1)
    {
        Connect(this, EV_UIListBase_ItemDoubleClicked, EV_UIListBase_ItemDoubleClicked);
        Connect(this, EV_UIListBase_ItemSelected, EV_UIListBase_ItemSelected);
        AllowActivate(true);
    }

    void UpdateUIElement(void) override
    {
        float width = getClientFrame().size.width;

        if (width <= 0) {
            width = 574;
        }
        RemoveAllColumns();
        AddColumn("Server Name", 0, width * 0.30f, false, false);
        AddColumn("Map", 1, width * 0.20f, false, false);
        AddColumn("Players", 2, width * 0.10f, true, true);
        AddColumn("Game Type", 3, width * 0.16f, false, false);
        AddColumn("Ping", 4, width * 0.08f, true, false);
        AddColumn("Address", 5, width * 0.16f, false, false);
        setHeaderFont("Arial-12");
        m_seenVersion = -1;
        SyncItems();
        uWinMan.ActivateControl(this);
    }

    void SyncItems(void)
    {
        size_t i;

        DeleteAllItems();
        for (i = 0; i < g_servers.size(); i++) {
            AddItem(new PABrowserItem(g_servers[i], (int)i));
        }
        // Header clicks sort m_itemlist in place, so row number
        // is NOT g_servers index after a sort. Re-apply the sort
        // and highlight by stored server index, or Play joined
        // whichever server happened to sit at that row.
        SortByLastSortColumn();
        if (g_selected >= 0) {
            m_currentItem = 0;
            for (i = 1; i <= (size_t)getNumItems(); i++) {
                PABrowserItem *item = static_cast<PABrowserItem *>(GetItem((int)i));
                if (item && item->m_serverIndex == g_selected) {
                    m_currentItem = (int)i;
                    break;
                }
            }
        }
        m_seenVersion = g_version;
    }

    void Draw(void) override
    {
        PA_Browser_Poll();
        if (m_seenVersion != g_version) {
            SyncItems();
        }
        UIListCtrl::Draw();
    }

    void SelectServer(Event *)
    {
        int item = getCurrentItem();

        if (item >= 1 && item <= getNumItems()) {
            PABrowserItem *row = static_cast<PABrowserItem *>(GetItem(item));
            if (!row || row->m_serverIndex < 0
                || row->m_serverIndex >= (int)g_servers.size()) {
                return;
            }
            g_selected = row->m_serverIndex;
            g_version++;
            Com_Printf(
                "pa_browser: selected %s (%s)\n",
                g_servers[g_selected].address.c_str(),
                g_servers[g_selected].name.c_str()
            );
        }
    }

    void JoinServer(Event *)
    {
        SelectServer(NULL);
        PA_Browser_JoinSelected();
    }

    void Refresh(Event *)
    {
        CL_PA_Browser_Refresh();
    }

    void Bookmark(Event *)
    {
        SelectServer(NULL);
        PA_Browser_ToggleBookmark();
    }

    qboolean KeyEvent(int key, unsigned int time) override
    {
        switch (key) {
        case K_ENTER:
        case K_KP_ENTER:
            JoinServer(NULL);
            return qtrue;
        case K_UPARROW:
            if (getCurrentItem() > 1) {
                TrySelectItem(getCurrentItem() - 1);
                SelectServer(NULL);
            }
            return qtrue;
        case K_DOWNARROW:
            if (getCurrentItem() < getNumItems()) {
                TrySelectItem(getCurrentItem() + 1);
                SelectServer(NULL);
            }
            return qtrue;
        default:
            return UIListBase::KeyEvent(key, time);
        }
    }
};

CLASS_DECLARATION(UIListCtrl, UIServerBrowser, NULL) {
    {&EV_UIListBase_ItemSelected,      &UIServerBrowser::SelectServer},
    {&EV_UIListBase_ItemDoubleClicked, &UIServerBrowser::JoinServer  },
    {&EV_LANGame_JoinGame,             &UIServerBrowser::JoinServer  },
    {&EV_PA_Refresh,                   &UIServerBrowser::Refresh     },
    {&EV_PA_Bookmark,                  &UIServerBrowser::Bookmark    },
    {&EV_PA_InfoWidget,                &UIServerBrowser::IgnoreProp  },
    {&EV_PA_NetBrowser,                &UIServerBrowser::IgnoreProp  },
    {&EV_PA_HeaderBorderSize,          &UIServerBrowser::IgnoreProp  },
    {&EV_PA_ColorHeaderBox,            &UIServerBrowser::IgnoreProp  },
    {&EV_PA_ColorHeaderBoxText,        &UIServerBrowser::IgnoreProp  },
    {&EV_PA_ColorRowOdd,               &UIServerBrowser::IgnoreProp  },
    {&EV_PA_ColorRowEven,              &UIServerBrowser::SetRowColors},
    {&EV_PA_ColorRowText,              &UIServerBrowser::SetRowColors},
    {&EV_PA_ColorRowSelected,          &UIServerBrowser::IgnoreProp  },
    {&EV_PA_ColorRowSelectedText,      &UIServerBrowser::IgnoreProp  },
    {&EV_PA_SetHeaderFont,             &UIServerBrowser::SetHeaderFontProp},
    {NULL,                             NULL                          }
};

// ------------------------------------------------------------------
// ServerInfo / PlayerInfo boxes under the list
// ------------------------------------------------------------------

class UIServerInfo : public PABrowserListBase
{
    int m_seenVersion;

public:
    CLASS_PROTOTYPE(UIServerInfo);
    UIServerInfo()
        : m_seenVersion(-1)
    {
        AllowActivate(true);
    }

    void UpdateUIElement(void) override
    {
        float width = getClientFrame().size.width;

        if (width <= 0) {
            width = 269;
        }
        RemoveAllColumns();
        AddColumn("Server", 0, width * 0.36f, false, false);
        AddColumn("Info", 1, width * 0.64f, false, false);
        setHeaderFont("Arial-12");
        m_seenVersion = -1;
        SyncItems();
    }

    void SyncItems(void)
    {
        const PABrowserServer *server = PA_Browser_Selected();

        DeleteAllItems();
        if (!server) {
            AddItem(new PABrowserItem("Status", g_status.length() ? g_status.c_str() : "No server selected"));
            AddItem(new PABrowserItem("Master", CL_PA_Master_Status()));
        } else {
            AddItem(new PABrowserItem("Name", server->name.c_str()));
            AddItem(new PABrowserItem("Map", server->map.c_str()));
            AddItem(new PABrowserItem("Game Type", server->gametype.c_str()));
            AddItem(new PABrowserItem(
                "Players",
                server->clients >= 0 ? va("%d / %d", server->clients, server->maxClients)
                                     : va("- / %d", server->maxClients > 0 ? server->maxClients : 0)
            ));
            AddItem(new PABrowserItem("Ping", server->ping >= 0 ? va("%d", server->ping) : "-"));
            AddItem(new PABrowserItem("Address", server->address.c_str()));
            AddItem(new PABrowserItem("Source", server->source.c_str()));
            AddItem(new PABrowserItem("Password", server->needpass ? "Required" : "None"));
            AddItem(new PABrowserItem("Dedicated", server->dedicated ? "Yes" : "No"));
        }
        m_seenVersion = g_version;
    }

    void Draw(void) override
    {
        if (m_seenVersion != g_version) {
            SyncItems();
        }
        UIListCtrl::Draw();
    }
};

CLASS_DECLARATION(UIListCtrl, UIServerInfo, NULL) {
    {&EV_PA_PlayerInfoWidget,     &UIServerInfo::IgnoreProp       },
    {&EV_PA_HeaderBorderSize,     &UIServerInfo::IgnoreProp       },
    {&EV_PA_ColorHeaderBox,       &UIServerInfo::IgnoreProp       },
    {&EV_PA_ColorHeaderBoxText,   &UIServerInfo::IgnoreProp       },
    {&EV_PA_ColorRowOdd,          &UIServerInfo::IgnoreProp       },
    {&EV_PA_ColorRowEven,         &UIServerInfo::SetRowColors     },
    {&EV_PA_ColorRowText,         &UIServerInfo::SetRowColors     },
    {&EV_PA_ColorRowSelected,     &UIServerInfo::IgnoreProp       },
    {&EV_PA_ColorRowSelectedText, &UIServerInfo::IgnoreProp       },
    {&EV_PA_SetHeaderFont,        &UIServerInfo::SetHeaderFontProp},
    {NULL,                        NULL                            }
};

class UIPlayerInfo : public PABrowserListBase
{
    int m_seenVersion;
    int m_queryTries;
    int m_lastQuery;
    str m_queriedAddress;

public:
    CLASS_PROTOTYPE(UIPlayerInfo);
    UIPlayerInfo()
        : m_seenVersion(-1)
        , m_queryTries(0)
        , m_lastQuery(0)
    {
        AllowActivate(true);
    }

    void UpdateUIElement(void) override
    {
        float width = getClientFrame().size.width;

        if (width <= 0) {
            width = 303;
        }
        RemoveAllColumns();
        AddColumn("Player", 0, width * 0.72f, false, false);
        AddColumn("Ping", 1, width * 0.28f, true, false);
        setHeaderFont("Arial-12");
        m_seenVersion = -1;
        SyncItems();
    }

    void SyncItems(void)
    {
        const PABrowserServer *server = PA_Browser_Selected();

        DeleteAllItems();
        if (!server) {
            AddItem(new PABrowserItem("No server selected", ""));
        } else if (server->clients == 0) {
            AddItem(new PABrowserItem("No players yet", ""));
        } else {
            AddItem(new PABrowserItem("Querying players...", ""));
        }
        m_seenVersion    = g_version;
        m_queryTries     = 0;
        m_lastQuery      = 0;
        m_queriedAddress = server ? server->joinAddress : "";
    }

    void Draw(void) override
    {
        const PABrowserServer *server = PA_Browser_Selected();

        if (m_seenVersion != g_version) {
            SyncItems();
        }
        // getstatus for the player list, a few tries per selection.
        if (server && server->clients != 0 && m_queryTries < 4
            && cls.realtime - m_lastQuery > 2000) {
            char status[4096];

            m_lastQuery = cls.realtime;
            m_queryTries++;
            if (CL_ServerStatus(server->joinAddress.c_str(), status, sizeof(status))) {
                // status = infostring, then ping "name" player lines
                char *players = strchr(status, '\\');
                int   count   = 0;

                DeleteAllItems();
                if (players) {
                    char *save = NULL;
                    char *tok;

                    // Skip the infostring (first separated chunk is
                    // key/value pairs; player lines contain a quote).
                    for (tok = strtok_r(players, "\\", &save); tok;
                         tok = strtok_r(NULL, "\\", &save)) {
                        int   ping = 0;
                        char *quote = strchr(tok, '"');

                        if (!quote || sscanf(tok, "%d", &ping) != 1) {
                            continue;
                        }
                        char *end = strchr(quote + 1, '"');

                        if (end) {
                            *end = 0;
                        }
                        AddItem(new PABrowserItem(quote + 1, va("%d", ping)));
                        count++;
                    }
                }
                if (!count) {
                    AddItem(new PABrowserItem("No players yet", ""));
                }
                m_queryTries = 4;
                Com_Printf("pa_browser: player list for %s: %d\n", server->address.c_str(), count);
            }
        }
        UIListCtrl::Draw();
    }
};

CLASS_DECLARATION(UIListCtrl, UIPlayerInfo, NULL) {
    {&EV_PA_HeaderBorderSize,     &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_ColorHeaderBox,       &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_ColorHeaderBoxText,   &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_ColorRowOdd,          &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_ColorRowEven,         &UIPlayerInfo::SetRowColors     },
    {&EV_PA_ColorRowText,         &UIPlayerInfo::SetRowColors     },
    {&EV_PA_ColorRowSelected,     &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_ColorRowSelectedText, &UIPlayerInfo::IgnoreProp       },
    {&EV_PA_SetHeaderFont,        &UIPlayerInfo::SetHeaderFontProp},
    {NULL,                        NULL                            }
};

// ------------------------------------------------------------------
// FilterSet DynamicPulldown + mp_filters FilterList
// ------------------------------------------------------------------

class UIDynamicPulldown : public UIPulldownMenuContainer
{
public:
    CLASS_PROTOTYPE(UIDynamicPulldown);
    UIDynamicPulldown() {}

    void FrameInitialized(void) override
    {
        UIPulldownMenuContainer::FrameInitialized();
        // Filter sets: LAN, Internet master (no login), bookmarks.
        // Selecting any of them refreshes.
        ClearPopups();
        AddChoice("LAN Servers", "set ui_filter_set_name \"LAN Servers\"; set ui_hide_internet 1; pa_browser_refresh");
        AddChoice(
            "Internet",
            "set ui_filter_set_name \"Internet\"; set ui_hide_internet 0; pa_browser_refresh"
        );
        AddChoice("Bookmarks", "set ui_filter_set_name Bookmarks; pa_browser_refresh");
    }

private:
    void AddChoice(const char *text, const char *command)
    {
        Event *ev = new Event("addpopup");

        ev->AddString("MENU");
        ev->AddString(text);
        ev->AddString("command");
        ev->AddString(command);
        ProcessEvent(ev);
    }
};

CLASS_DECLARATION(UIPulldownMenuContainer, UIDynamicPulldown, NULL) {
    {NULL, NULL}
};

static Event EV_PA_SaveFilterSet("savefilterset", EV_DEFAULT, NULL, NULL, "Save filter set");
static Event EV_PA_DeleteFilterSet("deletefilterset", EV_DEFAULT, NULL, NULL, "Delete filter set");

class UIFilterList : public UIListBox
{
public:
    CLASS_PROTOTYPE(UIFilterList);
    UIFilterList() {}

    void FrameInitialized(void) override
    {
        UIListBox::FrameInitialized();
        if (!getNumItems()) {
            AddItem("LAN Servers", "set ui_filter_set_name \"LAN Servers\"");
            AddItem("Internet", "set ui_filter_set_name \"Internet\"; set ui_hide_internet 0");
            AddItem("Bookmarks", "set ui_filter_set_name Bookmarks");
            setCurrentItem(1);
        }
    }

    void SaveFilterSet(Event *)
    {
        // The ui_hide_* cvars are archived, so the current set is
        // already persisted under ui_filter_set_name.
        Com_Printf(
            "pa_browser: filter set '%s' saved (archived cvars)\n",
            Cvar_VariableString("ui_filter_set_name")
        );
    }

    void DeleteFilterSet(Event *)
    {
        Cvar_Set("ui_filter_set_name", "LAN Servers");
        Cvar_SetValue("ui_hide_empty", 0);
        Cvar_SetValue("ui_hide_full", 0);
        Cvar_SetValue("ui_hide_invader", 0);
        Cvar_SetValue("ui_hide_tdm", 0);
        Cvar_SetValue("ui_hide_ffa", 0);
        Cvar_SetValue("ui_max_ping", 0);
        Com_Printf("pa_browser: filter set reset to LAN Servers defaults\n");
    }
};

CLASS_DECLARATION(UIListBox, UIFilterList, NULL) {
    {&EV_PA_SaveFilterSet,   &UIFilterList::SaveFilterSet  },
    {&EV_PA_DeleteFilterSet, &UIFilterList::DeleteFilterSet},
    {NULL,                   NULL                          }
};

// ------------------------------------------------------------------
// Console commands
// ------------------------------------------------------------------

static void PA_Browser_Refresh_f(void)
{
    CL_PA_Browser_Refresh();
}

static void PA_Browser_Join_f(void)
{
    if (Cmd_Argc() > 1) {
        Com_Printf("pa_browser: joining %s\n", Cmd_Argv(1));
        UI_SetReturnMenuToCurrent();
        CL_Connect(Cmd_Argv(1), netadrtype_t::NA_UNSPEC);
        return;
    }
    PA_Browser_JoinSelected();
}

static void PA_Browser_Add_f(void)
{
    str address;

    if (Cmd_Argc() <= 1) {
        Com_Printf("Usage: pa_browser_add <host[:port]>  (bookmark + list a server)\n");
        return;
    }
    address = Cmd_Argv(1);
    if (!strchr(address.c_str(), ':')) {
        address += va(":%d", PORT_SERVER);
    }
    PA_Browser_SetBookmarked(address.c_str(), true);
    PA_Browser_Rebuild();
    Com_Printf("pa_browser: added %s (%d listed)\n", address.c_str(), (int)g_servers.size());
}

static void PA_Browser_Bookmark_f(void)
{
    // Basic screen Bookmark button (stuffcommand "bookmark").
    PA_Browser_ToggleBookmark();
}

// Retail dm_mainmohpa Esc menu Bookmark button
// (stuffcommand "bookmarkthisserver"): bookmark the server we
// are connected to, by the address we connected with.
static void PA_Browser_BookmarkThisServer_f(void)
{
    str address = clc.servername;

    if (clc.state <= CA_DISCONNECTED || !address.length()) {
        Com_Printf("pa_browser: no server to bookmark\n");
        PA_Browser_SetStatus("No server to bookmark.");
        return;
    }
    // A hosted (listen) game connects as "localhost": that is
    // still a bookmarkable server -- refusing it made the Esc
    // menu Bookmark button dead in exactly the games players
    // host themselves, with the status line invisible in-match.
    if (!Q_stricmp(address.c_str(), "localhost")) {
        address = va("127.0.0.1:%d", PORT_SERVER);
    } else if (!strchr(address.c_str(), ':')) {
        address += va(":%d", PORT_SERVER);
    }
    PA_Browser_SetBookmarked(address.c_str(), true);
    Com_Printf("pa_browser: bookmarked %s\n", address.c_str());
    PA_Browser_SetStatus(va("Bookmarked %s", address.c_str()));
    // Visible confirmation in-match (retail one-button popup;
    // OK pops back to the Esc menu).
    Cvar_Set("ui_popup_title_bar", "Bookmark");
    Cvar_Set("ui_popup_message", va("Bookmarked %s", address.c_str()));
    Cvar_Set("ui_done_command", "popmenu 1");
    Cbuf_AddText("pushmenu mp_popup_one_button\n");
}

static void PA_Browser_Status_f(void)
{
    size_t i;

    if (CL_PA_Master_Poll()) {
        PA_Browser_Rebuild();
    }
    Com_Printf("pa_master: %s\n", CL_PA_Master_Status());

    Com_Printf("pa_browser: %s\n", g_status.c_str());
    for (i = 0; i < g_servers.size(); i++) {
        Com_Printf(
            "  %s%d. %s  %s  %s  %d/%d  ping %d  %s\n",
            (int)i == g_selected ? "> " : "  ",
            (int)i + 1,
            g_servers[i].name.c_str(),
            g_servers[i].map.c_str(),
            g_servers[i].gametype.c_str(),
            g_servers[i].clients,
            g_servers[i].maxClients,
            g_servers[i].ping,
            g_servers[i].address.c_str()
        );
    }
}

static void PA_IP_Connect_f(void)
{
    const char *ip = Cvar_VariableString("ia_ip");

    if (ip && *ip) {
        Com_Printf("pa_browser: joining direct IP %s\n", ip);
        UI_SetReturnMenuToCurrent();
        CL_Connect(ip, netadrtype_t::NA_UNSPEC);
    } else {
        Com_Printf("pa_browser: Connect with no IP entered\n");
    }
}

static void PA_Master_Refresh_f(void)
{
    // Internet-only refresh: show Internet servers and query.
    Cvar_SetValue("ui_hide_internet", 0);
    CL_PA_Browser_Refresh();
}

static void PA_Master_Status_f(void)
{
    if (CL_PA_Master_Poll()) {
        PA_Browser_Rebuild();
    }
    Com_Printf("pa_master: %s (%d Internet server(s))\n",
               CL_PA_Master_Status(), (int)CL_PA_Master_Servers().size());
}

void CL_PA_Browser_InitCommands(void)
{
    PA_Browser_Defaults();
    CL_PA_Social_InitCommands();
    Cmd_AddCommand("pa_browser_refresh", PA_Browser_Refresh_f);
    Cmd_AddCommand("pa_ip_connect", PA_IP_Connect_f);
    Cmd_AddCommand("pa_browser_join", PA_Browser_Join_f);
    Cmd_AddCommand("pa_browser_add", PA_Browser_Add_f);
    Cmd_AddCommand("pa_browser_status", PA_Browser_Status_f);
    Cmd_AddCommand("bookmark", PA_Browser_Bookmark_f);
    Cmd_AddCommand("bookmarkthisserver", PA_Browser_BookmarkThisServer_f);
    Cmd_AddCommand("pa_master_refresh", PA_Master_Refresh_f);
    Cmd_AddCommand("pa_master_status", PA_Master_Status_f);
}
