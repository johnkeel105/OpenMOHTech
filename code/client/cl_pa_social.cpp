/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// cl_pa_social.cpp : Pacific Assault Community screen backend.
//
// Retail mp_buddies (buddy list, chat room, ignore list) and MP
// stat tracking were EA/GameSpy account services. Those services
// are gone and there is no login here. What replaces them is a
// local backend, persisted in pa_social.cfg in the home config
// (chat itself is real now: cl_pa_chat.cpp, the MOHAACL room)
// dir (same place as pa_profile.cfg):
//
//   buddy "Call Sign" "host:port"   address optional, for Join
//   ignore "Call Sign"
//   stat kills 12                   games/wins/losses/kills/
//                                   deaths/shots/hits/headshots
//
// The file is whitelist-parsed, never exec'd. Stats are mirrored
// to pa_stat_<key> cvars for linkcvar displays. There is no chat
// service and no presence: buddies are a local address book
// (Join connects to the stored address), sendMessage echoes to
// the local chat buffer only and says so, and nothing pretends
// a buddy is online. Stat recording is via pa_stat_add (scripts
// and future scoreboard hooks call it); the backend, file and
// display are what was missing.
//
// Retail commands wired (mp_buddies.urc / mp_popup_buddy_*.urc):
//   findBuddy, findBuddyCancel, addBuddyByHighlight,
//   removePersonFromListQuery, addPersonToIgnoreListQuery,
//   sendMessage, joinbuddy
// Widgets: BuddyList, ChatBuffer (neither existed before).

#include "cl_ui.h"
#include "cl_pa_social.h"
#include "cl_pa_chat.h"
#include "../uilib/uilistbox.h"

#include <vector>

struct PABuddy {
    str name;
    str address; // host[:port], may be empty
};

static std::vector<PABuddy> g_buddies;
static std::vector<str>     g_ignored;
static std::vector<str>     g_chatLog;
static int                  g_version = 0;
static int                  g_selectedBuddy = -1;
static bool                 g_loaded = false;

static const char *paStatKeys[] = {
    "games", "wins", "losses", "kills", "deaths", "shots", "hits", "headshots"
};
static const int paStatCount = sizeof(paStatKeys) / sizeof(paStatKeys[0]);

void PA_Social_Log(const char *line)
{
    g_chatLog.push_back(line);
    if (g_chatLog.size() > 200) {
        g_chatLog.erase(g_chatLog.begin());
    }
    g_version++;
    Com_Printf("pa_social: %s\n", line);
}

static int PA_Social_FindBuddy(const char *name)
{
    size_t i;
    for (i = 0; i < g_buddies.size(); i++) {
        if (!Q_stricmp(g_buddies[i].name.c_str(), name)) {
            return (int)i;
        }
    }
    return -1;
}

bool PA_Social_IsIgnored(const char *name)
{
    size_t i;
    for (i = 0; i < g_ignored.size(); i++) {
        if (!Q_stricmp(g_ignored[i].c_str(), name)) {
            return true;
        }
    }
    return false;
}

// Names/addresses go into a quoted local file; keep quotes and
// newlines out so a call sign cannot break the format.
static bool PA_Social_CleanField(const char *in, str& out)
{
    out = in ? in : "";
    if (strchr(out.c_str(), '"') || strchr(out.c_str(), '\n') || strchr(out.c_str(), ';')) {
        return false;
    }
    return out.length() > 0;
}

static void PA_Social_Save(void)
{
    fileHandle_t f = FS_FOpenFileWrite_HomeConfig("pa_social.cfg");
    size_t       i;
    int          j;

    if (!f) {
        Com_Printf("pa_social: could not write pa_social.cfg\n");
        return;
    }
    {
        const char *hdr =
            "// OpenMOHTech Pacific Assault buddies/ignore/local MP stats (ours, no account)\n";
        FS_Write(hdr, strlen(hdr), f);
    }
    for (i = 0; i < g_buddies.size(); i++) {
        char line[512];
        int  n = Com_sprintf(
            line, sizeof(line), "buddy \"%s\" \"%s\"\n",
            g_buddies[i].name.c_str(), g_buddies[i].address.c_str()
        );
        FS_Write(line, n, f);
    }
    for (i = 0; i < g_ignored.size(); i++) {
        char line[256];
        int  n = Com_sprintf(line, sizeof(line), "ignore \"%s\"\n", g_ignored[i].c_str());
        FS_Write(line, n, f);
    }
    for (j = 0; j < paStatCount; j++) {
        char line[128];
        int  n = Com_sprintf(
            line, sizeof(line), "stat %s %d\n", paStatKeys[j],
            Cvar_VariableIntegerValue(va("pa_stat_%s", paStatKeys[j]))
        );
        FS_Write(line, n, f);
    }
    FS_FCloseFile(f);
    Com_Printf(
        "pa_social: saved pa_social.cfg (%d buddies, %d ignored)\n",
        (int)g_buddies.size(), (int)g_ignored.size()
    );
}

