#pragma once

// Pacific Assault community chat: the MOHAACL chat room code,
// ported. Plain IRC, no logins -- irc.gamesurge.net:6667,
// channel #mohaacl, the same room the MOHAACL launcher's Chat
// tab joins (MOHAACL/ChatClient.vb in johnkeel105/MOHAACL,
// working in its latest beta). Ordinary channel messages are
// chat; game rooms ride in the channel as MOHAACL-GAME v1
// announcements, parsed instead of displayed. See
// cl_pa_chat.cpp.
void CL_PA_Chat_InitCommands(void);
void CL_PA_Chat_Frame(void);
// Connect (if enabled and not already) -- called when the
// Community screen opens, like MOHAACL's Chat tab.
void CL_PA_Chat_AutoConnect(void);
bool CL_PA_Chat_IsJoined(void);
// Send to the channel, or as a whisper when target is non-empty.
// Connects first if needed and queues until joined. Returns
// false only when chat is disabled or the text is empty.
bool CL_PA_Chat_Send(const char *text, const char *whisperTarget);
