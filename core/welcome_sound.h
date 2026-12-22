// SPDX-License-Identifier: MIT
// The two Tanmatsu-only fixed phrases, rendered by one shared pure-C++ voice engine:
//
//   "Space Dawn" (S551-G), the welcome on the boot splash:
//     A 1.2 s rising E-major phrase ending on a bell:
//       0 ms    soft pad   E4   330 Hz  600 ms   (the dark sky, a bed under everything)
//       120 ms  kalimba    B4   494 Hz  160 ms   (first star)
//       240 ms  chime      E5   659 Hz  160 ms
//       360 ms  chime      G#5  831 Hz  160 ms
//       480 ms  chime      B5   988 Hz  200 ms   (the shooting star rising)
//       650 ms  bell       E6  1319 Hz  500 ms   (it lands: the gold ring)
//       700 ms  soft       B4   494 Hz  450 ms   (a warm fifth under the landing, fading out)
//
//   "Space Dusk" (S552-P), the goodbye on the two exits that have time for it (Esc > Power off and
//   Esc > Reboot to the launcher). It is the mirror of Space Dawn: the bell lands first and its gold
//   ring rings out while the same rising notes fall back to the dark:
//       0 ms    bell       E6  1319 Hz  450 ms   (the gold ring rings out)
//       0 ms    soft       E5   659 Hz  400 ms   (a quiet bed under the bell)
//       150 ms  chime      B5   988 Hz  180 ms
//       300 ms  chime      G#5  831 Hz  180 ms
//       450 ms  chime      E5   659 Hz  200 ms
//       600 ms  kalimba    B4   494 Hz  220 ms
//       750 ms  soft pad   E4   330 Hz  650 ms   (the dark sky closing, a slow fade to silence)
//
// Pure C++ (no allocation, no Arduino, no IDF): the caller passes the buffer, 16 kHz 16-bit mono at
// om::sound::kRate. Voices are sines + envelopes like the shared library (firmware/src/sound_synth.cpp):
// soft = slow-attack sine; kalimba = sine + weak 2nd partial, fast decay; chime = sine + weak 3rd partial,
// medium decay; bell = sine + inharmonic ~2.76x and ~5.4x partials, exponential decay. One gentle 6.5 kHz
// low-pass and a 3 ms tail fade give the same smooth edges as the shared phrases.
//
// Loudness: the shared library's normal sounds sit at -11 dBFS (its Even out target, core/sound_gain.h);
// both fixed phrases are levelled to the same loudest-50 ms RMS (~9.2k) with peak ~18.5k, well inside the
// shared headroom rule (peak <= om::sound::kPeakTarget = 28000), so they sit with them and are not louder.
#pragma once

#include <stdint.h>

#include "../../firmware/src/sound_synth.h"

namespace om {
namespace welcome {

// Space Dawn (the welcome).
constexpr int kTotalMs = 1200;
constexpr int kSamples = (int)((om::sound::kRate * (uint32_t)kTotalMs) / 1000u);
static_assert(kSamples <= om::sound::kMaxSamples, "Space Dawn must fit the shared audio path's kMaxMs");

// Space Dusk (the long goodbye). 750 ms + 650 ms = 1400 ms, under the shared kMaxMs (1500).
constexpr int kDuskTotalMs = 1400;
constexpr int kDuskSamples = (int)((om::sound::kRate * (uint32_t)kDuskTotalMs) / 1000u);
static_assert(kDuskTotalMs <= om::sound::kMaxMs, "Space Dusk must fit the shared audio path's kMaxMs");
static_assert(kDuskSamples <= om::sound::kMaxSamples, "Space Dusk must fit the shared audio path's kMaxSamples");

// What a phrase says (for the host test and docs; never read on the device).
struct NoteInfo {
  int atMs = 0;
  int durMs = 0;
  int hz = 0;
  const char* voice = "";
};

// Space Dawn: the note list and its renderer.
int noteCount();
bool note(int index, NoteInfo* out);
int render(int16_t* out, int cap);

// Space Dusk: its own note list and renderer, sharing the same voices and envelopes.
int duskNoteCount();
bool duskNote(int index, NoteInfo* out);
int renderDusk(int16_t* out, int cap);

// Render into out[cap] at 16 kHz, 16-bit mono. Returns the number of samples written (min(cap, kSamples)),
// or 0 for a bad buffer. A shorter buffer is cut with the usual 3 ms tail fade, never overrun. Deterministic:
// two calls with the same arguments write identical samples. No allocation. Both phrases follow this contract.

}  // namespace welcome
}  // namespace om
