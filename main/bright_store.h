// SPDX-License-Identifier: MIT
// S525 r6: the screen brightness' one NVS home (mcset/bright, a u8).
//
// The FORMAT and the rules are core/brightness.h (host-tested). This file only owns the NVS handle and the
// coalesced write: every Left/Right or +/- step moves the live value; one write follows ~2 s after the last
// step, never one per step (the volume keys' pattern).
#pragma once

#include <stdint.h>

namespace om {
namespace brightstore {

// Open "mcset", read the u8 "bright", and return the value to apply NOW (0..100, default 100 when the key
// is absent or the namespace cannot be opened). Call after nvs_flash_init and before the panel is lit.
uint8_t begin();

// The live value the row shows and the panel uses.
uint8_t value();

// A step: clamp, move the live value at once, schedule the coalesced write.
bool setLive(uint8_t v, uint32_t now_ms);

// Any press, a clamp included, re-arms the write window.
void touch(uint32_t now_ms);

// Once per main-loop pass: writes the byte when the window passed. Returns true on an actual write.
bool tick(uint32_t now_ms);

// Write a pending value NOW (leaving to the launcher). No pending change = no NVS write.
bool flush();

bool available();

}  // namespace brightstore
}  // namespace om
