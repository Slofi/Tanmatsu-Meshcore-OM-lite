// SPDX-License-Identifier: MIT
// S528 round D: "Even out volumes" — a runtime, Tanmatsu-only gain for the rendered PCM.
//
// The user's complaint ("some sounds are way quieter than others") is about the SHARED library, so this
// must not change the L2's waveforms or firmware/ (the same sound_synth.cpp is compiled on both devices).
// The device therefore renders exactly as before and lifts only the Tanmatsu copy of the samples, after
// renderSound() and before writeMono() (main/audio_out.cpp::audioTask).
//
// The measurement is the one Claude used for sound-levels-before.txt: the loudest 50 ms window RMS, 800
// samples at 16 kHz with a step of 80. The target is -11.0 dBFS, the middle of the normal sounds' -10.2..
// -16.0 range. Rules, all pinned by test/host/test_sound_gain.cpp:
//   * only LIFT: gain >= 1.0 (a sound already at/above the target is untouched);
//   * at most +8 dB;
//   * the gain is reduced until peak * gain <= om::sound::kPeakTarget (28000);
//   * Battery Low (94) and Soft Tick (56) are exempt and stay byte-identical.
//
// The decision may use double (one sqrt per sound); the PER-SAMPLE loop is fixed point Q15, because the
// existing audio path does no float per sample (main/audio_out.cpp::writeMono only copies).
#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "../../firmware/src/sound_synth.h"

namespace tm {
namespace soundgain {

constexpr int kWindowSamples = 800;   // 50 ms at om::sound::kRate == 16000
constexpr int kWindowStep    = 80;    // the measuring program's step

// 32767 * 10^(-11.0/20) = 9234.995...  One LSB of rounding is well inside the target's meaning.
constexpr int kTargetLoudRms = 9235;

constexpr uint32_t kGainOneQ15 = 32768;   // 1.0
// floor(10^(8/20) * 32768) = 82309; 82309/32768 is +7.99995 dB, i.e. never ABOVE +8 dB.
constexpr uint32_t kMaxGainQ15 = 82309;

// The two deliberate exceptions. Both reasons are from sound-levels-before.txt and the library itself:
//   94 Battery Low — already the loudest (-7.4 dBFS window) and the one sound with its own target peak;
//      there is nothing to lift (and its 1.35 s warning must not be made harsher).
//   56 Soft Tick  — the deliberately quiet key/sent tick (sound_synth.cpp:245-249: the EST-390 touch
//      sound chose it BECAUSE it is the quietest short sound); its quietness is the design, not an accident.
constexpr bool evenOutExempt(uint8_t id) { return id == 94 || id == 56; }

// The loudest 50 ms window RMS, rounded to the nearest integer sample value. A phrase shorter than one
// window uses its overall RMS (the measuring program's own `if (n < w)` rule). 0 for an empty buffer.
inline int loudestWindowRms(const int16_t* samples, int n) {
  if (samples == nullptr || n <= 0) return 0;
  const int w = kWindowSamples;
  if (n < w) {
    int64_t sum = 0;
    for (int i = 0; i < n; ++i) sum += (int64_t)samples[i] * samples[i];
    return (int)(sqrt((double)sum / (double)n) + 0.5);
  }
  double best = 0.0;
  for (int start = 0; start + w <= n; start += kWindowStep) {
    int64_t sum = 0;
    for (int i = start; i < start + w; ++i) sum += (int64_t)samples[i] * samples[i];
    const double rms = sqrt((double)sum / (double)w);
    if (rms > best) best = rms;
  }
  return (int)(best + 0.5);
}

// The gain for already-rendered samples, in Q15. `peak` is the render's absolute peak (RenderInfo::peak).
// Unity when there is nothing to lift. A caller-supplied peak above kPeakTarget is left alone rather than
// cut (this header never attenuates); renderSound() itself guarantees <= kPeakTarget.
inline uint32_t gainQ15ForSamples(const int16_t* samples, int n, int peak) {
  const int rms = loudestWindowRms(samples, n);
  if (rms <= 0) return kGainOneQ15;

  double gain = (double)kTargetLoudRms / (double)rms;
  if (gain < 1.0) gain = 1.0;
  const double maxGain = (double)kMaxGainQ15 / (double)kGainOneQ15;
  if (gain > maxGain) gain = maxGain;

  uint32_t q = (uint32_t)(gain * (double)kGainOneQ15 + 0.5);
  if (q < kGainOneQ15) q = kGainOneQ15;
  if (q > kMaxGainQ15) q = kMaxGainQ15;

  int peakAbs = peak < 0 ? -peak : peak;
  if (peakAbs <= 0) {
    for (int i = 0; i < n; ++i) {
      const int v = samples[i] < 0 ? -(int)samples[i] : (int)samples[i];
      if (v > peakAbs) peakAbs = v;
    }
  }
  if (peakAbs > om::sound::kPeakTarget) {
    // The input already breaks the synth's own headroom promise: never attenuate here (gain >= 1).
    return kGainOneQ15;
  }
  if (peakAbs > 0) {
    const uint32_t peakCap = (uint32_t)(((int64_t)om::sound::kPeakTarget * kGainOneQ15) / peakAbs);
    if (q > peakCap) q = peakCap;
    if (q < kGainOneQ15) q = kGainOneQ15;
  }
  return q;
}

// The device's one call: Off or an exempt id is unity, so the samples are byte-identical to renderSound().
inline uint32_t gainQ15ForSound(uint8_t id, const int16_t* samples, int n, int peak,
                                bool even_out_enabled) {
  if (!even_out_enabled || evenOutExempt(id)) return kGainOneQ15;
  return gainQ15ForSamples(samples, n, peak);
}

// Apply a Q15 gain in place. Fixed point only: (sample * gain + half) >> 15, rounded to nearest. The
// clamp is a belt-and-braces guard; a gain from gainQ15ForSound() is already peak-capped so it never
// pushes a valid 16-bit sample over om::sound::kPeakTarget, let alone full scale.
inline void applyGain(int16_t* samples, int n, uint32_t gainQ15) {
  if (samples == nullptr || n <= 0 || gainQ15 == kGainOneQ15) return;
  for (int i = 0; i < n; ++i) {
    int32_t v = (int32_t)(((int64_t)samples[i] * (int64_t)gainQ15 + (int64_t)(kGainOneQ15 / 2)) >>
                         15);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    samples[i] = (int16_t)v;
  }
}

}  // namespace soundgain
}  // namespace tm