static void PA_Social_Load(void)
{
    void *buf = NULL;
    long  len;
    char *p;
    int   buddies = 0, stats = 0;

    if (g_loaded) {
        return;
    }
    g_loaded = true;
    len = FS_ReadFileEx("pa_social.cfg", &buf, qtrue);
    if (len <= 0 || !buf) {
        Com_Printf("pa_social: no local buddy/stat file yet (pa_social.cfg)\n");
        return;
    }
    p = (char *)buf;
    while (*p) {
        char  name[128], address[256], key[64];
        int   value;
        char *eol = strchr(p, '\n');
        if (eol) {
            *eol = '\0';
        }
        if (sscanf(p, " buddy \"%127[^\"]\" \"%255[^\"]\"", name, address) == 2
            || sscanf(p, " buddy \"%127[^\"]\"", name) == 1) {
            if (PA_Social_FindBuddy(name) < 0) {
                PABuddy buddy;
                buddy.name    = name;
                buddy.address = (strchr(p, '"') && strrchr(p, '"') != strchr(p, '"')
                                     && sscanf(p, " buddy \"%127[^\"]\" \"%255[^\"]\"", name, address) == 2)
                    ? address : "";
                g_buddies.push_back(buddy);
                buddies++;
            }
        } else if (sscanf(p, " ignore \"%127[^\"]\"", name) == 1) {
            if (!PA_Social_IsIgnored(name)) {
                g_ignored.push_back(name);
            }
        } else if (sscanf(p, " stat %63s %d", key, &value) == 2) {
            int j;
            for (j = 0; j < paStatCount; j++) {
                if (!Q_stricmp(key, paStatKeys[j])) {
                    Cvar_SetValue(va("pa_stat_%s", paStatKeys[j]), value < 0 ? 0 : value);
                    stats++;
                }
            }
        }
        if (!eol) {
            break;
        }
        p = eol + 1;
    }
    FS_FreeFile(buf);
    g_version++;
    Com_Printf("pa_social: loaded pa_social.cfg (%d buddies, %d stats)\n", buddies, stats);
}

static bool PA_Social_AddBuddy(const char *nameArg, const char *addressArg)
{
    str name, address;
    int existing;

    PA_Social_Load();
    if (!PA_Social_CleanField(nameArg, name)) {
        PA_Social_Log("Enter a call sign to add as a buddy.");
        return false;
    }
    address = addressArg ? addressArg : "";
    if (address.length() && (strchr(address.c_str(), '"') || strchr(address.c_str(), ' '))) {
        PA_Social_Log("Buddy address must be host[:port] with no spaces.");
        return false;
    }
    existing = PA_Social_FindBuddy(name.c_str());
    if (existing >= 0) {
        if (address.length()) {
            g_buddies[existing].address = address;
            PA_Social_Save();
            PA_Social_Log(va("Updated buddy %s (%s).", name.c_str(), address.c_str()));
        } else {
            PA_Social_Log(va("%s is already on your buddy list.", name.c_str()));
        }
        g_selectedBuddy = existing;
        g_version++;
        return true;
    }
    {
        PABuddy buddy;
        buddy.name    = name;
        buddy.address = address;
        g_buddies.push_back(buddy);
        g_selectedBuddy = (int)g_buddies.size() - 1;
    }
    PA_Social_Save();
    g_version++;
    PA_Social_Log(
        address.length() ? va("Added buddy %s (%s).", name.c_str(), address.c_str())
                         : va("Added buddy %s. Add an address with pa_buddy_add to Join them.",
                              name.c_str())
    );
    return true;
}

static const PABuddy *PA_Social_Selected(void)
{
    PA_Social_Load();
    if (g_selectedBuddy < 0 || g_selectedBuddy >= (int)g_buddies.size()) {
        return NULL;
    }
    return &g_buddies[g_selectedBuddy];
}

