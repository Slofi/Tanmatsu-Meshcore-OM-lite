// SPDX-License-Identifier: MIT
// S524 round 5: the HEARD ring — the last 200 transmissions the radio decoded, for the Map page's panel.
//
// What this is, in OverMesh's shape: OM's passive layer is "every packet the radio demodulated", with a
// 200-entry in-memory cap and a 24 h age rule. A row is a COPY of the facts the RX path already has (the frame's
// path hashes, kind, signal); it owns no pointers and is never a second source of truth for a message.
//
// Where it lives: the ring is allocated through the same hook as the contact table and the message pools
// (PSRAM on the device, malloc on the host), never a static array in internal RAM. main/mc_link.cpp installs
// the hook before its global is built.
//
// The rules that matter and are host-tested:
//   · a duplicate (same frame fingerprint) bumps `copies` on the row it already has — it never adds a second row;
//   · our own echo is not a row at all (the CALLER decides that: the seen ring knows which frame was ours);
//   · a row older than 24 h is dropped when a new one is pushed;
//   · the filtered view is newest first, and the default view is messages + DMs + adverts only.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>   // memcpy in the inline rxLogAnnotateSender

namespace om {
namespace mc {

constexpr size_t   kRxLogCap    = 200;              // OM's own in-memory limit
constexpr size_t   kRxRowPath   = 64;               // MeshCore's kMaxPath
// S556 B-5: MeshCore's kMaxNameChars is 31 (mc_wire.h:38) and contact names are up to 23 + NUL
// (mc_store.h kNameBytes = 24). The old 20-byte field cut a legal sender name, and the HEARD
// sender lookup compares the full name, so the row lost its sender. 32 = 31 + NUL.
constexpr size_t   kRxLabelBytes = 32;              // the row's own label field
constexpr uint32_t kRxMaxAgeS   = 24u * 3600u;      // the passive store's 24 h rule

// The row's coarse kind. The panel colours by this, not by the 11 payload types: 11 colours on 200 px is noise.
enum class RxKind : uint8_t { Other = 0, Msg = 1, Dm = 2, Advert = 3 };

inline bool rxKindIsMessage(uint8_t kind) {
    return kind == (uint8_t)RxKind::Msg || kind == (uint8_t)RxKind::Dm || kind == (uint8_t)RxKind::Advert;
}

struct RxRow {
    uint32_t local_ts = 0;          // OUR clock when heard (ordering + the panel's HH:MM)
    uint32_t fp = 0;                // frameFingerprint: the duplicate key
    uint8_t  type = 0;              // meshcore payload type
    uint8_t  route = 0;             // mc::RouteType as a byte
    uint8_t  hops = 0;              // hash_count (0 = direct)
    uint8_t  hash_size = 0;         // 1..3, 0 = unknown
    uint8_t  path_bytes = 0;        // <= kRxRowPath
    uint8_t  path[kRxRowPath] = {0};// as received, last hash nearest us
    int8_t   signal_dbm = 0;        // S524 signal, 0 = unknown
    int16_t  snr_x10 = 0;
    uint8_t  copies = 1;            // total copies heard, 1 = the row itself only
    uint8_t  kind = (uint8_t)RxKind::Other;
    char     label[kRxLabelBytes] = {0};
    // S556 B-I4: the sender's public-key prefix when the frame proved a key (DM peer, advert signer).
    // 0 = none (a group text carries only its self-declared sender name). The sender lookup uses this
    // before the label, so a contact rename or a new contact with the old name cannot re-point the row.
    uint8_t  sender_key[4] = {0};
    uint8_t  sender_key_len = 0;
};

using RxMemAlloc = void* (*)(size_t bytes);
using RxMemFree  = void (*)(void* p);
// Device: main/mc_link.cpp points this at the SAME PSRAM pair as setContactAlloc. Host: the default malloc.
void setRxLogAlloc(RxMemAlloc alloc_fn, RxMemFree free_fn);

// An allocated ring, oldest first (logical index 0 is the oldest retained row). Never copied: the device has
// exactly one, and a copy would share the allocation.
struct RxLog {
    RxRow*  rows  = nullptr;
    size_t  cap   = 0;          // slots `rows` can hold; 0 = allocation failed
    size_t  count = 0;          // live rows, oldest first
    size_t  head  = 0;          // physical slot of logical row 0
    uint32_t rev  = 0;          // bumped on every visible change, so the main task can repaint

