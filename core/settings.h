// SPDX-License-Identifier: MIT
// Settings (EST-445, restructured per app in S514/EST-448): the FRAME, the tab registry and the General
// page's rules, as plain C++.
//
// The L2's Settings is still the model: tabs, a flat list of rows per page, a section header that is not
// selectable, a focused row, and the EST-422 confirmation sheet. What changed in EST-448 is WHO OWNS the
// content: the top tabs are now DERIVED from the module registry — General (the core) first, then the
// modules in the start menu's order — and each module supplies its own sections through
// Module::settings (core/settings_model.h). The frame draws whatever it is given.
//
// Everything here is pure: no Arduino, no LovyanGFX, no IDF, no NVS. The host tests
// (test/host/test_settings.cpp) drive the SAME functions the panel runs.
//
// The rules worth pinning on their own (a wrong one fails silently):
//   * the tab order comes from the registry, never from a second hard-coded table;
//   * a module with no settings data is one honest dim line, not an empty page;
//   * the Settings key (the diamond, S516/EST-478) from an OM Lite page lands on that page's SECTION in the
//     OM Lite tab;
//   * the frame's key arithmetic: tabs clamped, focus clamped and never on a section header, the scroll
//     keeping the focused row fully visible, and Esc's two levels (sub-page -> root -> the page Settings
//     was opened from);
//   * General's node name and advert interval rules (unchanged from EST-445).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "pages.h"
#include "registry.h"
#include "settings_model.h"

