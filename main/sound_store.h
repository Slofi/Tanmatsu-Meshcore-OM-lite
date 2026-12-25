// SPDX-License-Identifier: MIT
// S514/EST-450: the sound settings' one NVS home.
//
// The FORMAT and every rule are in core/sound_events.h (host-tested). This file only reads and writes
// that byte blob in NVS namespace "mcsnd". Values are library ids exactly as the L2 stores them, so a
// choice means the same sound on both devices and a retired id still resolves through the L2's kRedirect.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sound_events.h"

namespace om {
namespace soundstore {

// Read "mcsnd"/"cfg". A missing or corrupt blob is NOT an error: the defaults (Sound On, volume 60,
// Boot Off, the L2's per-event defaults) are used and one line says which case it was.
bool begin();

const tm::soundcfg::SoundSettings& settings();

// Each setter writes the whole blob first and only then moves the live value, so a failed NVS write
// leaves the panel showing the value the device will really use after a reboot. False = not saved.
bool setMaster(bool on);
bool setVolume(uint8_t volume);
// S528 rD: "Even out volumes". Stored in the v2 blob (a v1 save decodes with it ON); Off means the
// rendered samples go to I2S exactly as renderSound() produced them.
bool setEvenOut(bool on);
// S551-G: "Welcome sound". Stored in the v3 blob (v1/v2 saves decode with it ON); Off silences the
// Tanmatsu-only "Power up" welcome at the end of the boot splash.
bool setWelcome(bool on);
bool setChoice(tm::soundcfg::Event ev, uint8_t id);

// S516/EST-478: the volume keys change the LIVE value on every press but write NVS at most once, after
// ~2 s with no presses (core/volume_popup.h::VolumeSave owns the arithmetic). volumeTick() is called once
// per main-loop pass with esp_timer milliseconds; it writes the whole blob when the window has passed and
// logs ONE line per actual write.
bool setVolumeLive(uint8_t volume, uint32_t now_ms);
void volumeTouch(uint32_t now_ms);
void volumeTick(uint32_t now_ms);
// S556 D-B5: write a pending volume change NOW (leaving to the launcher / powering off), past the 2 s idle
// window. No pending change = no NVS write. A failed write keeps the pending value.
bool flush();

// True when the namespace opened and the last read/write succeeded at least once.
bool available();

}  // namespace soundstore
}  // namespace om
