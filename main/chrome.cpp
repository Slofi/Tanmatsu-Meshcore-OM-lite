// SPDX-License-Identifier: MIT
#include "chrome.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"   // taskENTER_CRITICAL: the radio task publishes, the main task draws

#include "launcher_page.h"   // textBaseline / drawText* — the one place the baseline math lives
#include "nodes_page.h"      // S527 v108: drawTextClipped, so a long pop-up head or notice never runs past its plate
#include "chat_layout.h"     // S516: the UTF-8-safe wrapper the pop-up reuses (host-tested)
#include "fkey_icons.h"      // S516: the stock launcher's F-key shapes, 16x16
#include "chat_mentions.h"   // S516/EST-481: the pop-up shows the DRAWN "@Name" (brackets hidden)
#include "text_edit.h"       // S526 rG: the caret painter walks UTF-8 by code point (one model, host-tested)
#include "nodes_fresh.h"      // S515/EST-461: the dot mask's bits (GLOBAL scope: see the note below)
#include "volume_popup.h"    // S516/EST-478: the volume pop-up's text and placement (pure, host-tested)
#include "status_bar.h"      // S526 rC: battery text + the Wi-Fi icon's pure rules
#include "wifi_status.h"     // S526 rC: the REAL Wi-Fi probe result, cached off the draw path
#include "radio_health.h"    // S552 K4: the status bar's honest radio-health marker
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"   // the L2 palette: one source of truth, never copied

