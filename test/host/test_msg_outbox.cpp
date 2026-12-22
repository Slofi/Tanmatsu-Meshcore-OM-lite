// SPDX-License-Identifier: MIT
// S533 round R (R4/R6): the split-send outbox as a pure state machine with fake time and a fake radio queue.
// ARMED: 1800 ms spacing, the same part retried after a refusal (never dropped), the 30 s give-up instant, and
// all-or-none acceptance (a refused part 1 leaves the outbox empty). The report prints the got/want instants.
#include <stdio.h>
#include <string.h>

#include "msg_outbox.h"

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

struct Fake {
    int  pushes  = 0;
    bool accept  = true;
    bool dm      = false;
    int  channel = -1;
    char seen[8][om::mc::kMaxSplitPartBytes + 1] = {};
    uint8_t peer[32] = {};
};

bool fakePush(void* ctx, bool dm, uint8_t channel, const uint8_t peer[32], const char* text) {
    Fake* f = (Fake*)ctx;
    if (!f->accept) return false;
    f->dm      = dm;
    f->channel = (int)channel;
    memcpy(f->peer, peer, sizeof(f->peer));
    snprintf(f->seen[f->pushes], sizeof(f->seen[f->pushes]), "%s", text);
    ++f->pushes;
    return true;
}

const char* kParts3[] = {"[1/3] alpha", "[2/3] beta", "[3/3] gamma"};
const char* kParts2[] = {"[1/2] one", "[2/2] two"};

void testAllOrNone() {
    om::mc::Outbox o;
    Fake            f;
    f.accept = false;   // the radio queue is full on part 1
    const om::mc::OutboxStart r =
        om::mc::outboxStart(o, false, 4, nullptr, kParts3, 3, 1000, fakePush, &f);
    CHECK(r == om::mc::OutboxStart::Busy);
    CHECK(!o.active);
    CHECK(f.pushes == 0);
    printf("  armed all-or-none: refused part 1 -> %s, queue pushes %d (want Started never, 0)\n",
           r == om::mc::OutboxStart::Busy ? "Busy" : "other", f.pushes);
}

void testGapAndSecondEnter() {
    om::mc::Outbox o;
    Fake            f;
    uint8_t         peer[32];
    for (size_t i = 0; i < sizeof(peer); ++i) peer[i] = (uint8_t)(0xA0 + i);

    CHECK(om::mc::outboxStart(o, true, 0, peer, kParts3, 3, 1000, fakePush, &f) ==
          om::mc::OutboxStart::Started);
    CHECK(o.active);
    CHECK(o.dm);
    CHECK(memcmp(o.peer, peer, sizeof(peer)) == 0);
    CHECK(f.pushes == 1);
    CHECK(strcmp(f.seen[0], "[1/3] alpha") == 0);
    CHECK(om::mc::outboxSendingPart(o) == 2);

    // A second message while this one drains: Busy, and the queue is NOT touched.
    const om::mc::OutboxStart second =
        om::mc::outboxStart(o, false, 1, nullptr, kParts2, 2, 1000, fakePush, &f);
    CHECK(second == om::mc::OutboxStart::Busy);
    CHECK(f.pushes == 1);
    printf("  armed second Enter: %s, queue pushes still %d (want Busy, 1)\n",
           second == om::mc::OutboxStart::Busy ? "Busy" : "other", f.pushes);

    // OM's gap: 1799 ms after part 1 was handed over is too early; 1800 is due.
    CHECK(om::mc::outboxPoll(o, 1000) == om::mc::OutboxPoll::None);
    CHECK(om::mc::outboxPoll(o, 2799) == om::mc::OutboxPoll::None);
    CHECK(om::mc::outboxPoll(o, 2800) == om::mc::OutboxPoll::Send);
    printf("  armed spacing: due at 2799=%d 2800=%d (want 0,1)\n",
           (int)om::mc::outboxPoll(o, 2799), (int)om::mc::outboxPoll(o, 2800));
    CHECK(om::mc::outboxSent(o, 2800));
    CHECK(om::mc::outboxPoll(o, 4599) == om::mc::OutboxPoll::None);
    CHECK(om::mc::outboxPoll(o, 4600) == om::mc::OutboxPoll::Send);
    CHECK(!om::mc::outboxSent(o, 4600));
    CHECK(!o.active);
    CHECK(f.pushes == 1);   // fakePush is only called by the device glue; this test reports hand-overs
}

void testRefusedRetried() {
    om::mc::Outbox o;
    Fake            f;
    CHECK(om::mc::outboxStart(o, false, 2, nullptr, kParts2, 2, 0, fakePush, &f) ==
          om::mc::OutboxStart::Started);
    CHECK(f.pushes == 1);

    CHECK(om::mc::outboxPoll(o, om::mc::kOutboxGapMs) == om::mc::OutboxPoll::Send);
    // The radio refuses: the SAME part must still be the next one, due again kOutboxRetryMs later (S533 Claude
    // review: 500 ms, not every loop pass).
    CHECK(!om::mc::outboxRefused(o, om::mc::kOutboxGapMs));
    CHECK(o.active);
    CHECK(om::mc::outboxSendingPart(o) == 2);
    // Pinned as a LITERAL (500 ms): computing it from kOutboxRetryMs would pass for any value (Claude's first
    // version did, caught by arming it with 400).
    const uint32_t retry_at = 1800u + 500u;
    CHECK(om::mc::outboxPoll(o, retry_at - 1) == om::mc::OutboxPoll::None);
    CHECK(om::mc::outboxPoll(o, retry_at) == om::mc::OutboxPoll::Send);
    printf("  armed refusal: part still %d, due at +499=%d +500=%d (want 2, 0, 1)\n", om::mc::outboxSendingPart(o),
           om::mc::outboxPoll(o, retry_at - 1) == om::mc::OutboxPoll::Send,
           om::mc::outboxPoll(o, retry_at) == om::mc::OutboxPoll::Send);
    CHECK(!om::mc::outboxSent(o, retry_at));   // part 2 of 2 completes it
    CHECK(!o.active);
}

