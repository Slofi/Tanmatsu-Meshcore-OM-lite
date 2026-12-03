// SPDX-License-Identifier: MIT
// The radio presets (S534 round S): MeshCore's own community list, as data.
//
// SOURCE: https://api.meshcore.nz/api/v1/config — `config.suggested_radio_settings.entries`, read by Claude
// on 2026-12-03. The 27 rows below are that list, in its order. Frequency is stored in Hz and bandwidth in Hz
// (62500 / 125000 / 250000), never as the chip's integer "62" step: the conversion to the driver's units is
// ONE function, radioBwKhzFromHz(), so a 62.5 kHz row can never turn into 62 kHz or 125 kHz by accident.
//
// Every preset keeps today's sync word 0x12; its preamble and LDRO follow MeshCore's own rules (SF<=8 -> 32
// else 16; LDRO on when one symbol exceeds 16 ms — core/radio_plan.h radio_plan_normalised). The TX power is
// NOT in this table at all: it is its own setting and a preset never changes it. A `path_hash` of -1 means
// "leave the user's path hash size alone".
//
// Plain C++17, no IDF, no NVS: the host tests compare all 27 rows, the match helper, the plan builder and the
// migration rule (existing identity + no radio keys -> today's exact plan, 2-byte path hash, CET).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "radio_plan.h"
#include "time_zones.h"

