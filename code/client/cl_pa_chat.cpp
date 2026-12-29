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

// cl_pa_chat.cpp : Pacific Assault community chat.
//
// This is the MOHAACL chat room code, ported from
// MOHAACL/ChatClient.vb (johnkeel105/MOHAACL, working in its
// latest beta; John: "You can use the same chat room code to
// enable chat, its in the mohaacl"). Same approach CnCNet uses
// for its lobby: a plain IRC connection with no logins, no
// accounts. The client joins one channel on GameSurge -- the
// same channel MOHAACL joins, so launcher and game users share
// one room:
//
//   pa_chat_host     irc.gamesurge.net (MOHAACL ServerHost)
//   pa_chat_port     6667              (MOHAACL ServerPort)
//   pa_chat_channel  #mohaacl          (MOHAACL ChannelName)
//   pa_chat_enabled  1 (0 = no chat connection, ever)
//   pa_chat_autoconnect 1 (connect when Community opens)
//
// Ordinary channel messages are chat. Game rooms ride in the
// same channel as machine-readable announcements the client
// parses instead of displaying, exactly as MOHAACL does:
//
//   MOHAACL-GAME v1|<game>|<server>|<map>|<gametype>|<max>|<ip:port>|<pw>
//   MOHAACL-GAME-CLOSED v1|<ip:port>
//
// MOHAACL's parser accepts game indexes 0-2 (AA/SH/BT). Pacific
// Assault announces as game 3 (pa_chat_announce), which this
// client parses but current MOHAACL builds ignore -- MOHAACL is
// parked, so widening its parser is John's call, not done here.
// Chat itself is fully shared either way.
//
// Nickname: the call sign, sanitized the MOHAACL way (letters,
// digits and []\`_^{|-}, no leading digit/hyphen, 20 chars,
// fallback name when empty); a taken nick gets digits appended
// (433), same as MOHAACL. Excess-flood penalty, 400-char cap
// and reconnect-once-after-a-drop also mirror ChatClient.vb.
//
// Unlike the VB original (background thread), this polls a
// non-blocking socket from CL_Frame, like cl_pa_master.cpp.
// Every failure is a status line in the chat buffer -- a chat
// problem must never take the game down. Lines land in the
// Community screen's ChatBuffer via PA_Social_Log; sendMessage
// (the retail send button) routes here through CL_PA_Chat_Send.

#include "cl_ui.h"
#include "cl_pa_chat.h"
#include "cl_pa_social.h"

#include <string>
#include <vector>

// ------------------------------------------------------------------
// Socket layer (desktop only; Vita/Switch report unavailable)
// ------------------------------------------------------------------

#if defined(_WIN32)
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #define PA_CHAT_SOCKETS 1
typedef SOCKET pa_chat_socket_t;
    #define PA_CHAT_INVALID_SOCKET INVALID_SOCKET
