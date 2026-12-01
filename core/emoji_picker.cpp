// SPDX-License-Identifier: MIT
// S529 M3: the pure emoji-picker state machine. The group tables are the L2's own picker list, read from
// firmware/src/ui/emoji_picker.cpp through its public api (compiled into this component, not copied).
#include "emoji_picker.h"

#include <string.h>

#include "ui/emoji_picker.h"   // the L2's curated groups: faces, hands, hearts, objects, symbols

namespace om {
namespace emoji {

static_assert(om::ui::kEmojiGroupCount == kGroupCount, "the L2 picker must still have five groups");

const char* groupName(int i) {
  const om::ui::EmojiGroup* g = om::ui::emojiGroupAt(i);
  return g != nullptr ? g->name : "";
}

const uint32_t* groupCodes(int i, int* count) {
  const om::ui::EmojiGroup* g = om::ui::emojiGroupAt(i);
  if (count != nullptr) *count = g != nullptr ? g->count : 0;
  return g != nullptr ? g->cps : nullptr;
}

int Picker::groupCount(int g) const {
  int n = 0;
  (void)groupCodes(g, &n);
  return n;
}

int Picker::count() const { return groupCount(group); }

uint32_t Picker::focusedCodePoint() const {
  if (recentFocus >= 0 && recentFocus < recentCount) return recent[recentFocus];
  int n = 0;
  const uint32_t* cps = groupCodes(group, &n);
  if (cps == nullptr || n <= 0) return 0;
  const int at = (focus >= 0 && focus < n) ? focus : 0;
  return cps[at];
}

void Picker::reset() {
  open        = true;
  group       = 0;
  focus       = 0;
  recentFocus = -1;
  scrollRow   = 0;
  clampAndScroll();
}

void Picker::setGrid(int cols_, int rows_) {
  cols = cols_ > 0 ? cols_ : 1;
  rows = rows_ > 0 ? rows_ : 1;
  clampAndScroll();
}

void Picker::clampAndScroll() {
  const int n = count();
  if (focus < 0) focus = 0;
  if (focus >= n) focus = n > 0 ? n - 1 : 0;
  if (recentFocus >= recentCount) recentFocus = recentCount > 0 ? recentCount - 1 : -1;
  if (cols < 1) cols = 1;
  if (rows < 1) rows = 1;
  if (recentFocus >= 0) return;   // the recent strip does not scroll
  const int row = focus / cols;
  if (row < scrollRow) scrollRow = row;
  if (row >= scrollRow + rows) scrollRow = row - rows + 1;
  const int lastRow = n > 0 ? (n - 1) / cols : 0;
  const int maxFirst = lastRow - rows + 1;
  if (scrollRow > maxFirst) scrollRow = maxFirst;
  if (scrollRow < 0) scrollRow = 0;
}

void Picker::nextGroup(int dir) {
  const int step = dir < 0 ? -1 : 1;
  group = (group + step + kGroupCount) % kGroupCount;
  focus       = 0;
  recentFocus = -1;
  scrollRow   = 0;
  clampAndScroll();
}

void Picker::move(int dx, int dy) {
  if (dx == 0 && dy == 0) return;
  if (recentFocus >= 0) {
    if (recentCount <= 0) {
      recentFocus = -1;
    } else if (dx < 0) {
      if (recentFocus > 0) --recentFocus;
    } else if (dx > 0) {
      if (recentFocus + 1 < recentCount) ++recentFocus;
    } else if (dy > 0) {
      recentFocus = -1;   // Down returns to the grid
      focus       = 0;
      scrollRow   = 0;
    }
    return;   // Up inside the recent strip stays put
  }

  const int n = count();
  if (n <= 0) return;
  if (dy < 0) {
    if (focus < cols && recentCount > 0) {
      recentFocus = 0;   // the one row ABOVE the grid: recently used
      return;
    }
    if (focus >= cols) focus -= cols;
  } else if (dy > 0) {
    if (focus + cols < n) focus += cols;
    else focus = n - 1;
  } else if (dx < 0) {
    if (focus % cols == 0)
      nextGroup(-1);   // left at a row's start: previous category
    else if (focus > 0)
      --focus;
  } else if (dx > 0) {
    if (focus % cols == cols - 1 || focus == n - 1)
      nextGroup(1);   // right at a row's end: next category
    else if (focus + 1 < n)
      ++focus;
  }
  clampAndScroll();
}

void Picker::noteRecent(uint32_t cp) {
  if (cp == 0) return;
  int at = -1;
  for (int i = 0; i < recentCount; ++i) {
    if (recent[i] == cp) {
      at = i;
      break;
    }
  }
  if (at == 0) return;   // already the newest
  if (at < 0) {
    if (recentCount < kRecentMax) ++recentCount;
    at = recentCount - 1;   // a full strip drops its oldest entry
  }
  for (int i = at; i > 0; --i) recent[i] = recent[i - 1];
  recent[0] = cp;
}

bool Picker::insertAtCaret(text::Edit& e, size_t maxLen) {
  const uint32_t cp = focusedCodePoint();
  if (cp == 0) return false;
  char bytes[4];
  const int n = codePointUtf8(cp, bytes);
  if (n <= 0) return false;
  // text::insert refuses the WHOLE sequence when the byte cap/limit would be crossed, so an emoji is never
  // cut into a half sequence (the field's own byte cap is the last gate).
  if (!text::insert(e, bytes, (size_t)n, maxLen)) return false;
  noteRecent(cp);
  return true;
}

int codePointUtf8(uint32_t cp, char out[4]) {
  if (out == nullptr || cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
  if (cp < 0x80u) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800u) {
    out[0] = (char)(0xC0u | (cp >> 6));
    out[1] = (char)(0x80u | (cp & 0x3Fu));
    return 2;
  }
  if (cp < 0x10000u) {
    out[0] = (char)(0xE0u | (cp >> 12));
    out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = (char)(0x80u | (cp & 0x3Fu));
    return 3;
  }
  out[0] = (char)(0xF0u | (cp >> 18));
  out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
  out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
  out[3] = (char)(0x80u | (cp & 0x3Fu));
  return 4;
}

}  // namespace emoji
}  // namespace om
