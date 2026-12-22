// SPDX-License-Identifier: MIT
// Settings (EST-445, per-app tabs in S514/EST-448): the drawing. The DECISIONS are in core/settings.h
// (host-tested); this file only paints the frame it describes: status bar, page head, the owner tabs, the
// sections the current tab returned, the gold focus ring, the scroll thumb, the one-line no-settings state,
// the Name sub-page and the ONE shared confirm sheet.
//
// A view carries only what the panel needs. Each tab's sections come from its owner (the core for General,
// Module::settings for an app); a row's value comes from its getter, called here on every draw, so nothing
// on the panel is a stale copy. Nothing here reads NVS, the radio or the clock by itself.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "emoji_picker.h"   // S529 M4: the picker's state and the one field decision
#include "font.h"
#include "screen.h"
#include "settings.h"
#include "tm_theme.h"

namespace om {
namespace ui {

// Frame metrics, mirrored by tools/preview_tanmatsu.py.
constexpr int kSetTabH   = 30;   // the L2's tab row, at 800 px
constexpr int kSetBodyTop = kTmStatusH + kTmHeadH + kSetTabH;   // 26 + 44 + 30 = 100
constexpr int kSetBodyH   = kTmH - kTmHintH - kSetBodyTop;      // 480 - 24 - 100 = 356

// S514/EST-451: a LIST sub-page has no tab row. Its body starts one pixel below the page head's line and
// runs to the hint bar; BOTH the renderer and the key arithmetic use these, so the scroll's window and the
// drawn window can never differ by a pixel again (the picker used to pass the TAB body + tab row = 386).
constexpr int kSetSubBodyTop = tm::settingsListBodyTop(kTmStatusH, kTmHeadH);           // 71
constexpr int kSetSubBodyH   = tm::settingsListBodyHeight(kTmH, kTmHintH, kTmStatusH, kTmHeadH);  // 385

struct SettingsView {
  // Chrome (the caller fills these from the app's one sources).
  // S551-F: "HH:MM:SS" or "--:--:--", 9 bytes incl. NUL; 12 leaves room.
  char clock[12] = "--:--:--";
  int  battery_pct = -1;
  bool charging = false;

  // The owner tabs, exactly as core/settings.h derived them from the registry.
  const tm::SettingsTabDef* tabs = nullptr;
  int tab_count = 0;
  int tab = tm::kSettingsGeneralTab;

  // The current tab's sections. `sections == nullptr` or `section_count == 0` is the honest one-line
  // state: "Settings come with the app" (a module with no settings data yet).
  const tm::SettingsSection* sections = nullptr;
  int section_count = 0;

  // The getter needs the core, and only the core: the panel never reaches a store by itself.
  tm::Core* core = nullptr;
  bool tab_running = false;

  // S514/EST-451: the Volume row is focused, so the hint bar carries the '+' / '-' keys. The shell sets
  // this from the focused row's id; the panel only chooses the hints.
  bool volume_row = false;
  // S552 K3: Screen brightness and TX power are stepper rows too (Left/Right and +/- change them).
  bool stepper_row = false;
  // S552 K3: the shared radio/GPS picker pop-up owns the keys while it is up, so the bar names its keys.
  bool radio_picker_open = false;
  // S552 K8: the Keys & shortcuts list is informational; its rows have no Enter action.
  bool info_list = false;

  // S534 round S: the FIRST-START preset picker. It is a whole screen of its own (no tabs), with this title
  // and this one line above the 27-row list. Esc is not offered as a way out; the shell owns that rule.
  bool        full_picker = false;
  const char* picker_title = "Choose your radio preset";
  const char* picker_line = nullptr;

  int focus = -1;    // flat element index (section header or row), as core/settings.h numbers them
  int scroll = 0;    // px

