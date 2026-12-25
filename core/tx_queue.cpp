// SPDX-License-Identifier: MIT
#include "tx_queue.h"

#include <stdio.h>
#include <string.h>

namespace om {
namespace mc {

namespace {

void copyText(char* dst, size_t cap, const char* src) {
    if (dst == nullptr || cap == 0) return;
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, cap, "%s", src);   // always terminated, even when the text is longer than the slot
}

}  // namespace

bool TxQueue::pushText(uint8_t channel, const char* sender, const char* text, bool outbox_part) {
    if (text == nullptr || text[0] == '\0') return false;   // nothing to send is not a request
    if (full()) return false;                              // the caller keeps its text and says so
    TxRequest& r = q_[(head_ + len_) % kTxQueueCapacity];
    r            = TxRequest{};   // no stale text from an earlier request survives in the slot
    r.kind       = TxKind::Text;
    r.channel    = channel;
    r.outbox_part = outbox_part;
    copyText(r.sender, sizeof(r.sender), sender);
    copyText(r.text, sizeof(r.text), text);
    ++len_;
    return true;
}

bool TxQueue::pushAdvert(const char* sender, bool zero_hop, bool manual, bool share_position) {
    if (full()) return false;   // never: an advert does not displace anything, least of all a message
    TxRequest& r = q_[(head_ + len_) % kTxQueueCapacity];
    r            = TxRequest{};
    r.kind       = TxKind::Advert;
    r.advert_zero_hop       = zero_hop;
    r.advert_manual         = manual;
    r.advert_share_position = share_position;
    copyText(r.sender, sizeof(r.sender), sender);
    ++len_;
    return true;
}

bool TxQueue::pushFrame(TxKind kind, const uint8_t* frame, size_t len) {
    if (kind != TxKind::Frame) return false;   // this entry point is only for built frames
    if (frame == nullptr || len == 0 || len > kTxFrameBytes) return false;
    // S556 A-I1: a Frame uses the reserved slot, so four queued Texts never refuse an ACK / PATH return.
    if (frameFull()) return false;             // only a ring full of Frames refuses another one
    TxRequest& r = q_[(head_ + len_) % kTxQueueCapacity];
    r            = TxRequest{};                // no stale frame bytes survive in the slot
    r.kind       = TxKind::Frame;
    memcpy(r.frame, frame, len);
    r.frame_len  = len;
    ++len_;
    return true;
}

bool TxQueue::pop(TxRequest* out) {
    if (len_ == 0 || out == nullptr) return false;
    // S556 A-I1: the first Frame in the ring goes ahead of queued Texts (and Adverts); frames stay FIFO
    // among themselves. With no Frame this is the old FIFO pop at head_.
    size_t pick = 0;
    for (size_t i = 0; i < len_; ++i) {
        if (q_[(head_ + i) % kTxQueueCapacity].kind == TxKind::Frame) {
            pick = i;
            break;
        }
    }
    *out = q_[(head_ + pick) % kTxQueueCapacity];   // copied out by value: the slot is free for the next push
    for (size_t i = pick; i + 1 < len_; ++i) {
        q_[(head_ + i) % kTxQueueCapacity] = q_[(head_ + i + 1) % kTxQueueCapacity];
    }
    --len_;
    return true;
}

bool TxQueue::hasText() const {
    for (size_t i = 0; i < len_; i++) {
        if (q_[(head_ + i) % kTxQueueCapacity].kind == TxKind::Text) return true;
    }
    return false;
}

// S556 A-B6: the exact number of Text requests still waiting. Adverts and protocol frames are not messages.
size_t TxQueue::textCount() const {
    size_t n = 0;
    for (size_t i = 0; i < len_; i++) {
        if (q_[(head_ + i) % kTxQueueCapacity].kind == TxKind::Text) ++n;
    }
    return n;
}

// S556 F7-4: single-message Texts vs Texts that are parts of the draining split outbox.
size_t TxQueue::plainTextCount() const {
    size_t n = 0;
    for (size_t i = 0; i < len_; i++) {
        const TxRequest& r = q_[(head_ + i) % kTxQueueCapacity];
        if (r.kind == TxKind::Text && !r.outbox_part) ++n;
    }
    return n;
}

size_t TxQueue::outboxTextCount() const {
    size_t n = 0;
    for (size_t i = 0; i < len_; i++) {
        const TxRequest& r = q_[(head_ + i) % kTxQueueCapacity];
        if (r.kind == TxKind::Text && r.outbox_part) ++n;
    }
    return n;
}

// S556 A-I1: the four message slots are for Texts and Adverts; Frames use the separate reserved slot.
size_t TxQueue::ordinaryCount() const {
    size_t n = 0;
    for (size_t i = 0; i < len_; i++) {
        if (q_[(head_ + i) % kTxQueueCapacity].kind != TxKind::Frame) ++n;
    }
    return n;
}

bool TxQueue::full() const {
    return len_ == kTxQueueCapacity || ordinaryCount() >= kTxQueueSlots;
}

}  // namespace mc
}  // namespace om
