// SPDX-License-Identifier: MIT
// S555 (Filip): NVS glue for the message text size. The rules live in core/chat_size.h; nothing here
// decides what a size means, only how the one byte is read, kept and coalesced into NVS.
#include "msg_size_store.h"

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

namespace om {
namespace msgsizestore {
namespace {

const char* TAG         = "tm/msgsize";
const char* kNamespace  = "mcset";
const char* kKey        = "msgsize";

nvs_handle_t        s_nvs    = 0;
bool                s_opened = false;
om::mc::MsgSize     s_value  = om::mc::MsgSize::Small;
om::mc::MsgSizeSave s_save;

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

om::mc::MsgSize begin() {
    if (s_opened) return s_value;   // nvs_flash_init runs once; a second call must not reset the live value
    s_value = om::mc::MsgSize::Small;

    esp_err_t r = nvs_open(kNamespace, NVS_READWRITE, &s_nvs);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "NVS %s unavailable (%s): message size %s, changes will not persist", kNamespace,
                 esp_err_to_name(r), om::mc::msgSizeLabel(s_value));
        return s_value;
    }
    s_opened = true;

    uint8_t    raw     = 0;
    const bool present = nvs_get_u8(s_nvs, kKey, &raw) == ESP_OK;
    s_value            = om::mc::msgSizeFromStored(present, raw);
    if (!present)
        ESP_LOGI(TAG, "no stored message size: default %s", om::mc::msgSizeLabel(s_value));
    else
        ESP_LOGI(TAG, "message size loaded: stored %u -> %s", (unsigned)raw, om::mc::msgSizeLabel(s_value));
    return s_value;
}

om::mc::MsgSize value() { return s_value; }

bool available() { return s_opened; }

bool setLive(om::mc::MsgSize v, uint32_t now_ms) {
    s_value = v;
    s_save.changed(s_value, now_ms);
    return true;
}

void touch(uint32_t now_ms) { s_save.touch(now_ms); }

bool tick(uint32_t now_ms) {
    om::mc::MsgSize pending = om::mc::MsgSize::Small;
    if (!s_save.take(now_ms, &pending)) return false;
    if (!writeOne((uint8_t)pending)) {
        // Keep trying, but never in a tight loop: another full window (the brightness rule).
        s_save.changed(pending, now_ms);
        return false;
    }
    ESP_LOGI(TAG, "message size %s saved (coalesced after the key burst)", om::mc::msgSizeLabel(pending));
    return true;
}

bool flush() {
    if (!s_save.pending) return false;
    const om::mc::MsgSize pending = (om::mc::MsgSize)s_save.value;
    // S556 D-B5: clear only after the write succeeded; clearing first dropped the change on a failed NVS write
    // (tick() keeps it for retry, which is the rule).
    if (!writeOne((uint8_t)pending)) return false;
    s_save.clear();
    return true;
}

}  // namespace msgsizestore
}  // namespace om
