// SPDX-License-Identifier: MIT
#include "chat_page.h"

#include <stdio.h>
#include <string.h>

#include "chrome.h"
#include "msg_outbox.h"      // S552 M2: split-send progress text ("sending i/N")
#include "emoji_sheet.h"     // S529 M3: the Super key's picker sheet
#include "launcher_page.h"   // drawText* / textBaseline
#include "nodes_page.h"      // drawTextClipped
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"

namespace om {
namespace ui {
namespace {

// ---- rounded plates (S513/EST-430) ------------------------------------------------------------------------
// The rounded fill and the card plate now live in chrome.cpp (drawRoundedRect / drawCardPlate), because the
// start menu's three app cards (S513/EST-432) draw the same style: one implementation, not two that can drift.
// One card of the list: name (left, clipped), unread badge (right, only when > 0), then the newest message as
// "sender: text" with its local HH:MM on the right. Both lines stay inside the card's padding.
void drawChatCard(Screen& s, const ChatRowView& r, const mc::CardRect& rect, bool focused) {
    drawCardPlate(s, rect.x, rect.y, rect.w, rect.h, kTmCardRadius, focused ? kTmRingW : 1,
                  focused ? (uint16_t)kAcc : (uint16_t)kLine, focused ? (uint16_t)kSelBg : (uint16_t)kPanel);

    const int pad  = 12;
    const int x0   = rect.x + pad;
    const int x1   = rect.x + rect.w - pad;
    const Font* hf = fontFor(Face::Hint);
    // S556 C-B11: "10".."99" and "99+" need a wider plate than the 18 px disc. Measure the badge text so the
    // name and scope keep their room and no count is capped to 9 any more.
    int badge_pill_w = 0;
    if (r.unread) {
        const int tw = (hf != nullptr && hf->ready()) ? hf->textWidth(r.left) : (int)strlen(r.left) * 6;
        badge_pill_w = tw + 8;
        if (badge_pill_w < 18) badge_pill_w = 18;
    }
    const int badge_w = r.unread ? badge_pill_w + 8 : 0;   // the badge plus its right gap
    const int num_w   = r.number > 0 ? 16 : 0;   // S552-H: the quiet "1".."8" at the card's left edge
    int scope_w = 0;
    if (r.scope[0] != '\0') {
        scope_w = (hf != nullptr && hf->ready()) ? hf->textWidth(r.scope) + 8
                                                 : (int)strlen(r.scope) * 6 + 8;
    }
    int name_w = x1 - x0 - num_w - badge_w - scope_w;
    // If a very long scope would squeeze the channel name to nothing, drop the scope label from this
    // card rather than hiding the name (the scope is still on the picker and in the open chat).
    if (scope_w > 0 && name_w < 70) {
        scope_w = 0;
        name_w  = x1 - x0 - num_w - badge_w;
    }

    if (r.number > 0) {
        char num[12];
        snprintf(num, sizeof(num), "%d", r.number);
        drawText(s, Face::Hint, x0, textBaseline(s, Face::Hint, rect.y + 6, 28), num, kDim);
    }
    drawTextClipped(s, Face::Row, x0 + num_w, textBaseline(s, Face::Row, rect.y + 6, 28), name_w, r.title,
                    focused ? (uint16_t)kAccInk : (uint16_t)kInk);
    if (scope_w > 0) {
        drawTextRight(s, Face::Hint, x1 - badge_w, textBaseline(s, Face::Hint, rect.y + 6, 28), r.scope, kDim);
    }

    if (r.unread) {
        // S556 C-B11: a filled red disc for one digit, a rounded pill when the text is wider ("10".."99",
        // "99+"), always at the card's top-right.
        const int by = rect.y + 6 + 14;
        if (badge_pill_w <= 18) {
            s.disc(x1 - 9, by, 9, kBad);
        } else {
            drawRoundedRect(s, x1 - badge_pill_w, by - 9, badge_pill_w, 18, 9, kBad);
        }
        drawTextCentred(s, Face::Hint, x1 - badge_pill_w / 2, textBaseline(s, Face::Hint, by - 9, 18), r.left,
                        kWhite);
    }

    // second line: the preview clipped, the time right-aligned in the same dim colour family as the L2's meta
    const int time_w = 44;
    drawTextClipped(s, Face::Meta, x0, textBaseline(s, Face::Meta, rect.y + 36, 24), (x1 - time_w - 8) - x0, r.body,
                    kDim);
    if (r.right[0]) drawTextRight(s, Face::Hint, x1, textBaseline(s, Face::Hint, rect.y + 38, 22), r.right, kDimmer);
}

// Draw one wrapped line: a byte range of the message, copied into a small scratch buffer because the draw
// helpers take C strings. A line whose message was cut gets a plain "..." — the font subset has no ellipsis
// glyph, and a row that ends mid-sentence with nothing after it reads like a bug.
void drawMsgLine(Screen& s, Face face, int x, int baseline, int max_w, const char* text, const mc::Line& ln,
                 bool cut, uint16_t colour, bool right, const MentionSpan* spans, int span_count,
                 uint16_t mention_colour) {
    char   buf[mc::kTextBytes + 4];
    size_t n = ln.len;
    if (n > sizeof(buf) - 4) n = sizeof(buf) - 4;
    if (text != nullptr && n > 0) memcpy(buf, text + ln.start, n);
    if (cut) {
        buf[n++] = '.';
        buf[n++] = '.';
        buf[n++] = '.';
    }
    buf[n] = '\0';

    const Font* f = fontFor(face);
    if (spans == nullptr || span_count <= 0 || f == nullptr || !f->ready()) {
        if (right) {
            drawTextRightClipped(s, face, x, baseline, max_w, buf, colour);
        } else {
            drawTextClipped(s, face, x, baseline, max_w, buf, colour);
        }
        return;
    }

    // S516/EST-481: the line carries mention spans (byte ranges in the DRAWN text, which `text` already is).
    // The pieces are drawn one after another at the font's own advance widths, so the accent starts and stops
    // on the mention's exact bytes. The wrap is measured over this SAME drawn text (main.cpp), so the line fits
    // exactly as measured: the hidden brackets cannot shift a break the drawing does not also have.
    int    cx = right ? (x - f->textWidth(buf)) : x;
    size_t at = 0;
    auto   piece = [&](size_t a, size_t b, uint16_t ink) {
        if (b <= a) return;
        char seg[mc::kTextBytes + 4];
        size_t m = b - a;
        if (m > sizeof(seg) - 1) m = sizeof(seg) - 1;
        memcpy(seg, buf + a, m);
        seg[m] = '\0';
        drawTextClipped(s, face, cx, baseline, max_w, seg, ink);
        cx += f->textWidth(seg);
    };
    for (int i = 0; i < span_count; ++i) {
        const long lo = (long)spans[i].start - (long)ln.start;
        const long hi = lo + (long)spans[i].len;
        if (hi <= 0 || lo >= (long)n) continue;
        const size_t a = (size_t)(lo < 0 ? 0 : lo);
        const size_t b = (size_t)(hi > (long)n ? (long)n : hi);
        if (a > at) piece(at, a, colour);
        piece(a, b, mention_colour);
        at = b;
    }
    if (at < n) piece(at, n, colour);
}

// --------------------------------------------------------------------------------- the message sheets (S515/EST-469)
// ONE bottom sheet, the node menu's house style: a dither scrim (Screen has no alpha blend), a panel with the gold
// 2 px outline, a two-line head, then one row per line. The message menu draws its rows focusable; the Info sheet
// passes no focus at all. One implementation, so the app cannot grow two menu looks.
// S524 r8: `SheetLine` and `drawChatSheet` are exported through chat_page.h, because the Map page's transmission
// menu and its two sheets use the same look.
}  // namespace

void drawChatSheet(Screen& s, const char* title, const char* sub, const SheetLine* rows, int count, int pad,
                   int head_h, int row_h) {
    if (rows == nullptr || count <= 0) return;
    const int W = kTmW, H = kTmH;
    for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);

