// SPDX-License-Identifier: MIT
// S515/EST-461 item 3: the power button turns the screen and the keyboard backlight OFF (Filip: "a way to turn
// the screen off, like clicking the power button just turns the screen/keyboard back light off").
// S525: the button now has THREE jobs, and this file decides all three:
//   * a SHORT TAP (released before kPowerHoldMs) toggles the screen, exactly as the old press edge did;
//   * a HOLD (kPowerHoldMs) asks the app to POWER OFF — the CH32 coprocessor cuts the power by itself when the
//     button is held ~550 ms, so this decision is the app's chance to say goodbye first;
//   * while the screen is OFF every key is still swallowed (the key-lock), and only the power button wakes it.
//
// The whole DECISION is here, away from the BSP: main.cpp only performs it. That split is why this file can be
// host-tested, and it is the same shape as core/advert_rule.h and core/own_top.h.
//
// The rules, exactly:
//   * the PRESS edge only REMEMBERS the time; nothing visible changes until the release or the hold;
//   * the RELEASE of a press WE SAW toggles (Off / OnByPower), whatever its measured time: only tick() starts a
//     power-off (S525 review: the dequeue time of a release is not the time it happened);
//   * a release with no press seen (the button was already down when the app started) is IGNORED;
//   * tick(now_ms) returns PowerOff ONCE when the button has been held for kPowerHoldMs. After that, NO event
//     toggles anything (the release after a hold does nothing): the state is terminal;
//   * while OFF, EVERY key (navigation, keyboard, scancode) is SWALLOWED and the screen STAYS OFF: only the
//     power button wakes it. Filip, S515 (Claude's review, replacing "any key wakes it"): "not any button, the
//     power button wakes the device. It is also a 'key-lock' for transport.." — keys pressed in a pocket must do
//     nothing;
//   * a message arriving does NOT wake the screen (the sound still plays);
//   * nothing else changes: the radio, the chat and the sounds keep running.
#pragma once

#include <stdint.h>

namespace om {
namespace ui {

// S525: how long the power button must be held for the app to start a power-off. The CH32 cuts power at
// ~550 ms (its own 10 x 50 ms scan count); this leaves ~300 ms for the sound, the frame and the call. Named
// here, not in main.cpp, because the state machine is what decides; the [power] up log is how we tune it.
// S525 v90 (Claude): 250 -> 220. Filip's six taps on v89 measured 101-155 ms; every ms saved here is goodbye time
// before the CH32's cut. 65 ms of margin covers the CH32's 50 ms input-register step.
constexpr uint32_t kPowerHoldMs = 220;

// One input fact. The caller classifies the BSP event; nothing here knows a key code.
enum class ScreenEv : uint8_t {
    PowerPress,     // the power button went down (args_action.state == true)
    PowerRelease,   // …and up
    Key,            // a navigation / keyboard / scancode event
    Message,        // a packet, a notice, a DM: NOT an input, and it must not light the panel
};

// What the caller must DO. `OnByPower` means "restore the backlights and repaint once"; `Swallow` means "the
// screen is locked: drop this key, change nothing" (the key-lock); `PowerOff` means "start the goodbye now:
// this is the hold, not a tap". It is returned exactly once.
enum class ScreenAct : uint8_t { None, Off, OnByPower, Swallow, PowerOff };

struct ScreenPower {
    bool off = false;

    // S525: one press we saw and not released yet, the instant it went down, and whether the hold already
    // became PowerOff. `down_ms` is compared with unsigned subtraction, so the 32-bit wrap is safe.
    bool     held        = false;
    bool     powered_off = false;
    uint32_t down_ms     = 0;

    // One event in, one action out. `now_ms` is the caller's millisecond clock.
    ScreenAct onEvent(ScreenEv ev, uint32_t now_ms) {
        if (powered_off) return ScreenAct::None;   // terminal: nothing toggles any more
        switch (ev) {
            case ScreenEv::PowerPress:
                if (!held) {
                    held    = true;
                    down_ms = now_ms;
                }
                return ScreenAct::None;
            case ScreenEv::PowerRelease: {
                if (!held) return ScreenAct::None;   // a press we never saw: ignore it
                held = false;
                // S525 (Claude's review): a release is ALWAYS a tap unless tick() already said PowerOff. The
                // events carry no timestamp, so `now_ms` is when the loop DEQUEUED the release: a loop busy with
                // an SD write or a map frame would make a 100 ms tap look like a 300 ms hold and power the
                // device off. A real hold that the loop missed is still cut by the CH32 at ~550 ms.
                if (off) {
                    off = false;
                    return ScreenAct::OnByPower;
                }
                off = true;
                return ScreenAct::Off;
            }
            case ScreenEv::Key:
                return off ? ScreenAct::Swallow : ScreenAct::None;   // locked: the key is dropped, still dark
            case ScreenEv::Message:
                return ScreenAct::None;   // a message never wakes the screen
        }
        return ScreenAct::None;
    }

    // S525: the hold clock, called from the loop (at least every 20 ms while the button is down). Returns
    // PowerOff exactly once, at/after kPowerHoldMs; None before that, after it, and when nothing is held.
    ScreenAct tick(uint32_t now_ms) {
        if (powered_off || !held) return ScreenAct::None;
        if ((uint32_t)(now_ms - down_ms) < kPowerHoldMs) return ScreenAct::None;
        powered_off = true;
        held        = false;
        return ScreenAct::PowerOff;
    }

    // For the loop's "[power] up after N ms …" line and its 20 ms wait. Both are read-only.
    bool     heldDown() const { return held; }
    uint32_t heldMs(uint32_t now_ms) const { return held ? (uint32_t)(now_ms - down_ms) : 0; }
};

}  // namespace ui
}  // namespace om
