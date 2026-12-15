#pragma once

// Pacific Assault server browser (mp_findgame_basic / _vet screens).
// LAN discovery + direct-IP/bookmark join work now; the Internet
// master is a no-login placeholder (see cl_pa_browser.cpp).
void CL_PA_Browser_InitCommands(void);
void CL_PA_Browser_Refresh(void);