namespace tm {

// --------------------------------------------------------------------------------------------- tabs
// General plus EVERY registry row: the registry's own capacity, not a smaller number that would silently
// drop the last app's tab. (S514/EST-448 self-sweep: 8 here vs 8 modules + General = 9 was one tab short.)
constexpr int kSettingsMaxTabs = (int)Registry::kMaxModules + 1;
constexpr int kSettingsGeneralTab = 0;

// One top tab. `module == nullptr` is the core's General tab; every other tab is exactly one registry
// row, so its label, id and LATER state cannot drift from the start menu.
struct SettingsTabDef {
  const char* id = "";
  const char* label = "";
  SettingsHook settings = nullptr;   // nullptr = no data (one honest line, unless this is General)
  bool later = false;                // available == false in the registry
  const Module* module = nullptr;    // nullptr = the core's General
};

// Fills `out` with General first, then every module in registry order (the start menu's own order) and
// returns how many were written. `count` is clamped to `cap`; the caller sizes the array with
// kSettingsMaxTabs so nothing is lost in the app.
inline int settingsTabDefs(const Registry& reg, SettingsTabDef* out, int cap) {
  if (out == nullptr || cap <= 0) return 0;
  int n = 0;
  out[n++] = SettingsTabDef{"general", "General", nullptr, false, nullptr};
  for (size_t i = 0; i < reg.count() && n < cap; ++i) {
    const Module* m = reg.at(i);
    if (m == nullptr) continue;
    out[n++] = SettingsTabDef{m->id, m->name, m->settings, !m->available, m};
  }
  return n;
}

inline int settingsTabIndex(int tab, int tab_count) {
  if (tab_count <= 0) return 0;
  if (tab < 0) return 0;
  if (tab >= tab_count) return tab_count - 1;
  return tab;
}

inline const char* settingsTabLabel(const SettingsTabDef* tabs, int tab_count, int index) {
  if (tabs == nullptr || tab_count <= 0) return "General";
  return tabs[settingsTabIndex(index, tab_count)].label;
}

// Left/Right: one tab, CLAMPED at both ends (no wrap). With arrows a wrap would make "Right" from the
// last app jump to General, which is a surprise on a settings page.
constexpr int settingsTabMove(int tab, int dir, int tab_count) {
  if (tab_count <= 0) return 0;
  if (tab < 0) tab = 0;
  if (tab >= tab_count) tab = tab_count - 1;
  if (dir < 0) {
    if (tab > 0) --tab;
  } else if (dir > 0) {
    if (tab < tab_count - 1) ++tab;
  }
  return tab;
}

// The module hook, called through one helper so a null provider is handled in exactly one place.
inline const SettingsSection* settingsTabContent(const SettingsTabDef& tab, Core& core, int* count) {
  if (count != nullptr) *count = 0;
  if (tab.settings == nullptr) return nullptr;
  return tab.settings(core, count);
}

// Which SECTION of the OM Lite tab a page's Settings key (the diamond) lands on. The order is the tab's own
// (NODES, CHAT, MAP, RPTR); EST-446/447 add rows INSIDE these sections, never new tabs.
constexpr int settingsSectionForPage(Page p) {
  switch (p) {
    case Page::Nodes: return 0;
    case Page::Chat:  return 1;
    case Page::Map:   return 2;
    case Page::Rptr:  return 3;
    default:          return -1;
  }
}

struct SettingsTarget {
  int tab = kSettingsGeneralTab;
  int section = -1;   // -1 = just the tab (focus its first row)
};

// The Settings key's destination. An OM Lite page maps to the tab owned by the module that draws it and to
// that page's section; the menu and anything else map to General. The tab index follows the registry,
// so reordering the start menu reorders these tabs without a second edit.
inline SettingsTarget settingsTargetForPage(const Registry& reg, Page p) {
  SettingsTarget t;
  if (p == Page::Nodes || p == Page::Chat || p == Page::Map || p == Page::Rptr) {
    const Module* m = reg.moduleForPage(p);
    if (m != nullptr) {
      const size_t i = reg.indexOf(m->id);
      if (i != Registry::kNone) {
        t.tab     = 1 + (int)i;
        t.section = settingsSectionForPage(p);
        return t;
      }
    }
  }
  return t;   // General
}

// --------------------------------------------------------------------------------------------- rows
// The panel's numbers (mirrored by tools/preview_tanmatsu.py): a body row 34 px, a section header 22.
constexpr int kSettingsRowH     = 34;
constexpr int kSettingsSectionH = 22;

constexpr int settingsRowHeight(const SettingRow&) { return kSettingsRowH; }

// One flat element index addresses a section header and every row (the focus and scroll arithmetic only
// needs one number). `header` is the one thing that may never be focused.
struct SettingsElement {
  int section = -1;
  int row = -1;
  bool header = false;
};

constexpr SettingsElement settingsElementAt(const SettingsSection* secs, int count, int index) {
  if (secs == nullptr || index < 0) return SettingsElement{};
  int k = 0;
  for (int i = 0; i < count; ++i) {
    if (k == index) return SettingsElement{i, -1, true};
    ++k;
    const int n = secs[i].rows != nullptr && secs[i].row_count > 0 ? secs[i].row_count : 0;
    for (int j = 0; j < n; ++j, ++k)
      if (k == index) return SettingsElement{i, j, false};
  }
  return SettingsElement{};
}

constexpr int settingsElementCount(const SettingsSection* secs, int count) {
  if (secs == nullptr || count <= 0) return 0;
  int n = 0;
  for (int i = 0; i < count; ++i)
    n += 1 + (secs[i].rows != nullptr && secs[i].row_count > 0 ? secs[i].row_count : 0);
  return n;
}

constexpr const SettingRow* settingsRowAt(const SettingsSection* secs, int count, int index) {
  const SettingsElement e = settingsElementAt(secs, count, index);
  if (e.section < 0 || e.header) return nullptr;
  const SettingsSection& s = secs[e.section];
  if (s.rows == nullptr || e.row < 0 || e.row >= s.row_count) return nullptr;
  return &s.rows[e.row];
}

constexpr int settingsElementHeight(const SettingsSection* secs, int count, int index) {
  const SettingsElement e = settingsElementAt(secs, count, index);
  if (e.section < 0) return 0;
  return e.header ? kSettingsSectionH : kSettingsRowH;
}

constexpr int settingsRowTop(const SettingsSection* secs, int count, int index) {
  int y = 0;
  for (int i = 0; i < index; ++i) y += settingsElementHeight(secs, count, i);
  return y;
}

constexpr int settingsContentHeight(const SettingsSection* secs, int count) {
  return settingsRowTop(secs, count, settingsElementCount(secs, count));
}

constexpr int settingsMaxScroll(const SettingsSection* secs, int count, int body_h) {
  const int total = settingsContentHeight(secs, count);
  return total > body_h ? total - body_h : 0;
}

// A LIST sub-page (the sound picker, channels, contacts) draws from one pixel below the page head's line
// to the hint bar. Its key arithmetic must use the SAME window: EST-451's picker passed the TAB body height
// plus the tab row (386 px) while the renderer drew 385 px, so the focused row could be scrolled one pixel
// past the bottom and was then skipped as "partly on the chrome" — the gold frame vanished at the end of
// the list. These two functions are that one window; the shell uses them for both drawing and keys.
constexpr int settingsListBodyTop(int head_top, int head_h) { return head_top + head_h + 1; }

constexpr int settingsListBodyHeight(int panel_h, int hint_h, int head_top, int head_h) {
  return panel_h - hint_h - settingsListBodyTop(head_top, head_h);
}

// First / last focusable element, or -1 when there are no rows. Section headers are skipped, so a tab
// with only sections can never leave Enter pointing at a header.
constexpr int settingsFirstFocusable(const SettingsSection* secs, int count) {
  const int n = settingsElementCount(secs, count);
  for (int i = 0; i < n; ++i)
    if (!settingsElementAt(secs, count, i).header) return i;
  return -1;
}

constexpr int settingsLastFocusable(const SettingsSection* secs, int count) {
  const int n = settingsElementCount(secs, count);
  for (int i = n - 1; i >= 0; --i)
    if (!settingsElementAt(secs, count, i).header) return i;
  return -1;
}

// Up/Down: one focusable element in `dir`, skipping headers and CLAMPING at both ends. A focus that
// starts outside the page is normalised first, so the first key press is never spent on a bogus index.
constexpr int settingsFocusMove(const SettingsSection* secs, int count, int focus, int dir) {
  const int n = settingsElementCount(secs, count);
  if (n <= 0) return -1;
  const int first = settingsFirstFocusable(secs, count);
  if (first < 0) return -1;
  if (focus < 0 || focus >= n || settingsElementAt(secs, count, focus).header) focus = first;
  if (dir > 0) {
    for (int i = focus + 1; i < n; ++i)
      if (!settingsElementAt(secs, count, i).header) return i;
    return settingsLastFocusable(secs, count);
  }
  if (dir < 0) {
    for (int i = focus - 1; i >= 0; --i)
      if (!settingsElementAt(secs, count, i).header) return i;
    return settingsFirstFocusable(secs, count);
  }
  return focus;
}

// The scroll that keeps the focused element FULLY visible, moving as little as possible. The L2's rule
// is "the focused row is always on screen"; a row exactly one pixel over the floor lifts the page by one.
constexpr int settingsScrollFor(const SettingsSection* secs, int count, int focus, int scroll,
                                int body_h) {
  if (secs == nullptr || count <= 0 || body_h <= 0) return 0;
  const int maxScroll = settingsMaxScroll(secs, count, body_h);
  if (scroll < 0) scroll = 0;
  if (scroll > maxScroll) scroll = maxScroll;
  if (focus < 0 || focus >= settingsElementCount(secs, count)) return scroll;
  const int top    = settingsRowTop(secs, count, focus);
  const int bottom = top + settingsElementHeight(secs, count, focus);
  if (top < scroll) scroll = top;
  if (bottom > scroll + body_h) scroll = bottom - body_h;
  if (scroll < 0) scroll = 0;
  if (scroll > maxScroll) scroll = maxScroll;
  return scroll;
}

// The flat index of a section's header, or -1 when the section does not exist.
constexpr int settingsSectionElement(const SettingsSection* secs, int count, int section) {
  if (secs == nullptr || section < 0 || section >= count) return -1;
  int k = 0;
  for (int i = 0; i < section; ++i)
    k += 1 + (secs[i].rows != nullptr && secs[i].row_count > 0 ? secs[i].row_count : 0);
  return k;
}

constexpr int settingsFirstFocusableInSection(const SettingsSection* secs, int count, int section) {
  const int header = settingsSectionElement(secs, count, section);
  if (header < 0) return -1;
  const int rows = secs[section].rows != nullptr && secs[section].row_count > 0
                       ? secs[section].row_count
                       : 0;
  return rows > 0 ? header + 1 : -1;
}

// The Settings key from an OM Lite page: put the SECTION's header at the top of the body where possible, and
// focus its first row. Clamped like every other scroll, so a short tab simply shows everything from the top.
constexpr int settingsScrollToSection(const SettingsSection* secs, int count, int section,
                                      int body_h) {
  const int header = settingsSectionElement(secs, count, section);
  if (header < 0) return 0;
  const int maxScroll = settingsMaxScroll(secs, count, body_h);
  int scroll = settingsRowTop(secs, count, header);
  if (scroll > maxScroll) scroll = maxScroll;
  return scroll < 0 ? 0 : scroll;
}

// --------------------------------------------------------------------------------------------- keys
// The frame's own key set. `Settings` is the DIAMOND (S516/EST-478): it OPENS Settings from a page, inside
// a sub-page it goes back to the Settings root, and at the ROOT it is the page's own key: S555 (Filip)
// focus + scroll go to the top of the CURRENT tab (its first row, scroll 0). A typed comma is never this
// key. The shell maps tm::Key to this enum.
enum class SetKey : uint8_t { None = 0, Up, Down, Left, Right, Enter, Esc, Settings };

enum class SettingsEvent : uint8_t {
  None = 0,
  TabChanged,       // `value` is the new tab index; the shell rebuilds its sections and re-clamps focus
  FocusMoved,       // the frame's focus/scroll moved; nothing else changed
  OpenSubPage,      // Enter on a SubPage row: depth is now 1
  ToggleValue,      // Enter on a Toggle row: the shell runs the row's handler
  CycleValue,       // Enter on a Cycle row: the shell runs the row's handler
  ActionRow,        // Enter on an Action row: the shell runs the row's handler
  NeedsRunning,     // the row's owner is stopped and this action needs it: say so, change nothing
  CloseSubPage,     // Esc or Settings inside a sub-page: back to the root, focus/scroll restored
  LeaveSettings,    // Esc at the root: the shell routes to the page Settings was opened from
  ConfirmCancelled, // Esc or Enter-on-Cancel on the shared sheet: nothing changes
  ConfirmApplied,   // Enter on the focused Apply: `row` is the row the shell must now apply
  ConfirmFocusMoved,// S515/EST-467: Left/Right moved the sheet's focus between Cancel and Apply
  ConfirmAltApplied,// S525 r4: the optional THIRD button (My position's "Clear"); `row` is the same row
};

struct SettingsFrame {
  int  tab = kSettingsGeneralTab;
  int  tab_count = 1;
  int  focus = -1;      // flat element index into the current tab's sections
  int  scroll = 0;      // px
  int  depth = 0;       // 0 = a tab root; 1 = a sub-page (Name today)
  int  confirm_row = -1;   // >= 0 while the ONE shared sheet is open
  // S515/EST-467 (Filip: "make a default selection 'Cancel' as an extra safety"): which of the sheet's two
  // buttons has the focus. It ALWAYS opens on Cancel, so a key pressed out of habit cancels and changes
  // nothing; Left/Right move it to Apply.
  bool confirm_cancel = true;
  // S525 r4: the OPTIONAL third button. Off by every default, so every old sheet behaves exactly as before.
  // When on, the row is Cancel (0) / Alt (1) / Apply (2) and `confirm_pick` is the focused one.
  bool    confirm_has_alt = false;
  uint8_t confirm_pick    = 2;   // 0 = Cancel, 1 = Alt, 2 = Apply
  bool tab_running = true; // false = the tab's module is stopped; action rows with needs_running refuse

