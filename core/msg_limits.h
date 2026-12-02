// SPDX-License-Identifier: MIT
// S533 round R (R2): the byte limits one PART may use on the Tanmatsu.
//
// Full OverMesh computes a channel's limit as MAX_TEXT_LEN - bytes(node name) - 2 - 10:
//   · 2  = the ": " buildPlain puts between the sender and the text;
//   · 10 = the headroom a scoped flood's transport codes need, kept identical to OM so a part that fits on
//          this device also fits through its scopes.
// A DM part is 158, not 160: core/dm_send.cpp:35 refuses a retry past attempt 3 for text over kMaxText - 2,
// so a 160-byte part would lose its last retries.
//
// Pure arithmetic; the host test pins 0/8/31-byte node names and then proves every worst-case part is accepted
// by the real builders (buildPlain, buildScopedChannelText and dmCompose).
#pragma once

#include <stddef.h>

#include "mc_wire.h"

namespace om {
namespace mc {

constexpr size_t kMaxMessageBytes        = meshcore::kMaxText;   // 160
constexpr size_t kDmPartBytes            = kMaxMessageBytes - 2; // 158
constexpr size_t kChannelNameOverhead    = 2;                    // ": "
constexpr size_t kChannelScopeHeadroom   = 10;                   // scoped-flood headroom
constexpr size_t kMaxNodeNameBytes       = meshcore::kMaxNameChars;   // 31

// OM's _mcActiveMsgLimit / _mc_channel_msg_limit, with the node name's BYTE count (UTF-8, not characters).
constexpr size_t channelPartLimit(size_t node_name_bytes) {
    const size_t used = node_name_bytes + kChannelNameOverhead + kChannelScopeHeadroom;
    return used >= kMaxMessageBytes ? 0 : kMaxMessageBytes - used;
}

constexpr size_t dmPartLimit() { return kDmPartBytes; }

}  // namespace mc
}  // namespace om
