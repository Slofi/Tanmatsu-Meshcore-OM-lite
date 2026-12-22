// SPDX-License-Identifier: MIT
// S514/EST-450: ONE owner of the Tanmatsu's I2S channel and the sound task.
//
// The BSP brings the ES8156 codec and I2S up as part of bsp_device_initialize() (common/
// badge_bsp_device.c:84), so this module does NOT initialise them a second time: it takes the handle
// the BSP already published (bsp_audio_get_i2s_handle) and only falls back to bsp_audio_initialize()
// when that handle is missing. Everything else (the codec, the amplifier, the I2S clock) stays the
// BSP's; this file is the single writer of the channel.
//
// Playback is one low-priority task with its own small queue. The caller only copies a request into
// the queue (zero timeout): a full queue DROPS the request, so the radio task or the UI task can never
// be blocked by a chime. The task renders the L2's shared phrase (firmware/src/sound_synth.cpp) into a
// PSRAM buffer and streams it as interleaved 16-bit stereo, switching the amplifier on for the phrase
// and off afterwards.
#pragma once

#include <stdint.h>

#include "sound_events.h"

namespace om {
namespace audioout {

// Start the audio task after the SD card and the C6 link are up. Returns false (and logs ONE line) when
// the codec/I2S/buffer/task cannot be had; the caller then simply runs silent. Never throws, never
// blocks boot beyond the BSP's own initialisation.
bool begin();

bool ready();

// The per-event door: the stored choice, the master switch, the New-node notice gate and the 400 ms
// rate limit are all applied here. `newnode_notice_enabled` is only read for Event::NewNode.
bool playEvent(tm::soundcfg::Event ev, bool newnode_notice_enabled = true);

// Settings picker preview: the chosen sound now, bypassing the 400 ms event gate (it is an explicit
// user action) but NOT the master switch. Off is not previewable and returns false.
bool preview(uint8_t soundId);

// 0..100, the BSP's codec volume.
void setVolume(uint8_t percent);

// The amplifier's settle time before the first sample. The L2 waits 250 ms after enabling its ES8311
// amplifier; this is a different amp behind the CH32, and 30 ms is the first value to verify on the glass
// (the synth's own 2..14 ms attack is the rest of the anti-click story). Public because the S525 shutdown
// waits for it too: one number, not two.
constexpr uint32_t kAmpSettleMs = 30;

// S552-P: the extra margin the exits add on top of the phrase length + kAmpSettleMs before they save,
// hand over or cut power. It covers the audio task's dequeue + amplifier command latency and the DMA
// tail drain, so the whole phrase has certainly been played. One number for both exit paths.
constexpr uint32_t kPhraseMarginMs = 150;

// S516/EST-478: a volume key changed the level. Apply the new codec volume and play ONE short tick at it
// through the existing queue/synth path ("Soft Tick", the L2's Sent default). Nothing is played when the
// level is 0 (Muted) or the Sound master switch is Off — the volume still moves; the caller's pop-up says
// so. Its own ~10/s ceiling is only a guard against a repeating key; it does not touch the notification
// events' 400 ms gate.
bool volumeTick(uint8_t percent);

// S525: the short goodbye phrase on a power-off HOLD, queued FIRST (before the screen and the frame) because the
// CH32 may cut power ~300 ms later. The L2's fixed "Soft Lo" (sound_events.h::kShutdownSound), bypassing the
// 400 ms notification gate (this is an explicit state change, not a burst) but NOT the Sound master switch or
// volume 0. Returns the phrase's length in ms when it was queued, and 0 when it was not (not ready, Sound off,
// volume 0, or a full queue): the caller waits exactly that long plus the amp settle and then powers off.
// The hold path keeps this 250 ms phrase unchanged (S552-P: it is too short for Space Dusk).
uint32_t playShutdown();

// S552-P: the long goodbye "Space Dusk" on the two exits that have time (the Launcher sheet's Power off and
// Esc > Reboot to the launcher). Pre-rendered once at begin() into its own PSRAM buffer, queued through the
// same audio task, bypassing the 400 ms notification gate but following the SAME skip rules as playShutdown()
// (Sound master switch and volume 0; the Welcome sound switch does NOT silence the goodbye). Returns the
// phrase's length in ms when it was queued, and 0 when it was not (not ready, Sound off, volume 0, or a full
// queue). If its buffer was not pre-rendered it falls back to the short Soft Lo rather than going silent.
uint32_t playShutdownDusk();

// S551-G: the Tanmatsu-only "Space Dawn" welcome, pre-rendered once at begin() into its own PSRAM buffer
// and queued when the boot splash ends (normal start, or the first-start preset picker). Bypasses the
// 400 ms notification gate (a once-per-boot cue), but follows the Sound master switch, volume 0 and the
// Welcome sound switch, and is NOT DND-exempt. Returns false and logs one line if audio is not ready
// (never waits for it), the setting is off, the phrase was not pre-rendered, or the queue is full.
bool playWelcome();

uint32_t playedCount();
uint32_t droppedCount();

}  // namespace audioout
}  // namespace om
