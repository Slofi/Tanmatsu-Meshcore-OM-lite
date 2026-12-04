// SPDX-License-Identifier: MIT
// The radio's live settings (S534 round S): plan / preset, TX power, path hash and time zone, in NVS.
//
// The DECISIONS are pure (core/radio_presets.h): the 27-row table, the match helper, the path-hash rule and
// the migration rule. This file is only the device glue: read the keys, keep RAM in step, and ask the radio
// task to push a new config (never the main task: the radio task is the one owner of the SX1262 RPCs).
//
// NVS namespace "mcrad", version key "ver" = 1. An install with no "mcrad" keys is migrated by the pure rule:
// an existing identity keeps today's exact plan (kSloPlan), 2-byte path hash and CET clock; a truly fresh
// device (no identity either) gets the same safe values plus the first-start picker flag.
#pragma once

#include <stdint.h>

#include "radio_plan.h"

namespace om {
namespace radiosettings {

// Call after nvs_flash_init(), before time_source::begin(). Reads the stored keys (or the migration values).
void begin();

// True only for a fresh device: no mcid/seed and no mcrad keys. main/ shows the preset picker and does not
// start the radio while this is true.
bool firstStartPicker();

// True once any radio key has been stored (also true when keys were loaded).
bool configured();

// S534 F4: a COPY taken under the settings spinlock. The plan is written on the UI task and read on the radio
// and main tasks, so no caller may hold a reference into the live state.
tm::RadioPlan plan();
int      presetIndex();      // stored index, or -1 when Custom
int8_t   txPower();
uint8_t  pathHash();
int      timeZoneIndex();
const char* timeZonePosix();

// Each setter writes NVS first; on failure it returns false and the old RAM value stays.
// setPreset also applies the preset's path-hash value when it has one ("-" keeps the current setting).
bool setPreset(int index);
// S535 round U: write the WHOLE edited plan at once (one NVS commit set, one push to the radio
// task). The stored "preset" key becomes 0xFF (Custom), so the row cannot claim a preset whose values
// no longer match. No new mcrad key is needed; every value is an existing version-1 key.
bool setPlan(const tm::RadioPlan& plan);
bool setTxPower(int dbm);
bool setPathHash(uint8_t bytes);
bool setTimeZoneIndex(int index);

// Radio task only: if a setter asked for a reconfigure, push the current plan and return to RX.
void serviceApply();

}  // namespace radiosettings
}  // namespace om
