// SPDX-License-Identifier: MIT
// S552 M3b: cooperative stop for the OM Lite worker tasks (the radio task and the node persist task).
//
// A worker is never deleted from outside while it may hold the store mutex: the stopper raises a flag, the
// worker checks it at a safe boundary (between poll/send steps, never inside onPacket or a store write) and
// exits itself, and the stopper waits a BOUNDED time for the worker's "exited" acknowledgement. The rule is
// pure so the host test can exercise the flag, the deadline and the 32-bit clock wrap with fake time.
#pragma once

#include <stdint.h>

namespace tm {

struct CoopStop {
  volatile bool requested = false;   // set by the stopper; checked by the worker at safe boundaries
  volatile bool running   = false;   // true from before the task is created until it exits its loop

  void begin() {
    requested = false;
    running   = true;
  }
  void request() { requested = true; }
  bool shouldExit() const { return requested; }
  void exited() { running = false; }
  bool stopped() const { return !running; }
  void reset() {
    requested = false;
    running   = false;
  }
};

// Wait up to `timeout_ms` for `done()` to become true, calling `sleep(step_ms)` between checks. Returns true
// when the worker reported done before the deadline, false when the deadline passed first. Unsigned
// subtraction makes the deadline wrap-safe on the 32-bit millisecond clock.
template <typename DoneFn, typename SleepFn, typename NowFn>
inline bool coopStopWait(uint32_t timeout_ms, DoneFn done, SleepFn sleep, NowFn now_ms,
                         uint32_t step_ms = 10) {
  if (done()) return true;
  if (step_ms == 0) step_ms = 1;
  const uint32_t start = now_ms();
  for (;;) {
    if ((uint32_t)(now_ms() - start) >= timeout_ms) return false;
    sleep(step_ms);
    if (done()) return true;
  }
}

}  // namespace tm
