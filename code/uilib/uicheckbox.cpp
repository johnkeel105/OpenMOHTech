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

#include "ui_local.h"

Event EV_UICheckBox_SetCheckedCommand
(
    "checked_command",
    EV_DEFAULT,
    "s",
    "command",
    "Command to execute when checkbox is checked"
);

Event EV_UICheckBox_SetUncheckedCommand
(
    "unchecked_command",
    EV_DEFAULT,
    "s",
    "command",
    "Command to execute when checkbox is unchecked" // text not present in original executable
);

Event EV_UICheckBox_SetCheckedShader
(
    "checked_shader",
    EV_DEFAULT,
    "s",
    "shader",
    "Set the shader of the small button when it is checked"
);

Event EV_UICheckBox_SetUncheckedShader
(
    "unchecked_shader",
    EV_DEFAULT,
    "s",
    "shader",
    "Set the shader of the small button when it is unchecked"
);

Event EV_UICheckBox_LinkCvar2
(
    "linkcvar2",
    EV_DEFAULT,
    "si",
    "cvarname value",
    "Radio-button link: checked when cvar equals value (Pacific Assault)"
);

Event EV_UICheckBox_SelectedValue
(
    "SelectedValue",
    EV_DEFAULT,
    "i",
    "value",
    "RadioButton value for the linkcvar (Pacific Assault)"
);

CLASS_DECLARATION(UIWidget, UICheckBox, NULL) {
    {&W_LeftMouseDown,                   &UICheckBox::Pressed            },
    {&W_LeftMouseUp,                     &UICheckBox::Released           },
    {&W_MouseEntered,                    &UICheckBox::MouseEntered       },
    {&W_MouseExited,                     &UICheckBox::MouseExited        },
    {&EV_UICheckBox_SetCheckedCommand,   &UICheckBox::SetCheckedCommand  },
    {&EV_UICheckBox_SetUncheckedCommand, &UICheckBox::SetUncheckedCommand},
    {&EV_UICheckBox_SetCheckedShader,    &UICheckBox::SetCheckedShader   },
    {&EV_UICheckBox_SetUncheckedShader,  &UICheckBox::SetUncheckedShader },
    {&EV_UICheckBox_LinkCvar2,           &UICheckBox::SetLinkCvar2       },
    {&EV_UICheckBox_SelectedValue,       &UICheckBox::SetSelectedValue   },
    {NULL,                               NULL                            }
};

CLASS_DECLARATION(UICheckBox, UIRadioButton, NULL) {
    {NULL, NULL}
};

UIRadioButton::UIRadioButton(void) {}

UICheckBox::UICheckBox()
{
    AllowActivate(qtrue);
    m_check_height       = 14.0;
    m_check_width        = 14.0;
    m_indent             = 8.0;
    m_depressed          = qfalse;
    m_checked_material   = NULL;
    m_unchecked_material = NULL;
    m_linkcvar2_value    = 0;
}

void UICheckBox::Draw()
{
    UpdateData();

    SetColor(m_foreground_color, m_local_alpha);

    UColor            color    = m_checked ? UBlue : UBlack;
    UIReggedMaterial *material = m_checked ? m_checked_material : m_unchecked_material;

    // Pacific Assault authors checkboxes/radio buttons as box-only
    // 16x16 widgets with a separate Label beside them, where the
    // AA layout assumed indent + box + title inside one wide rect.
    // With the indent, the box was pushed past the frame's right
    // edge and clipped to a sliver (Disable In-Game Tips,
    // Allies/Axis). Box-only widgets draw the material filling
    // the whole authored frame, no indent, no 3D border.
    float virtualWidth = m_vVirtualScale[0] > 0 ? m_frame.size.width / m_vVirtualScale[0] : m_frame.size.width;
    if (virtualWidth <= m_indent + m_check_width) {
        if (material) {
            uii.Rend_DrawPicStretched(
                0.0f, 0.0f, m_frame.size.width, m_frame.size.height, 0.0f, 0.0f, 1.0f, 1.0f, material->GetMaterial()
            );
        } else {
            DrawBox(0.0f, 0.0f, m_frame.size.width, m_frame.size.height, color, m_local_alpha);
        }
        return;
    }

    if (!m_depressed) {
        Draw3DBox(0.0f, 0.0f, m_frame.size.width, m_frame.size.height, 0, m_border_color, m_local_alpha);
    }

    float width  = m_check_width * m_vVirtualScale[0];
    float height = m_check_height * m_vVirtualScale[1];
    float x      = m_vVirtualScale[0] * m_indent;
    float y      = (m_frame.size.height - height) * 0.5f;
    if (material) {
        uii.Rend_DrawPicStretched(x, y, width, height, 0.0f, 0.0f, 1.0f, 1.0f, material->GetMaterial());
    } else {
        DrawBox(x, y, width, height, color, m_local_alpha);
    }

    float titleX = m_indent * 1.5f + m_check_width;
    float titleY = (m_frame.size.height / m_vVirtualScale[1] - getTitleHeight()) * 0.5f - 1.0f;
    return DrawTitle(titleX, titleY);
}

