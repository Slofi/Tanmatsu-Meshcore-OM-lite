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
// S525 r4: this board still has no GPS, but the user may set a MANUAL "My position" (core/my_position.h). When
// `have_me` is passed, it is the END anchor of the whole-route cost: the last hop is the one nearest us, so a
// hash with two candidate repeaters resolves to the one on this side. Without it the resolver is exactly the
// old one (hops linked to each other) — the sender end remains a separate question answered by
// rxPathSenderNode(). A hand-typed position never leaves the board.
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
// `have_me` + `me_lat_e6`/`me_lon_e6`: the manual own position as the END anchor of the last hop's cost.
// Defaults are "no own position", byte-for-byte the old behaviour for every existing caller.
bool resolveRxPath(const ContactStore& s, const uint8_t* path, uint8_t hops, uint8_t hash_size,
                   RxPathResult* out, bool have_me = false, int32_t me_lat_e6 = 0, int32_t me_lon_e6 = 0);

// The sender end, when the store can prove it. S556 B-I4: a row whose sender key was verified (DM peer,
// advert signer) resolves by that key prefix ONLY, so a rename or a new contact reusing the old name cannot
// re-point it. A row without a key (a group text names its sender on the wire) resolves by exact name:
// exactly ONE complete-key contact with that name; no match and two matches answer -1.
int rxPathSenderNode(const ContactStore& s, const uint8_t* key_prefix, uint8_t key_len, const char* name);
int rxPathSenderNode(const ContactStore& s, const char* name);

// The link cost the DP minimises. Exposed for the host test's exact 80 km boundary.
double rxPathLinkCostKm(double km);

}  // namespace mc
}  // namespace om
