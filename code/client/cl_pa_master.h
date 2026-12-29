#pragma once

// Pacific Assault Internet master query (no account/login).
//
// GameSpy-style: TCP list request to pa_master_host:pa_master_port
// (\secure\ challenge, \validate\, \list\cmp\gamename\<gamename>),
// then a UDP \status\ query to each returned server's query port.
// Results are only ever what a master/server actually answered;
// unreachable master, rejected validate, or an empty list all
// report as such and leave the LAN/bookmark list untouched.

#include <string>
#include <vector>

struct PAInternetServer {
    std::string name;        // hostname from \status\, or "(no reply)"
    std::string map;
    std::string gametype;
    std::string address;     // ip:queryport as returned by the master
    std::string joinAddress; // ip:hostport from \status\, else ip:12203
    int         clients;
    int         maxClients;
    int         ping; // ms, -1 = no UDP reply
    int         gameType;
    bool        needpass;
    bool        dedicated;
    bool        pure;
};

// Register pa_master_* cvars (defaults; safe to call repeatedly).
void CL_PA_Master_Defaults(void);

// Start a master query if pa_master_enabled and ui_hide_internet
// allow it. Returns false (with status set) when skipped/failed
// to start; never blocks on the network (DNS aside, like the
// GameSpy SDK).
bool CL_PA_Master_Start(void);

// Advance the query state machine. Returns true when the result
// list or status changed and the browser should rebuild.
bool CL_PA_Master_Poll(void);

bool                                   CL_PA_Master_Active(void);
const std::vector<PAInternetServer>&   CL_PA_Master_Servers(void);
const char                            *CL_PA_Master_Status(void);
