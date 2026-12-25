// SPDX-License-Identifier: MIT
// S533 round R (R4): the split-send outbox — a pure state machine, fed fake time by its host test.
//
// Why it exists: core/tx_queue.* holds FOUR requests. Six parts pushed at once would flood it (and the two
// overflow parts would be lost). This outbox owns ONE split message at a time and hands over one part at a time:
//   · part 1 is pushed now; if the queue refuses it, NOTHING was accepted (all-or-none);
//   · each later part waits kSplitSendGapMs (OM's 1800 ms) after the previous one was handed to the radio;
//   · a refusal is NEVER a drop: the same part is retried on the next poll;
//   · if it still cannot go 30 s after the first refusal, the outbox stops and reports that part as not sent;
//   · while `active`, a second message must be refused ("Still sending part i/N").
//
// It knows nothing about the radio, the store or the UI. The device glue (main/mc_link.cpp) supplies the push
// callback; the host test supplies a fake one and a fake clock.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "msg_split.h"

namespace om {
namespace mc {

constexpr int      kOutboxMaxParts   = kMaxAutoSplitParts;   // 6
constexpr uint32_t kOutboxGapMs      = kSplitSendGapMs;      // 1800, OM's MC_SPLIT_SEND_DELAY_MS
constexpr uint32_t kOutboxGiveUpMs   = 30000;                // 30 s of refusal, then part i/N is not sent
// S533 (Claude, review of rR): a refused part is retried every 500 ms, not on every loop pass (50 ms while
// draining). queueDm logs every refusal, so 50 ms meant ~20 log lines a second for up to 30 s.
constexpr uint32_t kOutboxRetryMs    = 500;

struct Outbox {
    bool     active        = false;
    bool     dm            = false;
    uint8_t  channel       = 0;
    uint8_t  peer[32]      = {0};
    int      count         = 0;
    int      next          = 0;       // 0-based part to hand over
    uint32_t due_ms        = 0;
    bool     waiting       = false;   // a refusal is being retried
    uint32_t wait_since_ms = 0;
    char     part[kOutboxMaxParts][kMaxSplitPartBytes + 1];
};

// The queue's answer for one part. `ctx` is the glue's own state.
using OutboxPushFn = bool (*)(void* ctx, bool dm, uint8_t channel, const uint8_t peer[32], const char* text);

enum class OutboxStart : unsigned char { Started = 0, Busy, Invalid };
enum class OutboxPoll : unsigned char { None = 0, Send, GaveUp };

// Begin a split message. Copies every part and its target first, then pushes PART 1 through `push`. A refused
// first part is Busy and leaves the outbox empty: the caller keeps the composer. A second message while one
// drains is Busy (the caller says "Still sending part i/N"). Count 1 is allowed: it is pushed and finishes.
OutboxStart outboxStart(Outbox& o, bool dm, uint8_t channel, const uint8_t* peer_pub,
                        const char* const* parts, int count, uint32_t now_ms, OutboxPushFn push, void* ctx);

// Is a part DUE to be handed to the radio now? The caller then pushes `o.part[o.next]` and reports the result.
OutboxPoll outboxPoll(const Outbox& o, uint32_t now_ms);

// The push was accepted: schedule the next part kOutboxGapMs from NOW (the hand-over instant). Returns true
// while more parts remain, false when the message is complete (and the outbox is inactive).
bool outboxSent(Outbox& o, uint32_t now_ms);

// The push was refused: retry the SAME part on the next poll. Returns true when 30 s of refusal have passed;
// the outbox then stops (inactive) and the caller must report the part that is still `o.next + 1` as not sent.
// Capture part/count BEFORE calling if the message must name them.
bool outboxRefused(Outbox& o, uint32_t now_ms);

inline bool outboxDraining(const Outbox& o) { return o.active; }
inline int  outboxSendingPart(const Outbox& o) { return o.active ? o.next + 1 : 0; }
inline int  outboxPartCount(const Outbox& o) { return o.count; }
inline void outboxCancel(Outbox& o) { o = Outbox{}; }

// S556 A-B6: how many split parts the outbox has NOT handed to the radio yet (0 when idle).
inline int outboxRemaining(const Outbox& o) {
    if (!o.active || o.next >= o.count) return 0;
    const int left = o.count - o.next;
    return left > 0 ? left : 0;
}

// S556 A-B6 / F7-4: the goodbye/confirm screen's count of channel MESSAGES that have NOT BEEN SENT YET.
// `tx_plain` = Text requests in the TX queue that are single messages; `tx_outbox` = Text requests in the TX
// queue that are parts of the draining split outbox; `o` = the outbox. A draining channel outbox counts as
// ONE message, never one per part (the queued parts and the still-unhanded parts are the same message).
// A DM outbox is NOT a channel message: its parts belong to the DM count below (S556 F7-4). Negative inputs
// are treated as 0. Adverts and protocol replies are not messages and are not counted.
// S556 F1b: pending DMs are NOT included here: a pending DM is usually already transmitted and only waiting
// for its ACK, so it belongs to the separate "not confirmed yet" count below.
inline int unsentMessageCount(int tx_plain, int tx_outbox, const Outbox& o) {
    int n = tx_plain > 0 ? tx_plain : 0;
    if (tx_outbox > 0 || (o.active && !o.dm)) ++n;
    return n;
}

// S556 F1b / F7-4: DMs that are not confirmed yet. `dm_pending` = pending DM entries (dmPendingCount());
// negative inputs are treated as 0. A draining DM outbox counts as ONE DM when no pending entry already
// accounts for it, and never as its remaining parts.
inline int unconfirmedDmCount(int dm_pending, const Outbox& o) {
    int n = dm_pending > 0 ? dm_pending : 0;
    if (n == 0 && o.active && o.dm) n = 1;
    return n;
}

// S556 A-B6 / F1b: the plain sentence for the goodbye/confirm screens. Each count is capped at 99:
//   not_sent only:  "1 message not sent yet" / "3 messages not sent yet"
//   dm_pending only: "1 DM not confirmed yet" / "2 DMs not confirmed yet"
//   both:           "2 messages not sent yet, 3 DMs not confirmed yet"
// "" when both are <= 0. Nothing here claims that anything was sent; no em dash.
void unsentMessageText(char* out, size_t cap, int not_sent, int dm_pending);

// S552 M2: the open chat head's split-send progress, "sending 2/5", or "" when nothing is still going out.
// Read-only status: the message itself was accepted when the composer cleared; this only tells the user that
// the remaining parts are still on their way. Hidden (empty) on the last hand-over and on a give-up, where
// the existing failure notice takes over.
inline void outboxProgressText(char* out, size_t cap, bool draining, int part, int count) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (!draining) return;
    if (part < 1) part = 1;
    if (part > 99) part = 99;
    if (count < part) count = part;
    if (count > 99) count = 99;
    snprintf(out, cap, "sending %d/%d", part, count);
}

}  // namespace mc
}  // namespace om
