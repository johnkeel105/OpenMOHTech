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

// cl_pa_master.cpp : Pacific Assault Internet master query.
//
// Retail PA browsed Internet servers through GameSpy (gamename
// "mohpa") behind the EA login. The account gate is gone and is
// not coming back: a server list never needed a login, only the
// EA account check in front of it did. This implements the
// GameSpy master protocol directly, pointed by cvars so any
// community master that serves "mohpa" can be used:
//
//   pa_master_host     master.333networks.com (default)
//   pa_master_port     28900 (GameSpy list port; 27900 was the
//                      heartbeat port and the old placeholder
//                      default, migrated once below)
//   pa_master_gamename mohpa
//   pa_master_engine   validate gamename (default: gamename)
//   pa_master_secret   6-char GameSpy secret key for mohpa.
//                      Unknown/not registered anywhere yet, so
//                      empty by default: the query then uses the
//                      plain (enctype 0) list form. Set it (and
//                      pa_master_enctype 2) when a master
//                      registers mohpa with a secret.
//   pa_master_enctype  -1 auto (2 with secret, else 0), 0, 2
//   pa_master_timeout  overall budget in ms (default 8000)
//   pa_master_enabled  1 (0 = LAN/bookmarks only)
//
// Protocol (same as code/gamespy/gserverlist.c, which the AA
// browser uses against the com_master* hosts):
//   TCP connect, master sends "\secure\<6 chars>", client answers
//   "\gamename\<engine>\gamever\2\location\0\validate\<encoded>
//   [\enctype\2]\final\\queryid\1.1\" then
//   "\list\cmp\gamename\<gamename>\final\".
//   Enctype 2 list data is a crypt-key header (key length ^ 0xEC,
//   key bytes XORed with the secret) followed by encrypted
//   6-byte ip/port records ending in "\final\"; plain list data
//   is parsed as "\ip\<ip:port>" text or bare 6-byte records.
//   Each listed server then gets a UDP "\status\" query on its
//   query port; hostname/map/players/hostport come from that
//   reply. Servers that do not answer stay listed as "(no
//   reply)" -- they are real master results, just unqueried.
//
// Graceful failure is the point: no master, DNS failure, refused
// connection, rejected validate, empty list, or a VM that blocks
// sockets all end in a status line and an empty Internet list.
// Nothing is ever invented to fill the list.

#include "cl_ui.h"
#include "cl_pa_master.h"

#include <string.h>
#include <stdlib.h>
#include <atomic>
#include <thread>

// GameSpy SDK helpers (code/gamespy/gutil.c, linked with client).
extern "C" {
void cengine_gs_encode(unsigned char *ins, int size, unsigned char *result);
void cengine_gs_encrypt(unsigned char *key, int key_len, unsigned char *buffer_ptr, int buffer_len);

// crypt_key layout must match code/gamespy/gutil.h.
typedef struct {
    unsigned int   F[256];
    unsigned int   x_stack[16];
    unsigned int   y_stack[16];
    unsigned int   z_stack[16];
    int            index;
    unsigned int   x, y, z;
    unsigned int   tree_num;
    unsigned int   keydata[16];
    unsigned char *keyptr;
} pa_crypt_key;
void init_crypt_key(const unsigned char *key, unsigned int bytes_in_key, pa_crypt_key *L);
void crypt_docrypt(pa_crypt_key *L, unsigned char *data, int datalen);
}

// ------------------------------------------------------------------
// Socket layer (desktop only; Vita/Switch report unavailable)
// ------------------------------------------------------------------

#if defined(_WIN32)
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #define PA_MASTER_SOCKETS 1
typedef SOCKET pa_socket_t;
    #define PA_INVALID_SOCKET INVALID_SOCKET