  bool confirmOpen() const { return confirm_row >= 0; }
  bool subPage() const { return depth > 0; }

  // Start on a tab. The shell calls focusFirst()/focusSection() after it has built that tab's sections.
  void reset(int tab_index, int tabs) {
    tab_count = tabs > 0 ? tabs : 1;
    tab = settingsTabIndex(tab_index, tab_count);
    focus = -1;
    scroll = 0;
    depth = 0;
    confirm_row = -1;
    tab_running = true;
    root_focus_ = -1;
    root_scroll_ = 0;
  }

  void setTabRunning(bool running) { tab_running = running; }

  void focusFirst(const SettingsSection* secs, int count) {
    focus = settingsFirstFocusable(secs, count);
    scroll = settingsScrollFor(secs, count, focus, scroll, body_h_);
  }

  // The Settings-key destination: the section's first row and the section header at the top.
  void focusSection(const SettingsSection* secs, int count, int section) {
    const int first = settingsFirstFocusableInSection(secs, count, section);
    focus = first >= 0 ? first : settingsFirstFocusable(secs, count);
    scroll = settingsScrollToSection(secs, count, section, body_h_);
    if (focus >= 0) scroll = settingsScrollFor(secs, count, focus, scroll, body_h_);
  }

  // S555 (Filip): the diamond at the Settings ROOT is this page's own key. It moves the focus to the
  // first row of the CURRENT tab (never switching tabs) and the scroll back to the top (0, so the first
  // section header is visible), like the other pages' own key. Returns true when focus or scroll moved.
  bool rootTop(const SettingsSection* secs, int count) {
    const int first = settingsFirstFocusable(secs, count);
    const bool moved = (focus != first) || (scroll != 0);
    focus = first;
    scroll = 0;
    return moved;
  }

  // The shell tells the frame the body height it draws into, so the scroll it returns matches the panel.
  void setBodyHeight(int h) { body_h_ = h > 0 ? h : 0; }
  int  bodyHeight() const { return body_h_; }

  void openSubPage() {
    root_focus_ = focus;
    root_scroll_ = scroll;
    depth = 1;
  }

  void closeSubPage() {
    depth = 0;
    focus = root_focus_;
    scroll = root_scroll_;
  }

  // The ONE shared confirmation sheet (EST-422). The rows are NOT touched here: the shell keeps showing
  // the old value until applyConfirm() returns the row and it performs the change. Cancel therefore
  // cannot change anything, even by accident.
  bool beginConfirm(int row) {
    if (row < 0) return false;
    confirm_row = row;
    confirm_cancel = true;   // S515/EST-467: every destructive sheet opens with Cancel focused
    confirm_has_alt = false; // S525 r4: the old two-button sheet unless the caller asks for the third
    confirm_pick    = 2;
    return true;
  }

  void cancelConfirm() {
    confirm_row = -1;
    confirm_cancel = true;
    confirm_has_alt = false;
    confirm_pick    = 2;
  }

  int applyConfirm() {
    const int row = confirm_row;
    confirm_row    = -1;
    confirm_cancel = true;
    confirm_has_alt = false;
    confirm_pick    = 2;
    return row;
  }