namespace om {
namespace ui {
namespace {

// ---- the app's ONE notice (S513/EST-435) ----------------------------------------------------------------------
// Filled by noticeSet() from whichever task decided it, copied out by noticeText() on the main task. The lock is a
// critical section, not a mutex: the longest it is ever held is one short copy, so it cannot delay the radio.
portMUX_TYPE g_notice_mux = portMUX_INITIALIZER_UNLOCKED;

struct NoticeSlot {
    // 64, not 40: S513/EST-437's "New node: <name> (<type>)" can reach 44 bytes (a 23-character advert name and
    // "repeater"), and a truncated node name would be worse than a wider plate.
    char     text[64] = {0};
    int64_t  until_us = 0;     // esp_timer time after which it is no longer live
};

NoticeSlot g_notice;
uint32_t   g_notice_gen = 0;   // bumped by every set/clear, under the same lock (S513, Claude)
char       g_notice_copy[64] = {0};   // the reader's own copy: drawn text never changes under the drawer

// ---- the new-message pop-up (S515/EST-467) --------------------------------------------------------------------
// The radio task publishes the newest message here (text + its chat key); the main task consumes it once per
// loop pass, applies core/msg_popup.h's rules and draws it. Same critical-section discipline as the notice.
portMUX_TYPE g_popup_mux = portMUX_INITIALIZER_UNLOCKED;

struct PendingPopup {
    char      head[64]  = {0};
    char      text[192] = {0};
    PopupChat chat      = PopupChat::None;
    uint8_t   channel   = 0;
    uint8_t   peer[32]  = {0};
    uint32_t  count     = 0;   // messages published since the main task last polled
};

PendingPopup g_pending_popup;
MsgPopup     g_popup;              // main task's state (see core/msg_popup.h)
uint32_t     g_popup_gen   = 0;    // bumped by every show/replace/dismiss
char         g_popup_live_head[64]  = {0};   // the text of the popup on the glass, committed with the state
char         g_popup_live_text[192] = {0};
char         g_popup_head_copy[64]  = {0};
char         g_popup_text_copy[192] = {0};

// Greedy word wrap for the pop-up's body, at most three lines. The font is the device's own face; "..." is
// ASCII on purpose (the generated font carries Latin-1 + Latin Extended-A, not U+2026).
// S516/EST-472 item 7: this used to be a byte-by-byte greedy wrap, so a full 95-byte line could end INSIDE a
// multi-byte character (a Slovenian "č" became two bytes of garbage on the plate). It now reuses
// om::mc::wrapText — the SAME wrapper the chat page draws with, whose "a multi-byte sequence is never cut" rule is
// host-tested (test_layout, also in the ASan stage). The pop-up is capped at three lines, so a fourth or a clipped
// tail becomes "...".
int measurePopup(void* ctx, const char* ptr, int len) {
    const Font* f = (const Font*)ctx;
    return (f != nullptr && f->ready()) ? f->textWidthRange(ptr, len) : 0;
}

int wrapPopupLines(const Font* f, const char* text, int maxw, char out[3][96]) {
    const char* src = text != nullptr ? text : "";
    const om::mc::Wrapped w = om::mc::wrapText(src, maxw, measurePopup, (void*)f);
    int        n    = w.count < 3 ? (int)w.count : 3;
    const bool more = w.clipped || w.count > 3;
    if (n == 0) {
        out[0][0] = '\0';
        return 0;
    }
    for (int i = 0; i < n; ++i) {
        int len = (int)w.line[i].len;
        if (len > 95) len = 95;   // wrapText never splits a sequence, and its lines fit the width
        memcpy(out[i], src + w.line[i].start, (size_t)len);
        out[i][len] = '\0';
    }
    if (more) {
        char* last = out[n - 1];
        while (last[0] != '\0' && f != nullptr && f->ready() &&
               f->textWidth(last) + f->textWidth("...") > maxw) {
            size_t l = strlen(last);
            while (l > 0 && ((unsigned char)last[l - 1] & 0xC0) == 0x80) --l;   // never split a UTF-8 sequence
            if (l == 0) break;
            last[l - 1] = '\0';
        }
        const size_t l = strlen(last);
        if (l + 4 < 96) snprintf(last + l, 96 - l, "...");
    }
    return n;
}

// S526 (Filip): the new-message pop-up and the one notice sit in the UPPER LEFT, 8 px in from the edge and 8 px
// under the status bar, not in the centre where they hid the map and its traces.
constexpr int kPopupCornerX = 8;
constexpr int kPopupCornerY = kTmStatusH + 8;

void drawMessagePopup(Screen& s, const MsgPopupView& v) {
    const int W = kTmW, H = kTmH;

    static char lines[3][96];
    const Font* bf = fontFor(Face::Body);
    // S527 v108 (Filip: "make the MSG and 'new node', etc pop-ups smaller, now they take up a lot of the screen"):
    // 560 -> 400 px wide, the head in the Row face (17 px) instead of Title (22), body lines 22 -> 18 px, tighter
    // padding. A one-line message is now 400x58 (was 560x84), about half the area.
    const int   pw = 400;
    int         n  = wrapPopupLines(bf, v.text, pw - 28, lines);

    const int ph = 8 + 22 + n * 18 + (v.extra > 0 ? 18 : 0) + 8;
    // S526 (Filip: "should be displayed in a upper left corner, not at the center, as it blocks the map view
    // and I cant see the traces"): top-left, just under the status bar. Size unchanged.
    (void)W;
    (void)H;
    const int px = kPopupCornerX;
    const int py = kPopupCornerY;

    drawRoundedRect(s, px, py, pw, ph, 8, kPanel2);
    s.frame(px, py, pw, ph, 2, kAcc);
    drawTextClipped(s, Face::Row, px + 14, textBaseline(s, Face::Row, py + 8, 22), pw - 28, v.head, kAccInk);
    int ly = py + 30;
    for (int i = 0; i < n; ++i) {
        drawText(s, Face::Body, px + 14, textBaseline(s, Face::Body, ly, 18), lines[i], kInk);
        ly += 18;
    }
    if (v.extra > 0) {
        char more[40];
        snprintf(more, sizeof(more), "+%u more", (unsigned)v.extra);
        drawText(s, Face::Body, px + 14, textBaseline(s, Face::Body, ly, 18), more, kDim);
    }
}

// ---- the volume pop-up (S516/EST-478) -------------------------------------------------------------
// main.cpp owns the key decision and calls volumePopupPress() on every press; this slot is the display.
// The plate sits just above the hint bar. The message pop-up is top-left since S526 and at most 150 px tall, so its
// lowest edge is ~184 px while this plate starts at 390 px: both fit, neither hides the other.
tm::volume::VolumePopup g_volume;
bool                    g_volume_master_on = true;

void drawVolumePopup(Screen& s) {
    int x = 0, y = 0;
    tm::volume::popupRect(kTmW, kTmH, kTmHintH, &x, &y);
    const bool bright = (g_volume.kind == tm::volume::PopupKind::Brightness);
    const bool lit    = bright || g_volume_master_on;
    drawRoundedRect(s, x, y, tm::volume::kPopupW, tm::volume::kPopupH, 8, kPanel2);
    s.frame(x, y, tm::volume::kPopupW, tm::volume::kPopupH, 2, lit ? kAcc : kLine);

    char text[32];
    tm::volume::popupText(text, sizeof(text), g_volume.level, g_volume_master_on, g_volume.kind);
    drawText(s, Face::Title, x + 18, textBaseline(s, Face::Title, y + 4, 26), text, lit ? kInk : kDim);

    const int bx = x + 18;
    const int by = y + tm::volume::kPopupH - 18;
    const int bw = tm::volume::kPopupW - 36;
    const int bh = 8;
    s.fillRect(bx, by, bw, bh, kLine);
    const int fill = bw * (int)tm::volume::barPercent(g_volume.level) / 100;
    if (fill > 0) s.fillRect(bx, by, fill, bh, lit ? kAcc : kDim);
    s.frame(bx, by, bw, bh, 1, kLine);
}

}  // namespace

void noticeSet(const char* text, uint32_t ttl_ms) {
    if (text == nullptr || text[0] == '\0') return;
    taskENTER_CRITICAL(&g_notice_mux);
    snprintf(g_notice.text, sizeof(g_notice.text), "%s", text);
    // "Newest wins": a second notice replaces the first and restarts its life, so the strip can never show a
    // stale sentence next to a fresh one.
    g_notice.until_us = esp_timer_get_time() + (int64_t)ttl_ms * 1000;
    ++g_notice_gen;
    taskEXIT_CRITICAL(&g_notice_mux);
}

void noticeClear() {
    taskENTER_CRITICAL(&g_notice_mux);
    g_notice.text[0] = '\0';
    g_notice.until_us = 0;
    ++g_notice_gen;
    taskEXIT_CRITICAL(&g_notice_mux);
}

const char* noticeText() {
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&g_notice_mux);
    const bool live = g_notice.text[0] != '\0' && now < g_notice.until_us;
    if (live) snprintf(g_notice_copy, sizeof(g_notice_copy), "%s", g_notice.text);
    taskEXIT_CRITICAL(&g_notice_mux);
    return live ? g_notice_copy : nullptr;
}

bool noticeNeedsRepaint() {
    static uint32_t seen_gen  = 0;
    static bool     was_live  = false;
    const int64_t   now       = esp_timer_get_time();
    taskENTER_CRITICAL(&g_notice_mux);
    const uint32_t gen  = g_notice_gen;
    const bool     live = g_notice.text[0] != '\0' && now < g_notice.until_us;
    taskEXIT_CRITICAL(&g_notice_mux);
    const bool changed = gen != seen_gen;   // a new notice (or a clear) since the last pass
    const bool expired = was_live && !live; // the live one just ran out: take it off the glass
    seen_gen = gen;
    was_live = live;
    return changed || expired;
}

// ---- the new-message pop-up (S515/EST-467): the task-safe slot around core/msg_popup.h --------------------------
void msgPopupOffer(const char* head, const char* text, PopupChat chat, uint8_t channel,
                   const uint8_t peer[32]) {
    if (head == nullptr || text == nullptr || text[0] == '\0') return;
    // S516/EST-481: the pop-up draws the same "@Name" form the chat does (brackets hidden), so one message
    // cannot read two ways on one screen. This is a DISPLAY copy; the ring and the card log keep the stored bytes.
    char drawn[192];
    om::ui::mentionDrawn(text, drawn, sizeof(drawn), nullptr, 0);
    taskENTER_CRITICAL(&g_popup_mux);
    snprintf(g_pending_popup.head, sizeof(g_pending_popup.head), "%s", head);
    snprintf(g_pending_popup.text, sizeof(g_pending_popup.text), "%s", drawn);
    g_pending_popup.chat    = chat;
    g_pending_popup.channel = channel;
    if (peer != nullptr)
        memcpy(g_pending_popup.peer, peer, sizeof(g_pending_popup.peer));
    else
        memset(g_pending_popup.peer, 0, sizeof(g_pending_popup.peer));
    if (g_pending_popup.count < kMsgPopupMaxExtra) ++g_pending_popup.count;
    taskEXIT_CRITICAL(&g_popup_mux);
}

bool msgPopupPoll(uint32_t now_ms, bool screen_off, bool chat_open, PopupChat chat, uint8_t channel,
                  const uint8_t peer[32]) {
    bool changed = false;
    taskENTER_CRITICAL(&g_popup_mux);
    if (g_pending_popup.count > 0) {
        const uint32_t arrived = g_pending_popup.count;
        g_pending_popup.count  = 0;
        bool same_chat_open = false;
        if (chat_open && chat != PopupChat::None && g_pending_popup.chat == chat) {
            same_chat_open = (chat == PopupChat::Channel)
                                 ? (g_pending_popup.channel == channel)
                                 : (peer != nullptr && memcmp(g_pending_popup.peer, peer, 32) == 0);
        }
        if (g_popup.offer(now_ms, screen_off, false, same_chat_open, g_pending_popup.chat,
                          g_pending_popup.channel, g_pending_popup.peer, arrived)) {
            snprintf(g_popup_live_head, sizeof(g_popup_live_head), "%s", g_pending_popup.head);
            snprintf(g_popup_live_text, sizeof(g_popup_live_text), "%s", g_pending_popup.text);
            changed = true;
        }
    }
    if (g_popup.tick(now_ms)) changed = true;
    if (changed) ++g_popup_gen;
    taskEXIT_CRITICAL(&g_popup_mux);
    return changed;
}

bool msgPopupKey() {
    taskENTER_CRITICAL(&g_popup_mux);
    const bool done = g_popup.key();
    if (done) ++g_popup_gen;
    taskEXIT_CRITICAL(&g_popup_mux);
    return done;
}

bool msgPopupView(MsgPopupView* out) {
    bool live = false;
    taskENTER_CRITICAL(&g_popup_mux);
    if (g_popup.visible) {
        snprintf(g_popup_head_copy, sizeof(g_popup_head_copy), "%s", g_popup_live_head);
        snprintf(g_popup_text_copy, sizeof(g_popup_text_copy), "%s", g_popup_live_text);
        live = true;
    }
    taskEXIT_CRITICAL(&g_popup_mux);
    if (!live || out == nullptr) return false;
    out->head  = g_popup_head_copy;
    out->text  = g_popup_text_copy;
    taskENTER_CRITICAL(&g_popup_mux);
    out->extra = g_popup.extra;
    taskEXIT_CRITICAL(&g_popup_mux);
    return true;
}

bool msgPopupNeedsRepaint() {
    static uint32_t seen_gen = 0;
    taskENTER_CRITICAL(&g_popup_mux);
    const uint32_t gen = g_popup_gen;
    taskEXIT_CRITICAL(&g_popup_mux);
    if (gen == seen_gen) return false;
    seen_gen = gen;
    return true;
}

// S516/EST-481: this include used to sit HERE, inside namespace om::ui. That only compiled because
// nodes_fresh.h's own #include "mc_store.h" had not been seen yet, so mc_store was nested into
// om::ui::om::mc along with it; once any earlier header included mc_store.h globally (chat_mentions.h does),
// the nested copy vanished and the file would not compile. It belongs at global scope with the other includes.

// ---- S516/EST-482: the top status bar's notification icons ------------------------------------------------
// The main task both writes and reads this (the radio task never decides an icon: it changes the store, and the
// main task counts). So it is a plain byte, not a critical section — the same reasoning as the notice's copy.
namespace {

// The rule's bits live in core/nodes_fresh.h (host-tested); these two names are the chrome's, and the
// static_asserts make a silent divergence a compile error.
static_assert(kStatusIconChat == om::ui::kStatusIconBitChat, "the Chat icon bit moved");
static_assert(kStatusIconNode == om::ui::kStatusIconBitNode, "the Node icon bit moved");

uint8_t g_status_icons = 0;

}  // namespace

void    statusIconsSet(uint8_t mask) { g_status_icons = (uint8_t)(mask & 0x03); }
uint8_t statusIcons() { return g_status_icons; }

bool statusIconsNeedsRepaint() {
    static uint8_t seen = 0;
    if (g_status_icons == seen) return false;
    seen = g_status_icons;
    return true;   // one repaint per CHANGE, so an icon cannot cost a frame per loop pass
}

// ---- the volume pop-up (S516/EST-478): the display slot above -----------------------------------------
void volumePopupPress(uint32_t now_ms, uint8_t level, bool master_on) {
    g_volume.press(now_ms, level);
    g_volume_master_on = master_on;
}

void brightnessPopupPress(uint32_t now_ms, uint8_t level) {
    g_volume.pressBrightness(now_ms, level);
    g_volume_master_on = true;   // brightness is never "Sound off"
}

bool volumePopupTick(uint32_t now_ms) {
    const bool was = g_volume.visible;
    g_volume.tick(now_ms);
    return was && !g_volume.visible;
}


// ---- S516/EST-482: the status bar's two notification icons ------------------------------
namespace {

// Fixed slots after the clock. S551-F: the status bar clock now shows seconds ("HH:MM:SS"), and on the real
// hint face (sans_hint11) every digit is 7 px and each colon 4 px, so the widest reading ("23:59:59" / any
// six digits) is 50 px and ends at 68. The first slot's centre is 84: the chat icon spans cx-7..cx+7, so
// its left edge is 77, leaving 9 px of air after the widest clock. The second slot is 22 px further right.
// Neither position depends on what is shown, so an icon appearing or going moves nothing else in the bar.
constexpr int kStatusIconCx0 = kTmPad + 66;   // 84
constexpr int kStatusIconPitch = 22;

// A speech bubble: a rounded 15x11 body with a tail at the lower left, and two bar-coloured dots so it reads
// as "a message" and not as a blob at 26 px bar height.
void drawChatStatusIcon(Screen& s, int cx, int cy, uint16_t c) {
    drawRoundedRect(s, cx - 7, cy - 6, 15, 11, 3, c);
    s.fillRect(cx - 5, cy + 5, 4, 1, c);
    s.fillRect(cx - 5, cy + 6, 3, 1, c);
    s.fillRect(cx - 5, cy + 7, 2, 1, c);
    s.fillRect(cx - 3, cy - 2, 2, 2, (uint16_t)kBar);
    s.fillRect(cx + 2, cy - 2, 2, 2, (uint16_t)kBar);
}

// S550-C v148: a TRIANGLE, the same outline shape as the F2 (Nodes) key cap (drawSymbolSigil case 1), at r = 6
// with a 2 px stroke: 14 px tall, the height of the previous icon, so it sits inside the 26 px bar.
void drawNodeStatusIcon(Screen& s, int cx, int cy, uint16_t c) {
    const int r     = 6;
    const int xs[3] = {cx, cx + r, cx - r};
    const int ys[3] = {cy - r, cy + r, cy + r};
    s.polyline(xs, ys, 3, 2, c);
}

// S526 rC: a DRAWN Wi-Fi signal (the hint font has no Wi-Fi glyph): a dot and up to three arcs, the way the
// chat/node icons above are drawn. `bars` is the REAL RSSI-derived count (core/status_bar.h); 0 is never passed
// for a visible icon — a disconnected station shows three unlit arcs, not a fake one-bar signal.
void drawWifiStatusIcon(Screen& s, int cx, int cy, uint8_t bars, uint16_t lit, uint16_t unlit) {
    // Arcs centred on the dot, running left-bottom -> top -> right-bottom. Precomputed so the bar needs no
    // sin/cos and the shape cannot drift between sizes.
    static const int8_t ax1[] = {-4, -3, -2, 0, 2, 3, 4};
    static const int8_t ay1[] = { 1, -1, -2, -3, -2, -1, 1};
    static const int8_t ax2[] = {-7, -6, -4, -2, 0, 2, 4, 6, 7};
    static const int8_t ay2[] = { 2, -1, -4, -6, -7, -6, -4, -1, 2};
    static const int8_t ax3[] = {-10, -9, -7, -4, -2, 0, 2, 4, 7, 9, 10};
    static const int8_t ay3[] = {  3,  0, -4, -7, -10, -11, -10, -7, -4, 0, 3};
    struct Arc { const int8_t* x; const int8_t* y; int n; };
    const Arc arcs[3] = {{ax1, ay1, 7}, {ax2, ay2, 9}, {ax3, ay3, 11}};
    const int base_y = cy + 3;
    for (int a = 0; a < 3; ++a) {
        const uint16_t c = (a < (int)bars) ? lit : unlit;
        for (int i = 1; i < arcs[a].n; ++i) {
            s.line(cx + arcs[a].x[i - 1], base_y + arcs[a].y[i - 1], cx + arcs[a].x[i],
                   base_y + arcs[a].y[i], c);
        }
    }
    const uint16_t dot = bars > 0 ? lit : unlit;
    s.fillRect(cx - 1, base_y - 1, 3, 3, dot);
}

}  // namespace

// The six page keys, drawn as vectors (BRIEF § 5; the preview tool's recipes, ported).
// Cloud is an OUTLINE like the others (Filip, S499 "fix the cloud symbol").
void drawSymbolSigil(Screen& s, int kind, int cx, int cy, int r, uint16_t c, bool active) {
    // S516 (Claude): at the hint bar's size (r = 7) the six keys use the stock launcher's own icon shapes
    // (main/fkey_icons.h, 16x16 coverage), blended in our ink; any other size keeps the drawn shapes below.
    if (r == 7 && kind >= 0 && kind < 6) {
        s.maskBlend(cx - kFKeyIconSize / 2, cy - kFKeyIconSize / 2, kFKeyIconSize, kFKeyIconSize,
                    kFKeyIcons[kind], c);
        (void)active;
        return;
    }
    switch (kind) {
        case 0: {  // X = the F1 key (S516/EST-478)
            const int a = r - 1;
            s.px(cx - a, cy - a, c);
            s.px(cx + a, cy - a, c);
            s.px(cx - a, cy + a, c);
            s.px(cx + a, cy + a, c);
            for (int i = 1; i < a; ++i) {
                s.px(cx - i, cy - i, c);
                s.px(cx + i, cy - i, c);
                s.px(cx - i, cy + i, c);
                s.px(cx + i, cy + i, c);
            }
            break;
        }
        case 1: {  // triangle
            const int xs[3] = {cx, cx + r, cx - r};
            const int ys[3] = {cy - r, cy + r, cy + r};
            s.polyline(xs, ys, 3, 2, c);
            break;
        }
        case 2:  // square
            s.frame(cx - r, cy - r, 2 * r, 2 * r, 2, c);
            break;
        case 3:  // circle
            s.ring(cx, cy, r, 2, c);
            break;
        case 4: {  // cloud = the tri-circle key
            // Outer union minus the same union shrunk by the stroke: an outline with no internal arcs.
            const int w = 2 * r + 8;
            static uint8_t cov[64 * 64];
            if (w > 64) return;
            const float rr = r * 0.60f;
            const float ox[3] = {0, -r * 0.86f, r * 0.86f};
            const float oy[3] = {-r * 0.45f, r * 0.10f, r * 0.10f};
            auto inside = [&](float x, float y, float shrink) {
                for (int i = 0; i < 3; i++) {
                    const float dx = x - ox[i], dy = y - oy[i];
                    const float rr2 = (rr - shrink) * (rr - shrink);
                    if (dx * dx + dy * dy <= rr2) return true;
                }
                // the bar under the three circles
                const float bx0 = -r + shrink, bx1 = r - shrink;
                const float by0 = 0 + shrink * 0.5f, by1 = r * 0.75f - shrink * 0.5f;
                return x >= bx0 && x <= bx1 && y >= by0 && y <= by1;
            };
            for (int y = 0; y < w; y++) {
                for (int x = 0; x < w; x++) {
                    int hits = 0;
                    for (int sy = 0; sy < 2; sy++)
                        for (int sx = 0; sx < 2; sx++) {
                            const float fx = (float)x + 0.25f + 0.5f * sx - w * 0.5f;
                            const float fy = (float)y + 0.25f + 0.5f * sy - w * 0.5f;
                            if (inside(fx, fy, 0.0f) && !inside(fx, fy, 2.0f)) hits++;
                        }
                    cov[y * w + x] = (uint8_t)(hits * 255 / 4);
                }
            }
            s.maskBlend(cx - w / 2, cy - w / 2, w, w, cov, c);
            break;
        }
        case 5: {  // diamond
            const int xs[4] = {cx, cx + r, cx, cx - r};
            const int ys[4] = {cy - r, cy, cy + r, cy};
            s.polyline(xs, ys, 4, 2, c);
            break;
        }
        default: break;
    }
    (void)active;
}

void drawRoundedRect(Screen& s, int x, int y, int w, int h, int r, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) {
        s.fillRect(x, y, w, h, c);
        return;
    }
    for (int row = 0; row < h; row++) {
        int dy;
        if (row < r)
            dy = r - row;                 // top corners: distance from the corner circle's centre
        else if (row >= h - r)
            dy = row - (h - r - 1);
        else {
            s.fillRect(x, y + row, w, 1, c);
            continue;
        }
        int v = r * r - dy * dy;
        if (v < 0) v = 0;
        int root = 0;
        while ((root + 1) * (root + 1) <= v) ++root;
        const int inset = r - root;
        if (w - 2 * inset > 0) s.fillRect(x + inset, y + row, w - 2 * inset, 1, c);
    }
}

