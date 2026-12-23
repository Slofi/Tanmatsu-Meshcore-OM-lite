// SPDX-License-Identifier: MIT
// S555 (Filip): the open chat's MESSAGE TEXT SIZE. ONE table in core, used by the wrap/scroll arithmetic in
// main.cpp and by the drawing in chat_page.cpp, so a line break and the line that is drawn cannot disagree.
//
// Filip's rule: "MSGs are the biggest problem and they are used the most. So if easier/less resources change
// just those." The three sizes reuse the faces already embedded in flash — no new font blob, no RAM:
//   Small  = Body13 body, Meta12 sender, Hint11 time  (exactly today's chat)
//   Medium = Row17  body, Body13 sender, Meta12 time
//   Large  = Title22 body, Row17 sender, Body13 time
// Line boxes are 22 / 26 / 32 px and the head row height equals the body line height, which is what
// core/chat_layout.cpp's chatWindow()/chatSelScrollKeep() already assume (one uniform line height per message;
// the head row is one "line"). The composer's text face follows the body face and its box grows with it.
//
// What does NOT grow: chat list cards, the new-message pop-up, emoji (26 px at every size), the message menu
// and Info sheet, status/hint bars, Settings, Map, and every other page.
#pragma once

#include <stdint.h>

namespace om {
namespace mc {

enum class MsgSize : uint8_t { Small = 0, Medium = 1, Large = 2 };
constexpr int kMsgSizeCount = 3;

// Face identities, in the same order as main/font.h's Face (static_asserted there). core/ cannot include
// main/font.h, and the table is the one place a size names which embedded face it uses.
enum class MsgFace : uint8_t { Title = 0, Row = 1, Body = 2, Meta = 3, Hint = 4, Kv = 5 };

// The open chat's page geometry that the size table shares with the wrap/scroll budget and the drawing.
// These are the numbers chat_page.h used to carry beside the sizes; they live here so the host test can pin
// the stamp/body clearance and the composer/message-area non-overlap without device headers.
constexpr int kChatBodyLeftInset   = 58;   // kTmChatBodyX0 = kTmPad + 58 (incoming stamp clears X0)
constexpr int kChatBodyRightInset  = 46;   // kTmChatBodyX1 = W - kTmPad - 46 (outgoing keeps the age column)
constexpr int kChatTitleBandH      = 36;   // message area starts 36 px below the page head
constexpr int kChatComposerLift    = 4;    // the composer box sits 4 px above the hint bar
constexpr int kChatAreaClearance   = 6;    // budgeted message area keeps 6 px clear of the composer box
constexpr int kChatFirstLineOffset = 4;    // first message starts 4 px below the area top (today)

// One row per size. Every number the wrap (line height, gap, height) and the draw (all four faces, head
// height, gap, composer) need is here; nothing else may restate them.
struct MsgSizeSpec {
    MsgFace body_face;       // message body and composer text
    MsgFace sender_face;     // the sender name on the head line
    MsgFace time_face;       // the stamp, the dim meta tail and the age on the head line
    MsgFace composer_face;   // the typing line (same step as the body)
    int16_t line_h;          // one wrapped body line
    int16_t head_h;          // the sender/time row; MUST equal line_h for chatWindow's uniform-line model
    int16_t gap_h;           // between two messages
    int16_t composer_h;      // the composer box
};

constexpr MsgSizeSpec kMsgSizeSpecs[kMsgSizeCount] = {
    // Small = exactly today's chat: Body13 body/composer, Meta12 sender, Hint11 time, 22/22/8, 52 px composer.
    {MsgFace::Body, MsgFace::Meta, MsgFace::Hint, MsgFace::Body, 22, 22, 8, 52},
    // Medium: Row17 body/composer, Body13 sender, Meta12 time, 26/26/8, 56 px composer.
    {MsgFace::Row, MsgFace::Body, MsgFace::Meta, MsgFace::Row, 26, 26, 8, 56},
    // Large: Title22 body/composer, Row17 sender, Body13 time, 32/32/8, 62 px composer.
    {MsgFace::Title, MsgFace::Row, MsgFace::Body, MsgFace::Title, 32, 32, 8, 62},
};

static_assert(kMsgSizeSpecs[0].head_h == kMsgSizeSpecs[0].line_h &&
                  kMsgSizeSpecs[1].head_h == kMsgSizeSpecs[1].line_h &&
                  kMsgSizeSpecs[2].head_h == kMsgSizeSpecs[2].line_h,
              "the head row is one line: chatWindow budgets head+body as uniform lines");
static_assert(kMsgSizeSpecs[0].composer_h >= 4 && kMsgSizeSpecs[1].composer_h >= 4 &&
                  kMsgSizeSpecs[2].composer_h >= 4,
              "a composer must leave room for its caret");

constexpr const MsgSizeSpec& msgSizeSpec(MsgSize s) {
    const int i = (int)s;
    return kMsgSizeSpecs[(i >= 0 && i < kMsgSizeCount) ? i : 0];
}

// The two call sites: main.cpp (wrap/scroll) asks chatWrapStyle, chat_page.cpp (draw) asks chatDrawStyle.
// Kept as two named entry points so the armed host test can prove they return the same faces and line
// heights: a change to either one alone must turn the suite red.
constexpr const MsgSizeSpec& chatWrapStyle(MsgSize s) { return msgSizeSpec(s); }
constexpr const MsgSizeSpec& chatDrawStyle(MsgSize s) { return msgSizeSpec(s); }

// The Settings row's value words and the Enter cycle: Small -> Medium -> Large -> Small.
inline const char* msgSizeLabel(MsgSize s) {
    switch (s) {
        case MsgSize::Medium: return "Medium";
        case MsgSize::Large:  return "Large";
        case MsgSize::Small:
        default:              return "Small";
    }
}

inline MsgSize msgSizeNext(MsgSize s) {
    switch (s) {
        case MsgSize::Small:  return MsgSize::Medium;
        case MsgSize::Medium: return MsgSize::Large;
        case MsgSize::Large:
        default:              return MsgSize::Small;
    }
}

// NVS mcset/msgsize is one u8. ABSENT = Small (today's chat). A stored value outside 0..2 falls back to
// Small rather than B becoming a surprise large font: the safe, known look wins on a corrupt byte.
inline MsgSize msgSizeFromStored(bool present, int stored) {
    if (!present) return MsgSize::Small;
    if (stored < 0 || stored >= kMsgSizeCount) return MsgSize::Small;
    return (MsgSize)stored;
}

// The coalesced NVS write, the same shape as core/brightness.h's Save: every step moves the LIVE value and
// re-arms the window; only the tick after ~2 s writes the byte.
constexpr uint32_t kMsgSizeSaveIdleMs = 2000;
struct MsgSizeSave {
    bool     pending = false;
    uint8_t  value   = 0;
    uint32_t last_ms = 0;