  // The Name sub-page: no tab row; the page head names it and the body is the shared text field.
  bool sub_page = false;
  const char* sub_title = "Name";
  const char* draft = "";
  size_t draft_len = 0;
  size_t draft_cursor = 0;   // S526 rG: caret byte index into draft
  // S529 M4: the Super key's picker, when it is open on THIS text page, and the one field decision's answer
  // for the hint bar ("Super emoji" is drawn only where fieldTakesEmoji() said yes). main.cpp owns both.
  const emoji::Picker* picker = nullptr;
  bool sub_emoji = false;
  // The shared text field's own rules, per page (S514/EST-446): what may be typed, and the counter's
  // maximum. Defaults keep EST-445's node-name editor exactly as it was.
  const char* sub_hint = "Allowed: letters, digits, space; no [ ] \\ : , ? *";
  size_t      sub_max  = tm::kNodeNameMaxBytes;
  // S535 U: an extra warning line under the hint, in the accent colour (the 915 MHz band warning on the
  // Frequency field). nullptr/empty = no line, so every other text page draws exactly as before.
  const char* sub_warning = nullptr;

  // The ONE shared confirm sheet (EST-422): the row behind it still shows the OLD value until Apply.
  bool confirm = false;
  const char* confirm_title = "";
  const char* confirm_text = "";
  const char* confirm_apply = "Apply";
  bool confirm_danger = false;
  // S515/EST-467: the sheet opens with Cancel focused; Left/Right move it. The drawer shows where the focus is.
  bool confirm_cancel = true;
  // S529 I2: the left button's label. nullptr keeps the old "Cancel" everywhere; the Saved login sheet says
  // "Close" because it neither asks a question nor changes anything unless the right button is chosen.
  const char* confirm_cancel_label = nullptr;
  // S525: an OPTIONAL third button, used ONLY by the Launcher's "Reboot to launcher?" sheet. nullptr is the old
  // two-button sheet, drawn exactly as before (no other sheet passes this). When set, the row is
  // Cancel (left), this button (middle), Apply (right), and `confirm_pick` says which is focused:
  // kConfirmPickCancel / kConfirmPickAlt / kConfirmPickApply.
  const char* confirm_alt  = nullptr;
  uint8_t     confirm_pick = 2;   // kConfirmPickApply: Enter's default is the sheet's main action
};

// S525: the three-button sheet's focus indices (only read when confirm_alt != nullptr).
enum ConfirmPick : uint8_t { kConfirmPickCancel = 0, kConfirmPickAlt = 1, kConfirmPickApply = 2 };

// S535 round U: ONE small picker pop-up shared by Bandwidth, Spreading, Coding, TX power and Path
// hash. The shell owns the state; this only paints the list, its current row and the focused row.
struct RadioPickerItem {
  const char* label = "";
  const char* hint = "";
  bool        current = false;
  // S553-A2: optional text whose width sizes the fitted panel while `hint` is still the DRAWN text. The
  // Map sets this to the widest possible GPS status so live GPS changes never resize the open pop-up.
  const char* measure_hint = nullptr;
};
struct RadioPickerView {
  const char* title = "";
  const RadioPickerItem* items = nullptr;
  int count = 0;
  int focus = 0;
  int scroll = 0;
  // S553-A: false = the fixed Settings box (x 96..W-96, y 92..388), exactly as before. true = size the panel
  // to the rows (title bar + rows + inner padding), centred in the area above the hint bar, using the real
  // text widths; the Map's two-row Position source pop-up sets it.
  bool fit = false;
};

// Draws a whole Settings frame into `s` (does not present it).
void drawSettings(Screen& s, const SettingsView& v);

// The picker pop-up over the Settings frame (scrim + panel). Does not draw a hint bar.
void drawRadioPicker(Screen& s, const RadioPickerView& v);

// The shared sheet over the current frame. Public because the Name page raises it and the frame must be
// drawn first (the row keeps its old value behind it).
void drawConfirmSheet(Screen& s, const SettingsView& v);

}  // namespace ui
}  // namespace om
