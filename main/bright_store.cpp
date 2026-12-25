// SPDX-License-Identifier: MIT
// S525 r6: NVS glue for the screen brightness. The rules live in core/brightness.h; nothing here decides
// what a value means, only how the one byte is read, kept and coalesced into NVS.
#include "bright_store.h"

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

#include "brightness.h"

namespace om {
namespace brightstore {
namespace {

const char* TAG = "tm/bright";
const char* kNamespace = "mcset";
const char* kKey = "bright";

nvs_handle_t s_nvs    = 0;
bool         s_opened = false;
uint8_t      s_value  = (uint8_t)tm::bright::kDefault;
tm::bright::Save s_save;

bool writeOne(uint8_t v) {
    if (!s_opened) return false;
    esp_err_t r = nvs_set_u8(s_nvs, kKey, v);
    if (r == ESP_OK) r = nvs_commit(s_nvs);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "save failed (%s); the old stored value stays", esp_err_to_name(r));
        return false;
    }
    return true;
}

}  // namespace

uint8_t begin() {
    if (s_opened) return s_value;   // nvs_flash_init runs once; a second call must not reset the live value
    s_value = (uint8_t)tm::bright::kDefault;

    esp_err_t r = nvs_open(kNamespace, NVS_READWRITE, &s_nvs);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "NVS %s unavailable (%s): brightness %u %%, changes will not persist", kNamespace,
                 esp_err_to_name(r), (unsigned)s_value);
        return s_value;
    }
    s_opened = true;

    uint8_t   raw     = 0;
    const bool present = nvs_get_u8(s_nvs, kKey, &raw) == ESP_OK;
    s_value            = tm::bright::fromStored(present, raw);
    if (!present)
        ESP_LOGI(TAG, "no stored brightness: default %u %%", (unsigned)s_value);
    else
        ESP_LOGI(TAG, "brightness loaded: stored %u -> applying %u %%", (unsigned)raw, (unsigned)s_value);
    return s_value;
}

uint8_t value() { return s_value; }

bool available() { return s_opened; }

bool setLive(uint8_t v, uint32_t now_ms) {
    s_value = tm::bright::clamp(v);
    s_save.changed(s_value, now_ms);
    return true;
}

void touch(uint32_t now_ms) { s_save.touch(now_ms); }

bool tick(uint32_t now_ms) {
    uint8_t pending = 0;
    if (!s_save.take(now_ms, &pending)) return false;
    if (!writeOne(pending)) {
        // Keep trying, but never in a tight loop: another full window (the volume keys' rule).
        s_save.changed(pending, now_ms);
        return false;
    }
    ESP_LOGI(TAG, "brightness %u %% saved (coalesced after the key burst)", (unsigned)pending);
    return true;
}

bool flush() {
    if (!s_save.pending) return false;
    const uint8_t pending = s_save.value;
    // S556 D-B5: clear only after the write succeeded; clearing first dropped the change on a failed NVS write
    // (tick() keeps it for retry, which is the rule).
    if (!writeOne(pending)) return false;
    s_save.clear();
    return true;
}

}  // namespace brightstore
}  // namespace om
