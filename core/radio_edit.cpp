// SPDX-License-Identifier: MIT
// S535 round U: the pure radio-editing rules. Host-tested in test/host/test_radio.cpp.
#include "radio_edit.h"

#include <stdio.h>
#include <string.h>

namespace tm {
namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }

constexpr uint32_t kFreqLowMin  = 863000000u;
constexpr uint32_t kFreqLowMax  = 870000000u;
constexpr uint32_t kFreqHighMin = 902000000u;
constexpr uint32_t kFreqHighMax = 928000000u;

constexpr RadioPickItem kBandwidth[] = {
    {7, "7.8 kHz", ""},   {10, "10.4 kHz", ""}, {15, "15.6 kHz", ""}, {20, "20.8 kHz", ""},
    {31, "31.25 kHz", ""}, {41, "41.7 kHz", ""}, {62, "62.5 kHz", "MeshCore's EU narrow step"},
    {125, "125 kHz", ""}, {250, "250 kHz", ""},  {500, "500 kHz", ""},
};

constexpr RadioPickItem kSpreading[] = {
    {5, "SF5", "fastest, shortest range"},  {6, "SF6", ""},
    {7, "SF7", ""},                         {8, "SF8", "the EU/UK narrow plan"},
    {9, "SF9", ""},                         {10, "SF10", ""},
    {11, "SF11", "long range"},             {12, "SF12", "longest range, slowest"},
};

constexpr RadioPickItem kCoding[] = {
    {5, "4/5", "most protection"}, {6, "4/6", ""}, {7, "4/7", ""}, {8, "4/8", "least overhead"},
};

constexpr RadioPickItem kPathHash[] = {
    {1, "1 B", "shortest path hash; works with every MeshCore"},
    {2, "2 B", "needs repeaters on MeshCore 1.14+"},
    {3, "3 B", "needs repeaters on MeshCore 1.14+"},
};

RadioPickItem kTxPower[kRadioTxPowerMaxDbm - kRadioTxPowerMinDbm + 1];
char        kTxPowerLabels[kRadioTxPowerMaxDbm - kRadioTxPowerMinDbm + 1][8];
bool        kTxPowerBuilt = false;

void buildTxPower() {
  if (kTxPowerBuilt) return;
  kTxPowerBuilt = true;
  for (int i = 0; i <= (int)kRadioTxPowerMaxDbm - (int)kRadioTxPowerMinDbm; ++i) {
    const int dbm = (int)kRadioTxPowerMinDbm + i;
    snprintf(kTxPowerLabels[i], sizeof(kTxPowerLabels[i]), "%d dBm", dbm);
    kTxPower[i] = RadioPickItem{(int16_t)dbm, kTxPowerLabels[i],
                                dbm == (int)kRadioTxPowerMaxDbm ? "maximum" : ""};
  }
}

}  // namespace

RadioFreqParse radioFrequencyFromText(const char* text, uint32_t* hz, bool* is_915) {
  if (hz != nullptr) *hz = 0;
  if (is_915 != nullptr) *is_915 = false;
  if (text == nullptr) return RadioFreqParse::Empty;

  while (*text == ' ') ++text;
  size_t n = 0;
  while (text[n] != '\0') ++n;
  while (n > 0 && text[n - 1] == ' ') --n;
  if (n == 0) return RadioFreqParse::Empty;

  uint64_t whole = 0;
  uint32_t frac  = 0;
  int      decimals = 0;
  bool     dot = false;
  bool     any_digit = false;
  for (size_t i = 0; i < n; ++i) {
    const char c = text[i];
    if (c == '.') {
      if (dot) return RadioFreqParse::Syntax;
      dot = true;
      continue;
    }
    if (!isDigit(c)) return RadioFreqParse::Syntax;   // a comma is refused here too
    any_digit = true;
    if (!dot) {
      whole = whole * 10u + (uint64_t)(c - '0');
      if (whole > 1000000u) whole = 1000000u;   // still out of range, never overflows
    } else {
      if (decimals >= 3) return RadioFreqParse::Syntax;
      frac = frac * 10u + (uint32_t)(c - '0');
      ++decimals;
    }
  }
  if (!any_digit) return RadioFreqParse::Syntax;
  while (decimals < 3) {
    frac *= 10u;
    ++decimals;
  }
  const uint64_t value = whole * 1000000u + (uint64_t)frac * 1000u;
  const bool in_low  = value >= kFreqLowMin && value <= kFreqLowMax;
  const bool in_high = value >= kFreqHighMin && value <= kFreqHighMax;
  if (!in_low && !in_high) return RadioFreqParse::Range;
  if (hz != nullptr) *hz = (uint32_t)value;
  if (is_915 != nullptr) *is_915 = in_high;
  return RadioFreqParse::Ok;
}

