// SPDX-License-Identifier: MIT
// The REAL Wi-Fi state for the top status bar (S526 round C).
//
// Where the app knew it before this file: NOWHERE. `main/main.cpp:165-240` only mirrors the launcher's
// "Wi-Fi at boot" NVS key (system/ntp); the app never calls esp_wifi_init/start, and it power-cycles the C6
// at every start (main.cpp powerCycleC6), so the launcher's session cannot survive into OM Lite. Reading the
// SETTING would therefore be a lie. This probe asks the C6 through esp-hosted/esp-wifi-remote instead:
//   esp_wifi_sta_get_ap_info() -> esp_wifi_remote_sta_get_ap_info()
//   (managed_components/nicolaielectronics__esp-wifi-remote-tanmatsu/idf_tag_v5.5/esp_wifi_with_remote.c:105)
//   -> RPC "wifi_sta_get_ap_info" on the C6
//   (managed_components/nicolaielectronics__esp-hosted-tanmatsu/slave/main/slave_wifi_std.c:1449-1458),
// which calls the real esp_wifi_sta_get_ap_info there. Its wifi_ap_record_t carries `rssi`, so a connected
// station gets a real dBm reading from the same call (no second API needed).
//
// The call is a remote RPC and can block; it runs on its OWN small task, never on the draw path. The draw
// only copies a cached value under a critical section. A NotStarted/Unknown result hides the icon (the pure
// rule is core/status_bar.h); it never turns a missing AP into "one bar".
#pragma once

#include "status_bar.h"

namespace om {
namespace wifi {

// Call ONCE, after hostedConnectC6() has re-attached the C6 (main/main.cpp). Idempotent.
void begin();

// The last real probe result. Never blocks on the radio: a critical section around a cached copy only.
struct Status {
    om::ui::WifiLink link      = om::ui::WifiLink::Unknown;
    bool              rssi_known = false;
    int               rssi_dbm   = 0;
};
Status status();

}  // namespace wifi
}  // namespace om
