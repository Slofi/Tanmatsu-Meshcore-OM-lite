// SPDX-License-Identifier: MIT
// The send queue's RULES (S513): what a send request is, and the order/limits a queue of them keeps.
//
// Why this is not just "a variable": the radio has ONE owner (the radio task), and a key handler on the main task
// can produce requests faster than the air can carry them (a 50-byte frame at SF8 / 62.5 kHz is about half a
// second). S501's single `g_pending` slot let the main task write the very buffer the radio task was reading, and
// a second request silently REPLACED the first — a message could vanish after the composer had already cleared.
//
// The rules, in one place so the host tests test the code the device runs:
//   · capacity is FOUR Text/Advert requests; the fifth is refused (never a replacement, never a drop of an
//     older one);
//   · S556 A-I1: ONE EXTRA slot is reserved for TxKind::Frame (a DM ACK, a PATH return, a DM attempt). A
//     frame built from a packet that just arrived cannot be retried by its sender the way a text can, so it
//     is accepted even while all four message slots are full, and pop() sends a Frame ahead of queued
//     Texts. Text order is unchanged; an advert keeps its own refusal rule;
//   · order among Texts (and Adverts) is FIFO, so a burst is sent in the order it was typed;
//   · a request is COPIED BY VALUE (channel, sender, text), so the caller's buffer is its own again the moment
//     pushText() returns and the radio task can read the copy safely;
//   · an advert NEVER displaces a queued text, and the schedule may ask hasText() before spending a slot on an
//     advert at all.
//
// Device glue (main/mc_link.cpp) puts a mutex around this ring so two tasks can push/pop; the ring itself stays
// free of FreeRTOS so the same logic is exercised on the host.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace mc {

constexpr size_t kTxQueueSlots = 4;          // Text/Advert slots (the S513 four-message capacity)
constexpr size_t kTxQueueFrameSlots = 1;     // S556 A-I1: the reserve that keeps reply Frames accepted
constexpr size_t kTxQueueCapacity = kTxQueueSlots + kTxQueueFrameSlots;
constexpr size_t kTxSenderBytes = 32;
constexpr size_t kTxTextBytes   = 200;
constexpr size_t kTxFrameBytes  = 256;   // one complete MeshCore frame (the radio's own packet buffer)

// S513/EST-434: Frame = an already-built reply (a DM ACK or a path return). It is built on the RADIO task from a
// packet that just arrived, but even that task must not transmit from its receive path — it queues the frame and
// `serviceRequests()` (the one owner of the radio) sends it. Storing whole frames also means the queue never
// needs the keys or the contact table again.
enum class TxKind : uint8_t { Text = 0, Advert = 1, Frame = 2 };

// One request, complete in itself: nothing points back at a caller's buffer.
struct TxRequest {
    TxKind  kind    = TxKind::Text;
    uint8_t channel = 0;                      // which channel a text goes to (ignored for an advert)
    bool    outbox_part = false;              // S556 F7-4: a part of the draining split outbox, not a whole message
    char    sender[kTxSenderBytes] = {0};     // the node's own name, copied in at push time
    char    text[kTxTextBytes]     = {0};     // the message body (empty for an advert)
    uint8_t frame[kTxFrameBytes]   = {0};     // kind == Frame: the complete frame to transmit
    size_t  frame_len              = 0;
    // S526 rC: the advert's three independent choices. They are snapshotted at PUSH time (the queue is the
    // request), so a setting changed while the frame waits cannot change what this request means.
    bool    advert_zero_hop        = false;   // Local (Mesh::sendZeroHop wire form) vs Flood
    bool    advert_manual          = false;   // the 'a' sheet (notice says Local/Flood), not the schedule
    bool    advert_share_position  = false;   // the Settings toggle was ON when this was queued
};

class TxQueue {
  public:
    // A text for channel `channel`. False when the queue is full (the caller keeps its text) or the arguments are
    // not a message. Never replaces a queued request. S556 F7-4: `outbox_part` marks a split part so the
    // goodbye/confirm count can count the split message ONCE, never one per part.
    bool pushText(uint8_t channel, const char* sender, const char* text, bool outbox_part = false);

    // An advert. False when the queue is full: an advert is never allowed to push a message out of the way.
    // The defaults are today's flood/automatic/no-position request, so older callers keep their meaning.
    bool pushAdvert(const char* sender, bool zero_hop = false, bool manual = false,
                    bool share_position = false);

    // An already-built frame (a DM ACK / path return). False when the queue is full, the kind is not Frame, or
    // the length is zero / larger than kTxFrameBytes. The frame is COPIED: the caller's buffer is free at once.
    bool pushFrame(TxKind kind, const uint8_t* frame, size_t len);

    // The next request, removed from the queue. S556 A-I1: a Frame goes first (FIFO among frames); otherwise
    // the oldest request, so Texts keep their typed order. False when the queue is empty.
    bool pop(TxRequest* out);

    // A text is waiting: the advert schedule uses this to stay out of the way of what the user typed.
    bool hasText() const;
    // S556 A-B6: how many Text requests are still waiting (the goodbye screen's "not sent yet" count).
    size_t textCount() const;
    // S556 F7-4: Text requests split into single messages and parts of the draining split outbox, so the
    // count can treat one split message as one message no matter how many of its parts are queued.
    size_t plainTextCount() const;
    size_t outboxTextCount() const;
    bool empty() const { return len_ == 0; }
    // No Text or Advert fits (all four ordinary slots are taken, or the whole ring is full).
    bool full() const;
    // S556 A-I1: no Frame fits even in the reserved slot.
    bool frameFull() const { return len_ == kTxQueueCapacity; }
    size_t size() const { return len_; }
    void clear() { head_ = 0; len_ = 0; }

  private:
    size_t    ordinaryCount() const;   // Texts + Adverts in the ring
    TxRequest q_[kTxQueueCapacity];
    size_t    head_ = 0;   // index of the oldest request
    size_t    len_  = 0;   // how many are in the ring
};

}  // namespace mc
}  // namespace om
