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
#include "../qcommon/localization.h"

Event W_Button_Pressed
(
    "button_pressed",
    EV_DEFAULT,
    NULL,
    NULL,
    "Signal that the button was pressed"
);

Event W_Button_HoverSound
(
    "hoversound",
    EV_DEFAULT,
    "s",
    "soundName",
    "Set the sound to play when this button is hovered over"
);

Event W_Button_HoverCommand
(
    "hovercommand",
    EV_DEFAULT,
    "s",
    "string",
    "Set the command to execute when this button is hovered over"
);

Event W_Button_MouseAwayCommand
(
    "mouseawaycommand",
    EV_DEFAULT,
    "s",
    "string",
    "Set the command to execute when the mouse exits this button"
);

CLASS_DECLARATION(UIWidget, UIButtonBase, NULL) {
    {&W_LeftMouseDown,           &UIButtonBase::Pressed              },
    {&W_LeftMouseUp,             &UIButtonBase::Released             },
    {&W_LeftMouseDragged,        &UIButtonBase::Dragged              },
    {&W_MouseEntered,            &UIButtonBase::MouseEntered         },
    {&W_MouseExited,             &UIButtonBase::MouseExited          },
    {&W_Button_HoverSound,       &UIButtonBase::SetHoverSound        },
    {&W_Button_HoverCommand,     &UIButtonBase::SetHoverCommand      },
    {&W_Button_MouseAwayCommand, &UIButtonBase::SetMouseExitedCommand},
    {NULL,                       NULL                                }
};

UIButtonBase::UIButtonBase()
{
    m_mouseState = M_NONE;
    AllowActivate(true);
}

void UIButtonBase::Pressed(Event *ev)
{
    m_mouseState             = M_DRAGGING;
    m_hovermaterial_active   = qtrue;
    m_pressedmaterial_active = qtrue;
    uWinMan.setFirstResponder(this);
}

void UIButtonBase::Released(Event *ev)
{
    if (m_mouseState != M_DRAGGING) {
        m_mouseState = M_NONE;
        return;
    }

    if (uWinMan.getFirstResponder() == this) {
        // make sure to not respond multiple times
        uWinMan.setFirstResponder(NULL);
    }

    m_mouseState = M_NONE;

    if (ev) {
        if (!getClientFrame().contains(MouseEventToClientPoint(ev))) {
            // not in the frame anymore
            m_hovermaterial_active   = false;
            m_pressedmaterial_active = false;
            return;
        }
    }

    Action();

    if (ev) {
        if (getClientFrame().contains(MouseEventToClientPoint(ev))) {
            // handle the button click
            SendSignal(W_Button_Pressed);
        }
    }
}

void UIButtonBase::MouseEntered(Event *ev)
{
    m_hovermaterial_active = qtrue;
    uWinMan.ActivateControl(this);

    // Hover latch: 1px boundary jitter (common right after Apply /
    // vid_restart rescales the panel under a stationary mouse)
    // used to replay the hover sound and re-run the hover command
    // on every crossing, so menu noises kept playing after
    // changing settings. Suppress a re-entry of the same widget
    // within 350 ms near the same spot; a real move onto another
    // widget, or back after a pause, still sounds.
    {
        static const UIButtonBase *lastWidget = NULL;
        static int                 lastTime   = -10000;
        static float               lastX = 0, lastY = 0;
        const float                dx = uid.mouseX - lastX;
        const float                dy = uid.mouseY - lastY;

        if (lastWidget == this && uid.time - lastTime < 350
            && dx * dx + dy * dy < 64.0f) {
            return;
        }
        lastWidget = this;
        lastTime   = uid.time;
        lastX      = uid.mouseX;
        lastY      = uid.mouseY;
    }

    if (m_hoverSound.length()) {
        uii.Snd_PlaySound(m_hoverSound.c_str());
    }

    if (m_hoverCommand.length()) {
        str stuff = m_hoverCommand + "\n";
        uii.Cmd_Stuff(stuff.c_str());
    }
}

void UIButtonBase::MouseExited(Event *ev)
{
    SetHovermaterialActive(false);

    if (m_mouseExitedCommand.length()) {
        str stuff = m_mouseExitedCommand + "\n";
        uii.Cmd_Stuff(stuff.c_str());
    }
}