void drawCardPlate(Screen& s, int x, int y, int w, int h, int radius, int thickness, uint16_t outline,
                   uint16_t fill) {
    drawRoundedRect(s, x, y, w, h, radius, outline);
    if (thickness > 0 && h - 2 * thickness > 0)
        drawRoundedRect(s, x + thickness, y + thickness, w - 2 * thickness, h - 2 * thickness,
                        radius - thickness, fill);
}

void drawChargeBolt(Screen& s, int x, int y, uint16_t c);   // S526 rE, defined below drawStatusBar

// S535 round V: set once per main-loop pass. Fixed slot 130 px, right of the two notification icons (84, 106):
// one appearing or going never moves the clock, the radio, the battery or the gear. PLAN.md:123 said the cell is
// not drawn while no module is present; an external GPS on CATT (or USB) IS the module now.
// S550-C v148: the "<used>/<in view>" number sits 4 px right of the satellite's wing in the bar's Hint face,
// coloured with the icon (kAcc fresh fix, kDimmer otherwise); empty until any sentence has arrived.
// S551-F: shifted right by 18 px with the rest of the fixed slots, keeping the same 9 px / 4 px spacing after
// the wider HH:MM:SS clock.
bool g_gps_visible = false;
bool g_gps_lit     = false;
char g_gps_text[8] = {0};