static void PA_Chat_CloseSocket(pa_chat_socket_t s)
{
    closesocket(s);
}
static int PA_Chat_SocketError(void)
{
    return WSAGetLastError();
}
static bool PA_Chat_WouldBlock(int err)
{
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
}
static void PA_Chat_SetNonBlocking(pa_chat_socket_t s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
static bool PA_Chat_SocketsInit(void)
{
    static bool done = false;
    if (!done) {
        WSADATA wsa;
        done = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }
    return done;
}
#elif defined(__vita__) || defined(__SWITCH__)
    #define PA_CHAT_SOCKETS 0
#else
    #include <sys/socket.h>
    #include <sys/select.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <fcntl.h>
    #include <unistd.h>
    #include <errno.h>
    #define PA_CHAT_SOCKETS 1
typedef int pa_chat_socket_t;
    #define PA_CHAT_INVALID_SOCKET (-1)
static void PA_Chat_CloseSocket(pa_chat_socket_t s)
{
    close(s);
}
static int PA_Chat_SocketError(void)
{
    return errno;
}
static bool PA_Chat_WouldBlock(int err)
{
    return err == EWOULDBLOCK || err == EAGAIN || err == EINPROGRESS || err == EALREADY;
}
static void PA_Chat_SetNonBlocking(pa_chat_socket_t s)
{
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
}
static bool PA_Chat_SocketsInit(void)
{
    return true;
}
#endif

// ------------------------------------------------------------------
// State
// ------------------------------------------------------------------

enum PAChatPhase {
    PA_CHAT_IDLE,
    PA_CHAT_CONNECTING, // TCP connect in flight
    PA_CHAT_REGISTERING, // NICK/USER sent, waiting for 001
    PA_CHAT_JOINING,     // JOIN sent, waiting for our JOIN echo
    PA_CHAT_JOINED,
    PA_CHAT_RECONNECT_WAIT
};

struct PAChatRoom {
    std::string hostNick;
    int         gameIndex;
    std::string serverName;
    std::string mapName;
    int         gametype;
    int         maxClients;
    std::string address; // ip:port
    bool        passworded;
    int         lastSeen; // cls.realtime
};

static PAChatPhase              g_phase = PA_CHAT_IDLE;
static std::string              g_nick = "MoHPAPlayer";
static int                      g_nickSuffix = 0;
static bool                     g_reconnectUsed = false;
static bool                     g_disconnectRequested = false;
static int                      g_reconnectAt = 0;
static int                      g_phaseSince  = 0; // cls.realtime phase entered
static std::string              g_inBuffer;
static std::string              g_outBuffer;
static std::vector<std::string> g_users;
static std::vector<std::string> g_pendingNames;
static std::vector<std::string> g_pendingSends; // PRIVMSG lines awaiting join
static std::vector<PAChatRoom>  g_rooms;
static double                   g_floodPenalty = 0;
static int                      g_floodLast = 0;
#if PA_CHAT_SOCKETS
static pa_chat_socket_t g_socket = PA_CHAT_INVALID_SOCKET;
#endif

static const char *PA_Chat_Channel(void)
{
    // One room only (John, 2026-12-18): #mohaacl, the MOHAACL
    // launcher channel. The picker shows it as the sole option
    // and no cvar/config value can point chat elsewhere.
    return "#mohaacl";
}

static void PA_Chat_Log(const char *line)
{
    PA_Social_Log(line);
}

// Strip IRC formatting/control codes and engine color escapes
// so a remote line cannot recolor or break the chat buffer.
static std::string PA_Chat_CleanDisplay(const std::string& in)
{
    std::string out;
    size_t      i;
    for (i = 0; i < in.size(); i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == 0x03) { // mIRC color: optional fg[,bg] digits
            int digits = 0;
            while (i + 1 < in.size() && digits < 2 && in[i + 1] >= '0' && in[i + 1] <= '9') {
                i++;
                digits++;
            }
            if (i + 1 < in.size() && in[i + 1] == ',') {
                size_t j = i + 2;
                int    bg = 0;
                while (j < in.size() && bg < 2 && in[j] >= '0' && in[j] <= '9') {
                    j++;
                    bg++;
                }
                if (bg > 0) {
                    i = j - 1;
                }
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            continue;
        }
        if (c == '^') {
            continue;
        }
        out += (char)c;
    }
    return out;
}

// IRC nicknames, MOHAACL SanitizeNickname: letters, digits and
// a few specials, first character may not be a digit or hyphen,
// 20 chars max, plain fallback when nothing survives.
static std::string PA_Chat_SanitizeNick(const char *playerName)
{
    std::string nick;
    const char *p;
    for (p = playerName ? playerName : ""; *p; p++) {
        char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || strchr("[]\\`_^{|-}", c)) {
            nick += c;
        }
    }
    while (!nick.empty() && (nick[0] == '-' || (nick[0] >= '0' && nick[0] <= '9'))) {
        nick.erase(nick.begin());
    }
    if (nick.size() > 20) {
        nick.resize(20);
    }
    if (nick.empty()) {
        nick = "MoHPAPlayer";
    }
    return nick;
}

static bool PA_Chat_SendRaw(const std::string& line)
{
#if PA_CHAT_SOCKETS
    if (g_socket == PA_CHAT_INVALID_SOCKET) {
        return false;
    }
    g_outBuffer += line;
    g_outBuffer += "\r\n";
    return true;
#else
    (void)line;
    return false;
#endif
}

static void PA_Chat_FlushOut(void)
{
#if PA_CHAT_SOCKETS
    while (!g_outBuffer.empty() && g_socket != PA_CHAT_INVALID_SOCKET) {
        int n = (int)send(g_socket, g_outBuffer.data(), (int)g_outBuffer.size(), 0);
        if (n > 0) {
            g_outBuffer.erase(0, (size_t)n);
        } else if (n < 0 && PA_Chat_WouldBlock(PA_Chat_SocketError())) {
            return;
        } else {
            return; // drop is handled by the read side / next poll
        }
    }
#endif
}

// Excess-flood protection, MOHAACL style: each message costs
// penalty seconds (2 + bytes/120) draining in real time; at 10
// banked seconds further messages wait instead of risking an
// excess-flood disconnect.
static bool PA_Chat_ReserveFlood(const std::string& text)
{
    double elapsed = (cls.realtime - g_floodLast) / 1000.0;
    if (elapsed > 0) {
        g_floodPenalty = g_floodPenalty > elapsed ? g_floodPenalty - elapsed : 0;
    }
    g_floodLast = cls.realtime;
    if (g_floodPenalty >= 10) {
        return false;
    }
    g_floodPenalty += 2 + (double)text.size() / 120.0;
    return true;
}

