// SPDX-License-Identifier: MIT
#include "rptr_page.h"

#include <stdio.h>
#include <string.h>

#include "chat_meta.h"   // S527 rB: signalReadingText, the ONE packet-signal label
#include "chat_page.h"   // S556 B-I2: drawChatSheet / SheetLine, the app's ONE sheet look
#include "chrome.h"
#include "emoji_sheet.h" // S529 M4: the picker over the Name/Owner field
#include "launcher_page.h"
#include "nodes_page.h"   // drawTextClipped: one clipping rule with Nodes/Chat
#include "pages.h"
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"

namespace om {
namespace ui {
namespace {

// S556 B-I2: the visible Ping sheet rows, copied out of the shared PingResult one at a time (the page's
// main-task stack never holds the whole result). File-scope, like the Nodes page's sheet buffers.
RxSheetLine g_rptr_ping_rows[kRxSheetMaxRows];
SheetLine   g_rptr_ping_lines[kRxSheetMaxRows];

const char* modeRight(const RptrView& v, char* buf, size_t cap) {
    if (v.mode == RptrMode::Status) {
        // S526 (Claude): the status view is full screen without the list, so the head names the repeater.
        snprintf(buf, cap, "%s · status%s", v.target != nullptr && v.target[0] ? v.target : "repeater",
                 v.status_pending ? " · waiting" : "");
        return buf;
    }
    if (v.mode == RptrMode::Login) {
        snprintf(buf, cap, "login · %s", rptr::loginStateText(v.login_state));
        return buf;
    }
    if (v.found == nullptr) return "manual scan";
    char state[32];
    v.found->stateText(state, sizeof(state));
    snprintf(buf, cap, "manual scan · %s", state);
    return buf;
}

void hexPrefix(char* out, size_t cap, const uint8_t* key) {
    snprintf(out, cap, "%02x%02x%02x", key[0], key[1], key[2]);
}

// S514 (Claude; Filip: "RPTRs list doesn't scroll"): the list always drew from row 0 and stopped at the bottom edge,
// so a focused repeater below it was off screen. The first visible row now follows the focus the way the sound
// picker does (EST-451): the gold frame stops at the last visible row and the list moves under it, and the same at
// the top. Page-local state: the RPTR list is drawn by the main task only.
int s_rptr_first = 0;

void drawFoundRows(Screen& s, const RptrView& v, int x0, int x1, int top) {
    const int row_right = x1 - kTmRingInset;
    const int count     = v.found != nullptr ? v.found->count : 0;
    int       visible   = (kTmH - kTmHintH - top) / kRptrRowH;
    if (visible < 1) visible = 1;
    if (v.focus < s_rptr_first) s_rptr_first = v.focus;
    if (v.focus >= s_rptr_first + visible) s_rptr_first = v.focus - visible + 1;
    if (s_rptr_first > count - visible) s_rptr_first = count - visible;
    if (s_rptr_first < 0) s_rptr_first = 0;
    for (int i = s_rptr_first; v.found != nullptr && i < count; ++i) {
        const rptr::Found& f = v.found->rows[i];
        const int y0 = top + (i - s_rptr_first) * kRptrRowH;
        const int y1 = y0 + kRptrRowH;
        if (y1 > kTmH - kTmHintH) break;
        const bool focused = (i == v.focus && v.mode == RptrMode::List);
        if (focused) {
            s.fillRect(x0 - 8, y0, row_right - (x0 - 8), kRptrRowH, kSelBg);
            s.frame(x0 - 8, y0, row_right - (x0 - 8), kRptrRowH, 2, kAcc);
        } else {
            s.hline(x0, row_right, y1, kRowLine);
        }
        s.disc(x0 + 5, y0 + kRptrRowH / 2, 4, kGreen);
        char name[40];
        if (f.name[0] != '\0')
            snprintf(name, sizeof(name), "%s", f.name);
        else
            hexPrefix(name, sizeof(name), f.prefix);
        char meta[80];
        // S525: OUR reading of the answer, through the ONE label. S528: an empty reading drops its segment.
        // S529 M2: every row shows when it was last heard, using the app's ONE ago formatter ("never" if not).
        char signal[24];
        char ago[20];
        rptr::heardAgoText(f, v.now_epoch, v.now_ms, ago, sizeof(ago));
        mc::signalReadingText(signal, sizeof(signal), f.hasSignal ? (int)f.signalDbm : 0);
        if (signal[0] != '\0')
            snprintf(meta, sizeof(meta), "%s · %s · %s · %u B key", f.hops == 0 ? "direct" : "path", ago,
                     signal, (unsigned)f.keyLen);
        else
            snprintf(meta, sizeof(meta), "%s · %s · %u B key", f.hops == 0 ? "direct" : "path", ago,
                     (unsigned)f.keyLen);
        drawTextClipped(s, Face::Row, x0 + 24, y0 + 22, row_right - x0 - 32, name,
                        focused ? kAccInk : kInk);
        drawTextClipped(s, Face::Meta, x0 + 24, y0 + 42, row_right - x0 - 32, meta, kDimmer);
        if (f.inContacts) {
            // A tiny "in contacts" mark, drawn as text: the faces carry no check glyph.
            drawText(s, Face::Hint, row_right - 44, y0 + 20, "saved", kAcc);
        }
    }
    // S514 (Claude; Filip: "add a slider (indicator) to the RPTR list, which is longer than the screen"): the
    // Nodes list's own scroll bar, same place, width and colours (nodes_page.cpp), so the two lists read alike.
    if (count > visible) {
        const int track_top = top, track_bot = kTmH - kTmHintH - 8;
        const int track_h   = track_bot - track_top;
        const int thumb_h   = track_h * visible / count;
        const int max_first = count - visible;
        const int thumb_y   = track_top + (max_first > 0 ? (track_h - thumb_h) * s_rptr_first / max_first : 0);
        s.fillRect(x1 - 6, track_top, 3, track_h, kPanel);
        s.fillRect(x1 - 6, thumb_y, 3, thumb_h < kTmScrollMin ? kTmScrollMin : thumb_h, kAcc);
    }
}

void drawListDetail(Screen& s, const RptrView& v, int x, int rw, int top) {
    int y = top + 16;
    drawText(s, Face::Title, x, y + 24, "Repeaters", kInk);
    y += 44;
    drawTextClipped(s, Face::Meta, x, y, rw,
                    "Scan asks every repeater in range (zero hop). Enter opens the login; a remembered "
                    "password is filled in for you.",
                    kDim);
    y += 26;
    if (v.found != nullptr && v.focus >= 0 && v.focus < v.found->count) {
        const rptr::Found& f = v.found->rows[v.focus];
        char line[80];
        s.hline(x, x + rw, y, kLine);
        y += 22;
        char name[40];
        if (f.name[0] != '\0')
            snprintf(name, sizeof(name), "%s", f.name);
        else
            hexPrefix(name, sizeof(name), f.prefix);
        drawText(s, Face::Row, x, y + 14, name, kInk);
        y += 34;
        snprintf(line, sizeof(line), "Key     %02x %02x %02x … %02x", f.prefix[0], f.prefix[1],
                 f.prefix[2], f.keyLen >= 32 ? f.key[31] : f.prefix[5]);
        drawText(s, Face::Kv, x, y, line, kDim);
        y += 20;
        // S525: "out" is OUR reading of the answer (dBm); "in" is the SNR the repeater measured for us (a real
        // SNR reported inside its payload), so the two units are labelled separately and never mixed.
        char snrIn[24] = "n/a", sigOut[24];
        if (f.hasSnrIn) rptr::snrText(snrIn, sizeof(snrIn), f.snrIn4);
        mc::signalReadingText(sigOut, sizeof(sigOut), f.hasSignal ? (int)f.signalDbm : 0);
        // S528: an empty "out" (no reading) is left out, the repeater's own "in" stays.
        if (sigOut[0] != '\0') snprintf(line, sizeof(line), "SIGNAL  out %s · in %s", sigOut, snrIn);
        else snprintf(line, sizeof(line), "SIGNAL  in %s", snrIn);
        drawText(s, Face::Kv, x, y, line, kDim);
        y += 20;
        snprintf(line, sizeof(line), "Hops    %u · %s", (unsigned)f.hops,
                 f.inContacts ? "in contacts" : "answered the scan");
        drawText(s, Face::Kv, x, y, line, kDim);
        y += 30;
        // S556 B-I2: Ping starts from this list only when the row carries the repeater's full 32-byte key.
        drawText(s, Face::Hint, x, y,
                 f.keyLen >= rptr::kPubKeyBytes ? "Enter = log in · p = Ping" : "Enter = log in · p needs full key",
                 kAcc);
    } else {
        drawText(s, Face::Body, x, y + 8,
                 v.found != nullptr && v.found->listening ? "Listening…" : "Press s to scan.", kDim);
    }
}

void drawLoginDetail(Screen& s, const RptrView& v, int x, int rw, int top) {
    int y = top + 16;
    drawText(s, Face::Title, x, y + 24, v.target != nullptr ? v.target : "Repeater", kInk);
    y += 44;
    drawText(s, Face::Meta, x, y, "Password (never logged)", kDim);
    y += 14;
    const int field_h = 52;
    s.fillRect(x, y, rw, field_h, kFieldBg);
    s.frame(x, y, rw, field_h, 2, kAcc);
    const char* typed = v.password_text != nullptr ? v.password_text : "";
    if (typed[0] == '\0')
        drawText(s, Face::Meta, x + 14, textBaseline(s, Face::Meta, y, field_h), "type the password",
                 kDimmer);
    // S529 I1: the typed password is drawn in clear; the ONE caret/scroll painter still walks the UTF-8 cursor.
    drawTextField(s, Face::Row, x + 14, y, field_h, rw - 24, typed, v.password_cursor, kInk, false);
    y += field_h + 16;
    char line[96];
    snprintf(line, sizeof(line), "%u / %d characters · Enter logs in · Esc back", (unsigned)v.password_len,
             rptr::kPasswordMax);
    drawText(s, Face::Meta, x, y, line, kDimmer);
    y += 30;
    if (v.note != nullptr && v.note[0] != '\0') {
        const uint16_t col = v.login_state == rptr::LoginState::NoAnswer ||
                                     v.login_state == rptr::LoginState::Refused
                                 ? (uint16_t)kWarn
                                 : (uint16_t)kAcc;
        drawText(s, Face::Body, x, y, v.note, col);
    }
    if (v.remember) {
        y += 24;
        drawText(s, Face::Hint, x, y, "Remember passwords is On", kDimmer);
    }
}

// EST-470: the SETTINGS section's geometry, one home. Ten rows at 24 px do not fit under six rows of stats in a
// 386 px pane, so the pane shows ONE of the two: the stats with the section's head under them (no focus, as v64), or
// the ten rows with their answer and foot line (a row focused). Both fit whole, so no half row is ever drawn.
// The numbers below are content-relative to the pane's first line.
constexpr int kSetRowH    = 24;
constexpr int kSetLabelY  = 300;   // "SETTINGS", right under the stats' clock line
constexpr int kSetRowsY   = 322;   // the first row
constexpr int kSetAnswerY = kSetRowsY + (int)om::rptr::kSetRowCount * kSetRowH + 10;
constexpr int kSetFootY   = kSetAnswerY + 22;

int s_status_scroll = 0;   // page-local, main task only, like s_rptr_first
int s_set_first     = 0;   // S527 rB: the SETTINGS viewport's first row (30 rows no longer fit at once)
int s_parent_first  = 0;   // S528 v117 round F: the parent picker's viewport's first row (F5)

// One settings row: label left, the repeater's OWN value right, the gold focus band when it is the focus. A value
// that has not been read yet is "…" - never a placeholder and never the L2's default.
void drawSetRow(Screen& s, const RptrView& v, int x, int rw, int row, int y0) {
    const int y1 = y0 + kSetRowH;
    const int right = x + rw - kTmRingInset;
    const bool focused = v.set_focus == row;
    if (y1 <= 0 || y0 >= kTmH - kTmHintH) return;
    if (focused) {
        s.fillRect(x - 8, y0, right - (x - 8), kSetRowH, kSelBg);
        s.frame(x - 8, y0, right - (x - 8), kSetRowH, 2, kAcc);
    } else {
        s.hline(x, right, y1, kRowLine);
    }
    // S526 (Claude): drawText takes the BASELINE, so y0 + 5 drew the label above its own band (Filip: "the
    // selection box is miss-aligned"). Centre both texts in the row the way the text fields do.
    char label[48];
    if (om::rptr::setRowIsRegionSlot(row) && v.set != nullptr) {
        const int slot = row - (int)om::rptr::SetRow::RegionFirst;
        if (slot >= 0 && slot < v.set->regions.count)
            om::rptr::regionRowLabel(v.set->regions.rows[slot], label, sizeof(label));
        else
            label[0] = '\0';
    } else {
        snprintf(label, sizeof(label), "%s", om::rptr::setRowLabel(row));
    }
    // S528 round F (F9): the label is CLIPPED to the space left of the value column (x + 150, with a 6 px
    // gap), as the value already was. A long indented region name now ends in the shared ellipsis instead of
    // being drawn over "flood on". drawTextClipped is UTF-8 aware and appends U+2026 when it cuts.
    drawTextClipped(s, Face::Body, x, textBaseline(s, Face::Body, y0, kSetRowH), 150 - 6, label,
                    focused ? kAccInk : kInk);

    char value[64] = "\xe2\x80\xa6";   // U+2026: "not read yet", the ticket's own glyph
    if (v.set != nullptr) {
        // S529 round K: Enter (or `r`) on this row queued only its own line; say so while it waits instead of
        // leaving "r reads" on the glass.
        if (v.set_reading_row == row) {
            snprintf(value, sizeof(value), "reading\xe2\x80\xa6");
        } else if (row == (int)om::rptr::SetRow::TxPower && focused && v.set_tx_draft >= (int)om::rptr::kTxMin) {
            snprintf(value, sizeof(value), "%d dBm", v.set_tx_draft);   // the +/- draft, before the confirm
        } else if (om::rptr::setRowIsAction(row)) {
            snprintf(value, sizeof(value), "%s", row == (int)om::rptr::SetRow::Reboot ? "reboot" : "send");
        } else if (!om::rptr::settingsRowValue(*v.set, row, value, sizeof(value))) {
            // S528 v113: the REGIONS read is Enter or `r` on the heading, so say that before the first read.
            if (row == (int)om::rptr::SetRow::RegionsHeading)
                snprintf(value, sizeof(value), "Enter reads");
            // S529 round L: a row the login does not read says how to read it, unless an `a` pass is filling it.
            else if (om::rptr::setRowReadOnDemand(row) && !v.set_reading_all)
                snprintf(value, sizeof(value), "r reads");
            else
                snprintf(value, sizeof(value), "\xe2\x80\xa6");
        }
    }
    drawTextClipped(s, Face::Kv, x + 150, textBaseline(s, Face::Kv, y0, kSetRowH), right - (x + 150) - 6, value,
                    focused ? kAcc : kDim);
}

// S528 v113: the Default region picker. It draws ONLY the names the repeater answered (plus one
// "<null> (no default)" row), so a default can never be a typed invention. It sits over the status pane;
// the key handling is main.cpp's, with the same regionSelectable* mapping the core host-tests.
void drawRegionPicker(Screen& s, const RptrView& v, int x, int rw, int top) {
    if (v.set == nullptr) return;
    const om::rptr::Regions& regs = v.set->regions;
    const int named = om::rptr::regionSelectableCount(regs);
    const int total = named + 1;   // the last row is "<null> (no default)"
    const int row_h = 30;
    const int box_x = x - 10;
    const int box_y = top + 10;
    const int box_w = rw + 10;
    // Claude S528 review: the hint's baseline sits 10 px above the box bottom, so with +8 its top (~14 px font)
    // ran ~6 px into the last row. +22 puts the hint's top below the last row (rows end at 30 + total*30).
    const int box_h = 38 + total * row_h + 22;
    s.fillRect(box_x, box_y, box_w, box_h, kFieldBg);
    s.frame(box_x, box_y, box_w, box_h, 2, kAcc);
    drawText(s, Face::Title, box_x + 12, box_y + 24, "Default region", kInk);
    for (int i = 0; i < total; ++i) {
        const int ry = box_y + 30 + i * row_h;
        const bool focused = (i == v.region_pick_focus);
        if (focused) {
            s.fillRect(box_x + 6, ry, box_w - 12, row_h, kSelBg);
            s.frame(box_x + 6, ry, box_w - 12, row_h, 2, kAcc);
        }
        char label[40];
        const char* name = nullptr;
        if (i < named && om::rptr::regionSelectableName(regs, i, &name) && name != nullptr)
            snprintf(label, sizeof(label), "#%s", name);
        else
            snprintf(label, sizeof(label), "<null> (no default)");
        drawTextClipped(s, Face::Row, box_x + 18, ry + 21, box_w - 36, label,
                        focused ? kAccInk : kInk);
    }
    drawText(s, Face::Hint, box_x + 12, box_y + box_h - 10, "Enter chooses · Esc cancels", kDimmer);
}

// S528 v116: Enter on a named region opens this small sheet (the app's confirm/picker look). It never
// sends anything by itself; each choice opens the existing confirm or a picker.
void drawRegionMenu(Screen& s, const RptrView& v, int x, int rw, int top) {
    static const char* const kItems[4] = {"Flood on/off", "Move to…", "Make home", "Remove"};
    const int row_h = 30;
    const int box_x = x - 10;
    const int box_y = top + 10;
    const int box_w = rw + 10;
    const int box_h = 38 + 4 * row_h + 22;
    s.fillRect(box_x, box_y, box_w, box_h, kFieldBg);
    s.frame(box_x, box_y, box_w, box_h, 2, kAcc);
    char title[64];
    snprintf(title, sizeof(title), "Region #%s", v.region_menu_name != nullptr ? v.region_menu_name : "");
    drawText(s, Face::Title, box_x + 12, box_y + 24, title, kInk);
    for (int i = 0; i < 4; ++i) {
        const int ry = box_y + 30 + i * row_h;
        const bool focused = (i == v.region_menu_focus);
        if (focused) {
            s.fillRect(box_x + 6, ry, box_w - 12, row_h, kSelBg);
            s.frame(box_x + 6, ry, box_w - 12, row_h, 2, kAcc);
        }
        drawText(s, Face::Row, box_x + 18, ry + 21, kItems[i], focused ? kAccInk : kInk);
    }
    drawText(s, Face::Hint, box_x + 12, box_y + box_h - 10, "Enter chooses · Esc cancels", kDimmer);
}

// The parent picker: "* top level" first, then the parsed names. For a move the core has already removed
// the region itself and every descendant (F3). No free text.
// S528 round F (F5): the picker is a VIEWPORT. At v116 it grew with every name (up to 33 rows after F1), so
// from 11 regions the last choices, the focus ring and the "Enter chooses" hint were off screen while Down
// still moved through them. The box now holds at most the rows that fit above the hint bar (10 at 800x480:
// box_y 80, pane bottom 448, (448-80-38-22)/30 = 10), scrolls with the focus, and marks hidden rows.
void drawRegionParentPicker(Screen& s, const RptrView& v, int x, int rw, int top) {
    if (v.set == nullptr) return;
    const om::rptr::Regions& regs = v.set->regions;
    const char* exclude = v.region_parent_exclude != nullptr ? v.region_parent_exclude : "";
    const int total = om::rptr::regionParentPickCount(regs, exclude);
    if (total <= 0) return;
    // S529 G5: clamp what is drawn to what exists. `s_parent_first` can then be computed from a focus that is
    // inside the list even when a re-read shrank it after the key that set the focus.
    const int focus = om::rptr::regionFocusClamp(v.region_parent_pick_focus, total);
    const int row_h  = 30;
    const int head_h = 38;   // title band; the first row starts at box_y + 30
    const int foot_h = 22;   // the hint under the last row
    const int box_x = x - 10;
    const int box_y = top + 10;
    const int box_w = rw + 10;
    const int pane_bot = kTmH - kTmHintH - 8;
    int       visible  = (pane_bot - box_y - head_h - foot_h) / row_h;
    if (visible < 1) visible = 1;
    if (visible > total) visible = total;
    const int first = om::rptr::regionListFirst(s_parent_first, focus, total, visible);
    s_parent_first = first;
    const int box_h = head_h + visible * row_h + foot_h;
    s.fillRect(box_x, box_y, box_w, box_h, kFieldBg);
    s.frame(box_x, box_y, box_w, box_h, 2, kAcc);
    drawText(s, Face::Title, box_x + 12, box_y + 24, v.region_parent_move ? "Move to…" : "Add under…", kInk);
    if (first > 0) {
        char mark[24];
        snprintf(mark, sizeof(mark), "\xE2\x86\x91 %d more", first);   // up arrow
        drawTextRight(s, Face::Hint, box_x + box_w - 14, box_y + 24, mark, kDimmer);
    }
    for (int i = first; i < first + visible; ++i) {
        const int ry = box_y + 30 + (i - first) * row_h;
        const bool focused = (i == focus);
        if (focused) {
            s.fillRect(box_x + 6, ry, box_w - 12, row_h, kSelBg);
            s.frame(box_x + 6, ry, box_w - 12, row_h, 2, kAcc);
        }
        const char* name = nullptr;
        bool top_choice = false;
        (void)om::rptr::regionParentPickName(regs, exclude, i, &name, &top_choice);
        char label[48];
        if (top_choice)
            snprintf(label, sizeof(label), "* top level");
        else
            snprintf(label, sizeof(label), "#%s", name != nullptr ? name : "");
        drawTextClipped(s, Face::Row, box_x + 18, ry + 21, box_w - 36, label,
                        focused ? kAccInk : kInk);
    }
    if (first + visible < total) {
        char mark[24];
        snprintf(mark, sizeof(mark), "\xE2\x86\x93 %d more", total - (first + visible));   // down arrow
        drawTextRight(s, Face::Hint, box_x + box_w - 14, box_y + box_h - 10, mark, kDimmer);
    }
    drawText(s, Face::Hint, box_x + 12, box_y + box_h - 10, "Enter chooses · Esc cancels", kDimmer);
}

void drawStatusDetail(Screen& s, const RptrView& v, int x, int rw, int top) {
    const int y0       = top + 16;
    const int pane_bot = kTmH - kTmHintH - 8;

    // Two panes in one. With NO focus the pane opens on the stats exactly as v64 did and the SETTINGS section
    // starts under them; the moment a row is focused the pane moves to the section (10 x 24 + the answer + the foot
    // line is 334 px of the 386 available).
    const bool settings_pane = v.set_focus >= 0;
    s_status_scroll = settings_pane ? kSetLabelY - 12 : 0;

    char line[96];
    char title_buf[48];
    snprintf(title_buf, sizeof(title_buf), "%s", v.target != nullptr ? v.target : "Repeater");
    if (!settings_pane) drawText(s, Face::Title, x, y0 + 24 - s_status_scroll, title_buf, kInk);

    if (!settings_pane && v.status != nullptr && v.status->valid) {
        const rptr::Status& st = *v.status;
        drawText(s, Face::Meta, x, y0 + 40 - s_status_scroll, "The repeater's own counters", kDim);
        // Two columns of label/value, every value with its unit.
        char up[24], batt[24], snr[24], noise[24], rssi[24];
        rptr::uptimeText(up, sizeof(up), st.uptimeSec);
        rptr::batteryVoltsText(batt, sizeof(batt), st.battMv);
        const int pct = rptr::batteryPercent(st.battMv);
        char batt2[48];
        if (pct >= 0)
            snprintf(batt2, sizeof(batt2), "%s (%d%%)", batt, pct);
        else
            snprintf(batt2, sizeof(batt2), "%s", batt);
        rptr::snrText(snr, sizeof(snr), st.lastSnr4);
        snprintf(noise, sizeof(noise), "%d dBm", (int)st.noiseFloor);   // the receiver's floor, not a packet
        mc::signalReadingText(rssi, sizeof(rssi), (int)st.lastRssi);     // S528: 0 = an empty cell
        struct Cell {
            const char* label;
            const char* value;
        } cells[] = {
            {"UPTIME", up},          {"BATTERY", batt2},        {"NOISE FLOOR", noise},
            {"LAST RSSI", rssi},     {"LAST SNR", snr},         {"TX QUEUE", ""},
            {"PACKETS RX", ""},      {"PACKETS TX", ""},        {"AIRTIME", ""},
            {"RX AIRTIME", ""},      {"EVENTS", ""},            {"CRC ERRORS", ""},
        };
        char vals[14][32];
        snprintf(vals[0], sizeof(vals[0]), "%u", (unsigned)st.txQueue);
        snprintf(vals[1], sizeof(vals[1]), "%lu", (unsigned long)st.rxPackets);
        snprintf(vals[2], sizeof(vals[2]), "%lu", (unsigned long)st.txPackets);
        snprintf(vals[3], sizeof(vals[3]), "%lu s", (unsigned long)st.airtimeSec);
        snprintf(vals[4], sizeof(vals[4]), "%lu s", (unsigned long)st.rxAirtimeSec);
        snprintf(vals[5], sizeof(vals[5]), "%u", (unsigned)st.errEvents);
        snprintf(vals[6], sizeof(vals[6]), "%lu", (unsigned long)st.rxCrcErrors);
        cells[5].value = vals[0];
        cells[6].value = vals[1];
        cells[7].value = vals[2];
        cells[8].value = vals[3];
        cells[9].value = vals[4];
        cells[10].value = vals[5];
        cells[11].value = vals[6];
        const int col_w = rw / 2;
        for (int i = 0; i < 12; ++i) {
            const int cy = 64 + (i / 2) * 34;
            if (y0 + cy + 34 > pane_bot) continue;   // the pane is 386 px: a short one drops the last row
            const int cx = x + (i % 2) * col_w;
            const int yy = y0 + cy - s_status_scroll;
            drawText(s, Face::Hint, cx, yy, cells[i].label, kDimmer);
            drawText(s, Face::Body, cx, yy + 15, cells[i].value, kInk);
        }
        const int clock_y = y0 + 274 - s_status_scroll;
        if (clock_y > 0 && clock_y < pane_bot) {
            if (st.clockValid) {
                snprintf(line, sizeof(line), "Clock %lu (repeater's own) · RTT %lu ms", (unsigned long)st.clock,
                         (unsigned long)(st.haveRtt ? st.rttMs : 0));
                drawText(s, Face::Meta, x, clock_y, line, kDim);
            } else {
                drawText(s, Face::Meta, x, clock_y, "Clock not set on the repeater", kDim);
            }
        }
    } else if (!settings_pane && v.status_pending) {
        // S529 round J: true from the request until its late window closes, so a late answer still finds this
        // line rather than "No status yet" underneath it.
        drawText(s, Face::Body, x, y0 + 64 - s_status_scroll, "Waiting for the status answer…", kAcc);
    } else if (!settings_pane) {
        drawText(s, Face::Body, x, y0 + 64 - s_status_scroll, "No status yet. Press r to ask.", kDim);
    }

    // ---- EST-470 / S527 rB: the SETTINGS section. Enter edits, and every change goes through the shared
    // confirm sheet. The list now has 30 rows, so when it has the focus it is a SCROLLING viewport: the gold
    // band follows the focus, and the repeater's answer and the foot line stay fixed under it.
    const int lab_y = y0 + kSetLabelY - s_status_scroll;
    if (lab_y > 0 && lab_y < pane_bot) {
        drawText(s, Face::Meta, x, lab_y, "SETTINGS", kDim);
        if (!settings_pane) drawText(s, Face::Hint, x + rw - kTmRingInset - 62, lab_y, "↓ open", kAcc);
        else drawText(s, Face::Hint, x + rw - kTmRingInset - 62, lab_y, "↑ info", kAcc);   // S526 v105
    }
    if (settings_pane) {
        const int rows_top = y0 + kSetRowsY - s_status_scroll;
        const int rows_bot = pane_bot - 46;
        int       visible  = (rows_bot - rows_top) / kSetRowH;
        if (visible < 1) visible = 1;
        // S528 v113: the REGIONS slots are dynamic, so the list index and the SetRow are no longer the
        // same number. The core owns both directions; an empty region slot is hidden.
        const int count = v.set != nullptr ? om::rptr::settingsRowCount(*v.set) : 0;
        const int focus_index =
            v.set != nullptr ? om::rptr::settingsListIndex(*v.set, v.set_focus) : v.set_focus;
        if (focus_index >= 0) {
            if (focus_index < s_set_first) s_set_first = focus_index;
            if (focus_index >= s_set_first + visible) s_set_first = focus_index - visible + 1;
        }
        if (s_set_first > count - visible) s_set_first = count - visible;
        if (s_set_first < 0) s_set_first = 0;
        for (int i = s_set_first; i < count && i < s_set_first + visible; ++i) {
            const int row = v.set != nullptr ? om::rptr::settingsRowAtIndex(*v.set, i) : i;
            if (row < 0) continue;
            const int cy = rows_top + (i - s_set_first) * kSetRowH;
            if (cy + kSetRowH <= y0 || cy >= pane_bot) continue;
            drawSetRow(s, v, x, rw, row, cy);
        }
        // The repeater's last words: OK, its own error text, or "no answer". A change is never shown as done
        // here without an answer, and the ROW's value always comes from a read.
        const int ans_y = pane_bot - 38;
        if (v.set_pending) {
            drawText(s, Face::Hint, x, ans_y, "waiting for the repeater…", kAcc);
        } else if (v.set_answer != nullptr && v.set_answer[0] != '\0') {
            drawTextClipped(s, Face::Hint, x, ans_y, rw - kTmRingInset, v.set_answer,
                            v.set_answer_bad ? (uint16_t)kWarn : (uint16_t)kAcc);
        }
        const int foot_y = pane_bot - 18;
        snprintf(line, sizeof(line), "%lu s ago · r reads the values again · Esc logs out",
                 (unsigned long)v.status_age_s);
        drawTextClipped(s, Face::Hint, x, foot_y, rw - kTmRingInset, line, kDimmer);
    }

    // The shared text field, drawn OVER the pane's bottom when it is open (the row behind keeps the old value).
    if (v.set_edit) {
        const int field_h = 56;
        const int fy      = pane_bot - field_h - 26;
        s.fillRect(x - 8, fy, rw, field_h, kFieldBg);
        s.frame(x - 8, fy, rw, field_h, 2, kAcc);
        snprintf(line, sizeof(line), "%s", v.set_edit_label != nullptr ? v.set_edit_label : "");
        drawText(s, Face::Hint, x - 2, fy - 16, line, kDim);
        // S529 I1: the Admin password is drawn in clear like every other field. Its max length and its ASCII
        // rule are unchanged; only the glass changes, never the log.
        drawTextField(s, Face::Row, x + 6, fy, field_h, rw - 20,
                      v.set_edit_text != nullptr ? v.set_edit_text : "", v.set_edit_cursor, kInk, false);
        drawText(s, Face::Hint, x - 2, fy + field_h + 4, "Enter sends · Esc cancels",
                 kDimmer);
    }
    // S528 v116: the Add-region NAME field. It comes before the parent picker, so it is its own small
    // field; the value is only a draft until the confirm is applied.
    if (v.region_name_edit) {
        const int field_h = 56;
        const int fy      = pane_bot - field_h - 26;
        s.fillRect(x - 8, fy, rw, field_h, kFieldBg);
        s.frame(x - 8, fy, rw, field_h, 2, kAcc);
        drawText(s, Face::Hint, x - 2, fy - 16, "Region name (without #)", kDim);
        drawTextField(s, Face::Row, x + 6, fy, field_h, rw - 20,
                      v.region_name_text != nullptr ? v.region_name_text : "", v.region_name_cursor, kInk,
                      false);
        drawText(s, Face::Hint, x - 2, fy + field_h + 4, "Enter chooses the parent · Esc cancels",
                 kDimmer);
    }
}

}  // namespace

// S529 M1: public, because main.cpp resets it on a page ENTRY. It reaches the file-local first-visible row.
void rptrListResetScroll() { s_rptr_first = 0; }

// S556 F5: the Ping sheet's Password field, in the SAME look as drawLoginDetail()'s field (S529 I1: clear
// text on this personal device, the ONE caret painter, kPasswordMax counter, never logged).
void drawPingPasswordEntry(Screen& s, const char* title, const char* text, size_t len, size_t cursor,
                           bool remember_on) {
    const int W = kTmW, H = kTmH;
    for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);
    const int sheet_w = 620;
    const int pad     = 12;
    const int head_h  = 56;
    const int field_h = 52;
    const int sheet_h = 2 * pad + head_h + 20 + field_h + 14 + 22 + 22 + 20;
    const int x0      = (W - sheet_w) / 2;
    int       y0      = H - kTmHintH - 8 - sheet_h;
    if (y0 < 4) y0 = 4;

