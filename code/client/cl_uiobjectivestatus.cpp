/*
===========================================================================

Copyright (C) 2026 the OpenMOHTech team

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

// cl_uiobjectivestatus.cpp: Pacific Assault ObjectiveStatus widget.
//
// Retail hud_objective_status.urc places this resource (rect
// 30 26 100 100, Trajan-18, shadowtext) under the objective flag
// row; global/mp_objective_status.scr drives up to 9 numbered
// lines via set_objective_status(index, showHealth, health,
// showText, text, showTimer, updateTimer, timer, blinking).
// The server (pa_invasion.cpp) publishes the live lines in the
// pa_objstatus serverinfo cvar, ';'-joined, each line
// "health showHealth text showTimer timer blinking" with the
// MPOBJSTATUS: localization prefix stripped to save serverinfo
// bytes; it is restored here before lookup.  Without this class
// the .urc loader skipped the resource as unknown and the lines
// never rendered.

#include "cl_uiobjectivestatus.h"
#include "client.h"
#include "../qcommon/localization.h"

// Retail .urc prop: "shadowtext" (no argument).
static Event EV_ObjectiveStatus_ShadowText(
    "shadowtext",
    EV_DEFAULT,
    NULL,
    NULL,
    "Draw status lines with a shadow/outline"
);

CLASS_DECLARATION(UIWidget, UIObjectiveStatus, NULL) {
    {&EV_ObjectiveStatus_ShadowText, &UIObjectiveStatus::EventShadowText},
    {NULL,                           NULL                               }
};

UIObjectiveStatus::UIObjectiveStatus()
{
    m_bShadowText = false;
}

void UIObjectiveStatus::EventShadowText(Event *ev)
{
    m_bShadowText = true;
}

UIObjectiveStatus::~UIObjectiveStatus() {}

void UIObjectiveStatus::Draw(void)
{
    char        buf[1024];
    char       *line;
    char       *saveptr = NULL;
    UIRect2D    frame;
    float       lineHeight;
    int         num = 0;

    if (!m_font) {
        return;
    }

    Cvar_VariableStringBuffer("pa_objstatus", buf, sizeof(buf));
    if (!buf[0]) {
        return;
    }

    frame      = getClientFrame();
    // Retail rect is 100 tall for up to 9 lines; authored font is
    // Trajan-18, so lines sit on an ~11-unit pitch in menu space
    // once the HUD scale is applied.  Derive the pitch from the
    // frame so 16:9 and 4:3 HUD scaling stay proportional.
    lineHeight = frame.size.height / 9.0f;

    for (line = strtok_r(buf, ";", &saveptr); line;
         line = strtok_r(NULL, ";", &saveptr)) {
        int   health     = -1;
        int   showHealth = 0;
        int   showTimer  = 0;
        int   blinking   = 0;
        float timer      = 0;
        char  text[128]  = "";
        char  key[160];
        char  out[256];
        const char *localized;
        UIRect2D    rect;
        UColor      color;

        num++;
        if (sscanf(line, "%d %d %127s %d %f %d",
                   &health, &showHealth, text, &showTimer, &timer,
                   &blinking) < 3) {
            continue;
        }

        // Blinking lines (bomb armed / threatened) pulse like the
        // radar icon: half-second on, half-second dimmed, never
        // fully hidden so the timer stays readable.
        color = m_foreground_color;
        if (blinking && ((uid.time / 500) % 2)) {
            color.a *= 0.35f;
        }
        color.a *= m_local_alpha;
        m_font->setColor(color);

        if (strchr(text, ':') || !strcmp(text, "-")) {
            Q_strncpyz(key, text, sizeof(key));
        } else {
            Com_sprintf(key, sizeof(key), "MPOBJSTATUS:%s", text);
        }
        localized = Sys_LV_CL_ConvertString(key);
        if (!localized || !*localized || !strcmp(localized, key)) {
            localized = text; // unlocalized key: show the bare word
        }

        // "1. Secure", plus " 85%" health and " 0:42" timer when
        // the retail line asks for them.
        Com_sprintf(out, sizeof(out), "%d. %s", num, localized);
        if (showHealth && health >= 0) {
            Q_strcat(out, sizeof(out), va(" %d%%", health));
        }
        if (showTimer) {
            int secs = (int)(timer + 0.5f);
            if (secs < 0) {
                secs = 0;
            }
            Q_strcat(out, sizeof(out), va(" %d:%02d", secs / 60, secs % 60));
        }

        rect             = frame;
        rect.pos.y      += lineHeight * (num - 1);
        rect.size.height = lineHeight;
        if (m_bShadowText) {
            m_font->PrintOutlinedJustified(
                rect, FONT_JUSTHORZ_LEFT, FONT_JUSTVERT_TOP, out,
                UBlack, getVirtualScale()
            );
        } else {
            m_font->PrintJustified(
                rect, FONT_JUSTHORZ_LEFT, FONT_JUSTVERT_TOP, out,
                getVirtualScale()
            );
        }
    }
}
