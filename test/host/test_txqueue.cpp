// SPDX-License-Identifier: MIT
// Host tests for the send queue's rules (S513). The device runs this same ring (core/tx_queue.cpp) behind a mutex,
// so these are the rules that decide whether a typed message can be lost:
//   four accepted, the fifth refused; FIFO; a request is a COPY of what the caller gave; and an advert never
//   displaces a queued text. S556 A-I1 adds the reserved Frame slot: a reply Frame is accepted even with four
//   texts queued, goes ahead of them, and texts keep their typed order.
#include <stdio.h>
#include <string.h>

#include "tx_queue.h"

namespace {

int g_checks   = 0;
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
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,        \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

// 1. Four accepted, the fifth refused — and the four that were accepted are the first four, not the last four.
void fourAcceptedFifthRefused() {
    om::mc::TxQueue q;
    char text[32];
    for (int i = 0; i < 4; i++) {
        snprintf(text, sizeof(text), "msg %d", i);
        CHECK(q.pushText((uint8_t)i, "TNMT", text));
        CHECK_EQ(q.size(), i + 1);
    }
    CHECK(q.full());
    CHECK(!q.frameFull());                        // S556 A-I1: the reserved Frame slot is still free
    CHECK(!q.pushText(0, "TNMT", "the fifth"));   // refused
    CHECK_EQ(q.size(), 4);                        // nothing was dropped to make room

    for (int i = 0; i < 4; i++) {
        om::mc::TxRequest r;
        CHECK(q.pop(&r));
        CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Text);
        CHECK_EQ(r.channel, i);
        snprintf(text, sizeof(text), "msg %d", i);
        CHECK(strcmp(r.text, text) == 0);
        CHECK(strcmp(r.sender, "TNMT") == 0);
    }
    CHECK(q.empty());
    CHECK(!q.pop(nullptr));
}

// 2. FIFO across a wrap of the ring: pop and push in the middle, then read in the order they went in.
void fifoOrderAcrossWrap() {
    om::mc::TxQueue q;
    CHECK(q.pushText(0, "TNMT", "a"));
    CHECK(q.pushText(1, "TNMT", "b"));
    CHECK(q.pushText(2, "TNMT", "c"));
    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK(strcmp(r.text, "a") == 0);
    CHECK(q.pushText(3, "TNMT", "d"));   // lands in the slot "a" freed
    CHECK(q.pushText(4, "TNMT", "e"));
    CHECK(!q.pushText(5, "TNMT", "f"));  // still four

    const char* want[] = {"b", "c", "d", "e"};
    for (int i = 0; i < 4; i++) {
        CHECK(q.pop(&r));
        CHECK(strcmp(r.text, want[i]) == 0);
        CHECK_EQ(r.channel, i + 1);
    }
    CHECK(q.empty());
}

// 3. A request is a COPY: rewriting the caller's buffer after the push changes nothing.
void requestIsACopy() {
    om::mc::TxQueue q;
    char composer[200];
    snprintf(composer, sizeof(composer), "half a sen");
    CHECK(q.pushText(0, "TNMT", composer));
    snprintf(composer, sizeof(composer), "SOMETHING ELSE ENTIRELY");
    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK(strcmp(r.text, "half a sen") == 0);
}

// 4. An advert never displaces a queued text.
void advertDoesNotReplaceText() {
    om::mc::TxQueue q;
    CHECK(q.pushText(0, "TNMT", "keep me"));
    CHECK(q.pushAdvert("TNMT", /*zero_hop=*/true, /*manual=*/true, /*share=*/true));
    CHECK_EQ(q.size(), 2);
    CHECK(q.hasText());

    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Text);
    CHECK(strcmp(r.text, "keep me") == 0);
    CHECK(q.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Advert);
    CHECK(r.advert_zero_hop);
    CHECK(r.advert_manual);
    CHECK(r.advert_share_position);

    // And with the queue full of texts, an advert is refused rather than allowed to push one out.
    om::mc::TxQueue f;
    for (int i = 0; i < 4; i++) CHECK(f.pushText((uint8_t)i, "TNMT", "text"));
    CHECK(!f.pushAdvert("TNMT"));
    CHECK_EQ(f.size(), 4);
    CHECK(f.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Text);
    CHECK(strcmp(r.text, "text") == 0);
}

// 5. The edges: nothing to send is not a request, and a text longer than the slot is cut, not left unterminated.
void edges() {
    om::mc::TxQueue q;
    CHECK(!q.pushText(0, "TNMT", ""));
    CHECK(!q.pushText(0, "TNMT", nullptr));
    CHECK(q.empty());

    char long_text[400];
    memset(long_text, 'x', sizeof(long_text));
    long_text[sizeof(long_text) - 1] = '\0';
    CHECK(q.pushText(0, "TNMT", long_text));
    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK_EQ(strlen(r.text), om::mc::kTxTextBytes - 1);   // terminated inside the slot
    CHECK(strlen(r.sender) <= om::mc::kTxSenderBytes - 1);
}

