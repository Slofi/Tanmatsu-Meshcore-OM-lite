// SPDX-License-Identifier: MIT
// S525: the power button's tap/hold rules (core/screen_power.h) and the goodbye phrase's id.
//
// Why its own file: the button used to toggle on the PRESS edge (S515). It now toggles on the RELEASE of a short
// tap and asks for a POWER OFF on a hold, so the same state machine has two clocks and a terminal state. The
// rules are driven exactly as main.cpp drives them: one BSP event in, one action out, plus tick(now_ms) once per
// loop pass while the button is down.
#include <stdio.h>
#include <string.h>

#include "screen_power.h"
#include "sound_events.h"

namespace {

using om::ui::ScreenAct;
using om::ui::ScreenEv;
using om::ui::ScreenPower;

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                              \
    do {                                                         \
        ++g_checks;                                              \
        if (!(cond)) {                                           \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                        \
        }                                                        \
    } while (0)

#define CHECK_EQ(got, want)                                                                     \
    do {                                                                                        \
        ++g_checks;                                                                             \
        const long g_ = static_cast<long>(got);                                                 \
        const long w_ = static_cast<long>(want);                                                \
        if (g_ != w_) {                                                                         \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, #got,      \
                   #want, g_, w_);                                                              \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

// A press is only a CLOCK now. This is the armed check against the old press-edge rule: on the S515 header the
// very same call returned Off (1); the new rule wants None (0). The notes record the old probe's "got 1, want 0".
void pressOnlyRemembers() {
    ScreenPower p;
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerPress, 1000), (int)ScreenAct::None);   // ARMED: old = Off (1)
    CHECK(!p.off);
    CHECK(p.heldDown());
    CHECK_EQ((int)p.heldMs(1100), 100);
}

// A short tap: press + release before kPowerHoldMs toggles the screen exactly as the press used to.
void tapTogglesOffThenOn() {
    ScreenPower p;
    p.onEvent(ScreenEv::PowerPress, 1000);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 1100), (int)ScreenAct::Off);
    CHECK(p.off);
    CHECK(!p.heldDown());

    p.onEvent(ScreenEv::PowerPress, 2000);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 2100), (int)ScreenAct::OnByPower);
    CHECK(!p.off);

    // One millisecond before the mark is STILL a tap; nothing about the border is guessed.
    p.onEvent(ScreenEv::PowerPress, 3000);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 3000 + om::ui::kPowerHoldMs - 1),
             (int)ScreenAct::Off);
    CHECK(p.off);

    // …and a tick in the middle of a tap never fires: only the hold does.
    p.onEvent(ScreenEv::PowerPress, 4000);
    CHECK_EQ((int)p.tick(4000 + om::ui::kPowerHoldMs - 1), (int)ScreenAct::None);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 4000 + om::ui::kPowerHoldMs - 1),
             (int)ScreenAct::OnByPower);
    CHECK(!p.off);
}

// A release we never saw the press of (the button was already down when the app started) is ignored: it must
// not toggle the screen on or off.
void releaseWithoutPressIgnored() {
    ScreenPower p;
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 5000), (int)ScreenAct::None);
    CHECK(!p.off);

    p.off = true;   // the screen was already off for another reason
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 5100), (int)ScreenAct::None);
    CHECK(p.off);
}

// A hold: tick() says PowerOff exactly ONCE at the mark; the later release does not toggle, and no later event
// of any kind toggles again (the state is terminal).
void holdGivesPowerOffOnce() {
    ScreenPower p;
    p.onEvent(ScreenEv::PowerPress, 100);
    CHECK_EQ((int)p.tick(100 + om::ui::kPowerHoldMs - 1), (int)ScreenAct::None);
    CHECK_EQ((int)p.tick(100 + om::ui::kPowerHoldMs), (int)ScreenAct::PowerOff);
    CHECK_EQ((int)p.tick(100 + om::ui::kPowerHoldMs + 20), (int)ScreenAct::None);
    CHECK_EQ((int)p.tick(100 + om::ui::kPowerHoldMs + 40), (int)ScreenAct::None);

    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 100 + 600), (int)ScreenAct::None);
    CHECK(!p.off);   // the release after a hold never toggles the screen
    CHECK(p.powered_off);

    // Even a whole new press/release pair does nothing after PowerOff.
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerPress, 2000), (int)ScreenAct::None);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 2100), (int)ScreenAct::None);
    CHECK(!p.off);
    CHECK_EQ((int)p.tick(3000), (int)ScreenAct::None);
}

// S525 (Claude's review): a release DEQUEUED at/after the mark before tick() ran is a TAP, never a power-off.
// The BSP events have no timestamp, so a late dequeue (the loop busy with an SD write) says nothing about how
// long the button was really held; powering off on it would turn a quick tap into a shutdown. Only tick(),
// which main.cpp runs with the queue empty and the button read live, may start a power-off.
void releaseAtTheMarkIsAHold() {
    ScreenPower p;
    p.onEvent(ScreenEv::PowerPress, 700);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 700 + om::ui::kPowerHoldMs + 300),
             (int)ScreenAct::Off);
    CHECK(p.off);
    CHECK(!p.powered_off);
    CHECK_EQ((int)p.tick(1500), (int)ScreenAct::None);   // nothing held any more
}