    const int sheet_w = 620;
    const int sheet_h = 2 * pad + head_h + count * row_h;
    const int x0      = (W - sheet_w) / 2;
    const int x1      = x0 + sheet_w;
    int       y0      = H - kTmHintH - 8 - sheet_h;
    if (y0 < 4) y0 = 4;

    s.fillRect(x0, y0, sheet_w, sheet_h, kPanel);
    s.frame(x0, y0, sheet_w, sheet_h, 2, kAcc);
    drawTextClipped(s, Face::Title, x0 + 20, textBaseline(s, Face::Title, y0 + pad, 34), sheet_w - 40,
                    title != nullptr ? title : "", kInk);
    drawTextClipped(s, Face::Meta, x0 + 20, textBaseline(s, Face::Meta, y0 + pad + 34, 22), sheet_w - 40,
                    sub != nullptr ? sub : "", kDim);
    s.hline(x0 + 1, x1 - 1, y0 + pad + head_h - 1, kLine);

    int ry = y0 + pad + head_h;
    for (int i = 0; i < count; ++i) {
        const SheetLine& r = rows[i];
        if (r.focused) {
            s.fillRect(x0 + 8, ry + 1, sheet_w - 16, row_h - 3, kSelBg);
            s.frame(x0 + 8, ry + 1, sheet_w - 16, row_h - 3, kTmRingW, kAcc);
        }
        // A dim row keeps its reason on the right (the node menu's own rule); focus still lands on it so the
        // reason can be read, and Enter runs nothing.
        drawText(s, Face::Row, x0 + 24, textBaseline(s, Face::Row, ry, row_h), r.label,
                 r.focused ? (uint16_t)kAccInk : (r.dim ? (uint16_t)kDimmer : (uint16_t)kInk));
        if (r.value[0] != '\0')
            drawTextRight(s, Face::Hint, x1 - 24, textBaseline(s, Face::Hint, ry, row_h), r.value,
                          r.dim ? (uint16_t)kDimmer : (uint16_t)kDim);
        if (i + 1 < count) s.hline(x0 + 8, x1 - 8, ry + row_h - 1, kRowLine);
        ry += row_h;
    }
}

namespace {

// --------------------------------------------------------------------- the name picker (S516/EST-481)
// The suggestion pop-up sits just ABOVE the composer (Filip: "suggestion is a pop-up window with nodes matching
// already typed letters"). It is NOT modal: the composer keeps the caret between the brackets and every key still
// goes to the composer's mention mode. Each row is the name and a short tag (fav / radio); a plain SD/session row
// carries no tag. The house focus look is the selection box's: kSelBg inside a 2 px gold ring.
void drawMentionPicker(Screen& s, const ChatView& v, int composer_top) {
    if (!v.mention_pick || v.mention_count <= 0) return;
    const int row_h = 30;
    const int pad   = 8;
    const int pw    = 460;
    const int x0    = kTmPad;
    int       count = v.mention_count;
    if (count > om::ui::kMentionPickRows) count = om::ui::kMentionPickRows;
    const int ph = 2 * pad + count * row_h;
    int       y1 = composer_top - 6;
    int       y0 = y1 - ph;
    if (y0 < kTmChatTop) y0 = kTmChatTop;   // never over the page's title line

    s.fillRect(x0, y0, pw, ph, kPanel);
    s.frame(x0, y0, pw, ph, 2, kAcc);
    for (int i = 0; i < count; ++i) {
        const MentionRow& r  = v.mention_rows[i];
        const int         ry = y0 + pad + i * row_h;
        const bool        on = (i == v.mention_focus);
        if (on) {
            s.fillRect(x0 + 6, ry + 1, pw - 12, row_h - 3, kSelBg);
            s.frame(x0 + 6, ry + 1, pw - 12, row_h - 3, kTmRingW, kAcc);
        }
        drawTextClipped(s, Face::Row, x0 + 16, textBaseline(s, Face::Row, ry, row_h), pw - 120, r.name,
                        on ? (uint16_t)kAccInk : (uint16_t)kInk);
        const char* tag = r.favourite ? "fav" : (r.in_radio ? "radio" : "");
        if (tag[0] != '\0')
            drawTextRight(s, Face::Hint, x0 + pw - 16, textBaseline(s, Face::Hint, ry, row_h), tag,
                          on ? (uint16_t)kAccInk : (uint16_t)kDim);
        if (i + 1 < count) s.hline(x0 + 8, x0 + pw - 8, ry + row_h - 1, kRowLine);
    }
}

}  // namespace

mc::CardGrid chatCardGrid() {
    return mc::cardGrid(kTmPad, kTmCardWorkTop, kTmW - kTmPad, kTmH - kTmHintH, kTmCardGutter, kTmCardHeaderH,
                        kTmCardH, kTmCardGap);
}

void drawChat(Screen& s, const ChatView& v) {
    const int W = kTmW, H = kTmH;
    s.clear((uint16_t)kBg);
    drawStatusBar(s, v.clock, v.battery_pct, v.charging);

    // In open mode the head's right side says where the window is instead of counting: scrolled back, "how many
    // older / newer" is what the two Up/Down keys are FOR, and a bare count would hide that anything is missing.
    char head_right[96];
    if (v.open) {
        if (v.hidden_above > 0 && v.hidden_below > 0)
            snprintf(head_right, sizeof(head_right), "%d older \xc2\xb7 %d newer", v.hidden_above, v.hidden_below);
        else if (v.hidden_above > 0)
            snprintf(head_right, sizeof(head_right), "%d older", v.hidden_above);
        else if (v.hidden_below > 0)
            snprintf(head_right, sizeof(head_right), "%d newer", v.hidden_below);
        else
            snprintf(head_right, sizeof(head_right), "%d message%s", v.msg_count, v.msg_count == 1 ? "" : "s");
        // S513: a refused send wins the slot for a few seconds — the composer still holds the text, and this is
        // the one place on the page that already says something short-lived.
        if (v.notice != nullptr && v.notice[0] != '\0') {
            snprintf(head_right, sizeof(head_right), "%s", v.notice);
        } else if (v.sending) {
            // S552 M2: while a long message's remaining parts are still going out, the open chat head says so
            // ("sending 2/5"). Read-only; hidden on the last hand-over and on a give-up (the failure notice
            // still comes from the shared notice slot).
            char progress[24];
            om::mc::outboxProgressText(progress, sizeof(progress), v.sending, v.send_part, v.send_count);
            if (progress[0] != '\0') snprintf(head_right, sizeof(head_right), "%s", progress);
        }
        // S513/EST-440: the open CHANNEL's send scope leads the head's right text when it is not unscoped.
        // "scope #si · 12 messages" / "no scope · ..."; drawPageHead already draws this line in the dim face.
        // A DM thread has no channel scope, and an unscoped channel leaves the head exactly as it was.
        if (!v.dm_open && v.scope[0] != '\0') {
            char with_scope[128];
            snprintf(with_scope, sizeof(with_scope), "%.31s \xc2\xb7 %.90s", v.scope, head_right);
            snprintf(head_right, sizeof(head_right), "%.95s", with_scope);
        }
    } else {
        if (v.dm_count > 0) {
            snprintf(head_right, sizeof(head_right), "%d channel%s \xc2\xb7 %d unread \xc2\xb7 %d DM thread%s",
                     v.channel_count, v.channel_count == 1 ? "" : "s", v.unread_total, v.dm_count,
                     v.dm_count == 1 ? "" : "s");
        } else {
            snprintf(head_right, sizeof(head_right), "%d channel%s \xc2\xb7 %d unread", v.channel_count,
                     v.channel_count == 1 ? "" : "s", v.unread_total);
        }
    }
    const int head_bot = drawPageHead(s, "Chat", head_right);

    const int work_top = head_bot;

    // ============================================================ the list: two columns of cards (S513/EST-430)
    // Channels left, Direct messages right, equal widths, one card per chat. The geometry, the focus and the
    // scroll are all core/chat_cards.* — this block only walks what the model gives it.
    if (!v.open) {
        const mc::CardGrid g = chatCardGrid();
        static const char* const kHeads[mc::kCardCols] = {"Channels", "Direct messages"};
        for (int col = 0; col < mc::kCardCols; col++)
            drawText(s, Face::Meta, g.col_x[col], textBaseline(s, Face::Meta, g.y0, g.header_h), kHeads[col],
                     kDimmer);

        for (int col = 0; col < mc::kCardCols; col++) {
            const ChatRowView* list  = (col == mc::kColChannels) ? v.rows : v.dms;
            const int          count = (col == mc::kColChannels) ? v.row_count : v.dm_count;
            // The page never trusts a scroll it did not compute: clamp it to what this column can actually scroll.
            int scroll = v.scroll[col];
            const int max_scroll = (count > g.visible) ? count - g.visible : 0;
            if (scroll < 0) scroll = 0;
            if (scroll > max_scroll) scroll = max_scroll;

            for (int i = 0; i < count && i < kChatRows; i++) {
                const mc::CardRect rect = mc::cardRect(g, col, i, scroll);
                // A card the scroll has put outside the work box is not drawn, ever: the hint bar is not a
                // drawing area, and a half card would collide with it.
                if (rect.y < g.cards_y || rect.y + rect.h > g.y1) continue;
                drawChatCard(s, list[i], rect, col == v.focus_col && i == v.focus_row);
            }
        }

        // The DM column's empty state: the L2's own line, in the dim colour, and no card.
        if (v.dm_count == 0)
            drawText(s, Face::Body, g.col_x[mc::kColDms] + 12, textBaseline(s, Face::Body, g.cards_y, 24),
                     "No direct messages yet", kDim);

        // S552-H: the region quick-set sheet. Same bottom-sheet look as the Chat menu/Info; the visible
        // slice follows region_pick_scroll and the focused row carries the gold ring.
        if (v.region_pick_open && v.region_pick_count > 0) {
            SheetLine lines[kChatRegionPickVisibleRows];
            const int count = v.region_pick_count > kChatRegionPickRows ? kChatRegionPickRows
                                                                        : v.region_pick_count;
            int       scroll = v.region_pick_scroll;
            const int max_scroll = (count > kChatRegionPickVisibleRows) ? count - kChatRegionPickVisibleRows : 0;
            if (scroll < 0) scroll = 0;
            if (scroll > max_scroll) scroll = max_scroll;
            int shown = count - scroll;
            if (shown > kChatRegionPickVisibleRows) shown = kChatRegionPickVisibleRows;
            for (int i = 0; i < shown; ++i) {
                const ChatRegionPickRow& r = v.region_pick[scroll + i];
                lines[i].label   = r.label;
                lines[i].value   = r.value;
                lines[i].dim     = r.dim;
                lines[i].focused = (scroll + i == v.region_pick_focus);
            }
            drawChatSheet(s, v.region_pick_title, v.region_pick_sub, lines, shown, 16, 56, 30);
        }

        // S552-H: the New region text sheet (the same shared field painter the Settings scope page uses).
        if (v.scope_edit_open) {
            const int sheet_w = 620;
            const int sheet_h = 190;
            const int x0      = (W - sheet_w) / 2;
            int       y0      = H - kTmHintH - 8 - sheet_h;
            if (y0 < 4) y0 = 4;
            for (int y = 0; y < H; y += 2) s.fillRect(0, y, W, 1, kBg);
            s.fillRect(x0, y0, sheet_w, sheet_h, kPanel);
            s.frame(x0, y0, sheet_w, sheet_h, 2, kAcc);
            drawTextClipped(s, Face::Title, x0 + 20, textBaseline(s, Face::Title, y0 + 16, 34), sheet_w - 40,
                            v.scope_edit_title, kInk);
            const int fx = x0 + 20;
            const int fy = y0 + 66;
            const int fw = sheet_w - 40;
            const int fh = 52;
            s.fillRect(fx, fy, fw, fh, kFieldBg);
            s.frame(fx, fy, fw, fh, 2, kAcc);
            drawTextField(s, Face::Row, fx + 14, fy, fh, fw - 28, v.scope_edit_text, v.scope_edit_cursor,
                          kInk, false);
            char count[32];
            snprintf(count, sizeof(count), "%u / %u", (unsigned)v.scope_edit_len,
                     (unsigned)v.scope_edit_max);
            drawText(s, Face::Meta, fx + 4, textBaseline(s, Face::Meta, fy + fh + 10, 24), count, kDim);
            drawTextClipped(s, Face::Meta, fx + 4, textBaseline(s, Face::Meta, fy + fh + 38, 24), fw - 8,
                            v.scope_edit_hint, kDimmer);
        }
    }

    // ======================================================================================= one chat
    if (v.open) {
        char title[40];
        if (v.dm_open) snprintf(title, sizeof(title), "DM: %s", v.channel_name);
        else snprintf(title, sizeof(title), "# %s", v.channel_name);
        drawTextClipped(s, Face::Row, kTmPad, textBaseline(s, Face::Row, work_top, 34), W - 2 * kTmPad - 120,
                        title, kInk);

        // S555: the size table (core/chat_size.h) is the ONE source for the faces, the line boxes, the head
        // row, the gap and the composer height. The wrap/scroll in main.cpp reads the SAME row, so a break
        // and the line drawn here cannot disagree.
        const om::mc::MsgSizeSpec& ms = om::mc::chatDrawStyle(v.msg_size);
        const om::mc::ChatGeometry g  = chatGeometryFor(v.msg_size);
        const Face body_face   = faceOf(ms.body_face);
        const Face sender_face = faceOf(ms.sender_face);
        const Face time_face   = faceOf(ms.time_face);
        const Face composer_face = faceOf(ms.composer_face);

        // The window was decided in main.cpp by core/chatWindow (which messages fit, given their wrapped
        // heights), so this only walks what it was handed. Each message is one head line (time + who) and as many
        // body lines as its wrap says — S503: a long bot reply is READ, not cut to one line.
        int y = g.first_y;
        for (int i = 0; i < v.msg_count; i++) {
            const ChatView::Msg& m = v.msgs[i];
            const int lines = (m.line_count > 0) ? m.line_count : 1;
            // Never draw into the composer, whatever the caller says. chatMessageFits() compares against the
            // composer's own top (g.composer_top), the SAME number the composer box is drawn at below: the
            // old `> kTmChatBot + gap` let a message end 2 px into the composer box.
            if (!om::mc::chatMessageFits(g, y, lines)) break;
            // S515/EST-469: the selection box. The Nodes list's focus look, around the WHOLE message — its head
            // line (time + who) and every body line — drawn under the text so the frame never hides a glyph.
            // Four pixels wider than the text on both sides, because "around that message" has to read as one
            // block and not as two separate marks.
            if (i == v.sel) {
                const int sy = y - 2;
                const int sh = ms.head_h + lines * ms.line_h + 2;
                s.fillRect(kTmPad - 4, sy, W - 2 * (kTmPad - 4), sh, kSelBg);
                s.frame(kTmPad - 4, sy, W - 2 * (kTmPad - 4), sh, kTmRingW, kAcc);
            }
            // WHO said it decides WHERE it sits (Filip, S502: "my messages on the right, others on the left, so
            // it is clear who said what"). Incoming hugs the left edge under the time column; our own hugs the
            // right edge, with the age column kept clear. "you" replaces the node name here only — the frame on
            // the air still carries the node's real name.
            const int   left_x  = kTmChatBodyX0;
            const int   right_x = kTmChatBodyX1;
            const char* who     = m.outgoing ? "you" : m.sender;
            // S513/EST-439: our own line carries its delivery state AFTER the time ("09:12 delivered"), because
            // "the radio said it went out" is not the same as "the recipient acknowledged it" (dm_delivery.h).
            char stamp[32];
            if (m.outgoing && m.state[0] != '\0')
                snprintf(stamp, sizeof(stamp), "%s %s", m.hhmm, m.state);
            else
                snprintf(stamp, sizeof(stamp), "%s", m.hhmm);
            // Small keeps today's exact baseline (the time face's 20 px box inside the 22 px head row);
            // Medium/Large centre the larger time face in the taller head row with the same 2 px bottom pad.
            const int   base    = textBaseline(s, time_face, y, ms.head_h - 2);
            drawText(s, time_face, kTmPad + 4, base, stamp, kDimmer);
            // S515/EST-462: the dim time row, in the SAME ink family as the clock, drawn where it cannot collide:
            // after the sender's own width on an incoming line, and right-aligned just left of "you" on ours. The
            // widths and the gap are core/chat_meta.h's constants, so a host test pins both edges.
            const Font* meta_f = fontFor(sender_face);
            const Font* hint_f = fontFor(time_face);
            if (m.outgoing) {
                drawTextRightClipped(s, sender_face, right_x, base, right_x - left_x, who, kDim);
                const int you_w = (meta_f != nullptr && meta_f->ready()) ? meta_f->textWidth(who) : 0;
                const int meta_w = om::mc::metaOutgoingMaxW(left_x, right_x, you_w);
                if (m.meta[0] != '\0' && meta_w > 0) {
                    drawTextRightClipped(s, time_face, om::mc::metaOutgoingRight(right_x, you_w), base, meta_w,
                                         m.meta, kDimmer);
                }
            } else {
                drawTextClipped(s, sender_face, left_x, base, right_x - left_x, who, kAcc);
                const int who_w = (meta_f != nullptr && meta_f->ready()) ? meta_f->textWidth(who) : 0;
                const int age_w = (hint_f != nullptr && hint_f->ready() && m.age[0] != '\0')
                                      ? hint_f->textWidth(m.age)
                                      : 0;
                const int age_x  = W - kTmPad - age_w;
                const int meta_w = om::mc::metaIncomingMaxW(left_x, who_w, age_x);
                if (m.meta[0] != '\0' && meta_w > 0) {
                    drawTextClipped(s, time_face, om::mc::metaIncomingX(left_x, who_w), base, meta_w, m.meta,
                                    kDimmer);
                }
            }
            if (m.age[0])
                drawTextRight(s, time_face, W - kTmPad, base, m.age, kDimmer);
            for (int l = 0; l < lines; l++) {
                const int  by      = y + ms.head_h + l * ms.line_h;
                const bool lastCut = m.clipped && (l == lines - 1);
                drawMsgLine(s, body_face, m.outgoing ? right_x : left_x,
                            textBaseline(s, body_face, by, ms.line_h + 4), right_x - left_x, m.text, m.line[l],
                            lastCut, kInk, m.outgoing, m.mention, m.mention_count, kAcc);
            }
            y += ms.head_h + lines * ms.line_h + ms.gap_h;
        }
        if (v.msg_count == 0) {
            drawText(s, Face::Body, kTmPad + 58, kTmChatTop + 24,
                     v.dm_open ? "No messages in this thread yet." : "No messages on this channel yet.", kDim);
            if (!v.dm_open)
                drawText(s, Face::Body, kTmPad + 58, kTmChatTop + 48, "Type below and press Enter to send.",
                         kDimmer);
        }

        // ---- composer: one line, a caret, and the Send key hint. S513/EST-439: a DM thread gets the SAME
        // composer as a channel (Enter sends, a full queue keeps the text and the head says why).
        // S524 r6 (Filip): the composer's border says WHERE THE FOCUS IS. While the composer has it (no message
        // selected, no menu/Info sheet) the frame is the selection box's own ring — kTmRingW in kAcc; while a
        // message is selected it goes back to the plain 1 px kLine, so the two states cannot be confused. The fill
        // stays kPanel and the text/caret start 12 px in, clear of the 2 px ring.
        const bool composer_focus = v.sel < 0 && !v.menu_open && !v.info_open;
        // S555: the composer's top, height and text face follow the size table (g.composer_top ==
        // work_bot - composer_h - kChatComposerLift); the message guard above uses the SAME g.composer_top,
        // so the box can grow without the chat area ever running into it.
        const int  composer_h = ms.composer_h;
        const int  cy0        = g.composer_top;
        s.fillRect(kTmPad, cy0, W - 2 * kTmPad, composer_h, kPanel);
        s.frame(kTmPad, cy0, W - 2 * kTmPad, composer_h, composer_focus ? kTmRingW : 1,
                composer_focus ? (uint16_t)kAcc : (uint16_t)kLine);
        const int  bl    = textBaseline(s, composer_face, cy0, composer_h);
        const bool empty = (v.composer == nullptr || v.composer[0] == '\0');
        // S533 rR (R6): the counter sits between the text and the Enter cap. Its width is measured in the SHIPPED
        // hint font (never assumed), and the text field is narrowed by exactly that much + an 8 px gutter, so the
        // counter can never overlap the draft or the button. Only the open chat/DM composer draws one.
        const int   bw = 76, bh = 26;
        const int   bx = W - kTmPad - bw - 8, by = cy0 + (composer_h - bh) / 2;
        const Font* hf = fontFor(Face::Hint);
        const int   counter_w = (v.byte_counter != nullptr && v.byte_counter[0] != '\0' && hf != nullptr &&
                                 hf->ready())
                                    ? hf->textWidth(v.byte_counter)
                                    : 0;
        int field_w = W - 2 * kTmPad - 130;
        if (counter_w > 0) {
            const int counter_left = bx - 8 - counter_w;
            const int room         = counter_left - 8 - (kTmPad + 12);
            if (room > 80 && room < field_w) field_w = room;
        }
        // S516 (Claude, review of EST-481): in mention mode the draft ends in the auto ']' and the caret sits
        // just before it. Drawn as three parts (text before the caret, the caret, then the ']' moved 4 px right)
        // because a caret drawn over the text covered the bracket's thin stroke: "@[Al" read as if the ']'
        // were missing.
        const Font*  f       = fontFor(composer_face);
        const size_t clen    = empty ? 0 : strlen(v.composer);
        const bool   split   = !empty && v.mention_active && clen > 0 && v.composer[clen - 1] == ']';
        // S533 rR (R3): the composer is 1024 bytes now, so this mention copy must hold all 1023 of them.
        static char  before[1024];
        if (split) {
            const size_t k = (clen - 1 < sizeof(before) - 1) ? clen - 1 : sizeof(before) - 1;
            memcpy(before, v.composer, k);
            before[k] = '\0';
        }
        if (empty) {
            drawText(s, composer_face, kTmPad + 12, bl,
                     v.dm_open ? "message this contact, Enter sends" : "message the channel, Enter sends",
                     kDimmer);
            // S526 rG (2d): even an empty field shows where typing will land.
            drawTextField(s, composer_face, kTmPad + 12, cy0, composer_h, field_w, "", 0, kAcc, false);
        } else if (split) {
            // Mention mode keeps its own caret rule (before the auto ']'), because Right there means "leave
            // the mention"; the shared caret painter is used everywhere else. S533 rR: a long draft in mention
            // mode is CLIPPED to the same field width the counter reserved, and the caret stops at its edge, so
            // the bracket and caret can never run under the counter.
            const int text_x = kTmPad + 12;
            drawTextClipped(s, composer_face, text_x, bl, field_w, before, kInk);
            const int tw = (f && f->ready()) ? f->textWidth(before) : 0;
            int       cx = text_x + tw + 2;
            const int caret_max = text_x + field_w - 2;
            if (cx > caret_max) cx = caret_max;
            // S555: the caret follows the composer face inside the (possibly taller) box, the same cap
            // drawTextField uses (font line height, never taller than the box minus 4 px).
            const int caret_h = om::mc::chatCaretHeight(composer_h, (f && f->ready()) ? f->lineHeight() : 0);
            s.fillRect(cx, cy0 + (composer_h - caret_h) / 2, 2, caret_h, kAcc);
            drawText(s, composer_face, cx + 4, bl, "]", kInk);
        } else {
            drawTextField(s, composer_face, kTmPad + 12, cy0, composer_h, field_w, v.composer,
                          v.composer_cursor, kInk, false);
        }
        if (counter_w > 0) {
            const uint16_t cc = v.counter_danger ? (uint16_t)kBad
                                : v.counter_warn ? (uint16_t)kWarn
                                                 : (uint16_t)kDimmer;
            drawText(s, Face::Hint, bx - 8 - counter_w,
                     textBaseline(s, Face::Hint, cy0, composer_h), v.byte_counter, cc);
        }
        // S516/EST-481: the suggestion pop-up sits just above the composer, so the pick and the draft are read
        // together. Drawn before the key caps so the caps stay on top of nothing important.
        drawMentionPicker(s, v, cy0);
        // S514/EST-444 (Filip): no filled "Send" button — the physical key is named in the hint bar's own cap
        // style, "↵ Enter". Empty draft = dim, text = normal ink; Enter sends exactly as before.
        drawEnterKeyCap(s, bx, by, bw, bh, empty ? (uint16_t)kDimmer : (uint16_t)kInk);

        // ---- S515/EST-469: the message menu and the Info sheet, in the node menu's house style, above the page
        // (the composer goes under the scrim, so it is plain that typing is off while a sheet is up). The hint bar
        // is drawn after this, so its keys stay readable.
        if (v.info_open && v.info_count > 0) {
            static SheetLine lines[kMaxInfoRows];
            for (int i = 0; i < v.info_count && i < kMaxInfoRows; ++i) {
                lines[i].label   = v.info[i].label;
                lines[i].value   = v.info[i].value;
                lines[i].dim     = false;
                lines[i].focused = false;
            }
            // 14 rows of 26 px + the 56 px head + 12 px pads is 444 px: the tallest sheet that still clears the
            // hint bar at 800x480, which is why kMaxInfoRows is what it is (the builder makes "+N more" fit).
            drawChatSheet(s, v.info_title, v.info_sub, lines, v.info_count, 12, 56, 26);
        } else if (v.menu_open && v.menu_count > 0) {
            static SheetLine lines[kMaxChatMenuRows];
            for (int i = 0; i < v.menu_count && i < kMaxChatMenuRows; ++i) {
                lines[i].label   = v.menu[i].label;
                lines[i].value   = v.menu[i].value;
                lines[i].dim     = v.menu[i].dim;
                lines[i].focused = (i == v.menu_focus);
            }
            drawChatSheet(s, v.menu_title, v.menu_sub, lines, v.menu_count, 16, 64, 42);
        }
    }

    // S516/EST-478: Settings is the diamond in the page-key cluster; the old `, settings` chip is gone.
    // S552-H: the channel column adds R = region quick-set; the number hints live on the cards themselves.
    static const HintItem hints_list[] = {{"Enter", "open"}, {"esc", "back"}, {"up/dn", "move"},
                                          {"l/r", "column"}, {"r", "region"}};
    static const HintItem hints_region_pick[] = {{"up/dn", "move"}, {"Enter", "apply"},
                                                 {"backspace", "remove"}, {"esc", "close"}};
    static const HintItem hints_scope_edit[] = {{"type", "write"}, {"Enter", "apply"}, {"esc", "back"}};
    // S524: a focused DM card can be deleted with Backspace; the channel column has no delete, so it keeps the
    // normal bar. Same chip style as the rest. S524 r2: the `l/r column` chip belongs here too; this page has the
    // full bar since EST-482, so all five fit and none may be dropped.
    static const HintItem hints_list_dm[] = {{"Enter", "open"}, {"esc", "back"},      {"up/dn", "move"},
                                             {"l/r", "column"}, {"backspace", "delete"}};
    // S529 M3: the composer bar names Super = emoji. S552 K3: it also names Up = select, the first step of
    // every message action (reply, copy, DM, map, node, info). The five chips fit the full 800 px bar.
    // The list is core/ui_hints.h's kChatOpenHints, host-tested.
    // S529 M3: while the picker is up it owns the keys. S529 M4: the bar itself is drawEmojiHintBar(), the
    // same one Settings/Nodes/RPTR use, so the sheet's keys are named once.
    // S515/EST-469: three states of the open chat, each with the keys that actually work there. Up/Down no
    // longer SCROLL — that was S503's "up/dn scroll". Up enters the selection box, and the box is what moves.
    // S524 r3: r replies and c copies the selected message, without opening the menu.
    static const HintItem hints_sel[]  = {{"up/dn", "move"}, {"Enter", "menu"}, {"r", "reply"},
                                          {"c", "copy"},     {"esc", "type"}};
    static const HintItem hints_menu[] = {{"up/dn", "move"}, {"Enter", "choose"}, {"esc", "close"}};
    static const HintItem hints_info[] = {{"esc", "close"}};
    // S516/EST-481: mention mode has its own keys (and they are the ones that actually work: Enter picks, it
    // does NOT send). S529 M4: Super still opens the emoji picker while mentioning, so that chip is here too.
    static const HintItem hints_mention[] = {{"up/dn", "choose"}, {"Enter", "pick"}, {"Super", "emoji"},
                                             {"esc", "close"}};
    // S529 M3: the sheet is drawn after the whole page (and above its menu/info sheets, which cannot be open
    // together with it) but BEFORE the hint bar, so the picker's keys stay readable.
    const bool picker_open = v.open && v.picker != nullptr && v.picker->open;
    if (picker_open) drawEmojiSheet(s, *v.picker);

    // A DM thread types and sends exactly like a channel (EST-439), so the two open states share one hint bar.
    if (picker_open)
        drawEmojiHintBar(s, tm::Page::Chat);
    else if (!v.open && v.scope_edit_open)
        drawHintBar(s, tm::Page::Chat, hints_scope_edit, 3);
    else if (!v.open && v.region_pick_open)
        drawHintBar(s, tm::Page::Chat, hints_region_pick, 4);
    else if (!v.open && v.focus_col == mc::kColDms && v.dm_count > 0)
        drawHintBar(s, tm::Page::Chat, hints_list_dm, 5);
    else if (!v.open)
        drawHintBar(s, tm::Page::Chat, hints_list, 5);
    else if (v.info_open)
        drawHintBar(s, tm::Page::Chat, hints_info, 1);
    else if (v.menu_open)
        drawHintBar(s, tm::Page::Chat, hints_menu, 3);
    else if (v.sel >= 0)
        drawHintBar(s, tm::Page::Chat, hints_sel, 5);
    else if (v.mention_active && v.mention_pick)
        // S556 C-B2: the mention bar names the pop-up's keys only while the pop-up is actually visible.
        drawHintBar(s, tm::Page::Chat, hints_mention, 4);
    else
        drawHintBarSpecs(s, tm::Page::Chat, kChatOpenHints, kChatOpenHintCount);
}

}  // namespace ui
}  // namespace om
