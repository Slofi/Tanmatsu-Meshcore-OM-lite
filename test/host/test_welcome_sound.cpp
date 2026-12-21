// SPDX-License-Identifier: MIT
// S551-G: host tests for the Tanmatsu-only welcome sound, "Space Dawn" (core/welcome_sound.cpp).
//
// Pins: the note list and order (E major rising to the bell), the length <= the shared path's
// kMaxSamples, determinism (two renders byte-identical), the shared peak headroom (<= kPeakTarget, no
// clipped sample), the loudness near the shared normal sounds' -11 dBFS Even out target (so it sits
// with them, not louder), zero/near-zero edges (no start or end click), the truncated-buffer tail fade,
// and deterministic render timing on the host (no allocation is exercised by a guarded buffer).
//
// Optional WAV hook: `test_welcome_sound --wav <path>` writes the SAME rendered samples as a 16 kHz,
// 16-bit mono WAV for listening (Filip's Desktop file).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "welcome_sound.h"
#include "sound_gain.h"

namespace {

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

void testNotesAndShape() {
  printf("test  note list, order, pitch and voice (the opening rising E-major line + landing bell)\n");
  CHECK_EQ(om::welcome::noteCount(), 7);
  CHECK(om::welcome::kTotalMs <= om::sound::kMaxMs);
  CHECK(om::welcome::kSamples <= om::sound::kMaxSamples);
  CHECK_EQ(om::welcome::kSamples, 19200);   // 1200 ms at 16 kHz

  struct Want {
    int atMs;
    int durMs;
    int hz;
    const char* voice;
  };
  const Want want[7] = {
      {0, 600, 330, "soft"},       {120, 160, 494, "kalimba"}, {240, 160, 659, "chime"},
      {360, 160, 831, "chime"},    {480, 200, 988, "chime"},   {650, 500, 1319, "bell"},
      {700, 450, 494, "soft"},
  };
  for (int i = 0; i < 7; ++i) {
    om::welcome::NoteInfo n;
    CHECK(om::welcome::note(i, &n));
    CHECK_EQ(n.atMs, want[i].atMs);
    CHECK_EQ(n.durMs, want[i].durMs);
    CHECK_EQ(n.hz, want[i].hz);
    CHECK(strcmp(n.voice, want[i].voice) == 0);
  }
  om::welcome::NoteInfo bad;
  CHECK(!om::welcome::note(-1, &bad));
  CHECK(!om::welcome::note(7, &bad));
  CHECK(!om::welcome::note(0, nullptr));
}

void testLengthDeterminismHeadroom() {
  printf("test  render: length <= kMaxSamples, deterministic, peak <= kPeakTarget, no clipping\n");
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
    const int mag = s < 0 ? -s : s;
    if (mag > peak) peak = mag;
    if (s <= -32768 || s >= 32767) ++clipped;
  }
  printf("      samples=%d peak=%d (kPeakTarget=%d)\n", n1, peak, om::sound::kPeakTarget);
  CHECK_EQ(clipped, 0);
  CHECK(peak > 0);
  CHECK(peak <= om::sound::kPeakTarget);
  CHECK(peak >= 12000);   // and not a whisper

  // Loudness measured exactly like the shared library's Even out rule (loudest 50 ms RMS): the shared
  // normal sounds land at 9235 (-11 dBFS). Space Dawn must sit with them, not louder.
  const int rms = tm::soundgain::loudestWindowRms(g_a, n1);
  printf("      loudest-50ms RMS=%d (-11 dBFS target=%d)\n", rms, tm::soundgain::kTargetLoudRms);
  CHECK(rms >= 8000);
  CHECK(rms <= tm::soundgain::kTargetLoudRms + 400);
}

void testEdgesAndTruncation() {
  printf("test  starts/ends at zero (no click); a short buffer is faded, never overrun\n");
  const int n = om::welcome::render(g_a, om::sound::kMaxSamples);
  CHECK(n == om::welcome::kSamples);
  const int first = g_a[0] < 0 ? -g_a[0] : g_a[0];
  const int last = g_a[n - 1] < 0 ? -g_a[n - 1] : g_a[n - 1];
  CHECK(first <= 2);
  CHECK(last <= 2);
  // DC offset is near zero (a low-passed sine phrase; no rectified bias).
  int64_t sum = 0;
  for (int i = 0; i < n; ++i) sum += g_a[i];
  const int mean = (int)(sum / n);
  CHECK(mean >= -200 && mean <= 200);

  // A caller with a shorter buffer gets cap samples, the last one faded to zero, and no write past cap.
  static int16_t small[om::welcome::kSamples];
  memset(small, 0x5A, sizeof(small));
  const int cap = 1000;
  const int got = om::welcome::render(small, cap);
  CHECK_EQ(got, cap);
  const int end = small[cap - 1] < 0 ? -small[cap - 1] : small[cap - 1];
  CHECK(end <= 2);
  CHECK_EQ(small[cap], (int16_t)0x5A5A);   // guard word untouched
  CHECK_EQ(om::welcome::render(nullptr, 100), 0);
  CHECK_EQ(om::welcome::render(small, 0), 0);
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
  testNotesAndShape();
  testLengthDeterminismHeadroom();
  testEdgesAndTruncation();

  if (argc >= 2) {
    if (argc != 3 || strcmp(argv[1], "--wav") != 0) {
      printf("usage: %s [--wav <path>]\n", argv[0]);
      return 2;
    }
    const int n = om::welcome::render(g_a, om::sound::kMaxSamples);
    if (n <= 0 || !writeWav(argv[2], g_a, n)) {
      printf("FAIL could not write WAV to %s\n", argv[2]);
      return 1;
    }
    printf("wrote %s (%d samples, 16 kHz 16-bit mono)\n", argv[2], n);
  }

  if (g_failures == 0) {
    printf("test_welcome_sound: %d checks, 0 failures\n", g_checks);
    return 0;
  }
  printf("test_welcome_sound: %d checks, %d FAILURES\n", g_checks, g_failures);
  return 1;
}
