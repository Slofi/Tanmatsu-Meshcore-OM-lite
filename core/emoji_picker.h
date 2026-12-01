// SPDX-License-Identifier: MIT
// S529 M3: the Super key's emoji picker — the pure state machine behind the sheet.
//
// The GROUPS are the L2's own curated picker list, compiled from
// firmware/src/ui/emoji_picker.cpp (never copied or forked): faces, hands, hearts, objects, symbols.
// This file owns only what a laptop can prove: which cell the arrows land on, the category switch at a
// row end / Tab, a RAM-only "recent" strip, and inserting one code point at the field's caret through
// core/text_edit.h (so the UTF-8 caret model still holds and a cap refuses the WHOLE emoji).
//
// S529 M4: the SAME file owns the one answer to "does Super open the picker in THIS field?". Every text
// field in the app has a `Field` value, and `fieldTakesEmoji()` is the only place that decides.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "text_edit.h"

namespace om {
namespace emoji {

// The L2's five pages, in its order (emoji_picker.cpp:41-47).
constexpr int kGroupCount = 5;
const char* groupName(int i);
// The group's code points and count. Null / 0 for an out-of-range group.
const uint32_t* groupCodes(int i, int* count);

// ------------------------------------------------------------------------------------ S529 M4: which field?
// EVERY text field the app can type into, in one enum. The value is the ACTIVE field, never a page: a page
// with no caret open is Field::None and Super does nothing there. Adding a field is one value here and one
// case in fieldTakesEmoji() — a future field cannot be wired to the picker by accident anywhere else.
//
//   ChatComposer  the channel/DM composer (chat_page.h, one field for both)
//   NodeName      Settings › General › Name (our own node name; MeshCore UTF-8, 31 bytes)
//   ChannelName   a channel's local label (rename and the add-by-key name; 31 bytes)
//   RptrName      RPTR SETTINGS › Name (`set name`; MeshCore UTF-8, 23 bytes sharing a position / 31)
//   RptrOwner     RPTR SETTINGS › Owner info (`set owner.info`; 119 bytes)
//   Search        the Nodes search bar (free text, matched byte-wise against names)
//   Password      RPTR login and Admin password (ASCII only; never logged)
//   Numeric       every numeric RPTR settings row (a number, not text)
//   Position      RPTR SETTINGS › Position ("lat, lon" parsed by cliParseTypedPosition)
//   RegionName    RPTR region name (regionNameValid: MeshCore's own region alphabet)
//   ChannelTag    a hashtag (normalised/hashed; a space and '#' are removed)
//   ChannelKey    a channel key (base64 of 16 bytes)
enum class Field : uint8_t {
  None = 0,
  ChatComposer,
  NodeName,
  ChannelName,
  RptrName,
  RptrOwner,
  Search,
  Password,
  Numeric,
  Position,
  RegionName,
  ChannelTag,
  ChannelKey,
};

// The ONE decision. True = Super opens the picker and Enter inserts at the caret. False = Super shows the
// notice below for 2.5 s and NOTHING is inserted.
constexpr bool fieldTakesEmoji(Field f) {
  switch (f) {
    case Field::ChatComposer:
    case Field::NodeName:
    case Field::ChannelName:
    case Field::RptrName:
    case Field::RptrOwner:
    case Field::Search:
      return true;
    default:
      return false;
  }
}

// The exact words of the refusal, and its life on the glass (S529 M4: 2.5 s).
constexpr const char* kNoEmojiNotice = "This field takes no emoji";
constexpr uint32_t    kNoEmojiNoticeMs = 2500;

// The picker's default grid. The device sheet is 13 cells wide and 6 visible rows (main/emoji_sheet.cpp);
// tests set their own smaller grid so a move past a row edge is cheap to drive.
constexpr int kDefaultCols = 13;
constexpr int kDefaultRows = 6;
constexpr int kRecentMax = 16;

struct Picker {
  bool     open = false;
  int      group = 0;          // 0..kGroupCount-1
  int      focus = 0;          // index inside the selected group's grid
  int      recentFocus = -1;   // >= 0 = the recent strip owns the focus; -1 = the grid
  int      scrollRow = 0;      // first visible grid row
  int      cols = kDefaultCols;
  int      rows = kDefaultRows;
  int      recentCount = 0;
  uint32_t recent[kRecentMax] = {};

  int  count() const;
  bool inRecent() const { return recentFocus >= 0; }
  uint32_t focusedCodePoint() const;

  // Open at the first group, first cell. The recent list survives (RAM only); the focus does not.
  void reset();
  void close() { open = false; }
  // The sheet's cell arithmetic is the UI's, but the navigation uses the same numbers.
  void setGrid(int cols, int rows);

  // One arrow. Left/Right at a ROW END switch category (previous / next, wrapping); Up at the grid's
  // top row enters the recent strip when it has an entry; Down there returns to the grid.
  void move(int dx, int dy);
  // Tab (and Shift+Tab through `dir`) switches category and wraps; the grid focus returns to cell 0.
  void nextGroup(int dir);

  // Insert the focused code point at the caret. False (and nothing changes) when the WHOLE UTF-8
  // sequence does not fit the field's byte cap/max_len. A successful insert moves the code point to
  // the front of the RAM-only recent strip.
  bool insertAtCaret(text::Edit& e, size_t maxLen);

  // Keeps `focus` inside 0..count-1 and the viewport on the focused row.
  void clampAndScroll();
  void noteRecent(uint32_t cp);

 private:
  int  groupCount(int g) const;
};

// U+0000..U+10FFFF to UTF-8. Returns the byte count (1..4), or 0 for an invalid code point.
int codePointUtf8(uint32_t cp, char out[4]);

}  // namespace emoji
}  // namespace om