 private:
  int body_h_ = 0;
  int root_focus_ = -1;
  int root_scroll_ = 0;
};

struct SettingsKeyResult {
  SettingsEvent event = SettingsEvent::None;
  int row = -1;
  int value = 0;
};

// One key. `secs`/`count` are the CURRENT tab's sections (the root's when depth == 0). The shell owns
// the sub-page's text field and its OK key, so inside a sub-page only Esc and the Settings key are
// decided here; every other key returns None.
inline SettingsKeyResult settingsKey(SettingsFrame& f, SetKey k, const SettingsSection* secs,
                                     int count) {
  SettingsKeyResult r;

  // The sheet owns every key while it is up. S515/EST-467: it OPENS ON CANCEL, so a plain Enter cancels and
  // changes nothing; Left/Right move the focus to Apply, where Enter applies. Esc always cancels. The
  // question's page never sees any of these keys, so a held arrow cannot move the list behind it.
  if (f.confirmOpen()) {
    if (k == SetKey::Left || k == SetKey::Right) {
      if (!f.confirm_has_alt) {
        f.confirm_cancel = !f.confirm_cancel;   // the old two-button sheet, unchanged
      } else {
        // S525 r4: walk Cancel <-> Alt <-> Apply; there is no wrap (Apply is the right edge).
        if (k == SetKey::Left)
          f.confirm_pick = (f.confirm_pick == 0) ? 0 : (uint8_t)(f.confirm_pick - 1);
        else
          f.confirm_pick = (f.confirm_pick >= 2) ? 2 : (uint8_t)(f.confirm_pick + 1);
        f.confirm_cancel = (f.confirm_pick == 0);
      }
      r.event = SettingsEvent::ConfirmFocusMoved;
    } else if (k == SetKey::Enter) {
      const bool cancel = f.confirm_has_alt ? (f.confirm_pick == 0) : f.confirm_cancel;
      if (cancel) {
        f.cancelConfirm();
        r.event = SettingsEvent::ConfirmCancelled;
      } else if (f.confirm_has_alt && f.confirm_pick == 1) {
        r.row = f.applyConfirm();
        r.event = SettingsEvent::ConfirmAltApplied;
      } else {
        r.row = f.applyConfirm();
        r.event = SettingsEvent::ConfirmApplied;
      }
    } else if (k == SetKey::Esc) {
      f.cancelConfirm();
      r.event = SettingsEvent::ConfirmCancelled;
    }
    return r;
  }

  if (f.depth > 0) {
    if (k == SetKey::Esc || k == SetKey::Settings) {
      f.closeSubPage();
      r.event = SettingsEvent::CloseSubPage;
    }
    return r;
  }

  switch (k) {
    case SetKey::Left:
    case SetKey::Right: {
      const int next = settingsTabMove(f.tab, k == SetKey::Right ? 1 : -1, f.tab_count);
      if (next == f.tab) return r;
      f.tab = next;
      f.focus = -1;          // the shell clamps after it builds the new tab's sections
      f.scroll = 0;
      r.event = SettingsEvent::TabChanged;
      r.value = next;
      return r;
    }
    case SetKey::Up:
    case SetKey::Down: {
      if (f.focus < 0) f.focus = settingsFirstFocusable(secs, count);
      const int next = settingsFocusMove(secs, count, f.focus, k == SetKey::Down ? 1 : -1);
      f.focus = next;
      f.scroll = settingsScrollFor(secs, count, f.focus, f.scroll, f.bodyHeight());
      r.row = next;
      r.event = SettingsEvent::FocusMoved;
      return r;
    }
    case SetKey::Enter: {
      const SettingRow* row = settingsRowAt(secs, count, f.focus);
      if (row == nullptr) return r;
      switch (row->kind) {
        case SettingKind::SubPage:
          f.openSubPage();
          r.event = SettingsEvent::OpenSubPage;
          r.row = f.focus;
          return r;
        case SettingKind::Toggle:
        case SettingKind::Cycle:
        case SettingKind::Action:
          if (row->needs_running && !f.tab_running) {
            r.event = SettingsEvent::NeedsRunning;
            r.row = f.focus;
            return r;
          }
          r.event = row->kind == SettingKind::Toggle ? SettingsEvent::ToggleValue
                    : row->kind == SettingKind::Cycle ? SettingsEvent::CycleValue
                                                      : SettingsEvent::ActionRow;
          r.row = f.focus;
          return r;
        default:
          return r;   // Info: nothing to do
      }
    }
    case SetKey::Esc:
      r.event = SettingsEvent::LeaveSettings;
      return r;
    case SetKey::Settings:
      // S555 (Filip): at the root the diamond is the page's own key: first row of the CURRENT tab,
      // scroll back to 0 (the first section's header). A sub-page still closes above, and a sheet or
      // picker owns its own keys before this line.
      if (f.rootTop(secs, count)) {
        r.row = f.focus;
        r.event = SettingsEvent::FocusMoved;
      }
      return r;
    default:
      return r;
  }
}

// A LIST sub-page (S514/EST-446: the channel page, its scope choice, add-by-key). Not a new frame: the
// same row arithmetic, its own focus/scroll, and the same event vocabulary. The shell owns the sections
// (they change with the live table) and the text field a SubPage row inside it opens.
//
// Esc/Settings closes the sub-page; Up/Down move its focus (clamped, headers skipped); Enter reports the
// row exactly as the root does. Left/Right do nothing here: a sub-page has no tabs.
inline SettingsKeyResult settingsSubPageKey(SettingsFrame& f, SetKey k, const SettingsSection* secs,
                                            int count, int* focus, int* scroll, int body_h) {
  SettingsKeyResult r;
  if (focus == nullptr || scroll == nullptr) return r;

  if (k == SetKey::Esc || k == SetKey::Settings) {
    f.closeSubPage();
    r.event = SettingsEvent::CloseSubPage;
    return r;
  }
  switch (k) {
    case SetKey::Up:
    case SetKey::Down: {
      if (*focus < 0) *focus = settingsFirstFocusable(secs, count);
      *focus = settingsFocusMove(secs, count, *focus, k == SetKey::Down ? 1 : -1);
      *scroll = settingsScrollFor(secs, count, *focus, *scroll, body_h);
      r.row = *focus;
      r.event = SettingsEvent::FocusMoved;
      return r;
    }
    case SetKey::Enter: {
      const SettingRow* row = settingsRowAt(secs, count, *focus);
      if (row == nullptr) return r;
      switch (row->kind) {
        case SettingKind::SubPage:
        case SettingKind::Toggle:
        case SettingKind::Cycle:
        case SettingKind::Action:
          if (row->needs_running && !f.tab_running) {
            r.event = SettingsEvent::NeedsRunning;
          } else {
            r.event = row->kind == SettingKind::SubPage ? SettingsEvent::OpenSubPage
                      : row->kind == SettingKind::Toggle ? SettingsEvent::ToggleValue
                      : row->kind == SettingKind::Cycle  ? SettingsEvent::CycleValue
                                                         : SettingsEvent::ActionRow;
          }
          r.row = *focus;
          return r;
        default:
          return r;   // Info
      }
    }
    default:
      return r;
  }
}

// -------------------------------------------------------------------------------------------- naming
// MeshCore's node-name rule, read from the L2 (ui/chat_layout.h::keyboardAllowsChar, NodeName): the name
// is 1..31 BYTES of UTF-8 text except [ ] \ : , ? * (AdvertDataParser::isValidName). The L2's own check is
// `u < 0x20 || u == 0x7F` then the seven ASCII refusals, so every byte at or above 0x80 passes: a MeshCore
// name is UTF-8, not ASCII. S529 M4 keeps that rule here (it used to stop at 0x7E, which would have refused
// the picker's 4-byte emoji). The UI additionally trims the leading/trailing spaces the editor can leave.
constexpr size_t kNodeNameMaxBytes = 31;
constexpr const char* kDefaultNodeName = "TNMT (SI)";   // the one default when nothing is stored in mcid/name

constexpr bool nodeNameCharAllowed(char c) {
  const unsigned char u = (unsigned char)c;
  if (u < 0x20 || u == 0x7F) return false;   // no control byte, but UTF-8 continuation bytes are welcome
  switch (u) {
    case '[': case ']': case '\\': case ':': case ',': case '?': case '*': return false;
    default: return true;
  }
}

// Writes the trimmed name to `out` (always NUL-terminated when cap > 0) and returns its byte length.
// 0 means empty after trimming. This does NOT validate; nodeNameApply is the rule callers use.
inline size_t nodeNameTrim(const char* in, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (in == nullptr) return 0;
  size_t first = 0;
  while (in[first] == ' ') ++first;
  size_t last = first;
  while (in[last] != '\0') ++last;
  while (last > first && in[last - 1] == ' ') --last;
  size_t n = last - first;
  if (n >= cap) n = cap - 1;   // the validation will refuse an over-long name before it is stored
  for (size_t i = 0; i < n; ++i) out[i] = in[first + i];
  out[n] = '\0';
  return n;
}

// True only for a name that can be stored AS IS: 1..31 bytes, every byte allowed, and no leading/trailing
// space. Values typed in the editor go through nodeNameApply first.
inline bool nodeNameValid(const char* s) {
  if (s == nullptr) return false;
  size_t n = 0;
  while (s[n] != '\0') {
    if (!nodeNameCharAllowed(s[n])) return false;
    ++n;
  }
  if (n == 0 || n > kNodeNameMaxBytes) return false;
  if (s[0] == ' ' || s[n - 1] == ' ') return false;
  return true;
}

// Trim, then validate. On success `out` holds the name to store and the answer is true; on failure `out`
// is left untouched (a rejected draft must not overwrite the confirmed name).
inline bool nodeNameApply(const char* in, char* out, size_t cap) {
  if (in == nullptr) return false;
  // Measure the TRIMMED input before any buffer truncation: a 32-byte name must be REFUSED, not silently
  // shortened to 31 (the editor's cap normally prevents it; a restored/corrupt value cannot).
  size_t first = 0;
  while (in[first] == ' ') ++first;
  size_t last = first;
  while (in[last] != '\0') ++last;
  while (last > first && in[last - 1] == ' ') --last;
  const size_t raw = last - first;
  if (raw == 0 || raw > kNodeNameMaxBytes) return false;
  char trimmed[kNodeNameMaxBytes + 1];
  const size_t t = nodeNameTrim(in, trimmed, sizeof(trimmed));
  if (t == 0 || t > kNodeNameMaxBytes) return false;
  if (!nodeNameValid(trimmed)) return false;
  if (out != nullptr && cap > 0) {
    const size_t copy = t < cap - 1 ? t : cap - 1;
    for (size_t i = 0; i < copy; ++i) out[i] = trimmed[i];
    out[copy] = '\0';
  }
  return true;
}

// The draft is what the shared text field holds: 1..31 bytes of allowed characters, spaces included. The
// field refuses a character at the moment it is typed (like the composer), so the rule is one function.
inline bool nodeNameDraftPut(char c, size_t used, bool* ok) {
  if (ok != nullptr) *ok = false;
  if (!nodeNameCharAllowed(c)) return false;
  if (used >= kNodeNameMaxBytes) return false;
  if (ok != nullptr) *ok = true;
  return true;
}

// ---------------------------------------------------------------------------------- automatic advert
// General's "Automatic advert" row. Off is a real choice: serviceRequests() then schedules NO advert at
// all (today's 3-hour default is the default, not a hard-coded timer). The manual paths ('a' on the
// menu/Nodes, and "Advert now" on this page) do not read this value; they still obey the 5 s gate.
enum class AdvertInterval : uint8_t { Off = 0, H1, H3, H6, H12, Count };
constexpr int kAdvertIntervalCount = (int)AdvertInterval::Count;

constexpr const char* advertIntervalLabel(AdvertInterval v) {
  switch (v) {
    case AdvertInterval::Off: return "Off";
    case AdvertInterval::H1:  return "1 h";
    case AdvertInterval::H3:  return "3 h";
    case AdvertInterval::H6:  return "6 h";
    case AdvertInterval::H12: return "12 h";
    default:                  return "Off";
  }
}

constexpr uint32_t advertIntervalSeconds(AdvertInterval v) {
  switch (v) {
    case AdvertInterval::Off: return 0;
    case AdvertInterval::H1:  return 1u * 60u * 60u;
    case AdvertInterval::H3:  return 3u * 60u * 60u;
    case AdvertInterval::H6:  return 6u * 60u * 60u;
    case AdvertInterval::H12: return 12u * 60u * 60u;
    default:                  return 0;
  }
}

// S514 (Filip): "set the off as default for adverts". Without a stored choice there is no scheduled advert; the node
// is announced by the 'a' key or Settings > Advert now, or by choosing an interval in Settings (stored, wins).
constexpr AdvertInterval advertIntervalDefault() { return AdvertInterval::Off; }

// The stored value is seconds (NVS mcid/advint). Any value that is not one of the five choices is treated
// as the DEFAULT, which is Off since S514 (Filip): a corrupt value behaves like no choice at all.
constexpr AdvertInterval advertIntervalFromSeconds(uint32_t s) {
  switch (s) {
    case 0:      return AdvertInterval::Off;
    case 3600:   return AdvertInterval::H1;
    case 10800:  return AdvertInterval::H3;
    case 21600:  return AdvertInterval::H6;
    case 43200:  return AdvertInterval::H12;
    default:     return advertIntervalDefault();
  }
}

constexpr uint32_t kAdvertIntervalCorrupt = 0xFFFFFFFFu;
constexpr bool advertIntervalStoredValid(uint32_t s) {
  return s == 0 || s == 3600 || s == 10800 || s == 21600 || s == 43200;
}

// Enter: the next choice, wrapping 12 h -> Off -> 1 h.
constexpr AdvertInterval advertIntervalCycle(AdvertInterval v) {
  const int n = (int)v;
  if (n < 0 || n >= kAdvertIntervalCount) return AdvertInterval::Off;
  return (AdvertInterval)((n + 1) % kAdvertIntervalCount);
}

// May the SCHEDULE queue an advert now? Off (interval 0) is never due. S514 (Filip: "disable the auto-advert on
// start-up"): there is NO advert at boot any more; `elapsed_s` is counted from the last scheduled advert, or from
// boot when there has been none, so the first one goes out one full interval after the app starts. `ever` is kept
// for the callers' readability and no longer changes the answer. The 'a' key and Settings > Advert now are not
// the schedule and still send at once. The 5 s gate is core/advert_rule.h and still applies to both paths.
constexpr bool advertScheduleDue(uint32_t interval_s, uint32_t elapsed_s, bool ever) {
  (void)ever;
  if (interval_s == 0) return false;
  return elapsed_s >= interval_s;
}

// The image's version, shown in General > DEVICE. One constant: the next ticket bumps this line.
// v118 (DeepSeek, S529 round G, fix round): remembered repeater logins are keyed by the repeater's FULL
// 32-byte public key (new RPT2 record, NVS mcrp/k0..k3); the legacy RPT1 blobs are converted ONCE by a pure
// contact rule and never rewritten (rollback copy) - no name or hex-prefix lookup exists anywhere; Remove is
// refused on a cut region tree like Add/Move; the U2 dropped second line now runs its own re-read/save mark; a
// trailing '^' is part of a region name when the two lists say so and a provably complete 159-byte tree is no
// longer called cut; the parent picker clamps its focus; the dotted map leg is clipped exactly in step space to
// the map rect expanded by 2 px with a per-pixel guard and a phase advance of the leg's full step count;
// the Forget sheet and its notice name the same repeater.
constexpr const char* kAppVersion = "155";   // v155 (Claude, S555): smooth boot splash (own task, fixed 33 ms frame clock, pre-rendered background; round A), Settings row ids unique incl. NODES rows so rename / Advert / Even out volumes no longer open another row's dialog, diamond at the Settings root = top of the tab (round B), Message size Small / Medium / Large in OM Lite > CHAT (round D), all DeepSeek-built, reviewed by Claude. Was: v154 (Claude, S553): the Map 'p' pop-up fits its two rows and 'p' again closes it (rounds A + A2), and utilitarian Power up / Power down beeps replace Space Dawn / Space Dusk (round B), DeepSeek-built. Was: v153 (Claude, S552): Map 'p' first asks the position source, GPS or Pick on map (g = GPS, p = pick, Esc = no change); a pick from it also selects Picked (round Q, DeepSeek-built). Was: v152 (Claude, S552): goodbye sound Space Dusk + the sound-tail fix (round P, DeepSeek-built). Was: v151 (Claude, S552): rounds K (small fixes, Keys & shortcuts), L (header-only repaint, screen auto-off), M (Reset path, sending i/N, cooperative Stop/Start), DeepSeek-built, merged by Claude. Was: v150 (Claude, S552): Chat list number keys 1-8, R region picker + saved regions, Ctrl+Volume brightness (round H, DeepSeek-built). Was: v149 (Claude, S551): boot splash "deep space mesh" (D), falling-star map traces (E), clock HH:MM:SS + 60 s mem log (F), welcome sound "Space Dawn" (G), all DeepSeek-built. Was: v148 (Claude, S550): the status bar's new-nodes icon is now a TRIANGLE (the F2 Nodes key shape) instead of a map pin; the GPS satellite is followed by "<used>/<in view>" (Fix.sats / Fix.sats_view) in the bar's Hint face, lit with a fresh fix and dim otherwise, icon-only until data arrives, and repainted only when the number or lit state changes. v147 (DeepSeek, S550): the GPS UART pin table covers CATT and EXP (7 CATT + 6 EXP E8-E13); default RX/TX are the owner's new EXP wiring (pin 19/GPIO54 RX, pin 20/GPIO49 TX), the source row says "UART", and UART sends one CASIC PCAS06 query when the baud is known and logs whether a $GPTXT/$GNTXT answer arrived within 3 s. v146 (Claude, S535, Filip on the glass: "in settings - Map - My position, there is still no option for GPS!!!"): Settings row ids are unique across sections; MAP rows moved 20..23 -> 80..83 (they sat inside the SOUND event range 20..26, so Enter on "Position source" (23) took the sound path and never opened its picker) and map packs 40.. -> 90.. (40 was also "Wi-Fi at boot"); a gate guard refuses any duplicate. v145 v145 (Claude, S535): GPS satellites USED (GGA) and IN VIEW (GSV, per system, summed) are separate counts; v144 shared one, so the no-fix GGA "00" wiped the in-view number and Status read a bare "No fix". Status now "No fix, N sats in view" (0 included) / "3D fix, U used / V in view, HDOP h"; the minute summary logs both. v144 v144 (DeepSeek, S535 round V): an EXTERNAL GPS is a second My-position source — CATT UART1 (default RX CATT pin 5/GPIO15, TX pin 7/GPIO4, Auto baud) or USB host + CDC-ACM + CP210x/CH34x/FTDI VCP, Source Off by default and Off initialises nothing; MAP › Position source Picked (default)/GPS with a fresh <= 10 s fix and a picked fallback; every My-position display says "GPS N s"/"picked"/"waiting for GPS"; GPS RMC sets the clock (unset or > 2 s, once per 60 s, never below the advert floor); the status bar GPS cell is dim/lit. v143 (DeepSeek, S535 round U): the RADIO values are editable with staged gold values, one shared picker pop-up for bandwidth / spreading / coding / TX power / path hash, and one Apply / Discard pair (one NVS write set, one radio push); a typed frequency accepts 863-870 and 902-928 MHz with the 915 MHz warning. v142 (Claude, S535): every local FatFs FIL / FF_DIR is zero-initialised; the ESP-IDF FatFs (dynamic buffers) allocates a FIL buffer only when buf is NULL and f_close frees it, so v141's uninitialised stack FIL crashed at boot (assert in heap_caps_free, discoverPacks -> readSmallFile); a host-gate guard refuses an uninitialised FIL/FF_DIR. v141 (DeepSeek, S534 round T): the Map discovers up to 8 packs under /maps, one switch per pack, name-order tile fallback with bounds skips, per-pack caches, the pack's own attribution, and a start at the first ON pack's bounds instead of a Ljubljana fallback; the owner's slo/slo16/slo17 card draws exactly as before. Round T2 (S535): a long attribution is cut at a whole UTF-8 code point and ends with "…" on both the manifest and attribution.txt paths, the OFF list is separated by '/' so a pack folder with a comma survives, the tile-bounds check uses the asked zoom (not the served one), a failed switch says busy (map still loading) vs storage, and the pack start keeps the user's Start zoom (only the centre moves). v140 (DeepSeek, S534 round S): MeshCore's 27-region preset list, the plan / TX power / path hash as real NVS settings (mcrad), and a POSIX time-zone picker. An existing device keeps EXACTLY today's radio (869.618 / 62.5 / SF8 / CR8 / 0x12 / 32 / 22 dBm), 2-byte path hash and CET, with no prompt (migration host-tested); a fresh device picks a preset before the radio starts. Round S3 (S534): MeshCore's preamble/LDRO now follow each plan, DM timeouts use the current plan's airtime, and the first-start picker can exit to the launcher. v139 (DeepSeek, S533 round R, Filip: "MSGs have a length limit!"): long chat/DM messages split into up to 6 numbered parts with full OverMesh's own algorithm (golden-vectored), sent 1.8 s apart by a one-at-a-time outbox; the composer holds 1024 bytes, shows OM's byte counter and keeps the caret visible anywhere. v138 (Claude, S531, Filip: "go"): the Map fills the void colour only where no tile lands (missing tiles, strips outside the grid), not the whole area under the tiles; no second panel fill (drawPanel paints it); whole-level tiles stop at the panel edge. v137 (DeepSeek, S531, Filip: "good, go on with those"): Ctrl +/- on the Map is a HALF zoom step (z9..z17 plus 9.5..16.5, drawn from the z+1 tiles at 1/sqrt2), plain +/- keeps whole levels, the chip and view log print z14.5, and Last position stores a half step as the whole level below. v136 (Claude, S531, Filip: "go on with those"): fillRect writes 32-bit words (every page), and the Map no longer clears the whole frame first (only the status and hint strips; the map area is filled once, then the tiles). v135 (Claude, S531, Filip: "lets go"): diagnostic only, no pixel changes: a third 5 s line "map split" (clear+bar, fills, tiles, lock, overlay, panel, log, rest) while the Map is drawn. v134 (Claude, S531, Filip): the Chat key inside a chat goes one level per press (selection box / menu / Info -> the text line, then the chat list with that chat selected, then the top), and the full-frame clear writes 32-bit words (v133 measured it at 18.3 ms per frame). v133 (Claude, S531, Filip: "go for the speed build"): diagnostic only, no pixel changes: a second 5 s line "frame split" (present = wait + rotate + swap, the full clear, compose per page). v132 (Claude, S531, Filip): the RPTR list no longer freezes the screen task (v130 P4 left the rptrlink mutex held after every list key; the next lock() deadlocked), and 'a' (all packets) works with the Map HEARD list focused (+ an `a all` chip on that bar). v131 (Claude, S530, Filip): a page key (the six symbol keys) is never claimed inside an open chat, so the Chat key closes the chat from the selection box, the message menu or Info too, not only from the text line. v130 (DeepSeek, S530 round P): the scan fixes — a load-time glyph-offset table (binary search + one read), O(L) chat wrap with a per-message cache, a one-pass clip, RPTR focus resolved by the full key (never an index into another order), one-pass unread/DM summaries with a serial-keyed cache, a bitmap frozen order with one Nodes filter pass, radio.bin written by a persist task (duration logged, main task never waits), coalesced seen points (leave/goodbye/30 s), key and map logs only while a USB host is attached (map frame every 50th), and a 2 s poll that repaints only when the clock, battery, status or icons changed. v129 (DeepSeek, S530 round O): one input drain per frame (cap 32, queue order kept) so fast key bursts no longer queue behind a 40-60 ms frame; the DSI panel gets TWO frame buffers and present() rotates into the one off the panel, then swaps at frame end (tear-free scrolling), with the P4 PPA rotate tried first and a 16x16 tiled CPU transpose as the always-available fallback; a 5 s frame-cost summary (frames, compose/present avg+max, input handled/coalesced) on every page; and the Map HEARD tab gets a real "nothing selected" state again (Up from the top row clears the box and the path, Down from nothing picks the newest). v128 (DeepSeek, S529 round N): the Map's Start position gains "My position" as the THIRD choice and the NEW DEFAULT — the first draw centres on My position at the Start zoom (Ljubljana while none is set), with Last position and Ljubljana unchanged; the migration is presence-aware (no `mapstart` key -> My position, a stored 0 stays an explicit Ljubljana, 1/2 kept as stored). `c`/`C` on the Map centres on My position and turns FOLLOW on: a changed position re-centres at the current zoom (clamped, local only, never on the air), panning turns FOLLOW off, +/- keeps it and zooms about My position, clearing the position turns it off, and the RAM-only flag survives a page leave. Hint bar gains `c centre` (reads `c follow` in gold as an ON chip): the panel-open row is now 9 chips and still fits (measured 742 of 774 px on sans_hint11). v127 (Claude, S529, Filip): the RPTR key on the RPTR list resets it to the top like a page entry (drops the key-follow + the scroll); Super nav key 14 confirmed on the device. v126 v126 (DeepSeek, S529 rounds M+M4): Super opens the emoji picker in EVERY text field that can hold one — the chat/DM composer, our own node name, both channel-name pages, RPTR Name and Owner info, and the Nodes search — inserting at the caret through the one field decision (core/emoji_picker.h::fieldTakesEmoji) and the field's real byte cap (a 4-byte emoji that does not fit is refused WHOLE; MeshCore names are UTF-8). Passwords, numeric rows, Position, region names, tags and keys show "This field takes no emoji" for 2.5 s. The RPTR list starts at row 0 on every page entry (Map › Manage keeps its named row; a logged-in session survives), its ONE display order is newest heard first with a "time ago" on every row and a SEPARATE eviction priority that still protects favourites, and the Tanmatsu-logo Super key (provisional nav key 14) opens the L2's emoji picker. v125 (Claude + DeepSeek, S529 rounds K+L): Enter on an unread RPTR settings row reads that row first and replays the same Enter action on its answer; `r` on a row reads just that row (info page: status only), `a` reads all 23; a login reads only name/lat/lon/repeat/tx/radio (6 lines) and each of its 7 requests retries once, manual requests never. v124 (Claude, S529, Filip): region menu "Move under…" is "Move to…" (and the Move confirm says "to #a"). v123 v123 (Claude, S529): the status "waiting more" log line prints (it compared a phase with itself); the status re-ask stays manual (Filip: "keep it manual"). v122 v122 (DeepSeek, S529 round J): a status request gets a late window (one more 8000 ms deadline), so Argus's slow status answer is still shown instead of "No status yet"; the info page's hint bar names Down -> settings. v121 (Claude, S529 sweep 4): Forget all passwords works with fewer than four saved logins (an empty slot is already forgotten), Esc clears the login password buffer, the x/x^ home-badge guess is documented as a guess. v120 v120 (DeepSeek, S529 round I): the RPTR login and the Admin password are drawn in clear while typing (never logged), 'r' opens a Saved login sheet with the name and saved password plus Close/Forget (Close focused; the buffer is memset on close), and the battery's + terminal is a 2x5 kDim nub outside the right wall. v119 (DeepSeek, S529 round H): legacy logins link by the contact's name OR its OWN 3-byte hex (exactly one, refusal veto); a reused legacy slot releases its lcv bit in the same meta write; x/x^ tree lines are read from the tree's own lines; forget locks the table and checks NVS. v118 (Claude, S529): saved logins keyed by the full public key. v117 (DeepSeek, S528 round F, bug-fix round): the region tree parser refuses > 33 nodes before writing (the 53-node answer was an out-of-bounds write), treats '^' as home only at the end of a name and Add refuses '^', uses BufStream's real cut test (159 chars) and keeps the lists' rows when only the tree was cut; one remembered-login lookup tries the name then the 3-byte hex prefix; the parent picker is a 10-row viewport; Remove-confirm effects and long row labels are no longer cut; the dotted map leg is clipped to the map first. v116 Claude review: Add and Move are refused while the region list may be cut (a hidden name would be moved, a hidden descendant would loop). v116 (DeepSeek, S528 rE): the RPTR REGIONS section becomes a full editor: the `region` tree supplies depth/home/parent, Enter on a named region opens Flood/Move/Make home/Remove, Add region sends `region put #name`, and a denied region moved with flood reset gets one automatic `region denyf`; `region load`/`region def` can never be built. v115 (Claude, S528 review): the Default-region picker box is 14 px taller so its hint line no longer overlaps the "<null>" row. v114 v114 (DeepSeek, S528 rD): Mention sound event (L2 default Chime Bright, id 69) chosen for an incoming channel/DM that mentions us; sound settings blob v2 with a v1 migration that keeps every saved choice; "Even out volumes" (default On, v2-stored) lifts quiet rendered sounds toward -11 dBFS at runtime, max +8 dB, peak <= 28000, Battery Low and Soft Tick exempt. v113 (DeepSeek, S528 rC): the RPTR logged-in SETTINGS view gains a REGIONS section (Default region, one flood on/off row per answered region, Save regions), read by Enter on the heading or by r, one line at a time with the existing read-back. v112 (Claude, S528): ONE remembered-login name (rptrRememberName: the name, or the 3-byte hex prefix for a nameless repeater) for RPTR Enter, RPTR r (forget) and the Map's Manage, so Manage pre-fills a nameless repeater's password too. v111 v111 (Claude, S528, Filip option a): a selected HEARD row bridges unpositioned hops with the dotted 1 px line (the known part stays solid), one host-tested leg rule. v110 (Claude, S528): a 0 dBm packet signal is EMPTY everywhere (no words, no "dBm"; list sheets drop the Signal row, inline lines drop the segment), and a DIRECT (0-hop) HEARD row draws its sender -> me line when selected (the resolver refused 0 hops, so it drew nothing). v109 Claude review: a login reads 2a + radio only (8 lines), `r` reads all 23, unread 2b rows say "r reads". S527 v109 (DeepSeek rB): RPTR part 2b rows (RADIO read-only; timing/routing; path.hash.mode behind a confirm; radio tuning) on the SAME one-line/read-back machinery, the read ladder now 23 lines; a 0 dBm packet signal reads "no reading" everywhere (one shared helper); read answers log "(read)". v108 (Claude, on Filip's v107 test): NODES also fills from channel senders (unique name) and flood-path repeaters (unique hash), traces ON at start, smaller message pop-up (400 px, Row head) and notice (Row face, 36 px). v107: S527 v107 (DeepSeek rA): the Map's D panel has HEARD and NODES tabs; NODES is every contact heard from the air this boot (RAM-only boot_heard_ms, newest first, no-position rows included), follows its row by key, centres+rings a positioned node, and Enter opens Ping (status request without a login, separate slot) and Manage (RPTR with that repeater focused). v106 (DeepSeek rG; Claude review: contact evictions logged, caret = the font line height): RPTR contacts compete for the 64 rows (favourites, then newest heard; a scan answer is never evicted), refusals log once per contact plus one summary, the header says "64 of 82 repeaters"; ONE UTF-8 cursor model for every text field (arrows/Home/End/Backspace, visible caret, scrolling) built over the shared core/text_edit.h; `clock sync` already done reads "clock already set" instead of a red error. v105 (Claude): RPTR status view, Up from the first settings row returns to the info page ("↑ info" on the SETTINGS line). v104 (Claude): RPTR: the automatic lines (clock sync, reads) wait for the login's status answer (the first line after a login was lost on Argus twice), `password <old> <new>` fallback when the repeater asks for it (rc-collector fork), an empty owner info clears the field. v103 (Claude): RPTR logged-in view full screen (no list; the head names the repeater), SETTINGS row text centred in its focus band (was drawn above it). v102 (DeepSeek rE): RPTR list holds 64 rows, a scan answer always gets one (evicting the lowest contact-only row, with a WARN), the header counts repeaters/answered (the SCAN chip is gone), 'r' forgets one remembered login through the shared sheet, SETTINGS › Admin password (the "password <pw>" line, success "password changed", the echo never logged), and the charging bar is a gold bolt left of a gold percentage. v101 (DeepSeek rC): the status bar's "w" is a DRAWN Wi-Fi icon fed by a real esp_wifi_sta_get_ap_info probe (no placeholder; no icon when the stack is not started), "@"/"o" gone, battery shows its % (red under 15 %); ADVERT › Share my position (mcid/advpos, default OFF) puts My position in every advert, the 'a' key opens the shared 3-button sheet Cancel/Local/Flood (opens on Local) on the zero-hop wire form (0x12, path_len 0), and the MeshCore advert app_data now carries ADV_LATLON (int32 LE microdegrees). v100 (Claude): HEARD marks DIR / 3H / 3/4H / \u00d73 (no "!"), a legend line under the rows, "4, 3 on the map" in the details. v99: S526 v99 (Claude): the new-message pop-up and the one notice drawn in the upper left (were centred, hid the map). v98: S526 v98 (Claude): the brightness PWM floor is 10 % (v97 started at 2 %: black on the glass); table 10/11/13/14/16/17/19/20/25/100. v97: S526 v97 (DeepSeek rB): ONE Map pick mode behind two doors (Settings › MAP › My position "Pick on map" and Map 'p'; fixed crosshair, arrows/+-/Enter/Esc, Settings returns to the same row), a 10-step user -> PWM curve table (2/3/5/7/9/12/15/19/25/100) with the Settings row showing the real PWM, the power-off sheet frame held 3 s with a measured hold log and the real pre-rendered peak, confirm sheets where only the FOCUSED button is lit, "Reboot to launcher?" wording, and a "DON'T PANIC" start screen with real start-up steps. v96: S526 v96 (DeepSeek rA): the Map page + hint bar: live traces end at My position (no default me), the HEARD panel opens with nothing selected and Esc steps one level, bold lines are 2 px at every angle, live traces are a dotted route + a solid travelled trail at 550 ms/hop, colours by MeshCore payload type (OM's table), L toggles NVS-remembered name labels, Shift/Ctrl pan (256/8 px), ON chips in the hint bar. v95: S525 v95 (DeepSeek r7): a MeshCore room server's SIGNED_PLAIN DM is decoded at plain[9] (author prefix plain[5..8]), shown "Name: text" in the room's thread, and ACKed with the 4-byte hash over the plaintext + OUR key (BaseChatMesh.cpp:290-305). v94: Settings › General › Screen brightness (10..100 %, default 100, applied at once, one coalesced NVS byte mcset/bright, restored after a screen-off). v93: OUR own receive SNR shown as signal dBm

}  // namespace tm