bool radioFrequencyDraftAccepts(const char* text, char c) {
  if (text == nullptr || c == '\0') return false;
  bool dot = false;
  int  decimals = 0;
  bool any = false;
  for (const char* p = text; *p != '\0'; ++p) {
    if (*p == '.') {
      dot = true;
      continue;
    }
    if (!isDigit(*p)) return false;   // never let a bad draft grow
    any = true;
    if (dot) ++decimals;
  }
  if (isDigit(c)) {
    if (dot && decimals >= 3) return false;
    return true;
  }
  if (c == '.') return any && !dot;
  return false;
}

bool radioFrequencyIs915(uint32_t hz) { return hz >= kFreqHighMin && hz <= kFreqHighMax; }

void radioFrequencyText(uint32_t hz, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  snprintf(out, cap, "%u.%03u", (unsigned)(hz / 1000000u), (unsigned)((hz % 1000000u) / 1000u));
}

RadioPlan radioPlanApplyStaged(const RadioPlan& base, const RadioStaged& staged) {
  RadioPlan p = base;
  if (staged.freq_set) p.freq_hz = staged.freq_hz;
  if (staged.bw_set) p.bw_khz = staged.bw_khz;
  if (staged.sf_set) p.sf = staged.sf;
  if (staged.cr_set) p.cr = staged.cr;
  // The ONE MeshCore rule: preamble and LDRO follow the resulting SF/bandwidth.
  if (p.sf >= 5 && p.sf <= 12) p = radio_plan_normalised(p);
  return p;
}

const char* radioStagedPresetName(const RadioPlan& base, int stored_index, const RadioStaged& staged,
                                  char* out, size_t cap) {
  if (out == nullptr || cap == 0) return "";
  int idx = -1;
  if (!staged.any()) {
    idx = radioPresetCurrent(stored_index, base);
  } else {
    const RadioPlan p = radioPlanApplyStaged(base, staged);
    idx = radioPresetMatch(p);
  }
  snprintf(out, cap, "%s", idx >= 0 ? kRadioPresets[idx].title : "Custom");
  return out;
}

void radioApplySheetText(const RadioPlan& base, const RadioStaged& staged, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  out[0] = '\0';
  const RadioPlan p = radioPlanApplyStaged(base, staged);
  char all[224];
  size_t used = 0;
  all[0] = '\0';
  auto add = [&](const char* s) {
    if (s == nullptr || s[0] == '\0') return;
    const size_t n = strlen(s);
    if (used + n + 1 >= sizeof(all)) return;
    memcpy(all + used, s, n);
    used += n;
    all[used] = '\0';
  };
  auto sep = [&]() { if (used > 0) add(", "); };

  if (staged.freq_set && staged.freq_hz != base.freq_hz) {
    char oldf[20], newf[20], pair[64];
    radioFrequencyText(base.freq_hz, oldf, sizeof(oldf));
    radioFrequencyText(staged.freq_hz, newf, sizeof(newf));
    snprintf(pair, sizeof(pair), "%s -> %s MHz", oldf, newf);
    sep();
    add(pair);
  }
  if (staged.bw_set && staged.bw_khz != base.bw_khz) {
    char oldb[20], newb[20], pair[64];
    radioBwValueLabel(base.bw_khz, oldb, sizeof(oldb));
    radioBwValueLabel(staged.bw_khz, newb, sizeof(newb));
    snprintf(pair, sizeof(pair), "BW%s -> BW%s", oldb, newb);
    sep();
    add(pair);
  }
  if (staged.sf_set && staged.sf != base.sf) {
    char pair[32];
    snprintf(pair, sizeof(pair), "SF%u -> SF%u", (unsigned)base.sf, (unsigned)staged.sf);
    sep();
    add(pair);
  }
  if (staged.cr_set && staged.cr != base.cr) {
    char pair[32];
    snprintf(pair, sizeof(pair), "CR%u -> CR%u", (unsigned)base.cr, (unsigned)staged.cr);
    sep();
    add(pair);
  }
  if (used == 0) add("No radio value changes");
  add(". ");
  if (radioFrequencyIs915(p.freq_hz))
    add("915 MHz band: only for 915 MHz hardware; not allowed in the EU.");
  else
    add("Nodes on other settings will not hear you.");
  snprintf(out, cap, "%s", all);
}

