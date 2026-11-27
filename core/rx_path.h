// SPDX-License-Identifier: MIT
// S524 round 5: hash -> positioned contact resolution for a heard transmission's path.
//
// The rule is OverMesh's whole-route resolver, ported to what this board knows:
//   · candidates are contacts whose FULL key starts with the hop hash and that carry a verified position;
//   · repeaters (NodeType::Repeater) are preferred: when any exist they are the only candidates;
//   · consecutive hops are linked with a cost of km, and a leg over 80 km costs km + 500 + 4*(km-80);
//   · another whole-route choice within 12 km of the best one makes that hop AMBIGUOUS (drawn hollow);
//   · a hop with no positioned candidate is a GAP (drawn as a break, never guessed).
//
// The NAME follows core/chat_meta.cpp::pathHopLabel's honesty: a name only when exactly one full-key contact
// starts with the hash, else the lowercase hex. Two matching keys name nobody.
//
// There is deliberately no own-position anchor: this board has no GPS yet, so a path is drawn hop to hop. The
// sender end is a separate question (DM peer / advert signer / a channel sender whose name is unique) and is
// answered by rxPathSenderNode().
#pragma once

#include <stdint.h>

#include "mc_store.h"

namespace om {
namespace mc {

constexpr int kRxPathMaxHops = 8;    // MeshCore's kMaxPathHops (mc_store.h)
constexpr int kRxPathMaxCand = 8;    // per hop; a bounded matrix, never a stack-sized table
constexpr int kRxHopLabelBytes = 24;
constexpr double kRxPathMaxLinkKm = 80.0;
constexpr double kRxPathPenaltyKm = 500.0;
constexpr double kRxPathPenaltyPerKm = 4.0;
constexpr double kRxPathAmbiguousKm = 12.0;

struct RxPathHop {
    uint8_t hash[3] = {0};
    uint8_t len     = 0;
    int     node    = -1;      // contact row, -1 = unresolved (a gap)
    bool    ambiguous = false; // another route within 12 km: draw hollow
    char    label[kRxHopLabelBytes] = {0};
};

struct RxPathResult {
    uint8_t count   = 0;   // hashes in the packet
    uint8_t placed  = 0;   // hops a contact+Y was found for
    bool    partial = false;
    RxPathHop hop[kRxPathMaxHops];
};

// Resolve `hops` hashes of `hash_size` bytes from `path`. False when the inputs are unusable (then the result is
// empty and the caller draws nothing); true otherwise, including a partial result.
bool resolveRxPath(const ContactStore& s, const uint8_t* path, uint8_t hops, uint8_t hash_size,
                   RxPathResult* out);

// The sender end, when the store can prove it: exactly ONE complete-key contact with this exact name. Empty
// names, no match and two matches all answer -1 (the same "never guess" rule as pathHopLabel).
int rxPathSenderNode(const ContactStore& s, const char* name);

// The link cost the DP minimises. Exposed for the host test's exact 80 km boundary.
double rxPathLinkCostKm(double km);

}  // namespace mc
}  // namespace om
