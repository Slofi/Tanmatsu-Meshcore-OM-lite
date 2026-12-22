// SPDX-License-Identifier: MIT
#include "region_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

namespace om {
namespace regions {
namespace {

const char* TAG = "tm/regions";
const char* kNamespace = "mcch";
const char* kKey = "regions";

bool                    s_begun = false;
meshcore::RegionList    s_list;

// Enough room for the largest encoded list (12 names of 30 chars + 11 commas + NUL = 372) and a bad
// hand-edited value, which is refused rather than truncated.
char s_buf[512];

bool writeEncoded(nvs_handle_t h, const meshcore::RegionList& l) {
    char tmp[meshcore::kRegionListEncodedMax + 1];
    if (meshcore::regionListEncode(l, tmp, sizeof(tmp)) < 0) return false;
    esp_err_t r = nvs_set_str(h, kKey, tmp);
    if (r == ESP_OK) r = nvs_commit(h);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "save failed (%s); the old saved list stays", esp_err_to_name(r));
        return false;
    }
    return true;
}

bool persist(const meshcore::RegionList& l) {
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS %s unavailable; saved regions will not persist", kNamespace);
        return false;
    }
    const bool ok = writeEncoded(h, l);
    nvs_close(h);
    return ok;
}

}  // namespace

void begin() {
    if (s_begun) return;
    s_begun = true;

    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        meshcore::regionListSeed(s_list);
        ESP_LOGW(TAG, "NVS %s unavailable; using the default saved list in RAM", kNamespace);
        return;
    }

    size_t    len = 0;
    esp_err_t r   = nvs_get_str(h, kKey, nullptr, &len);
    if (r == ESP_ERR_NVS_NOT_FOUND) {
        meshcore::regionListSeed(s_list);
        if (writeEncoded(h, s_list)) ESP_LOGI(TAG, "first start: seeded si, eu, europe");
    } else if (r == ESP_OK && len > 0 && len <= sizeof(s_buf)) {
        size_t got = sizeof(s_buf);
        if (nvs_get_str(h, kKey, s_buf, &got) == ESP_OK) {
            const int n = meshcore::regionListDecode(s_buf, s_list);
            ESP_LOGI(TAG, "loaded %d saved region%s (key %s)", n, n == 1 ? "" : "s", kKey);
        } else {
            meshcore::regionListDecode("", s_list);
        }
    } else if (r == ESP_OK && len == 0) {
        // A present empty value is the user's empty list, not a first start.
        meshcore::regionListDecode("", s_list);
    } else if (r == ESP_OK) {
        ESP_LOGW(TAG, "stored list is %u B (over %u); ignored as empty", (unsigned)len,
                 (unsigned)sizeof(s_buf));
        meshcore::regionListDecode("", s_list);
    } else {
        ESP_LOGW(TAG, "read failed (%s); using the default saved list in RAM", esp_err_to_name(r));
        meshcore::regionListSeed(s_list);
    }
    nvs_close(h);
}

const meshcore::RegionList& list() {
    begin();
    return s_list;
}

bool add(const char* typed) {
    begin();
    meshcore::RegionList next = s_list;
    if (!meshcore::regionListAdd(next, typed)) {
        // Refused or already saved (core's add returns false for a duplicate). An invalid name must
        // not look saved; tell invalid apart with the canonical check.
        char canon[meshcore::kScopeNameMax + 1];
        return meshcore::scopeNameCanonical(typed, canon, (int)sizeof(canon)) > 0;
    }
    if (!persist(next)) return false;
    s_list = next;
    return true;
}

bool remove(const char* typed) {
    begin();
    meshcore::RegionList next = s_list;
    if (!meshcore::regionListRemove(next, typed)) return false;
    if (!persist(next)) return false;
    s_list = next;
    return true;
}

}  // namespace regions
}  // namespace om