    s.fillRect(x0, y0, sheet_w, sheet_h, kPanel);
    s.frame(x0, y0, sheet_w, sheet_h, 2, kAcc);
    drawTextClipped(s, Face::Title, x0 + 20, textBaseline(s, Face::Title, y0 + pad, 34), sheet_w - 40,
                    title != nullptr ? title : "Ping", kInk);
    drawTextClipped(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y0 + pad + 34, 22), sheet_w - 40,
                    "ping password", kDim);
    s.hline(x0 + 1, x0 + sheet_w - 1, y0 + pad + head_h - 1, kLine);

    int y = y0 + pad + head_h;
    drawText(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y, 20), "Password (never logged)", kDim);
    y += 20;
    const int fx = x0 + 20;
    const int fw = sheet_w - 40;
    s.fillRect(fx, y, fw, field_h, kFieldBg);
    s.frame(fx, y, fw, field_h, 2, kAcc);
    const char* typed = text != nullptr ? text : "";
    if (typed[0] == '\0')
        drawText(s, Face::Meta, fx + 14, textBaseline(s, Face::Meta, y, field_h), "type the password",
                 kDimmer);
    drawTextField(s, Face::Row, fx + 14, y, field_h, fw - 24, typed, cursor, kInk, false);
    y += field_h + 14;
    char line[128];
    snprintf(line, sizeof(line), "%u / %d characters · Enter pings · Esc back", (unsigned)len,
             rptr::kPasswordMax);
    drawText(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y, 22), line, kDimmer);
    y += 22;
    drawText(s, Face::Hint, x0 + 20, textBaseline(s, Face::Hint, y, 22),
             "Empty entry clears the saved password", kDimmer);
    y += 22;
    if (remember_on)
        drawText(s, Face::Hint, x0 + 20, textBaseline(s, Face::Hint, y, 20), "Remember passwords is On",
                 kDimmer);
    else
        drawText(s, Face::Hint, x0 + 20, textBaseline(s, Face::Hint, y, 20),
                 "Remember passwords is Off: used for this Ping only", kDimmer);
}