static void PA_Social_JoinBuddy(const PABuddy *buddy)
{
    if (!buddy) {
        PA_Social_Log("Select a buddy to join.");
        return;
    }
    if (!buddy->address.length()) {
        PA_Social_Log(
            va("No address stored for %s. Use: pa_buddy_add \"%s\" <host[:port]>",
               buddy->name.c_str(), buddy->name.c_str())
        );
        return;
    }
    PA_Social_Log(va("Joining %s at %s...", buddy->name.c_str(), buddy->address.c_str()));
    UI_SetReturnMenuToCurrent();
    CL_Connect(buddy->address.c_str(), netadrtype_t::NA_UNSPEC);
}

// ------------------------------------------------------------------
// Widgets (mp_buddies.urc: BuddyList, ChatBuffer)
// ------------------------------------------------------------------

class UIBuddyList : public UIListBox
{
    int m_seenVersion;

public:
    CLASS_PROTOTYPE(UIBuddyList);
    UIBuddyList()
        : m_seenVersion(-1)
    {
        AllowActivate(true);
    }
    void SyncItems(void)
    {
        size_t i;
        PA_Social_Load();
        DeleteAllItems();
        if (g_buddies.empty()) {
            AddItem("(no buddies yet - use Add)", NULL);
        }
        for (i = 0; i < g_buddies.size(); i++) {
            AddItem(
                g_buddies[i].address.length()
                    ? va("%s  (%s)", g_buddies[i].name.c_str(), g_buddies[i].address.c_str())
                    : g_buddies[i].name.c_str(),
                NULL
            );
        }
        if (g_selectedBuddy >= 0 && g_selectedBuddy < (int)g_buddies.size()) {
            setCurrentItem(g_selectedBuddy + 1);
        }
        m_seenVersion = g_version;
    }
    void Draw(void) override
    {
        int item = getCurrentItem();
        if (item >= 1 && item <= (int)g_buddies.size()) {
            g_selectedBuddy = item - 1;
        }
        if (m_seenVersion != g_version) {
            SyncItems();
        }
        UIListBox::Draw();
    }
};

CLASS_DECLARATION(UIListBox, UIBuddyList, NULL) {
    {NULL, NULL}
};

class UIChatBuffer : public UIListBox
{
    int m_seenVersion;

public:
    CLASS_PROTOTYPE(UIChatBuffer);
    UIChatBuffer()
        : m_seenVersion(-1)
    {
        AllowActivate(true);
    }
    void SyncItems(void)
    {
        size_t i;
        PA_Social_Load();
        DeleteAllItems();
        if (g_chatLog.empty()) {
            AddItem("Community chat: #mohaacl on GameSurge - no login,", NULL);
            AddItem("the same room as the MOHAACL launcher Chat tab.", NULL);
            AddItem("Type below and send; pa_chat_users lists who is in.", NULL);
        }
        for (i = 0; i < g_chatLog.size(); i++) {
            AddItem(g_chatLog[i].c_str(), NULL);
        }
        setCurrentItem(getNumItems());
        m_seenVersion = g_version;
    }
    void Draw(void) override
    {
        if (m_seenVersion != g_version) {
            SyncItems();
        }
        UIListBox::Draw();
    }
};

CLASS_DECLARATION(UIListBox, UIChatBuffer, NULL) {
    {NULL, NULL}
};

// ------------------------------------------------------------------
// Commands
// ------------------------------------------------------------------

static void PA_Buddy_Add_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_buddy_add <name> [host[:port]]\n");
        return;
    }
    PA_Social_AddBuddy(Cmd_Argv(1), Cmd_Argc() > 2 ? Cmd_Argv(2) : "");
}

static void PA_Buddy_Remove_f(void)
{
    int index;
    PA_Social_Load();
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_buddy_remove <name>\n");
        return;
    }
    index = PA_Social_FindBuddy(Cmd_Argv(1));
    if (index < 0) {
        PA_Social_Log(va("%s is not on your buddy list.", Cmd_Argv(1)));
        return;
    }
    PA_Social_Log(va("Removed buddy %s.", g_buddies[index].name.c_str()));
    g_buddies.erase(g_buddies.begin() + index);
    g_selectedBuddy = -1;
    PA_Social_Save();
    g_version++;
}

static void PA_Buddy_List_f(void)
{
    size_t i;
    PA_Social_Load();
    Com_Printf("pa_social: %d buddies, %d ignored (pa_social.cfg)\n",
               (int)g_buddies.size(), (int)g_ignored.size());
    for (i = 0; i < g_buddies.size(); i++) {
        Com_Printf("  %s%d. %s  %s\n", (int)i == g_selectedBuddy ? "> " : "  ",
                   (int)i + 1, g_buddies[i].name.c_str(),
                   g_buddies[i].address.length() ? g_buddies[i].address.c_str() : "(no address)");
    }
    for (i = 0; i < g_ignored.size(); i++) {
        Com_Printf("  ignored: %s\n", g_ignored[i].c_str());
    }
}

