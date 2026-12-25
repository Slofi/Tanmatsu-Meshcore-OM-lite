// SPDX-License-Identifier: MIT
#include "nodes_page.h"

#include <stdio.h>
#include <string.h>

#include "chrome.h"
#include "chat_page.h"     // S556: drawChatSheet / SheetLine, the app's ONE sheet look
#include "chat_meta.h"       // S525: signalText / signalDbmFromSnrX10, the ONE dBm label for OUR reading
#include "emoji_sheet.h"     // S529 M4: the picker over the search bar
#include "launcher_page.h"   // drawText* / textBaseline
#include "map_nodes.h"       // S515/EST-466: positionDrawable, the Map row's state
#include "node_menu.h"       // S514/EST-455: the rows the node menu offers
#include "nodes_search.h"    // S514/EST-449: the "N of M" text (one home for the rule)
#include "nodes_empty.h"     // S552 K1: the live empty-page advert wording
#include "rptr_page.h"       // S556 F5: the shared Ping password field painter
#include "tm_theme.h"
#include "../../core/text_clip.h"   // S530 P3: the one-pass clip rule (host-tested)
#include "../../firmware/src/ui/theme.h"

namespace om {
namespace ui {
namespace {


constexpr int kNodesRowH = 48;   // two lines: name, then "direct" / "path 4". The preview's 7 rows at 800x480.
constexpr int kPaneGap   = 8;

// S556: the visible Ping sheet rows, copied out of the shared PingResult one at a time (the page's 16 KB main
// task stack never holds the whole result). File-scope like the Map page's sheet buffers.
om::ui::RxSheetLine g_ping_rows[om::ui::kRxSheetMaxRows];
SheetLine           g_ping_lines[om::ui::kRxSheetMaxRows];

const char* typeName(uint8_t type) {
    switch (type) {
        case 1: return "client";
        case 2: return "repeater";
        case 3: return "room";
        case 4: return "sensor";
        default: return "unknown";
    }
}

void keyPrefix(char* out, size_t n, const uint8_t pub[32]) {
    // "4b 91 2e \xe2\x80\xa6 c7": the first three bytes and the last one, which is what the L2 shows in its detail pane.
    snprintf(out, n, "%02x %02x %02x \xe2\x80\xa6 %02x", pub[0], pub[1], pub[2], pub[31]);
}

}  // namespace

namespace {

// The longest UTF-8 prefix of the string that fits a pixel width, with an ellipsis, written into buf.
// One place decides
// how a long name or a long message ends, so the left-aligned and the right-aligned draw cannot disagree.
// S530 P3: the fit itself is core/text_clip.h's one pass; this function only copies the bytes. The
// result is the same: the same units, the same buffer-room rule, the same ellipsis.
namespace {
int clipWidthCb(void* ctx, const char* ptr, int len) {
    const Font* f = (const Font*)ctx;
    return (f != nullptr) ? f->textWidthRange(ptr, len) : 0;
}
}  // namespace

const char* clipInto(char* buf, size_t n, const Font* f, const char* utf8, int max_w) {
    if (n == 0) return "";
    buf[0] = '\0';
    if (utf8 == nullptr || max_w <= 0 || f == nullptr || !f->ready()) return buf;
    if (f->textWidth(utf8) <= max_w) {
        snprintf(buf, n, "%s", utf8);
        return buf;
    }
    const int ell_w = f->textWidth("\xe2\x80\xa6");   // "\xe2\x80\xa6"
    if (n < 4) return buf;
    const int keep = om::ui::textClipFit(utf8, max_w, ell_w, (int)n, clipWidthCb, (void*)f);
    if (keep > 0) memcpy(buf, utf8, (size_t)keep);
    memcpy(&buf[keep], "\xe2\x80\xa6", 3);
    buf[keep + 3] = '\0';
    return buf;
}

}  // namespace

// S515/EST-466: moved out of this file's anonymous namespace so the Map page draws the same colours. The L2's dot
// colours: client blue, repeater green, room amber, sensor dim. One switch, all pages.
uint16_t nodeTypeColour(uint8_t type) {
    switch (type) {
        case 1: return kClient;     // chat / companion
        case 2: return kGreen;      // repeater
        case 3: return kWarn;       // room
        default: return kDimmer;    // unknown / sensor
    }
}

void drawTextClipped(Screen& s, Face face, int x, int baseline, int max_w, const char* utf8, uint16_t colour) {
    const Font* f = fontFor(face);
    if (!f || !f->ready() || utf8 == nullptr || max_w <= 0) return;
    char buf[256];
    f->draw(s.fb(), s.width(), s.height(), x, baseline, clipInto(buf, sizeof(buf), f, utf8, max_w), colour);
}

void drawTextRightClipped(Screen& s, Face face, int x_right, int baseline, int max_w, const char* utf8,
                          uint16_t colour) {
    const Font* f = fontFor(face);
    if (!f || !f->ready() || utf8 == nullptr || max_w <= 0) return;
    char        buf[256];
    const char* text = clipInto(buf, sizeof(buf), f, utf8, max_w);
    f->draw(s.fb(), s.width(), s.height(), x_right - f->textWidth(text), baseline, text, colour);
}

void drawNodes(Screen& s, const NodesView& v) {
    const int W = kTmW, H = kTmH;
    s.clear((uint16_t)kBg);
    drawStatusBar(s, v.clock, v.battery_pct, v.charging);

    // S515/EST-465: the head's right slot is the two stores' live counts. S515/EST-468: SD is EVERY saved node
    // (radio ones included) and "SD -" without a card. S516/EST-476: session-only rows are counted separately
    // ("+N unsaved") and never folded into SD. The three chips are drawn in the SAME band (where "N nodes heard"
    // used to be), on the title's right, so the filter is never off screen.
    char head_right[80];
    nodeStoreCountsText(head_right, sizeof(head_right), v.radio_count, v.archive_count, v.sd_mounted, v.radio_cap,
                        v.unsaved_count);
    const int head_bot = drawPageHead(s, "Nodes", head_right);
    {
        const Font* hf       = fontFor(Face::Hint);
        const Font* tf       = fontFor(Face::Title);
        const int   title_w  = (tf != nullptr && tf->ready()) ? tf->textWidth("Nodes") : 60;
        const int   chip_h   = 22;
        int         cx       = kTmPad + title_w + 28;
        const int   chip_y   = kTmStatusH + (kTmHeadH - chip_h) / 2;
        // The counts' own reserve keeps the chips clear of the head's right text.
        const Font* mf       = fontFor(Face::Meta);
        const int   right_w  = (mf != nullptr && mf->ready()) ? mf->textWidth(head_right) : 200;
        const int   chips_end = kTmW - kTmPad - right_w - 16;
        for (int i = 0; i < 3; i++) {
            const NodeView chip = (NodeView)i;
            const char*    txt  = nodeViewText(chip);
            const int      cw   = ((hf != nullptr && hf->ready()) ? hf->textWidth(txt) : 40) + 20;
            if (cx + cw > chips_end) break;
            const bool on = (chip == v.view);
            s.fillRect(cx, chip_y, cw, chip_h, on ? (uint16_t)kSelBg : (uint16_t)kFieldBg);
            s.frame(cx, chip_y, cw, chip_h, on ? (int)kTmRingW : 1, on ? (uint16_t)kAcc : (uint16_t)kLine);
            drawTextCentred(s, Face::Hint, cx + cw / 2, textBaseline(s, Face::Hint, chip_y, chip_h), txt,
                            on ? (uint16_t)kAccInk : (uint16_t)kDim);
            cx += cw + 8;
        }
    }

    const int list_x0 = kTmPad;
    const int list_x1 = kTmPad + kTmListW;
    const int work_top = head_bot;
    const int work_bot = H - kTmHintH;

    // No SD card: ONE dim line under the header, above the list (the radio list still works; heard nodes are
    // kept only until the restart). The list moves down by exactly the line's height so nothing overlaps.
    int sd_line_h = 0;
    if (!v.sd_mounted) {
        drawText(s, Face::Meta, list_x0, work_top + 16, "No SD card: heard nodes are kept until restart", kDimmer);
        sd_line_h = 18;
    }

    // ---- S514/EST-449: the search bar is the list's TOP ROW, always visible.
    // ONE field (Filip's L2 correction), the query on the left and "N of M" on the right, both clear of the
    // border. The generated faces carry Latin-1 + Latin Extended-A only and have no magnifier glyph, so the
    // bar draws none; the dim placeholder says what the field is.
    const int bar_x0 = list_x0;
    const int bar_x1 = list_x1 - kTmRingInset;
    const int bar_w  = bar_x1 - bar_x0;
    const int bar_y  = work_top + 4 + sd_line_h;
    const int bar_h  = 30;
    s.fillRect(bar_x0, bar_y, bar_w, bar_h, kFieldBg);
    s.frame(bar_x0, bar_y, bar_w, bar_h, v.search_focused ? (int)kTmRingW : 1,
            v.search_focused ? (uint16_t)kAcc : (uint16_t)kLine);

    const char* query     = (v.query != nullptr) ? v.query : "";
    const bool  has_query = query[0] != 0;
    if (has_query) {
        if (v.search_focused)
            drawTextField(s, Face::Body, bar_x0 + 12, bar_y, bar_h, bar_w - 12 - 84, query, v.query_cursor,
                          kInk, false);
        else
            drawTextClipped(s, Face::Body, bar_x0 + 12, textBaseline(s, Face::Body, bar_y, bar_h),
                            bar_w - 12 - 84, query, kInk);
    } else {
        drawText(s, Face::Body, bar_x0 + 12, textBaseline(s, Face::Body, bar_y, bar_h), "search nodes",
                 kDimmer);
        // S526 rG (2d): the caret appears only while the bar owns the keys.
        if (v.search_focused)
            drawTextField(s, Face::Body, bar_x0 + 12, bar_y, bar_h, bar_w - 12 - 84, "", 0, kInk, false);
    }
    char count[32];
    // "N of M": M is the VIEW's row count (the rows the filter holds), not the whole table — otherwise the
    // Radio view would read "10 of 412" and look like a broken search.
    nodeSearchCountText(count, sizeof(count), v.order_count, v.view_count);
    drawTextRight(s, Face::Hint, bar_x1 - 12, textBaseline(s, Face::Hint, bar_y, bar_h), count, kDim);

    int       y       = bar_y + bar_h + 6;
    const int rows_top = y;
    const int visible = (work_bot - 8 - y) / kNodesRowH;

    // An empty FILTERED result says so in the list area; an empty contact table is the right pane's
    // "No nodes yet", so the two cannot be confused.
    if (v.order_count == 0 && v.store != nullptr && v.store->count > 0) {
        drawTextCentred(s, Face::Body, (list_x0 + list_x1) / 2, rows_top + (work_bot - 8 - rows_top) / 2,
                        "No matching nodes", kDim);
    }
    // Keep the focused row on screen without moving the list until it must: the same rule as the Launcher.
    int first = 0;
    if (v.focused >= visible) first = v.focused - visible + 1;
    if (first < 0) first = 0;

    for (int i = first; i < v.order_count && y + kNodesRowH <= work_bot - 8; i++) {
        const mc::Contact& c  = v.store->c[v.order[i]];
        const bool         f  = (i == v.focused) && !v.search_focused;
        if (f) {
            s.fillRect(list_x0, y, list_x1 - kTmRingInset - list_x0, kNodesRowH - 2, kSelBg);
            s.frame(list_x0, y, list_x1 - kTmRingInset - list_x0, kNodesRowH - 2, kTmRingW, kAcc);
        }
        s.disc(list_x0 + 12, y + kNodesRowH / 2 - 1, 4, nodeTypeColour(c.type));
        const int row_right = list_x1 - kTmRingInset;
        // S515/EST-465: the store tag. A radio row gets a small gold "R" plate before the name; an archive row
        // gets nothing (its silence is the tag). The name starts at the same x in both views, so the two lists
        // do not jog sideways when the filter changes; the favourite dot (-74), the fresh dot (-46) and the age
        // column keep their S514/EST-461 places, which is what lets one row carry all three marks.
        if (c.in_radio) {
            s.fillRect(list_x0 + 23, y + 7, 14, 14, kAcc);
            drawTextCentred(s, Face::Hint, list_x0 + 30, textBaseline(s, Face::Hint, y + 7, 14), "R", kBg);
        }
        drawTextClipped(s, Face::Row, list_x0 + 43, textBaseline(s, Face::Row, y + 2, 28),
                        row_right - (list_x0 + 43) - 72, c.name[0] ? c.name : "(no name)",
                        f ? (uint16_t)kAccInk : (uint16_t)kInk);
        // S514/EST-455: the favourite mark. The generated faces carry ASCII + Latin-1/Latin Extended-A only,
        // so there is no U+2605 star; a small gold dot is the mark that can actually be drawn.
        if (c.favourite) s.disc(list_x1 - kTmRingInset - 74, y + 16, 3, kAcc);
        // S515/EST-461: the NEW node's red dot, in the strip between the favourite mark and the age column
        // (the name is clipped well before it, and the age/SNR keep the right edge), in the badge red.
        if (c.fresh) s.disc(list_x1 - kTmRingInset - 46, y + 16, 3, kBad);
        // second line: how it reached us. S516/EST-476: a session-only row says "not saved" here — the one
        // difference the user must see, because its data is gone after a restart. It fits the 320 px list: the
        // line starts at +43 and "path 4 · not saved" is well inside the age/SNR column.
        char sub[32];
        const char* saved_tag = c.session_only ? " \xc2\xb7 not saved" : "";
        if (c.path_len == 0) snprintf(sub, sizeof(sub), "direct%s", saved_tag);
        else snprintf(sub, sizeof(sub), "path %u%s", (unsigned)c.path_len, saved_tag);
        drawText(s, Face::Meta, list_x0 + 43, textBaseline(s, Face::Meta, y + 26, 20), sub,
                 c.session_only ? (uint16_t)kDimmer : (uint16_t)kDim);
        // right edge: age, then OUR signal in dBm (S525). The old "%.1f dB" printed the misread SNR; when there
        // is no honest number, nothing is drawn at all.
        char age[8], snr[32], snr_raw[24];
        mc::formatAge(v.now, c.heard_at, age, sizeof(age));
        const int signal = c.signal_dbm != 0 ? (int)c.signal_dbm : mc::signalDbmFromSnrX10(c.snr_x10);
        // S528: 0 is the vendor C6's unreadable RSSI; the shared label is then empty and nothing is drawn.
        mc::signalReadingText(snr_raw, sizeof(snr_raw), signal);
        // Claude, S525 review: the stored field is the misread raw / 4 cut to a whole number, so a value restored
        // after a restart can be up to 3 dB off: it is shown as approximate ("~-36 dBm"), a live one is exact.
        snprintf(snr, sizeof(snr), "%s%s", (c.signal_dbm == 0 && signal != 0) ? "~" : "", snr_raw);
        drawTextRight(s, Face::Hint, list_x1 - kTmRingInset - 6, textBaseline(s, Face::Hint, y + 4, 20), age,
                      kDim);
        drawTextRight(s, Face::Hint, list_x1 - kTmRingInset - 6, textBaseline(s, Face::Hint, y + 24, 20), snr,
                      kDim);
        if (i + 1 < v.order_count) s.hline(list_x0, list_x1 - kTmRingInset, y + kNodesRowH - 1, kRowLine);
        y += kNodesRowH;
    }

    // The scroll indicator: only when there is something above or below, like the L2's gold thumb.
    if (v.order_count > visible && visible > 0) {
        const int track_top = rows_top, track_bot = work_bot - 8;
        const int track_h   = track_bot - track_top;
        const int thumb_h   = track_h * visible / (v.order_count > visible ? v.order_count : 1);
        const int max_first = v.order_count - visible;
        const int thumb_y   = track_top + (max_first > 0 ? (track_h - thumb_h) * first / max_first : 0);
        s.fillRect(list_x1 - 6, track_top, 3, track_h, kPanel);
        s.fillRect(list_x1 - 6, thumb_y, 3, thumb_h < kTmScrollMin ? kTmScrollMin : thumb_h, kAcc);
    }

    // ---- right pane: the focused node
    s.vline(list_x1 + kPaneGap, work_top, work_bot - 8, kLine);
    const int rx = list_x1 + kPaneGap + kTmPad;
    s.fillRect(rx - kTmPad + 4, work_top + 1, W - (rx - kTmPad + 4), work_bot - work_top - 2, kScreen);

    if (v.store == nullptr || v.store->count == 0) {
        drawText(s, Face::Title, rx, textBaseline(s, Face::Title, work_top, 44), "No nodes yet", kInk);
        drawText(s, Face::Body, rx, work_top + 80, "An advert from another node fills this page.", kDim);
        char advert_line[48];
        nodeEmptyAdvertLine(v.advert_interval_s, advert_line, sizeof(advert_line));
        drawText(s, Face::Body, rx, work_top + 104, advert_line, kDimmer);
        drawText(s, Face::Body, rx, work_top + 128, nodeEmptyAdvertHint(), kDimmer);
    } else if (v.order_count == 0) {
        // The FILTER matched nothing. The list area already says "No matching nodes"; the detail pane stays
        // quiet instead of claiming the contact table is empty.
    } else {
        const mc::Contact& c = v.store->c[v.order[v.focused < v.order_count ? v.focused : 0]];
        drawTextClipped(s, Face::Title, rx, textBaseline(s, Face::Title, work_top, 44), W - rx - kTmPad, 
                        c.name[0] ? c.name : "(no name)", kInk);
        char key[32];
        keyPrefix(key, sizeof(key), c.pub);
        char meta[64];
        snprintf(meta, sizeof(meta), "%s \xc2\xb7 key %s%s", typeName(c.type), key, c.favourite ? " \xc2\xb7 favourite" : "");
        drawText(s, Face::Meta, rx, textBaseline(s, Face::Meta, work_top + 36, 24), meta, kDim);

        char age[8], hops[24], sig[64], heard[40], path_s[32];
        mc::formatAge(v.now, c.heard_at, age, sizeof(age));
        if (c.path_len == 0) snprintf(hops, sizeof(hops), "direct \xc2\xb7 0 hops");
        else snprintf(hops, sizeof(hops), "%u byte%s of path", (unsigned)c.path_len, c.path_len == 1 ? "" : "s");
        // S525: OUR receive level, in dBm — the old line printed the misread SNR and the never-filled RSSI.
        char signal_txt[24];
        const int signal_now = c.signal_dbm != 0 ? (int)c.signal_dbm : mc::signalDbmFromSnrX10(c.snr_x10);
        mc::signalReadingText(signal_txt, sizeof(signal_txt), signal_now);
        // Claude, S525 review: approximate after a restart (see the list row above). S528: 0 leaves the value empty.
        if (signal_now == 0) snprintf(sig, sizeof(sig), "%s", signal_txt);
        else if (c.signal_dbm == 0) snprintf(sig, sizeof(sig), "~%s (after a restart)", signal_txt);
        else snprintf(sig, sizeof(sig), "%s", signal_txt);
        snprintf(heard, sizeof(heard), "%s ago", age);
        snprintf(path_s, sizeof(path_s), "%s", c.path_len == 0 ? "direct" : "via a repeater");

        static const char* labels[6] = {"TYPE", "HOPS", "SIGNAL", "LAST HEARD", "PUBLIC KEY", "PATH"};
        const char*        values[6] = {typeName(c.type), hops, sig, heard, key, path_s};
        int                kv_y      = work_top + 76;
        for (int i = 0; i < 6; i++) {
            drawText(s, Face::Kv, rx, textBaseline(s, Face::Kv, kv_y, 30), labels[i], kDimmer);
            drawTextClipped(s, Face::Body, rx + 190, textBaseline(s, Face::Body, kv_y, 30),
                            W - (rx + 190) - kTmPad, values[i], kInk);
            kv_y += 30;
        }
        // S514/EST-455: the menu is where the actions live now; 'f' is the shortcut that skips it.
        drawText(s, Face::Body, rx, kv_y + 26, "Enter: actions for this node.", kDimmer);
        drawText(s, Face::Body, rx, kv_y + 48, "f: favourite. DM from the menu or the Chat page.", kDimmer);
    }

    // S556: the ONE repeater Ping sheet (same rows and look as the Map page's): drawn over the page while the
    // Ping engine fills it, with the 8 visible rows scrolled by v.ping_scroll. It replaces the node menu.
    if (v.ping != nullptr && v.ping_total > 0) {
        char title[40];
        snprintf(title, sizeof(title), "%s", v.ping->name[0] != '\0' ? v.ping->name : "Ping");
        if (v.ping_pw_edit) {
            drawPingPasswordEntry(s, title, v.ping_pw_text, v.ping_pw_len, v.ping_pw_cursor,
                                  v.ping_pw_remember);
        } else {
            int n = v.ping_total - v.ping_scroll;
            if (n > om::ui::kRxSheetMaxRows) n = om::ui::kRxSheetMaxRows;
            if (n < 0) n = 0;
            for (int i = 0; i < n; ++i) {
                om::ui::RxSheetLine row;
                if (!rptr::pingSheetLineAt(*v.ping, v.ping_scroll + i, &row)) {
                    row = om::ui::RxSheetLine();
                }
                g_ping_rows[i] = row;
                g_ping_lines[i].label   = g_ping_rows[i].label;
                g_ping_lines[i].value   = g_ping_rows[i].value;
                g_ping_lines[i].dim     = g_ping_rows[i].dim;
                g_ping_lines[i].focused = false;
            }
            drawChatSheet(s, title, "ping", g_ping_lines, n, 12, 56, 26);
        }
    } else if (v.trace != nullptr) {
        // S556 C-B4: the trace result is its own modal sheet and pre-empts the node menu.
        drawNodeMenu(s, v.store->c[v.order[v.focused >= 0 && v.focused < v.order_count ? v.focused : 0]],
                     v.menu_focus, v.now, false, false, v.trace);
    } else if (v.menu_open && v.order_count > 0 && v.store != nullptr) {
        const mc::Contact& c = v.store->c[v.order[v.focused >= 0 && v.focused < v.order_count ? v.focused : 0]];
        drawNodeMenu(s, c, v.menu_focus, v.now, v.menu_ping_pending, v.menu_trace_pending, nullptr);
    }

    // S513/EST-432: the advert key works on this page too, so it is a hint and not only the empty-list line.
    // S514/EST-449: `/` opens the search, and while the BAR has the focus it gets its own (shorter) hints.
    // S514/EST-455: with the menu up, the same three keys describe the sheet (Esc closes it).
    // S516/EST-480: the two shortcut hints are BACK ("a advert" -> "a adv").
    // S516/EST-482: the six PAGE KEYS no longer appear on this page, so the compact path is gone; the six
    // chips end at x=501 (measured on sans_hint11.bin), leaving 281 px to the right edge. Nothing is dropped.
    // S526 rA: 'f fav' is an ON chip while the FOCUSED node is a favourite (the toggle's own state, read from
    // the contact the box is on). The six chips are unchanged otherwise.
    bool fav_on = false;
    if (v.store != nullptr && v.order != nullptr && v.focused >= 0 && v.focused < v.order_count) {
        const int ci = v.order[v.focused];
        if (ci >= 0 && (size_t)ci < v.store->count) fav_on = v.store->c[ci].favourite;
    }
    static const HintItem hints_list[] = {{"<>", "view"}, {"Enter", "menu"}, {"s", "search"},
                                          {"esc", "back"}, {"f", "fav", false}, {"a", "adv"}};
    // S529 M4: the search is free text, so Super opens the picker there and the bar says so. Other Nodes
    // states do not type, so they carry no chip.
    static const HintItem hints_search[] = {{"type", "search"}, {"Super", "emoji"}, {"dn", "list"},
                                            {"esc", "clear/back"}};
    static const HintItem hints_menu[]   = {{"up/dn", "move"}, {"Enter", "choose"}, {"esc", "close"}};
    if (v.picker != nullptr && v.picker->open) {
        drawEmojiSheet(s, *v.picker);
        drawEmojiHintBar(s, tm::Page::Nodes);
    } else if (v.ping != nullptr && v.ping_total > 0) {
        // S556: the Ping sheet is modal; a result longer than the 8-row window adds up/dn scroll.
        // S556 F5: the bar always names the Password key, and the field's bar replaces it while typing.
        if (v.ping_pw_edit)
            drawHintBarSpecs(s, tm::Page::Nodes, kPingPasswordHints, kPingPasswordHintCount);
        else if (v.ping_scrollable)
            drawHintBarSpecs(s, tm::Page::Nodes, kPingSheetScrollHints, kPingSheetScrollHintCount);
        else
            drawHintBarSpecs(s, tm::Page::Nodes, kPingSheetHints, kPingSheetHintCount);
    } else if (v.trace != nullptr) {
        // S556 C-B4: the trace sheet is modal; only Esc closes it.
        static const HintItem hints_trace[] = {{"esc", "close"}};
        drawHintBar(s, tm::Page::Nodes, hints_trace, 1);
    } else if (v.menu_open)
        drawHintBar(s, tm::Page::Nodes, hints_menu, 3);
    else if (v.search_focused)
        drawHintBar(s, tm::Page::Nodes, hints_search, 4);
    else {
        HintItem bar[6];
        for (int i = 0; i < 6; ++i) bar[i] = hints_list[i];
        bar[4].on = fav_on;
        drawHintBar(s, tm::Page::Nodes, bar, 6);
    }
}

void drawNodeMenu(Screen& s, const mc::Contact& c, int focus, uint32_t now, bool ping_pending,
                  bool trace_pending, const ops::TraceView* trace) {
    const int W = kTmW, H = kTmH;

    NodeMenuContext ctx;
    ctx.advType      = c.type;
    ctx.hasKey       = !mc::contactKeyIncomplete(c.pub);
    ctx.favourite    = c.favourite;
    ctx.in_radio     = c.in_radio;   // S515/EST-465: Add to radio / Move to archive
    ctx.session_only = c.session_only;   // S516: "Save to SD" (main.cpp's nodeMenuRowCount sets it too)
    ctx.pathKnown    = mc::contactHasOutPath(c);
    // S515/EST-466: the Map row needs a position the map can actually draw (core/map_nodes.h owns the rule).
    ctx.hasPosition  = om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6);
    ctx.pingPending  = ping_pending;
    ctx.tracePending = trace_pending;
    NodeMenuRow rows[kMaxNodeMenuRows];
    const int   row_count = nodeMenuRows(ctx, rows, kMaxNodeMenuRows);
    if (row_count <= 0) return;