static std::string PA_Chat_CleanField(const std::string& in)
{
    std::string out = in;
    size_t      i;
    for (i = 0; i < out.size(); i++) {
        if (out[i] == '|') {
            out[i] = '/';
        } else if (out[i] == '\r' || out[i] == '\n') {
            out[i] = ' ';
        }
    }
    return out;
}

// ------------------------------------------------------------------
// Rooms (MOHAACL-GAME v1 announcements)
// ------------------------------------------------------------------

static const char *PA_Chat_GameName(int gameIndex)
{
    switch (gameIndex) {
    case 0:
        return "Allied Assault";
    case 1:
        return "Spearhead";
    case 2:
        return "Breakthrough";
    case 3:
        return "Pacific Assault";
    default:
        return "Medal of Honor";
    }
}

static bool PA_Chat_ParseRoom(const std::string& senderNick, const std::string& text)
{
    static const char *prefix = "MOHAACL-GAME v1|";
    std::vector<std::string> parts;
    size_t                   start = 0, pos;
    PAChatRoom               room;
    size_t                   i;

    if (text.compare(0, strlen(prefix), prefix) != 0) {
        return false;
    }
    while ((pos = text.find('|', start)) != std::string::npos) {
        parts.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    parts.push_back(text.substr(start));
    if (parts.size() != 8) {
        return false;
    }
    room.hostNick   = senderNick;
    room.gameIndex  = atoi(parts[1].c_str());
    room.serverName = parts[2];
    room.mapName    = parts[3];
    room.gametype   = atoi(parts[4].c_str());
    room.maxClients = atoi(parts[5].c_str());
    room.address    = parts[6];
    room.passworded = parts[7] == "1";
    room.lastSeen   = cls.realtime;
    // MOHAACL accepts 0-2; 3 is Pacific Assault (see header).
    if (room.gameIndex < 0 || room.gameIndex > 3
        || room.address.find(':') == std::string::npos) {
        return false;
    }
    for (i = 0; i < g_rooms.size(); i++) {
        if (!Q_stricmp(g_rooms[i].hostNick.c_str(), room.hostNick.c_str())
            && g_rooms[i].address == room.address) {
            g_rooms[i] = room;
            return true;
        }
    }
    g_rooms.push_back(room);
    PA_Chat_Log(va(
        "Room: %s (%s, %s) at %s%s - pa_chat_joinroom %d",
        PA_Chat_CleanDisplay(room.serverName).c_str(), PA_Chat_GameName(room.gameIndex),
        PA_Chat_CleanDisplay(room.mapName).c_str(), room.address.c_str(),
        room.passworded ? " (password)" : "", (int)g_rooms.size()
    ));
    return true;
}

static bool PA_Chat_ParseRoomClosed(const std::string& senderNick, const std::string& text)
{
    static const char *prefix = "MOHAACL-GAME-CLOSED v1|";
    std::string        address;
    size_t             i;

    if (text.compare(0, strlen(prefix), prefix) != 0) {
        return false;
    }
    address = text.substr(strlen(prefix));
    for (i = 0; i < g_rooms.size(); i++) {
        if (!Q_stricmp(g_rooms[i].hostNick.c_str(), senderNick.c_str())
            && g_rooms[i].address == address) {
            PA_Chat_Log(va("Room closed: %s (%s)", g_rooms[i].serverName.c_str(), address.c_str()));
            g_rooms.erase(g_rooms.begin() + i);
            return true;
        }
    }
    return true; // announcement either way; never display raw
}

// ------------------------------------------------------------------
// Connection
// ------------------------------------------------------------------

static void PA_Chat_Close(void)
{
#if PA_CHAT_SOCKETS
    if (g_socket != PA_CHAT_INVALID_SOCKET) {
        PA_Chat_CloseSocket(g_socket);
        g_socket = PA_CHAT_INVALID_SOCKET;
    }
#endif
    g_inBuffer.clear();
    g_outBuffer.clear();
    g_users.clear();
    g_pendingNames.clear();
}

static void PA_Chat_Dropped(const char *why)
{
    bool wasJoined = g_phase == PA_CHAT_JOINED;
    PA_Chat_Close();
    if (g_disconnectRequested) {
        g_phase = PA_CHAT_IDLE;
        return;
    }
    if (why && *why) {
        PA_Chat_Log(va("Chat connection problem: %s", why));
    }
    // Reconnect once, like MOHAACL; a second drop waits for the
    // player to reopen Community / pa_chat_connect.
    if (!g_reconnectUsed && Cvar_VariableIntegerValue("pa_chat_enabled")) {
        g_reconnectUsed = true;
        g_phase         = PA_CHAT_RECONNECT_WAIT;
        g_reconnectAt   = cls.realtime + 2000;
        PA_Chat_Log("Chat disconnected - reconnecting once...");
    } else {
        g_phase = PA_CHAT_IDLE;
        if (wasJoined || why) {
            PA_Chat_Log("Chat disconnected. Open Community again to reconnect.");
        }
    }
}

static bool PA_Chat_Connect(void)
{
#if PA_CHAT_SOCKETS
    const char *host;
    const char *name;
    int         port;
    struct sockaddr_in addr;

    if (g_phase != PA_CHAT_IDLE && g_phase != PA_CHAT_RECONNECT_WAIT) {
        return true; // already connecting/joined
    }
    if (!Cvar_VariableIntegerValue("pa_chat_enabled")) {
        PA_Chat_Log("Chat is disabled (pa_chat_enabled 0).");
        return false;
    }
    if (!PA_Chat_SocketsInit()) {
        PA_Chat_Log("Chat unavailable: sockets could not start.");
        return false;
    }
    host = Cvar_VariableString("pa_chat_host");
    if (!host || !*host) {
        host = "irc.gamesurge.net";
    }
    port = Cvar_VariableIntegerValue("pa_chat_port");
    if (port < 1 || port > 65535) {
        port = 6667;
    }
    name = Cvar_VariableString("ui_name");
    if (!name || !*name) {
        name = Cvar_VariableString("name");
    }
    g_nickSuffix          = 0;
    g_disconnectRequested = false;
    g_nick                = PA_Chat_SanitizeNick(name);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((unsigned short)port);
    addr.sin_addr.s_addr = inet_addr(host);
    if (addr.sin_addr.s_addr == INADDR_NONE) {
        struct hostent *hent = gethostbyname(host);
        if (!hent || !hent->h_addr_list[0]) {
            PA_Chat_Log(va("Chat: DNS lookup failed for %s.", host));
            g_phase = PA_CHAT_IDLE;
            return false;
        }
        addr.sin_addr.s_addr = *(unsigned long *)hent->h_addr_list[0];
    }
    g_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_socket == PA_CHAT_INVALID_SOCKET) {
        PA_Chat_Log(va("Chat: socket failed (%d).", PA_Chat_SocketError()));
        g_phase = PA_CHAT_IDLE;
        return false;
    }
    PA_Chat_SetNonBlocking(g_socket);
    if (connect(g_socket, (struct sockaddr *)&addr, sizeof(addr)) != 0
        && !PA_Chat_WouldBlock(PA_Chat_SocketError())) {
        int err = PA_Chat_SocketError();
        PA_Chat_Close();
        PA_Chat_Log(va("Chat: connect to %s:%d failed (%d).", host, port, err));
        g_phase = PA_CHAT_IDLE;
        return false;
    }
    g_phase      = PA_CHAT_CONNECTING;
    g_phaseSince = cls.realtime;
    PA_Chat_Log(va("Connecting to chat (%s %s, no login)...", host, PA_Chat_Channel()));
    return true;
#else
    PA_Chat_Log("Chat unavailable on this platform.");
    return false;
#endif
}