void UIButtonBase::Dragged(Event *ev)
{
    SetHovermaterialActive(getClientFrame().contains(MouseEventToClientPoint(ev)));
}

void UIButtonBase::SetHoverSound(Event *ev)
{
    m_hoverSound = ev->GetString(1);
}

void UIButtonBase::SetHoverCommand(Event *ev)
{
    m_hoverCommand = ev->GetString(1);
}

void UIButtonBase::SetMouseExitedCommand(Event *ev)
{
    m_mouseExitedCommand = ev->GetString(1);
}

void UIButtonBase::Action(void)
{
    // Pacific Assault class/weapon select buttons carry a
    // selectedshader (yellow weapon art / class icon) that
    // nothing ever turned on. Clicking one selects it (and its
    // same-command pair, e.g. the class text button + icon
    // button) and clears the other buttons of the same verb;
    // remember the choice so re-opening the menu re-seeds the
    // highlight (CL_PA_MP_ApplySelectMenu).
    if (Com_PADataMounted() && m_parent) {
        static const struct {
            const char *verb;
            const char *cvar;
        } selectVerbs[] = {
            {"combatclassselect ", "ui_pa_sel_class"},
            {"secondaryselect ", "ui_pa_sel_weapon"},
        };
        for (const auto &sv : selectVerbs) {
            size_t verbLen = strlen(sv.verb);
            if (!strnicmp(m_command.c_str(), sv.verb, (int)verbLen)) {
                for (UIWidget *sib = m_parent->getFirstChild(); sib;
                     sib           = sib->getNextSibling()) {
                    str cmd = sib->getCommand();
                    if (!strnicmp(cmd.c_str(), sv.verb, (int)verbLen)) {
                        sib->setSelected(!stricmp(cmd.c_str(), m_command.c_str()));
                    }
                }
                uii.Cvar_Set(sv.cvar, m_command.c_str() + verbLen);
                break;
            }
        }
    }

    if (m_clicksound.length()) {
        uii.Snd_PlaySound(m_clicksound.c_str());
    }

    if (m_command.length()) {
        str stuff = m_command + "\n";
        uii.Cmd_Stuff(stuff.c_str());
    }
}

CLASS_DECLARATION(UIButtonBase, UIButton, NULL) {
    {NULL, NULL}
};

UIButton::UIButton()
{
    setBorderStyle(border_none);
}

void UIButton::Draw(void)
{
    if (m_mouseState == M_DRAGGING && m_screenframe.contains(uid.mouseX, uid.mouseY)) {
        DrawPressed();
    } else {
        DrawUnpressed();
    }
}

void UIButton::DrawPressed(void)
{
    UIRect2D clientFrame = getClientFrame();

    if (m_borderStyle != border_none) {
        Draw3DBox(clientFrame, true, m_border_color, m_local_alpha);
    }

    m_font->setColor(getTitleColor());

    clientFrame.pos.x += 1;
    clientFrame.pos.y += 1;

    m_font->PrintJustified(
        clientFrame,
        m_iFontAlignmentHorizontal,
        m_iFontAlignmentVertical,
        Sys_LV_CL_ConvertString(
            m_title.length() || !m_cvarname.length()
                ? m_title.c_str()
                : uii.Cvar_GetString(m_cvarname, "")
        ),
        getVirtualScale()
    );
}

void UIButton::DrawUnpressed(void)
{
    m_font->setColor(getTitleColor());
    m_font->setAlpha(m_local_alpha);

    UIRect2D clientFrame = getClientFrame();

    m_font->PrintJustified(
        clientFrame,
        m_iFontAlignmentHorizontal,
        m_iFontAlignmentVertical,
        Sys_LV_CL_ConvertString(
            m_title.length() || !m_cvarname.length()
                ? m_title.c_str()
                : uii.Cvar_GetString(m_cvarname, "")
        ),
        getVirtualScale()
    );
}

qboolean UIButton::KeyEvent(int key, unsigned int time)
{
    if (key != K_ENTER && key != K_KP_ENTER) {
        return false;
    }

    UIButtonBase::Action();
    return true;
}

CLASS_DECLARATION(USignal, ToggleCVar, NULL) {
    {NULL, NULL}
};

ToggleCVar::ToggleCVar()
{
    m_button = 0;
}

ToggleCVar::ToggleCVar(UIButton *button, const char *cvar)
    : ToggleCVar()
{
    setButton(button);

    if (cvar) {
        setCVar(cvar);
    }
}

