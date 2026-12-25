// SPDX-License-Identifier: MIT
#include "msg_outbox.h"

#include <string.h>

namespace om {
namespace mc {

OutboxStart outboxStart(Outbox& o, bool dm, uint8_t channel, const uint8_t* peer_pub,
                        const char* const* parts, int count, uint32_t now_ms, OutboxPushFn push, void* ctx) {
    if (o.active) return OutboxStart::Busy;
    if (parts == nullptr || push == nullptr || count < 1 || count > kOutboxMaxParts) return OutboxStart::Invalid;
    if (dm && peer_pub == nullptr) return OutboxStart::Invalid;

    // Built in place (not a second 1 KB local): this runs on the main task, whose stack is only 8 KB.
    o          = Outbox{};
    o.dm      = dm;
    o.channel = channel;
    if (dm) memcpy(o.peer, peer_pub, sizeof(o.peer));
    o.count = count;

    // Validate and copy EVERYTHING before touching the radio queue: an invalid part leaves no half-message
    // behind, and the caller still owns its text.
    for (int i = 0; i < count; ++i) {
        if (parts[i] == nullptr) {
            o = Outbox{};
            return OutboxStart::Invalid;
        }
        const size_t len = strlen(parts[i]);
        if (len == 0 || len > kMaxSplitPartBytes) {
            o = Outbox{};
            return OutboxStart::Invalid;
        }
        memcpy(o.part[i], parts[i], len + 1);
    }

    // All-or-none: part 1 must be accepted now. If not, nothing was sent and the composer keeps the text.
    o.active = true;
    o.next   = 0;
    o.due_ms = now_ms;
    if (!push(ctx, o.dm, o.channel, o.peer, o.part[0])) {
        o = Outbox{};
        return OutboxStart::Busy;
    }

    o.next = 1;
    if (o.next >= o.count) {
        o.active = false;   // a one-part message is complete at once
    } else {
        o.due_ms = now_ms + kOutboxGapMs;   // 1.8 s after part 1 was handed to the radio
    }
    return OutboxStart::Started;
}

OutboxPoll outboxPoll(const Outbox& o, uint32_t now_ms) {
    if (!o.active || o.next >= o.count) return OutboxPoll::None;
    if ((int32_t)(now_ms - o.due_ms) < 0) return OutboxPoll::None;
    return OutboxPoll::Send;
}

bool outboxSent(Outbox& o, uint32_t now_ms) {
    if (!o.active || o.next >= o.count) return false;
    ++o.next;
    o.waiting = false;
    if (o.next >= o.count) {
        o.active = false;
        o.due_ms = 0;
        return false;
    }
    o.due_ms = now_ms + kOutboxGapMs;
    return true;
}

bool outboxRefused(Outbox& o, uint32_t now_ms) {
    if (!o.active || o.next >= o.count) return false;
    if (!o.waiting) {
        o.waiting       = true;
        o.wait_since_ms = now_ms;
    }
    if ((uint32_t)(now_ms - o.wait_since_ms) >= kOutboxGiveUpMs) {
        o.active  = false;
        o.waiting = false;
        return true;
    }
    o.due_ms = now_ms + kOutboxRetryMs;   // retry the SAME part in 500 ms; nothing is dropped
    return false;
}

void unsentMessageText(char* out, size_t cap, int not_sent, int dm_pending) {
    if (out == nullptr || cap == 0) return;
    if (not_sent < 0) not_sent = 0;
    if (dm_pending < 0) dm_pending = 0;
    if (not_sent > 99) not_sent = 99;
    if (dm_pending > 99) dm_pending = 99;
    out[0] = '\0';
    if (not_sent > 0 && dm_pending > 0) {
        // S556 F1b: two different facts, one plain line, joined with ", " (no em dash).
        snprintf(out, cap, "%d message%s not sent yet, %d DM%s not confirmed yet", not_sent,
                 not_sent == 1 ? "" : "s", dm_pending, dm_pending == 1 ? "" : "s");
    } else if (not_sent > 0) {
        snprintf(out, cap, "%d message%s not sent yet", not_sent, not_sent == 1 ? "" : "s");
    } else if (dm_pending > 0) {
        snprintf(out, cap, "%d DM%s not confirmed yet", dm_pending, dm_pending == 1 ? "" : "s");
    }
}

}  // namespace mc
}  // namespace om