void CL_PA_Chat_AutoConnect(void)
{
    if (Cvar_VariableIntegerValue("pa_chat_enabled")
        && Cvar_VariableIntegerValue("pa_chat_autoconnect")) {
        g_reconnectUsed = false;
        PA_Chat_Connect();
    }
}

bool CL_PA_Chat_IsJoined(void)
{
    return g_phase == PA_CHAT_JOINED;
}

bool CL_PA_Chat_Send(const char *text, const char *whisperTarget)
{
    std::string clean = text ? text : "";
    std::string target;
    std::string line;
    size_t      i;

    for (i = 0; i < clean.size(); i++) {
        if (clean[i] == '\r' || clean[i] == '\n') {
            clean[i] = ' ';
        }
    }
    while (!clean.empty() && clean[0] == ' ') {
        clean.erase(clean.begin());
    }
    while (!clean.empty() && clean[clean.size() - 1] == ' ') {
        clean.erase(clean.end() - 1);
    }
    if (clean.empty()) {
        return false;
    }
    if (!Cvar_VariableIntegerValue("pa_chat_enabled")) {
        return false;
    }
    if (clean.size() > 400) {
        clean.resize(400);
    }
    target = whisperTarget && *whisperTarget ? PA_Chat_SanitizeNick(whisperTarget)
                                             : PA_Chat_Channel();
    // IRC lines top out at 512 bytes including CRLF (MOHAACL).
    {
        std::string prefix = "PRIVMSG " + target + " :";
        if (prefix.size() + clean.size() > 510) {
            clean.resize(510 - prefix.size());
        }
        line = prefix + clean;
    }
    if (!PA_Chat_ReserveFlood(clean)) {
        PA_Chat_Log("Excess flood protection - wait a moment before sending more.");
        return true; // handled; do not fall back to local echo
    }
    if (g_phase == PA_CHAT_IDLE || g_phase == PA_CHAT_RECONNECT_WAIT) {
        g_reconnectUsed = false;
        if (!PA_Chat_Connect()) {
            return false;
        }
    }
    if (g_phase == PA_CHAT_JOINED) {
        PA_Chat_SendRaw(line);
        if (clean.compare(0, 13, "MOHAACL-GAME ") == 0
            || clean.compare(0, 20, "MOHAACL-GAME-CLOSED ") == 0) {
            return true; // room announcement, not chat text
        }
        PA_Chat_Log(va(
            "%s%s: %s", whisperTarget && *whisperTarget ? "(whisper) " : "", g_nick.c_str(),
            PA_Chat_CleanDisplay(clean).c_str()
        ));
    } else {
        g_pendingSends.push_back(line);
        PA_Chat_Log(va("%s: %s (sending once connected)", g_nick.c_str(),
                       PA_Chat_CleanDisplay(clean).c_str()));
    }
    return true;
}

