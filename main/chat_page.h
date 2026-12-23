// SPDX-License-Identifier: MIT
// The Chat page: the channel list, and an open channel with its composer (shots/2026-11-13-chat.png).
//
// The view is filled by main.cpp from the store under the store's lock, then drawn without one: a screen that
// held a lock for the length of a panel blit would be holding it far longer than the drawing needs.
//
// Two modes in one page, because that is how the L2 works and how Filip reads it: the list is where unread
// shows, the open chat is where typing happens. Esc goes back one level, never out of the app from inside a
// chat (the Launcher's Esc still does, which is where "back" ends).
#pragma once

#include <stdint.h>

#include "chat_cards.h"    // mc::CardGrid: the two-column card geometry and focus rules (S513)
#include "chat_layout.h"   // mc::Line / kMaxLines: the wrap the view carries (S503)
#include "chat_size.h"     // S555: ONE message size table for wrap, scroll and draw
#include "chat_meta.h"     // S515/EST-462: kChatMetaCap + the head-line pixel arithmetic
#include "chat_select.h"   // S515/EST-469: the selection, the message menu's rows and the Info sheet's lines
#include "chat_mentions.h"      // S516/EST-481: the "@Name" drawn form and its accent spans
#include "chat_mention_edit.h"  // S516/EST-481: the composer's mention mode and the picker's rows
#include "emoji_picker.h"       // S529 M3: the Super key's emoji state machine (pure, host-tested)
#include "mc_store.h"
#include "screen.h"
#include "tm_theme.h"

namespace om {
namespace ui {

constexpr int kChatRows = 8;   // cards per column the view can carry (more than the four a column shows)

// -------------------------------------------------------------------------------------- card geometry (S513)
// The list state is two columns of rounded cards, not one 64 px row per channel (Filip: "make channels like
// rectangles in two columns, so first column is channels, the second is DMs"). These are the ONE numbers the
// drawing and main.cpp's scroll decision share; core/chat_cards.* turns them into rects, focus moves and scrolls.
constexpr int kTmCardGutter  = 16;   // between the two columns; an odd leftover pixel stays there
constexpr int kTmCardHeaderH = 30;   // the "Channels" / "Direct messages" label band above the cards
constexpr int kTmCardH       = 68;   // one card: a 17 px name line and a 12 px preview line, comfortably
constexpr int kTmCardGap     = 10;   // vertical space between two cards in a column
constexpr int kTmCardRadius  = 6;    // rounded corners, on the card and on its focus ring
constexpr int kTmCardWorkTop = kTmStatusH + kTmHeadH;   // the head's line: where the columns start

// The grid this page draws in AND main.cpp scrolls by, built from the numbers above and `tm_theme.h`. One function,
// so a scroll decision and a draw cannot use two different geometries.
mc::CardGrid chatCardGrid();

// --------------------------------------------------------------------------------------- message geometry
// S555: the message size (faces, line box, head row, gap, composer height) lives in core/chat_size.h, ONE
// table read by main.cpp's wrap/scroll and by this page's drawing. The widths below are fixed at every
// size; the vertical layout is derived by chatGeometryFor() from that table, so the message area and the
// composer box cannot overlap or drift apart.
constexpr int kTmChatBodyX0 = kTmPad + om::mc::kChatBodyLeftInset;    // incoming text under the time column
constexpr int kTmChatBodyX1 = kTmW - kTmPad - om::mc::kChatBodyRightInset;   // outgoing keeps the age column
constexpr int kTmChatBodyW  = kTmChatBodyX1 - kTmChatBodyX0;
constexpr int kTmChatTop    = kTmStatusH + kTmHeadH + om::mc::kChatTitleBandH;   // title line's bottom

// The open chat's vertical layout at one size, built from the same table main.cpp budgets with.
constexpr om::mc::ChatGeometry chatGeometryFor(om::mc::MsgSize size) {
    return om::mc::chatGeometry(size, kTmH - kTmHintH, kTmChatTop);
}
static_assert(kTmChatBodyW > 0, "the chat geometry must leave room for text");
static_assert(chatGeometryFor(om::mc::MsgSize::Small).area_height > 0 &&
                  chatGeometryFor(om::mc::MsgSize::Large).area_height > 0,
              "every message size must leave room for text above its composer");

struct ChatRowView {
    char        left[8] = "";      // the unread count as drawn in the badge (list) or "09:12" (messages)
    const char* title = "";        // the channel / DM name (list), or the sender (messages)
    const char* body = "";         // "sender: text" (list), or the message text
    char        right[8] = "";     // the newest message's local HH:MM (list), or the age (messages)
    bool        outgoing = false;
    bool        unread = false;
    // S552-H: the Chat list's quiet number key hint (1..8, channel cards only) and the channel's scope
    // label ("#si" / "no scope"; empty for Default and for DM cards).
    int         number = 0;
    char        scope[40] = "";
};

// S552-H: the region picker sheet over the Chat list. Rows: Default, No scope, the saved regions (leading
// '#'), New region... The sheet shows at most kChatRegionPickVisibleRows at once and scrolls with focus.
constexpr int kChatRegionPickRows        = 16;   // 2 + kRegionListMax(12) + 1, with one spare
constexpr int kChatRegionPickVisibleRows = 9;

struct ChatRegionPickRow {
    char label[36] = "";
    char value[8] = "";   // "now" on the row matching the channel's current setting
    bool dim = false;
};

struct ChatView {
    bool open = false;