// A hold starting while the screen is already OFF (the key-lock case) also gives PowerOff, once.
void holdWhileScreenOff() {
    ScreenPower p;
    p.onEvent(ScreenEv::PowerPress, 0);
    p.onEvent(ScreenEv::PowerRelease, 50);
    CHECK(p.off);

    p.onEvent(ScreenEv::PowerPress, 1000);
    CHECK_EQ((int)p.tick(1000 + om::ui::kPowerHoldMs), (int)ScreenAct::PowerOff);
    CHECK(p.off);   // the state machine keeps saying OFF; main.cpp lights the panel for the goodbye frame
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 1500), (int)ScreenAct::None);
    CHECK(!p.heldDown());
}

// The 32-bit millisecond clock: unsigned subtraction, so a press before the wrap and a release/tick after it are
// measured correctly.
void msWrap() {
    // A tap across the wrap: press at 0xFFFFFFE0, release 50 ms later (0x12).
    ScreenPower p;
    p.onEvent(ScreenEv::PowerPress, 0xFFFFFFE0u);
    CHECK_EQ((int)p.tick(0xFFFFFFE0u + 100u), (int)ScreenAct::None);   // 100 ms, not 4 billion
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 0xFFFFFFE0u + 50u), (int)ScreenAct::Off);
    CHECK(p.off);

    // A hold across the wrap: press at 0xFFFFFF00, tick at 0x00000000 = 256 ms.
    ScreenPower q;
    q.onEvent(ScreenEv::PowerPress, 0xFFFFFF00u);
    CHECK_EQ((int)q.tick(0x00000000u), (int)ScreenAct::PowerOff);

    // …and a hold that has NOT reached the mark across the wrap: 0xFFFFFFF0 -> 0x00000050 = 96 ms.
    ScreenPower r;
    r.onEvent(ScreenEv::PowerPress, 0xFFFFFFF0u);
    CHECK_EQ((int)r.tick(0x00000050u), (int)ScreenAct::None);
    CHECK(!r.powered_off);
    CHECK_EQ((int)r.onEvent(ScreenEv::PowerRelease, 0x00000050u), (int)ScreenAct::Off);
}

// The key-lock is unchanged: a key while OFF is swallowed and stays swallowed; a message never wakes; only the
// power button's tap wakes it.
void keysLockedAndMessageQuiet() {
    ScreenPower p;
    CHECK_EQ((int)p.onEvent(ScreenEv::Key, 0), (int)ScreenAct::None);

    p.onEvent(ScreenEv::PowerPress, 0);
    p.onEvent(ScreenEv::PowerRelease, 10);
    CHECK(p.off);
    CHECK_EQ((int)p.onEvent(ScreenEv::Key, 20), (int)ScreenAct::Swallow);
    CHECK_EQ((int)p.onEvent(ScreenEv::Key, 30), (int)ScreenAct::Swallow);
    CHECK_EQ((int)p.onEvent(ScreenEv::Message, 40), (int)ScreenAct::None);
    CHECK(p.off);

    p.onEvent(ScreenEv::PowerPress, 100);
    CHECK_EQ((int)p.onEvent(ScreenEv::PowerRelease, 150), (int)ScreenAct::OnByPower);
    CHECK(!p.off);
    CHECK_EQ((int)p.onEvent(ScreenEv::Key, 200), (int)ScreenAct::None);
}

// The phrase playShutdown() queues: the L2's "Soft Lo", 250 ms. Pinned by NAME, so a change to the library order
// fails here instead of silently powering off to some other sound.
void shutdownPhraseIsSoftLo() {
    CHECK_EQ((int)tm::soundcfg::kShutdownSound, 70);
    CHECK(om::sound::soundName(tm::soundcfg::kShutdownSound) != nullptr);
    if (om::sound::soundName(tm::soundcfg::kShutdownSound) != nullptr) {
        CHECK(strcmp(om::sound::soundName(tm::soundcfg::kShutdownSound), "Soft Lo") == 0);
    }
    CHECK_EQ(om::sound::soundMs(tm::soundcfg::kShutdownSound), 250);
    // The hold mark itself: 220 ms since v90 (Filip's taps measured 101-155 ms), well before the CH32's ~550 ms cut.
    CHECK_EQ((int)om::ui::kPowerHoldMs, 220);
}

}  // namespace

int main() {
    pressOnlyRemembers();
    tapTogglesOffThenOn();
    releaseWithoutPressIgnored();
    holdGivesPowerOffOnce();
    releaseAtTheMarkIsAHold();
    holdWhileScreenOff();
    msWrap();
    keysLockedAndMessageQuiet();
    shutdownPhraseIsSoftLo();
    printf("test_screen_power: %d checks, %d failure%s\n", g_checks, g_failures,
           g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
