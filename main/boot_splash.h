// SPDX-License-Identifier: MIT
// S551-D: the animated boot splash's drawing half (deep space mesh, scaled to 800x480).
//
// S555-A: begin() prepares the static background, star draw table and fixed text layout BEFORE the first
// visible frame, then starts a small animation task that owns every later frame. Boot work on the main
// task therefore cannot freeze the animation. Frames are positioned by core/boot_splash_logic.h's
// fixed-step FrameClock (a wall stall never makes stars or shooting stars jump). tick() only updates the
// boot-step text and polls the input queue while the splash task is running; it is a fixed-step fallback
// only if the task could not be created.
//
// After boot the shell holds it until boot::splashMayEnd() says the animation has had its time (2000 ms,
// capped at 2500 ms). The state and every rule live in core/boot_splash_logic.h (host-tested); this file
// only draws and polls the input queue.
#pragma once

#include <stdint.h>

#include "screen.h"

namespace om {
namespace bootsplash {

// Reset the scheduler, prepare the static background/star table/text layout (logging "[splash] prep N ms"),
// draw and present the first frame, then start the animation task. `input_queue` is the BSP input
// QueueHandle_t (kept as void* so this header pulls in no FreeRTOS headers).
void begin(om::ui::Screen& screen, void* input_queue, const char* status);

// Cheap once-per-pass call: poll keys (swallowed) and update the status text. With the animation task
// running it never draws (the next 33 ms frame picks the text up); a status change never forces a second
// frame. If the task could not be created it draws at most one fixed-step frame per 33 ms (or if force).
void tick(const char* status = nullptr, bool force = false);

// True while the splash owns the screen.
bool active();

// True once a key was pressed during the splash (it is swallowed, never sent to the first page).
bool keyPressed();

// True when the splash may end after boot: a key was pressed, or the hold reached its end/hard cap.
bool mayEnd(uint32_t nowMs, uint32_t bootDoneMs);

// Stop the animation task and log the one diagnostics line:
//   "[boot] splash N frames, avg X.X ms, max Y.Y ms, longest gap Z.Z ms, shown W ms"
// Idempotent.
void finish();

uint32_t startMs();

}  // namespace bootsplash
}  // namespace om
