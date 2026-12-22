// SPDX-License-Identifier: MIT
// S553-B: the two Tanmatsu-only fixed phrases, "Power up" and "Power down".
// See welcome_sound.h for the note lists and the split.
//
// The renderer follows the shared library's shape (firmware/src/sound_synth.cpp): one pass over a fixed
// note table, band-limited partials with a linear attack, flat sustain and linear release, a gentle
// one-pole low-pass, then a short tail fade to exactly zero. Unlike the shared library's per-note bound
// each phrase has one fixed, levelled design scale: its loudest 50 ms window lands at ~7.4k RMS (0.8x
// the shared Even out target), and the peak is well below the shared kPeakTarget (28000). A final
// rescale keeps the headroom promise if a table changes.
#include "welcome_sound.h"

#include <math.h>

namespace om {
namespace welcome {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kLowpassHz = 6500.0f;   // gentle, the same as the shared synth
constexpr float kAliasMaxHz = 7000.0f;  // drop a partial above ~7 kHz (Nyquist is 8 kHz)
constexpr int kTailFadeMs = 3;          // final ramp to exactly zero (no click at the end)
// Both phrases are levelled to the same ~7.4k loudest-50 ms RMS (0.8x the shared Even out target);
// the values are tuned from the host render (test/host/test_welcome_sound.cpp). Power down is levelled
// independently, so one table change cannot make one phrase louder than the other.
constexpr float kPowerUpScale = 0.2998f;
constexpr float kPowerDownScale = 0.2993f;

enum class Voice : uint8_t { Beep = 0, Count };

struct VoiceDef {
  float attackMs;    // linear ramp from 0
  float releaseMs;   // linear ramp to 0 at the note's end
  uint8_t parts;
  float ratio[3];
  float amp[3];
};

// Beep: a plain device beep, NOT musical. A square-ish odd-harmonic stack: sine fundamental + 1/3 of
// the 3rd + 1/5 of the 5th (band-limited; anything above kAliasMaxHz is dropped). 3 ms linear attack,
// flat sustain, 6 ms linear release. No decay ring, no bell, no pad, no reverb, no vibrato.
constexpr VoiceDef kVoices[(int)Voice::Count] = {
    // attack, release, parts, ratios, amps
    {3.0f, 6.0f, 3, {1.0f, 3.0f, 5.0f}, {1.0f, 1.0f / 3.0f, 1.0f / 5.0f}},
};

struct Note {
  uint16_t atMs;
  uint16_t durMs;
  uint16_t hz;
  Voice voice;
};

// Power up (the welcome): three short rising beeps, a fifth then a fourth.
constexpr Note kPowerUpNotes[] = {
    {0, 60, 660, Voice::Beep},
    {100, 60, 990, Voice::Beep},
    {200, 120, 1320, Voice::Beep},
};
constexpr int kPowerUpNoteCount = (int)(sizeof(kPowerUpNotes) / sizeof(kPowerUpNotes[0]));

// Power down: the exact mirror of Power up, falling; the last beep is a bit longer so it reads as "off".
constexpr Note kPowerDownNotes[] = {
    {0, 60, 1320, Voice::Beep},
    {100, 60, 990, Voice::Beep},
    {200, 160, 660, Voice::Beep},
};
constexpr int kPowerDownNoteCount = (int)(sizeof(kPowerDownNotes) / sizeof(kPowerDownNotes[0]));

const char* voiceName(Voice v) {
  switch (v) {
    case Voice::Beep: return "beep";
    default: return "";
  }
}

// Linear attack over attackMs, flat sustain, linear release over releaseMs. Exactly zero at the
// note's start and end.
float envelopeAt(const VoiceDef& v, float tSec, float durSec) {
  if (tSec < 0.0f || tSec >= durSec) return 0.0f;
  const float aSec = v.attackMs / 1000.0f;
  const float rSec = v.releaseMs / 1000.0f;
  float a = 1.0f;
  if (tSec < aSec) a = tSec / aSec;
  const float rem = durSec - tSec;
  float r = 1.0f;
  if (rem < rSec) r = rem / rSec;
  return a < r ? a : r;
}

// The shared one-pass renderer for both phrases. notes[] is fixed, totalMs is the phrase's length,
// designScale is that phrase's levelled scale. Deterministic and allocation-free.
int renderPhrase(const Note* notes, int count, int totalMs, float designScale, int16_t* out, int cap) {
  if (out == nullptr || cap <= 0) return 0;
  const int total = (int)((om::sound::kRate * (uint32_t)totalMs) / 1000u);
  const int n = cap < total ? cap : total;

  const float lpA = 1.0f - expf(-2.0f * kPi * kLowpassHz / (float)om::sound::kRate);
  const int fadeSamples = (int)((om::sound::kRate * (uint32_t)kTailFadeMs) / 1000u);
  const int fadeN = fadeSamples < n ? fadeSamples : n;
  float lp = 0.0f;
  int peak = 0;

  for (int i = 0; i < n; ++i) {
    const float tSec = (float)i / (float)om::sound::kRate;
    float sum = 0.0f;
    for (int k = 0; k < count; ++k) {
      const Note& nn = notes[k];
      const float noteT = tSec - (float)nn.atMs / 1000.0f;
      const float noteDur = (float)nn.durMs / 1000.0f;
      if (noteT < 0.0f || noteT >= noteDur) continue;
      const VoiceDef& v = kVoices[(int)nn.voice];
      const float env = envelopeAt(v, noteT, noteDur);
      if (env <= 0.0f) continue;
      float note = 0.0f;
      for (int p = 0; p < (int)v.parts; ++p) {
        const float f = (float)nn.hz * v.ratio[p];
        if (f <= 0.0f || f >= kAliasMaxHz) continue;
        note += v.amp[p] * sinf(2.0f * kPi * f * noteT);
      }
      sum += note * env;
    }
    lp += lpA * (sum - lp);
    float value = lp;
    if (fadeN > 0 && i >= n - fadeN) value *= (float)(n - 1 - i) / (float)fadeN;
    int s = (int)lroundf(value * designScale * 32767.0f);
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

bool noteInfoOf(const Note* notes, int count, int index, NoteInfo* out) {
  if (out == nullptr || index < 0 || index >= count) return false;
  const Note& n = notes[index];
  out->atMs = n.atMs;
  out->durMs = n.durMs;
  out->hz = n.hz;
  out->voice = voiceName(n.voice);
  return true;
}

}  // namespace

int noteCount() { return kPowerUpNoteCount; }

bool note(int index, NoteInfo* out) { return noteInfoOf(kPowerUpNotes, kPowerUpNoteCount, index, out); }

int render(int16_t* out, int cap) {
  return renderPhrase(kPowerUpNotes, kPowerUpNoteCount, kTotalMs, kPowerUpScale, out, cap);
}

int duskNoteCount() { return kPowerDownNoteCount; }

bool duskNote(int index, NoteInfo* out) { return noteInfoOf(kPowerDownNotes, kPowerDownNoteCount, index, out); }

int renderDusk(int16_t* out, int cap) {
  return renderPhrase(kPowerDownNotes, kPowerDownNoteCount, kDuskTotalMs, kPowerDownScale, out, cap);
}

}  // namespace welcome
}  // namespace om
