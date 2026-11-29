// SPDX-License-Identifier: MIT
// S525 r6: the screen brightness rules (core/brightness.h): the step, the 10..100 clamp, the Enter cycle
// and the default/stored-value rule.
//
// What is pinned here is exactly what the Settings row and the start-up call run:
//   * a Left/Right or +/- step is 10, clamped at 10 and 100 — never 0 (a dark panel would look screen-off);
//   * Enter cycles +10 and wraps 100 -> 10;
//   * an ABSENT stored key means 100 % (today's fixed value);
//   * a PRESENT but out-of-range stored value is CLAMPED: 0 -> 10, 250 -> 100 (documented choice);
//   * the coalesced NVS write: N steps are ONE write, only after 2 s with no step.
//
// Build/run: sh test/host/run.sh (g++ -std=c++17 -Wall -Wextra -Werror).
#include <stdio.h>

#include "brightness.h"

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
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

// ---------------------------------------------------------------------------- 1. step + clamp
void test_step_and_clamp() {
  printf("test  brightness up/down = 10 %% steps, clamped 10..100 (never 0)\n");
  CHECK_EQ(tm::bright::kMin, 10);
  CHECK_EQ(tm::bright::kMax, 100);
  CHECK_EQ(tm::bright::kStep, 10);
  CHECK_EQ(tm::bright::kDefault, 100);

  CHECK_EQ(tm::bright::step(70, tm::bright::kStep), 80);
  CHECK_EQ(tm::bright::step(70, -tm::bright::kStep), 60);
  CHECK_EQ(tm::bright::step(90, tm::bright::kStep), 100);
  CHECK_EQ(tm::bright::step(100, tm::bright::kStep), 100);   // no wrap on a step: 100 up stays 100
  CHECK_EQ(tm::bright::step(20, -tm::bright::kStep), 10);
  CHECK_EQ(tm::bright::step(10, -tm::bright::kStep), 10);    // the floor is 10, never 0
  CHECK_EQ(tm::bright::step(0, tm::bright::kStep), 20);      // a corrupt 0 first clamps to 10, then +10
  CHECK_EQ(tm::bright::step(15, tm::bright::kStep), 25);     // a non-multiple stored value still steps

  // Clamp itself.
  CHECK_EQ(tm::bright::clamp(0), 10);
  CHECK_EQ(tm::bright::clamp(9), 10);
  CHECK_EQ(tm::bright::clamp(10), 10);
  CHECK_EQ(tm::bright::clamp(100), 100);
  CHECK_EQ(tm::bright::clamp(101), 100);
  CHECK_EQ(tm::bright::clamp(250), 100);
}

// ---------------------------------------------------------------------------- 2. the Enter cycle
void test_cycle() {
  printf("test  Enter cycles +10 and wraps 100 -> 10\n");
  CHECK_EQ(tm::bright::next(10), 20);
  CHECK_EQ(tm::bright::next(50), 60);
  CHECK_EQ(tm::bright::next(90), 100);
  CHECK_EQ(tm::bright::next(100), 10);   // the wrap
  CHECK_EQ(tm::bright::next(0), 10);     // a corrupt value lands on the low end, never on 0
  CHECK_EQ(tm::bright::next(250), 10);
}

// ---------------------------------------------------------------------------- 3. stored -> applied
void test_stored_value() {
  printf("test  absent key = 100 %%; a stored 0 / 250 is clamped (10 / 100)\n");
  // ARMED: an absent key (an older version's NVS) must keep today's 100 %, not go dark and not go to 10.
  CHECK_EQ(tm::bright::fromStored(false, 0), 100);
  CHECK_EQ(tm::bright::fromStored(false, 250), 100);

  // A present value is clamped into 10..100. These two lines are the documented choice for 0 and 250.
  CHECK_EQ(tm::bright::fromStored(true, 0), 10);    // want 10: a visible panel, never 0
  CHECK_EQ(tm::bright::fromStored(true, 250), 100); // want 100: the top of the range

  CHECK_EQ(tm::bright::fromStored(true, 10), 10);
  CHECK_EQ(tm::bright::fromStored(true, 50), 50);
  CHECK_EQ(tm::bright::fromStored(true, 100), 100);
  CHECK_EQ(tm::bright::fromStored(true, 5), 10);
  CHECK_EQ(tm::bright::fromStored(true, 255), 100);
}

