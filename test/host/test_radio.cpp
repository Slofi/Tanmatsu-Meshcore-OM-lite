// SPDX-License-Identifier: MIT
// Host tests for S534 round S: the 27 MeshCore radio presets, the plan/match/path-hash rules, the boot
// migration rule, plan validation for all three bandwidths, and every POSIX time zone's real local time.
//
// Real exit code: 0 = every check passed. The checks print got/want when they fail, so a broken rule is
// visible, not just red.
#include <stdio.h>
#include <string.h>
#include <type_traits>

#include "radio_edit.h"
#include "radio_presets.h"
#include "radio_plan.h"
#include "settings.h"
#include "time_zones.h"
#include "../../main/radio_settings.h"

namespace {

using tm::radioApplySheetText;
using tm::radioBwValueLabel;
using tm::radioFrequencyDraftAccepts;
using tm::radioFrequencyFromText;
using tm::radioFrequencyText;
using tm::radioPickCurrentIndex;
using tm::radioPickItems;
using tm::radioPlanApplyStaged;
using tm::radioStagedPresetName;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);            \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,      \
             #got, #want, g_, w_);                                                    \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                                         \
  do {                                                                               \
    ++g_checks;                                                                      \
    if (strcmp((got), (want)) != 0) {                                                \
      printf("FAIL %s:%d  \"%s\" == \"%s\" (got \"%s\", want \"%s\")\n",            \
             __FILE__, __LINE__, (got), (want), (got), (want));                      \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

// ------------------------------------------------------------------------------- 1. the table, row by row
struct WantPreset {
  const char* title;
  uint32_t    freq_hz;
  uint8_t     sf;
  uint32_t    bw_hz;
  uint8_t     cr;
  int8_t      path_hash;
};

constexpr WantPreset kWant[] = {
    {"Australia", 915800000u, 10, 250000u, 5, 2},
    {"Australia (Narrow)", 916575000u, 7, 62500u, 7, 2},
    {"Australia (Mid)", 915075000u, 9, 125000u, 5, 2},
    {"Australia: SA, WA", 923125000u, 8, 62500u, 8, 2},
    {"Australia: QLD", 923125000u, 8, 62500u, 5, 2},
    {"Brazil", 923125000u, 8, 62500u, 8, -1},
    {"Canada", 910525000u, 7, 62500u, 5, 3},
    {"Costa Rica", 910525000u, 11, 125000u, 5, -1},
    {"EU/UK (Narrow)", 869618000u, 8, 62500u, 8, -1},
    {"EU/UK (Deprecated)", 869525000u, 11, 250000u, 5, -1},
    {"Czech Republic (Narrow)", 869432000u, 7, 62500u, 5, 2},
    {"EU 433MHz (Long Range)", 433650000u, 11, 250000u, 5, -1},
    {"EU 433MHz (Narrow)", 433650000u, 8, 62500u, 8, -1},
    {"Hungary", 869618000u, 7, 62500u, 5, 2},
    {"Netherlands", 869618000u, 7, 62500u, 5, -1},
    {"Netherlands (Limburg)", 869618000u, 8, 62500u, 8, 2},
    {"New Zealand (Narrow)", 917375000u, 7, 62500u, 5, 2},
    {"New Zealand (Gisborne)", 917375000u, 11, 250000u, 5, 1},
    {"Portugal 433", 433375000u, 9, 62500u, 6, -1},
    {"Portugal 868", 869618000u, 7, 62500u, 6, -1},
    {"Slovakia", 869618000u, 7, 62500u, 5, 2},
    {"Switzerland", 869618000u, 8, 62500u, 8, -1},
    {"Thailand", 921000000u, 7, 62500u, 5, -1},
    {"USA", 910525000u, 7, 62500u, 5, -1},
    {"USA - Southern California", 927875000u, 7, 62500u, 5, 3},
    {"Vietnam (Narrow)", 920250000u, 8, 62500u, 5, -1},
    {"Vietnam (Deprecated)", 920250000u, 11, 250000u, 5, -1},
};

constexpr int kWantCount = (int)(sizeof(kWant) / sizeof(kWant[0]));

bool samePreset(const tm::RadioPreset& got, const WantPreset& want) {
  return strcmp(got.title, want.title) == 0 && got.freq_hz == want.freq_hz && got.sf == want.sf &&
         got.bw_hz == want.bw_hz && got.cr == want.cr && got.path_hash == want.path_hash;
}

void test_table() {
  printf("test  the 27 preset rows (exact title / freq / SF / BW / CR / path hash)\n");
  CHECK_EQ(tm::kRadioPresetCount, 27);
  CHECK_EQ(kWantCount, 27);
  for (int i = 0; i < tm::kRadioPresetCount; ++i) {
    const tm::RadioPreset& p = tm::kRadioPresets[i];
    printf("  %2d  %-29s %9u Hz  SF%-2u  %6u Hz  CR%u  ph%d\n", i, p.title, (unsigned)p.freq_hz,
           (unsigned)p.sf, (unsigned)p.bw_hz, (unsigned)p.cr, (int)p.path_hash);
    CHECK_STR(p.title, kWant[i].title);
    CHECK_EQ(p.freq_hz, kWant[i].freq_hz);
    CHECK_EQ(p.sf, kWant[i].sf);
    CHECK_EQ(p.bw_hz, kWant[i].bw_hz);
    CHECK_EQ(p.cr, kWant[i].cr);
    CHECK_EQ(p.path_hash, kWant[i].path_hash);
  }

  // ARMED: the comparison above really sees a changed field. Mutation of row 0's frequency must NOT match.
  tm::RadioPreset mutated = tm::kRadioPresets[0];
  mutated.freq_hz += 1;
  ++g_checks;
  if (samePreset(mutated, kWant[0])) {
    printf("FAIL mutated row 0 still matched (got match, want no match)\n");
    ++g_failures;
  }
}

// ------------------------------------------------------------------------------ 2. plan + match helpers
void test_plan_and_match() {
  printf("test  plan builder + preset match (first match wins) / Custom\n");
  for (int i = 0; i < tm::kRadioPresetCount; ++i) {
    const tm::RadioPlan p = tm::radioPlanFromPreset(i);
    CHECK_EQ(p.freq_hz, tm::kRadioPresets[i].freq_hz);
    CHECK_EQ(p.bw_khz, tm::radioBwKhzFromHz(tm::kRadioPresets[i].bw_hz));
    CHECK_EQ(p.sf, tm::kRadioPresets[i].sf);
    CHECK_EQ(p.cr, tm::kRadioPresets[i].cr);
    // Sync 0x12 is today's value for EVERY preset; preamble follows MeshCore's per-SF rule (F1).
    CHECK_EQ(p.sync_word, 0x12);
    CHECK_EQ(p.preamble, p.sf <= 8 ? 32 : 16);
    CHECK_EQ(p.power_dbm, 22);   // the default power; a preset never chooses it
    CHECK(tm::radio_plan_valid(p));
    // First match wins, computed from the EXPECTED table, not from the implementation: several titles share
    // one radio signature (Brazil = Australia SA/WA; Limburg & Switzerland = EU/UK Narrow; USA = Canada;
    // Netherlands & Slovakia = Hungary).
    int first = -1;
    for (int j = 0; j <= i; ++j) {
      if (kWant[j].freq_hz == kWant[i].freq_hz && kWant[j].bw_hz == kWant[i].bw_hz &&
          kWant[j].sf == kWant[i].sf && kWant[j].cr == kWant[i].cr) {
        first = j;
        break;
      }
    }
    CHECK_EQ(tm::radioPresetMatch(p), first);
  }

  // The ticket's line: 869.618 / SF8 / BW62.5 / CR8 is EU/UK (Narrow), the FIRST match among the duplicates.
  CHECK_EQ(tm::radioPresetMatch(tm::kSloPlan), 8);
  // "Custom": a plan that matches no row.
  tm::RadioPlan custom = tm::kSloPlan;
  custom.freq_hz += 1000;
  CHECK_EQ(tm::radioPresetMatch(custom), -1);

  // The Settings row / current mark keeps the CHOSEN title when several rows share the same radio values:
  // Australia: QLD (4) and Brazil (5) both have SA/WA's 923.125 / 62.5 / SF8 signature, but the user picked
  // THEM. With no stored index (a migrated install) the first value match is the honest answer.
  CHECK_EQ(tm::radioPresetCurrent(4, tm::radioPlanFromPreset(4)), 4);
  CHECK_EQ(tm::radioPresetCurrent(5, tm::radioPlanFromPreset(5)), 5);
  CHECK_EQ(tm::radioPresetCurrent(-1, tm::kSloPlan), 8);
  CHECK_EQ(tm::radioPresetCurrent(0, tm::kSloPlan), 8);   // stale index: fall back to the value match
  CHECK_EQ(tm::radioPresetCurrent(4, custom), -1);        // a plan matching no row is still Custom

  char desc[64];
  tm::radioPresetDescription(8, desc, sizeof(desc));
  CHECK_STR(desc, "869.618 MHz / SF8 / BW62.5 / CR8");
  tm::radioPresetDescription(0, desc, sizeof(desc));
  CHECK_STR(desc, "915.800 MHz / SF10 / BW250 / CR5");
  tm::radioPresetDescription(7, desc, sizeof(desc));
  CHECK_STR(desc, "910.525 MHz / SF11 / BW125 / CR5");

  // A different TX power is the user's setting, not the preset's.
  CHECK_EQ(tm::radioPlanFromPreset(8, -9).power_dbm, -9);
  CHECK_EQ(tm::radioPlanFromPreset(8, 22).power_dbm, 22);
}

// ------------------------------------------------ 2b. F1/F2: MeshCore's preamble + LDRO rules, per preset
// Tsym = 2^SF / BW in microseconds, BW exact (62.5 kHz = 62500 Hz). The 27 rows in table order:
//   0 Australia            4.096 ms   1 Australia (Narrow)  2.048 ms   2 Australia (Mid)       4.096 ms
//   3 Australia: SA, WA    4.096 ms   4 Australia: QLD      4.096 ms   5 Brazil                4.096 ms
//   6 Canada               2.048 ms   7 Costa Rica         16.384 ms   8 EU/UK (Narrow)        4.096 ms
//   9 EU/UK (Deprecated)   8.192 ms  10 Czech Republic      2.048 ms  11 EU 433MHz (Long)     8.192 ms
//  12 EU 433MHz (Narrow)   4.096 ms  13 Hungary             2.048 ms  14 Netherlands          2.048 ms
//  15 Netherlands (Limb.)  4.096 ms  16 New Zealand (Narrow)2.048 ms  17 New Zealand (Gisb.)  8.192 ms
//  18 Portugal 433         8.192 ms  19 Portugal 868        2.048 ms  20 Slovakia             2.048 ms
//  21 Switzerland          4.096 ms  22 Thailand            2.048 ms  23 USA                  2.048 ms
//  24 USA - Southern Cal.  2.048 ms  25 Vietnam (Narrow)    4.096 ms  26 Vietnam (Deprecated) 8.192 ms
// Only Costa Rica (16.384 ms) is over the 16 ms LDRO line. Preamble: 32 for SF<=8, 16 for SF9..12.
void test_meshcore_radio_rules() {
  printf("test  F1/F2 MeshCore preamble (SF<=8 -> 32, else 16) + LDRO (Tsym > 16 ms) for all 27 presets\n");
  const uint64_t want_symbol_us[tm::kRadioPresetCount] = {
      4096, 2048, 4096, 4096, 4096, 4096, 2048, 16384, 4096, 8192, 2048, 8192, 4096, 2048,
      2048, 4096, 2048, 8192, 8192, 2048, 2048, 4096, 2048, 2048, 2048, 4096, 8192,
  };
  for (int i = 0; i < tm::kRadioPresetCount; ++i) {
    const tm::RadioPlan p = tm::radioPlanFromPreset(i);
    const uint64_t symbol_us = tm::radio_symbol_time_us(p);
    CHECK_EQ(symbol_us, want_symbol_us[i]);
    CHECK_EQ(tm::radio_bw_hz(p.bw_khz), (p.bw_khz == 62) ? 62500u : (uint64_t)p.bw_khz * 1000u);
    CHECK_EQ(p.preamble, p.sf <= 8 ? 32 : 16);
    CHECK_EQ(p.ldro, symbol_us > 16000u);
    CHECK_EQ(p.ldro, i == 7);   // Costa Rica is the ONLY preset over the line
  }

  // kSloPlan is untouched: SF8 -> preamble 32, 4.096 ms -> LDRO off.
  CHECK_EQ(tm::kSloPlan.preamble, 32);
  CHECK_EQ(tm::kSloPlan.ldro, false);
  CHECK_EQ(tm::radio_symbol_time_us(tm::kSloPlan), 4096u);

  // The SAME normalisation applied to a plan read back from NVS (core/radio_settings.cpp begin()).
  tm::RadioPlan stored = tm::kSloPlan;
  stored.sf = 11;
  stored.bw_khz = 125;
  stored.preamble = 32;   // a pre-S534 value must NOT survive
  stored.ldro = false;    // …nor this one
  stored = tm::radio_plan_normalised(stored);
  CHECK_EQ(stored.preamble, 16);
  CHECK_EQ(stored.ldro, true);

  stored = tm::kSloPlan;
  stored.sf = 9;
  stored.preamble = 32;
  stored = tm::radio_plan_normalised(stored);
  CHECK_EQ(stored.preamble, 16);
  CHECK_EQ(stored.ldro, false);

  // BW 62 is 62.5 kHz, not 62: SF10 / BW62 is 16384 us (62000 Hz would be 16516 us).
  tm::RadioPlan b62 = tm::kSloPlan;
  b62.sf = 10;
  b62.bw_khz = 62;
  CHECK_EQ(tm::radio_symbol_time_us(b62), 16384u);
  CHECK_EQ(tm::radio_bw_hz(62), 62500u);
  CHECK_EQ(tm::radio_bw_hz(125), 125000u);
}

// ------------------------------------------------ 2c. F4: the settings API hands out a COPY, never a reference
constexpr bool planReturnsByValue() {
  return std::is_same<decltype(om::radiosettings::plan()), tm::RadioPlan>::value;
}
constexpr bool planIsNotReference() {
  return !std::is_reference<decltype(om::radiosettings::plan())>::value;
}

void test_plan_copy_api() {
  printf("test  F4 radio settings plan() returns a RadioPlan copy (never a const reference)\n");
  CHECK_EQ(planReturnsByValue(), true);
  CHECK_EQ(planIsNotReference(), true);
}

// ------------------------------------------------ 2d. F5: the first-start picker's Esc exit sheet
void test_first_start_exit() {
  printf("test  F5 first-start Esc -> shared 'Exit to launcher?' sheet, Cancel focused, Apply leaves\n");
  CHECK_STR(tm::kFirstStartExitTitle, "Exit to launcher?");
  CHECK_STR(tm::kFirstStartExitText, "OM Lite needs a radio preset before it can start.");
  CHECK_STR(tm::kFirstStartExitApply, "Reboot");
  CHECK_EQ(tm::firstStartEscAsksExit(false), true);    // outside a sheet: ask
  CHECK_EQ(tm::firstStartEscAsksExit(true), false);    // inside: the sheet's Esc is Cancel
  CHECK_EQ(tm::firstStartConfirmLeaves(tm::FirstStartConfirm::Exit), true);
  CHECK_EQ(tm::firstStartConfirmLeaves(tm::FirstStartConfirm::Preset), false);

  // The shared sheet itself: beginConfirm(0) opens on Cancel, a plain Enter cancels, Left+Enter applies.
  tm::SettingsFrame f;
  f.reset(0, 1);
  CHECK(f.beginConfirm(0));
  CHECK_EQ(f.confirm_cancel, true);
  tm::SettingsKeyResult r = tm::settingsKey(f, tm::SetKey::Enter, nullptr, 0);
  CHECK_EQ(r.event, tm::SettingsEvent::ConfirmCancelled);
  CHECK(f.beginConfirm(0));
  r = tm::settingsKey(f, tm::SetKey::Left, nullptr, 0);
  CHECK_EQ(r.event, tm::SettingsEvent::ConfirmFocusMoved);
  CHECK_EQ(f.confirm_cancel, false);
  r = tm::settingsKey(f, tm::SetKey::Enter, nullptr, 0);
  CHECK_EQ(r.event, tm::SettingsEvent::ConfirmApplied);
}

// -------------------------------------------------------------------------------- 3. the migration rule
void test_migration() {
  printf("test  boot migration: existing identity + no radio keys -> today's exact values\n");
  const tm::RadioBootState old = tm::radioBootState(true, false);
  CHECK_EQ(old.first_start_picker, false);   // HARD RULE: no prompt on an existing device
  CHECK_EQ(old.plan.freq_hz, 869618000u);
  CHECK_EQ(old.plan.bw_khz, 62);
  CHECK_EQ(old.plan.sf, 8);
  CHECK_EQ(old.plan.cr, 8);
  CHECK_EQ(old.plan.sync_word, 0x12);
  CHECK_EQ(old.plan.preamble, 32);
  CHECK_EQ(old.plan.power_dbm, 22);
  CHECK_EQ(old.plan.ramp_us, 200);
  CHECK_EQ(old.plan.crc, true);
  CHECK_EQ(old.plan.ldro, false);
  CHECK_EQ(old.plan.rx_boost, true);
  CHECK_EQ(old.tx_power_dbm, 22);
  CHECK_EQ(old.path_hash, 2);
  CHECK_STR(old.timezone_posix, "CET-1CEST,M3.5.0,M10.5.0/3");
  // …and it is byte-for-byte the constant the pre-S534 build pushed.
  CHECK_EQ(old.plan.freq_hz, tm::kSloPlan.freq_hz);
  CHECK_EQ(old.plan.bw_khz, tm::kSloPlan.bw_khz);
  CHECK_EQ(old.plan.sf, tm::kSloPlan.sf);
  CHECK_EQ(old.plan.cr, tm::kSloPlan.cr);
  CHECK_EQ(old.plan.sync_word, tm::kSloPlan.sync_word);
  CHECK_EQ(old.plan.preamble, tm::kSloPlan.preamble);
  CHECK_EQ(old.plan.power_dbm, tm::kSloPlan.power_dbm);
  CHECK_EQ(old.plan.ramp_us, tm::kSloPlan.ramp_us);
  CHECK_EQ(old.plan.crc, tm::kSloPlan.crc);
  CHECK_EQ(old.plan.ldro, tm::kSloPlan.ldro);
  CHECK_EQ(old.plan.rx_boost, tm::kSloPlan.rx_boost);

  // A truly fresh device (no identity, no keys) gets the same safe values PLUS the picker flag.
  const tm::RadioBootState fresh = tm::radioBootState(false, false);
  CHECK_EQ(fresh.first_start_picker, true);
  CHECK_EQ(fresh.plan.freq_hz, 869618000u);
  CHECK_EQ(fresh.path_hash, 2);
  CHECK_STR(fresh.timezone_posix, "CET-1CEST,M3.5.0,M10.5.0/3");

  // No identity but stored radio keys is NOT the first start: keys mean this device was configured.
  CHECK_EQ(tm::radioBootState(false, true).first_start_picker, false);
  CHECK_EQ(tm::radioBootState(true, true).first_start_picker, false);
}

// ------------------------------------------------------------------------------ 4. path hash apply rules
void test_path_hash() {
  printf("test  path hash: a preset value SETS it, \"-\" KEEPS it\n");
  CHECK_EQ(tm::radioPathHashAfterPreset(6, 1), 3);    // Canada: 3
  CHECK_EQ(tm::radioPathHashAfterPreset(17, 3), 1);   // NZ (Gisborne): 1
  CHECK_EQ(tm::radioPathHashAfterPreset(5, 3), 3);    // Brazil: "-" keeps 3
  CHECK_EQ(tm::radioPathHashAfterPreset(8, 1), 1);    // EU/UK Narrow: "-" keeps 1
  CHECK_EQ(tm::radioPathHashAfterPreset(-1, 2), 2);   // no preset: keep
  CHECK_EQ(tm::radioPathHashAfterPreset(0, 2), 2);    // Australia: 2
}

// ------------------------------------------------------------------------------- 5. plan validation / BW
void test_validation() {
  printf("test  plan validation for BW 62500 / 125000 / 250000 and power -9..22\n");
  CHECK_EQ(tm::radioBwKhzFromHz(62500u), 62);    // 62 MEANS 62.5 kHz in the driver
  CHECK_EQ(tm::radioBwKhzFromHz(125000u), 125);
  CHECK_EQ(tm::radioBwKhzFromHz(250000u), 250);
  CHECK_EQ(tm::radioBwKhzFromHz(62000u), 0);     // the trap: 62 kHz is not 62.5 kHz
  CHECK_EQ(tm::radioBwKhzFromHz(0u), 0);

  const int narrow = 1;   // Australia (Narrow): 62.5
  const int mid    = 2;   // Australia (Mid): 125
  const int wide   = 0;   // Australia: 250
  CHECK(tm::radio_plan_valid(tm::radioPlanFromPreset(narrow)));
  CHECK(tm::radio_plan_valid(tm::radioPlanFromPreset(mid)));
  CHECK(tm::radio_plan_valid(tm::radioPlanFromPreset(wide)));

  tm::RadioPlan p = tm::kSloPlan;
  p.bw_khz = 63;
  CHECK(!tm::radio_plan_valid(p));   // the component would silently pick 125 kHz

  tm::RadioPlan q = tm::kSloPlan;
  q.power_dbm = -9;
  CHECK(tm::radio_plan_valid(q));
  q.power_dbm = 22;
  CHECK(tm::radio_plan_valid(q));
  q.power_dbm = -10;
  CHECK(!tm::radio_plan_valid(q));
  q.power_dbm = 23;
  CHECK(!tm::radio_plan_valid(q));

  CHECK(!tm::radio_plan_valid(tm::radioPlanFromPreset(-1)));
  CHECK(!tm::radio_plan_valid(tm::radioPlanFromPreset(tm::kRadioPresetCount)));
}

// ------------------------------------------------------------------------------------- 6. time zones
// The C library's localtime lives in its OWN translation unit (time_zone_probe.cpp): this test includes
// core/time_zones.h, whose namespace `tm` cannot share a TU with <time.h>'s `struct tm` (the same rule
// main/mc_link.cpp documents). The probe takes a POSIX string and an epoch, so the table stays in this file.
extern "C" long tzProbeUtcEpoch(int year, int month, int day, int hour);
extern "C" int  tzProbe(const char* posix, long epoch, int* hour, int* minute);

long utcEpochAt(int year, int month, int day, int hour) {
  return tzProbeUtcEpoch(year, month, day, hour);
}

struct ZoneWant {
  int jan_hour, jan_min;   // 2026-01-15 12:00 UTC
  int jul_hour, jul_min;   // 2026-07-01 12:00 UTC
};

void checkZone(const char* name, const char* posix, const ZoneWant& want) {
  const long jan = utcEpochAt(2026, 1, 15, 12);
  const long jul = utcEpochAt(2026, 7, 1, 12);
  int h = 0, m = 0;
  ++g_checks;
  if (!tzProbe(posix, jan, &h, &m) || h != want.jan_hour || m != want.jan_min) {
    printf("FAIL %s January (got %02d:%02d, want %02d:%02d)\n", name, h, m,
           want.jan_hour, want.jan_min);
    ++g_failures;
  }
  ++g_checks;
  if (!tzProbe(posix, jul, &h, &m) || h != want.jul_hour || m != want.jul_min) {
    printf("FAIL %s July (got %02d:%02d, want %02d:%02d)\n", name, h, m,
           want.jul_hour, want.jul_min);
    ++g_failures;
  }
}

void checkZoneIndex(int index, const char* name, const ZoneWant& want) {
  CHECK_STR(tm::kTimeZones[index].name, name);
  checkZone(tm::kTimeZones[index].name, tm::kTimeZones[index].posix, want);
}

void test_time_zones() {
  printf("test  every POSIX time zone: 2026-01-15 12:00Z and 2026-07-01 12:00Z, local got/want\n");
  CHECK(tm::kTimeZoneCount >= 15);
  CHECK_EQ(tm::kDefaultTimeZoneIndex, 2);
  CHECK_STR(tm::kDefaultTimeZonePosix, "CET-1CEST,M3.5.0,M10.5.0/3");
  CHECK_EQ(tm::timeZoneIndexByPosix("CET-1CEST,M3.5.0,M10.5.0/3"), 2);
  CHECK_EQ(tm::timeZoneIndexByName("Central Europe"), 2);
  CHECK_EQ(tm::timeZoneIndexByPosix("nonsense"), -1);
  CHECK_EQ(tm::timeZoneIndexByName("nonsense"), -1);

  // Every ACTUAL table entry, in table order, at two known UTC instants. January 15 and July 1 are both
  // outside the DST change days. The POSIX strings are checked through kTimeZones[i].posix, so a typo in the
  // table (not just in this test) is caught.
  checkZoneIndex(0, "UTC", ZoneWant{12, 0, 12, 0});
  checkZoneIndex(1, "UK / Ireland", ZoneWant{12, 0, 13, 0});
  checkZoneIndex(2, "Central Europe", ZoneWant{13, 0, 14, 0});
  checkZoneIndex(3, "Eastern Europe", ZoneWant{14, 0, 15, 0});
  checkZoneIndex(4, "US Eastern", ZoneWant{7, 0, 8, 0});
  checkZoneIndex(5, "US Central", ZoneWant{6, 0, 7, 0});
  checkZoneIndex(6, "US Mountain", ZoneWant{5, 0, 6, 0});
  checkZoneIndex(7, "US Pacific", ZoneWant{4, 0, 5, 0});
  checkZoneIndex(8, "Brazil Sao Paulo", ZoneWant{9, 0, 9, 0});
  checkZoneIndex(9, "Australia Sydney", ZoneWant{23, 0, 22, 0});
  checkZoneIndex(10, "Australia Adelaide", ZoneWant{22, 30, 21, 30});
  checkZoneIndex(11, "Australia Perth", ZoneWant{20, 0, 20, 0});
  checkZoneIndex(12, "Australia Brisbane", ZoneWant{22, 0, 22, 0});
  checkZoneIndex(13, "New Zealand", ZoneWant{1, 0, 0, 0});
  checkZoneIndex(14, "Vietnam / Thailand", ZoneWant{19, 0, 19, 0});
}

void test_round_u_frequency_text() {
  printf("test  round U: typed frequency -> Hz (edges, comma, decimals, 915 warning)\n");
  uint32_t hz = 0;
  bool w915 = false;
  CHECK_EQ((int)radioFrequencyFromText("869.618", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(hz, 869618000u);
  CHECK_EQ(w915, 0);
  CHECK_EQ((int)radioFrequencyFromText("869.6", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(hz, 869600000u);
  CHECK_EQ((int)radioFrequencyFromText("869", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(hz, 869000000u);
  // A comma is refused, never read as a decimal point.
  CHECK_EQ((int)radioFrequencyFromText("869,618", &hz, &w915), (int)tm::RadioFreqParse::Syntax);
  CHECK_EQ((int)radioFrequencyFromText("870.001", &hz, &w915), (int)tm::RadioFreqParse::Range);
  CHECK_EQ((int)radioFrequencyFromText("901.999", &hz, &w915), (int)tm::RadioFreqParse::Range);
  CHECK_EQ((int)radioFrequencyFromText("902.000", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(hz, 902000000u);
  CHECK_EQ(w915, 1);
  CHECK_EQ((int)radioFrequencyFromText("915.000", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(w915, 1);
  CHECK_EQ((int)radioFrequencyFromText("928.000", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ(hz, 928000000u);
  CHECK_EQ((int)radioFrequencyFromText("928.001", &hz, &w915), (int)tm::RadioFreqParse::Range);
  CHECK_EQ((int)radioFrequencyFromText("863.000", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ((int)radioFrequencyFromText("870.000", &hz, &w915), (int)tm::RadioFreqParse::Ok);
  CHECK_EQ((int)radioFrequencyFromText("", &hz, &w915), (int)tm::RadioFreqParse::Empty);
  CHECK_EQ((int)radioFrequencyFromText("abc", &hz, &w915), (int)tm::RadioFreqParse::Syntax);
  CHECK_EQ((int)radioFrequencyFromText("869.6180", &hz, &w915), (int)tm::RadioFreqParse::Syntax);

  CHECK(radioFrequencyDraftAccepts("869.61", '8'));
  CHECK(!radioFrequencyDraftAccepts("869.618", '8'));
  CHECK(radioFrequencyDraftAccepts("869", '.'));
  CHECK(!radioFrequencyDraftAccepts("869.618", '.'));
  CHECK(!radioFrequencyDraftAccepts("869", ','));
  CHECK(!radioFrequencyDraftAccepts("869", 'a'));
  CHECK(!radioFrequencyDraftAccepts("", '.'));

  char text[20];
  radioFrequencyText(869618000u, text, sizeof(text));
  CHECK_STR(text, "869.618");
  radioFrequencyText(915800000u, text, sizeof(text));
  CHECK_STR(text, "915.800");
}

void test_round_u_staged_preset() {
  printf("test  round U: staged set -> preset name (exact match only)\n");
  const tm::RadioPlan base = tm::kSloPlan;
  tm::RadioStaged s;
  char name[40];

  radioStagedPresetName(base, -1, s, name, sizeof(name));
  CHECK_STR(name, "EU/UK (Narrow)");
  CHECK_EQ(s.any(), 0);

  // The owner's plan with one changed value is Custom, not a near miss.
  s.sf_set = true;
  s.sf = 7;
  radioStagedPresetName(base, -1, s, name, sizeof(name));
  CHECK_STR(name, "Custom");
  CHECK_EQ(s.any(), 1);

  // Exactly EU/UK (Deprecated) reads its own title.
  s = tm::RadioStaged{};
  s.freq_set = true;
  s.freq_hz = 869525000u;
  s.bw_set = true;
  s.bw_khz = 250u;
  s.sf_set = true;
  s.sf = 11u;
  s.cr_set = true;
  s.cr = 5u;
  radioStagedPresetName(base, -1, s, name, sizeof(name));
  CHECK_STR(name, "EU/UK (Deprecated)");
  const tm::RadioPlan applied = tm::radioPlanApplyStaged(base, s);
  CHECK_EQ(applied.preamble, 16u);   // MeshCore's rule follows the staged SF
  CHECK_EQ(applied.ldro, 0);

  // A staged value equal to the live one is still an exact match.
  s = tm::RadioStaged{};
  s.freq_set = true;
  s.freq_hz = base.freq_hz;
  radioStagedPresetName(base, -1, s, name, sizeof(name));
  CHECK_STR(name, "EU/UK (Narrow)");
}

void test_round_u_apply_sheet() {
  printf("test  round U: the Apply sheet names only the changed values, plus the 915 line\n");
  const tm::RadioPlan base = tm::kSloPlan;
  tm::RadioStaged s;
  s.freq_set = true;
  s.freq_hz = 869525000u;
  s.sf_set = true;
  s.sf = 7u;
  char text[224];
  radioApplySheetText(base, s, text, sizeof(text));
  CHECK(strstr(text, "869.618 -> 869.525 MHz") != nullptr);
  CHECK(strstr(text, "SF8 -> SF7") != nullptr);
  CHECK(strstr(text, "BW") == nullptr);
  CHECK(strstr(text, "CR") == nullptr);
  CHECK(strstr(text, "Nodes on other settings will not hear you.") != nullptr);
  CHECK(strstr(text, "915 MHz band") == nullptr);

  s = tm::RadioStaged{};
  s.freq_set = true;
  s.freq_hz = 915800000u;
  radioApplySheetText(base, s, text, sizeof(text));
  CHECK(strstr(text, "869.618 -> 915.800 MHz") != nullptr);
  CHECK(strstr(text, "915 MHz band: only for 915 MHz hardware; not allowed in the EU.") != nullptr);
  CHECK(strstr(text, "Nodes on other settings") == nullptr);
}

void test_round_u_picker_lists() {
  printf("test  round U: the five picker lists, their current index and a custom bandwidth\n");
  int n = 0;
  const tm::RadioPickItem* bw = tm::radioPickItems(tm::RadioPick::Bandwidth, &n);
  CHECK_EQ(n, 10);
  CHECK_EQ(bw[0].value, 7);
  CHECK_STR(bw[0].label, "7.8 kHz");
  CHECK_EQ(bw[2].value, 15);
  CHECK_STR(bw[2].label, "15.6 kHz");
  CHECK_EQ(bw[6].value, 62);
  CHECK_STR(bw[6].label, "62.5 kHz");
  CHECK_EQ(bw[9].value, 500);
  CHECK_STR(bw[9].label, "500 kHz");

  const tm::RadioPickItem* sf = tm::radioPickItems(tm::RadioPick::Spreading, &n);
  CHECK_EQ(n, 8);
  CHECK_EQ(sf[0].value, 5);
  CHECK_EQ(sf[7].value, 12);
  CHECK_STR(sf[3].label, "SF8");

  const tm::RadioPickItem* cr = tm::radioPickItems(tm::RadioPick::Coding, &n);
  CHECK_EQ(n, 4);
  CHECK_EQ(cr[0].value, 5);
  CHECK_EQ(cr[3].value, 8);
  CHECK_STR(cr[3].label, "4/8");

  const tm::RadioPickItem* tx = tm::radioPickItems(tm::RadioPick::TxPower, &n);
  CHECK_EQ(n, 32);
  CHECK_EQ(tx[0].value, -9);
  CHECK_EQ(tx[31].value, 22);
  CHECK_STR(tx[31].label, "22 dBm");

  const tm::RadioPickItem* ph = tm::radioPickItems(tm::RadioPick::PathHash, &n);
  CHECK_EQ(n, 3);
  CHECK_EQ(ph[0].value, 1);
  CHECK_EQ(ph[2].value, 3);
  CHECK(strstr(ph[1].hint, "MeshCore 1.14+") != nullptr);
  CHECK(strstr(ph[2].hint, "MeshCore 1.14+") != nullptr);

  const tm::RadioPlan owner = tm::kSloPlan;
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::Bandwidth, owner, 22, 2), 6);
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::Spreading, owner, 22, 2), 3);
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::Coding, owner, 22, 2), 3);
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::TxPower, owner, 22, 2), 31);
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::PathHash, owner, 22, 2), 1);

  tm::RadioPlan custom = owner;
  custom.bw_khz = 100;   // stored by an older/future build: not in the list
  CHECK_EQ(tm::radioPickCurrentIndex(tm::RadioPick::Bandwidth, custom, 22, 2), -1);
  char label[20];
  tm::radioBwValueLabel(100, label, sizeof(label));
  CHECK_STR(label, "100 kHz");
}

}  // namespace

int main() {
  test_table();
  test_plan_and_match();
  test_meshcore_radio_rules();
  test_plan_copy_api();
  test_first_start_exit();
  test_migration();
  test_path_hash();
  test_validation();
  test_time_zones();
  test_round_u_frequency_text();
  test_round_u_staged_preset();
  test_round_u_apply_sheet();
  test_round_u_picker_lists();

  printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