constexpr int kStatusGpsCx    = 130;
constexpr int kStatusGpsGap   = 4;
constexpr int kStatusGpsTextX = kStatusGpsCx + 9 + kStatusGpsGap;   // icon right edge cx+8, then 4 px of air

void statusBarGpsSet(bool visible, bool lit, const char* text) {
    g_gps_visible = visible;
    g_gps_lit     = visible && lit;
    if (visible && text != nullptr)
        snprintf(g_gps_text, sizeof(g_gps_text), "%s", text);
    else
        g_gps_text[0] = '\0';
}

bool statusBarGpsNeedsRepaint() {
    static bool seen_visible = false;
    static bool seen_lit     = false;
    static char seen_text[sizeof(g_gps_text)] = {0};
    if (seen_visible == g_gps_visible && seen_lit == g_gps_lit && strcmp(seen_text, g_gps_text) == 0)
        return false;
    seen_visible = g_gps_visible;
    seen_lit     = g_gps_lit;
    snprintf(seen_text, sizeof(seen_text), "%s", g_gps_text);
    return true;   // one repaint per CHANGE, so the number cannot cost a frame per loop pass
}

// S552 K4: radio health uses the same change-only rule as the GPS cell. The marker sits in a fixed slot
// (x = 210), clear of the clock/icons/GPS on the left and the battery/Wi-Fi block on the right.
RadioHealth g_radio_health = RadioHealth::Ok;   // until the first loop pass publishes the real state

