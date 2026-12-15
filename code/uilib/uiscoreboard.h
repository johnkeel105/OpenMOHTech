/*
===========================================================================
Copyright (C) 2026 the OpenMOHTech team

OpenMOHTech is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 2 of the License, or (at your
option) any later version.
===========================================================================
*/

// Pacific Assault scoreboard widget: the retail dm/tdm/inv_scoreboard.urc
// menus carry a `resource Scoreboard` listing widget (rect 14 51 611 416
// in a 640x480 virtualres menu) that Allied Assault does not have -- AA
// draws its hardcoded UIListCtrl over a background-only menu instead.
// This widget renders the same row data the cgame already feeds through
// UI_SetScoreBoardItem (name/kills/deaths/time/ping, team/dead/self
// colours, header rows), inside the authored rect, so the PA menus look
// like retail instead of showing the AA list floating over the PA
// background art. Column headings use the retail SCOREBOARD:*Label
// localization keys found in the PA data.

#pragma once

class UIScoreboard : public UIWidget
{
public:
    CLASS_PROTOTYPE(UIScoreboard);

    UIScoreboard();

private:
    bool m_paFontSet = false;

public:
    void FrameInitialized() override;
    void Draw(void) override;
};

// Row/column store shared between cl_ui (which receives the cgame
// scoreboard API calls) and every UIScoreboard widget instance.
void UI_ScoreboardSetColumns(const char **names, const int *widths, int count);
void UI_ScoreboardSetRow(
    int         index,
    const char *cols[8],
    const float *textColor,
    const float *backColor,
    bool         isHeader
);
void UI_ScoreboardDeleteRows(int maxIndex);
void UI_ScoreboardSetPacificAssault(bool pa);
bool UI_ScoreboardIsPacificAssault(void);
