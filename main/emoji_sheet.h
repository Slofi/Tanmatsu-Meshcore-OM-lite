// SPDX-License-Identifier: MIT
// S529 M3: the emoji picker sheet drawn over the Chat page. The STATE (groups, arrows, category switch,
// recent strip, insertion) is core/emoji_picker.*, host-tested; this file only paints it and cannot
// disagree with the grid the keys move on because both use the same `Picker` fields.
#pragma once

#include "chrome.h"   // S529 M4: the picker's one hint bar (drawHintBar + HintItem)
#include "emoji_picker.h"
#include "screen.h"

namespace om {
namespace ui {

constexpr int kPickSheetX = 24;
constexpr int kPickSheetY = 62;
constexpr int kPickSheetW = 752;
constexpr int kPickSheetH = 368;
constexpr int kPickCell   = 44;   // one 26 px emoji (kEmojiAdvance) plus 18 px of air
constexpr int kPickGridX  = 168;
constexpr int kPickGridY  = 148;
constexpr int kPickGridW  = 592;  // 13 cells
constexpr int kPickGridH  = 264;  // 6 rows
constexpr int kPickCols   = kPickGridW / kPickCell;
constexpr int kPickRows   = kPickGridH / kPickCell;

// Draws the dither scrim and the sheet. The caller draws the hint bar afterwards, so its keys stay readable.
void drawEmojiSheet(Screen& s, const emoji::Picker& p);

// S529 M4: the picker's own hint bar, shared by every page that can open the sheet (Chat, Settings, Nodes,
// RPTR). One array, so the keys the sheet actually handles are named the same everywhere.
void drawEmojiHintBar(Screen& s, tm::Page page);

}  // namespace ui
}  // namespace om
