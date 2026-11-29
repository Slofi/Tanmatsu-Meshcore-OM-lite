// SPDX-License-Identifier: MIT
// S525 r6: the SCREEN BRIGHTNESS rule, as plain C++.
//
// The Settings › General row, the panel call and the NVS store all use these functions, so the host test
// drives exactly the arithmetic the device runs:
//   * the useful range is 10..100 % in steps of 10. ZERO IS NEVER A VALUE: a dark panel would look exactly
//     like the power button's screen-off, so the low end of the range is 10 %;
//   * Enter cycles +10 with a WRAP (100 -> 10), the same shape as the Volume row;
//   * Left/Right and +/- step and CLAMP at both ends (Left at 10 stays 10, Right at 100 stays 100);
//   * an ABSENT stored key means the default, 100 % (today's fixed value);
//   * a PRESENT but out-of-range stored value is CLAMPED into the range (0 -> 10, 250 -> 100). We chose the
//     clamp over "treat it as absent" because the user did store a number and the low clamp is still a
//     visible panel (10 %), whereas jumping silently to 100 % would look like the setting was ignored.
#pragma once

#include <stdint.h>

namespace tm {
namespace bright {

constexpr int kMin     = 10;
constexpr int kMax     = 100;
constexpr int kStep    = 10;
constexpr int kDefault = 100;

// One NVS write after two seconds with no key, the same window the Volume row uses.
constexpr uint32_t kSaveIdleMs = 2000;

// Clamp any number (a stored byte, a step result) into 10..100.
inline uint8_t clamp(int v) {
  if (v < kMin) return (uint8_t)kMin;
  if (v > kMax) return (uint8_t)kMax;
  return (uint8_t)v;
}

// What to apply at start: an absent key is the default; a present value is clamped.
inline uint8_t fromStored(bool present, int stored) {
  return present ? clamp(stored) : (uint8_t)kDefault;
}

// A Left/Right or +/- step: clamped, never wrapped.
inline uint8_t step(uint8_t current, int delta) { return clamp((int)clamp(current) + delta); }

// Enter on the Cycle row: +10, wrapping 100 -> 10. An invalid current value (below 10, e.g. a corrupt 0)
// lands on the low end, never on a fraction and never on 0.
inline uint8_t next(uint8_t current) {
  if (current < kMin || current >= kMax) return (uint8_t)kMin;
  return clamp((int)current + kStep);
}

// S526 rB: the USER STEP -> the BSP's real PWM percent. The BSP sends p*255/100 straight to the CH32
// (managed_components/badgeteam__badge-bsp/targets/tanmatsu/badge_bsp_display.c:220) and that firmware drives a
// LINEAR 0..255 PWM (coprocessor firmware src/application/main.c:197-204), so the panel saturates near 20-25 %
// duty: on the glass the user saw no change above 20 %. These ten numbers are the measured shape of the panel
// (10 -> 2 % is just visible, 100 -> 100 % is full). They are the ONE table: the Settings row, the start call
// and the wake restore all go through pwmPercent(). The stored NVS value stays the USER step.
// S526 v98 (Claude): the floor is the lowest PWM Filip has SEEN lit (10 %, S525/S526). v97 started at 2 % and the
// panel was black at the user's stored 10 % step. Steps between 10 and ~25 % are where the glass changes.
constexpr uint8_t kPwmMinVisible = 10;
constexpr uint8_t kPwmTable[10] = {10, 11, 13, 14, 16, 17, 19, 20, 25, 100};
constexpr int     kPwmCount     = 10;

static_assert(sizeof(kPwmTable) / sizeof(kPwmTable[0]) == kPwmCount, "the PWM table has ten steps");

// Map any user step into the table. A value between two steps takes the NEAREST entry; a corrupt value outside
// 10..100 lands on the first/last, so the panel is never dark on a bad byte.
inline uint8_t pwmPercent(int step_value) {
  int i = (step_value - kMin + kStep / 2) / kStep;
  if (i < 0) i = 0;
  if (i >= kPwmCount) i = kPwmCount - 1;
  return kPwmTable[i];
}

// The coalesced NVS write (same shape as volume_popup.h::VolumeSave): every step moves the LIVE value and
// re-arms the window; only the tick after ~2 s writes the byte.
struct Save {
  bool     pending = false;
  uint8_t  value   = 0;
  uint32_t last_ms = 0;

  void changed(uint8_t new_value, uint32_t now_ms) {
    pending = true;
    value   = new_value;
    last_ms = now_ms;
  }
  void touch(uint32_t now_ms) {
    if (pending) last_ms = now_ms;
  }
  bool due(uint32_t now_ms) const { return pending && (uint32_t)(now_ms - last_ms) >= kSaveIdleMs; }

  bool take(uint32_t now_ms, uint8_t* out) {
    if (!due(now_ms)) return false;
    pending = false;
    if (out != nullptr) *out = value;
    return true;
  }
  void clear() { pending = false; }
};

}  // namespace bright
}  // namespace tm