// ------------------------------------------------------------------
// Line handling (mirrors ChatClient.vb HandleLine)
// ------------------------------------------------------------------

static void PA_Chat_AddUser(const std::string& nick)
{
    size_t i;
    if (nick.empty()) {
        return;
    }
    for (i = 0; i < g_users.size(); i++) {
        if (!Q_stricmp(g_users[i].c_str(), nick.c_str())) {
            return;
        }
    }
    g_users.push_back(nick);
}

static void PA_Chat_RemoveUser(const std::string& nick)
{
    size_t i;
    for (i = 0; i < g_users.size(); i++) {
        if (!Q_stricmp(g_users[i].c_str(), nick.c_str())) {
            g_users.erase(g_users.begin() + i);
            return;
        }
    }
}

static void PA_Chat_HandleLine(const std::string& rawLine)
{
    std::string              line = rawLine;
    std::string              prefix, rest, trailing, command, senderNick;
    std::vector<std::string> parts;
    size_t                   pos, start;

    if (!line.empty() && line[line.size() - 1] == '\r') {
        line.erase(line.end() - 1);
    }
    if (line.empty()) {
        return;
    }
    rest = line;
    if (rest[0] == ':') {
        pos = rest.find(' ');
        if (pos == std::string::npos) {
            return;
        }
        prefix = rest.substr(1, pos - 1);
        rest   = rest.substr(pos + 1);
    }
    pos = rest.find(" :");
    if (pos != std::string::npos) {
        trailing = rest.substr(pos + 2);
        rest     = rest.substr(0, pos);
    }
    start = 0;
    while (start < rest.size()) {
        pos = rest.find(' ', start);
        if (pos == std::string::npos) {
            parts.push_back(rest.substr(start));
            break;
        }
        if (pos > start) {
            parts.push_back(rest.substr(start, pos - start));
        }
        start = pos + 1;
    }
    if (parts.empty()) {
        return;
    }
    command = parts[0];
    {
        size_t i;
        for (i = 0; i < command.size(); i++) {
            if (command[i] >= 'a' && command[i] <= 'z') {
                command[i] = (char)(command[i] - 'a' + 'A');
            }
        }
    }
    senderNick = prefix;
    pos        = senderNick.find('!');
    if (pos != std::string::npos) {
        senderNick = senderNick.substr(0, pos);
    }

    if (command == "PING") {
        std::string token = !trailing.empty() ? trailing
                            : parts.size() > 1 ? parts[1] : "";
        PA_Chat_SendRaw("PONG :" + token);
    } else if (command == "001") {
        g_phase      = PA_CHAT_JOINING;
        g_phaseSince = cls.realtime;
        PA_Chat_SendRaw(std::string("JOIN ") + PA_Chat_Channel());
    } else if (command == "433") {
        // Nickname in use: append digits and try again.
        if (g_phase != PA_CHAT_JOINED) {
            g_nickSuffix++;
            g_nick = PA_Chat_SanitizeNick(g_nick.c_str()) + va("%d", g_nickSuffix);
            PA_Chat_Log(va("That chat name was taken - using %s.", g_nick.c_str()));
            PA_Chat_SendRaw("NICK " + g_nick);
        }
    } else if (command == "JOIN") {
        PA_Chat_AddUser(senderNick);
        if (!Q_stricmp(senderNick.c_str(), g_nick.c_str())) {
            size_t i;
            g_phase         = PA_CHAT_JOINED;
            g_reconnectUsed = false;
            // NAMES (353/366) lands after our JOIN echo, so no
            // user count here -- pa_chat_users has the real list.
            PA_Chat_Log(va(
                "Connected to GameSurge %s as %s.", PA_Chat_Channel(), g_nick.c_str()
            ));
            Cvar_Set("ui_chat_channel", PA_Chat_Channel());
            for (i = 0; i < g_pendingSends.size(); i++) {
                PA_Chat_SendRaw(g_pendingSends[i]);
            }
            g_pendingSends.clear();
        } else {
            PA_Chat_Log(va("%s joined the chat.", PA_Chat_CleanDisplay(senderNick).c_str()));
        }
    } else if (command == "PART" || command == "QUIT") {
        PA_Chat_RemoveUser(senderNick);
        if (Q_stricmp(senderNick.c_str(), g_nick.c_str())) {
            PA_Chat_Log(va("%s left the chat.", PA_Chat_CleanDisplay(senderNick).c_str()));
        }
    } else if (command == "NICK") {
        std::string newNick = !trailing.empty() ? trailing
                              : parts.size() > 1 ? parts[1] : "";
        if (!newNick.empty()) {
            PA_Chat_RemoveUser(senderNick);
            PA_Chat_AddUser(newNick);
            if (!Q_stricmp(senderNick.c_str(), g_nick.c_str())) {
                g_nick = newNick;
            }
            PA_Chat_Log(va(
                "%s is now %s.", PA_Chat_CleanDisplay(senderNick).c_str(),
                PA_Chat_CleanDisplay(newNick).c_str()
            ));
        }
    } else if (command == "PRIVMSG") {
        std::string target = parts.size() > 1 ? parts[1] : "";
        bool        whisper = Q_stricmp(target.c_str(), PA_Chat_Channel()) != 0;
        if (PA_Social_IsIgnored(senderNick.c_str())) {
            return;
        }
        if (PA_Chat_ParseRoom(senderNick, trailing)
            || PA_Chat_ParseRoomClosed(senderNick, trailing)) {
            return;
        }
        if (!trailing.empty()) {
            PA_Chat_Log(va(
                "%s%s: %s", whisper ? "(whisper) " : "",
                PA_Chat_CleanDisplay(senderNick).c_str(),
                PA_Chat_CleanDisplay(trailing).c_str()
            ));
        }
    } else if (command == "353") {
        // NAMES reply: accumulate until 366 ends the list.
        size_t i = 0;
        while (i < trailing.size()) {
            size_t      sp = trailing.find(' ', i);
            std::string name = trailing.substr(i, sp == std::string::npos ? sp : sp - i);
            while (!name.empty() && strchr("@%+&~", name[0])) {
                name.erase(name.begin());
            }
            if (!name.empty()) {
                size_t j;
                bool   seen = false;
                for (j = 0; j < g_pendingNames.size(); j++) {
                    if (!Q_stricmp(g_pendingNames[j].c_str(), name.c_str())) {
                        seen = true;
                    }
                }
                if (!seen) {
                    g_pendingNames.push_back(name);
                }
            }
            if (sp == std::string::npos) {
                break;
            }
            i = sp + 1;
        }
    } else if (command == "366") {
        g_users        = g_pendingNames;
        g_pendingNames.clear();
    } else if (command == "332") {
        if (!trailing.empty()) {
            PA_Chat_Log(va("Topic: %s", PA_Chat_CleanDisplay(trailing).c_str()));
        }
    } else if (command == "ERROR") {
        PA_Chat_Log(va("Chat error: %s", PA_Chat_CleanDisplay(trailing).c_str()));
    } else if (command.size() == 3 && command[0] >= '4' && command[0] <= '5'
               && !trailing.empty()) {
        // Server refusals worth surfacing (banned, channel full...)
        PA_Chat_Log(va("Chat: %s", PA_Chat_CleanDisplay(trailing).c_str()));
    }
}

