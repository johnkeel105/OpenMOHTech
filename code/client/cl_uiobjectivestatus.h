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

// cl_uiobjectivestatus.h: Pacific Assault ObjectiveStatus widget
// (retail ui/hud_objective_status.urc, "invader corner" HUD).
// Draws the sub-objective status lines the server publishes in
// the pa_objstatus serverinfo cvar (pa_invasion.cpp, mirroring
// retail global/mp_objective_status.scr set_objective_status).

#include "../uilib/uiwidget.h"

class UIObjectiveStatus : public UIWidget
{
public:
    CLASS_PROTOTYPE(UIObjectiveStatus);

public:
    UIObjectiveStatus();
    ~UIObjectiveStatus();

    void Draw(void) override;
    void EventShadowText(Event *ev);

private:
    bool m_bShadowText;
};
