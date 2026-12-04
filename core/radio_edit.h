// SPDX-License-Identifier: MIT
// S535 round U: editing the RADIO plan without touching the radio until Apply.
//
// The DECISIONS live here, as data and pure functions: how a typed frequency becomes Hz and which
// ranges are legal, what "staged" means, the preset name a staged set reads, the Apply sheet's old ->
// new sentence, and the FIVE picker lists (bandwidth, spreading, coding, TX power, path hash).
// main/ only paints them and writes through the existing om::radiosettings path.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "radio_plan.h"
#include "radio_presets.h"

namespace tm {

// --------------------------------------------------------------------------------------- frequency
enum class RadioFreqParse : uint8_t {
  Ok = 0,
  Empty,    // nothing typed
  Syntax,   // not digits with at most one '.' and at most 3 decimals (a comma is refused)
  Range,    // well formed, but outside 863-870 and 902-928 MHz
};

// Text in MHz -> Hz. Accepts 863.000-870.000 and 902.000-928.000 inclusive. A comma is REFUSED
// (Syntax), never treated as a decimal point: the radix on this device is '.', and a comma is also a
// MeshCore name separator elsewhere in the app.
RadioFreqParse radioFrequencyFromText(const char* text, uint32_t* hz, bool* is_915 = nullptr);

// True when exactly one character may be typed after `text`: a digit, or one '.' while there is no
// dot yet and fewer than 3 decimal digits have been typed. An empty string accepts only a digit.
bool radioFrequencyDraftAccepts(const char* text, char c);

// True for 902.000-928.000 MHz (Filip's US band warning; it is a warning, never a block).
bool radioFrequencyIs915(uint32_t hz);

// "869.618" (no unit): the text field's own spelling of a frequency.
void radioFrequencyText(uint32_t hz, char* out, size_t cap);

// ----------------------------------------------------------------------------------------- staging
// RAM only. Nothing here writes NVS; main/ keeps one of these alive while Settings is open (and
// beyond, until Apply/Discard or a reboot).
struct RadioStaged {
  bool     freq_set = false;
  bool     bw_set   = false;
  bool     sf_set   = false;
  bool     cr_set   = false;
  uint32_t freq_hz  = 0;
  uint16_t bw_khz   = 0;   // the driver's integer step (62 means 62.5 kHz)
  uint8_t  sf       = 0;
  uint8_t  cr       = 0;

  bool any() const { return freq_set || bw_set || sf_set || cr_set; }
  void clear() { *this = RadioStaged{}; }
};

// Apply the staged fields to `base` and run MeshCore's ONE normalisation (preamble + LDRO). This is
// the same rule a preset uses, so a custom plan cannot keep a stale preamble/LDRO pair.
RadioPlan radioPlanApplyStaged(const RadioPlan& base, const RadioStaged& staged);

// The RADIO row's "Region / preset" text. With nothing staged this is exactly the existing rule
// (the stored title while its values still match, else the first value match, else Custom). With
// anything staged the answer is an EXACT match of the resulting plan, else "Custom".
const char* radioStagedPresetName(const RadioPlan& base, int stored_index, const RadioStaged& staged,
                                  char* out, size_t cap);

// The Apply sheet's body: only the values that really change, as "old -> new", then the honest tail.
// When the resulting frequency is in 902-928 the 915 MHz warning replaces the generic tail's place
// and says it is not allowed in the EU.
void radioApplySheetText(const RadioPlan& base, const RadioStaged& staged, char* out, size_t cap);

// ------------------------------------------------------------------------------------------ picker
enum class RadioPick : uint8_t { Bandwidth = 0, Spreading, Coding, TxPower, PathHash };

struct RadioPickItem {
  int16_t     value;   // driver kHz for BW; SF; CR (5..8); dBm; path-hash bytes
  const char* label;   // "62.5 kHz" / "SF8" / "4/8" / "22 dBm" / "2 B"
  const char* hint;    // one optional line under/after the label; "" = none
};

// Static, never freed. `count` receives the row count. Bandwidth's ten steps are exactly the chip's
// own (7.8, 10.4, 15.6, 20.8, 31.25, 41.7, 62.5, 125, 250, 500 kHz).
const RadioPickItem* radioPickItems(RadioPick which, int* count);

const char* radioPickTitle(RadioPick which);

// The index of the CURRENT value in that list, or -1 when it is not one of the rows (a custom
// bandwidth). The picker then shows that stored value as an extra first row marked "(current)".
int radioPickCurrentIndex(RadioPick which, const RadioPlan& plan, int8_t tx_power, uint8_t path_hash);

// "62.5 kHz" for a list value, or "100 kHz" for a stored value the list does not carry.
void radioBwValueLabel(uint16_t bw_khz, char* out, size_t cap);

inline constexpr int8_t kRadioTxPowerMinDbm = -9;
inline constexpr int8_t kRadioTxPowerMaxDbm = 22;

}  // namespace tm
