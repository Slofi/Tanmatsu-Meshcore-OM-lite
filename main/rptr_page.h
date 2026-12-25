// SPDX-License-Identifier: MIT
// RPTR part 1's page (S514/EST-453): the found list, the login sub-page and the STATUS view.
//
// The decisions (what is found, whether a login is still waiting, every unit) are in core/rptr_model.* and the
// packets are in core/rptr_wire.*; the radio and NVS are in main/rptr_link.*. This file only paints the view it
// is given. Nothing here reads NVS, the radio or the clock by itself. S529 I1/I2: the login field and the Saved
// login sheet draw passwords in clear for the user of this personal device; neither path logs one.
#pragma once

#include <stdint.h>

#include "emoji_picker.h"   // S529 M4: the Super key's picker over the RPTR text rows
#include "font.h"
#include "rptr_model.h"
#include "rptr_ping.h"      // S556 B-I2: the shared repeater Ping result sheet
#include "screen.h"

namespace om {
namespace ui {

enum class RptrMode : uint8_t { List = 0, Login, Status };

constexpr int kRptrRowH = 58;

struct RptrView {
    // chrome
    const char* clock = "--:--:--";
    int         battery_pct = -1;
    bool        charging = false;

    RptrMode mode = RptrMode::List;

    // List (List and Login modes): the found rows, and which one owns the focus.
    const rptr::FoundList* found = nullptr;
    int                    focus = 0;
    bool                   scanning = false;
    int                    found_total = 0;   // S526 rG: repeater contacts + answers not in contacts
    // S529 M2: the ONE now the rows are aged against. `now_epoch` is 0/implausible when the device clock is
    // unset; the pure model then treats a contact heardAt as "never heard" rather than subtracting 1970.
    uint32_t               now_epoch = 0;
    uint32_t               now_ms = 0;
    // S556 B-I2: the shared repeater Ping sheet, drawn over the scan list while open. `ping_scroll` is
    // its first visible row and `ping_total` the full row count (same sheet as the Nodes/Map Ping).
    const rptr::PingResult* ping = nullptr;
    int  ping_scroll     = 0;
    int  ping_total      = 0;
    bool ping_scrollable = false;
    // S556 F5: the Ping sheet's Password entry over the sheet (same field look as the login sub-page).
    bool        ping_pw_edit = false;
    const char* ping_pw_text = "";
    size_t      ping_pw_len = 0;
    size_t      ping_pw_cursor = 0;
    bool        ping_pw_remember = true;

    // Login sub-page.
    const char*  target = "";          // the repeater's name (or its key prefix)
    const char*  password_text = "";   // S529 I1: the typed text, drawn in clear (never logged)
    size_t       password_len = 0;
    size_t       password_cursor = 0;   // S526 rG: caret byte index into password_text
    rptr::LoginState login_state = rptr::LoginState::Idle;
    bool         remember = true;      // the Settings switch, shown as a hint only
    const char*  note = "";            // one honest line: "sending...", "no answer", "remembered"

    // Status view.
    const rptr::Status* status = nullptr;
    bool         status_pending = false;
    uint32_t     status_age_s = 0;

    // EST-470: the SETTINGS section under the stats (part 2a's safe settings). Every VALUE here came from the
    // repeater's own answer; a row that has not been read yet draws "…", never a placeholder.
    const rptr::Settings* set = nullptr;
    int          set_focus = -1;        // -1 = not focused yet: the pane opens on the stats
    bool         set_pending = false;   // one CLI line is waiting for its answer
    const char*  set_answer = "";       // the repeater's last words ("OK", its error text, "no answer")
    bool         set_answer_bad = false;
    bool         set_reading_all = false;   // S527 v109: an `a` pass is running (unread 2b rows keep "…")
    int          set_reading_row = -1;      // S529 round K: the ONE row a one-row read is filling ("reading…")
    // The shared text field, open on a text row. `set_edit_text` is the DRAFT: the row behind keeps the value the
    // repeater answered until Apply, exactly as EST-422 requires.
    bool         set_edit = false;
    const char*  set_edit_label = "";
    const char*  set_edit_text = "";
    size_t       set_edit_len = 0;
    size_t       set_edit_cursor = 0;   // S526 rG: caret position in the draft (UTF-8 safe)
    int          set_tx_draft = 0;      // the +/- draft on the TX power row
    // S528 v113: the Default region picker, drawn over the status pane. The choices come from
    // `set->regions` (the names the repeater answered) plus one "<null> (no default)" row; never free text.
    bool         region_pick = false;
    int          region_pick_focus = 0;
    // S528 v116: round E's action sheet and the two new sheets. All were built from the parsed tree;
    // `region_parent_exclude` is the moved region (its subtree is skipped, F3).
    bool         region_menu = false;
    int          region_menu_focus = 0;
    const char*  region_menu_name = "";
    bool         region_parent_pick = false;
    int          region_parent_pick_focus = 0;
    bool         region_parent_move = false;      // title: "Move to…" (true) or "Add under…"
    const char*  region_parent_exclude = "";
    bool         region_name_edit = false;
    const char*  region_name_text = "";
    size_t       region_name_cursor = 0;

    // S529 M4: the Super key's picker, when it is open on a text row. `set_edit_emoji` is the ONE field
    // decision's answer for the row being edited (true only for Name and Owner info), so the hint bar can show
    // "Super emoji" only where it works.
    const emoji::Picker* picker = nullptr;
    bool                 set_edit_emoji = false;
};

void drawRptr(Screen& s, const RptrView& v);

// S556 F5: the Ping sheet's Password field, in the SAME look as the RPTR login field (clear text, caret,
// kPasswordMax counter, never logged). Shared by the Map, Nodes and RPTR Ping sheets.
void drawPingPasswordEntry(Screen& s, const char* title, const char* text, size_t len, size_t cursor,
                           bool remember_on);

// S529 M1: entering the RPTR page starts the LIST at row 0, so the page-local scroll that follows the focus
// must start there too. main.cpp calls this on a page ENTRY (never on a redraw or a Map › Manage landing).
void rptrListResetScroll();

}  // namespace ui
}  // namespace om
