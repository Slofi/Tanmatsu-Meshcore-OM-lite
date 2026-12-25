// SPDX-License-Identifier: MIT
// Settings, part 1 — the drawing. See settings_page.h and core/settings.h for the split.
#include "settings_page.h"

#include <stdio.h>
#include <string.h>

#include "chrome.h"
#include "emoji_sheet.h"     // S529 M4: the picker over a text page
#include "launcher_page.h"   // textBaseline / drawText*: one home for baseline maths
#include "text_edit.h"       // S529 I2: the sheet wraps by UTF-8 code point
#include "radio_picker_layout.h"   // S553-A: the pure default/fitted panel geometry
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"   // the L2 palette: one source of truth

namespace om {
namespace ui {
namespace {

void drawSpaced(Screen& s, Face face, int x, int baseline, const char* text, uint16_t colour,
                int gap) {
    const Font* f = fontFor(face);
    if (!f || !f->ready() || text == nullptr) return;
    int pen = x;
    for (const char* p = text; *p; ++p) {
        char one[2] = {*p, '\0'};
        drawText(s, face, pen, baseline, one, colour);
        pen += f->textWidth(one) + gap;
    }
}

// A chevron drawn as two strokes, not a glyph: the generated faces carry Latin-1 + Latin Extended-A,
// so U+203A is not in them and a missing glyph would read as "no sub-page".
void drawChevron(Screen& s, int x, int cy, uint16_t colour) {
    const int xs[3] = {x, x + 5, x};
    const int ys[3] = {cy - 4, cy, cy + 4};
    s.polyline(xs, ys, 3, 2, colour);
}

void drawScrollThumb(Screen& s, int body_top, int body_h, int total, int scroll,
                     int x0 = kTmW - 5) {
    if (total <= body_h || body_h <= 0) return;
    s.fillRect(x0, body_top, 3, body_h, kLine);
    int thumb = body_h * body_h / total;
    if (thumb < 20) thumb = 20;
    if (thumb > body_h) thumb = body_h;
    const int max_scroll = total - body_h;
    const int top = body_top + (body_h - thumb) * (scroll < 0 ? 0 : (scroll > max_scroll ? max_scroll : scroll)) /
                                   (max_scroll > 0 ? max_scroll : 1);
    s.fillRect(x0, top, 3, thumb, kAcc);
}

}  // namespace

// One body: a section list with the gold focus ring, the row lines and the gold scroll thumb. Used by a
// TAB's sections and by a LIST sub-page (the channel / scope / add-by-key pages, S514/EST-446), so the two
// can never drift in row height, focus look or scrolling.
void drawSettingsRows(Screen& s, const tm::SettingsSection* secs, int count, int focus, int scroll,
                      int body_top, int body_h, tm::Core* core) {
    const int W = kTmW, pad = kTmPad;
    const int body_bot = body_top + body_h;
    const int total    = tm::settingsContentHeight(secs, count);
    if (secs == nullptr || count <= 0) {
        // A module with no settings data yet: one honest dim line, never an empty page.
        drawText(s, Face::Body, pad + 6, textBaseline(s, Face::Body, body_top + 10, tm::kSettingsRowH),
                 tm::kSettingsPlaceholder, kDim);
        return;
    }
    int flat = 0;
    for (int si = 0; si < count; ++si) {
        const tm::SettingsSection& sec = secs[si];
        const int header_top = body_top + tm::settingsRowTop(secs, count, flat) - scroll;
        const int header_bot = header_top + tm::kSettingsSectionH;
        if (header_top >= body_top && header_bot <= body_bot) {
            drawSpaced(s, Face::Meta, pad, textBaseline(s, Face::Meta, header_top, tm::kSettingsSectionH),
                       sec.header != nullptr ? sec.header : "", kDim, 1);
        }
        ++flat;
        const int rows = sec.rows != nullptr && sec.row_count > 0 ? sec.row_count : 0;
        for (int j = 0; j < rows; ++j, ++flat) {
            const tm::SettingRow& row = sec.rows[j];
            const int rh   = tm::settingsRowHeight(row);
            const int top  = body_top + tm::settingsRowTop(secs, count, flat) - scroll;
            const int bot  = top + rh;
            if (bot <= body_top || top >= body_bot) continue;
            if (top < body_top || bot > body_bot) continue;   // no text on the chrome

            const bool focused = (flat == focus);
            const int right_edge = W - pad;
            if (focused) {
                s.fillRect(pad, top, right_edge - pad, rh, kSelBg);
                s.frame(pad, top, right_edge - pad, rh, 2, kAcc);
            } else {
                s.hline(pad, right_edge, bot - 1, kRowLine);
            }

            // S516/EST-476: a row can be dimmed by live state (the Add-heard row while saving is Off) and can
            // carry a short dim hint after its label. Both are optional; a row with neither draws exactly as
            // before.
            const bool row_dim = (core != nullptr && row.read_dim != nullptr) ? row.read_dim(*core) : false;
            const uint16_t label_col =
                focused ? (uint16_t)(row_dim ? kDim : kAccInk) : (uint16_t)(row_dim ? kDimmer : kInk);
            const bool row_accent = (core != nullptr && row.read_accent != nullptr) ? row.read_accent(*core) : false;
            const uint16_t value_col =
                row_accent ? (uint16_t)kAcc
                           : (focused ? (uint16_t)(row_dim ? kDimmer : kAcc)
                                      : (uint16_t)(row_dim ? kDimmer : kDim));
            const char* label = row.label != nullptr ? row.label : "";
            drawText(s, Face::Body, pad + 6, textBaseline(s, Face::Body, top, rh), label, label_col);
            const char* hint = nullptr;
            if (core != nullptr) {
                if (row.read_row_hint != nullptr) hint = row.read_row_hint(*core, row);
                else if (row.read_hint != nullptr) hint = row.read_hint(*core);
            }
            if (hint != nullptr && hint[0] != '\0') {
                const Font* lf = fontFor(Face::Body);
                const int   label_w = (lf != nullptr && lf->ready()) ? lf->textWidth(label) : 0;
                drawText(s, Face::Meta, pad + 6 + label_w + 12, textBaseline(s, Face::Meta, top, rh), hint,
                         kDimmer);
            }

            const char* value = (core != nullptr) ? tm::settingsRowValue(*core, row)
                                                  : (row.value != nullptr ? row.value : "");
            const bool chevron = (row.kind == tm::SettingKind::SubPage);
            const int value_right = right_edge - (chevron ? 22 : 6);
            if (right_edge - 5 > 0) {
                drawTextRight(s, Face::Meta, value_right, textBaseline(s, Face::Meta, top, rh), value, value_col);
            }
            if (chevron) {
                drawChevron(s, right_edge - 13, top + rh / 2, focused ? (uint16_t)kAcc : (uint16_t)kDimmer);
            }
        }
    }
    drawScrollThumb(s, body_top, body_h, total, scroll);
}

void drawSettings(Screen& s, const SettingsView& v) {
    s.clear((uint16_t)kBg);
    drawStatusBar(s, v.clock, v.battery_pct, v.charging);

    const int W = kTmW;
    const int pad = kTmPad;

    // ---- S534: the FIRST-START preset picker. No tabs, no Esc: the title, the ticket's one line, and the
    // same scrolling row renderer every list uses. The shell raises the confirm sheet, which this draws last.
    if (v.full_picker) {
        const int head_bot = drawPageHead(s, v.picker_title != nullptr ? v.picker_title : "Choose your radio preset", "");
        const int line_top = head_bot + 18;
        drawText(s, Face::Body, pad + 6, textBaseline(s, Face::Body, line_top, 24),
                 v.picker_line != nullptr ? v.picker_line : "", kDim);
        const int list_top = head_bot + 52;
        const int list_h   = kTmH - kTmHintH - list_top;
        drawSettingsRows(s, v.sections, v.section_count, v.focus, v.scroll, list_top, list_h, v.core);
        static const HintItem hints[] = {{"up/dn", "choose"}, {"Enter", "pick"}};
        drawHintBar(s, tm::Page::Settings, hints, 2);
        if (v.confirm) drawConfirmSheet(s, v);
        return;
    }

    // ---- page head: the frame's name, and the tab/sub-page it is on (the L2's right-hand slot).
    char right[40];
    if (v.sub_page) {
        if (v.sections != nullptr && v.section_count > 0)
            snprintf(right, sizeof(right), "%s", v.sub_title != nullptr ? v.sub_title : "Settings");
        else
            // S556 C-B9: the real byte cap of THIS text page (Frequency 10, Base64 64, Tag 31, Region 30,
            // Node/channel name 31), never one hard-coded "1-31" for every page.
            snprintf(right, sizeof(right), "%s · up to %u chars", v.sub_title != nullptr ? v.sub_title : "Name",
                     (unsigned)v.sub_max);
    } else {
        const int tabs = v.tab_count > 0 ? v.tab_count : 1;
        snprintf(right, sizeof(right), "%s · tab %d of %d",
                 tm::settingsTabLabel(v.tabs, tabs, v.tab), tm::settingsTabIndex(v.tab, tabs) + 1, tabs);
    }
    const int head_bot = drawPageHead(s, "Settings", right);

    if (v.sub_page) {
        // No tab row on a sub-page (the L2's setwrap). A LIST sub-page draws the same rows as a tab; the
        // text sub-page draws the shared field, typed on the physical keyboard like the Chat composer.
        const int body_top = kSetSubBodyTop;
        if (v.sections != nullptr && v.section_count > 0) {
            const int body_h = kSetSubBodyH;
            drawSettingsRows(s, v.sections, v.section_count, v.focus, v.scroll, body_top, body_h, v.core);
        } else {
        const int field_h  = 52;
        const int fx = pad, fw = W - 2 * pad;
        const int fy = body_top + 28;
        s.fillRect(fx, fy, fw, field_h, kFieldBg);
        s.frame(fx, fy, fw, field_h, 2, kAcc);

        // S526 rG (2d): the shared painter puts the 2 px caret AT THE CURSOR and scrolls the draft so it
        // stays visible (the old code always drew the caret after the last glyph).
        drawTextField(s, Face::Row, fx + 14, fy, field_h, fw - 28,
                      v.draft != nullptr ? v.draft : "", v.draft_cursor, kInk, false);

        char count[32];
        snprintf(count, sizeof(count), "%u / %u", (unsigned)v.draft_len, (unsigned)v.sub_max);
        drawText(s, Face::Meta, fx + 4, textBaseline(s, Face::Meta, fy + field_h + 10, 24), count, kDim);
        drawText(s, Face::Meta, fx + 4, textBaseline(s, Face::Meta, fy + field_h + 38, 24),
                 v.sub_hint != nullptr ? v.sub_hint : "", kDimmer);
        if (v.sub_warning != nullptr && v.sub_warning[0] != '\0')
            drawText(s, Face::Meta, fx + 4, textBaseline(s, Face::Meta, fy + field_h + 64, 24),
                     v.sub_warning, kAcc);
        }
    } else {
        // ---- the owner tabs, equal widths, the current one gold with an underline. The list is the
        // registry's (core/settings.h::settingsTabDefs), never a second hard-coded row.
        const int tabs = v.tab_count > 0 ? v.tab_count : 1;
        const int tab_top = head_bot + 1;
        for (int i = 0; i < tabs; ++i) {
            const int x0 = W * i / tabs;
            const int x1 = W * (i + 1) / tabs;
            const bool on = (tm::settingsTabIndex(v.tab, tabs) == i);
            const char* name = tm::settingsTabLabel(v.tabs, tabs, i);
            const Font* f = fontFor(Face::Meta);
            const int tw = (f && f->ready()) ? f->textWidth(name) : 40;
            drawText(s, Face::Meta, (x0 + x1) / 2 - tw / 2,
                     textBaseline(s, Face::Meta, tab_top, kSetTabH), name, on ? (uint16_t)kAccInk : kDimmer);
            if (on) s.fillRect(x0 + 18, tab_top + kSetTabH - 3, x1 - x0 - 36, 2, kAcc);
        }
        s.hline(0, W, tab_top + kSetTabH, kLine);

        // ---- the current tab's SECTIONS, drawn by the one body renderer a list sub-page also uses.
        const int body_top = kSetBodyTop;
        drawSettingsRows(s, v.sections, v.section_count, v.focus, v.scroll, body_top, kSetBodyH, v.core);
    }

    // ---- the hint bar: this page's own keys; the six page keys live in the cluster on the right.
    // S516/EST-478: the diamond is SETTINGS in that cluster (the old `, settings` chip is gone), and inside
    // a sub-page it returns to the Settings root.
    // S529 M4: the picker is drawn over the page but under the bar, and it owns the bar while it is up. A text
    // page shows "Super emoji" ONLY when the one field decision (fieldTakesEmoji) said this field takes one.
    // S552 K3: list sub-pages get list keys, text pages keep typing keys, stepper rows name l/r change, and the
    // radio/GPS picker pop-up names its own keys. The choice is core/ui_hints.h::settingsHintKind (host-tested).
    const bool picker_open = v.picker != nullptr && v.picker->open;
    if (picker_open) {
        drawEmojiSheet(s, *v.picker);
        drawEmojiHintBar(s, tm::Page::Settings);
        return;
    }
    switch (om::ui::settingsHintKind(false, v.radio_picker_open, v.sub_page,
                                     v.sections != nullptr && v.section_count > 0, v.info_list, v.volume_row,
                                     v.stepper_row)) {
        case om::ui::SettingsHintKind::Picker:
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsPickerHints, kSettingsPickerHintCount);
            break;
        case om::ui::SettingsHintKind::ListSubPage:
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsListHints, kSettingsListHintCount);
            break;
        case om::ui::SettingsHintKind::InfoListSubPage:
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsInfoListHints, kSettingsInfoListHintCount);
            break;
        case om::ui::SettingsHintKind::TextSubPage:
            if (v.sub_emoji)
                drawHintBarSpecs(s, tm::Page::Settings, kSettingsTextEmojiHints,
                                 kSettingsTextEmojiHintCount);
            else
                drawHintBarSpecs(s, tm::Page::Settings, kSettingsTextHints, kSettingsTextHintCount);
            break;
        case om::ui::SettingsHintKind::VolumeRow:
            // S514/EST-451: the Volume row adds '+' / '-'. The six-key page cluster leaves even less room
            // than the old five, so on this row the bar carries only the keys that matter here.
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsVolumeHints, kSettingsVolumeHintCount);
            break;
        case om::ui::SettingsHintKind::StepperRow:
            // S552 K3: Left/Right changes Screen brightness and TX power (like '+'/'-'), and no longer
            // switches the tab while the row is focused.
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsStepperHints, kSettingsStepperHintCount);
            break;
        case om::ui::SettingsHintKind::Root:
        default:
            drawHintBarSpecs(s, tm::Page::Settings, kSettingsRootHints, kSettingsRootHintCount);
            break;
    }
}