    void changed(MsgSize s, uint32_t now_ms) {
        pending = true;
        value   = (uint8_t)s;
        last_ms = now_ms;
    }
    void touch(uint32_t now_ms) {
        if (pending) last_ms = now_ms;
    }
    bool due(uint32_t now_ms) const { return pending && (uint32_t)(now_ms - last_ms) >= kMsgSizeSaveIdleMs; }

    bool take(uint32_t now_ms, MsgSize* out) {
        if (!due(now_ms)) return false;
        pending = false;
        if (out != nullptr) *out = (MsgSize)value;
        return true;
    }
    void clear() { pending = false; }
};

// The open chat's vertical layout, derived from ONE size row and the chrome the caller already has.
// `work_bot` is where the hint bar starts (panel_h - hint_h); `area_top` is the first pixel below the
// channel title line (status_h + head_h + kChatTitleBandH). main.cpp budgets chatWindow() with
// area_height and chat_page.cpp draws the composer at composer_top: one source, so the message area can
// never run into the composer. (The old draw guard allowed kTmChatBot + gap = 402 while the composer began
// at 400: that 2 px drift is gone because the guard now asks chatMessageFits() against composer_top.)
struct ChatGeometry {
    MsgSizeSpec style;
    int         area_top      = 0;
    int         area_bottom   = 0;   // last budgeted message pixel (composer_top - clearance)
    int         area_height   = 0;   // what chatWindow() is budgeted
    int         composer_top  = 0;   // the composer's top edge
    int         composer_bottom = 0; // the composer's bottom edge (kChatComposerLift above the hint bar)
    int         first_y       = 0;   // where the first message is drawn
};

constexpr ChatGeometry chatGeometry(MsgSize s, int work_bot, int area_top) {
    ChatGeometry g{};
    g.style           = msgSizeSpec(s);
    g.area_top        = area_top;
    g.composer_top    = work_bot - g.style.composer_h - kChatComposerLift;
    g.composer_bottom = g.composer_top + g.style.composer_h;
    g.area_bottom     = g.composer_top - kChatAreaClearance;
    g.area_height     = g.area_bottom - g.area_top;
    g.first_y         = g.area_top + kChatFirstLineOffset;
    return g;
}

// One message's drawn height (head row + wrapped body lines). The page's draw loop and the host test
// both use this so "fits above the composer" cannot mean two different things.
constexpr int chatMessageHeight(const ChatGeometry& g, int body_lines) {
    return g.style.head_h + body_lines * g.style.line_h;
}

// True when a message starting at y may be drawn without reaching the composer box. This is the page's
// guard (chat_page.cpp) and the old 2 px drift is exactly the case that must be false here.
constexpr bool chatMessageFits(const ChatGeometry& g, int y, int body_lines) {
    return y + chatMessageHeight(g, body_lines) <= g.composer_top;
}

// The caret inside the composer follows the composer face, capped to the box minus 4 px (the same rule
// main/chrome.cpp::drawTextField uses for every field). Used by the mention-mode caret in the open chat.
constexpr int chatCaretHeight(int composer_h, int face_line_h) {
    int h = face_line_h;
    if (h > composer_h - 4) h = composer_h - 4;
    if (h < 4) h = 4;
    return h;
}

// The wrap cache key carries BOTH the size and the body face, so a size change can never hit a wrap made
// at another size even before the shell clears the cache.
constexpr int chatWrapKey(MsgSize s) {
    return ((int)s << 8) | (int)msgSizeSpec(s).body_face;
}

// What a REAL size change does to the open chat: back to the newest message, no selection/menu/Info, and
// the wrap cache dropped, so nothing jumps. Same size = nothing.
struct ChatSizeReset {
    bool reset_scroll    = false;   // scroll back to the newest message (0)
    bool reset_selection = false;   // drop the selection box, menu and Info sheet
    bool reset_cache     = false;   // clear the wrap cache
};

constexpr ChatSizeReset chatSizeReset(MsgSize prev, MsgSize next) {
    ChatSizeReset r;
    if (prev != next) {
        r.reset_scroll    = true;
        r.reset_selection = true;
        r.reset_cache     = true;
    }
    return r;
}

}  // namespace mc
}  // namespace om
