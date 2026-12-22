// SPDX-License-Identifier: MIT
// S552-L (improvement 7): the screen auto-off timer (core/screen_idle.h), adapted from the L2's EST-405
// rules. Pins: DEFAULT OFF (missing NVS key = Off, never sleeps), the six choices Off / 30 s / 1 min /
// 2 min / 5 min / 10 min, the exact countdown, wrap arithmetic, any key/power press restarts it, every
// blocker pauses the count (closing it gives the whole time again), an incoming message never wakes a
// dark screen, and the store writes ONLY on a real change.
//
// ARMED: testDefaultOff fails if the default is not Off (index 0); testPrefs fails if a missing key loads
// as anything but Off. Break kIdleDefaultIndex to 1 (1 min) and both fail.
#include <stdio.h>
#include <string.h>

#include "screen_idle.h"

namespace {

using om::IdleBlockers;
using om::ScreenIdle;
using om::ScreenIdlePrefs;

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                   \
    do {                                                              \
        ++g_checks;                                                   \
        if (!(cond)) {                                                \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                             \
        }                                                             \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

#define CHECK_STR(got, want)                                                          \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (strcmp((got), (want)) != 0) {                                             \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                           \
            ++g_failures;                                                             \
        }                                                                             \
    } while (0)

void choiceTable() {
    CHECK_EQ(om::kIdleChoiceCount, 6);
    CHECK_EQ(om::kIdleDefaultIndex, 0);   // ARMED: Off is the default
    CHECK_STR(om::kIdleChoices[0].label, "Off");
    CHECK_EQ(om::kIdleChoices[0].ms, 0);
    CHECK_STR(om::kIdleChoices[1].label, "30 s");
    CHECK_EQ(om::kIdleChoices[1].ms, 30000);
    CHECK_STR(om::kIdleChoices[2].label, "1 min");
    CHECK_EQ(om::kIdleChoices[2].ms, 60000);
    CHECK_STR(om::kIdleChoices[3].label, "2 min");
    CHECK_EQ(om::kIdleChoices[3].ms, 120000);
    CHECK_STR(om::kIdleChoices[4].label, "5 min");
    CHECK_EQ(om::kIdleChoices[4].ms, 300000);
    CHECK_STR(om::kIdleChoices[5].label, "10 min");
    CHECK_EQ(om::kIdleChoices[5].ms, 600000);
    for (int i = 1; i < om::kIdleChoiceCount; ++i) CHECK(om::kIdleChoices[i].ms > om::kIdleChoices[i - 1].ms);

    // Enter cycles through the six choices and wraps 10 min -> Off; a corrupt index lands on Off.
    int v = 0;
    for (int i = 0; i < 5; ++i) v = om::screenIdleCycle(v);
    CHECK_EQ(v, 5);
    CHECK_EQ(om::screenIdleCycle(5), 0);
    CHECK_EQ(om::screenIdleCycle(-1), 0);
    CHECK_EQ(om::screenIdleCycle(99), 0);
}

void defaultOff() {
    ScreenIdle t;
    t.begin(om::kIdleDefaultIndex, 0);
    CHECK(!t.enabled());
    CHECK_EQ(t.timeoutMs(), 0);
    CHECK_STR(t.choiceLabel(), "Off");

    const IdleBlockers clear;
    for (uint32_t now = 0; now <= 3600000u; now += 60000u) CHECK(!t.step(now, true, clear));

    // A fresh object is Off before begin() too.
    ScreenIdle fresh;
    CHECK(!fresh.enabled());
}

void countdown() {
    ScreenIdle t;
    t.begin(2, 1000);   // 1 min, counting from 1000
    CHECK(t.enabled());
    const IdleBlockers clear;
    CHECK(!t.step(60999, true, clear));
    CHECK(t.step(61000, true, clear));     // exactly 60 s
    CHECK(!t.step(61001, true, clear));    // the count restarted from the sleep
    CHECK(!t.step(120999, true, clear));
    CHECK(t.step(121000, true, clear));

    // 30 s without the prefix and 10 min, the two ends of the table.
    ScreenIdle fast;
    fast.begin(1, 0);
    CHECK(!fast.step(29999, true, clear));
    CHECK(fast.step(30000, true, clear));
    ScreenIdle slow;
    slow.begin(5, 0);
    CHECK(!slow.step(599999, true, clear));
    CHECK(slow.step(600000, true, clear));

    // Choosing Off stops the timer; choosing a time restarts the count from now.
    slow.setChoiceIndex(0, 600000);
    CHECK(!slow.enabled());
    CHECK(!slow.step(9999999, true, clear));
    slow.setChoiceIndex(1, 1000000);
    CHECK(!slow.step(1029999, true, clear));
    CHECK(slow.step(1030000, true, clear));
    slow.setChoiceIndex(-1, 2000000);   // invalid refused, choice unchanged
    slow.setChoiceIndex(99, 2000000);
    CHECK_EQ(slow.choiceIndex(), 1);
}

void activityAndWrap() {
    const IdleBlockers clear;
    ScreenIdle t;
    t.begin(1, 0);
    CHECK(!t.step(10000, true, clear));
    t.onActivity(25000);
    CHECK(!t.step(54999, true, clear));
    CHECK(t.step(55000, true, clear));

    // 32-bit millisecond wrap, measured by unsigned subtraction.
    const uint32_t start = 0xFFFFF000u;
    ScreenIdle w;
    w.begin(1, start);
    CHECK(!w.step(0xFFFFFFFFu, true, clear));
    CHECK(w.step((uint32_t)(start + 30000), true, clear));
    w.onActivity(0xFFFFFF00u);
    CHECK(!w.step((uint32_t)(0xFFFFFF00u + 29999), true, clear));
    CHECK(w.step((uint32_t)(0xFFFFFF00u + 30000), true, clear));
}

