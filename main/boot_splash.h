// SPDX-License-Identifier: MIT
// S551-D: the animated boot splash's drawing half (deep space mesh, scaled to 800x480).
//
// The first frame is drawn as soon as the screen framebuffer exists (right after g_screen.begin()).
// The boot steps tick it from drawStartScreen and from the long map/history loops that are clearly safe;
// after boot the shell holds it until boot::splashMayEnd() says the animation has had its time (2000 ms,
// capped at 2500 ms). The state and every rule live in core/boot_splash_logic.h (host-tested); this file
// only draws and polls the input queue.
#pragma once

#include <stdint.h>

#include "screen.h"

namespace om {
namespace bootsplash {

// Reset the scheduler, draw the first frame of the splash now, and start swallowing keys.
// `input_queue` is the BSP input QueueHandle_t (kept as void* so this header pulls in no FreeRTOS headers).
void begin(om::ui::Screen& screen, void* input_queue, const char* status);

// Cheap once-per-pass call: poll keys (swallowed), advance the traces, update the status text and draw
// at most one frame when >= 33 ms have passed (or the status text changed, or force is true).
void tick(const char* status = nullptr, bool force = false);

// True while the splash owns the screen.
bool active();

// True once a key was pressed during the splash (it is swallowed, never sent to the first page).
bool keyPressed();

// True when the splash may end after boot: a key was pressed, or the hold reached its end/hard cap.
bool mayEnd(uint32_t nowMs, uint32_t bootDoneMs);

// Stop and log the one line: "[boot] splash N frames, worst X us, shown Y ms". Idempotent.
void finish();

uint32_t startMs();

}  // namespace bootsplash
}  // namespace om