namespace tm {

struct RadioPreset {
  const char* title;
  uint32_t    freq_hz;      // exact; e.g. 869618000
  uint8_t     sf;           // 5..12
  uint32_t    bw_hz;        // exact; 62500, 125000 or 250000
  uint8_t     cr;           // 5..8
  int8_t      path_hash;    // 1..3, or -1 = leave the current setting unchanged
};

inline constexpr int8_t kRadioPresetKeepPathHash = -1;
inline constexpr uint8_t kRadioDefaultPathHashBytes = 2;
inline constexpr int8_t  kRadioDefaultTxPowerDbm = 22;

// MeshCore's community list, exactly as read (order included).
inline constexpr RadioPreset kRadioPresets[] = {
    {"Australia", 915800000u, 10, 250000u, 5, 2},
    {"Australia (Narrow)", 916575000u, 7, 62500u, 7, 2},
    {"Australia (Mid)", 915075000u, 9, 125000u, 5, 2},
    {"Australia: SA, WA", 923125000u, 8, 62500u, 8, 2},
    {"Australia: QLD", 923125000u, 8, 62500u, 5, 2},
    {"Brazil", 923125000u, 8, 62500u, 8, kRadioPresetKeepPathHash},
    {"Canada", 910525000u, 7, 62500u, 5, 3},
    {"Costa Rica", 910525000u, 11, 125000u, 5, kRadioPresetKeepPathHash},
    {"EU/UK (Narrow)", 869618000u, 8, 62500u, 8, kRadioPresetKeepPathHash},
    {"EU/UK (Deprecated)", 869525000u, 11, 250000u, 5, kRadioPresetKeepPathHash},
    {"Czech Republic (Narrow)", 869432000u, 7, 62500u, 5, 2},
    {"EU 433MHz (Long Range)", 433650000u, 11, 250000u, 5, kRadioPresetKeepPathHash},
    {"EU 433MHz (Narrow)", 433650000u, 8, 62500u, 8, kRadioPresetKeepPathHash},
    {"Hungary", 869618000u, 7, 62500u, 5, 2},
    {"Netherlands", 869618000u, 7, 62500u, 5, kRadioPresetKeepPathHash},
    {"Netherlands (Limburg)", 869618000u, 8, 62500u, 8, 2},
    {"New Zealand (Narrow)", 917375000u, 7, 62500u, 5, 2},
    {"New Zealand (Gisborne)", 917375000u, 11, 250000u, 5, 1},
    {"Portugal 433", 433375000u, 9, 62500u, 6, kRadioPresetKeepPathHash},
    {"Portugal 868", 869618000u, 7, 62500u, 6, kRadioPresetKeepPathHash},
    {"Slovakia", 869618000u, 7, 62500u, 5, 2},
    {"Switzerland", 869618000u, 8, 62500u, 8, kRadioPresetKeepPathHash},
    {"Thailand", 921000000u, 7, 62500u, 5, kRadioPresetKeepPathHash},
    {"USA", 910525000u, 7, 62500u, 5, kRadioPresetKeepPathHash},
    {"USA - Southern California", 927875000u, 7, 62500u, 5, 3},
    {"Vietnam (Narrow)", 920250000u, 8, 62500u, 5, kRadioPresetKeepPathHash},
    {"Vietnam (Deprecated)", 920250000u, 11, 250000u, 5, kRadioPresetKeepPathHash},
};

inline constexpr int kRadioPresetCount = (int)(sizeof(kRadioPresets) / sizeof(kRadioPresets[0]));
static_assert(kRadioPresetCount == 27, "MeshCore's list read on 2026-12-03 has 27 entries");

// The driver's integer kHz step: 62 means 62.5 kHz (core/radio_plan.h and the component's lora.c:322).
// Returns 0 for a bandwidth this build does not speak; radio_plan_valid() then refuses the plan.
uint16_t radioBwKhzFromHz(uint32_t bw_hz);

// "62.5" / "125" / "250" / "?" for the Settings rows. Static storage; never freed.
const char* radioBwLabel(uint16_t bw_khz);

// True only for a preset index in range.
inline bool radioPresetIndexValid(int index) { return index >= 0 && index < kRadioPresetCount; }

// The plan the chip receives for this preset. Sync 0x12, ramp, CRC and RX boost come from kSloPlan; preamble
// and LDRO follow MeshCore's rules through radio_plan_normalised(); power comes from the user's own setting.
// An invalid index returns an all-zero plan, which radio_plan_valid() refuses.
RadioPlan radioPlanFromPreset(int index, int8_t power_dbm = kRadioDefaultTxPowerDbm);

// The first preset whose freq + bandwidth + SF + CR equal this plan, or -1 for Custom. First match wins:
// several titles share today's values, and the list's own first one (EU/UK Narrow) is the honest answer.
int radioPresetMatch(const RadioPlan& plan);

// True when `index` is in range and its freq + bandwidth + SF + CR equal the plan. The path hash is NOT part
// of the signature: two titles may share a radio channel and differ only in their path hash (Brazil vs
// Australia SA/WA, USA vs Canada), so the chosen TITLE must be kept separately from the value match.
inline bool radioPresetSignatureMatches(const RadioPlan& plan, int index) {
  if (!radioPresetIndexValid(index)) return false;
  const RadioPreset& r = kRadioPresets[index];
  return plan.freq_hz == r.freq_hz && plan.bw_khz == radioBwKhzFromHz(r.bw_hz) && plan.sf == r.sf &&
         plan.cr == r.cr;
}

// What the Settings row shows and the picker marks. A stored preset keeps its OWN title while its values still
// match (Australia: QLD is not "Australia: SA, WA" just because they transmit identically); with no stored
// index (a migrated old install) or a stale one, fall back to the first value match, else Custom (-1).
inline int radioPresetCurrent(int stored_index, const RadioPlan& plan) {
  if (radioPresetSignatureMatches(plan, stored_index)) return stored_index;
  return radioPresetMatch(plan);
}

// A preset with a path hash value SETS it; "-" (kRadioPresetKeepPathHash) leaves the current value as it is.
uint8_t radioPathHashAfterPreset(int index, uint8_t current);

// "869.618 MHz / SF8 / BW62.5 / CR8" — the picker's description line. Always NUL-terminated when cap > 0.
void radioPresetDescription(int index, char* out, size_t cap);

// ---------------------------------------------------------------------------------------- boot migration
// What a boot with NO stored radio keys must use. This is the HARD RULE as one pure function:
//   * an existing device (mcid/seed present) and no radio keys -> EXACTLY today: kSloPlan (869.618 MHz,
//     BW 62.5, SF8, CR8, sync 0x12, preamble 32, 22 dBm), 2-byte path hash, CET; no first-start prompt.
//   * a truly fresh device (no identity AND no radio keys) -> the same safe defaults, plus the first-start
//     preset picker flag, so main/ does not start the radio until the user picks.
// `radio_keys_present` means the NVS namespace "mcrad" holds any of ver/freq/preset/pwr/phash/tz; when it
// does, main/radio_settings.cpp loads those keys instead of calling this rule.
struct RadioBootState {
  RadioPlan   plan;
  int8_t      tx_power_dbm;
  uint8_t     path_hash;
  const char* timezone_posix;
  bool        first_start_picker;
};

inline RadioBootState radioBootState(bool identity_present, bool radio_keys_present) {
  RadioBootState s{};
  s.plan                = kSloPlan;
  s.tx_power_dbm        = kRadioDefaultTxPowerDbm;
  s.path_hash           = kRadioDefaultPathHashBytes;
  s.timezone_posix      = kDefaultTimeZonePosix;
  s.first_start_picker  = !identity_present && !radio_keys_present;
  return s;
}

// The stored plan's power is a separate setting; keep the plan and the setting in step.
inline RadioPlan radioPlanWithPower(RadioPlan p, int8_t power_dbm) {
  p.power_dbm = power_dbm;
  return p;
}

// ------------------------------------------------------------------------------------ first-start exit (S534 F5)
// A fresh device may not enter the app without a preset, but Esc is not a dead key: outside a confirm it opens
// the SAME shared confirm sheet every other leave uses, with these exact words. Apply runs the app's existing
// "Reboot to launcher" path (main/main.cpp leaveToLauncher), never a second copy.
inline constexpr const char* kFirstStartExitTitle = "Exit to launcher?";
inline constexpr const char* kFirstStartExitText  = "OM Lite needs a radio preset before it can start.";
inline constexpr const char* kFirstStartExitApply = "Reboot";

// Esc on the picker: only when no sheet is up does it ask; a sheet's own Esc is Cancel.
inline bool firstStartEscAsksExit(bool confirm_open) { return !confirm_open; }

// Which sheet the picker has open. Choosing a preset stays the ONLY way INTO the app; Exit leaves it.
enum class FirstStartConfirm : uint8_t { Preset = 0, Exit };
inline bool firstStartConfirmLeaves(FirstStartConfirm kind) { return kind == FirstStartConfirm::Exit; }

}  // namespace tm