    // S514/EST-456: the trace result replaces the menu's rows (the L2's TraceView): one line per hop with its SNR,
    // then the SNR at this node, then the total.
    if (trace != nullptr) {
        const int shown = trace->count + 2;
        for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);
        const int sheet_w = 560;
        const int row_h   = 42;
        const int head_h  = 64;
        const int pad     = 16;
        const int count   = shown > 12 ? 12 : shown;
        const int sheet_h = 2 * pad + head_h + count * row_h;
        const int x0      = (W - sheet_w) / 2;
        const int x1      = x0 + sheet_w;
        const int y0      = H - kTmHintH - 8 - sheet_h;
        s.fillRect(x0, y0, sheet_w, sheet_h, kPanel);
        s.frame(x0, y0, sheet_w, sheet_h, 2, kAcc);
        drawTextClipped(s, Face::Title, x0 + 20, textBaseline(s, Face::Title, y0 + pad, 34), sheet_w - 40,
                        trace->node[0] ? trace->node : "Trace", kInk);
        char total[48];
        ops::traceTotalText(total, sizeof(total), *trace);
        drawTextClipped(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y0 + pad + 34, 22), sheet_w - 40,
                        total, kDim);
        s.hline(x0 + 1, x1 - 1, y0 + pad + head_h - 1, kLine);
        int ry = y0 + pad + head_h;
        for (int i = 0; i < count; ++i) {
            char label[64] = "";
            char value[24] = "";
            if (i < trace->count) {
                ops::traceHopLabel(label, sizeof(label), trace->hops[i]);
                // S525: a hop SNR is measured by that repeater and reported inside the TRACE frame — theirs, real.
                snprintf(value, sizeof(value), "SNR %.1f", (double)trace->hops[i].snr4 / 4.0);
            } else if (i == trace->count) {
                snprintf(label, sizeof(label), "at this node");
                // S525: this one is OUR receive reading, so it is dBm (the driver's "SNR" byte is a misread).
                // S528: the shared label makes a zero empty; the row below draws no value then.
                mc::signalReadingText(value, sizeof(value), trace->finalSignalDbm);
            } else {
                snprintf(label, sizeof(label), "%s", total);
            }
            drawTextClipped(s, Face::Row, x0 + 24, textBaseline(s, Face::Row, ry, row_h), sheet_w - 48 - 120,
                            label, kInk);
            if (value[0] != '\0')
                drawTextRight(s, Face::Hint, x1 - 24, textBaseline(s, Face::Hint, ry, row_h), value, kDim);
            if (i + 1 < count) s.hline(x0 + 8, x1 - 8, ry + row_h - 1, kRowLine);
            ry += row_h;
        }
        return;
    }
    if (focus < 0) focus = 0;
    if (focus >= row_count) focus = row_count - 1;

    // The confirm sheet's modal look: a dither scrim (Screen has no alpha blend), then a plate with the gold
    // 2 px outline. The hint bar is drawn after this function, so the keys stay readable.
    for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);

    const int sheet_w = 560;
    // S516: 9 rows at 42 px would leave the screen; S552 M1: 10 rows (Reset path added) need 32 px to stay
    // below the 26 px status bar (2*16 + 64 + 10*32 = 416; top 480-24-8-416 = 32). Same rule every draw.
    const int row_h   = row_count > 9 ? 32 : (row_count > 8 ? 36 : 42);
    const int head_h  = 64;
    const int pad     = 16;
    const int sheet_h = 2 * pad + head_h + row_count * row_h;
    const int x0      = (W - sheet_w) / 2;
    const int x1      = x0 + sheet_w;
    const int y0      = H - kTmHintH - 8 - sheet_h;

    s.fillRect(x0, y0, sheet_w, sheet_h, kPanel);
    s.frame(x0, y0, sheet_w, sheet_h, 2, kAcc);

    drawTextClipped(s, Face::Title, x0 + 20, textBaseline(s, Face::Title, y0 + pad, 34),
                    sheet_w - 40, c.name[0] ? c.name : "(no name)", kInk);
    char meta[96];
    char age[12];
    mc::formatAge(now, c.heard_at, age, sizeof(age));
    snprintf(meta, sizeof(meta), "%s \xc2\xb7 last heard %s ago%s", typeName(c.type), age,
             c.favourite ? " \xc2\xb7 favourite" : "");
    drawTextClipped(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y0 + pad + 34, 22),
                    sheet_w - 40, meta, kDim);
    s.hline(x0 + 1, x1 - 1, y0 + pad + head_h - 1, kLine);

    int ry = y0 + pad + head_h;
    for (int i = 0; i < row_count; ++i) {
        const bool f = (i == focus);
        if (f) {
            s.fillRect(x0 + 8, ry + 1, sheet_w - 16, row_h - 3, kSelBg);
            s.frame(x0 + 8, ry + 1, sheet_w - 16, row_h - 3, kTmRingW, kAcc);
        }
        // S515/EST-466: a dim row (the Map row of a node with no position) is drawn in the dimmer ink and keeps
        // its reason on the right; the focus band is unchanged, so the box can still land on it and say why.
        drawText(s, Face::Row, x0 + 24, textBaseline(s, Face::Row, ry, row_h), rows[i].label,
                 f ? (uint16_t)kAccInk : (rows[i].dim ? (uint16_t)kDimmer : (uint16_t)kInk));
        if (rows[i].value[0] != '\0') {
            drawTextRight(s, Face::Hint, x1 - 24, textBaseline(s, Face::Hint, ry, row_h), rows[i].value,
                          rows[i].valueAccent ? (uint16_t)kAcc : (rows[i].dim ? (uint16_t)kDimmer : (uint16_t)kDim));
        }
        if (i + 1 < row_count) s.hline(x0 + 8, x1 - 8, ry + row_h - 1, kRowLine);
        ry += row_h;
    }
}

}  // namespace ui
}  // namespace om