void ToggleCVar::Press(Event *ev)
{
    if (m_cvarname.length()) {
        UI_SetCvarInt(m_cvarname.c_str(), UI_GetCvarInt(m_cvarname.c_str(), 0));
    }
}

void ToggleCVar::setCVar(const char *cvar)
{
    m_cvarname = cvar;
}

void ToggleCVar::setButton(UIButton *button)
{
    if (m_button) {
        m_button->Disconnect(this, W_Button_Pressed);
    }

    m_button = button;
    if (m_button) {
        m_button->Connect(this, W_Button_Pressed, W_Button_Pressed);
    }
}

CLASS_DECLARATION(USignal, ExecCmd, NULL) {
    {NULL, NULL}
};

ExecCmd::ExecCmd()
{
    m_button = NULL;
}

ExecCmd::ExecCmd(UIButton *button, const char *cmd)
    : ExecCmd()
{
    setButton(button);
    setCommand(cmd);
}

void ExecCmd::Press(Event *ev)
{
    if (m_cmd.length()) {
        str stuff = m_cmd + "\n";
        uii.Cmd_Stuff(stuff.c_str());
    }
}

void ExecCmd::setCommand(const char *cmd)
{
    m_cmd = cmd;
}

void ExecCmd::setButton(UIButton *button)
{
    if (m_button) {
        m_button->Disconnect(this, W_Button_Pressed);
    }

    m_button = button;
    if (m_button) {
        m_button->Connect(this, W_Button_Pressed, W_Button_Pressed);
    }
}

Event EV_UISelectionLabel_AddSelection
(
    "addselection",
    EV_DEFAULT,
    "ss",
    "label value",
    "Pacific Assault: add a label/value pair this widget cycles through"
);

Event EV_UISelectionLabel_SelectionCvar
(
    "selectioncvar",
    EV_DEFAULT,
    "s",
    "cvar_name",
    "Pacific Assault: cvar this widget cycles"
);

CLASS_DECLARATION(UIButtonBase, UISelectionLabel, NULL) {
    {&W_LeftMouseUp,                    &UISelectionLabel::Released        },
    {&EV_UISelectionLabel_AddSelection, &UISelectionLabel::AddSelection    },
    {&EV_UISelectionLabel_SelectionCvar,&UISelectionLabel::SetSelectionCvar},
    {NULL,                              NULL                               }
};

UISelectionLabel::UISelectionLabel()
{
    setBorderStyle(border_none);
}

void UISelectionLabel::AddSelection(Event *ev)
{
    selection_t *sel = new selection_t;
    sel->label       = ev->GetString(1);
    sel->value       = ev->GetString(2);
    m_selections.AddObject(sel);
}

void UISelectionLabel::SetSelectionCvar(Event *ev)
{
    m_selectionCvar = ev->GetString(1);
}

int UISelectionLabel::CurrentIndex(void)
{
    if (!m_selections.NumObjects()) {
        return 0;
    }
    const char *value = m_selectionCvar.length() ? uii.Cvar_GetString(m_selectionCvar, "") : "";
    for (int i = 1; i <= m_selections.NumObjects(); i++) {
        if (!strcmp(m_selections.ObjectAt(i)->value, value)) {
            return i;
        }
    }
    return 1;
}

void UISelectionLabel::Released(Event *ev)
{
    bool wasDragging = (m_mouseState == M_DRAGGING);
    bool inside      = !ev || getClientFrame().contains(MouseEventToClientPoint(ev));

    UIButtonBase::Released(ev);

    if (wasDragging && inside && m_selections.NumObjects() && m_selectionCvar.length()) {
        int next = CurrentIndex() % m_selections.NumObjects() + 1;
        uii.Cvar_Set(m_selectionCvar, m_selections.ObjectAt(next)->value);
    }
}

void UISelectionLabel::Draw(void)
{
    if (!m_selections.NumObjects()) {
        return;
    }

    const char *text = m_selections.ObjectAt(CurrentIndex())->label;
    UColor      color = getTitleColor();
    m_font->setColor(color);
    m_font->setAlpha(m_local_alpha);
    m_font->PrintJustified(
        getClientFrame(),
        m_iFontAlignmentHorizontal,
        m_iFontAlignmentVertical,
        Sys_LV_CL_ConvertString(text),
        getVirtualScale()
    );
}