static void PA_CloseSocket(pa_socket_t s)
{
    closesocket(s);
}
static int PA_SocketError(void)
{
    return WSAGetLastError();
}
static bool PA_WouldBlock(int err)
{
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
}
static void PA_SetNonBlocking(pa_socket_t s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
static bool PA_SocketsInit(void)
{
    static bool done = false;
    if (!done) {
        WSADATA wsa;
        done = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }
    return done;
}
#elif defined(__vita__) || defined(__SWITCH__)
    #define PA_MASTER_SOCKETS 0
#else
    #include <sys/socket.h>
    #include <sys/select.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <fcntl.h>
    #include <unistd.h>
    #include <errno.h>
    #define PA_MASTER_SOCKETS 1
typedef int pa_socket_t;
    #define PA_INVALID_SOCKET (-1)
static void PA_CloseSocket(pa_socket_t s)
{
    close(s);
}
static int PA_SocketError(void)
{
    return errno;
}
static bool PA_WouldBlock(int err)
{
    return err == EWOULDBLOCK || err == EAGAIN || err == EINPROGRESS || err == EALREADY;
}
static void PA_SetNonBlocking(pa_socket_t s)
{
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
}
static bool PA_SocketsInit(void)
{
    return true;
}
#endif

// ------------------------------------------------------------------
// State
// ------------------------------------------------------------------

enum PAMasterPhase {
    PA_MASTER_IDLE,
    PA_MASTER_RESOLVING, // DNS on a worker thread, UI never blocks
    PA_MASTER_CONNECTING,
    PA_MASTER_WAIT_SECURE,
    PA_MASTER_WAIT_LIST,
    PA_MASTER_QUERYING, // UDP \status\ to listed servers
    PA_MASTER_DONE,
    PA_MASTER_FAILED
};

static PAMasterPhase                 g_phase = PA_MASTER_IDLE;
static std::vector<PAInternetServer> g_servers;
static std::string                   g_status = "Internet master not queried yet";
static int                           g_startTime;
static int                           g_queryStart;
static int                           g_enctype;
static std::string                   g_secret;
static std::string                   g_buffer; // TCP list bytes (binary-safe)
static bool                          g_cryptReady;
#if PA_MASTER_SOCKETS
static pa_socket_t g_tcp = PA_INVALID_SOCKET;
static pa_socket_t g_udp = PA_INVALID_SOCKET;
static pa_crypt_key g_crypt;
#endif
static std::vector<int> g_sentAt; // per-server UDP send time, 0 = not sent
static std::vector<int> g_attempts; // per-server UDP \status\ sends
// Nonblocking DNS: worker thread resolves, Poll picks the result
// up.  Generation guards against a stale thread from an earlier
// query landing in a later one.
static std::atomic<int> g_dnsState(0); // 0 idle 1 running 2 done 3 failed
static std::atomic<int> g_dnsDoneGen(0);
static int              g_dnsGen = 0;
static std::string      g_dnsAddr; // written before g_dnsState=2

static bool PA_Master_SetStatus(const char *status)
{
    if (g_status == status) {
        return false;
    }
    g_status = status;
    Com_Printf("pa_master: %s\n", status);
    return true;
}

void CL_PA_Master_Defaults(void)
{
    Cvar_Get("pa_master_enabled", "1", CVAR_ARCHIVE);
    Cvar_Get("pa_master_host", "master.333networks.com", CVAR_ARCHIVE);
    Cvar_Get("pa_master_port", "28900", CVAR_ARCHIVE);
    Cvar_Get("pa_master_gamename", "mohpa", CVAR_ARCHIVE);
    Cvar_Get("pa_master_engine", "", CVAR_ARCHIVE);
    Cvar_Get("pa_master_secret", "", CVAR_ARCHIVE);
    Cvar_Get("pa_master_enctype", "-1", CVAR_ARCHIVE);
    Cvar_Get("pa_master_timeout", "8000", CVAR_ARCHIVE);
    // One-time migration: the placeholder defaulted the port to
    // 27900 (heartbeat). The list protocol lives on 28900.
    if (!Cvar_VariableIntegerValue("pa_master_migrated")) {
        Cvar_Get("pa_master_migrated", "0", CVAR_ARCHIVE);
        if (Cvar_VariableIntegerValue("pa_master_port") == 27900) {
            Cvar_SetValue("pa_master_port", 28900);
            Com_Printf("pa_master: migrated pa_master_port 27900 -> 28900 (list port)\n");
        }
        Cvar_SetValue("pa_master_migrated", 1);
    }
}

bool CL_PA_Master_Active(void)
{
    return g_phase == PA_MASTER_RESOLVING || g_phase == PA_MASTER_CONNECTING
        || g_phase == PA_MASTER_WAIT_SECURE
        || g_phase == PA_MASTER_WAIT_LIST || g_phase == PA_MASTER_QUERYING;
}

const std::vector<PAInternetServer>& CL_PA_Master_Servers(void)
{
    return g_servers;
}

const char *CL_PA_Master_Status(void)
{
    return g_status.c_str();
}

#if PA_MASTER_SOCKETS

static void PA_Master_CloseSockets(void)
{
    if (g_tcp != PA_INVALID_SOCKET) {
        PA_CloseSocket(g_tcp);
        g_tcp = PA_INVALID_SOCKET;
    }
    if (g_udp != PA_INVALID_SOCKET) {
        PA_CloseSocket(g_udp);
        g_udp = PA_INVALID_SOCKET;
    }
}

static bool PA_Master_Fail(const char *whyArg)
{
    std::string why = whyArg; // callers pass va() buffers
    PA_Master_CloseSockets();
    g_phase = PA_MASTER_FAILED;
    // Keep whatever real results arrived before the failure.
    return PA_Master_SetStatus(
        va("Internet master %s:%d: %s (%d server(s) listed, no login needed)",
           Cvar_VariableString("pa_master_host"),
           Cvar_VariableIntegerValue("pa_master_port"),
           why.c_str(),
           (int)g_servers.size())
    );
}

static void PA_Master_AddServer(const char *ip, int queryPort)
{
    PAInternetServer server;
    size_t           i;

    if (!ip || !*ip || queryPort <= 0 || queryPort > 65535 || g_servers.size() >= 256) {
        return;
    }
    server.address = va("%s:%d", ip, queryPort);
    for (i = 0; i < g_servers.size(); i++) {
        if (g_servers[i].address == server.address) {
            return;
        }
    }
    server.name        = "(no reply)";
    server.map         = "-";
    server.gametype    = "-";
    server.joinAddress = va("%s:%d", ip, PORT_SERVER);
    server.clients     = -1;
    server.maxClients  = -1;
    server.ping        = -1;
    server.gameType    = 0;
    server.needpass    = false;
    server.dedicated   = false;
    server.pure        = false;
    g_servers.push_back(server);
    g_sentAt.push_back(0);
    g_attempts.push_back(0);
}

// Parse plain list data: "\ip\<ip:port>" text, or bare 6-byte
// ip/port records. Returns true once "\final\" is seen.
static bool PA_Master_ParsePlainList(void)
{
    size_t finalPos = g_buffer.find("\\final\\");
    size_t pos      = 0;

    if (g_buffer.find("\\ip\\") != std::string::npos) {
        while ((pos = g_buffer.find("\\ip\\", pos)) != std::string::npos) {
            size_t      start = pos + 4;
            size_t      end   = g_buffer.find('\\', start);
            std::string entry = g_buffer.substr(
                start, end == std::string::npos ? std::string::npos : end - start
            );
            size_t colon = entry.rfind(':');
            if (colon != std::string::npos) {
                PA_Master_AddServer(
                    entry.substr(0, colon).c_str(), atoi(entry.c_str() + colon + 1)
                );
            } else if (!entry.empty()) {
                PA_Master_AddServer(entry.c_str(), 13203);
            }
            pos = start;
        }
    } else if (finalPos != std::string::npos && finalPos >= 6 && (finalPos % 6) == 0) {
        size_t off;
        for (off = 0; off + 6 <= finalPos; off += 6) {
            const unsigned char *p = (const unsigned char *)g_buffer.data() + off;
            char                 ip[32];
            Com_sprintf(ip, sizeof(ip), "%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
            PA_Master_AddServer(ip, (p[4] << 8) | p[5]);
        }
    }
    return finalPos != std::string::npos;
}

// Enctype 2: decrypt in place as bytes arrive, then read records.
static bool PA_Master_ParseEncryptedList(void)
{
    size_t off = 0;

    if (!g_cryptReady) {
        if (g_buffer.empty()) {
            return false;
        }
        unsigned int keyLen = (unsigned char)g_buffer[0] ^ 0xEC;
        size_t       i;
        if (keyLen == 0 || keyLen > 64) {
            return false;
        }
        if (g_buffer.size() < 1 + keyLen) {
            return false; // wait for the whole key header
        }
        for (i = 0; i < keyLen && i < g_secret.size(); i++) {
            g_buffer[1 + i] ^= g_secret[i];
        }
        init_crypt_key((const unsigned char *)g_buffer.data() + 1, keyLen, &g_crypt);
        g_buffer.erase(0, 1 + keyLen);
        crypt_docrypt(&g_crypt, (unsigned char *)g_buffer.data(), (int)g_buffer.size());
        g_cryptReady = true;
    }
    while (off + 6 <= g_buffer.size()) {
        if (g_buffer.compare(off, 7, "\\final\\") == 0) {
            g_buffer.erase(0, off + 7);
            return true;
        }
        const unsigned char *p = (const unsigned char *)g_buffer.data() + off;
        char                 ip[32];
        Com_sprintf(ip, sizeof(ip), "%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
        PA_Master_AddServer(ip, (p[4] << 8) | p[5]);
        off += 6;
    }
    g_buffer.erase(0, off);
    return false;
}

static bool PA_Master_SendAll(pa_socket_t s, const char *data, int len)
{
    int sent = 0;
    while (sent < len) {
        int n = (int)send(s, data + sent, len - sent, 0);
        if (n < 0) {
            if (PA_WouldBlock(PA_SocketError())) {
                // Tiny request; a short spin is what the SDK's
                // blocking send would do. Bounded by caller timeout.
                continue;
            }
            return false;
        }
        sent += n;
    }
    return true;
}

// \secure\ challenge -> validate + list request.
static bool PA_Master_SendValidate(const char *challenge)
{
    unsigned char key[6];
    unsigned char buf[6];
    unsigned char encoded[16];
    const char   *gamename = Cvar_VariableString("pa_master_gamename");
    const char   *engine   = Cvar_VariableString("pa_master_engine");
    char          request[512];
    int           i;

    if (!engine || !*engine) {
        engine = gamename;
    }
    memset(key, 0, sizeof(key));
    for (i = 0; i < 6 && g_secret[i]; i++) {
        key[i] = (unsigned char)g_secret[i];
    }
    memcpy(buf, challenge, 6);
    cengine_gs_encrypt(key, 6, buf, 6);
    if (g_enctype == 2) {
        for (i = 0; i < 6; i++) {
            buf[i] ^= key[i];
        }
    }
    cengine_gs_encode(buf, 6, encoded);

    Com_sprintf(
        request,
        sizeof(request),
        "\\gamename\\%s\\gamever\\2\\location\\0\\validate\\%s%s\\final\\\\queryid\\1.1\\",
        engine,
        encoded,
        g_enctype == 2 ? "\\enctype\\2" : ""
    );
    if (!PA_Master_SendAll(g_tcp, request, (int)strlen(request))) {
        return false;
    }
    Com_sprintf(request, sizeof(request), "\\list\\cmp\\gamename\\%s\\final\\", gamename);
    return PA_Master_SendAll(g_tcp, request, (int)strlen(request));
}

static void PA_Master_SendStatusQuery(size_t i)
{
    std::string        address = g_servers[i].address;
    size_t             colon   = address.rfind(':');
    struct sockaddr_in addr;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((unsigned short)atoi(address.c_str() + colon + 1));
    addr.sin_addr.s_addr = inet_addr(address.substr(0, colon).c_str());
    if (addr.sin_addr.s_addr == INADDR_NONE) {
        return;
    }
    if (sendto(g_udp, "\\status\\", 8, 0, (struct sockaddr *)&addr, sizeof(addr)) >= 0) {
        g_sentAt[i] = cls.realtime;
        g_attempts[i]++;
    }
}

static void PA_Master_BeginUdpQueries(void)
{
    size_t i;

    if (g_tcp != PA_INVALID_SOCKET) {
        PA_CloseSocket(g_tcp);
        g_tcp = PA_INVALID_SOCKET;
    }
    g_phase      = PA_MASTER_QUERYING;
    g_queryStart = cls.realtime;
    g_udp        = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_udp == PA_INVALID_SOCKET) {
        // List itself is real; only the detail query is lost.
        g_phase = PA_MASTER_DONE;
        PA_Master_SetStatus(
            va("Internet master: %d server(s) listed (UDP query unavailable)", (int)g_servers.size())
        );
        return;
    }
    PA_SetNonBlocking(g_udp);
    for (i = 0; i < g_servers.size(); i++) {
        PA_Master_SendStatusQuery(i);
    }
    PA_Master_SetStatus(
        va("Internet master: %d server(s) listed, querying...", (int)g_servers.size())
    );
}

static const char *PA_Master_InfoValue(const std::string& info, const char *key, std::string& out)
{
    std::string needle = va("\\%s\\", key);
    size_t      pos    = info.find(needle);
    size_t      end;

    out.clear();
    if (pos == std::string::npos) {
        return NULL;
    }
    pos += needle.size();
    end = info.find('\\', pos);
    out = info.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    return out.c_str();
}

static bool PA_Master_PollUdp(void)
{
    bool changed = false;

    for (;;) {
        char               buf[4096];
        struct sockaddr_in from;
#if defined(_WIN32)
        int fromLen = sizeof(from);
#else
        socklen_t fromLen = sizeof(from);
#endif
        int n = (int)recvfrom(g_udp, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fromLen);
        if (n < 0) {
            break; // would-block or error: nothing more this frame
        }
        buf[n] = '\0';
        {
            std::string info(buf, n);
            std::string address = va(
                "%s:%d", inet_ntoa(from.sin_addr), (int)ntohs(from.sin_port)
            );
            size_t i;
            for (i = 0; i < g_servers.size(); i++) {
                std::string value;
                if (g_servers[i].address != address) {
                    continue;
                }
                if (PA_Master_InfoValue(info, "hostname", value) && !value.empty()) {
                    g_servers[i].name = value;
                }
                if (PA_Master_InfoValue(info, "mapname", value) && !value.empty()) {
                    g_servers[i].map = value;
                }
                if (PA_Master_InfoValue(info, "gametype", value) && !value.empty()) {
                    g_servers[i].gametype = value;
                }
                if (PA_Master_InfoValue(info, "numplayers", value)) {
                    g_servers[i].clients = atoi(value.c_str());
                }
                if (PA_Master_InfoValue(info, "maxplayers", value)) {
                    g_servers[i].maxClients = atoi(value.c_str());
                }
                if (PA_Master_InfoValue(info, "gametype_i", value)) {
                    g_servers[i].gameType = atoi(value.c_str());
                }
                if (PA_Master_InfoValue(info, "needpass", value)) {
                    g_servers[i].needpass = atoi(value.c_str()) != 0;
                }
                if (PA_Master_InfoValue(info, "dedicated", value)) {
                    g_servers[i].dedicated = atoi(value.c_str()) != 0;
                }
                if (PA_Master_InfoValue(info, "pure", value)) {
                    g_servers[i].pure = atoi(value.c_str()) != 0;
                }
                if (PA_Master_InfoValue(info, "hostport", value) && atoi(value.c_str()) > 0) {
                    size_t colon = address.rfind(':');
                    g_servers[i].joinAddress =
                        address.substr(0, colon) + ":" + value;
                }
                if (g_sentAt[i]) {
                    g_servers[i].ping = cls.realtime - g_sentAt[i];
                }
                changed = true;
                break;
            }
        }
    }
    return changed;
}

static bool PA_Master_Connect(struct sockaddr_in addr);

bool CL_PA_Master_Start(void)
{
    const char        *host;
    int                port;
    struct sockaddr_in addr;

    CL_PA_Master_Defaults();
    if (!Cvar_VariableIntegerValue("pa_master_enabled")) {
        PA_Master_SetStatus("Internet master disabled (pa_master_enabled 0); LAN/bookmarks only");
        return false;
    }
    if (Cvar_VariableIntegerValue("ui_hide_internet")) {
        PA_Master_SetStatus("Internet servers hidden by filter; LAN/bookmarks only");
        return false;
    }
    if (CL_PA_Master_Active()) {
        return true; // already querying
    }
    host     = Cvar_VariableString("pa_master_host");
    port     = Cvar_VariableIntegerValue("pa_master_port");
    g_secret = Cvar_VariableString("pa_master_secret");
    g_enctype = Cvar_VariableIntegerValue("pa_master_enctype");
    if (g_enctype < 0) {
        g_enctype = g_secret.empty() ? 0 : 2;
    }
    g_servers.clear();
    g_sentAt.clear();
    g_attempts.clear();
    g_buffer.clear();
    g_cryptReady = false;
    g_startTime  = cls.realtime;
    if (!host || !*host || port <= 0 || port > 65535) {
        g_phase = PA_MASTER_FAILED;
        PA_Master_SetStatus("Internet master not configured (pa_master_host/port); LAN/bookmarks only");
        return false;
    }
    if (g_enctype == 2 && g_secret.empty()) {
        g_phase = PA_MASTER_FAILED;
        PA_Master_SetStatus(
            "Internet master needs pa_master_secret for enctype 2; LAN/bookmarks only"
        );
        return false;
    }
    if (!PA_SocketsInit()) {
        g_phase = PA_MASTER_FAILED;
        PA_Master_SetStatus("Internet master: sockets unavailable; LAN/bookmarks only");
        return false;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((unsigned short)port);
    addr.sin_addr.s_addr = inet_addr(host);
    if (addr.sin_addr.s_addr == INADDR_NONE) {
        // Resolve on a worker thread: gethostbyname on a dead
        // host used to freeze the UI for the DNS timeout.
        std::string hostCopy = host;
        int         gen      = ++g_dnsGen;

        g_dnsState.store(1);
        g_phase = PA_MASTER_RESOLVING;
        PA_Master_SetStatus(
            va("Querying Internet master %s:%d gamename %s (no login)...",
               host, port, Cvar_VariableString("pa_master_gamename"))
        );
        std::thread([hostCopy, gen]() {
            struct addrinfo hints;
            struct addrinfo *res = NULL;
            char             ip[64] = "";

            memset(&hints, 0, sizeof(hints));
            hints.ai_family   = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(hostCopy.c_str(), NULL, &hints, &res) == 0 && res) {
                struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
                Q_strncpyz(ip, inet_ntoa(sin->sin_addr), sizeof(ip));
                freeaddrinfo(res);
            }
            if (ip[0]) {
                g_dnsAddr = ip;
                g_dnsDoneGen.store(gen);
                g_dnsState.store(2);
            } else {
                g_dnsDoneGen.store(gen);
                g_dnsState.store(3);
            }
        }).detach();
        return true;
    }
    return PA_Master_Connect(addr);
}

static bool PA_Master_Connect(struct sockaddr_in addr)
{
    const char *host = Cvar_VariableString("pa_master_host");
    int         port = Cvar_VariableIntegerValue("pa_master_port");

    g_tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_tcp == PA_INVALID_SOCKET) {
        g_phase = PA_MASTER_FAILED;
        PA_Master_SetStatus(
            va("Internet master %s:%d: socket failed (%d); LAN/bookmarks only",
               host, port, PA_SocketError())
        );
        return false;
    }
    PA_SetNonBlocking(g_tcp);
    if (connect(g_tcp, (struct sockaddr *)&addr, sizeof(addr)) != 0
        && !PA_WouldBlock(PA_SocketError())) {
        int err = PA_SocketError();
        PA_Master_CloseSockets();
        g_phase = PA_MASTER_FAILED;
        PA_Master_SetStatus(
            va("Internet master %s:%d: connect failed (%d); LAN/bookmarks only", host, port, err)
        );
        return false;
    }
    g_phase = PA_MASTER_CONNECTING;
    PA_Master_SetStatus(
        va("Querying Internet master %s:%d gamename %s (no login)...",
           host, port, Cvar_VariableString("pa_master_gamename"))
    );
    return true;
}

bool CL_PA_Master_Poll(void)
{
    bool changed = false;
    int  timeout;

    if (!CL_PA_Master_Active()) {
        return false;
    }
    timeout = Cvar_VariableIntegerValue("pa_master_timeout");
    if (timeout < 1000) {
        timeout = 1000;
    }
    if (cls.realtime - g_startTime > timeout) {
        if (g_phase == PA_MASTER_QUERYING) {
            PA_Master_CloseSockets();
            g_phase = PA_MASTER_DONE;
            return PA_Master_SetStatus(
                va("Internet master: %d server(s) listed", (int)g_servers.size())
            ) || changed;
        }
        return PA_Master_Fail("timed out") || changed;
    }

    if (g_phase == PA_MASTER_RESOLVING) {
        int state = g_dnsState.load();

        if (state == 1 || g_dnsDoneGen.load() != g_dnsGen) {
            return false; // still resolving (overall timeout above)
        }
        if (state != 2) {
            return PA_Master_Fail("DNS lookup failed; LAN/bookmarks only");
        }
        {
            struct sockaddr_in addr;

            memset(&addr, 0, sizeof(addr));
            addr.sin_family      = AF_INET;
            addr.sin_port        = htons(
                (unsigned short)Cvar_VariableIntegerValue("pa_master_port")
            );
            addr.sin_addr.s_addr = inet_addr(g_dnsAddr.c_str());
            return PA_Master_Connect(addr);
        }
    }

    if (g_phase == PA_MASTER_CONNECTING) {
        fd_set         writeSet, exceptSet;
        struct timeval tv = {0, 0};
        FD_ZERO(&writeSet);
        FD_ZERO(&exceptSet);
        FD_SET(g_tcp, &writeSet);
        FD_SET(g_tcp, &exceptSet);
        if (select((int)g_tcp + 1, NULL, &writeSet, &exceptSet, &tv) > 0) {
            int       err = 0;
#if defined(_WIN32)
            int errLen = sizeof(err);
#else
            socklen_t errLen = sizeof(err);
#endif
            getsockopt(g_tcp, SOL_SOCKET, SO_ERROR, (char *)&err, &errLen);
            if (err != 0) {
                return PA_Master_Fail(va("connect failed (%d)", err));
            }
            g_phase = PA_MASTER_WAIT_SECURE;
        }
        return false;
    }

    if (g_phase == PA_MASTER_WAIT_SECURE || g_phase == PA_MASTER_WAIT_LIST) {
        char buf[4096];
        int  n = (int)recv(g_tcp, buf, sizeof(buf), 0);
        if (n < 0) {
            if (PA_WouldBlock(PA_SocketError())) {
                return false;
            }
            return PA_Master_Fail(va("receive failed (%d)", PA_SocketError()));
        }
        if (n == 0) {
            // Master closed: rejected validate, unknown gamename,
            // or simply no such service. Keep any real results.
            if (g_phase == PA_MASTER_WAIT_LIST && !g_servers.empty()) {
                PA_Master_BeginUdpQueries();
                return true;
            }
            return PA_Master_Fail(
                g_phase == PA_MASTER_WAIT_SECURE ? "closed before challenge (no master?)"
                                                 : "closed, no server list (gamename not served?)"
            );
        }
        if (g_phase == PA_MASTER_WAIT_SECURE) {
            std::string data(buf, n);
            size_t      pos = data.find("\\secure\\");
            if (pos == std::string::npos || data.size() < pos + 8 + 6) {
                return PA_Master_Fail("no GameSpy challenge in reply (not a master?)");
            }
            if (!PA_Master_SendValidate(data.c_str() + pos + 8)) {
                return PA_Master_Fail("send failed");
            }
            g_phase = PA_MASTER_WAIT_LIST;
            return PA_Master_SetStatus(
                va("Internet master %s:%d: validated, waiting for list...",
                   Cvar_VariableString("pa_master_host"),
                   Cvar_VariableIntegerValue("pa_master_port"))
            );
        }
        // WAIT_LIST
        if (g_enctype == 2 && g_cryptReady) {
            crypt_docrypt(&g_crypt, (unsigned char *)buf, n);
        }
        g_buffer.append(buf, n);
        if (g_buffer.size() > 1024 * 1024) {
            return PA_Master_Fail("list too large");
        }
        {
            size_t before = g_servers.size();
            bool   done   = g_enctype == 2 ? PA_Master_ParseEncryptedList()
                                           : PA_Master_ParsePlainList();
            changed = g_servers.size() != before;
            if (done) {
                if (g_servers.empty()) {
                    PA_Master_CloseSockets();
                    g_phase = PA_MASTER_DONE;
                    PA_Master_SetStatus(
                        va("Internet master %s:%d: no %s servers listed",
                           Cvar_VariableString("pa_master_host"),
                           Cvar_VariableIntegerValue("pa_master_port"),
                           Cvar_VariableString("pa_master_gamename"))
                    );
                    return true;
                }
                PA_Master_BeginUdpQueries();
                return true;
            }
        }
        return changed;
    }

    if (g_phase == PA_MASTER_QUERYING) {
        size_t i;

        changed = PA_Master_PollUdp();
        // UDP is lossy: resend \status\ to silent servers, up to
        // 3 attempts 800ms apart, inside the 3s query window.
        for (i = 0; i < g_servers.size(); i++) {
            if (g_servers[i].clients < 0 && g_attempts[i] < 3
                && cls.realtime - g_sentAt[i] >= 800) {
                PA_Master_SendStatusQuery(i);
            }
        }
        // Give UDP replies up to 3s (within the overall budget).
        if (cls.realtime - g_queryStart > 3000) {
            PA_Master_CloseSockets();
            g_phase = PA_MASTER_DONE;
            changed = PA_Master_SetStatus(
                va("Internet master: %d server(s) listed", (int)g_servers.size())
            ) || changed;
        }
        return changed;
    }
    return false;
}

#else // !PA_MASTER_SOCKETS

bool CL_PA_Master_Start(void)
{
    CL_PA_Master_Defaults();
    g_phase = PA_MASTER_FAILED;
    PA_Master_SetStatus("Internet master unavailable on this platform; LAN/bookmarks only");
    return false;
}

bool CL_PA_Master_Poll(void)
{
    return false;
}

#endif