void CL_PA_Chat_Frame(void)
{
#if PA_CHAT_SOCKETS
    if (g_phase == PA_CHAT_RECONNECT_WAIT) {
        if (cls.realtime >= g_reconnectAt) {
            g_phase = PA_CHAT_IDLE;
            PA_Chat_Connect();
        }
        return;
    }
    if (g_phase == PA_CHAT_IDLE || g_socket == PA_CHAT_INVALID_SOCKET) {
        return;
    }
    // A dropped SYN / silent server used to leave chat in
    // CONNECTING/REGISTERING/JOINING forever (no retry, status
    // stuck on "connecting"). Time out into the reconnect-once
    // path like any other drop.
    if ((g_phase == PA_CHAT_CONNECTING || g_phase == PA_CHAT_REGISTERING
         || g_phase == PA_CHAT_JOINING)
        && cls.realtime - g_phaseSince > 15000) {
        PA_Chat_Dropped("timed out connecting");
        return;
    }
    if (g_phase == PA_CHAT_CONNECTING) {
        fd_set         writeSet, exceptSet;
        struct timeval tv = {0, 0};
        FD_ZERO(&writeSet);
        FD_ZERO(&exceptSet);
        FD_SET(g_socket, &writeSet);
        FD_SET(g_socket, &exceptSet);
        if (select((int)g_socket + 1, NULL, &writeSet, &exceptSet, &tv) > 0) {
            int err = 0;
#if defined(_WIN32)
            int errLen = sizeof(err);
#else
            socklen_t errLen = sizeof(err);
#endif
            getsockopt(g_socket, SOL_SOCKET, SO_ERROR, (char *)&err, &errLen);
            if (err != 0) {
                PA_Chat_Dropped(va("connect failed (%d)", err));
                return;
            }
            g_phase      = PA_CHAT_REGISTERING;
            g_phaseSince = cls.realtime;
            PA_Chat_SendRaw("NICK " + g_nick);
            PA_Chat_SendRaw("USER " + g_nick + " 0 * :OpenMOHTech Pacific Assault");
        } else {
            return;
        }
    }
    PA_Chat_FlushOut();
    for (;;) {
        char buf[4096];
        int  n = (int)recv(g_socket, buf, sizeof(buf), 0);
        if (n > 0) {
            size_t pos;
            g_inBuffer.append(buf, (size_t)n);
            if (g_inBuffer.size() > 65536) {
                PA_Chat_Dropped("server sent too much data");
                return;
            }
            while ((pos = g_inBuffer.find('\n')) != std::string::npos) {
                std::string line = g_inBuffer.substr(0, pos);
                g_inBuffer.erase(0, pos + 1);
                PA_Chat_HandleLine(line);
                if (g_phase == PA_CHAT_IDLE || g_socket == PA_CHAT_INVALID_SOCKET) {
                    return;
                }
            }
            PA_Chat_FlushOut();
            if (n < (int)sizeof(buf)) {
                break;
            }
        } else if (n == 0) {
            PA_Chat_Dropped(NULL);
            return;
        } else {
            if (!PA_Chat_WouldBlock(PA_Chat_SocketError())) {
                PA_Chat_Dropped(va("receive failed (%d)", PA_Chat_SocketError()));
            }
            return;
        }
    }
#endif
}

