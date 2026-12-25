// SPDX-License-Identifier: MIT
// S556 F7-4: the goodbye/power-off warning counts split PARTS as messages and adds a split DM's remaining
// parts to the channel count. A draining outbox is ONE message, a DM outbox is counted with the DM, never
// parts as messages.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "msg_outbox.h"
#include "tx_queue.h"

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

struct Ctx {
    om::mc::TxQueue q;
};

// Mirrors main/mc_link.cpp's outboxPush + queueText(..., outbox_part=true): a channel part is a tagged
// Text, a DM part is a Frame (and the caller's pending DM entry is counted separately).
static bool pushPart(void* c, bool dm, uint8_t ch, const uint8_t*, const char* text) {
    Ctx* x = static_cast<Ctx*>(c);
    if (dm) {
        uint8_t f[5] = {0x0d, 0x40, 1, 2, 3};
        return x->q.pushFrame(om::mc::TxKind::Frame, f, sizeof(f));
    }
    return x->q.pushText(ch, "TNMT", text, true);
}

static void testChannelSplitIsOneMessage() {
    using namespace om::mc;
    const char* parts[3] = {"[1/3] one", "[2/3] two", "[3/3] three"};

    // One 3-part channel message: part 1 is in the TX queue, parts 2-3 wait in the outbox.
    Ctx c;
    Outbox o;
    CHECK(outboxStart(o, false, 0, nullptr, parts, 3, 1000, pushPart, &c) == OutboxStart::Started);
    CHECK_EQ(c.q.textCount(), 1);
    CHECK_EQ(c.q.plainTextCount(), 0);
    CHECK_EQ(c.q.outboxTextCount(), 1);
    CHECK_EQ(outboxRemaining(o), 2);
    const int not_sent = unsentMessageCount((int)c.q.plainTextCount(), (int)c.q.outboxTextCount(), o);
    CHECK_EQ(not_sent, 1);
    char line[64];
    unsentMessageText(line, sizeof(line), not_sent, 0);
    CHECK_STR(line, "1 message not sent yet");
    CHECK(strstr(line, "\xE2\x80\x94") == nullptr);

    // A separate single message in the TX queue is a second message, not a second split part.
    CHECK(c.q.pushText(1, "TNMT", "a single message"));
    CHECK_EQ(c.q.plainTextCount(), 1);
    CHECK_EQ(c.q.outboxTextCount(), 1);
    const int two = unsentMessageCount((int)c.q.plainTextCount(), (int)c.q.outboxTextCount(), o);
    CHECK_EQ(two, 2);
    unsentMessageText(line, sizeof(line), two, 0);
    CHECK_STR(line, "2 messages not sent yet");

    // Every queued part of the SAME split message still counts once.
    CHECK(c.q.pushText(0, "TNMT", "[2/3] two", true));
    CHECK_EQ(c.q.outboxTextCount(), 2);
    CHECK_EQ(unsentMessageCount((int)c.q.plainTextCount(), (int)c.q.outboxTextCount(), o), 2);

    // Even with no part queued any more, the still-draining outbox is one unsent message.
    Ctx c2;
    Outbox o2;
    CHECK(outboxStart(o2, false, 0, nullptr, parts, 3, 1000, pushPart, &c2) == OutboxStart::Started);
    om::mc::TxRequest popped;
    CHECK(c2.q.pop(&popped));   // part 1 left the queue, parts 2-3 still in the outbox
    CHECK_EQ(c2.q.textCount(), 0);
    CHECK_EQ(unsentMessageCount((int)c2.q.plainTextCount(), (int)c2.q.outboxTextCount(), o2), 1);
}

static void testDmSplitIsNotChannelMessages() {
    using namespace om::mc;
    const char* parts[3] = {"[1/3] one", "[2/3] two", "[3/3] three"};
    uint8_t peer[32] = {0};
    peer[0] = 0x22;

    // One 3-part DM: part 1 is a queued Frame + one pending DM, parts 2-3 wait in the outbox.
    Ctx c;
    Outbox o;
    CHECK(outboxStart(o, true, 0, peer, parts, 3, 1000, pushPart, &c) == OutboxStart::Started);
    CHECK(o.dm);
    CHECK(o.active);
    CHECK_EQ(outboxRemaining(o), 2);
    CHECK_EQ(c.q.textCount(), 0);   // DM parts are Frames, not Texts
    CHECK_EQ(c.q.plainTextCount(), 0);
    CHECK_EQ(c.q.outboxTextCount(), 0);

    // No channel message is reported for the DM outbox.
    const int not_sent = unsentMessageCount((int)c.q.plainTextCount(), (int)c.q.outboxTextCount(), o);
    CHECK_EQ(not_sent, 0);
    // The DM is reported once, with the existing "not confirmed yet" wording; never "2 messages".
    const int dm = unconfirmedDmCount(1, o);
    CHECK_EQ(dm, 1);
    char line[64];
    unsentMessageText(line, sizeof(line), not_sent, dm);
    CHECK_STR(line, "1 DM not confirmed yet");
    CHECK(strstr(line, "messages not sent yet") == nullptr);
    CHECK(strstr(line, "2 messages") == nullptr);

    // With no pending entry yet (e.g. the first part was already ACKed), the draining DM outbox still
    // reports ONE DM, not its remaining parts.
    CHECK_EQ(unconfirmedDmCount(0, o), 1);

    // A channel outbox is not a DM.
    Ctx c2;
    Outbox o2;
    CHECK(outboxStart(o2, false, 0, nullptr, parts, 3, 1000, pushPart, &c2) == OutboxStart::Started);
    CHECK_EQ(unconfirmedDmCount(1, o2), 1);
    CHECK_EQ(unconfirmedDmCount(0, o2), 0);
}

int main() {
    testChannelSplitIsOneMessage();
    testDmSplitIsNotChannelMessages();
    printf("test_sweep_outbox_count: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