const RadioPickItem* radioPickItems(RadioPick which, int* count) {
  if (count != nullptr) *count = 0;
  const RadioPickItem* items = nullptr;
  int n = 0;
  switch (which) {
    case RadioPick::Bandwidth: items = kBandwidth; n = (int)(sizeof(kBandwidth) / sizeof(kBandwidth[0])); break;
    case RadioPick::Spreading: items = kSpreading; n = (int)(sizeof(kSpreading) / sizeof(kSpreading[0])); break;
    case RadioPick::Coding:    items = kCoding;    n = (int)(sizeof(kCoding) / sizeof(kCoding[0])); break;
    case RadioPick::TxPower:
      buildTxPower();
      items = kTxPower;
      n = (int)(sizeof(kTxPower) / sizeof(kTxPower[0]));
      break;
    case RadioPick::PathHash:  items = kPathHash;  n = (int)(sizeof(kPathHash) / sizeof(kPathHash[0])); break;
  }
  if (count != nullptr) *count = n;
  return items;
}

const char* radioPickTitle(RadioPick which) {
  switch (which) {
    case RadioPick::Bandwidth: return "Bandwidth";
    case RadioPick::Spreading: return "Spreading factor";
    case RadioPick::Coding:    return "Coding rate";
    case RadioPick::TxPower:   return "TX power";
    case RadioPick::PathHash:  return "Path hash";
  }
  return "";
}

int radioPickCurrentIndex(RadioPick which, const RadioPlan& plan, int8_t tx_power, uint8_t path_hash) {
  int n = 0;
  const RadioPickItem* items = radioPickItems(which, &n);
  int current = -1;
  switch (which) {
    case RadioPick::Bandwidth: current = plan.bw_khz; break;
    case RadioPick::Spreading: current = plan.sf; break;
    case RadioPick::Coding:    current = plan.cr; break;
    case RadioPick::TxPower:   current = tx_power; break;
    case RadioPick::PathHash:  current = path_hash; break;
  }
  for (int i = 0; i < n; ++i)
    if (items[i].value == current) return i;
  return -1;
}

void radioBwValueLabel(uint16_t bw_khz, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  switch (bw_khz) {
    case 7:   snprintf(out, cap, "7.8 kHz"); break;
    case 10:  snprintf(out, cap, "10.4 kHz"); break;
    case 15:  snprintf(out, cap, "15.6 kHz"); break;
    case 20:  snprintf(out, cap, "20.8 kHz"); break;
    case 31:  snprintf(out, cap, "31.25 kHz"); break;
    case 41:  snprintf(out, cap, "41.7 kHz"); break;
    case 62:  snprintf(out, cap, "62.5 kHz"); break;
    case 125: snprintf(out, cap, "125 kHz"); break;
    case 250: snprintf(out, cap, "250 kHz"); break;
    case 500: snprintf(out, cap, "500 kHz"); break;
    default:  snprintf(out, cap, "%u kHz", (unsigned)bw_khz); break;
  }
}

}  // namespace tm
