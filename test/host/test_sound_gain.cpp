// SPDX-License-Identifier: MIT
// S528 round D host tests: the "Even out volumes" gain over the REAL renderSound() output.
//
// Pins the ticket's five rules on every current library sound:
//   * only lift (gain >= 1.0) and never more than +8 dB;
//   * the applied peak never exceeds om::sound::kPeakTarget (28000);
//   * Battery Low (94) and Soft Tick (56) stay byte-identical;
//   * "Even out volumes" Off is byte-identical to renderSound() for every id;
// plus synthetic cases that force the +8 dB clamp and the peak cap, where they are easiest to see.
#include <stdio.h>
#include <string.h>

#include "sound_gain.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,      \
             #got, #want, g_, w_);                                                    \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

int absPeak(const int16_t* p, int n) {
  int peak = 0;
  for (int i = 0; i < n; ++i) {
    const int v = p[i] < 0 ? -(int)p[i] : (int)p[i];
    if (v > peak) peak = v;
  }
  return peak;
}

void test_real_library() {
  printf("test  every rendered library sound: lift only, <= +8 dB, peak <= 28000, Off/exempt exact\n");
  int16_t buf[om::sound::kMaxSamples];
  int16_t work[om::sound::kMaxSamples];
  int     cappedOrMax = 0;

  for (int i = 0; i < om::sound::libraryCount(); ++i) {
    const uint8_t id = om::sound::libraryId(i);
    om::sound::RenderInfo info{};
    const int n = om::sound::renderSound(id, buf, om::sound::kMaxSamples, &info);
    CHECK(n > 0);
    CHECK(info.peak <= om::sound::kPeakTarget);

    // Off: the exact old samples, for every sound.
    memcpy(work, buf, (size_t)n * sizeof(int16_t));
    const uint32_t offGain = tm::soundgain::gainQ15ForSound(id, work, n, info.peak, false);
    CHECK_EQ(offGain, tm::soundgain::kGainOneQ15);
    tm::soundgain::applyGain(work, n, offGain);
    CHECK(memcmp(work, buf, (size_t)n * sizeof(int16_t)) == 0);

    // On: the rules.
    const uint32_t gain = tm::soundgain::gainQ15ForSound(id, buf, n, info.peak, true);
    CHECK(gain >= tm::soundgain::kGainOneQ15);
    CHECK(gain <= tm::soundgain::kMaxGainQ15);

    memcpy(work, buf, (size_t)n * sizeof(int16_t));
    tm::soundgain::applyGain(work, n, gain);
    CHECK(absPeak(work, n) <= om::sound::kPeakTarget);
    CHECK(absPeak(work, n) >= absPeak(buf, n));   // never a cut

    const int before = tm::soundgain::loudestWindowRms(buf, n);
    const int after  = tm::soundgain::loudestWindowRms(work, n);
    CHECK(after >= before);

    // No gain can exceed the +8 dB ceiling; the cap cases are counted for the report.
    if (gain == tm::soundgain::kMaxGainQ15) ++cappedOrMax;
    const uint32_t peakCap =
        info.peak > 0
            ? (uint32_t)(((int64_t)om::sound::kPeakTarget * tm::soundgain::kGainOneQ15) / info.peak)
            : tm::soundgain::kMaxGainQ15;
    if (gain == peakCap && gain < tm::soundgain::kMaxGainQ15) ++cappedOrMax;

    // The two deliberate exceptions are never touched, even with the switch On.
    if (tm::soundgain::evenOutExempt(id)) {
      CHECK_EQ(gain, tm::soundgain::kGainOneQ15);
      CHECK(memcmp(work, buf, (size_t)n * sizeof(int16_t)) == 0);
    }
  }
  printf("     %d library sounds; %d hit +8 dB or the peak cap\n", om::sound::libraryCount(),
         cappedOrMax);
  CHECK(om::sound::libraryCount() > 0);
}

// Synthetic: a quiet signal must stop at exactly +8 dB (kMaxGainQ15), never above.
void test_max_gain_clamp() {
  printf("test  a very quiet buffer stops at the +8 dB ceiling\n");
  int16_t buf[1600];
  for (int i = 0; i < 1600; ++i) buf[i] = (i & 1) ? -100 : 100;
  const uint32_t gain = tm::soundgain::gainQ15ForSamples(buf, 1600, 100);
  CHECK_EQ(gain, tm::soundgain::kMaxGainQ15);
  tm::soundgain::applyGain(buf, 1600, gain);
  CHECK(absPeak(buf, 1600) <= om::sound::kPeakTarget);
  CHECK(absPeak(buf, 1600) > 100);
}

// Synthetic: one loud sample leaves far less headroom than +8 dB; the peak cap must win and land
// exactly at kPeakTarget without crossing it.
void test_peak_cap() {
  printf("test  a near-full-scale peak is capped at kPeakTarget, not at +8 dB\n");
  int16_t buf[1600];
  memset(buf, 0, sizeof(buf));
  buf[400] = 14000;
  buf[1200] = -14000;
  const uint32_t gain = tm::soundgain::gainQ15ForSamples(buf, 1600, 14000);
  const uint32_t peakCap =
      (uint32_t)(((int64_t)om::sound::kPeakTarget * tm::soundgain::kGainOneQ15) / 14000);
  CHECK(peakCap < tm::soundgain::kMaxGainQ15);
  CHECK_EQ(gain, peakCap);
  tm::soundgain::applyGain(buf, 1600, gain);
  CHECK_EQ(absPeak(buf, 1600), om::sound::kPeakTarget);   // exactly the cap, never over
}

// Synthetic: a sound already at/above the target is not touched.
void test_no_cut() {
  printf("test  a loud buffer is unity (no attenuation)\n");
  int16_t buf[1600];
  for (int i = 0; i < 1600; ++i) buf[i] = (i & 1) ? -20000 : 20000;
  const uint32_t gain = tm::soundgain::gainQ15ForSamples(buf, 1600, 20000);
  CHECK_EQ(gain, tm::soundgain::kGainOneQ15);
  int16_t copy[1600];
  memcpy(copy, buf, sizeof(copy));
  tm::soundgain::applyGain(copy, 1600, gain);
  CHECK(memcmp(copy, buf, sizeof(copy)) == 0);
}

void test_constants() {
  CHECK_EQ(tm::soundgain::kWindowSamples, 800);   // 50 ms at 16 kHz
  CHECK_EQ(tm::soundgain::kWindowStep, 80);
  CHECK_EQ(tm::soundgain::kTargetLoudRms, 9235);
  CHECK_EQ(tm::soundgain::kGainOneQ15, 32768);
  CHECK(tm::soundgain::kMaxGainQ15 <= 82309);    // never above +8 dB
  CHECK(tm::soundgain::evenOutExempt(56));
  CHECK(tm::soundgain::evenOutExempt(94));
  CHECK(!tm::soundgain::evenOutExempt(69));
}

}  // namespace

int main() {
  test_constants();
  test_real_library();
  test_max_gain_clamp();
  test_peak_cap();
  test_no_cut();

  printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