    // ---- list mode: two columns of cards (S513/EST-430)
    // `rows` is the Channels column, `dms` the Direct messages column. The page draws BOTH from the model, so the
    // DM slices only fill `dms`/`dm_count` and never touch the layout. An empty column draws the L2's "No direct
    // messages yet" line.
    ChatRowView rows[kChatRows];      // Channels (column 0)
    int         row_count = 0;
    ChatRowView dms[kChatRows];       // Direct messages (column 1), newest thread first
    int         dm_count = 0;
    int         focus_col = mc::kColChannels;   // an empty column cannot take focus
    int         focus_row = 0;
    int         scroll[mc::kCardCols] = {0, 0}; // each column scrolls by itself to keep its focused card visible
    int         channel_count = 0;
    int         unread_total = 0;

    // ---- open mode
    // S555: the LIVE message size (Settings > OM Lite > CHAT > Message size). main.cpp sets it from the
    // store each frame, and the page draws the message body / head line / composer at this size.
    mc::MsgSize msg_size = mc::MsgSize::Small;
    int  channel = 0;
    char channel_name[32] = "";
    bool dm_open = false;               // S513/EST-434: the open chat is a DM thread, not a channel
    // S513/EST-440: the open CHANNEL's send scope as the head words — "scope #si" / "no scope", or
    // empty when it is unscoped (Default with no node default, the state today). Unused for a DM.
    char scope[32] = "";
    int  msg_count = 0;
    // A channel's messages, oldest first, already windowed to what fits (S503: the window moves with `scroll`).
    struct Msg {
        char        hhmm[8];
        char        sender[mc::kNameBytes];
        char        text[mc::kTextBytes];
        char        age[8];
        // S513/EST-439: an OUTGOING message's delivery state, after the time: "sending", "delivered",
        // "no confirmation" (the L2's DmState words, dm_delivery.h; the font has no check glyph, so the word is
        // what is drawn). Empty for an incoming message.
        char        state[20];
        // S515/EST-462: the dim time-row tail after the sender — hops/via, bytes, copies ("3 hops via X · 87 B ·
        // heard 2×"). Built by core/chat_meta.* so the text is pinned by a host test; the page only clips it.
        char        meta[mc::kChatMetaCap];
        bool        outgoing;
        // The wrap, as byte ranges into `text` (S503). The wrap itself is decided by core/chat_layout.*, so the
        // page only draws what it is given.
        uint8_t     line_count;
        bool        clipped;                  // the text did not fit: the last line is drawn with an ellipsis
        mc::Line    line[mc::kMaxLines];
        // S516/EST-481: `text` above is the DRAWN form (an "@[Name]" token already reads "@Name"), built by
        // core/chat_mentions.* from the stored text. These spans are byte ranges INTO `text` — the '@' plus the
        // name — so drawMsgLine can put the accent colour on exactly them. The stored message (the ring, the card
        // log, Info) is never touched.
        uint8_t     mention_count;
        MentionSpan mention[om::ui::kMentionMaxSpans];
    } msgs[kChatRows];
    // How much older history the window leaves out, for the two indicators. `hidden_below` is >0 only when the
    // user has scrolled back: the newest messages are then below the window, not shown.
    int hidden_above = 0;
    int hidden_below = 0;
    const char* composer = "";
    size_t      composer_cursor = 0;   // S526 rG: caret byte index (mention mode puts it before the auto ']')
    // S533 rR (R6): the composer's byte counter, decided by core/msg_counter.* and coloured by the page. Only
    // the open chat/DM composer has one.
    const char* byte_counter  = "";
    bool        counter_warn  = false;
    bool        counter_danger = false;
    // S529 M3: the Super key's picker, when it is open. The page draws the sheet and the picker's own hint
    // bar; main.cpp owns the state and feeds it keys.
    const emoji::Picker* picker = nullptr;
    // S516/EST-481: the composer's mention mode and the name picker. `mention_active` = the draft's tail is
    // "@[typed]" and the caret sits before the auto ']'; `mention_pick` = the suggestion pop-up is up (Esc closes
    // it without leaving the draft). The rows are COPIES taken out of the node table under StoreLock.
    bool        mention_active = false;
    bool        mention_pick   = false;
    int         mention_focus  = 0;
    int         mention_count  = 0;
    MentionRow  mention_rows[om::ui::kMentionPickRows];
    // S513: a transient line that replaces the head's right-hand status while it is set ("radio busy, not sent").
    // It lives in the same slot as "N messages" so the composer and the message list keep their geometry.
    const char* notice = nullptr;
    // S552 M2: split-send progress (read-only). `sending` is true while the outbox still has parts to hand
    // over, and `send_part`/`send_count` word the head's "sending i/N"; cleared when the last part goes out.
    bool        sending = false;
    int         send_part = 0;
    int         send_count = 0;

