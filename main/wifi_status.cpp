// SPDX-License-Identifier: MIT
#include "wifi_status.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace om {
namespace wifi {
namespace {

const char* TAG = "om/wifi";

portMUX_TYPE         s_mux = portMUX_INITIALIZER_UNLOCKED;
Status               s_cached;
bool                 s_started = false;

om::ui::WifiLink linkFromErr(esp_err_t e) {
    switch (e) {
        case ESP_OK: return om::ui::WifiLink::Connected;
        case ESP_ERR_WIFI_NOT_INIT:
        case ESP_ERR_WIFI_NOT_STARTED:
        // esp_wifi.h:658 documents ESP_ERR_WIFI_CONN for this call as "The station interface don't
        // initialized": that is NOT a started-but-disconnected station, so it must not light the outline.
        case ESP_ERR_WIFI_CONN: return om::ui::WifiLink::NotStarted;
        case ESP_ERR_WIFI_NOT_CONNECT: return om::ui::WifiLink::Disconnected;
        default: return om::ui::WifiLink::Unknown;
    }
}

const char* linkName(om::ui::WifiLink l) {
    switch (l) {
        case om::ui::WifiLink::Connected: return "connected";
        case om::ui::WifiLink::Disconnected: return "started, not connected";
        case om::ui::WifiLink::NotStarted: return "not started";
        case om::ui::WifiLink::Unknown:
        default: return "unknown";
    }
}

void probe() {
    // The REAL call. `esp_wifi_sta_get_ap_info` is the esp-hosted remote wrapper; on a station that is not
    // associated it fails with NOT_CONNECT, and before esp_wifi_init it fails with NOT_INIT. When it succeeds
    // its record carries the AP's `rssi` — one call, no second API.
    wifi_ap_record_t rec = {};
    const esp_err_t  e   = esp_wifi_sta_get_ap_info(&rec);
    const om::ui::WifiLink link = linkFromErr(e);
    Status next;
    next.link       = link;
    next.rssi_known = (link == om::ui::WifiLink::Connected);
    next.rssi_dbm   = next.rssi_known ? (int)rec.rssi : 0;

    Status before;
    portENTER_CRITICAL(&s_mux);
    before   = s_cached;
    s_cached = next;
    portEXIT_CRITICAL(&s_mux);

    if (before.link != next.link) {
        if (next.rssi_known)
            ESP_LOGI(TAG, "status: %s, rssi %d dBm", linkName(next.link), next.rssi_dbm);
        else
            ESP_LOGI(TAG, "status: %s (%s); no Wi-Fi icon", linkName(next.link),
                     esp_err_to_name(e));
    }
}

void probeTask(void*) {
    // Let hostedConnectC6() settle, then poll. 5 s while a station exists (the ticket's ceiling); a slower
    // 30 s while the driver is not started, so a build that never opens Wi-Fi does not chat with the C6.
    vTaskDelay(pdMS_TO_TICKS(1000));
    for (;;) {
        probe();
        Status now;
        portENTER_CRITICAL(&s_mux);
        now = s_cached;
        portEXIT_CRITICAL(&s_mux);
        const bool live = now.link == om::ui::WifiLink::Connected ||
                          now.link == om::ui::WifiLink::Disconnected;
        vTaskDelay(pdMS_TO_TICKS(live ? 5000 : 30000));
    }
}

}  // namespace

void begin() {
    if (s_started) return;
    s_started = true;
    portENTER_CRITICAL(&s_mux);
    s_cached = Status{};
    portEXIT_CRITICAL(&s_mux);
    if (xTaskCreate(probeTask, "wifi-status", 4096, nullptr, 2, nullptr) != pdPASS) {
        ESP_LOGW(TAG, "status task not started; the Wi-Fi icon stays hidden");
    }
}

Status status() {
    portENTER_CRITICAL(&s_mux);
    const Status copy = s_cached;
    portEXIT_CRITICAL(&s_mux);
    return copy;
}

}  // namespace wifi
}  // namespace om
