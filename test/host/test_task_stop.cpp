// SPDX-License-Identifier: MIT
// S552 M3b: cooperative task stop (core/task_stop.h). The radio and persist tasks are never deleted from
// outside while they may hold the store mutex; the stopper raises a flag and waits a bounded time for the
// task's exit acknowledgement. This pins the flag's lifecycle, the normal bounded wait, the exact deadline,
// and the 32-bit millisecond wrap, with fake time.
#include <stdio.h>
#include <string.h>

#include "task_stop.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

void testFlagLifecycle() {
    printf("test  coop flag: begin -> running, request -> shouldExit, exited -> stopped, reusable\n");
    tm::CoopStop s;
    CHECK(!s.running);
    CHECK(!s.shouldExit());
    CHECK(s.stopped());

    s.begin();
    CHECK(s.running);
    CHECK(!s.shouldExit());
    CHECK(!s.stopped());

    s.request();
    CHECK(s.shouldExit());
    CHECK(!s.stopped());   // requested is not exited: the task still owns its current step

    s.exited();
    CHECK(s.stopped());
    CHECK(!s.running);

    // Start after Stop: the same object begins again with the request cleared.
    s.begin();
    CHECK(s.running);
    CHECK(!s.shouldExit());
    CHECK(!s.stopped());
    s.exited();

    s.reset();
    CHECK(!s.running && !s.shouldExit());
}

void testBoundedWait() {
    printf("test  coop wait: done before deadline, exact deadline, zero timeout, 32-bit wrap\n");
    struct Fake {
        uint32_t now = 0;
        int      sleeps = 0;
    } f;
    const auto now   = [&]() { return f.now; };
    const auto sleep = [&](uint32_t ms) {
        f.now += ms;
        f.sleeps++;
    };

    // Already done: true, and no sleep at all.
    CHECK(tm::coopStopWait(100, [&]() { return true; }, sleep, now));
    CHECK(f.sleeps == 0);

    // The worker exits after three steps (30 ms) inside a 100 ms bound.
    f.now    = 0;
    f.sleeps = 0;
    CHECK(tm::coopStopWait(100, [&]() { return f.sleeps >= 3; }, sleep, now));
    CHECK(f.sleeps == 3);
    CHECK(f.now == 30u);

    // Never done: false at exactly 100 ms (10 sleeps of 10 ms), not before or after.
    f.now    = 0;
    f.sleeps = 0;
    CHECK(!tm::coopStopWait(100, [&]() { return false; }, sleep, now));
    CHECK(f.sleeps == 10);
    CHECK(f.now == 100u);

    // timeout 0 with a worker that is not done refuses at once.
    f.now    = 0;
    f.sleeps = 0;
    CHECK(!tm::coopStopWait(0, [&]() { return false; }, sleep, now));
    CHECK(f.sleeps == 0);

    // Wrap: start just before 2^32 ms and wait 30 ms; unsigned subtraction must still hit the deadline.
    f.now    = 0xFFFFFFF6u;   // -10 ms
    f.sleeps = 0;
    CHECK(!tm::coopStopWait(30, [&]() { return false; }, sleep, now));
    CHECK(f.sleeps == 3);
    CHECK(f.now == 20u);      // 0xFFFFFFF6 + 30 wraps to 0x00000014

    // The stopper requests, the simulated worker sees shouldExit at its next safe step and exits.
    tm::CoopStop s;
    s.begin();
    bool worker_done = false;
    f.now            = 0;
    f.sleeps         = 0;
    const auto worker_sleep = [&](uint32_t ms) {
        f.now += ms;
        if (s.shouldExit()) {
            s.exited();
            worker_done = true;
        }
    };
    // Not requested yet: the bound expires and the worker stays live.
    CHECK(!tm::coopStopWait(50, [&]() { return worker_done; }, worker_sleep, now));
    CHECK(s.running);
    CHECK(f.now == 50u);
    // Request: the task notices at the next step, exits itself, and the wait sees it promptly.
    s.request();
    CHECK(tm::coopStopWait(1000, [&]() { return worker_done; }, worker_sleep, now));
    CHECK(s.stopped());
    CHECK(worker_done);
}

}  // namespace

int main() {
    testFlagLifecycle();
    testBoundedWait();

    printf("test_task_stop: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
