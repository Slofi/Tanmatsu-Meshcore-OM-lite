// SPDX-License-Identifier: MIT
// The top status bar's RULES (S526 round C), portable: the battery's percent text, the Wi-Fi icon's
// visibility and the RSSI -> arc count. No drawing, no IDF, no wifi calls: the shell supplies the facts.
//
// Filip's ask (2026-11-29): the "w" placeholder becomes a real Wi-Fi icon, the "@" and the "o" go, and the
// battery says its percentage. A placeholder is not allowed, so this header can say "draw nothing" and does:
// a Wi-Fi state of NotStarted (or Unknown) hides the icon rather than inventing a weak signal.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace ui {

// What the real Wi-Fi stack says. NotStarted covers "the driver was never installed / never started" and is
// deliberately distinct from Disconnected ("started, no AP associated").
enum class WifiLink : uint8_t { Unknown = 0, NotStarted, Disconnected, Connected };

// Whether the status bar draws a Wi-Fi icon, whether it is lit, and how many arcs (1..3). A disconnected
// station still gets the three arcs, all dim: the outline is the honest "radio up, no link".
struct WifiView {
    bool    visible = false;
    bool    lit     = false;
    uint8_t bars    = 3;
};

// RSSI -> arcs, exactly the ticket's thresholds: >= -60 dBm 3, >= -72 2, else 1. A connected station whose
// RSSI could not be read passes rssi_known=false and gets all three arcs (the ticket's fallback).
constexpr uint8_t wifiBarsFromRssi(int rssi_dbm) {
    if (rssi_dbm >= -60) return 3;
    if (rssi_dbm >= -72) return 2;
    return 1;
}

constexpr WifiView statusBarWifi(WifiLink link, bool rssi_known, int rssi_dbm) {
    WifiView v;
    switch (link) {
        case WifiLink::Disconnected:
            v.visible = true;
            v.lit     = false;
            v.bars    = 3;
            return v;
        case WifiLink::Connected:
            v.visible = true;
            v.lit     = true;
            v.bars    = rssi_known ? wifiBarsFromRssi(rssi_dbm) : 3;
            return v;
        case WifiLink::NotStarted:
        case WifiLink::Unknown:
        default:
            return v;   // no icon: there is no real state to show
    }
}

// The battery's percentage text: "" when the percentage is unknown (battery_pct < 0, as the icon today),
// otherwise "0%".."100%". A wild reading is clamped, never printed as "255%".
constexpr int statusBarBatteryPct(int pct) {
    if (pct < 0) return -1;
    if (pct > 100) return 100;
    return pct;
}

inline bool statusBarBatteryText(char* out, size_t cap, int pct) {
    if (out == nullptr || cap == 0) return false;
    const int p = statusBarBatteryPct(pct);
    if (p < 0) {
        out[0] = '\0';
        return false;
    }
    // No snprintf in a constexpr-friendly header is not required; the shell calls this once per 2 s pass, so
    // a tiny hand-written conversion keeps the helper usable everywhere and testable without libc surprises.
    char tmp[8];
    size_t n = 0;
    if (p == 0) {
        tmp[n++] = '0';
    } else {
        int v = p;
        char rev[4];
        size_t r = 0;
        while (v > 0 && r < sizeof(rev)) {
            rev[r++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (r > 0) tmp[n++] = rev[--r];
    }
    tmp[n++] = '%';
    if (n >= cap) {
        out[0] = '\0';
        return false;
    }
    for (size_t i = 0; i < n; i++) out[i] = tmp[i];
    out[n] = '\0';
    return true;
}

// The fill's own red rule (battery_pct < 15), exposed so the text and the bar cannot disagree.
constexpr bool statusBarBatteryLow(int pct) { return pct >= 0 && pct < 15; }

// S526 rE: the battery block's geometry, in ONE place. The charging bolt (7 x 11 px, kAcc) sits LEFT of the
// percentage text, inside the 10 px gap that already separated the text from the Wi-Fi icon; the icon and the
// percentage do not move, and the Wi-Fi centre does not either. `right` is the bar's inner right edge (W - pad);
// `text_w` is the measured percentage width (0 = no text). bolt_x is -1 when no bolt is drawn.
//
// S529 I3: the battery's "+" terminal is a 2 x 5 px nub OUTSIDE the right wall, at icon_x + kBatteryIconW. The
// caller passes W - kTmPad as `right`, so nub_x .. nub_x+1 is still inside the glass (W - pad + 2 <= W); no
// other element sits to the icon's right. Drawing it outside is what makes it read as a terminal, not a bar.
constexpr int kBatteryIconW  = 22;
constexpr int kBatteryIconH  = 11;
constexpr int kBatteryBoltW  = 7;
constexpr int kBatteryBoltH  = 11;
constexpr int kBatteryNubW   = 2;
constexpr int kBatteryNubH   = 5;
constexpr int kBatteryNubY   = (kBatteryIconH - kBatteryNubH) / 2;   // vertically centred in the icon
struct BatteryBlock {
    int icon_x;
    int pct_right;
    int bolt_x;
    int nub_x;
    int wifi_cx;
};
constexpr BatteryBlock statusBarBatteryBlock(int right, int text_w, bool charging) {
    BatteryBlock b{};
    const int icon_right = right;
    b.icon_x             = icon_right - kBatteryIconW;
    const int icon_left  = b.icon_x;
    b.pct_right          = icon_left - 6;
    b.bolt_x             = -1;
    b.nub_x              = b.icon_x + kBatteryIconW;   // attached to the outside of the right wall
    int r                = icon_left;
    if (text_w > 0) {
        const int pct_left = b.pct_right - text_w;
        if (charging) b.bolt_x = pct_left - 4 - kBatteryBoltW;
        r = pct_left;
    }
    r -= 10;
    b.wifi_cx = r - 12;
    return b;
}

}  // namespace ui
}  // namespace om
