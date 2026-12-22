// SPDX-License-Identifier: MIT
// S553-B: host tests for the two Tanmatsu-only fixed phrases in core/welcome_sound.cpp:
// "Power up" (welcome) and "Power down" (the goodbye).
//
// Pins for BOTH phrases: the note list and order (Power up: 660, 990, 1320 Hz; Power down: the exact
// mirror, 1320, 990, 660 Hz, the last beep longer so it reads as "off"), the 360/400 ms lengths and
// sample counts, determinism (two renders byte-identical), the shared peak headroom (<= kPeakTarget,
// no clipped sample), the lower loudness target (0.8x the shared Even out loudest-50 ms RMS target,
// ~7.4k instead of ~9.2k), zero/near-zero edges (no start or end click), silence between the beeps
// (60..100 ms and 160..200 ms) and in the silent tail, the truncated-buffer tail fade, bad-argument
// handling, and a beep-like spectrum (Goertzel: the 3rd harmonic at 3x the first note is present).
//
// ARMED: testPowerDownIsMirrorArmed fails if the shut-down phrase is not the mirror (e.g. rising
// 660, 990, 1320 instead of falling 1320, 990, 660): its note-list mirror check and its rendered
// first-beep/last-beep Goertzel directions both fail.
//
// Optional WAV hooks: `test_welcome_sound --wav <path>` writes Power up and
// `--wav-dusk <path>` writes Power down, 16 kHz, 16-bit mono, from the same renderer.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "welcome_sound.h"
#include "sound_gain.h"