void statusBarRadioSet(bool started, const char* state) {
    g_radio_health = radioHealth(started, state);
}

bool statusBarRadioNeedsRepaint() {
    static RadioHealth seen = RadioHealth::Ok;   // the boot default before any set: force the first pass
    if (seen == g_radio_health) return false;
    seen = g_radio_health;
    return true;
}

// S552 K5: dim the clock while it is only the stored floor.
bool g_status_clock_floor = false;

void statusBarClockFloorSet(bool floor) { g_status_clock_floor = floor; }

bool statusBarClockFloorNeedsRepaint() {
    static bool seen = false;
    if (seen == g_status_clock_floor) return false;
    seen = g_status_clock_floor;
    return true;
}

// A 13 x 13 satellite: a square body, one wing left and one right, and a dot in the body. The hint face has no
// satellite glyph, so this is drawn as strokes like the battery and the Wi-Fi arcs.
void drawGpsStatusIcon(Screen& s, int cx, int cy, uint16_t ink) {
    s.frame(cx - 3, cy - 3, 7, 7, 1, ink);
    s.px(cx, cy, ink);
    s.fillRect(cx - 8, cy - 2, 4, 4, ink);
    s.fillRect(cx + 5, cy - 2, 4, 4, ink);
    s.vline(cx - 1, cy - 8, cy - 5, ink);
    s.vline(cx + 1, cy - 8, cy - 5, ink);
}