void blockersPause() {
    const IdleBlockers clear;
    CHECK(!om::idleBlocked(clear));
    struct Case {
        const char* name;
        IdleBlockers b;
    } cases[] = {
        {"keyboard", IdleBlockers{true, false, false, false}},
        {"popup", IdleBlockers{false, true, false, false}},
        {"map", IdleBlockers{false, false, true, false}},
        {"toast", IdleBlockers{false, false, false, true}},
    };
    for (const Case& c : cases) {
        CHECK(om::idleBlocked(c.b));
        ScreenIdle t;
        t.begin(1, 0);   // 30 s
        // Way past the timeout: a blocked timer never sleeps.
        for (uint32_t now = 0; now <= 600000u; now += 5000u) {
            if (t.step(now, true, c.b)) {
                printf("FAIL blocked by %s slept at %lu ms\n", c.name, (unsigned long)now);
                ++g_failures;
                break;
            }
        }
        // The blocker lifts at 600000: the WHOLE time is still needed, never an instant sleep.
        CHECK(!t.step(600001, true, clear));
        CHECK(!t.step(629999, true, clear));
        CHECK(t.step(630000, true, clear));
    }

    // Two blockers at once behave like one.
    ScreenIdle t;
    t.begin(1, 0);
    IdleBlockers both;
    both.keyboard = true;
    both.toast = true;
    CHECK(!t.step(100000, true, both));
    CHECK(!t.step(100001, true, clear));
    CHECK(t.step(130001, true, clear));
}

void darkScreenNeverWakes() {
    // An incoming message / any activity while the screen is dark must not produce a sleep (step is a
    // no-op while screenOn is false); the wake path itself restarts the timer.
    ScreenIdle t;
    t.begin(1, 0);
    const IdleBlockers clear;
    CHECK(!t.step(1000000, false, clear));
    t.onActivity(2000000);
    CHECK(!t.step(2029999, true, clear));
    CHECK(t.step(2030000, true, clear));
}

struct FakeNvs {
    bool    has[2]    = {false, false};
    uint8_t value[2]  = {0, 0};
    int     reads     = 0;
    int     writes    = 0;
    bool    failWrite = false;
};

int keyIndex(const char* key) {
    if (key != nullptr && strcmp(key, om::kIdlePrefKey) == 0) return 0;
    if (key != nullptr && strcmp(key, "other") == 0) return 1;
    return -1;
}

bool fakeRead(void* ctx, const char* key, uint8_t fallback, uint8_t& out) {
    FakeNvs& nvs = *(FakeNvs*)ctx;
    ++nvs.reads;
    const int i = keyIndex(key);
    if (i < 0 || !nvs.has[i]) return false;
    (void)fallback;
    out = nvs.value[i];
    return true;
}

bool fakeWrite(void* ctx, const char* key, uint8_t value) {
    FakeNvs& nvs = *(FakeNvs*)ctx;
    ++nvs.writes;
    if (nvs.failWrite) return false;
    const int i = keyIndex(key);
    if (i < 0) return false;
    nvs.has[i] = true;
    nvs.value[i] = value;
    return true;
}

void prefs() {
    // A missing key: Off, and NOTHING is written for it (existing devices keep their NVS untouched).
    {
        FakeNvs nvs;
        ScreenIdlePrefs p;
        p.begin(fakeRead, fakeWrite, &nvs);
        p.load();
        CHECK_EQ(p.choiceIndex(), 0);   // ARMED: missing key is Off
        CHECK_STR(p.choiceLabel(), "Off");
        CHECK_EQ(nvs.reads, 1);
        CHECK_EQ(nvs.writes, 0);
    }
    // A valid stored choice loads; an out-of-range byte falls back to Off, never a surprise timer.
    {
        FakeNvs nvs;
        nvs.has[0]   = true;
        nvs.value[0] = 3;
        ScreenIdlePrefs p;
        p.begin(fakeRead, fakeWrite, &nvs);
        p.load();
        CHECK_EQ(p.choiceIndex(), 3);
        CHECK_STR(p.choiceLabel(), "2 min");
    }
    {
        FakeNvs nvs;
        nvs.has[0]   = true;
        nvs.value[0] = 200;
        ScreenIdlePrefs p;
        p.begin(fakeRead, fakeWrite, &nvs);
        p.load();
        CHECK_EQ(p.choiceIndex(), 0);
        CHECK_STR(p.choiceLabel(), "Off");
    }
    // Setting a new choice writes exactly once; setting the same choice again writes nothing.
    {
        FakeNvs nvs;
        ScreenIdlePrefs p;
        p.begin(fakeRead, fakeWrite, &nvs);
        p.load();
        CHECK(p.setChoiceIndex(2));
        CHECK_EQ(nvs.writes, 1);
        CHECK(nvs.has[0] && nvs.value[0] == 2);
        CHECK(p.setChoiceIndex(2));
        CHECK_EQ(nvs.writes, 1);
        CHECK(!p.setChoiceIndex(-1));
        CHECK(!p.setChoiceIndex(om::kIdleChoiceCount));
        CHECK_EQ(nvs.writes, 1);
        // A failed write still moves the RAM value (the live timer follows the user's choice).
        nvs.failWrite = true;
        CHECK(!p.setChoiceIndex(5));
        CHECK_EQ(p.choiceIndex(), 5);
        CHECK_EQ(nvs.writes, 2);
    }
}

}  // namespace

int main() {
    choiceTable();
    defaultOff();
    countdown();
    activityAndWrap();
    blockersPause();
    darkScreenNeverWakes();
    prefs();
    printf("test_screen_idle: %d checks, %d failure%s\n", g_checks, g_failures,
           g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