    RxLog();
    ~RxLog();
    RxLog(const RxLog&)            = delete;
    RxLog& operator=(const RxLog&) = delete;
};

// Push one decoded, non-duplicate frame. A duplicate fingerprint bumps `copies` and keeps the row (returns
// false). Expired rows (older than kRxMaxAgeS) are dropped first. Returns true when a row was added.
bool rxLogPush(RxLog& l, const RxRow& row, uint32_t now);

// A dropped duplicate: find by fingerprint and bump copies (cap 255). False when the row is gone.
bool rxLogNoteCopy(RxLog& l, uint32_t fp);

// The branch that decoded the payload names it: kind + sender label. False when the row is gone.
bool rxLogAnnotate(RxLog& l, uint32_t fp, uint8_t kind, const char* label);

// Our own advert came back (detected AFTER decode by the pub-key compare): the row pushed at the top must go.
bool rxLogRemove(RxLog& l, uint32_t fp);

// Logical access (0 = oldest retained).
const RxRow* rxLogAt(const RxLog& l, size_t i);
RxRow*       rxLogAt(RxLog& l, size_t i);

// Find a row by fingerprint; true and its logical index when found.
bool rxLogFind(const RxLog& l, uint32_t fp, size_t* out_index);

// S556 B-I4: annotate a row whose sender key was VERIFIED (DM peer, advert signer). The key prefix
// (1..4 bytes) is kept beside the display label; false when the row is gone. A group text has no
// key on the wire and keeps using rxLogAnnotate()'s name only.
inline bool rxLogAnnotateSender(RxLog& l, uint32_t fp, uint8_t kind, const char* label,
                                const uint8_t* key, uint8_t key_len) {
    if (!rxLogAnnotate(l, fp, kind, label)) return false;
    size_t idx = 0;
    if (!rxLogFind(l, fp, &idx)) return false;
    RxRow* r = rxLogAt(l, idx);
    if (r == nullptr) return false;
    if (key != nullptr && key_len > 0) {
        if (key_len > sizeof(r->sender_key)) key_len = (uint8_t)sizeof(r->sender_key);
        memcpy(r->sender_key, key, key_len);
        r->sender_key_len = key_len;
    } else {
        r->sender_key_len = 0;
    }
    return true;
}

// The filtered view: messages + DMs + adverts by default, every kind when `all`. Newest first. These three are
// the whole panel's read API — the page never walks the ring's physical slots.
size_t rxLogViewCount(const RxLog& l, bool all);
int    rxLogViewIndex(const RxLog& l, bool all, size_t n);   // logical index of the nth match, -1 = none

// S524 r6: keep the HEARD panel's box on a TRANSMISSION, not on a view slot. `fps` is the current newest-first
// view's fingerprints; `fp` is the selected transmission's. Returns its index when it is still in the view,
// otherwise the previous index clamped into 0..count-1 (the nearest row when the ring evicted it). Pure, so the
// "a packet arriving must not move the box" rule is a host test.
int rxLogSelIndexForFp(const uint32_t* fps, int count, uint32_t fp, int prev_index);

// S526 rA: the panel may have NOTHING selected (fp == 0). This answers the one question the resync must ask
// instead of clamping to a neighbour: WHERE is that transmission now? -1 = it left the ring -> the panel falls to
// "nothing selected", never to the row that slid into its slot. fp == 0 is always -1.
int rxLogIndexForFp(const uint32_t* fps, int count, uint32_t fp);

size_t rxLogBytes();

// S524 r7: the HEARD panel's short name for a MeshCore payload type (Packet.h): REQ, RESP, DM, ACK, ADV, MSG,
// GDATA, ANON, PATH, TRACE, MULTI, CTRL, RAW. Any other value is its two uppercase hex digits (e.g. "0E").
// `out` must hold at least 6 bytes ("TRACE" plus NUL). Pure, so every listed type is a host test.
void rxTypeTag(uint8_t type, char out[8]);

}  // namespace mc
}  // namespace om