static void PA_Buddy_Join_f(void)
{
    int index;
    PA_Social_Load();
    if (Cmd_Argc() < 2) {
        PA_Social_JoinBuddy(PA_Social_Selected());
        return;
    }
    index = PA_Social_FindBuddy(Cmd_Argv(1));
    PA_Social_JoinBuddy(index >= 0 ? &g_buddies[index] : NULL);
}

static void PA_Ignore_Add_f(void)
{
    str name;
    PA_Social_Load();
    if (Cmd_Argc() < 2 || !PA_Social_CleanField(Cmd_Argv(1), name)) {
        Com_Printf("Usage: pa_ignore_add <name>\n");
        return;
    }
    if (!PA_Social_IsIgnored(name.c_str())) {
        g_ignored.push_back(name);
        PA_Social_Save();
    }
    PA_Social_Log(va("Ignoring %s (local list).", name.c_str()));
}

static void PA_Ignore_Remove_f(void)
{
    size_t i;
    PA_Social_Load();
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_ignore_remove <name>\n");
        return;
    }
    for (i = 0; i < g_ignored.size(); i++) {
        if (!Q_stricmp(g_ignored[i].c_str(), Cmd_Argv(1))) {
            g_ignored.erase(g_ignored.begin() + i);
            PA_Social_Save();
            PA_Social_Log(va("No longer ignoring %s.", Cmd_Argv(1)));
            return;
        }
    }
    PA_Social_Log(va("%s is not on your ignore list.", Cmd_Argv(1)));
}

static bool PA_Stat_KeyValid(const char *key)
{
    int j;
    for (j = 0; j < paStatCount; j++) {
        if (!Q_stricmp(key, paStatKeys[j])) {
            return true;
        }
    }
    return false;
}

static void PA_Stat_Add_f(void)
{
    const char *key;
    int         delta, value;
    PA_Social_Load();
    if (Cmd_Argc() < 2 || !PA_Stat_KeyValid(Cmd_Argv(1))) {
        Com_Printf("Usage: pa_stat_add <games|wins|losses|kills|deaths|shots|hits|headshots> [n]\n");
        return;
    }
    key   = Cmd_Argv(1);
    delta = Cmd_Argc() > 2 ? atoi(Cmd_Argv(2)) : 1;
    value = Cvar_VariableIntegerValue(va("pa_stat_%s", key)) + delta;
    if (value < 0) {
        value = 0;
    }
    Cvar_SetValue(va("pa_stat_%s", key), value);
    PA_Social_Save();
    Com_Printf("pa_social: stat %s = %d (pa_social.cfg)\n", key, value);
}

static void PA_Stats_f(void)
{
    int j;
    PA_Social_Load();
    Com_Printf("pa_social: local MP stats (pa_social.cfg, no account)\n");
    for (j = 0; j < paStatCount; j++) {
        Com_Printf("  %s %d\n", paStatKeys[j],
                   Cvar_VariableIntegerValue(va("pa_stat_%s", paStatKeys[j])));
    }
    {
        int shots = Cvar_VariableIntegerValue("pa_stat_shots");
        int hits  = Cvar_VariableIntegerValue("pa_stat_hits");
        if (shots > 0) {
            Com_Printf("  accuracy %d%%\n", hits * 100 / shots);
        }
    }
}

// Retail Community-screen commands.
static void PA_FindBuddy_f(void)
{
    // mp_popup_buddy_add/find: moho_name_to_find (+ email/reason,
    // which have nowhere to go without an account service).
    const char *name = Cvar_VariableString("moho_name_to_find");
    if (PA_Social_AddBuddy(name, "")) {
        Cbuf_AddText("popmenu 0\n");
    }
}

static void PA_FindBuddyCancel_f(void)
{
    Cbuf_AddText("popmenu 0\n");
}

static void PA_AddBuddyByHighlight_f(void)
{
    const char *name = Cvar_VariableString("moho_name_to_find");
    if (name && *name) {
        PA_Social_AddBuddy(name, "");
    } else {
        // Retail added the highlighted chat user; no highlight
        // tracking yet, so open the add popup instead.
        Cbuf_AddText("pushmenu mp_popup_buddy_add\n");
        PA_Social_Log("Enter a call sign (and address via pa_buddy_add) to add a buddy.");
    }
}