// ------------------------------------------------------------------
// Commands
// ------------------------------------------------------------------

static void PA_Chat_Connect_f(void)
{
    g_reconnectUsed = false;
    if (Cmd_Argc() > 1) {
        Cvar_Set("pa_chat_host", Cmd_Argv(1));
    }
    if (Cmd_Argc() > 2) {
        Cvar_Set("pa_chat_port", Cmd_Argv(2));
    }
    if (Cmd_Argc() > 3 && Q_stricmp(Cmd_Argv(3), "#mohaacl")) {
        Com_Printf("pa_chat: only room is #mohaacl, ignoring channel %s\n", Cmd_Argv(3));
    }
    Cvar_Set("pa_chat_channel", "#mohaacl");
    PA_Chat_Connect();
}

static void PA_Chat_Disconnect_f(void)
{
    g_disconnectRequested = true;
    g_pendingSends.clear();
    if (g_phase != PA_CHAT_IDLE) {
        PA_Chat_SendRaw("QUIT :OpenMOHTech Pacific Assault closing");
        PA_Chat_FlushOut();
        PA_Chat_Close();
        g_phase = PA_CHAT_IDLE;
        PA_Chat_Log("Chat disconnected.");
    }
}

static void PA_Chat_Say_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_chat_say <text>\n");
        return;
    }
    CL_PA_Chat_Send(Cmd_Args(), NULL);
}

static void PA_Chat_Status_f(void)
{
    static const char *phaseNames[] = {
        "idle", "connecting", "registering", "joining", "joined", "reconnect wait"
    };
    Com_Printf(
        "pa_chat: %s, %s:%s %s as %s, %d users, %d rooms (MOHAACL chat, no login)\n",
        phaseNames[g_phase], Cvar_VariableString("pa_chat_host"),
        Cvar_VariableString("pa_chat_port"), PA_Chat_Channel(), g_nick.c_str(),
        (int)g_users.size(), (int)g_rooms.size()
    );
    PA_Chat_Log(va(
        "Chat %s: %s %s as %s, %d in chat, %d room(s).", phaseNames[g_phase],
        Cvar_VariableString("pa_chat_host"), PA_Chat_Channel(), g_nick.c_str(),
        (int)g_users.size(), (int)g_rooms.size()
    ));
}