void drawRadioPicker(Screen& s, const RadioPickerView& v) {
    const int W = kTmW, H = kTmH;
    for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);

    PickerRect r = radioPickerDefaultRect(W);
    if (v.fit) {
        // S553-A: measure the real strings in the fonts the rows use, then let the pure layout pick the
        // smallest box that still fits the title and the widest row with the panel's usual text margins.
        // S553-A2: a row may provide measure_hint (the GPS row's widest possible status) so the fitted width
        // stays steady while its drawn live value changes.
        const Font* tf = fontFor(Face::Row);
        const Font* lf = fontFor(Face::Body);
        const Font* hf = fontFor(Face::Meta);
        const int title_w = (tf != nullptr && tf->ready() && v.title != nullptr) ? tf->textWidth(v.title) : 0;
        int       widest  = 0;
        for (int i = 0; v.items != nullptr && i < v.count; ++i) {
            const int lw = (lf != nullptr && lf->ready() && v.items[i].label != nullptr)
                               ? lf->textWidth(v.items[i].label)
                               : 0;
            const char* hint_text = v.items[i].measure_hint != nullptr ? v.items[i].measure_hint
                                                                       : v.items[i].hint;
            const int hw = (hf != nullptr && hf->ready() && hint_text != nullptr)
                               ? hf->textWidth(hint_text)
                               : 0;
            const int rw = radioPickerRowWidth(v.items[i].current, lw, hw);
            if (rw > widest) widest = rw;
        }
        r = radioPickerFitRect(W, kTmStatusH, kTmH - kTmHintH, v.count, title_w, widest);
    }

    const int x0 = r.x, x1 = r.x + r.w;
    const int y0 = r.y, y1 = r.y + r.h;
    s.fillRect(x0, y0, x1 - x0, y1 - y0, kPanel);
    s.frame(x0, y0, x1 - x0, y1 - y0, 2, kAcc);

    drawText(s, Face::Row, x0 + kPickerTitlePadX, textBaseline(s, Face::Row, y0, kPickerTitleH),
             v.title != nullptr ? v.title : "", kAccInk);
    s.hline(x0 + 1, x1 - 1, y0 + kPickerTitleH, kLine);

    const int row_h    = kPickerRowH;
    const int body_top = y0 + kPickerBodyTop;
    const int body_h   = y1 - body_top - kPickerBottomPad;
    const int total    = v.count * row_h;
    int scroll = v.scroll;
    const int max_scroll = total > body_h ? total - body_h : 0;
    if (scroll < 0) scroll = 0;
    if (scroll > max_scroll) scroll = max_scroll;
    if (v.items == nullptr || v.count <= 0) return;

    for (int i = 0; i < v.count; ++i) {
        const int top = body_top + i * row_h - scroll;
        const int bot = top + row_h;
        if (bot <= body_top || top >= body_top + body_h) continue;
        if (top < body_top || bot > body_top + body_h) continue;
        const bool focused = (i == v.focus);
        if (focused) {
            s.fillRect(x0 + 8, top, x1 - x0 - 16, row_h, kSelBg);
            s.frame(x0 + 8, top, x1 - x0 - 16, row_h, 2, kAcc);
        }
        const int text_x = x0 + kPickerTextLeft;
        int label_x = text_x;
        if (v.items[i].current) {
            drawText(s, Face::Body, text_x, textBaseline(s, Face::Body, top, row_h), "*", kAcc);
            label_x += kPickerCurrentW;
        }
        drawText(s, Face::Body, label_x, textBaseline(s, Face::Body, top, row_h),
                 v.items[i].label != nullptr ? v.items[i].label : "",
                 focused ? (uint16_t)kAccInk : (uint16_t)kInk);
        if (v.items[i].hint != nullptr && v.items[i].hint[0] != '\0') {
            const Font* f = fontFor(Face::Body);
            const int label_w = (f != nullptr && f->ready() && v.items[i].label != nullptr)
                                    ? f->textWidth(v.items[i].label)
                                    : 0;
            drawText(s, Face::Meta, label_x + label_w + kPickerHintGap,
                     textBaseline(s, Face::Meta, top, row_h), v.items[i].hint, kDim);
        }
    }
    // The fitted panel keeps its scroll thumb inside its own right edge; the default Settings box keeps the
    // exact old call (kTmW - 5), so no Settings pixel moves.
    drawScrollThumb(s, body_top, body_h, total, scroll, v.fit ? x1 - 5 : kTmW - 5);
}

