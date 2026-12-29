/*
===========================================================================
Copyright (C) 2015 the OpenMoHAA team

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

// cl_uiradar.cpp: draw teammates
// Added in 2.0

#include "cl_uiradar.h"
#include "client.h"

radarClient_t *g_radarClients;
qhandle_t     *g_radarShaders;
int            g_radarClientNum;

void CL_InitRadar(radarClient_t *radars, qhandle_t *shaders, int clientNum)
{
    g_radarClients   = radars;
    g_radarShaders   = shaders;
    g_radarClientNum = clientNum;
}

CLASS_DECLARATION(UIWidget, UIRadar, NULL) {
    {NULL, NULL}
};

UIRadar::UIRadar()
{
    m_fRadius      = 32.f;
    g_radarClients = NULL;
}

UIRadar::~UIRadar() {}

void UIRadar::Draw(void)
{
    radarClient_t *radar;
    float          inv;
    float          iconSize;
    int            blinkTime, speakTime;
    vec2_t         origin, axis;
    float          halfScale;
    int            i;

    if (!g_radarClients) {
        return;
    }

    if (!cl.snap.valid) {
        return;
    }

    if (g_radarClientNum < 0) {
        return;
    }

    cge->CG_UpdateRadar();

    radar = &g_radarClients[g_radarClientNum];
    if (!radar->time) {
        return;
    }

    if (com_radar_range && com_radar_range->value > 0) {
        inv = 1.f / com_radar_range->value;
    } else {
        inv = 0;
    }

    if (cl_radar_icon_size->value > 0) {
        iconSize = cl_radar_icon_size->value;
    } else {
        iconSize = 0;
    }

    axis[0]   = radar->axis[0];
    axis[1]   = radar->axis[1];
    origin[0] = radar->origin[0];
    origin[1] = radar->origin[1];
    blinkTime = cl_radar_blink_time->value * 1000;
    speakTime = cl_radar_speak_time->value * 1000;

    if (blinkTime < 100) {
        blinkTime = 100;
    }

    halfScale = iconSize * 0.5f;

    for (i = 0; i < MAX_CLIENTS; i++) {
        vec2_t delta;
        vec2_t newOrg;
        vec2_t screenOrg;
        float  length;

        radar = &g_radarClients[i];
        if (i == g_radarClientNum) {
            continue;
        }

        if (!radar->time) {
            continue;
        }

        if (cl.snap.serverTime - radar->time >= 5000) {
            continue;
        }

        if (radar->lastSpeakTime) {
            int delta = cl.snap.serverTime - radar->lastSpeakTime;
            // make the icon blink
            if (delta >= 0 && delta < speakTime && ((delta / blinkTime) % 2) == 0) {
                continue;
            }

            if (delta < 0 || delta >= speakTime) {
                radar->lastSpeakTime = 0;
            }
        }

        delta[0]  = radar->origin[0] - origin[0];
        delta[1]  = radar->origin[1] - origin[1];
        newOrg[0] = -(delta[0] * axis[0] + delta[1] * axis[1]) * inv;
        newOrg[1] = (delta[0] * axis[1] + delta[1] * -axis[0]) * inv;
        length    = VectorLength2D(newOrg);

        if (length > 1) {
            newOrg[0] *= 1.f / length;
            newOrg[1] *= 1.f / length;
        }

        screenOrg[0] =
            -((halfScale * (1.414f * newOrg[1] + m_vVirtualScale[0]))
              - ((1.f + newOrg[1]) * 0.5f * m_frame.size.width));
        screenOrg[1] =
            -((halfScale * (1.414f * newOrg[0] + m_vVirtualScale[1]))
              - ((1.f + newOrg[0]) * 0.5f * m_frame.size.height));

        uii.Rend_DrawPicStretched2(
            screenOrg[0],
            screenOrg[1],
            m_vVirtualScale[0] * iconSize,
            m_vVirtualScale[1] * iconSize,
            0,
            0,
            1,
            1,
            radar->axis[0] * axis[0] - (-radar->axis[1] * axis[1]),
            radar->axis[0] * axis[1] + (-radar->axis[1] * axis[0]),
            g_radarShaders[radar->teamShader]
        );
    }

    // Pacific Assault sub-objective icons (retail
    // mp_objective_status.scr set_icon -> set_radar_icon): the
    // server publishes "index x y pulsing" lines, ';'-joined, in
    // the pa_radar serverinfo cvar; texture is
    // textures/hud/radar_subobjective<index>.tga by construction.
    // Same projection/clamp as teammates; pulsing icons (bomb
    // armed / threatened) throb in size and alpha.
    {
        static UIReggedMaterial objShaders[10];
        static bool             objShadersInit = false;
        char                    buf[1024];
        char                   *line;
        char                   *saveptr = NULL;

        if (!objShadersInit) {
            objShadersInit = true;
            for (i = 1; i <= 9; i++) {
                objShaders[i].SetMaterial(
                    va("textures/hud/radar_subobjective%d.tga", i)
                );
            }
        }

        Cvar_VariableStringBuffer("pa_radar", buf, sizeof(buf));
        for (line = strtok_r(buf, ";", &saveptr); line;
             line = strtok_r(NULL, ";", &saveptr)) {
            int     index = 0, pulsing = 0;
            float   ox = 0, oy = 0;
            vec2_t  delta, newOrg, screenOrg;
            float   length, size, alpha;
            vec4_t  col;

            if (sscanf(line, "%d %f %f %d", &index, &ox, &oy, &pulsing) != 4
                || index < 1 || index > 9) {
                continue;
            }

            delta[0]  = ox - origin[0];
            delta[1]  = oy - origin[1];
            newOrg[0] = -(delta[0] * axis[0] + delta[1] * axis[1]) * inv;
            newOrg[1] = (delta[0] * axis[1] + delta[1] * -axis[0]) * inv;
            length    = VectorLength2D(newOrg);
            if (length > 1) {
                newOrg[0] *= 1.f / length;
                newOrg[1] *= 1.f / length;
            }

            // Objective numbers read larger than teammate blips.
            size  = iconSize * 1.6f;
            alpha = 1.0f;
            if (pulsing) {
                float pulse = 0.5f + 0.5f * sinf(uid.time * 0.012f);
                size *= 1.0f + 0.45f * pulse;
                alpha = 0.55f + 0.45f * pulse;
            }
            halfScale = size * 0.5f;

            screenOrg[0] =
                -((halfScale * (1.414f * newOrg[1] + m_vVirtualScale[0]))
                  - ((1.f + newOrg[1]) * 0.5f * m_frame.size.width));
            screenOrg[1] =
                -((halfScale * (1.414f * newOrg[0] + m_vVirtualScale[1]))
                  - ((1.f + newOrg[0]) * 0.5f * m_frame.size.height));

            col[0] = col[1] = col[2] = 1.0f;
            col[3] = alpha * m_local_alpha;
            uii.Rend_SetColor(col);
            uii.Rend_DrawPicStretched2(
                screenOrg[0],
                screenOrg[1],
                m_vVirtualScale[0] * size,
                m_vVirtualScale[1] * size,
                0,
                0,
                1,
                1,
                1,
                0,
                objShaders[index].GetMaterial()
            );
        }
        {
            vec4_t col = {1, 1, 1, 1};
            uii.Rend_SetColor(col);
        }
    }
}
