// SPDX-License-Identifier: MIT
#include "rx_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mc_dm.h"     // kTypeTxtMsg/kTypeAck/kTypePath
#include "mc_wire.h"   // the other PAYLOAD_TYPE_* names

namespace om {
namespace mc {
namespace {

RxMemAlloc g_rx_alloc = nullptr;
RxMemFree  g_rx_free  = nullptr;

void* rxAlloc(size_t bytes) {
    if (g_rx_alloc != nullptr) return g_rx_alloc(bytes);
    return malloc(bytes);
}

void rxFree(void* p) {
    if (p == nullptr) return;
    if (g_rx_free != nullptr) g_rx_free(p);
    else free(p);
}

size_t phys(const RxLog& l, size_t logical) { return (l.head + logical) % l.cap; }

bool rowExpired(const RxRow& r, uint32_t now) {
    // Unsigned subtraction is the wrap-safe age. A row stamped in the "future" (a clock step) is kept: never
    // drop something because our own clock moved backwards.
    return r.local_ts != 0 && (uint32_t)(now - r.local_ts) > kRxMaxAgeS;
}

void bumpRev(RxLog& l) { ++l.rev; }

}  // namespace

void setRxLogAlloc(RxMemAlloc alloc_fn, RxMemFree free_fn) {
    g_rx_alloc = alloc_fn;
    g_rx_free  = free_fn;
}

RxLog::RxLog() {
    rows = static_cast<RxRow*>(rxAlloc(kRxLogCap * sizeof(RxRow)));
    cap  = (rows != nullptr) ? kRxLogCap : 0;
}

RxLog::~RxLog() {
    rxFree(rows);
    rows  = nullptr;
    cap   = 0;
    count = 0;
    head  = 0;
}

size_t rxLogBytes() { return kRxLogCap * sizeof(RxRow); }

bool rxLogPush(RxLog& l, const RxRow& row, uint32_t now) {
    if (l.rows == nullptr || l.cap == 0) return false;

    // A duplicate never adds a row: the frame fingerprint is the identity, and the path is not part of it (a
    // repeater's copy has one more hash but the same payload). The newest row is the one that arrived first.
    for (size_t i = 0; i < l.count; ++i) {
        RxRow& r = l.rows[phys(l, i)];
        if (row.fp != 0 && r.fp == row.fp) {
            if (r.copies < 255) ++r.copies;
            bumpRev(l);
            return false;
        }
    }

    // 24 h, at push time, exactly like the passive store. Normally only the oldest row can be expired; the loop
    // copes with a clock step that left a newer row behind an old one.
    while (l.count > 0) {
        RxRow& oldest = l.rows[l.head];
        if (!rowExpired(oldest, now)) break;
        l.head = (l.head + 1) % l.cap;
        --l.count;
    }
    // (The eviction below is the cap, not the age rule.)

    if (l.count == l.cap) {
        l.head = (l.head + 1) % l.cap;
        --l.count;
    }

    const size_t slot = phys(l, l.count);
    l.rows[slot]      = row;
    if (l.rows[slot].path_bytes > kRxRowPath) l.rows[slot].path_bytes = 0;
    if (l.rows[slot].copies == 0) l.rows[slot].copies = 1;
    ++l.count;
    bumpRev(l);
    return true;
}

bool rxLogNoteCopy(RxLog& l, uint32_t fp) {
    if (fp == 0 || l.rows == nullptr) return false;
    for (size_t i = 0; i < l.count; ++i) {
        RxRow& r = l.rows[phys(l, i)];
        if (r.fp != fp) continue;
        if (r.copies < 255) ++r.copies;
        bumpRev(l);
        return true;
    }
    return false;
}

bool rxLogAnnotate(RxLog& l, uint32_t fp, uint8_t kind, const char* label) {
    if (fp == 0 || l.rows == nullptr) return false;
    for (size_t i = 0; i < l.count; ++i) {
        RxRow& r = l.rows[phys(l, i)];
        if (r.fp != fp) continue;
        r.kind = kind;
        if (label != nullptr) {
            snprintf(r.label, sizeof(r.label), "%s", label);
        } else {
            r.label[0] = '\0';
        }
        bumpRev(l);
        return true;
    }
    return false;
}

bool rxLogRemove(RxLog& l, uint32_t fp) {
    if (fp == 0 || l.rows == nullptr) return false;
    for (size_t i = 0; i < l.count; ++i) {
        if (l.rows[phys(l, i)].fp != fp) continue;
        // Compact the newer rows down one logical slot. At most 200 rows; this is a rare own-echo case.
        for (size_t j = i; j + 1 < l.count; ++j) {
            l.rows[phys(l, j)] = l.rows[phys(l, j + 1)];
        }
        --l.count;
        bumpRev(l);
        return true;
    }
    return false;
}

const RxRow* rxLogAt(const RxLog& l, size_t i) {
    if (l.rows == nullptr || i >= l.count) return nullptr;
    return &l.rows[phys(l, i)];
}

RxRow* rxLogAt(RxLog& l, size_t i) {
    if (l.rows == nullptr || i >= l.count) return nullptr;
    return &l.rows[phys(l, i)];
}

bool rxLogFind(const RxLog& l, uint32_t fp, size_t* out_index) {
    if (fp == 0 || l.rows == nullptr) return false;
    for (size_t i = 0; i < l.count; ++i) {
        if (l.rows[phys(l, i)].fp != fp) continue;
        if (out_index != nullptr) *out_index = i;
        return true;
    }
    return false;
}

size_t rxLogViewCount(const RxLog& l, bool all) {
    if (l.rows == nullptr) return 0;
    size_t n = 0;
    for (size_t i = 0; i < l.count; ++i) {
        const RxRow& r = l.rows[phys(l, i)];
        if (all || rxKindIsMessage(r.kind)) ++n;
    }
    return n;
}

int rxLogViewIndex(const RxLog& l, bool all, size_t n) {
    if (l.rows == nullptr) return -1;
    // Newest first: a live logical index, so the caller reads the row with rxLogAt().
    for (size_t back = l.count; back > 0; --back) {
        const size_t i = back - 1;
        const RxRow& r = l.rows[phys(l, i)];
        if (!all && !rxKindIsMessage(r.kind)) continue;
        if (n == 0) return (int)i;
        --n;
    }
    return -1;
}

int rxLogSelIndexForFp(const uint32_t* fps, int count, uint32_t fp, int prev_index) {
    if (count <= 0) return 0;
    if (fps != nullptr && fp != 0) {
        for (int i = 0; i < count; ++i) {
            if (fps[i] == fp) return i;   // the same TRANSMISSION, wherever the newest-first order put it now
        }
    }
    // The row left the ring (or there is no selection yet): the nearest slot, never a value the panel would clamp.
    if (prev_index < 0) return 0;
    if (prev_index >= count) return count - 1;
    return prev_index;
}

int rxLogIndexForFp(const uint32_t* fps, int count, uint32_t fp) {
    if (fps == nullptr || fp == 0) return -1;
    for (int i = 0; i < count; ++i) {
        if (fps[i] == fp) return i;
    }
    return -1;
}

void rxTypeTag(uint8_t type, char out[8]) {
    if (out == nullptr) return;
    const char* tag = nullptr;
    switch (type) {
        case meshcore::kTypeReq: tag = "REQ"; break;
        case meshcore::kTypeResponse: tag = "RESP"; break;
        case meshcore::kTypeTxtMsg: tag = "DM"; break;
        case meshcore::kTypeAck: tag = "ACK"; break;
        case meshcore::kTypeAdvert: tag = "ADV"; break;
        case meshcore::kTypeGrpTxt: tag = "MSG"; break;
        case meshcore::kTypeGrpData: tag = "GDATA"; break;
        case meshcore::kTypeAnonReq: tag = "ANON"; break;
        case meshcore::kTypePath: tag = "PATH"; break;
        case meshcore::kTypeTrace: tag = "TRACE"; break;
        case meshcore::kTypeMultipart: tag = "MULTI"; break;
        case meshcore::kTypeControl: tag = "CTRL"; break;
        case meshcore::kTypeRawCustom: tag = "RAW"; break;
        default: break;
    }
    if (tag != nullptr) snprintf(out, 8, "%s", tag);
    else snprintf(out, 8, "%02X", (unsigned)type);
}

}  // namespace mc
}  // namespace om
