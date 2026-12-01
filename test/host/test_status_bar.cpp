// SPDX-License-Identifier: MIT
// Host tests for the status bar's pure rules (S526 round C): the battery percent text, the RSSI -> arc
// thresholds, and the honest Wi-Fi visibility rule. The device draws with these same functions.
#include <stdio.h>
#include <string.h>

#include "status_bar.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

#define CHECK_STR(got, want)                                                          \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (strcmp((got), (want)) != 0) {                                             \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                           \
            ++g_failures;                                                             \
        }                                                                             \
    } while (0)

void batteryText() {
    char b[8];
    CHECK(!om::ui::statusBarBatteryText(b, sizeof(b), -1));
    CHECK_STR(b, "");
    CHECK(om::ui::statusBarBatteryText(b, sizeof(b), 0));
    CHECK_STR(b, "0%");
    CHECK(om::ui::statusBarBatteryText(b, sizeof(b), 7));
    CHECK_STR(b, "7%");
    CHECK(om::ui::statusBarBatteryText(b, sizeof(b), 73));
    CHECK_STR(b, "73%");
    CHECK(om::ui::statusBarBatteryText(b, sizeof(b), 100));
    CHECK_STR(b, "100%");
    // A wild reading is clamped, never printed as "255%" or as a negative.
    CHECK(om::ui::statusBarBatteryText(b, sizeof(b), 255));
    CHECK_STR(b, "100%");
    CHECK(!om::ui::statusBarBatteryText(nullptr, 0, 50));

    // The red rule is the fill's own: below 15 %, unknown is not red.
    CHECK(om::ui::statusBarBatteryLow(0));
    CHECK(om::ui::statusBarBatteryLow(14));
    CHECK(!om::ui::statusBarBatteryLow(15));
    CHECK(!om::ui::statusBarBatteryLow(-1));
    CHECK_EQ(om::ui::statusBarBatteryPct(-5), -1);
    CHECK_EQ(om::ui::statusBarBatteryPct(255), 100);
}

void rssiBars() {
    CHECK_EQ(om::ui::wifiBarsFromRssi(-40), 3);
    CHECK_EQ(om::ui::wifiBarsFromRssi(-60), 3);
    CHECK_EQ(om::ui::wifiBarsFromRssi(-61), 2);
    CHECK_EQ(om::ui::wifiBarsFromRssi(-72), 2);
    CHECK_EQ(om::ui::wifiBarsFromRssi(-73), 1);
    CHECK_EQ(om::ui::wifiBarsFromRssi(-120), 1);
}

void wifiVisibility() {
    // Not started / unknown: NO icon. That is the only honest answer before esp_wifi_init/start.
    om::ui::WifiView v = om::ui::statusBarWifi(om::ui::WifiLink::NotStarted, false, 0);
    CHECK(!v.visible);
    v = om::ui::statusBarWifi(om::ui::WifiLink::Unknown, false, 0);
    CHECK(!v.visible);

    // Started but not connected: all three arcs, dim.
    v = om::ui::statusBarWifi(om::ui::WifiLink::Disconnected, false, 0);
    CHECK(v.visible);
    CHECK(!v.lit);
    CHECK_EQ(v.bars, 3);

    // Connected: lit, and the arc count comes from the RSSI.
    v = om::ui::statusBarWifi(om::ui::WifiLink::Connected, true, -55);
    CHECK(v.visible && v.lit);
    CHECK_EQ(v.bars, 3);
    v = om::ui::statusBarWifi(om::ui::WifiLink::Connected, true, -70);
    CHECK(v.visible && v.lit);
    CHECK_EQ(v.bars, 2);
    v = om::ui::statusBarWifi(om::ui::WifiLink::Connected, true, -90);
    CHECK(v.visible && v.lit);
    CHECK_EQ(v.bars, 1);

    // Connected with no RSSI reading: the ticket's fallback is all three arcs, still lit.
    v = om::ui::statusBarWifi(om::ui::WifiLink::Connected, false, 0);
    CHECK(v.visible && v.lit);
    CHECK_EQ(v.bars, 3);
}