namespace {

constexpr double kPiD = 3.14159265358979323846;

// 0.8x the shared Even out target: 9235 * 0.8 = 7388. A square-ish beep sounds louder than a sine at
// the same RMS, so both phrases sit at this lower target.
constexpr int kBeepTargetRms = (tm::soundgain::kTargetLoudRms * 8) / 10;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = (long)(got), w_ = (long)(want);                                  \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, #got, \
             #want, g_, w_);                                                         \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

static int16_t g_a[om::sound::kMaxSamples];
static int16_t g_b[om::sound::kMaxSamples];

int absi(int v) { return v < 0 ? -v : v; }

// Goertzel: power of one frequency bin in x[n], proportional to (amplitude * n)^2 after the window.
double goertzelPower(const int16_t* x, int n, double freq) {
  const double w = 2.0 * kPiD * freq / (double)om::sound::kRate;
  const double c = 2.0 * cos(w);
  double s1 = 0.0;
  double s2 = 0.0;
  for (int i = 0; i < n; ++i) {
    const double s0 = (double)x[i] + c * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  return s1 * s1 + s2 * s2 - c * s1 * s2;
}

int peakIn(const int16_t* x, int from, int to) {
  int peak = 0;
  for (int i = from; i < to; ++i) {
    const int v = absi(x[i]);
    if (v > peak) peak = v;
  }
  return peak;
}

void checkGapsAndTail(const int16_t* x, int n) {
  // 60..100 ms and 160..200 ms are the gaps between the three beeps; the last 40 ms is the silent tail.
  const int ms = om::sound::kRate / 1000;
  const int gap1 = peakIn(x, 60 * ms, 100 * ms);
  const int gap2 = peakIn(x, 160 * ms, 200 * ms);
  const int tail = peakIn(x, n - 40 * ms, n);
  printf("      gap 60-100ms peak=%d, gap 160-200ms peak=%d, tail peak=%d\n", gap1, gap2, tail);
  CHECK(gap1 <= 32);
  CHECK(gap2 <= 32);
  CHECK(tail <= 32);
  // Each beep is really there (so the gaps are meaningful).
  CHECK(peakIn(x, 0, 60 * ms) >= 4000);
  CHECK(peakIn(x, 100 * ms, 160 * ms) >= 4000);
  CHECK(peakIn(x, 200 * ms, 200 * ms + 50 * ms) >= 4000);
}

void testPowerUpNotesAndShape() {
  printf("test  Power up: note list, order, pitch and voice (three rising beeps, 660, 990, 1320 Hz)\n");
  CHECK_EQ(om::welcome::noteCount(), 3);
  CHECK_EQ(om::welcome::kTotalMs, 360);
  CHECK(om::welcome::kTotalMs <= om::sound::kMaxMs);
  CHECK(om::welcome::kSamples <= om::sound::kMaxSamples);
  CHECK_EQ(om::welcome::kSamples, 5760);   // 360 ms at 16 kHz

  struct Want {
    int atMs;
    int durMs;
    int hz;
    const char* voice;
  };
  const Want want[3] = {
      {0, 60, 660, "beep"},
      {100, 60, 990, "beep"},
      {200, 120, 1320, "beep"},
  };
  for (int i = 0; i < 3; ++i) {
    om::welcome::NoteInfo n;
    CHECK(om::welcome::note(i, &n));
    CHECK_EQ(n.atMs, want[i].atMs);
    CHECK_EQ(n.durMs, want[i].durMs);
    CHECK_EQ(n.hz, want[i].hz);
    CHECK(strcmp(n.voice, want[i].voice) == 0);
  }
  om::welcome::NoteInfo bad;
  CHECK(!om::welcome::note(-1, &bad));
  CHECK(!om::welcome::note(3, &bad));
  CHECK(!om::welcome::note(0, nullptr));
}

void testPowerUpRender() {
  printf("test  Power up render: length, determinism, peak <= kPeakTarget, RMS target\n");
  memset(g_a, 0, sizeof(g_a));
  memset(g_b, 0, sizeof(g_b));
  const int n1 = om::welcome::render(g_a, om::sound::kMaxSamples);
  const int n2 = om::welcome::render(g_b, om::sound::kMaxSamples);
  CHECK_EQ(n1, om::welcome::kSamples);
  CHECK_EQ(n2, n1);
  CHECK(n1 <= om::sound::kMaxSamples);
  CHECK(memcmp(g_a, g_b, (size_t)n1 * sizeof(int16_t)) == 0);

  int peak = 0;
  int clipped = 0;
  for (int i = 0; i < n1; ++i) {
    const int s = g_a[i];
    const int mag = absi(s);
    if (mag > peak) peak = mag;
    if (s <= -32768 || s >= 32767) ++clipped;
  }
  const int rms = tm::soundgain::loudestWindowRms(g_a, n1);
  printf("      samples=%d peak=%d (kPeakTarget=%d) loudest-50ms RMS=%d (target=%d)\n", n1, peak,
         om::sound::kPeakTarget, rms, kBeepTargetRms);
  CHECK_EQ(clipped, 0);
  CHECK(peak > 0);
  CHECK(peak <= om::sound::kPeakTarget);
  CHECK(peak <= 16000);   // well under kPeakTarget: a square-ish beep is loud without a high peak
  CHECK(rms >= kBeepTargetRms - 200);
  CHECK(rms <= kBeepTargetRms + 200);
}

void testPowerUpEdgesTruncationAndGaps() {
  printf("test  Power up starts/ends at zero; gaps silent; a short buffer is faded, never overrun\n");
  const int n = om::welcome::render(g_a, om::sound::kMaxSamples);
  CHECK(n == om::welcome::kSamples);
  CHECK(absi(g_a[0]) <= 2);
  CHECK(absi(g_a[n - 1]) <= 2);
  int64_t sum = 0;
  for (int i = 0; i < n; ++i) sum += g_a[i];
  const int mean = (int)(sum / n);
  CHECK(mean >= -200 && mean <= 200);
  checkGapsAndTail(g_a, n);

  // A caller with a shorter buffer gets cap samples, the last 3 ms faded to zero, and no write past cap.
  // cap = 2000 samples (125 ms) cuts inside the second beep, so the tail fade really acts on signal.
  static int16_t small[om::welcome::kDuskSamples];
  memset(small, 0x5A, sizeof(small));
  const int cap = 2000;
  const int got = om::welcome::render(small, cap);
  CHECK_EQ(got, cap);
  CHECK(absi(small[cap - 1]) <= 2);
  const int fadeSamples = (int)((om::sound::kRate * 3u) / 1000u);
  CHECK(fadeSamples > 0 && fadeSamples < cap);
  CHECK(absi(small[cap - fadeSamples - 1]) > 100);   // there was signal right before the fade
  CHECK_EQ(small[cap], (int16_t)0x5A5A);             // guard word untouched
  CHECK_EQ(om::welcome::render(nullptr, 100), 0);
  CHECK_EQ(om::welcome::render(small, 0), 0);
}

void testPowerUpSpectrum() {
  printf("test  Power up spectrum: beep-like (Goertzel at the 3rd harmonic = 3x the first note's Hz)\n");
  const int n = om::welcome::render(g_a, om::sound::kMaxSamples);
  CHECK_EQ(n, om::welcome::kSamples);
  // The first beep's steady sustain: 5..50 ms (sample 80, 720 samples = 45 ms), clear of attack/release.
  const double p1 = goertzelPower(g_a + 80, 720, 660.0);
  const double p3 = goertzelPower(g_a + 80, 720, 1980.0);
  const double p5 = goertzelPower(g_a + 80, 720, 3300.0);
  const double r3 = p3 / p1;
  const double r5 = p5 / p1;
  printf("      power 660=%.0f, 3rd 1980=%.0f (ratio %.4f), 5th 3300=%.0f (ratio %.4f)\n", p1, p3, r3,
         p5, r5);
  CHECK(p1 > 0.0);
  CHECK(r3 >= 0.05 && r3 <= 0.25);   // 1/3 amplitude harmonic is present (not a pure sine, not dominant)
  CHECK(r5 >= 0.01 && r5 <= 0.15);   // 1/5 amplitude harmonic is present too
}

void testPowerDownNotesAndShape() {
  printf("test  Power down: note list, order, pitch and voice (mirror: 1320, 990, 660 Hz)\n");
  CHECK_EQ(om::welcome::duskNoteCount(), 3);
  CHECK_EQ(om::welcome::kDuskTotalMs, 400);
  CHECK(om::welcome::kDuskTotalMs <= om::sound::kMaxMs);
  CHECK(om::welcome::kDuskSamples <= om::sound::kMaxSamples);
  CHECK_EQ(om::welcome::kDuskSamples, 6400);   // 400 ms at 16 kHz

  struct Want {
    int atMs;
    int durMs;
    int hz;
    const char* voice;
  };
  const Want want[3] = {
      {0, 60, 1320, "beep"},
      {100, 60, 990, "beep"},
      {200, 160, 660, "beep"},
  };
  for (int i = 0; i < 3; ++i) {
    om::welcome::NoteInfo n;
    CHECK(om::welcome::duskNote(i, &n));
    CHECK_EQ(n.atMs, want[i].atMs);
    CHECK_EQ(n.durMs, want[i].durMs);
    CHECK_EQ(n.hz, want[i].hz);
    CHECK(strcmp(n.voice, want[i].voice) == 0);
  }
  om::welcome::NoteInfo bad;
  CHECK(!om::welcome::duskNote(-1, &bad));
  CHECK(!om::welcome::duskNote(3, &bad));
  CHECK(!om::welcome::duskNote(0, nullptr));
}

void testPowerDownRender() {
  printf("test  Power down render: length, determinism, peak, RMS target, same loudness as Power up\n");
  memset(g_a, 0, sizeof(g_a));
  memset(g_b, 0, sizeof(g_b));
  const int n1 = om::welcome::renderDusk(g_a, om::sound::kMaxSamples);
  const int n2 = om::welcome::renderDusk(g_b, om::sound::kMaxSamples);
  CHECK_EQ(n1, om::welcome::kDuskSamples);
  CHECK_EQ(n2, n1);
  CHECK(n1 <= om::sound::kMaxSamples);
  CHECK(memcmp(g_a, g_b, (size_t)n1 * sizeof(int16_t)) == 0);

  int peak = 0;
  int clipped = 0;
  for (int i = 0; i < n1; ++i) {
    const int s = g_a[i];
    const int mag = absi(s);
    if (mag > peak) peak = mag;
    if (s <= -32768 || s >= 32767) ++clipped;
  }
  const int rms = tm::soundgain::loudestWindowRms(g_a, n1);
  printf("      samples=%d peak=%d (kPeakTarget=%d) loudest-50ms RMS=%d (target=%d)\n", n1, peak,
         om::sound::kPeakTarget, rms, kBeepTargetRms);
  CHECK_EQ(clipped, 0);
  CHECK(peak > 0);
  CHECK(peak <= om::sound::kPeakTarget);
  CHECK(peak <= 16000);
  CHECK(rms >= kBeepTargetRms - 200);
  CHECK(rms <= kBeepTargetRms + 200);

  const int upN = om::welcome::render(g_b, om::sound::kMaxSamples);
  const int upRms = tm::soundgain::loudestWindowRms(g_b, upN);
  const int diff = absi(rms - upRms);
  printf("      Power down RMS=%d, Power up RMS=%d (diff=%d)\n", rms, upRms, diff);
  CHECK(diff <= 100);   // one phrase is not louder than the other
}

void testPowerDownEdgesTruncationAndGaps() {
  printf("test  Power down starts/ends at zero; gaps silent; a short buffer is faded, never overrun\n");
  const int n = om::welcome::renderDusk(g_a, om::sound::kMaxSamples);
  CHECK(n == om::welcome::kDuskSamples);
  CHECK(absi(g_a[0]) <= 2);
  CHECK(absi(g_a[n - 1]) <= 2);
  int64_t sum = 0;
  for (int i = 0; i < n; ++i) sum += g_a[i];
  const int mean = (int)(sum / n);
  CHECK(mean >= -200 && mean <= 200);
  checkGapsAndTail(g_a, n);

  static int16_t small[om::welcome::kDuskSamples];
  memset(small, 0x5A, sizeof(small));
  const int cap = 2000;
  const int got = om::welcome::renderDusk(small, cap);
  CHECK_EQ(got, cap);
  CHECK(absi(small[cap - 1]) <= 2);
  const int fadeSamples = (int)((om::sound::kRate * 3u) / 1000u);
  CHECK(fadeSamples > 0 && fadeSamples < cap);
  CHECK(absi(small[cap - fadeSamples - 1]) > 100);
  CHECK_EQ(small[cap], (int16_t)0x5A5A);
  CHECK_EQ(om::welcome::renderDusk(nullptr, 100), 0);
  CHECK_EQ(om::welcome::renderDusk(small, 0), 0);
}

void testPowerDownSpectrum() {
  printf("test  Power down spectrum: beep-like (Goertzel at the 3rd harmonic = 3x the first note's Hz)\n");
  const int n = om::welcome::renderDusk(g_a, om::sound::kMaxSamples);
  CHECK_EQ(n, om::welcome::kDuskSamples);
  // The first beep (1320 Hz) steady sustain: 5..50 ms.
  const double p1 = goertzelPower(g_a + 80, 720, 1320.0);
  const double p3 = goertzelPower(g_a + 80, 720, 3960.0);
  const double p5 = goertzelPower(g_a + 80, 720, 6600.0);
  const double r3 = p3 / p1;
  const double r5 = p5 / p1;
  printf("      power 1320=%.0f, 3rd 3960=%.0f (ratio %.4f), 5th 6600=%.0f (ratio %.4f)\n", p1, p3,
         r3, p5, r5);
  CHECK(p1 > 0.0);
  CHECK(r3 >= 0.03 && r3 <= 0.25);
  CHECK(r5 >= 0.005 && r5 <= 0.15);
}

// ---- ARMED: the shut-down phrase must be the exact mirror of the start-up phrase ---------------------
// Break kPowerDownNotes to rise (660, 990, 1320) or swap the phases and this test fails: the note list
// check and the rendered first/last beep Goertzel directions both catch it.
void testPowerDownIsMirrorArmed() {
  printf("test  ARMED: Power down is the exact mirror of Power up (falling, last beep longer)\n");
  CHECK_EQ(om::welcome::noteCount(), 3);
  CHECK_EQ(om::welcome::duskNoteCount(), 3);
  const int upHz[3] = {660, 990, 1320};
  const int upAt[3] = {0, 100, 200};
  for (int i = 0; i < 3; ++i) {
    om::welcome::NoteInfo u;
    om::welcome::NoteInfo d;
    CHECK(om::welcome::note(i, &u));
    CHECK(om::welcome::duskNote(i, &d));
    CHECK_EQ(u.atMs, upAt[i]);
    CHECK_EQ(u.hz, upHz[i]);
    CHECK_EQ(d.atMs, upAt[i]);
    CHECK_EQ(d.hz, upHz[2 - i]);   // 1320, 990, 660: the mirror
    CHECK(strcmp(u.voice, "beep") == 0);
    CHECK(strcmp(d.voice, "beep") == 0);
  }
  om::welcome::NoteInfo uLast;
  om::welcome::NoteInfo dLast;
  CHECK(om::welcome::note(2, &uLast));
  CHECK(om::welcome::duskNote(2, &dLast));
  CHECK_EQ(uLast.durMs, 120);
  CHECK_EQ(dLast.durMs, 160);   // the last beep is a bit longer so it reads as "off"
  CHECK(dLast.durMs > uLast.durMs);

  // Rendered direction: Power down's first beep is 1320 Hz and its last beep is 660 Hz; Power up is
  // the other way round. A rising shutdown phrase fails both directions.
  const int dn = om::welcome::renderDusk(g_a, om::sound::kMaxSamples);
  CHECK_EQ(dn, om::welcome::kDuskSamples);
  const double dnFirst1320 = goertzelPower(g_a + 80, 720, 1320.0);
  const double dnFirst660 = goertzelPower(g_a + 80, 720, 660.0);
  CHECK(dnFirst1320 > dnFirst660 * 100.0);
  const double dnLast660 = goertzelPower(g_a + 3328, 1200, 660.0);   // 208..283 ms, inside the last beep
  const double dnLast1320 = goertzelPower(g_a + 3328, 1200, 1320.0);
  CHECK(dnLast660 > dnLast1320 * 100.0);

  const int upn = om::welcome::render(g_b, om::sound::kMaxSamples);
  CHECK_EQ(upn, om::welcome::kSamples);
  const double upFirst660 = goertzelPower(g_b + 80, 720, 660.0);
  const double upFirst1320 = goertzelPower(g_b + 80, 720, 1320.0);
  CHECK(upFirst660 > upFirst1320 * 100.0);
  const double upLast1320 = goertzelPower(g_b + 3328, 1200, 1320.0);
  const double upLast660 = goertzelPower(g_b + 3328, 1200, 660.0);
  CHECK(upLast1320 > upLast660 * 100.0);
}

bool writeWav(const char* path, const int16_t* samples, int n) {
  FILE* f = fopen(path, "wb");
  if (f == nullptr) return false;
  const uint32_t dataBytes = (uint32_t)n * 2u;
  const uint32_t rate = om::sound::kRate;
  uint8_t h[44] = {0};
  memcpy(h + 0, "RIFF", 4);
  const uint32_t riff = 36u + dataBytes;
  h[4] = (uint8_t)(riff & 0xFF);
  h[5] = (uint8_t)((riff >> 8) & 0xFF);
  h[6] = (uint8_t)((riff >> 16) & 0xFF);
  h[7] = (uint8_t)((riff >> 24) & 0xFF);
  memcpy(h + 8, "WAVEfmt ", 8);
  h[16] = 16;   // PCM fmt chunk size
  h[20] = 1;    // PCM
  h[22] = 1;    // mono
  h[24] = (uint8_t)(rate & 0xFF);
  h[25] = (uint8_t)((rate >> 8) & 0xFF);
  h[26] = (uint8_t)((rate >> 16) & 0xFF);
  h[27] = (uint8_t)((rate >> 24) & 0xFF);
  const uint32_t byteRate = rate * 2u;
  h[28] = (uint8_t)(byteRate & 0xFF);
  h[29] = (uint8_t)((byteRate >> 8) & 0xFF);
  h[30] = (uint8_t)((byteRate >> 16) & 0xFF);
  h[31] = (uint8_t)((byteRate >> 24) & 0xFF);
  h[32] = 2;    // block align
  h[34] = 16;   // bits per sample
  memcpy(h + 36, "data", 4);
  h[40] = (uint8_t)(dataBytes & 0xFF);
  h[41] = (uint8_t)((dataBytes >> 8) & 0xFF);
  h[42] = (uint8_t)((dataBytes >> 16) & 0xFF);
  h[43] = (uint8_t)((dataBytes >> 24) & 0xFF);
  const bool ok = fwrite(h, 1, sizeof(h), f) == sizeof(h) &&
                  fwrite(samples, sizeof(int16_t), (size_t)n, f) == (size_t)n;
  fclose(f);
  return ok;
}

}  // namespace

int main(int argc, char** argv) {
  testPowerUpNotesAndShape();
  testPowerUpRender();
  testPowerUpEdgesTruncationAndGaps();
  testPowerUpSpectrum();
  testPowerDownNotesAndShape();
  testPowerDownRender();
  testPowerDownEdgesTruncationAndGaps();
  testPowerDownSpectrum();
  testPowerDownIsMirrorArmed();

  const char* wavUp = nullptr;
  const char* wavDown = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
      wavUp = argv[++i];
    } else if (strcmp(argv[i], "--wav-dusk") == 0 && i + 1 < argc) {
      wavDown = argv[++i];
    } else {
      printf("usage: %s [--wav <path>] [--wav-dusk <path>]\n", argv[0]);
      return 2;
    }
  }
  if (wavUp != nullptr) {
    const int n = om::welcome::render(g_a, om::sound::kMaxSamples);
    if (n <= 0 || !writeWav(wavUp, g_a, n)) {
      printf("FAIL could not write WAV to %s\n", wavUp);
      return 1;
    }
    printf("wrote %s (%d samples, 16 kHz 16-bit mono)\n", wavUp, n);
  }
  if (wavDown != nullptr) {
    const int n = om::welcome::renderDusk(g_a, om::sound::kMaxSamples);
    if (n <= 0 || !writeWav(wavDown, g_a, n)) {
      printf("FAIL could not write WAV to %s\n", wavDown);
      return 1;
    }
    printf("wrote %s (%d samples, 16 kHz 16-bit mono)\n", wavDown, n);
  }

  if (g_failures == 0) {
    printf("test_welcome_sound: %d checks, 0 failures\n", g_checks);
    return 0;
  }
  printf("test_welcome_sound: %d checks, %d FAILURES\n", g_checks, g_failures);
  return 1;
}
