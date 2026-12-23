// SPDX-License-Identifier: MIT
// S555 (Filip): the message text size's one NVS home (mcset/msgsize, a u8), the bright_store pattern.
//
// The FORMAT and the rules are core/chat_size.h (host-tested). This file only owns the NVS handle and the
// coalesced write: every Enter cycle moves the live value; one write follows ~2 s after the last press,
// never one per step.
#pragma once

#include <stdint.h>

#include "chat_size.h"

namespace om {
namespace msgsizestore {

// Open "mcset", read the u8 "msgsize", and return the size to apply NOW (absent = Small). Call after
// nvs_flash_init and before the first Chat draw.
om::mc::MsgSize begin();

// The live size the Settings row shows, the wrap budgets and the drawing uses.
om::mc::MsgSize value();

// A cycle: move the live value at once and schedule the coalesced write.
bool setLive(om::mc::MsgSize v, uint32_t now_ms);

// Any press, a clamp included, re-arms the write window.
void touch(uint32_t now_ms);

// Once per main-loop pass: writes the byte when the window passed. Returns true on an actual write.
bool tick(uint32_t now_ms);

// Write a pending value NOW (leaving to the launcher). No pending change = no NVS write.
bool flush();

bool available();

}  // namespace msgsizestore
}  // namespace om