void drawStatusBar(Screen& s, const char* clock, int battery_pct, bool charging) {
    const int W = kTmW;
    s.fillRect(0, 0, W, kTmStatusH, kBar);
    s.hline(0, W, kTmStatusH, kLine);
    drawText(s, Face::Hint, kTmPad, textBaseline(s, Face::Hint, 0, kTmStatusH), clock,
             g_status_clock_floor ? (uint16_t)kDimmer : (uint16_t)kDim);

    // S516/EST-482: the notification icons, in FIXED slots next to the clock. Their positions never depend on
    // the mask, so an icon coming or going moves nothing else in the bar (clock, radio, battery, gear).
    const int icon_cy = kTmStatusH / 2;
    if ((g_status_icons & kStatusIconChat) != 0) drawChatStatusIcon(s, kStatusIconCx0, icon_cy, kAcc);
    if ((g_status_icons & kStatusIconNode) != 0)
        drawNodeStatusIcon(s, kStatusIconCx0 + kStatusIconPitch, icon_cy, kAcc);
    if (g_gps_visible) {
        const uint16_t gps_ink = g_gps_lit ? (uint16_t)kAcc : (uint16_t)kDimmer;
        drawGpsStatusIcon(s, kStatusGpsCx, icon_cy, gps_ink);
        if (g_gps_text[0] != '\0')
            drawText(s, Face::Hint, kStatusGpsTextX, textBaseline(s, Face::Hint, 0, kTmStatusH), g_gps_text,
                     gps_ink);
    }
    // S552 K4: fixed slot in the free middle area; nothing drawn while the radio is fine.
    {
        const char* radio_mark = radioHealthText(g_radio_health);
        if (radio_mark[0] != '\0') {
            drawText(s, Face::Hint, 210, textBaseline(s, Face::Hint, 0, kTmStatusH), radio_mark,
                     g_radio_health == RadioHealth::Fail ? (uint16_t)kBad : (uint16_t)kDim);
        }
    }

    int right = W - kTmPad;
    // S526 rC (Filip): the "o" gear placeholder is gone, and so is its 26 px slot. The right end of the bar
    // now carries, from the edge leftwards: the battery ICON, its percentage TEXT, then the Wi-Fi icon.
    // S526 rE: the 2 px white bar inside the battery is gone; while charging, a gold BOLT sits left of the
    // percentage, in the gap that was already there, and the percentage takes kAcc. Nothing else moves.
    if (battery_pct >= 0) {
        char pct[8];
        const bool  have_pct = statusBarBatteryText(pct, sizeof(pct), battery_pct);
        const Font* hf = fontFor(Face::Hint);
        const int   pw = have_pct ? ((hf != nullptr && hf->ready()) ? hf->textWidth(pct) : 18) : 0;
        const BatteryBlock bb = statusBarBatteryBlock(right, pw, charging);
        const int by = (kTmStatusH - kBatteryIconH) / 2;
        s.frame(bb.icon_x, by, kBatteryIconW, kBatteryIconH, 1, kDim);
        const int shown_pct = statusBarBatteryPct(battery_pct);
        const int inner_w   = (kBatteryIconW - 4) * shown_pct / 100;
        s.fillRect(bb.icon_x + 2, by + 2, inner_w, kBatteryIconH - 4,
                   statusBarBatteryLow(battery_pct) ? (uint16_t)0xF800 : (uint16_t)kGreen);
        // S529 I3: the "+" terminal is OUTSIDE the right wall, so the green fill can never cover it. The old
        // 2 x 5 stripe at icon_x + kBatteryIconH + 2 was inside the box and the fill painted over it.
        s.fillRect(bb.nub_x, by + kBatteryNubY, kBatteryNubW, kBatteryNubH, kDim);
        if (charging && bb.bolt_x >= 0) {
            drawChargeBolt(s, bb.bolt_x, by + (kBatteryIconH - kBatteryBoltH) / 2, kAcc);
        }
        // The percentage, left of the icon. Gold while charging; red exactly when the fill is red (pct < 15).
        if (have_pct) {
            drawTextRight(s, Face::Hint, bb.pct_right, textBaseline(s, Face::Hint, 0, kTmStatusH), pct,
                          charging ? (uint16_t)kAcc
                                   : (statusBarBatteryLow(battery_pct) ? (uint16_t)0xF800 : (uint16_t)kDim));
        }
        right = bb.wifi_cx + 12;   // the Wi-Fi icon keeps its old place (its centre is bb.wifi_cx)
    }

    // S526 rC: the REAL Wi-Fi state, cached by main/wifi_status.cpp's probe task. NotStarted/Unknown draws
    // NOTHING: there is no placeholder "w" and no invented bar count.
    const om::wifi::Status ws = om::wifi::status();
    const WifiView         wv = statusBarWifi(ws.link, ws.rssi_known, ws.rssi_dbm);
    if (wv.visible) drawWifiStatusIcon(s, right - 12, icon_cy, wv.bars, kDim, kDimmer);
}

// S526 rE: the charging mark. A 7 x 11 px lightning BOLT (filled rows, gold kAcc), drawn LEFT of the
// percentage text. It replaces the 2 px white bar in the middle of the battery, which read as a glitch.
void drawChargeBolt(Screen& s, int x, int y, uint16_t c) {
    static const int8_t kRows[kBatteryBoltH][2] = {
        {4, 3}, {3, 3}, {2, 3}, {1, 3}, {0, 7}, {3, 3}, {2, 3}, {1, 3}, {0, 3}, {0, 2}, {0, 1},
    };
    for (int i = 0; i < kBatteryBoltH; ++i) s.fillRect(x + kRows[i][0], y + i, kRows[i][1], 1, c);
}

int drawPageHead(Screen& s, const char* title, const char* right_text) {
    const int head_top = kTmStatusH;
    drawText(s, Face::Title, kTmPad, textBaseline(s, Face::Title, head_top, kTmHeadH), title, kInk);
    if (right_text && right_text[0])
        drawTextRight(s, Face::Meta, kTmW - kTmPad, textBaseline(s, Face::Meta, head_top, kTmHeadH),
                      right_text, kDimmer);
    s.hline(kTmPad, kTmW - kTmPad, head_top + kTmHeadH, kLine);
    return head_top + kTmHeadH;
}

