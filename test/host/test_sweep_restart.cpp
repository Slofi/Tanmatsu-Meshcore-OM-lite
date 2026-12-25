// SPDX-License-Identifier: MIT
// S556 F7-1: a restarted Ping (the Ping sheet's Password action) must not accept the cancelled Ping's
// late LOGIN_OK. LOGIN_OK carries no request tag (simple_repeater/MyMesh.cpp:135-144), so the restarted
// Ping keeps its Login step in Send until the earlier login's wait window has passed, then sends its own
// login and accepts the answer to THAT one. Also pins the "saved password cleared; Ping not sent" notice.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rptr_ping.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++g_failures;                                                       \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = (long)(got), w_ = (long)(want);                                  \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,        \
             #got, #want, g_, w_);                                                    \
      ++g_failures;                                                                  \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                               \
  do {                                                                     \
    ++g_checks;                                                            \
    if (strcmp((got), (want)) != 0) {                                      \
      printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__,   \
             (got), (want));                                               \
      ++g_failures;                                                        \
    }                                                                      \
  } while (0)

static om::rptr::LoginAnswer okLogin() {
    om::rptr::LoginAnswer a;
    a.ok = true;
    a.admin = true;
    a.clock = 1750000010u;
    a.clockValid = true;
    return a;
}

static om::rptr::PingConfig pingConfig(uint8_t keyByte) {
    using namespace om::rptr;
    PingConfig c;
    memset(c.key, keyByte, sizeof(c.key));
    snprintf(c.name, sizeof(c.name), "RPTR");
    c.passwordSource = PingPasswordSource::Saved;
    c.hasSavedPassword = true;
    c.rememberPasswords = true;
    c.ourEpoch = 1750000000u;
    return c;
}

// The sweep's exact scenario: Ping A's login is in flight, the user restarts with a typed password, and
// A's LOGIN_OK arrives during B's held Login step. It must not be credited to B (and never save B's typed
// password); after A's window passes, B's own login is sent and its real LOGIN_OK is accepted.
static void testLateLoginAfterRestart() {
    using namespace om::rptr;
    PingMachine m;
    PingConfig a = pingConfig(0x11);
    CHECK(m.start(a, 1000));
    m.noteSent(100, 1000);   // A's login is on the air
    CHECK(m.step() == PingStep::Login && m.phase() == PingPhase::Wait);
    // S556 F8: the hold uses the login's real wait, kEstimateMs + kLoginExtraMs.
    const uint32_t release = 1000 + kEstimateMs + kLoginExtraMs;

    m.cancel(1100);
    PingConfig b = a;
    b.passwordSource = PingPasswordSource::Typed;
    b.hasSavedPassword = false;
    CHECK(m.start(b, 1200));
    CHECK(m.phase() == PingPhase::Send);
    CHECK(m.needsSend());
    CHECK(m.result().waitEarlierLogin);
    CHECK(m.heldForEarlierLogin(1200));

    // The sheet says plainly why the login has not gone out yet, with no em dash.
    om::ui::RxSheetLine row;
    CHECK(pingSheetLineAt(m.result(), 0, &row));
    CHECK_STR(row.label, kPingWaitingEarlierLogin);
    CHECK(strstr(row.label, "\xE2\x80\x94") == nullptr);   // no U+2014 em dash

    // A send reported while still held is refused by the machine itself (so a buggy glue cannot put the
    // new login on the air, and then the OLD login's LOGIN_OK cannot be accepted or save the typed password).
    m.noteSent(200, 1200);
    CHECK(m.phase() == PingPhase::Send);
    CHECK(!m.waiting());
    CHECK_EQ(m.result().packets, 0);
    CHECK(!m.onLoginReply(okLogin(), -70, true, 1300));
    CHECK(!m.result().loginOk);
    CHECK(!pingShouldSaveTypedPassword(m.result().passwordSource, m.result().loginOk, m.result().rememberPasswords));
    CHECK(m.needsSend());
    CHECK(m.result().waitEarlierLogin);

    // S556 F8: still held one millisecond before A's real wait ends; free exactly at 1000 + kPingLoginTimeoutMs.
    CHECK(m.heldForEarlierLogin(release - 1));
    CHECK(!m.heldForEarlierLogin(release));
    CHECK(!m.result().waitEarlierLogin);
    CHECK(m.needsSend());

    // A late answer from A is not accepted during the hold; B's own answer after it sends IS accepted.
    CHECK(!m.onLoginReply(okLogin(), -70, true, release - 1));

    // B now sends its own login; the answer to THAT login is accepted (no silent loss).
    m.noteSent(200, release);
    CHECK(m.waiting());
    CHECK_EQ(m.result().packets, 1);
    CHECK(m.onLoginReply(okLogin(), -70, true, release + 100));
    CHECK(m.result().loginOk);
    CHECK(m.step() == PingStep::Status);
    CHECK(pingShouldSaveTypedPassword(m.result().passwordSource, m.result().loginOk, m.result().rememberPasswords));
}

