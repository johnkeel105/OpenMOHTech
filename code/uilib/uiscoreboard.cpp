/*
===========================================================================
Copyright (C) 2026 the OpenMOHTech team

OpenMOHTech is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 2 of the License, or (at your
option) any later version.
===========================================================================
*/

#include "ui_local.h"
#include "../qcommon/localization.h"

CLASS_DECLARATION(UIWidget, UIScoreboard, NULL) {
    {NULL, NULL}
};

namespace {

struct ScoreboardRow {
    str   cols[8];
    UColor textColor;
    UColor backColor;
    bool  colorsSet = false;
    bool  isHeader  = false;
};

const int MAX_SCOREBOARD_ROWS = 64;
const int MAX_SCOREBOARD_COLS = 8;

ScoreboardRow s_rows[MAX_SCOREBOARD_ROWS];
int           s_numRows = 0;
str           s_colNames[MAX_SCOREBOARD_COLS];
int           s_colWidths[MAX_SCOREBOARD_COLS] = {0};
int           s_numCols                        = 0;
bool          s_pacificAssault                 = false;

// Retail PA column headings (localization keys in the PA data).
const char *PAColumnLabel(const char *name)
{
    if (!stricmp(name, "Name")) {
        return "SCOREBOARD:NameLabel";
    }
    if (!stricmp(name, "Kills")) {
        return "SCOREBOARD:KillsLabel";
    }
    if (!stricmp(name, "Deaths")) {
        return "SCOREBOARD:DeathsLabel";
    }
    if (!stricmp(name, "Ping")) {
        return "SCOREBOARD:PingLabel";
    }
    if (!stricmp(name, "Time")) {
        return "SCOREBOARD:TimeLabel";
    }
    if (!stricmp(name, "Score")) {
        return "SCOREBOARD:ScoreLabel";
    }
    if (!stricmp(name, "#") || !stricmp(name, "Rank")) {
        return "SCOREBOARD:RankLabel";
    }
    return name;
}

} // namespace

void UI_ScoreboardSetColumns(const char **names, const int *widths, int count)
{
    if (count > MAX_SCOREBOARD_COLS) {
        count = MAX_SCOREBOARD_COLS;
    }
    s_numCols = count;
    for (int i = 0; i < count; i++) {
        s_colNames[i]  = names[i] ? names[i] : "";
        s_colWidths[i] = widths[i] > 0 ? widths[i] : 64;
    }
}

void UI_ScoreboardSetRow(
    int index, const char *cols[8], const float *textColor, const float *backColor, bool isHeader
)
{
    if (index < 0 || index >= MAX_SCOREBOARD_ROWS) {
        return;
    }
    ScoreboardRow& row = s_rows[index];
    for (int i = 0; i < 8; i++) {
        row.cols[i] = cols[i] ? cols[i] : "";
    }
    if (textColor && backColor) {
        row.textColor = UColor(textColor[0], textColor[1], textColor[2], textColor[3]);
        row.backColor = UColor(backColor[0], backColor[1], backColor[2], backColor[3]);
        row.colorsSet = true;
    } else {
        row.colorsSet = false;
    }
    row.isHeader = isHeader;
    if (index + 1 > s_numRows) {
        s_numRows = index + 1;
    }
}

void UI_ScoreboardDeleteRows(int maxIndex)
{
    if (maxIndex < s_numRows) {
        s_numRows = maxIndex < 0 ? 0 : maxIndex;
    }
}

void UI_ScoreboardSetPacificAssault(bool pa)
{
    s_pacificAssault = pa;
}

bool UI_ScoreboardIsPacificAssault(void)
{
    return s_pacificAssault;
}

UIScoreboard::UIScoreboard() {}

void UIScoreboard::FrameInitialized()
{
    // The retail .urc gives the listing no font; PA menus are Arial.
    // Allied Assault data has no Arial, so only switch for PA.
    if (s_pacificAssault) {
        setFont("Arial-16");
        m_paFontSet = true;
    }
}

