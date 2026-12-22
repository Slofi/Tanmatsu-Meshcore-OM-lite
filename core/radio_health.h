// SPDX-License-Identifier: MIT
// S552 K4/K5: the LoRa radio's honest status as plain rules. The status bar uses the marker on every page;
// the Launcher head uses the head formatter, where the RSSI is explicitly the LAST packet's value.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace om {
namespace ui {

enum class RadioHealth : uint8_t { Ok = 0, Off, Fail };

// OK only while the link is started AND in RX. A fault set after a successful begin() (reconfigure failure)
// still reads FAIL, because the state string is the truth the driver left us.
inline RadioHealth radioHealth(bool started, const char* state) {
    if (state != nullptr && strncmp(state, "FAIL", 4) == 0) return RadioHealth::Fail;
    if (started && state != nullptr && strcmp(state, "RX") == 0) return RadioHealth::Ok;
    return RadioHealth::Off;
}

inline const char* radioHealthText(RadioHealth h) {
    switch (h) {
        case RadioHealth::Fail: return "radio FAIL";
        case RadioHealth::Off:  return "radio off";
        case RadioHealth::Ok:
        default:                return "";
    }
}

// S552 K5: the Launcher head's radio line. The RSSI is labelled "last" because it is the last packet's
// value, not a live reading; with no packet received yet it is not printed at all.
inline int radioHeadText(char* out, size_t cap, uint32_t freq_hz, const char* state, uint32_t tx, uint32_t rx,
                         int last_rssi) {
    if (out == nullptr || cap == 0) return 0;
    const double mhz = (double)freq_hz / 1000000.0;
    const char*  st  = state != nullptr ? state : "off";
    if (rx > 0) {
        return snprintf(out, cap, "radio %.3f \xC2\xB7 %s \xC2\xB7 %u/%u \xC2\xB7 last %d dBm", mhz, st,
                        (unsigned)tx, (unsigned)rx, last_rssi);
    }
    return snprintf(out, cap, "radio %.3f \xC2\xB7 %s \xC2\xB7 %u/%u", mhz, st, (unsigned)tx, (unsigned)rx);
}

}  // namespace ui
}  // namespace om