// The history is per repeater key: a Ping to a different repeater is not held by the first one's login.
static void testPerKeyHold() {
    using namespace om::rptr;
    PingMachine m;
    PingConfig a = pingConfig(0x22);
    CHECK(m.start(a, 1000));
    m.noteSent(1, 1000);
    m.cancel(1100);

    PingConfig b = pingConfig(0x33);
    CHECK(m.start(b, 1200));
    CHECK(!m.result().waitEarlierLogin);
    CHECK(!m.heldForEarlierLogin(1200));
    m.noteSent(2, 1200);
    CHECK(m.waiting());
    CHECK_EQ(m.result().packets, 1);

    // A later Ping to the SAME key that is still inside its window IS held.
    PingMachine m2;
    PingConfig c = pingConfig(0x44);
    CHECK(m2.start(c, 1000));
    m2.noteSent(1, 1000);
    m2.cancel(1100);
    CHECK(m2.start(c, 1500));
    CHECK(m2.result().waitEarlierLogin);
    CHECK(m2.heldForEarlierLogin(1500));
}

// The history handles the 32-bit millis wrap and keeps the latest send per key.
static void testLoginHistoryWindow() {
    using namespace om::rptr;
    PingLoginHistory h;
    uint8_t k1[meshcore::kPubKeyBytes] = {};
    uint8_t k2[meshcore::kPubKeyBytes] = {};
    memset(k1, 0x55, sizeof(k1));
    memset(k2, 0x66, sizeof(k2));
    const uint32_t untilWrapped = 0xFFFFFF00u + kPingLoginTimeoutMs;
    h.noteSent(k1, 0xFFFFFF00u, kPingLoginTimeoutMs);
    uint32_t until = 0;
    CHECK(h.holdAt(k1, 0xFFFFFFF0u, &until));
    CHECK_EQ(until, untilWrapped);
    CHECK(!h.holdAt(k1, untilWrapped));
    CHECK(!h.holdAt(k2, 0xFFFFFFF0u));
    CHECK(!h.holdAt(nullptr, 0));
    // A second send to the same key replaces the first window.
    const uint32_t last = 5000 + kPingLoginTimeoutMs;
    h.noteSent(k1, 2000, kPingLoginTimeoutMs);
    h.noteSent(k1, 5000, kPingLoginTimeoutMs);
    CHECK(h.holdAt(k1, last - 1));
    CHECK(!h.holdAt(k1, last));
}

static void testRestartFailNotice() {
    using namespace om::rptr;
    // S556 F7-1: clear-on-empty stays; when the new Ping cannot start, the notice still says it cleared.
    CHECK_STR(pingRestartFailNotice(true), "Saved password cleared; Ping not sent (radio busy)");
    CHECK_STR(pingRestartFailNotice(false), "Ping not sent (radio busy)");
    CHECK(strstr(pingRestartFailNotice(true), "\xE2\x80\x94") == nullptr);
    CHECK_STR(kPingWaitingEarlierLogin, "Waiting for the earlier login to time out");
}

int main() {
    testLateLoginAfterRestart();
    testPerKeyHold();
    testLoginHistoryWindow();
    testRestartFailNotice();
    printf("test_sweep_restart: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