// 7. S556 A-I1: a reply Frame arriving with four texts queued is accepted (reserved slot), goes out ahead of
// them, and the texts keep their typed FIFO order. Frames stay FIFO among themselves; an advert still never
// displaces a queued text, and only a ring full of Frames/requests refuses another Frame.
void frameReserveAndPriority() {
    om::mc::TxQueue q;
    char            text[32];
    for (int i = 0; i < 4; i++) {
        snprintf(text, sizeof(text), "msg %d", i);
        CHECK(q.pushText((uint8_t)i, "TNMT", text));
    }
    CHECK(q.full());   // no more Texts/Adverts fit
    CHECK(!q.frameFull());

    // A DM ACK / PATH return arrives while four user texts are waiting: never refused.
    uint8_t f1[5] = {0x0d, 0x40, 0xA1, 0xB2, 0xC3};
    CHECK(q.pushFrame(om::mc::TxKind::Frame, f1, sizeof(f1)));
    CHECK_EQ(q.size(), 5);
    CHECK(q.frameFull());                                // now even the reserved slot is taken
    CHECK(!q.pushFrame(om::mc::TxKind::Frame, f1, 2));   // a second Frame waits for a free slot
    CHECK(!q.pushText(0, "TNMT", "the fifth"));          // texts still do not displace anything
    CHECK(!q.pushAdvert("TNMT"));                        // and neither does an advert
    CHECK_EQ(q.textCount(), 4);

    // The Frame goes first, then the four texts in the order they were typed.
    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Frame);
    CHECK_EQ(r.frame_len, sizeof(f1));
    CHECK_EQ(r.frame[2], 0xA1);
    for (int i = 0; i < 4; i++) {
        CHECK(q.pop(&r));
        CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Text);
        CHECK_EQ(r.channel, i);
        snprintf(text, sizeof(text), "msg %d", i);
        CHECK(strcmp(r.text, text) == 0);
    }
    CHECK(q.empty());

    // Ordering with frames interleaved and across a ring wrap: frames first (FIFO among frames), texts in
    // their typed order. This also checks the copy-shift pop when a Frame is NOT at head_.
    om::mc::TxQueue p;
    CHECK(p.pushText(0, "TNMT", "one"));
    CHECK(p.pushText(1, "TNMT", "two"));
    uint8_t fa[2] = {0xFA, 0x01};
    uint8_t fb[2] = {0xFB, 0x02};
    CHECK(p.pushFrame(om::mc::TxKind::Frame, fa, sizeof(fa)));
    CHECK(p.pushText(2, "TNMT", "three"));
    CHECK(p.pushFrame(om::mc::TxKind::Frame, fb, sizeof(fb)));
    CHECK(p.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Frame);
    CHECK_EQ(r.frame[0], 0xFA);
    CHECK(p.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Frame);
    CHECK_EQ(r.frame[0], 0xFB);
    const char* want[] = {"one", "two", "three"};
    for (int i = 0; i < 3; i++) {
        CHECK(p.pop(&r));
        CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Text);
        CHECK(strcmp(r.text, want[i]) == 0);
    }
    CHECK(p.empty());
}

// 6. S513/EST-434: a built frame (a DM ACK / path return) is queued whole and by value, and only Frame kind.
void frameIsCopiedWhole() {
    om::mc::TxQueue q;
    uint8_t frame[8] = {0x0d, 0x40, 1, 2, 3, 4, 5, 6};
    CHECK(q.pushFrame(om::mc::TxKind::Frame, frame, sizeof(frame)));
    frame[2] = 0xEE;   // the caller may reuse its buffer at once
    om::mc::TxRequest r;
    CHECK(q.pop(&r));
    CHECK_EQ((int)r.kind, (int)om::mc::TxKind::Frame);
    CHECK_EQ(r.frame_len, sizeof(frame));
    CHECK_EQ(r.frame[0], 0x0d);
    CHECK_EQ(r.frame[2], 1);
    CHECK_EQ(r.frame[7], 6);

    // Not this entry point: a text or advert kind, an empty frame, or one too big for the slot.
    CHECK(!q.pushFrame(om::mc::TxKind::Text, frame, 2));
    CHECK(!q.pushFrame(om::mc::TxKind::Frame, frame, 0));
    uint8_t big[om::mc::kTxFrameBytes + 1] = {0};
    CHECK(!q.pushFrame(om::mc::TxKind::Frame, big, sizeof(big)));
    CHECK(q.empty());
}

}  // namespace

int main() {
    fourAcceptedFifthRefused();
    fifoOrderAcrossWrap();
    requestIsACopy();
    advertDoesNotReplaceText();
    edges();
    frameIsCopiedWhole();
    frameReserveAndPriority();
    if (g_failures == 0) {
        printf("test_txqueue: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_txqueue: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
