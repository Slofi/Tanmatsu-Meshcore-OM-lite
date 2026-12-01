// SPDX-License-Identifier: MIT
#include "emoji_sheet.h"

#include <stdio.h>
#include <string.h>

#include "emoji.h"          // kEmojiAdvance / emojiAdvance: the app's one emoji scale
#include "launcher_page.h"  // drawText / drawTextCentred / textBaseline
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"

namespace om {
namespace ui {

namespace {

// The code point as UTF-8; the app's font walker draws every glyph the subset holds at kEmojiAdvance.
bool emojiUtf8(uint32_t cp, char out[5]) {
  const int n = emoji::codePointUtf8(cp, out);
  out[n] = '\0';
  return n > 0;
}

void drawCell(Screen& s, int x, int y, int w, int h, uint32_t cp, bool focused) {
  if (focused) {
    s.fillRect(x, y, w, h, kSelBg);
    s.frame(x, y, w, h, 2, kAcc);
  } else {
    s.fillRect(x, y, w, h, kPanel2);
  }
  char u[5] = {0};
  if (!emojiUtf8(cp, u)) return;
  const int cy = y + h / 2;
  drawTextCentred(s, Face::Row, x + w / 2, textBaseline(s, Face::Row, cy - 14, 28), u,
                  focused ? (uint16_t)kAccInk : (uint16_t)kInk);
}

}  // namespace

void drawEmojiSheet(Screen& s, const emoji::Picker& p) {
  // The confirm-sheet scrim: there is no alpha blend, so alternate lines darken the page under the plate.
  for (int y = 0; y < kTmH; y += 2) s.fillRect(0, y, kTmW, 1, kBg);

  s.fillRect(kPickSheetX, kPickSheetY, kPickSheetW, kPickSheetH, kPanel);
  s.frame(kPickSheetX, kPickSheetY, kPickSheetW, kPickSheetH, 2, kAcc);
  drawText(s, Face::Title, kPickSheetX + 20, textBaseline(s, Face::Title, kPickSheetY + 4, 32), "Emoji",
           kInk);

  // ---- the L2's rail: five categories in ITS order ------------------------------------------------------
  for (int i = 0; i < emoji::kGroupCount; ++i) {
    const int cx = kPickSheetX + 16;
    const int cy = kPickSheetY + 44 + i * 40;
    const bool on = (i == p.group) && !p.inRecent();
    if (on) {
      s.fillRect(cx, cy, 112, 34, kSelBg);
      s.frame(cx, cy, 112, 34, 2, kAcc);
    } else {
      s.fillRect(cx, cy, 112, 34, kPanel2);
    }
    int n = 0;
    const uint32_t* cps = emoji::groupCodes(i, &n);
    if (cps != nullptr && n > 0) {
      char u[5] = {0};
      if (emojiUtf8(cps[0], u)) {
        drawTextCentred(s, Face::Row, cx + 17, textBaseline(s, Face::Row, cy, 34), u,
                        on ? (uint16_t)kAccInk : (uint16_t)kInk);
      }
    }
    drawText(s, Face::Meta, cx + 36, textBaseline(s, Face::Meta, cy, 34), emoji::groupName(i),
             on ? (uint16_t)kAccInk : (uint16_t)kDim);
  }

  // ---- the RAM-only recent strip (the L2's Recent row, above the grid) -----------------------------------
  if (p.recentCount > 0) {
    drawText(s, Face::Hint, kPickGridX, textBaseline(s, Face::Hint, kPickSheetY + 40, 18), "Recent", kDimmer);
    const int rx = kPickGridX + 62;
    for (int i = 0; i < p.recentCount && i < emoji::kRecentMax; ++i) {
      drawCell(s, rx + i * 30, kPickSheetY + 38, 30, 30, p.recent[i], p.recentFocus == i);
    }
  }

  // ---- the grid: only the visible rows, with the gold focus ring ---------------------------------------
  const int n = p.count();
  const int first = p.scrollRow * p.cols;
  for (int i = first; i < n; ++i) {
    const int row = i / p.cols;
    if (row >= p.scrollRow + p.rows) break;
    const int col = i % p.cols;
    const int x   = kPickGridX + col * kPickCell;
    const int y   = kPickGridY + (row - p.scrollRow) * kPickCell;
    int g = 0;
    const uint32_t* cps = emoji::groupCodes(p.group, &g);
    if (cps == nullptr || i >= g) break;
    drawCell(s, x, y, kPickCell - 2, kPickCell - 2, cps[i], !p.inRecent() && i == p.focus);
  }
}

// S529 M4: the sheet's keys, named once. Every page that can open the picker draws THIS bar, so the glass can
// never say a key works on one page and not on another.
void drawEmojiHintBar(Screen& s, tm::Page page) {
  static const HintItem hints[] = {{"arrows", "move"}, {"Tab", "page"}, {"Enter", "insert"},
                                   {"Super/esc", "close"}};
  drawHintBar(s, page, hints, 4);
}

}  // namespace ui
}  // namespace om
