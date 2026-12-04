// SPDX-License-Identifier: MIT
// Device glue for the radio's live settings. See radio_settings.h for the split.
#include "radio_settings.h"

#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"

#include "radio_link.h"
#include "radio_presets.h"
#include "tz_apply.h"

namespace om {
namespace radiosettings {
namespace {

const char* TAG = "tm/radio";

constexpr const char* kNamespace = "mcrad";
constexpr const char* kVerKey    = "ver";
constexpr uint8_t     kVer       = 1;

// Seeds are 32 bytes (meshcore::kSeedBytes); 64 is only a "does it exist?" buffer.
constexpr size_t kIdentityProbeBytes = 64;

// S534 F4: s_plan / s_power / s_preset_index (and the few other live fields) are written on the UI task and
// read on the radio and main tasks. ONE portMUX spinlock guards every access; critical sections are a few
// assignments only — never NVS, never a radio call, never a log.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

bool s_first_start_picker = false;
bool s_configured         = false;
bool s_pending_apply      = false;

tm::RadioPlan s_plan = tm::kSloPlan;
int           s_preset_index = -1;   // -1 = Custom
int8_t        s_power        = tm::kRadioDefaultTxPowerDbm;
uint8_t       s_hash         = tm::kRadioDefaultPathHashBytes;
int           s_tz_index     = tm::kDefaultTimeZoneIndex;

bool identityPresent() {
  nvs_handle_t h;
  if (nvs_open("mcid", NVS_READONLY, &h) != ESP_OK) return false;
  uint8_t seed[kIdentityProbeBytes];
  size_t  len = sizeof(seed);
  const esp_err_t r = nvs_get_blob(h, "seed", seed, &len);
  nvs_close(h);
  return r == ESP_OK && len > 0;
}

// Type-agnostic presence. nvs_get_u8() is NOT a presence test: a key stored as u32/i8/str returns
// ESP_ERR_NVS_TYPE_MISMATCH, so a device whose only radio key is "pwr" (i8, from the TX-power stepper) would
// have looked unconfigured and the migration would have thrown the value away. find_key asks the namespace,
// not the type.
bool keyPresent(nvs_handle_t h, const char* key) {
  nvs_type_t type = NVS_TYPE_ANY;
  return nvs_find_key(h, key, &type) == ESP_OK;
}

// Any stored radio key means "configured": the migration rule must not run for this install.
bool anyRadioKey(nvs_handle_t h) {
  static const char* const keys[] = {"ver", "preset", "freq", "bw",    "sf",   "cr",    "sync", "pre",
                                     "ramp", "crc",   "ldro", "boost", "pwr", "phash", "tz"};
  for (const char* key : keys) {
    if (keyPresent(h, key)) return true;
  }
  return false;
}

uint8_t getU8(nvs_handle_t h, const char* key, uint8_t def) {
  uint8_t v = def;
  return nvs_get_u8(h, key, &v) == ESP_OK ? v : def;
}

uint16_t getU16(nvs_handle_t h, const char* key, uint16_t def) {
  uint16_t v = def;
  return nvs_get_u16(h, key, &v) == ESP_OK ? v : def;
}

uint32_t getU32(nvs_handle_t h, const char* key, uint32_t def) {
  uint32_t v = def;
  return nvs_get_u32(h, key, &v) == ESP_OK ? v : def;
}

int8_t getI8(nvs_handle_t h, const char* key, int8_t def) {
  int8_t v = def;
  return nvs_get_i8(h, key, &v) == ESP_OK ? v : def;
}

// `plan_changed` is true only when the chip's config itself changed (preset or TX power). A path-hash or
// time-zone change is a setting but NOT a radio retune: pushing the same config would only mute RX for a
// moment, so those write NVS and update RAM without asking the radio task for anything.
// Called with s_mux held, from the SAME critical section that already wrote s_plan / s_power, so the signal
// can only be raised after the guarded write is visible.
void markChangedLocked(bool plan_changed, bool radio_started) {
  s_configured         = true;
  s_first_start_picker = false;
  if (plan_changed && radio_started) s_pending_apply = true;   // pushed on the radio task's next loop
}

}  // namespace

void begin() {
  const bool identity = identityPresent();

  // S534 F4: begin() runs before the tasks, but it still uses locals and publishes them in ONE guarded write,
  // so no reader can ever see a half-loaded plan.
  tm::RadioPlan plan   = tm::kSloPlan;
  int           preset = -1;
  int8_t        power  = tm::kRadioDefaultTxPowerDbm;
  uint8_t       hash   = tm::kRadioDefaultPathHashBytes;
  int           tz_idx = tm::kDefaultTimeZoneIndex;
  bool          configured = false;

  nvs_handle_t h;
  bool keys = false;
  if (nvs_open(kNamespace, NVS_READONLY, &h) == ESP_OK) {
    keys = anyRadioKey(h);
    if (keys) {
      configured = true;
      preset = [&]() {
        const uint8_t v = getU8(h, "preset", 0xFF);
        return v < (uint8_t)tm::kRadioPresetCount ? (int)v : -1;
      }();

      power = getI8(h, "pwr", tm::kRadioDefaultTxPowerDbm);
      if (power < -9 || power > 22) {
        ESP_LOGW(TAG, "stored TX power %d out of range; using %d", (int)power,
                 (int)tm::kRadioDefaultTxPowerDbm);
        power = tm::kRadioDefaultTxPowerDbm;
      }

      // A version-1 plan blob as individual keys. Anything missing falls back to today's value, so a torn
      // write of one key can never invent a new frequency. S534 F1/F2: preamble and LDRO are then taken from
      // MeshCore's rules, exactly as a fresh pick would, so an old stored SF11 plan cannot keep the wrong pair.
      if (getU8(h, kVerKey, 0) == kVer) {
        tm::RadioPlan p = tm::kSloPlan;
        p.freq_hz   = getU32(h, "freq", tm::kSloPlan.freq_hz);
        p.bw_khz    = getU16(h, "bw", tm::kSloPlan.bw_khz);
        p.sf        = getU8(h, "sf", tm::kSloPlan.sf);
        p.cr        = getU8(h, "cr", tm::kSloPlan.cr);
        p.sync_word = getU8(h, "sync", tm::kSloPlan.sync_word);
        p.preamble  = getU16(h, "pre", tm::kSloPlan.preamble);
        p.ramp_us   = getU16(h, "ramp", tm::kSloPlan.ramp_us);
        p.crc       = getU8(h, "crc", 1) != 0;
        p.ldro      = getU8(h, "ldro", 0) != 0;
        p.rx_boost  = getU8(h, "boost", 1) != 0;
        p.power_dbm = power;
        // Guard the shift inside radio_ldro_recommended: only a chip-legal SF reaches the rule.
        if (p.sf >= 5 && p.sf <= 12) p = tm::radio_plan_normalised(p);
        if (tm::radio_plan_valid(p)) {
          plan = p;
        } else {
          ESP_LOGW(TAG, "stored radio plan is outside the chip's limits; using today's plan");
        }
      }

      hash = getU8(h, "phash", tm::kRadioDefaultPathHashBytes);
      if (hash < 1 || hash > 3) {
        ESP_LOGW(TAG, "stored path hash %u out of range; using %u", (unsigned)hash,
                 (unsigned)tm::kRadioDefaultPathHashBytes);
        hash = tm::kRadioDefaultPathHashBytes;
      }

      char tz[64];
      size_t tz_len = sizeof(tz);
      if (nvs_get_str(h, "tz", tz, &tz_len) == ESP_OK) {
        const int idx = tm::timeZoneIndexByPosix(tz);
        if (idx >= 0) tz_idx = idx;
        else ESP_LOGW(TAG, "stored time zone \"%s\" is not in the list; using Central Europe", tz);
      }
    }
    nvs_close(h);
  }

  // HARD RULE (core/radio_presets.h radioBootState): no radio keys at all -> today's exact values, and only a
  // device that also has NO identity sees the first-start picker.
  if (!keys) {
    const tm::RadioBootState boot = tm::radioBootState(identity, false);
    plan  = boot.plan;
    power = boot.tx_power_dbm;
    hash  = boot.path_hash;
    const int tz = tm::timeZoneIndexByPosix(boot.timezone_posix);
    tz_idx = tz >= 0 ? tz : tm::kDefaultTimeZoneIndex;
  }
  const bool picker = !identity && !keys;

  taskENTER_CRITICAL(&s_mux);
  s_plan               = plan;
  s_preset_index       = preset;
  s_power              = power;
  s_hash               = hash;
  s_tz_index           = tz_idx;
  s_configured         = configured;
  s_pending_apply      = false;
  s_first_start_picker = picker;
  taskEXIT_CRITICAL(&s_mux);

  ESP_LOGI(TAG, "settings: %.3f MHz bw %u sf %u cr 4/%u pwr %d dBm, preset %d, path hash %u B, TZ %s (%s)",
           (double)plan.freq_hz / 1000000.0, (unsigned)plan.bw_khz, (unsigned)plan.sf,
           (unsigned)plan.cr, (int)power, preset, (unsigned)hash,
           tm::kTimeZones[tz_idx].posix, keys ? "stored" : (identity ? "migrated" : "fresh"));
  if (picker) ESP_LOGI(TAG, "settings: FRESH device, first-start preset picker required");
}

bool firstStartPicker() {
  taskENTER_CRITICAL(&s_mux);
  const bool v = s_first_start_picker;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}

bool configured() {
  taskENTER_CRITICAL(&s_mux);
  const bool v = s_configured;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}

tm::RadioPlan plan() {
  taskENTER_CRITICAL(&s_mux);
  const tm::RadioPlan p = s_plan;
  taskEXIT_CRITICAL(&s_mux);
  return p;   // a COPY: callers never hold a pointer into the live state
}
int presetIndex() {
  taskENTER_CRITICAL(&s_mux);
  const int v = s_preset_index;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}
int8_t txPower() {
  taskENTER_CRITICAL(&s_mux);
  const int8_t v = s_power;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}
uint8_t pathHash() {
  taskENTER_CRITICAL(&s_mux);
  const uint8_t v = s_hash;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}
int timeZoneIndex() {
  taskENTER_CRITICAL(&s_mux);
  const int v = s_tz_index;
  taskEXIT_CRITICAL(&s_mux);
  return v;
}
const char* timeZonePosix() {
  taskENTER_CRITICAL(&s_mux);
  const int idx = s_tz_index;
  taskEXIT_CRITICAL(&s_mux);
  return tm::kTimeZones[idx].posix;
}

bool setPreset(int index) {
  if (!tm::radioPresetIndexValid(index)) return false;
  int8_t  power;
  uint8_t current_hash;
  taskENTER_CRITICAL(&s_mux);
  power        = s_power;
  current_hash = s_hash;
  taskEXIT_CRITICAL(&s_mux);

  const tm::RadioPlan p = tm::radioPlanFromPreset(index, power);
  if (!tm::radio_plan_valid(p)) {
    ESP_LOGE(TAG, "preset %d is outside the chip's limits; nothing changed", index);
    return false;
  }
  const int8_t  preset_hash = tm::kRadioPresets[index].path_hash;
  const uint8_t new_hash    = tm::radioPathHashAfterPreset(index, current_hash);

  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  esp_err_t r = nvs_set_u8(h, kVerKey, kVer);
  if (r == ESP_OK) r = nvs_set_u8(h, "preset", (uint8_t)index);
  if (r == ESP_OK) r = nvs_set_u32(h, "freq", p.freq_hz);
  if (r == ESP_OK) r = nvs_set_u16(h, "bw", p.bw_khz);
  if (r == ESP_OK) r = nvs_set_u8(h, "sf", p.sf);
  if (r == ESP_OK) r = nvs_set_u8(h, "cr", p.cr);
  if (r == ESP_OK) r = nvs_set_u8(h, "sync", p.sync_word);
  if (r == ESP_OK) r = nvs_set_u16(h, "pre", p.preamble);
  if (r == ESP_OK) r = nvs_set_u16(h, "ramp", p.ramp_us);
  if (r == ESP_OK) r = nvs_set_u8(h, "crc", p.crc ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_u8(h, "ldro", p.ldro ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_u8(h, "boost", p.rx_boost ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_i8(h, "pwr", power);   // unchanged by the preset, kept in step
  if (r == ESP_OK && preset_hash != tm::kRadioPresetKeepPathHash)
    r = nvs_set_u8(h, "phash", new_hash);
  if (r == ESP_OK) r = nvs_commit(h);
  nvs_close(h);
  if (r != ESP_OK) {
    ESP_LOGE(TAG, "radio preset %d: NVS write failed (%s); the old values stay", index, esp_err_to_name(r));
    return false;
  }

  const bool radio_started = radio::started();
  taskENTER_CRITICAL(&s_mux);
  s_plan         = p;
  s_preset_index = index;
  s_hash         = new_hash;
  markChangedLocked(true, radio_started);   // the chip's config changed; signal AFTER the write
  taskEXIT_CRITICAL(&s_mux);
  ESP_LOGI(TAG, "radio preset -> \"%s\" (%.3f MHz sf %u bw %s cr 4/%u)%s", tm::kRadioPresets[index].title,
           (double)p.freq_hz / 1000000.0, (unsigned)p.sf, tm::radioBwLabel(p.bw_khz), (unsigned)p.cr,
           preset_hash == tm::kRadioPresetKeepPathHash ? ", path hash kept" : "");
  return true;
}

bool setPlan(const tm::RadioPlan& in) {
  tm::RadioPlan p = in;
  int8_t power;
  taskENTER_CRITICAL(&s_mux);
  power = s_power;
  taskEXIT_CRITICAL(&s_mux);
  // The plan's power is the user's own TX-power setting, never part of a staged frequency edit.
  p.power_dbm = power;
  if (p.sf >= 5 && p.sf <= 12) p = tm::radio_plan_normalised(p);
  if (!tm::radio_plan_valid(p)) {
    ESP_LOGE(TAG, "staged radio plan is outside the chip's limits; nothing changed");
    return false;
  }

  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  // ONE write set: every version-1 key the loader reads (no new key), then one commit.
  esp_err_t r = nvs_set_u8(h, kVerKey, kVer);
  if (r == ESP_OK) r = nvs_set_u8(h, "preset", 0xFF);   // Custom: the values no longer match a stored title
  if (r == ESP_OK) r = nvs_set_u32(h, "freq", p.freq_hz);
  if (r == ESP_OK) r = nvs_set_u16(h, "bw", p.bw_khz);
  if (r == ESP_OK) r = nvs_set_u8(h, "sf", p.sf);
  if (r == ESP_OK) r = nvs_set_u8(h, "cr", p.cr);
  if (r == ESP_OK) r = nvs_set_u8(h, "sync", p.sync_word);
  if (r == ESP_OK) r = nvs_set_u16(h, "pre", p.preamble);
  if (r == ESP_OK) r = nvs_set_u16(h, "ramp", p.ramp_us);
  if (r == ESP_OK) r = nvs_set_u8(h, "crc", p.crc ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_u8(h, "ldro", p.ldro ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_u8(h, "boost", p.rx_boost ? 1 : 0);
  if (r == ESP_OK) r = nvs_set_i8(h, "pwr", power);
  if (r == ESP_OK) r = nvs_commit(h);
  nvs_close(h);
  if (r != ESP_OK) {
    ESP_LOGE(TAG, "radio plan: NVS write failed (%s); the old values stay", esp_err_to_name(r));
    return false;
  }

  const bool radio_started = radio::started();
  taskENTER_CRITICAL(&s_mux);
  s_plan         = p;
  s_preset_index = -1;
  markChangedLocked(true, radio_started);   // the chip's config changed; ONE push on the radio task
  taskEXIT_CRITICAL(&s_mux);
  ESP_LOGI(TAG, "radio plan -> %.3f MHz bw %u sf %u cr 4/%u (mcrad, one write set)",
           (double)p.freq_hz / 1000000.0, (unsigned)p.bw_khz, (unsigned)p.sf, (unsigned)p.cr);
  return true;
}

bool setTxPower(int dbm) {
  if (dbm < -9 || dbm > 22) return false;
  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  esp_err_t r = nvs_set_i8(h, "pwr", (int8_t)dbm);
  if (r == ESP_OK) r = nvs_commit(h);
  nvs_close(h);
  if (r != ESP_OK) {
    ESP_LOGE(TAG, "TX power: NVS write failed (%s); the old value stays", esp_err_to_name(r));
    return false;
  }
  const bool radio_started = radio::started();
  taskENTER_CRITICAL(&s_mux);
  s_power          = (int8_t)dbm;
  s_plan.power_dbm = s_power;
  markChangedLocked(true, radio_started);   // TX power is part of the chip's config
  taskEXIT_CRITICAL(&s_mux);
  ESP_LOGI(TAG, "TX power -> %d dBm (mcrad/pwr)", dbm);
  return true;
}

bool setPathHash(uint8_t bytes) {
  if (bytes < 1 || bytes > 3) return false;
  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  esp_err_t r = nvs_set_u8(h, "phash", bytes);
  if (r == ESP_OK) r = nvs_commit(h);
  nvs_close(h);
  if (r != ESP_OK) {
    ESP_LOGE(TAG, "path hash: NVS write failed (%s); the old value stays", esp_err_to_name(r));
    return false;
  }
  const bool radio_started = radio::started();
  taskENTER_CRITICAL(&s_mux);
  s_hash = bytes;
  markChangedLocked(false, radio_started);   // a frame field, not a chip config
  taskEXIT_CRITICAL(&s_mux);
  ESP_LOGI(TAG, "path hash -> %u B (mcrad/phash)", (unsigned)bytes);
  return true;
}

bool setTimeZoneIndex(int index) {
  if (!tm::timeZoneIndexValid(index)) return false;
  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  esp_err_t r = nvs_set_str(h, "tz", tm::kTimeZones[index].posix);
  if (r == ESP_OK) r = nvs_commit(h);
  nvs_close(h);
  if (r != ESP_OK) {
    ESP_LOGE(TAG, "time zone: NVS write failed (%s); the old zone stays", esp_err_to_name(r));
    return false;
  }
  const bool radio_started = radio::started();
  taskENTER_CRITICAL(&s_mux);
  s_tz_index = index;
  markChangedLocked(false, radio_started);   // a clock setting, not a chip config
  taskEXIT_CRITICAL(&s_mux);
  tzapply::apply(tm::kTimeZones[index].posix);
  ESP_LOGI(TAG, "time zone -> %s (%s)", tm::kTimeZones[index].name, tm::kTimeZones[index].posix);
  return true;
}

void applyTimeZoneNow() { tzapply::apply(timeZonePosix()); }

void serviceApply() {
  taskENTER_CRITICAL(&s_mux);
  if (!s_pending_apply) {
    taskEXIT_CRITICAL(&s_mux);
    return;
  }
  s_pending_apply = false;
  const tm::RadioPlan p = s_plan;   // the copy the radio task pushes
  taskEXIT_CRITICAL(&s_mux);
  if (!radio::started()) return;   // begin() will push the current plan
  if (!radio::apply(p)) {
    ESP_LOGE(TAG, "radio reconfigure FAILED; the status bar shows the failure");
  }
}

}  // namespace radiosettings
}  // namespace om
