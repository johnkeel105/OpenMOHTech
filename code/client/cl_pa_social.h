#pragma once

// Pacific Assault buddy list / local stat backend (no account).
// Persisted to pa_social.cfg in the home config dir; see
// cl_pa_social.cpp. Registers the retail Community-screen
// commands (findBuddy, sendMessage, joinbuddy, ...) plus
// pa_buddy_*/pa_stat_* console commands.
void CL_PA_Social_InitCommands(void);