void drawKeyCap(Screen& s, int x, int y, int w, int h, const char* text, uint16_t ink, bool on) {
    // The hint bar's own cap: the fill and the outline are the SAME two colours the bar has always used
    // (S513), so a chip in the bar and the composer's Enter cap cannot drift apart.
    // S526 rA: an ON option keeps the plate and takes kAcc for both its ink and its outline — the gold already
    // means "this is the live choice" (the focus ring, the Launcher's active page key).
    s.fillRect(x, y, w, h, rgb565(0x232220));
    s.frame(x, y, w, h, 1, on ? (uint16_t)kAcc : (uint16_t)rgb565(0x3a3936));
    if (on) ink = kAcc;
    // S516 (Claude; Filip: "Node page has < > in the tips bar, and Chat has l/r there.. change both to arrows
    // pls.."): the hint font has no arrow glyphs (U+2190/2192 are not in sans_hint11), so a Left/Right chip
    // ("l/r" or "<>", every page that uses one) is drawn as two filled triangles, the way the Enter cap draws
    // its return arrow. 5 px tall halves, 8 px apart, centred in the cap.
    if (text != nullptr && (strcmp(text, "l/r") == 0 || strcmp(text, "<>") == 0)) {
        const int cx = x + w / 2, cy = y + h / 2;
        for (int i = 0; i < 5; i++) {
            s.vline(cx - 9 + i, cy - i, cy + i, ink);   // left-pointing: the tip at cx-9
            s.vline(cx + 9 - i, cy - i, cy + i, ink);   // right-pointing: the tip at cx+9
        }
        return;
    }
    drawTextCentred(s, Face::Hint, x + w / 2, textBaseline(s, Face::Hint, y, h), text, ink);
}

void drawEnterKeyCap(Screen& s, int x, int y, int w, int h, uint16_t ink) {
    s.fillRect(x, y, w, h, rgb565(0x232220));
    s.frame(x, y, w, h, 1, rgb565(0x3a3936));

    // The return arrow (U+21B5 shape) as strokes: rise at the right, bar to the left, head at the left tip.
    // 10 px wide inside the cap, vertically centred on the hint face. The font has no such glyph.
    const Font* f  = fontFor(Face::Hint);
    const int   tw = (f != nullptr && f->ready()) ? f->textWidth("Enter") : 28;
    const int   gw = 10;
    const int   total = gw + 4 + tw;
    int         gx    = x + (w - total) / 2;
    if (gx < x + 8) gx = x + 8;
    const int cy = y + h / 2;

    s.hline(gx + 1, gx + gw, cy + 2, ink);        // bar, under the arrow head
    s.vline(gx + gw - 1, cy - 3, cy + 3, ink);    // the return's rise
    s.px(gx + 1, cy + 2, ink);                    // the head: the tip plus two short diagonals
    s.px(gx + 2, cy + 1, ink);
    s.px(gx + 2, cy + 3, ink);

    drawText(s, Face::Hint, gx + gw + 4, textBaseline(s, Face::Hint, y, h), "Enter", ink);
}

// S526 rG (2d): the ONE caret-aware painter (declared in chrome.h). The field's own font measures the prefix
// up to the cursor, so the 2 px bar lands exactly between glyphs; when the text is wider than the box the window
// starts far enough left that the caret stays inside, instead of the old drawTextClipped cutting the end.
// S533 rR (R3): the chat composer can hold 1023 bytes, so the working copy is 1024 and the cursor is no longer
// clamped to the first 255 bytes. The same window arithmetic then keeps the caret visible anywhere in the text;
// every shorter caller (Nodes search, Settings, RPTR, passwords) sees exactly the bytes it saw before. `static`
// because only the main task draws, and 2 KB does not belong on its 8 KB stack.
void drawTextField(Screen& s, Face face, int x, int y0, int h, int max_w, const char* text, size_t cursor,
                   uint16_t colour, bool dots) {
    const Font* f = fontFor(face);
    if (f == nullptr || !f->ready() || max_w <= 0) return;
    const char* src = (text != nullptr) ? text : "";
    static char disp[1024];
    size_t      n = 0;
    while (src[n] != '\0' && n + 1 < sizeof(disp)) {
        disp[n] = dots ? '.' : src[n];
        ++n;
    }
    disp[n] = '\0';
    if (cursor > n) cursor = n;
    const int room = max_w - 8 > 0 ? max_w - 8 : 0;
    // S533 (Claude, review of rR): the window start is found walking BACK from the caret until the next code
    // point would not fit. Same window as the old forward walk from byte 0 (width only grows with length), but
    // the old walk re-measured from the start of the text at every step: harmless at 119 bytes, about a million
    // glyph lookups per frame with the caret at the end of a 1023-byte draft.
    size_t    start = cursor;
    while (start > 0) {
        const size_t prev = om::text::prevCodepoint(disp, start);
        if (f->textWidthRange(disp + prev, (int)(cursor - prev)) > room) break;
        start = prev;
    }
    size_t end = cursor;
    while (end < n &&
           f->textWidthRange(disp + start, (int)(om::text::nextCodepoint(disp, end, n) - start)) <= max_w)
        end = om::text::nextCodepoint(disp, end, n);

    static char  shown[1024];
    const size_t shown_n = end - start;
    memcpy(shown, disp + start, shown_n);
    shown[shown_n] = '\0';
    drawText(s, face, x, textBaseline(s, face, y0, h), shown, colour);

    const int caret_x = x + f->textWidthRange(disp + start, (int)(cursor - start));
    // S526 v106 (Claude, review of rG): the caret is the font's own line height, never taller than the box minus
    // 4 px (was h - 24: 32 px in a 56 px field but only 6 px in the 30 px Nodes search bar).
    int caret_h = f->lineHeight();
    if (caret_h > h - 4) caret_h = h - 4;
    if (caret_h < 4) caret_h = 4;
    s.fillRect(caret_x, y0 + (h - caret_h) / 2, 2, caret_h, colour);
}

