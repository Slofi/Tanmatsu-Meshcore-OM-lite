// SPDX-License-Identifier: MIT
// The radio presets' helpers. Plain C++: no IDF, no NVS, no radio. Host-tested in test/host/test_radio.cpp.
#include "radio_presets.h"

#include <stdio.h>

namespace tm {

uint16_t radioBwKhzFromHz(uint32_t bw_hz) {
  switch (bw_hz) {
    case 62500u:  return 62u;    // the chip's 62.5 kHz step, spoken as 62
    case 125000u: return 125u;
    case 250000u: return 250u;
    default:      return 0u;     // not a bandwidth this build speaks
  }
}

const char* radioBwLabel(uint16_t bw_khz) {
  switch (bw_khz) {
    case 62:  return "62.5";
    case 125: return "125";
    case 250: return "250";
    default:  return "?";
  }
}

RadioPlan radioPlanFromPreset(int index, int8_t power_dbm) {
  if (!radioPresetIndexValid(index)) return RadioPlan{};
  const RadioPreset& r = kRadioPresets[index];
  RadioPlan p       = kSloPlan;     // sync 0x12, ramp, CRC, RX boost: the values no preset row carries
  p.freq_hz         = r.freq_hz;
  p.bw_khz          = radioBwKhzFromHz(r.bw_hz);
  p.sf              = r.sf;
  p.cr              = r.cr;
  p.power_dbm       = power_dbm;    // the user's own setting; a preset never chooses it
  return radio_plan_normalised(p);  // MeshCore's preamble rule + the >16 ms symbol LDRO rule
}

int radioPresetMatch(const RadioPlan& plan) {
  for (int i = 0; i < kRadioPresetCount; ++i) {
    const RadioPreset& r = kRadioPresets[i];
    if (plan.freq_hz != r.freq_hz) continue;
    if (plan.bw_khz != radioBwKhzFromHz(r.bw_hz)) continue;
    if (plan.sf != r.sf) continue;
    if (plan.cr != r.cr) continue;
    return i;   // first match wins
  }
  return -1;
}

uint8_t radioPathHashAfterPreset(int index, uint8_t current) {
  if (!radioPresetIndexValid(index)) return current;
  const int8_t h = kRadioPresets[index].path_hash;
  if (h == kRadioPresetKeepPathHash) return current;   // "-" leaves it as it is
  if (h < 1 || h > 3) return current;
  return (uint8_t)h;
}

void radioPresetDescription(int index, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  out[0] = '\0';
  if (!radioPresetIndexValid(index)) return;
  const RadioPreset& r = kRadioPresets[index];
  // 869.618 MHz, but 433.650 and 915.800 too: three decimals, always.
  snprintf(out, cap, "%.3f MHz / SF%u / BW%s / CR%u", (double)r.freq_hz / 1000000.0,
           (unsigned)r.sf, radioBwLabel(radioBwKhzFromHz(r.bw_hz)), (unsigned)r.cr);
}

}  // namespace tm