void drawConfirmSheet(Screen& s, const SettingsView& v) {
    if (!v.confirm) return;
    const int W = kTmW, H = kTmH;

    // A dither scrim (every other line darkened) because Screen has no alpha blend: it makes the sheet
    // modal without inventing a second look. The page behind it still shows the OLD value, as EST-422
    // requires; nothing here paints the pending value into a row.
    for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);

    const int x0 = 80, y0 = 148, x1 = W - 80, y1 = 340;
    s.fillRect(x0, y0, x1 - x0, y1 - y0, kPanel);
    s.frame(x0, y0, x1 - x0, y1 - y0, 2, kAcc);
    s.hline(x0 + 1, x1 - 1, y0 + 46, kLine);

    drawText(s, Face::Title, x0 + 22, textBaseline(s, Face::Title, y0, 46),
             v.confirm_title != nullptr ? v.confirm_title : "Confirm", kInk);

    // The question, word-wrapped with the real body font. At most three lines: the sheet's body is fixed.
    const Font* f = fontFor(Face::Body);
    const int maxw = x1 - x0 - 44;
    char line[80];
    int  ly = y0 + 66;
    const char* p = v.confirm_text != nullptr ? v.confirm_text : "";
    while (*p && ly < y1 - 62) {
        // S529 I2: a hard '\n' starts a new line (the Saved login sheet uses it between the name and the
        // password). The wrap walks UTF-8 code points, so a long word is split only BETWEEN characters, never
        // through the middle of one; a character is never dropped.
        if (*p == '\n') {
            ++p;
            ly += 24;
            continue;
        }
        size_t       n          = 0;
        size_t       last_space = 0;
        const size_t total      = strlen(p);
        line[0] = '\0';
        while (n < total && p[n] != '\n' && n < sizeof(line) - 1) {
            const size_t next = om::text::nextCodepoint(p, n, total);
            if (next > sizeof(line) - 1) break;
            memcpy(line, p, next);
            line[next] = '\0';
            const int wpx = (f && f->ready()) ? f->textWidth(line) : (int)next * 7;
            if (wpx > maxw && n > 0) {
                if (last_space > 0) n = last_space;
                line[n] = '\0';
                break;
            }
            if (p[n] == ' ') last_space = n;
            n = next;
        }
        line[n] = '\0';
        drawText(s, Face::Body, x0 + 22, textBaseline(s, Face::Body, ly, 24), line, kInk);
        ly += 24;
        p += n;
        if (*p == '\n') ++p;
        while (*p == ' ') ++p;
    }

    // S526 rB (the user: "some are highlighted, making it seem like they are already selected when in
    // fact they are not"): EVERY button is the SAME plate (kPanel2), the SAME 1 px kLine frame and the SAME
    // kInk label. Only the FOCUSED one differs: a lit kSelBg2 plate plus the 2 px gold ring. The Enter cap
    // follows the focus; the esc cap stays on Cancel. confirm_danger no longer colours anything (the field is
    // kept because main.cpp still sets it for the repeater's Reboot sheet).
    const int bh = 42;
    const int by = y1 - bh - 16;
    auto plate = [&](int x, int w, bool focused) {
        s.fillRect(x, by, w, bh, focused ? (uint16_t)kSelBg2 : (uint16_t)kPanel2);
        s.frame(x, by, w, bh, 1, kLine);
        if (focused) s.frame(x - 2, by - 2, w + 4, bh + 4, 2, kAcc);
    };
    auto label = [&](int x, const char* text) {
        drawText(s, Face::Body, x + 16, textBaseline(s, Face::Body, by, bh), text, kInk);
    };

    if (v.confirm_alt == nullptr) {
        // Cancel on the LEFT, Apply on the right (the L2's EST-422 rule). S515/EST-467: the sheet OPENS on
        // Cancel, so the ring starts there.
        // Widths measured with sans_body13 at 13 px: "Cancel" 44, "Pick on map" 80 (the longest apply label),
        // "Enter" cap 44, "esc" cap 34. bw 160 leaves 6 px after Cancel before BOTH caps, and 8 px after
        // "Pick on map" before the Enter cap.
        const int bw = 160;
        const int cx = x1 - 22 - 2 * bw - 12;
        const int ax = x1 - 22 - bw;

        plate(cx, bw, v.confirm_cancel);
        // S529 I2: "Close" on the Saved login sheet, "Cancel" everywhere else.
        label(cx, v.confirm_cancel_label != nullptr ? v.confirm_cancel_label : "Cancel");
        // The esc cap stays on Cancel. When Cancel has the focus it also carries the Enter cap, so the two
        // caps sit side by side: esc [bw-94, bw-60], Enter [bw-56, bw-12].
        if (v.confirm_cancel) {
            drawKeyCap(s, cx + bw - 94, by + 12, 34, 18, "esc", kDim);
            drawKeyCap(s, cx + bw - 56, by + 12, 44, 18, "Enter", kAcc);
        } else {
            drawKeyCap(s, cx + bw - 46, by + 12, 34, 18, "esc", kDim);
        }

        plate(ax, bw, !v.confirm_cancel);
        label(ax, v.confirm_apply != nullptr ? v.confirm_apply : "Apply");
        if (!v.confirm_cancel) drawKeyCap(s, ax + bw - 56, by + 12, 44, 18, "Enter", kAcc);
    } else {
        // S525: the optional THREE-button row, used only by the Launcher's "Reboot to launcher?" sheet. Cancel
        // stays on the left and Apply on the right; the caller's alt sits between them. S526 rB: all three are
        // kPanel2/kLine/kInk; only `confirm_pick` is lit and ringed.
        // Widths measured with sans_body13: "Cancel" 44, "Power off" 62, "Reboot" 46; Enter cap 44, esc 34.
        // bw 158 leaves 4 px after Cancel before the dual caps and 40 px after "Reboot".
        const int bw = 158, gap = 12;
        const int bx = x1 - 22 - 3 * bw - 2 * gap;
        const int mx = bx + bw + gap;
        const int ax = mx + bw + gap;

        plate(bx, bw, v.confirm_pick == kConfirmPickCancel);
        label(bx, "Cancel");
        if (v.confirm_pick == kConfirmPickCancel) {
            drawKeyCap(s, bx + bw - 94, by + 12, 34, 18, "esc", kDim);
            drawKeyCap(s, bx + bw - 56, by + 12, 44, 18, "Enter", kAcc);
        } else {
            drawKeyCap(s, bx + bw - 46, by + 12, 34, 18, "esc", kDim);
        }

        plate(mx, bw, v.confirm_pick == kConfirmPickAlt);
        label(mx, v.confirm_alt);
        if (v.confirm_pick == kConfirmPickAlt) drawKeyCap(s, mx + bw - 56, by + 12, 44, 18, "Enter", kAcc);

        plate(ax, bw, v.confirm_pick == kConfirmPickApply);
        label(ax, v.confirm_apply != nullptr ? v.confirm_apply : "Apply");
        if (v.confirm_pick == kConfirmPickApply) drawKeyCap(s, ax + bw - 56, by + 12, 44, 18, "Enter", kAcc);
    }
}

}  // namespace ui
}  // namespace om