void UIScoreboard::Draw(void)
{
    if (!m_font || s_numCols <= 0) {
        return;
    }
    // Menus load before the client flags PA data, so pick up the
    // Arial font lazily on first PA draw.
    if (s_pacificAssault && !m_paFontSet) {
        setFont("Arial-16");
        m_paFontSet = true;
    }

    const float *scale = getVirtualScale();
    const float  sx    = scale[0] > 0 ? scale[0] : 1.0f;
    const float  sy    = scale[1] > 0 ? scale[1] : 1.0f;
    const float  width = m_frame.size.width;
    const float  height = m_frame.size.height;
    const float  rowH  = 20.0f * sy;
    const float  alpha = m_local_alpha;

    // Column layout: an authored rank column (PA shows RankLabel) plus
    // the cgame columns scaled proportionally to the authored rect.
    const float rankW = s_pacificAssault ? 58.0f * sx : 0.0f;
    int         totalW = 0;
    for (int i = 0; i < s_numCols; i++) {
        totalW += s_colWidths[i];
    }
    if (totalW <= 0) {
        totalW = 1;
    }
    float colX[MAX_SCOREBOARD_COLS];
    float colW[MAX_SCOREBOARD_COLS];
    float x = rankW;
    for (int i = 0; i < s_numCols; i++) {
        colX[i] = x;
        colW[i] = (width - rankW) * (float)s_colWidths[i] / (float)totalW;
        x += colW[i];
    }

    float y = 0;

    // Column headings.
    m_font->setColor(UColor(0.85f, 0.72f, 0.35f, alpha));
    if (rankW > 0) {
        UIRect2D rect(4.0f * sx, y, rankW - 4.0f * sx, rowH);
        m_font->PrintJustified(
            rect, FONT_JUSTHORZ_LEFT, FONT_JUSTVERT_CENTER,
            Sys_LV_CL_ConvertString(PAColumnLabel("Rank")), scale
        );
    }
    for (int i = 0; i < s_numCols; i++) {
        const char *label = s_pacificAssault ? PAColumnLabel(s_colNames[i]) : s_colNames[i].c_str();
        UIRect2D    rect(colX[i] + 4.0f * sx, y, colW[i] - 8.0f * sx, rowH);
        m_font->PrintJustified(
            rect, i == 0 ? FONT_JUSTHORZ_LEFT : FONT_JUSTHORZ_CENTER, FONT_JUSTVERT_CENTER,
            Sys_LV_CL_ConvertString(label), scale
        );
    }
    y += rowH;
    DrawBox(UIRect2D(0, y - 2.0f * sy, width, 1.5f * sy), UColor(0.85f, 0.72f, 0.35f, 0.8f), alpha);

    int rank = 0;
    for (int r = 0; r < s_numRows && y + rowH <= height + rowH; r++) {
        const ScoreboardRow& row = s_rows[r];

        bool empty = true;
        for (int i = 0; i < s_numCols; i++) {
            if (row.cols[i].length()) {
                empty = false;
                break;
            }
        }
        if (empty) {
            y += rowH * 0.5f;
            rank = 0;
            continue;
        }

        if (row.isHeader) {
            rank = 0;
            // Section header (Players / Allies / Axis / Spectators):
            // first non-empty column carries the title in team modes.
            const char *title = "";
            for (int i = 0; i < s_numCols; i++) {
                if (row.cols[i].length()) {
                    title = row.cols[i];
                    break;
                }
            }
            m_font->setColor(UColor(0.85f, 0.72f, 0.35f, alpha));
            UIRect2D rect(4.0f * sx, y, width - 8.0f * sx, rowH);
            m_font->PrintJustified(
                rect, FONT_JUSTHORZ_LEFT, FONT_JUSTVERT_CENTER,
                Sys_LV_CL_ConvertString(title), scale
            );
            // Team totals ride in the kills/deaths columns of the
            // header row in team modes; show them in place.
            for (int i = 1; i < s_numCols; i++) {
                if (!row.cols[i].length()) {
                    continue;
                }
                UIRect2D cell(colX[i] + 4.0f * sx, y, colW[i] - 8.0f * sx, rowH);
                m_font->PrintJustified(
                    cell, FONT_JUSTHORZ_CENTER, FONT_JUSTVERT_CENTER, row.cols[i], scale
                );
            }
            y += rowH;
            continue;
        }

        rank++;
        if (row.colorsSet) {
            UColor back = row.backColor;
            DrawBox(UIRect2D(0, y, width, rowH), back, alpha);
        }
        UColor text = row.colorsSet ? row.textColor : UColor(1.0f, 1.0f, 1.0f, 1.0f);
        m_font->setColor(UColor(text.r, text.g, text.b, text.a * alpha));

        if (rankW > 0) {
            char buf[16];
            Com_sprintf(buf, sizeof(buf), "%d", rank);
            UIRect2D rect(4.0f * sx, y, rankW - 4.0f * sx, rowH);
            m_font->PrintJustified(rect, FONT_JUSTHORZ_LEFT, FONT_JUSTVERT_CENTER, buf, scale);
        }
        for (int i = 0; i < s_numCols; i++) {
            if (!row.cols[i].length()) {
                continue;
            }
            UIRect2D cell(colX[i] + 4.0f * sx, y, colW[i] - 8.0f * sx, rowH);
            m_font->PrintJustified(
                cell, i == 0 ? FONT_JUSTHORZ_LEFT : FONT_JUSTHORZ_CENTER, FONT_JUSTVERT_CENTER,
                Sys_LV_CL_ConvertString(row.cols[i]), scale
            );
        }
        y += rowH;
    }
}