    // ---- S515/EST-469: the selection box, the message menu and the Info sheet
    int sel = -1;                  // index into `msgs`, -1 = not selecting
    // The menu is a sheet in the node menu's style (one menu look in the app). Its rows are built by
    // core/chat_select.h from the selected message's kind and the node it resolves to.
    bool          menu_open = false;
    int           menu_focus = 0;
    int           menu_count = 0;
    ChatMsgRow    menu[kMaxChatMenuRows];
    char          menu_title[40] = "";
    char          menu_sub[48] = "";
    // The Info sheet: no focus, no scrolling — Esc closes it back to the selection box.
    bool       info_open = false;
    int        info_count = 0;
    InfoRow    info[kMaxInfoRows];
    char       info_title[40] = "";
    char       info_sub[48] = "";

    // ---- S552-H: the Chat list's region quick-set sheet and the New region text sheet
    bool              region_pick_open = false;
    int               region_pick_focus = 0;
    int               region_pick_scroll = 0;
    int               region_pick_count = 0;
    char              region_pick_title[40] = "";
    char              region_pick_sub[64] = "";
    ChatRegionPickRow region_pick[kChatRegionPickRows];
    bool        scope_edit_open = false;
    char        scope_edit_title[32] = "";
    char        scope_edit_hint[64] = "";
    const char* scope_edit_text = "";
    size_t      scope_edit_len = 0;
    size_t      scope_edit_cursor = 0;
    size_t      scope_edit_max = 0;

    // ---- chrome
    const char* clock = "--:--:--";
    int         battery_pct = -1;
    bool        charging = false;
};

void drawChat(Screen& s, const ChatView& v);

// S524 r8: the app's ONE bottom-sheet look (dither scrim, panel with the gold 2 px outline, a two-line
// head, then one row per line). The Chat page's message menu / Info sheet and the Map page's transmission
// menu / hop list / Details sheet all draw through this, so the app cannot grow two menu looks.
struct SheetLine {
    const char* label   = "";
    const char* value   = "";
    bool        dim     = false;
    bool        focused = false;
};
void drawChatSheet(Screen& s, const char* title, const char* sub, const SheetLine* rows, int count, int pad,
                   int head_h, int row_h);

}  // namespace ui
}  // namespace om
