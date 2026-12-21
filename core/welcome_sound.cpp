// SPDX-License-Identifier: MIT
// S551-G: the Tanmatsu-only welcome sound, "Space Dawn". See welcome_sound.h for the phrase and the split.
//
// The renderer follows the shared library's shape (firmware/src/sound_synth.cpp): one pass over a fixed
// note table, sine partials with a smoothstep attack + exponential decay + linear release, a gentle
// one-pole low-pass, then a short tail fade to exactly zero. Unlike the shared library's per-note bound
// this phrase has one fixed, levelled design scale (0.725): its loudest 50 ms window lands at ~-11 dBFS,
// the same loudness the shared normal sounds get from Even out volumes, and the peak (~18.5k) is well
// below the shared kPeakTarget (28000). A final rescale keeps the headroom promise if the table changes.
#include "welcome_sound.h"

#include <math.h>

namespace om {
namespace welcome {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kLowpassHz = 6500.0f;   // gentle, the same as the shared synth
constexpr float kAliasMaxHz = 7200.0f;  // skip a partial above this (Nyquist is 8 kHz)
constexpr int kTailFadeMs = 3;          // final ramp to exactly zero (no click at the end)
constexpr float kDesignScale = 0.725f;  // levelled for ~-11 dBFS loudest window, peak ~18.5k

enum class Voice : uint8_t { Soft = 0, Kalimba, Chime, Bell, Count };

struct VoiceDef {
  float attackMs;
  float releaseMs;
  float tauMs;      // exponential decay time constant
  float sustain;    // level the exponential decay aims at
  float gain;
  uint8_t parts;
  float ratio[3];
  float amp[3];
  float upperDecay[3];   // p > 0: extra decay (1 = same as the fundamental)
};

// Soft: slow attack, long sustain, one clean sine. Kalimba: sine + a weak 2nd partial, fast decay.
// Chime: sine + a weak 3rd partial, medium decay. Bell: sine + inharmonic ~2.76x and ~5.4x partials,
// exponential decay. The 5.4x of E6 is 7123 Hz, under the 7200 Hz alias guard.
constexpr VoiceDef kVoices[(int)Voice::Count] = {
    // attack, release, tau, sustain, gain, parts, ratios, amps, upper decay
    {35.0f, 120.0f, 380.0f, 0.30f, 0.55f, 1, {1.00f, 0.00f, 0.00f}, {1.00f, 0.00f, 0.00f}, {1.0f, 1.0f, 1.0f}},
    {2.0f, 18.0f, 35.0f, 0.00f, 0.70f, 2, {1.00f, 2.00f, 0.00f}, {1.00f, 0.14f, 0.00f}, {1.0f, 2.2f, 1.0f}},
    {5.0f, 28.0f, 80.0f, 0.00f, 0.64f, 2, {1.00f, 3.00f, 0.00f}, {1.00f, 0.10f, 0.00f}, {1.0f, 1.8f, 1.0f}},
    {3.0f, 85.0f, 140.0f, 0.00f, 0.64f, 3, {1.00f, 2.76f, 5.40f}, {1.00f, 0.28f, 0.13f}, {1.0f, 1.7f, 2.6f}},
};

struct Note {
  uint16_t atMs;
  uint16_t durMs;
  uint16_t hz;
  Voice voice;
  uint8_t level;   // 0..255, relative loudness inside the phrase
};

constexpr Note kNotes[] = {
    {0, 600, 330, Voice::Soft, 150},       // E4 pad: the dark sky
    {120, 160, 494, Voice::Kalimba, 165},  // B4: first star
    {240, 160, 659, Voice::Chime, 175},    // E5
    {360, 160, 831, Voice::Chime, 175},    // G#5
    {480, 200, 988, Voice::Chime, 180},    // B5: the shooting star rising
    {650, 500, 1319, Voice::Bell, 255},    // E6: the landing (gold ring)
    {700, 450, 494, Voice::Soft, 140},     // B4: warm fifth under the landing, fading out
};
constexpr int kNoteCount = (int)(sizeof(kNotes) / sizeof(kNotes[0]));

const char* voiceName(Voice v) {
  switch (v) {
    case Voice::Soft: return "soft";
    case Voice::Kalimba: return "kalimba";
    case Voice::Chime: return "chime";
    case Voice::Bell: return "bell";
    default: return "";
  }
}

// Soft attack (smoothstep, zero slope at both ends), exponential decay toward the voice's sustain,
// linear release over the last releaseMs. Exactly zero at the note's end. The shared synth's envelope.
float envelopeAt(const VoiceDef& v, float tSec, float durSec, float releaseSec) {
  if (tSec < 0.0f || tSec >= durSec) return 0.0f;
  const float aSec = v.attackMs / 1000.0f;
  float a = 1.0f;
  if (tSec < aSec) {
    a = tSec / aSec;
    a = a * a * (3.0f - 2.0f * a);
  }
  float d = 1.0f;
  if (tSec > aSec) {
    const float tau = v.tauMs / 1000.0f;
    d = v.sustain + (1.0f - v.sustain) * expf(-(tSec - aSec) / tau);
  }
  const float rem = durSec - tSec;
  const float r = rem < releaseSec ? rem / releaseSec : 1.0f;
  return a * d * r;
}

}  // namespace

int noteCount() { return kNoteCount; }

bool note(int index, NoteInfo* out) {
  if (out == nullptr || index < 0 || index >= kNoteCount) return false;
  const Note& n = kNotes[index];
  out->atMs = n.atMs;
  out->durMs = n.durMs;
  out->hz = n.hz;
  out->voice = voiceName(n.voice);
  return true;
}

int render(int16_t* out, int cap) {
  if (out == nullptr || cap <= 0) return 0;
  const int total = kSamples;
  const int n = cap < total ? cap : total;

  const float lpA = 1.0f - expf(-2.0f * kPi * kLowpassHz / (float)om::sound::kRate);
  const int fadeSamples = (int)((om::sound::kRate * (uint32_t)kTailFadeMs) / 1000u);
  const int fadeN = fadeSamples < n ? fadeSamples : n;
  float lp = 0.0f;
  int peak = 0;

  for (int i = 0; i < n; ++i) {
    const float tSec = (float)i / (float)om::sound::kRate;
    float sum = 0.0f;
    for (int k = 0; k < kNoteCount; ++k) {
      const Note& nn = kNotes[k];
      const float noteT = tSec - (float)nn.atMs / 1000.0f;
      const float noteDur = (float)nn.durMs / 1000.0f;
      if (noteT < 0.0f || noteT >= noteDur) continue;
      const VoiceDef& v = kVoices[(int)nn.voice];
      const float env = envelopeAt(v, noteT, noteDur, v.releaseMs / 1000.0f);
      if (env <= 0.0f) continue;
      const float level = (float)nn.level / 255.0f;
      float note = 0.0f;
      for (int p = 0; p < (int)v.parts; ++p) {
        const float f = (float)nn.hz * v.ratio[p];
        if (f <= 0.0f || f >= kAliasMaxHz) continue;
        float decay = 1.0f;
        if (p > 0) decay = expf(-noteT * v.upperDecay[p] / (v.tauMs / 1000.0f));
        note += v.amp[p] * decay * sinf(2.0f * kPi * f * noteT);
      }
      sum += note * env * level * v.gain;
    }
    lp += lpA * (sum - lp);
    float value = lp;
    if (fadeN > 0 && i >= n - fadeN) value *= (float)(n - 1 - i) / (float)fadeN;
    int s = (int)lroundf(value * kDesignScale * 32767.0f);
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    const int mag = s < 0 ? -s : s;
    if (mag > peak) peak = mag;
    out[i] = (int16_t)s;
  }

  // Belt and braces for the shared headroom promise: if a future edit pushes the peak over kPeakTarget,
  // scale the whole phrase down to it (the shared library's own cap rule for a loud sound).
  if (peak > om::sound::kPeakTarget) {
    const float factor = (float)om::sound::kPeakTarget / (float)peak;
    for (int i = 0; i < n; ++i) {
      int s = (int)lroundf((float)out[i] * factor);
      if (s > 32767) s = 32767;
      if (s < -32768) s = -32768;
      out[i] = (int16_t)s;
    }
  }
  return n;
}

}  // namespace welcome
}  // namespace om
