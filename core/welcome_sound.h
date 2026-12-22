// SPDX-License-Identifier: MIT
// S553-B: the two Tanmatsu-only fixed phrases, rendered by one shared pure-C++ voice engine:
//
//   "Power up", the welcome queued when the boot splash ends:
//     0 ms    beep   660 Hz   60 ms
//     100 ms  beep   990 Hz   60 ms
//     200 ms  beep  1320 Hz  120 ms
//     total 320 ms + a 40 ms silent tail = 360 ms.
//
//   "Power down", the goodbye on the two exits that have time for it (Esc > Power off and
//   Esc > Reboot to the launcher). The exact mirror: falling, the last beep a bit longer so it reads
//   as "off":
//     0 ms    beep  1320 Hz   60 ms
//     100 ms  beep   990 Hz   60 ms
//     200 ms  beep   660 Hz  160 ms
//     total 360 ms + a 40 ms silent tail = 400 ms.
//
// The voice is one plain device beep, NOT musical: a square-ish tone = sine fundamental + 1/3 of the
// 3rd harmonic + 1/5 of the 5th (band-limited, no aliasing at 16 kHz: any partial above ~7 kHz is
// dropped), with a 3 ms linear attack, flat sustain and 6 ms linear release. No decay ring, no bell,
// no pad, no reverb, no vibrato. One gentle 6.5 kHz low-pass and a 3 ms tail fade give the same
// smooth edges as the shared phrases.
//
// Loudness: a square-ish beep sounds louder than a sine at the same RMS, so both phrases are levelled
// to ~0.8x the shared Even out loudest-50 ms target (~7.4k instead of ~9.2k), with the peak well
// under the shared headroom rule (peak <= om::sound::kPeakTarget = 28000).
#pragma once

#include <stdint.h>

#include "../../firmware/src/sound_synth.h"

namespace om {
namespace welcome {

// Power up (the welcome): 320 ms of beeps + a 40 ms silent tail.
constexpr int kTotalMs = 360;
constexpr int kSamples = (int)((om::sound::kRate * (uint32_t)kTotalMs) / 1000u);
static_assert(kSamples <= om::sound::kMaxSamples, "Power up must fit the shared audio path's kMaxMs");

// Power down (the goodbye): 360 ms of beeps + a 40 ms silent tail, under the shared kMaxMs (1500).
constexpr int kDuskTotalMs = 400;
constexpr int kDuskSamples = (int)((om::sound::kRate * (uint32_t)kDuskTotalMs) / 1000u);
static_assert(kDuskTotalMs <= om::sound::kMaxMs, "Power down must fit the shared audio path's kMaxMs");
static_assert(kDuskSamples <= om::sound::kMaxSamples, "Power down must fit the shared audio path's kMaxSamples");

// What a phrase says (for the host test and docs; never read on the device).
struct NoteInfo {
  int atMs = 0;
  int durMs = 0;
  int hz = 0;
  const char* voice = "";
};

// Power up: the note list and its renderer.
int noteCount();
bool note(int index, NoteInfo* out);
int render(int16_t* out, int cap);

// Power down: its own note list and renderer, sharing the same voice and envelope.
int duskNoteCount();
bool duskNote(int index, NoteInfo* out);
int renderDusk(int16_t* out, int cap);

// Render into out[cap] at 16 kHz, 16-bit mono. Returns the number of samples written (min(cap, kSamples)),
// or 0 for a bad buffer. A shorter buffer is cut with the usual 3 ms tail fade, never overrun. Deterministic:
// two calls with the same arguments write identical samples. No allocation. Both phrases follow this contract.

}  // namespace welcome
}  // namespace om