void drawHintBarSpecs(Screen& s, tm::Page active, const HintSpec* hints, int hint_count) {
    HintItem tmp[12];
    int      n = hint_count;
    if (n > (int)(sizeof(tmp) / sizeof(tmp[0]))) n = (int)(sizeof(tmp) / sizeof(tmp[0]));
    for (int i = 0; i < n; ++i)
        tmp[i] = HintItem{hints[i].key, hints[i].label, hints[i].on};
    drawHintBar(s, active, tmp, n);
}

void drawHintBar(Screen& s, tm::Page active, const HintItem* hints, int hint_count) {
    const int W = kTmW, H = kTmH;

    // S515/EST-467: the new-message pop-up comes first and WINS over the one notice while it is up. Both are
    // chrome, so every page gets them from this one call without knowing they exist.
    MsgPopupView pv;
    if (msgPopupView(&pv)) {
        drawMessagePopup(s, pv);
    } else if (const char* notice = noticeText()) {
        // S514 (Claude, Filip: "those pop-ups are too small, make them bigger and centered"): a panel in the middle
        // of the screen in the Title face, gold outline, sized to the text (at least 360 px, never wider than the
        // screen). It is drawn last, over the page, and goes with the next repaint after its 3 s.
        // S527 v108 (Filip: smaller pop-ups): Row face (17 px) instead of Title (22), 72 -> 36 px tall, sized to the
        // text with 16 px each side (no 360 px minimum any more).
        const Font* f  = fontFor(Face::Row);
        const int   tw = (f != nullptr && f->ready()) ? f->textWidth(notice) : 240;
        const int   ph = 36;
        int         pw = tw + 32;
        if (pw < 120) pw = 120;
        if (pw > W - 2 * kTmPad) pw = W - 2 * kTmPad;
        // S526 (Filip): top-left like the message pop-up, so the map centre (and its traces) stays clear.
        const int px = kPopupCornerX;
        const int py = kPopupCornerY;
        drawRoundedRect(s, px, py, pw, ph, 8, kPanel2);
        s.frame(px, py, pw, ph, 2, kAcc);
        const int tx = (tw + 32 <= pw) ? px + (pw - tw) / 2 : px + 16;
        drawTextClipped(s, Face::Row, tx, textBaseline(s, Face::Row, py, ph), pw - 32, notice, kAccInk);
    }

    // S516/EST-478: the volume plate is chrome, so every page shows it. It sits just above the hint bar and
    // below the message pop-up's lowest edge, so a message arriving during its 1.5 s never has its text hidden.
    if (g_volume.visible) drawVolumePopup(s);

    s.fillRect(0, H - kTmHintH, W, kTmHintH, kBar);
    s.hline(0, W, H - kTmHintH, kLine);
    const int hy = H - kTmHintH;
    const int cy = hy + kTmHintH / 2;
    const int bl = textBaseline(s, Face::Hint, hy, kTmHintH);

    // S516/EST-482: the six page keys belong to the LAUNCHER only. On every other page they were shapes
    // without words (Filip: "they are no use without the text next to them anyhow"), so those bars carry their
    // own hints alone; that gives every page the full width and none of them drops a chip any more.
    static const char* page_names[6] = {"LAUNCHER", "NODES", "CHAT", "MAP", "RPTR", "SETTINGS"};
    const Font*        hf            = fontFor(Face::Hint);
    const bool         launcher      = (active == tm::Page::Launcher);

    // Where the right-hand page-key cluster begins. With the cluster gone the hints may use the whole bar.
    int right_start = W - kTmPad;
    if (launcher) {
        int sx = W - kTmPad;
        for (int i = 5; i >= 0; i--) {
            const int tw = (hf && hf->ready()) ? hf->textWidth(page_names[i]) : 0;
            sx -= tw;
            sx -= 18;
            sx -= 14;
        }
        right_start = sx;
    }

    int hx = kTmPad;
    // S526 rA: the Map now carries up to 7 chips with the panel open, all of which fit 800 px (measured on
    // sans_hint11: see the S526 notes). The 6 cap was the Launcher-era limit and would silently drop the last one.
    // S529 N2: the Map's panel-open bar gained `c centre`, so the cap is 9 — measured at x = 742 of 774 for that
    // row, i.e. the widest bar in the app still fits and no chip is dropped.
    for (int i = 0; i < hint_count && hints && i < 9; i++) {
        if (hints[i].key == nullptr || hints[i].key[0] == '\0') continue;
        // S515/EST-467: the cap grows with its key text, because "Enter" is five glyphs and a 30 px cap
        // clipped it. A short key still gets the old 30 px, so no bar quietly changes width for nothing.
        const int kw = (hf && hf->ready()) ? (hf->textWidth(hints[i].key) + 10 > 30
                                                  ? hf->textWidth(hints[i].key) + 10
                                                  : 30)
                                          : 30;
        const int lw = (hf && hf->ready()) ? hf->textWidth(hints[i].label) : 30;
        // Tighter than the old 6/14/16 spacing: on the Launcher a page can carry four or five action chips,
        // and the six page keys must all stay readable on the right.
        const int item_w = kw + 4 + 8 + lw + 10;
        if (hx + item_w > right_start - 8) break;   // no room: stop rather than overlap the page keys
        drawKeyCap(s, hx, cy - 9, kw, 18, hints[i].key, hints[i].on ? (uint16_t)kAcc : kDim, hints[i].on);
        hx += kw + 4;
        drawText(s, Face::Hint, hx, bl, hints[i].label, hints[i].on ? (uint16_t)kAcc : kDimmer);
        hx += 8 + lw + 10;
    }

    if (launcher) {
        int sx = W - kTmPad;
        for (int i = 5; i >= 0; i--) {
            const bool on = (static_cast<int>(active) == i);
            const int  tw = (hf && hf->ready()) ? hf->textWidth(page_names[i]) : 0;
            sx -= tw;
            drawText(s, Face::Hint, sx, bl, page_names[i], on ? (uint16_t)kAccInk : kDimmer);
            sx -= 18;
            drawSymbolSigil(s, i, sx, cy, 7, on ? (uint16_t)kAcc : (uint16_t)kDim, on);
            sx -= 14;
        }
    }
}

}  // namespace ui
}  // namespace om