static void PA_Chat_Users_f(void)
{
    size_t i;
    if (g_users.empty()) {
        PA_Chat_Log("No chat user list yet (not connected?).");
        return;
    }
    PA_Chat_Log(va("%d in %s:", (int)g_users.size(), PA_Chat_Channel()));
    for (i = 0; i < g_users.size(); i++) {
        PA_Chat_Log(va("  %s", PA_Chat_CleanDisplay(g_users[i]).c_str()));
    }
}

static void PA_Chat_Rooms_f(void)
{
    size_t i;
    if (g_rooms.empty()) {
        PA_Chat_Log("No game rooms announced in chat yet.");
        return;
    }
    for (i = 0; i < g_rooms.size(); i++) {
        PA_Chat_Log(va(
            "%d. %s (%s, %s) at %s%s", (int)i + 1,
            PA_Chat_CleanDisplay(g_rooms[i].serverName).c_str(),
            PA_Chat_GameName(g_rooms[i].gameIndex),
            PA_Chat_CleanDisplay(g_rooms[i].mapName).c_str(), g_rooms[i].address.c_str(),
            g_rooms[i].passworded ? " (password)" : ""
        ));
    }
}

static void PA_Chat_JoinRoom_f(void)
{
    int index = Cmd_Argc() > 1 ? atoi(Cmd_Argv(1)) - 1 : -1;
    if (index < 0 || index >= (int)g_rooms.size()) {
        PA_Chat_Log("Usage: pa_chat_joinroom <number from pa_chat_rooms>");
        return;
    }
    PA_Chat_Log(va(
        "Joining room %s at %s...", g_rooms[index].serverName.c_str(),
        g_rooms[index].address.c_str()
    ));
    UI_SetReturnMenuToCurrent();
    CL_Connect(g_rooms[index].address.c_str(), netadrtype_t::NA_UNSPEC);
}

// Announce a hosted server as a chat room, MOHAACL format.
// Game index 3 = Pacific Assault (MOHAACL knows 0-2; see header).
static void PA_Chat_Announce_f(void)
{
    const char *address;
    std::string announcement;
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_chat_announce <ip:port> [server name] [map]\n");
        return;
    }
    address      = Cmd_Argv(1);
    announcement = "MOHAACL-GAME v1|3|"
        + PA_Chat_CleanField(Cmd_Argc() > 2 ? Cmd_Argv(2)
                                            : Cvar_VariableString("ui_hostname"))
        + "|" + PA_Chat_CleanField(Cmd_Argc() > 3 ? Cmd_Argv(3) : Cvar_VariableString("ui_dmmap"))
        + "|" + va("%d", Cvar_VariableIntegerValue("ui_gametype")) + "|"
        + va("%d", Cvar_VariableIntegerValue("sv_maxclients")) + "|"
        + PA_Chat_CleanField(address) + "|"
        + (Cvar_VariableIntegerValue("ui_passworded") ? "1" : "0");
    if (CL_PA_Chat_Send(announcement.c_str(), NULL)) {
        PA_Chat_Log(va("Announced room at %s in %s.", address, PA_Chat_Channel()));
    }
}

static void PA_Chat_AnnounceClosed_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: pa_chat_announce_closed <ip:port>\n");
        return;
    }
    CL_PA_Chat_Send(va("MOHAACL-GAME-CLOSED v1|%s", Cmd_Argv(1)), NULL);
}

void CL_PA_Chat_InitCommands(void)
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    Cvar_Get("pa_chat_enabled", "1", CVAR_ARCHIVE);
    Cvar_Get("pa_chat_autoconnect", "1", CVAR_ARCHIVE);
    Cvar_Get("pa_chat_host", "irc.gamesurge.net", CVAR_ARCHIVE);
    Cvar_Get("pa_chat_port", "6667", CVAR_ARCHIVE);
    Cvar_Get("pa_chat_channel", "#mohaacl", CVAR_ARCHIVE);
    Cvar_Set("pa_chat_channel", "#mohaacl"); // one room only, see PA_Chat_Channel
    Cmd_AddCommand("pa_chat_connect", PA_Chat_Connect_f);
    Cmd_AddCommand("pa_chat_disconnect", PA_Chat_Disconnect_f);
    Cmd_AddCommand("pa_chat_say", PA_Chat_Say_f);
    Cmd_AddCommand("pa_chat_status", PA_Chat_Status_f);
    Cmd_AddCommand("pa_chat_users", PA_Chat_Users_f);
    Cmd_AddCommand("pa_chat_rooms", PA_Chat_Rooms_f);
    Cmd_AddCommand("pa_chat_joinroom", PA_Chat_JoinRoom_f);
    Cmd_AddCommand("pa_chat_announce", PA_Chat_Announce_f);
    Cmd_AddCommand("pa_chat_announce_closed", PA_Chat_AnnounceClosed_f);
}