void testGiveUpAt30s() {
    om::mc::Outbox o;
    Fake            f;
    CHECK(om::mc::outboxStart(o, false, 0, nullptr, kParts2, 2, 0, fakePush, &f) ==
          om::mc::OutboxStart::Started);

    const uint32_t first = om::mc::kOutboxGapMs;   // 1800
    CHECK(om::mc::outboxPoll(o, first) == om::mc::OutboxPoll::Send);
    CHECK(!om::mc::outboxRefused(o, first));

    // Re-poll/refuse at the retry pace (S533 Claude review: every 500 ms).
    uint32_t t = first;
    bool     gave_up = false;
    while (!gave_up && t < first + 60000u) {
        t += om::mc::kOutboxRetryMs;
        if (om::mc::kOutboxRetryMs == 0) break;   // a zero retry would never advance this fake clock
        CHECK(om::mc::outboxPoll(o, t) == om::mc::OutboxPoll::Send);
        if (om::mc::outboxRefused(o, t)) {
            gave_up = true;
            break;
        }
    }
    CHECK(gave_up);
    CHECK(t == first + 30000u);   // ARMED exact instant: 31800, not 31799
    CHECK(!o.active);
    printf("  armed give-up: got t=%u (want %u), active=%d, part named next+1=2/2\n", (unsigned)t,
           (unsigned)(first + 30000u), (int)o.active);
}

// S552 M2: the open chat head's split-send progress text, pinned as a literal and driven through the real
// outbox state: part 1 is handed over at start, so the next part is "sending 2/5", and the text clears when
// the last part completes.
void testProgressText() {
    char buf[24];
    om::mc::outboxProgressText(buf, sizeof(buf), false, 2, 5);
    CHECK(buf[0] == '\0');
    om::mc::outboxProgressText(buf, sizeof(buf), true, 2, 5);
    printf("  armed progress: \"%s\" (want \"sending 2/5\")\n", buf);
    CHECK(strcmp(buf, "sending 2/5") == 0);

    const char*    parts5[] = {"p1", "p2", "p3", "p4", "p5"};
    om::mc::Outbox o;
    Fake           f;
    CHECK(om::mc::outboxStart(o, false, 0, nullptr, parts5, 5, 0, fakePush, &f) ==
          om::mc::OutboxStart::Started);
    om::mc::outboxProgressText(buf, sizeof(buf), om::mc::outboxDraining(o), om::mc::outboxSendingPart(o),
                               om::mc::outboxPartCount(o));
    CHECK(strcmp(buf, "sending 2/5") == 0);

    const char* want[] = {"sending 3/5", "sending 4/5", "sending 5/5"};
    for (int i = 0; i < 3; ++i) {
        const uint32_t t = (uint32_t)(i + 1) * om::mc::kOutboxGapMs;
        CHECK(om::mc::outboxPoll(o, t) == om::mc::OutboxPoll::Send);
        CHECK(om::mc::outboxSent(o, t));
        om::mc::outboxProgressText(buf, sizeof(buf), om::mc::outboxDraining(o),
                                   om::mc::outboxSendingPart(o), om::mc::outboxPartCount(o));
        CHECK(strcmp(buf, want[i]) == 0);
    }
    const uint32_t last = 4u * om::mc::kOutboxGapMs;
    CHECK(om::mc::outboxPoll(o, last) == om::mc::OutboxPoll::Send);
    CHECK(!om::mc::outboxSent(o, last));   // the last part completes the message
    om::mc::outboxProgressText(buf, sizeof(buf), om::mc::outboxDraining(o), om::mc::outboxSendingPart(o),
                               om::mc::outboxPartCount(o));
    printf("  armed progress cleared: \"%s\" (want \"\")\n", buf);
    CHECK(buf[0] == '\0');
}

void testValidationAndOnePart() {
    om::mc::Outbox o;
    Fake            f;
    CHECK(om::mc::outboxStart(o, false, 0, nullptr, nullptr, 3, 0, fakePush, &f) ==
          om::mc::OutboxStart::Invalid);
    CHECK(om::mc::outboxStart(o, false, 0, nullptr, kParts3, 7, 0, fakePush, &f) ==
          om::mc::OutboxStart::Invalid);
    const char* one[] = {"[1/1] solo"};
    CHECK(om::mc::outboxStart(o, false, 0, nullptr, one, 1, 0, fakePush, &f) ==
          om::mc::OutboxStart::Started);
    CHECK(!o.active);
    CHECK(f.pushes == 1);
    CHECK(strcmp(f.seen[0], "[1/1] solo") == 0);
}

}  // namespace

int main() {
    testAllOrNone();
    testGapAndSecondEnter();
    testRefusedRetried();
    testGiveUpAt30s();
    testProgressText();
    testValidationAndOnePart();

    printf("test_msg_outbox: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