void batteryBlock() {
    // S526 rE: the charging bolt lives in the gap that was already between the percentage and Wi-Fi.
    // right = 800 - 18 (kTmPad), "73%" = 24 px, icon 22, battery/percent/Wi-Fi positions as v101.
    om::ui::BatteryBlock b = om::ui::statusBarBatteryBlock(782, 24, false);
    CHECK_EQ(b.icon_x, 760);
    CHECK_EQ(b.pct_right, 754);
    CHECK_EQ(b.bolt_x, -1);          // not charging: no bolt
    CHECK_EQ(b.wifi_cx, 708);        // unchanged from v101
    b = om::ui::statusBarBatteryBlock(782, 24, true);
    CHECK_EQ(b.icon_x, 760);         // the icon did not move
    CHECK_EQ(b.pct_right, 754);      // nor did the percentage
    CHECK_EQ(b.bolt_x, 719);
    CHECK(b.bolt_x + om::ui::kBatteryBoltW <= 754 - 24 - 4);   // 4 px gap to the text's left edge
    CHECK(b.bolt_x > b.wifi_cx + 10);                          // 1 px gap from the Wi-Fi icon's right edge
    // The longest text the bar can show ("100%", 31 px) still fits the same way.
    b = om::ui::statusBarBatteryBlock(782, 31, true);
    CHECK_EQ(b.pct_right, 754);
    CHECK_EQ(b.bolt_x, 712);
    CHECK(b.bolt_x + om::ui::kBatteryBoltW <= 754 - 31 - 4);
    CHECK(b.bolt_x > b.wifi_cx + 10);
    // No percentage text: the icon and the Wi-Fi centre keep v101's places, and there is no bolt.
    b = om::ui::statusBarBatteryBlock(782, 0, true);
    CHECK_EQ(b.icon_x, 760);
    CHECK_EQ(b.bolt_x, -1);
    CHECK_EQ(b.wifi_cx, 738);

    // S529 I3: the "+" terminal is a 2 x 5 nub OUTSIDE the right wall, at icon_x + icon_w. The old 2 x 5
    // stripe at icon_x + icon_h + 2 = 773 sat INSIDE the 22 px box and the 100 % fill (760+2..780) painted
    // over it. Armed against that: the old x must be inside the fill, the new x must be past the wall.
    const int old_terminal_x = b.icon_x + om::ui::kBatteryIconH + 2;
    CHECK_EQ(old_terminal_x, 773);
    CHECK(old_terminal_x < b.icon_x + 2 + (om::ui::kBatteryIconW - 4));   // 773 < 780: covered at 100 %
    CHECK_EQ(b.nub_x, b.icon_x + om::ui::kBatteryIconW);                  // 782: attached outside the wall
    CHECK(b.nub_x > old_terminal_x);                                     // never the old inside stripe
    CHECK_EQ(om::ui::kBatteryNubW, 2);
    CHECK_EQ(om::ui::kBatteryNubH, 5);
    CHECK_EQ(om::ui::kBatteryNubY, (om::ui::kBatteryIconH - om::ui::kBatteryNubH) / 2);   // centred
    CHECK(om::ui::kBatteryNubY >= 0 &&
          om::ui::kBatteryNubY + om::ui::kBatteryNubH <= om::ui::kBatteryIconH);
    // The nub is inside the 800 px glass: x = 782..783, 16 px clear of the right edge (the pad is 18).
    CHECK(b.nub_x + om::ui::kBatteryNubW <= 800);
    CHECK(b.nub_x >= b.pct_right);   // nothing of the percentage text is to its right
    // It does not move with the charging bolt or the text width: the same nub on every block.
    CHECK_EQ(om::ui::statusBarBatteryBlock(782, 31, true).nub_x, b.nub_x);
    CHECK_EQ(om::ui::statusBarBatteryBlock(782, 24, false).nub_x, b.nub_x);
}

}  // namespace

int main() {
    batteryText();
    batteryBlock();
    rssiBars();
    wifiVisibility();
    if (g_failures == 0) {
        printf("test_status_bar: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_status_bar: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
