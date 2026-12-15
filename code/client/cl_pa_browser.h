#pragma once

// Pacific Assault server browser (mp_findgame_basic / _vet screens).
// LAN discovery, Internet master query (cl_pa_master.cpp) and
// direct-IP/bookmark join, all with no account/login.
void CL_PA_Browser_InitCommands(void);
void CL_PA_Browser_Refresh(void);
// Per-frame poll (LAN scan + Internet master), called from CL_Frame
// so queries finish even off the Find Game screen.
void CL_PA_Browser_Frame(void);