void drawRptr(Screen& s, const RptrView& v) {
    const int W = kTmW, H = kTmH;
    s.clear((uint16_t)kBg);
    drawStatusBar(s, v.clock, v.battery_pct, v.charging);

    char right[64];
    const int head_bot = drawPageHead(s, "RPTR", modeRight(v, right, sizeof(right)));
    const int work_top = head_bot;
    const int list_x0 = kTmPad;
    const int list_x1 = kTmPad + kTmListW;

    // The list stays visible while choosing and logging in. S526 (Claude; Filip: "when logged-in into a RPTR,
    // it should take the whole screen, no need to see RPTR list at that time"): the logged-in status view takes
    // the whole width; the page head names the repeater (modeRight) and Esc still logs out back to the list.
    if (v.mode == RptrMode::Status) {
        const int fx = kTmPad + 8;
        drawStatusDetail(s, v, fx, W - kTmPad - fx, work_top);
        if (v.region_pick) drawRegionPicker(s, v, fx, W - kTmPad - fx, work_top);
        if (v.region_parent_pick) drawRegionParentPicker(s, v, fx, W - kTmPad - fx, work_top);
        if (v.region_menu) drawRegionMenu(s, v, fx, W - kTmPad - fx, work_top);
    } else {
    drawFoundRows(s, v, list_x0, list_x1, work_top + 44);
    drawText(s, Face::Meta, list_x0, work_top + 18, "REPEATERS", kDim);
    {
        // S526 rE: the SCAN chip is gone (a box that could not be pressed; `s` scans and the hint bar says
        // so). In its place, right-aligned on the REPEATERS line: the count, plus how many rows answered the
        // CURRENT scan while/after a scan. S526 rG: when the contact table does not fit, it says the REAL total
        // ("64 of 82 repeaters"), one home for the rule in core/rptr_model.cpp.
        const int  count    = v.found != nullptr ? v.found->count : 0;
        const int  answered = v.found != nullptr ? v.found->answeredCount() : 0;
        const bool scanning = v.found != nullptr && (v.found->listening || v.found->scanned);
        char state[64];
        om::rptr::headerText(state, sizeof(state), count, v.found_total, scanning, answered);
        drawTextRight(s, Face::Meta, list_x1 - kTmRingInset, work_top + 18, state, kDim);
    }
    if (v.found != nullptr && v.found->count == 0 && !v.found->listening) {
        drawText(s, Face::Meta, list_x0, work_top + 70, "none answered", kDimmer);
    }

    s.vline(list_x1 + 8, work_top, H - kTmHintH - 8, kLine);
    const int x = list_x1 + 8 + 24;
    const int rw = W - kTmPad - x;

    if (v.mode == RptrMode::Login)
        drawLoginDetail(s, v, x, rw, work_top);
    else
        drawListDetail(s, v, x, rw, work_top);
    }

    // S556 B-I2: the ONE repeater Ping sheet (same rows and look as the Nodes/Map sheets), drawn over
    // the scan list while it is open.
    const bool ping_open = v.mode == RptrMode::List && v.ping != nullptr && v.ping_total > 0;
    if (ping_open) {
        char title[40];
        snprintf(title, sizeof(title), "%s", v.ping->name[0] != '\0' ? v.ping->name : "Ping");
        if (v.ping_pw_edit) {
            drawPingPasswordEntry(s, title, v.ping_pw_text, v.ping_pw_len, v.ping_pw_cursor,
                                  v.ping_pw_remember);
        } else {
            int n = v.ping_total - v.ping_scroll;
            if (n > kRxSheetMaxRows) n = kRxSheetMaxRows;
            if (n < 0) n = 0;
            for (int i = 0; i < n; ++i) {
                RxSheetLine row;
                if (!rptr::pingSheetLineAt(*v.ping, v.ping_scroll + i, &row)) row = RxSheetLine();
                g_rptr_ping_rows[i] = row;
                g_rptr_ping_lines[i].label   = g_rptr_ping_rows[i].label;
                g_rptr_ping_lines[i].value   = g_rptr_ping_rows[i].value;
                g_rptr_ping_lines[i].dim     = g_rptr_ping_rows[i].dim;
                g_rptr_ping_lines[i].focused = false;
            }
            drawChatSheet(s, title, "ping", g_rptr_ping_lines, n, 12, 56, 26);
        }
    }

    HintItem hints[7];
    int n = 0;
    if (ping_open) {
        if (v.ping_scrollable) hints[n++] = {"up/dn", "scroll"};
        hints[n++] = {"esc", "back"};
    } else {
        hints[n++] = {"up/dn", "move"};
    }
    if (!ping_open && v.mode == RptrMode::List) {
        hints[n++] = {"Enter", "log in"};
        hints[n++] = {"p", "ping"};
        hints[n++] = {"s", "scan"};
        // S526 rE: measured on sans_hint11 (main/fonts/sans_hint11.bin): the five items are 96 + 93 + 78 +
        // 117 + 78 = 462 px; they start at x=18 and end at 480, while the bar's non-Launcher limit is
        // right_start - 8 = 774 (800 - kTmPad - 8), so 294 px stay free and nothing is dropped. (S556
        // B-I2 adds `p ping`: ~78 px more, still well inside the bar.)
        hints[n++] = {"r", "forget login"};
        hints[n++] = {"esc", "back"};
    } else if (!ping_open && v.mode == RptrMode::Login) {
        hints[n++] = {"Enter", "send"};
        hints[n++] = {"esc", "back"};
    } else if (!ping_open) {
        // EST-470: the status view's settings rows. Left/Right is the TX power draft, the only stepper here.
        // S528 v113: the wildcard region row is read-only, and the REGIONS heading's Enter is a READ.
        bool region_ro = false;
        if (v.set != nullptr && om::rptr::setRowIsRegionSlot(v.set_focus)) {
            const int slot = v.set_focus - (int)om::rptr::SetRow::RegionFirst;
            region_ro = slot >= 0 && slot < v.set->regions.count && v.set->regions.rows[slot].wildcard;
        }
        if (v.set_focus < 0) {
            // S529 round J/L: the INFO page has no row to change — Enter did nothing there, so it is not claimed.
            // Down really opens the first SETTINGS row (settingsRowStep(-1, +1); main.cpp's Down branch), and
            // Up from that row returns here (the pane's "↑ info", S526 v105). S529 round L: `r` is the status
            // request and `a` reads every value. Measured on the shipped sans_hint11.bin (kw = max(text+10,30),
            // item = kw + 4 + 8 + label + 10): up/dn move 96 + dn settings 96 + r status 86 + a read all 95 +
            // esc log out 91 = 464 px, from x=18 to 482, while the bar's limit is right_start - 8 = 774, so
            // nothing is dropped.
            hints[n++] = {"dn", "settings"};
            hints[n++] = {"r", "status"};
            hints[n++] = {"a", "read all"};
        } else if (v.region_pick || v.region_parent_pick || v.region_menu) {
            hints[n++] = {"Enter", "choose"};
        } else if (v.region_name_edit) {
            hints[n++] = {"Enter", "next"};
            hints[n++] = {"bksp", "delete"};
        } else if (v.set_edit) {
            hints[n++] = {"Enter", "send"};
            // S529 M4: Name and Owner info take an emoji; Position, numeric rows and the Admin password do
            // not, and their bars carry no Super chip (the one field decision said so).
            if (v.set_edit_emoji) hints[n++] = {"Super", "emoji"};
            hints[n++] = {"bksp", "delete"};
        } else if (v.set_focus == (int)om::rptr::SetRow::TxPower) {
            hints[n++] = {"l/r", "dBm"};
            hints[n++] = {"Enter", "send"};
        } else if (v.set_focus == (int)om::rptr::SetRow::RegionsHeading) {
            hints[n++] = {"Enter", "read"};
            hints[n++] = {"r", "read row"};
        } else if (region_ro || (v.set_focus >= 0 && om::rptr::setRowIsReadOnly(v.set_focus))) {
            hints[n++] = {"Enter", "read-only"};
            hints[n++] = {"r", "read row"};
        } else {
            hints[n++] = {"Enter", "change"};
            hints[n++] = {"r", "read row"};
        }
        hints[n++] = {"esc", (v.region_pick || v.region_parent_pick || v.region_menu || v.region_name_edit ||
                              v.set_edit)
                                 ? "cancel"
                                 : "log out"};
    }
    // S529 M4: the picker is drawn over the pane but under the bar, and it owns the bar while it is up.
    if (v.picker != nullptr && v.picker->open) {
        drawEmojiSheet(s, *v.picker);
        drawEmojiHintBar(s, tm::Page::Rptr);
    } else if (ping_open) {
        // S556 F5: the Ping sheet's bar names the Password key; the entry field replaces it while typing.
        if (v.ping_pw_edit)
            drawHintBarSpecs(s, tm::Page::Rptr, kPingPasswordHints, kPingPasswordHintCount);
        else if (v.ping_scrollable)
            drawHintBarSpecs(s, tm::Page::Rptr, kPingSheetScrollHints, kPingSheetScrollHintCount);
        else
            drawHintBarSpecs(s, tm::Page::Rptr, kPingSheetHints, kPingSheetHintCount);
    } else {
        drawHintBar(s, tm::Page::Rptr, hints, n);
    }
}

}  // namespace ui
}  // namespace om