// ---------------------------------------------------------------------------- 4. the PWM curve (S526 rB)
void test_pwm_curve() {
  printf("test  the ONE 10-entry PWM table: monotonic, ends at 100, 10/50/100 map to 10/16/100, never below the seen floor\n");
  // The user's ten steps, in order, with the BSP percents the panel really needs.
  CHECK_EQ(tm::bright::kPwmCount, 10);
  CHECK_EQ(tm::bright::kPwmTable[0], 10);
  CHECK_EQ(tm::bright::kPwmTable[1], 11);
  CHECK_EQ(tm::bright::kPwmTable[2], 13);
  CHECK_EQ(tm::bright::kPwmTable[3], 14);
  CHECK_EQ(tm::bright::kPwmTable[4], 16);
  CHECK_EQ(tm::bright::kPwmTable[5], 17);
  CHECK_EQ(tm::bright::kPwmTable[6], 19);
  CHECK_EQ(tm::bright::kPwmTable[7], 20);
  CHECK_EQ(tm::bright::kPwmTable[8], 25);
  CHECK_EQ(tm::bright::kPwmTable[9], 100);
  // ARMED: strictly rising, so no two user steps look the same on the glass; the top is full duty.
  for (int i = 1; i < tm::bright::kPwmCount; ++i)
    CHECK(tm::bright::kPwmTable[i] > tm::bright::kPwmTable[i - 1]);
  CHECK_EQ(tm::bright::kPwmTable[tm::bright::kPwmCount - 1], 100);

  // The mapping the Settings row and the panel call both run.
  CHECK_EQ(tm::bright::pwmPercent(10), 10);
  // S526 v98, ARMED vs v97's table (2 %): no step may go below the lowest PWM seen lit on the glass.
  for (int i = 0; i < tm::bright::kPwmCount; ++i) CHECK(tm::bright::kPwmTable[i] >= tm::bright::kPwmMinVisible);
  CHECK_EQ(tm::bright::pwmPercent(50), 16);
  CHECK_EQ(tm::bright::pwmPercent(100), 100);
  // A corrupt stored value still lands on a real table entry (never 0).
  CHECK_EQ(tm::bright::pwmPercent(0), 10);
  CHECK_EQ(tm::bright::pwmPercent(250), 100);
  // A value between steps takes the nearest entry.
  CHECK_EQ(tm::bright::pwmPercent(14), 10);
  CHECK_EQ(tm::bright::pwmPercent(16), 11);
}

// ---------------------------------------------------------------------------- 5. the coalesced write
void test_coalesced_save() {
  printf("test  N steps = ONE NVS write, only after 2 s with no step\n");
  tm::bright::Save s;
  CHECK(!s.pending);
  CHECK(!s.take(1000, nullptr));

  s.changed(80, 1000);
  s.changed(70, 1200);
  s.changed(60, 1400);
  CHECK(s.pending);
  CHECK(!s.due(3399));   // 1999 ms after the last step: still inside the window

  uint8_t out = 0;
  CHECK(s.due(3400));
  CHECK(s.take(3400, &out));
  CHECK_EQ(out, 60);     // the LAST value, not the first
  CHECK(!s.take(3400, &out));   // only once

  // A press at a clamp re-arms the window without scheduling a redundant write.
  s.changed(70, 5000);
  s.touch(6000);
  CHECK(!s.due(7999));
  CHECK(s.due(8000));
}

}  // namespace

int main() {
  test_step_and_clamp();
  test_cycle();
  test_stored_value();
  test_pwm_curve();
  test_coalesced_save();
  if (g_failures == 0) {
    printf("brightness: %d checks, 0 failures\n", g_checks);
    return 0;
  }
  printf("brightness: %d/%d checks FAILED\n", g_failures, g_checks);
  return 1;
}