static void PA_RemovePerson_f(void)
{
    const PABuddy *buddy = PA_Social_Selected();
    if (!buddy) {
        PA_Social_Log("Select a buddy to remove.");
        return;
    }
    {
        str name = buddy->name;
        g_buddies.erase(g_buddies.begin() + g_selectedBuddy);
        g_selectedBuddy = -1;
        PA_Social_Save();
        g_version++;
        PA_Social_Log(va("Removed buddy %s.", name.c_str()));
    }
}

static void PA_IgnorePerson_f(void)
{
    const PABuddy *buddy = PA_Social_Selected();
    const char    *name  = buddy ? buddy->name.c_str()
                                 : Cvar_VariableString("moho_name_to_find");
    if (!name || !*name) {
        PA_Social_Log("Select a buddy (or enter a name) to ignore.");
        return;
    }
    if (!PA_Social_IsIgnored(name)) {
        g_ignored.push_back(name);
        PA_Social_Save();
    }
    PA_Social_Log(va("Ignoring %s (local list).", name));
}

static void PA_SendMessage_f(void)
{
    const char *message = Cvar_VariableString("moho_chatroom_message");
    const char *name    = Cvar_VariableString("ui_name");
    if (!message || !*message) {
        return;
    }
    // MOHAACL chat room (cl_pa_chat.cpp): channel message, or a
    // whisper to the selected buddy. Connects first if needed.
    {
        const PABuddy *buddy = PA_Social_Selected();
        const char    *target = Cvar_VariableIntegerValue("moho_whisper") && buddy
            ? buddy->name.c_str() : NULL;
        if (!CL_PA_Chat_Send(message, target)) {
            // Chat disabled/unavailable: echo locally and say so
            // rather than pretending anyone received it.
            PA_Social_Log(
                va("%s%s: %s", target ? "(whisper) " : "",
                   name && *name ? name : "You", message)
            );
            PA_Social_Log("(not sent - chat disabled or unavailable; pa_chat_enabled)");
        }
    }
    Cvar_Set("moho_chatroom_message", "");
}

static void PA_JoinBuddy_f(void)
{
    PA_Social_JoinBuddy(PA_Social_Selected());
}

void CL_PA_Social_InitCommands(void)
{
    static bool done = false;
    int         j;

    if (done) {
        return;
    }
    done = true;
    for (j = 0; j < paStatCount; j++) {
        Cvar_Get(va("pa_stat_%s", paStatKeys[j]), "0", 0);
    }
    Cvar_Get("ui_chat_channel", "#mohaacl", CVAR_ARCHIVE);
    CL_PA_Chat_InitCommands();
    Cvar_Get("moho_name_to_find", "", 0);
    Cvar_Get("moho_email_to_find", "", 0);
    Cvar_Get("moho_add_buddy_reason", "", 0);
    Cvar_Get("moho_chatroom_message", "", 0);
    Cvar_Get("moho_whisper", "0", 0);
    PA_Social_Load();

    Cmd_AddCommand("pa_buddy_add", PA_Buddy_Add_f);
    Cmd_AddCommand("pa_buddy_remove", PA_Buddy_Remove_f);
    Cmd_AddCommand("pa_buddy_list", PA_Buddy_List_f);
    Cmd_AddCommand("pa_buddy_join", PA_Buddy_Join_f);
    Cmd_AddCommand("pa_ignore_add", PA_Ignore_Add_f);
    Cmd_AddCommand("pa_ignore_remove", PA_Ignore_Remove_f);
    Cmd_AddCommand("pa_stat_add", PA_Stat_Add_f);
    Cmd_AddCommand("pa_stats", PA_Stats_f);
    // Retail Community screen (mp_buddies.urc).
    Cmd_AddCommand("findBuddy", PA_FindBuddy_f);
    Cmd_AddCommand("findBuddyCancel", PA_FindBuddyCancel_f);
    Cmd_AddCommand("addBuddyByHighlight", PA_AddBuddyByHighlight_f);
    Cmd_AddCommand("removePersonFromListQuery", PA_RemovePerson_f);
    Cmd_AddCommand("addPersonToIgnoreListQuery", PA_IgnorePerson_f);
    Cmd_AddCommand("sendMessage", PA_SendMessage_f);
    Cmd_AddCommand("joinbuddy", PA_JoinBuddy_f);
}
