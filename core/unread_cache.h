// SPDX-License-Identifier: MIT
// S530 round P (5): the unread cache. The main loop asks for the two totals on every pass; the answer
// can only change when a ring, a read-state seen point, or a contact row moved. Those three moved
// counters are the key, so the (now one-pass) count is not repeated for nothing.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mc_store.h"

namespace om {
namespace mc {

struct UnreadCache {
    bool     valid      = false;
    uint32_t msg_seq    = 0;
    uint32_t dm_seq     = 0;
    uint32_t rs_serial  = 0;
    uint32_t store_serial = 0;
    size_t   msg_count  = 0;
    size_t   dm_count   = 0;
    size_t   store_count = 0;
    size_t   channels   = 0;
    uint32_t ch         = 0;
    uint32_t dm         = 0;
    uint32_t recomputes = 0;   // test/telemetry only
};

inline void unreadTotalsCached(const MessageRing& r, const ReadState& rs, size_t channel_count, const DmRing& d,
                               const ContactStore& s, UnreadCache& c, uint32_t* channel_unread,
                               uint32_t* dm_unread) {
    const bool same = c.valid && c.msg_seq == r.next_seq && c.dm_seq == d.next_seq && c.rs_serial == rs.serial &&
                      c.store_serial == s.serial && c.msg_count == r.count && c.dm_count == d.count &&
                      c.store_count == s.count && c.channels == channel_count;
    if (!same) {
        unreadTotals(r, rs, channel_count, d, s, &c.ch, &c.dm);
        c.valid        = true;
        c.msg_seq      = r.next_seq;
        c.dm_seq       = d.next_seq;
        c.rs_serial    = rs.serial;
        c.store_serial = s.serial;
        c.msg_count    = r.count;
        c.dm_count     = d.count;
        c.store_count  = s.count;
        c.channels     = channel_count;
        ++c.recomputes;
    }
    if (channel_unread != nullptr) *channel_unread = c.ch;
    if (dm_unread != nullptr) *dm_unread = c.dm;
}

}  // namespace mc
}  // namespace om
