#pragma once

// Pacific Assault buddy list / local stat backend (no account).
// Persisted to pa_social.cfg in the home config dir; see
// cl_pa_social.cpp. Registers the retail Community-screen
// commands (findBuddy, sendMessage, joinbuddy, ...) plus
// pa_buddy_*/pa_stat_* console commands.
void CL_PA_Social_InitCommands(void);
// Chat buffer sink + ignore list, shared with the MOHAACL chat
// client (cl_pa_chat.cpp): its lines land in the Community
// screen's ChatBuffer, and ignored call signs are suppressed.
void PA_Social_Log(const char *line);
bool PA_Social_IsIgnored(const char *name);
