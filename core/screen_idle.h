// SPDX-License-Identifier: MIT
// S552-L (improvement 7): the screen auto-off timer, adapted from the L2's tested EST-405 rules
// (firmware/src/screen_idle.h, read-only). Plain C++ so test/host proves the same decisions the shell runs.
//
// Filip: "I generally do not like auto screen-off features." Hence DEFAULT OFF, a missing NVS key is OFF,
// and nothing below runs while the switch is off (the loop only calls step()).
//
// The timer never owns the light. When step() says "now", the shell runs its ONE sleep transition (the same
// screenLightsOff() the power button drives, which also turns the keyboard backlight off) and the same
// power-button wake path brings it back, so there is one way to sleep and one way to wake.
//
// The rules:
//   * off after `timeout` ms with no key or power-button press;
//   * NOT while a composer or text field is open, a sheet/confirm/picker is up, a map pick/drag runs, or
//     the incoming-message plate is showing;
//   * a key or power press restarts the count;
//   * a blocker PAUSES the count instead of only postponing the moment: while the blocker is up the count
//     is held at zero, so closing it gives the full time again;
//   * an incoming message never wakes a dark screen (step() is a no-op while the screen is off).
#pragma once

#include <stdint.h>

namespace om {

// The six choices, in the order the Settings row lists them. Off is index 0 and the default, so a fresh
// install and an upgrade with no stored key both behave exactly as before this feature existed.
constexpr int kIdleChoiceCount = 6;
constexpr int kIdleDefaultIndex = 0;   // Off

struct IdleChoice {
  const char* label;
  uint32_t ms;
};

constexpr IdleChoice kIdleChoices[kIdleChoiceCount] = {
    {"Off", 0},
    {"30 s", 30000u},
    {"1 min", 60000u},
    {"2 min", 120000u},
    {"5 min", 300000u},
    {"10 min", 600000u},
};

// OUR setting, next to the other General device settings (mcset/bright, mcset/wifiboot, ...). One u8:
// the index into kIdleChoices. A missing key is Off and no byte is written for it, so existing devices
// keep their NVS untouched until the user changes the row.
constexpr const char* kIdlePrefNamespace = "mcset";
constexpr const char* kIdlePrefKey = "autooff";

// Enter on the Cycle row: the next choice, wrapping 10 min -> Off.
constexpr int screenIdleCycle(int current) {
  if (current < 0 || current >= kIdleChoiceCount) return kIdleDefaultIndex;
  return (current + 1) % kIdleChoiceCount;
}

// Everything that must keep the screen awake. The shell fills this once per pass from its own state.
struct IdleBlockers {
  bool keyboard = false;    // the composer or a text field is open
  bool popup = false;       // a sheet, confirmation, picker, sub-page or menu is showing
  bool mapGesture = false;  // a map pick/pan is in progress
  bool toast = false;       // the incoming-message plate is on the glass
};

constexpr bool idleBlocked(const IdleBlockers& b) {
  return b.keyboard || b.popup || b.mapGesture || b.toast;
}

class ScreenIdle {
 public:
  // Boot / loop start: the saved choice and the moment the count starts from.
  void begin(int choiceIndex, uint32_t nowMs) {
    choiceIndex_ = validIndex(choiceIndex) ? choiceIndex : kIdleDefaultIndex;
    lastActivityMs_ = nowMs;
  }

  // A new choice from the Settings row. Restarts the count from now; choosing Off disables the timer.
  void setChoiceIndex(int index, uint32_t nowMs) {
    if (!validIndex(index)) return;
    choiceIndex_ = index;
    lastActivityMs_ = nowMs;
  }

  // Any key or power-button press.
  void onActivity(uint32_t nowMs) { lastActivityMs_ = nowMs; }

  // Once per loop pass, after that pass's input was handled. Returns true on the ONE pass that must put
  // the screen to sleep; the caller then runs its one sleep transition. A blocked pass holds the count
  // at zero, so closing a sheet gives the whole time again.
  bool step(uint32_t nowMs, bool screenOn, const IdleBlockers& b) {
    if (!screenOn || !enabled()) return false;
    if (idleBlocked(b)) {
      lastActivityMs_ = nowMs;   // paused: blocked time never counts against the user
      return false;
    }
    if ((uint32_t)(nowMs - lastActivityMs_) < timeoutMs()) return false;
    // Restart from now: a missed wake or a fresh enable can never sleep on the first pass back.
    lastActivityMs_ = nowMs;
    return true;
  }

  bool enabled() const { return choiceIndex_ != 0; }
  int choiceIndex() const { return choiceIndex_; }
  uint32_t timeoutMs() const { return kIdleChoices[choiceIndex_].ms; }
  const char* choiceLabel() const { return kIdleChoices[choiceIndex_].label; }

 private:
  static bool validIndex(int i) { return i >= 0 && i < kIdleChoiceCount; }

  int choiceIndex_ = kIdleDefaultIndex;   // DEFAULT OFF
  uint32_t lastActivityMs_ = 0;
};

// The saved value. A missing key is the default and nothing is written for it; a set writes ONLY when
// the value really changes, so opening Settings and pressing Enter on the row already set costs no
// flash commit. The backend is the shell's NVS (mcset/autooff) and RAM in the host test.
class ScreenIdlePrefs {
 public:
  // read: true when the key exists (`out` holds it); false leaves the fallback. write: true on success.
  using ReadFn = bool (*)(void* ctx, const char* key, uint8_t fallback, uint8_t& out);
  using WriteFn = bool (*)(void* ctx, const char* key, uint8_t value);

  void begin(ReadFn read, WriteFn write, void* ctx) {
    read_ = read;
    write_ = write;
    ctx_ = ctx;
  }

  // A missing key is Off; an out-of-range stored byte also falls back to Off (never a surprise auto-off).
  void load() {
    const uint8_t raw = readU8(kIdlePrefKey, (uint8_t)kIdleDefaultIndex);
    choiceIndex_ = raw < (uint8_t)kIdleChoiceCount ? (int)raw : kIdleDefaultIndex;
  }

  int choiceIndex() const { return choiceIndex_; }
  const char* choiceLabel() const { return kIdleChoices[choiceIndex_].label; }

  // True when the store holds the value afterwards: a no-op change is success and writes nothing; a
  // failed write still leaves the RAM value changed, so the live timer follows what the user chose.
  bool setChoiceIndex(int index) {
    if (index < 0 || index >= kIdleChoiceCount) return false;
    if (index == choiceIndex_) return true;
    choiceIndex_ = index;
    return write_ != nullptr && write_(ctx_, kIdlePrefKey, (uint8_t)index);
  }

 private:
  uint8_t readU8(const char* key, uint8_t fallback) {
    uint8_t out = fallback;
    if (read_ != nullptr && read_(ctx_, key, fallback, out)) return out;
    return fallback;
  }

  ReadFn read_ = nullptr;
  WriteFn write_ = nullptr;
  void* ctx_ = nullptr;
  int choiceIndex_ = kIdleDefaultIndex;
};

}  // namespace om