void UICheckBox::CharEvent(int ch)
{
    // Support ticking checkboxes with spacebar
    if (ch == ' ') {
        m_checked = !m_checked;
        UpdateCvar();
    }
}

void UICheckBox::Pressed(Event *ev)
{
    m_depressed = qtrue;
}

void UICheckBox::Released(Event *ev)
{
    if (m_linkcvar2_name.length()) {
        // Radio button: selecting sets the cvar to this value;
        // it never toggles off (another radio in the group wins).
        m_checked = true;
        UI_SetCvarInt(m_linkcvar2_name, m_linkcvar2_value);
    } else {
        m_checked = !m_checked;
    }

    // Handle additional commands:
    // this is for checkboxes that either change multiple cvars,
    // or that set a cvar with a non-bool value.
    // e.g.: the Invert Mouse checkbox originally flips cvar m_invert_pitch,
    // but also does ("set m_pitch -0.022" : "set m_pitch 0.022") commands using this
    str command = m_checked ? m_checked_command : m_unchecked_command;
    Cbuf_AddText(command.c_str());

    m_depressed = qfalse;
    UpdateCvar();
}

void UICheckBox::UpdateCvar()
{
    if (m_cvarname.length() && !m_linkcvar2_name.length()) {
        UI_SetCvarInt(m_cvarname, m_checked);
    }

    if (m_command.length()) {
        // PA stuffcommand (e.g. ui_setgamemode invader <list>):
        // run it as authored. Appending the checked state here
        // mutated m_command on every click, so the command grew
        // a trailing " 1 0 1..." each time.
        Cbuf_AddText(va("%s\n", m_command.c_str()));
    }

    if (m_commandhandler) // always seems to be NULL, could be remnant code
    {
        const char *checkedInt = va("%d", m_checked);
        m_commandhandler(checkedInt, NULL);
    }
}

void UICheckBox::MouseEntered(Event *ev)
{
    auto num = ev->GetInteger(3);
    uWinMan.ActivateControl(this);
    if (num) {
        m_depressed = qtrue;
    }
}

void UICheckBox::MouseExited(Event *ev)
{
    m_depressed = qfalse;
}

void UICheckBox::SetCheckedCommand(Event *ev)
{
    m_checked_command = ev->GetString(1);
}

void UICheckBox::SetUncheckedCommand(Event *ev)
{
    m_unchecked_command = ev->GetString(1);
}

void UICheckBox::SetCheckedShader(Event *ev)
{
    str shader         = ev->GetString(1);
    m_checked_material = uWinMan.RegisterShader(shader);
}

void UICheckBox::SetUncheckedShader(Event *ev)
{
    str shader           = ev->GetString(1);
    m_unchecked_material = uWinMan.RegisterShader(shader);
}

void UICheckBox::SetLinkCvar2(Event *ev)
{
    m_linkcvar2_name  = ev->GetString(1);
    m_linkcvar2_value = ev->GetInteger(2);
}

void UICheckBox::SetSelectedValue(Event *ev)
{
    // RadioButton authors linkcvar before SelectedValue.
    m_linkcvar2_name  = m_cvarname;
    m_linkcvar2_value = ev->GetInteger(1);
}

void UICheckBox::UpdateData(void)
{
    if (m_linkcvar2_name.length()) {
        m_checked = UI_GetCvarInt(m_linkcvar2_name.c_str(), 0) == m_linkcvar2_value;
    } else if (m_cvarname.length()) {
        m_checked = UI_GetCvarInt(m_cvarname.c_str(), 0);
    }
}

bool UICheckBox::isChecked()
{
    return m_checked;
}
