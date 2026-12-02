// SPDX-License-Identifier: MIT
// S533 round R (R2): the channel and DM part limits, checked against the REAL builders.
//
// The arithmetic is OM's. These checks then build a worst-case part (the whole limit, with the longest 31-byte
// node name) and require buildPlain / buildScopedChannelText / dmCompose to accept it. ARMED: a limit one byte
// over the builder's real capacity fails here, not on the glass.
#include <stdio.h>
#include <string.h>

#include <initializer_list>

#include "channel_scope.h"
#include "dm_send.h"
#include "mc_crypto.h"
#include "mc_identity.h"
#include "mc_wire.h"
#include "msg_limits.h"
#include "msg_split.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

void fillName(char* out, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) out[i] = (char)('A' + (int)(i % 26));
    out[bytes] = '\0';
}

void fillText(char* out, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) out[i] = (char)('a' + (int)(i % 26));
    out[bytes] = '\0';
}

}  // namespace

int main() {
    // OM's formula at the three names the ticket names.
    CHECK(om::mc::channelPartLimit(0) == 148);
    CHECK(om::mc::channelPartLimit(8) == 140);
    CHECK(om::mc::channelPartLimit(31) == 117);
    CHECK(om::mc::dmPartLimit() == 158);

    // The longest legal node name is the worst channel case: 31 + 2 + 10 + 117 = 160.
    const size_t worst = om::mc::channelPartLimit(om::mc::kMaxNodeNameBytes);
    CHECK(worst == 117);
    printf("  limits channel: 0 -> 148, 8 -> 140, 31 -> 117; DM -> 158\n");

    // buildPlain must accept every possible channel part at 8 and 31 bytes of name. A zero-byte name is the
    // formula's boundary only: buildPlain refuses an empty sender (there is no such node), so it is pinned above.
    for (size_t name_bytes : {size_t{8}, size_t{31}}) {
        char sender[32];
        char text[om::mc::kMaxSplitPartBytes + 1];
        fillName(sender, name_bytes);
        const size_t limit = om::mc::channelPartLimit(name_bytes);
        fillText(text, limit);
        uint8_t plain[meshcore::kMaxPlain + 64];
        const size_t n = meshcore::buildPlain(plain, sizeof(plain), 1750000000u, sender, text);
        CHECK(n != 0);
        CHECK(n == 5 + name_bytes + 2 + limit);
        CHECK(n <= meshcore::kMaxPlain);
        g_checks++;
        if (n == 0 || n > meshcore::kMaxPlain) {
            ++g_failures;
            printf("FAIL buildPlain name=%u text=%u got %u\n", (unsigned)name_bytes, (unsigned)limit,
                   (unsigned)n);
        }
    }
    printf("  ok   buildPlain accepts 31-byte name + 117-byte part (%u <= %u plain bytes)\n",
           (unsigned)(5 + 31 + 2 + 117), (unsigned)meshcore::kMaxPlain);

    // buildScopedChannelText: the plain flood AND a scoped transport flood must both accept the same part. The
    // scoped form is 4 bytes longer, which is exactly what the 10-byte headroom is for.
    {
        meshcore::Channel ch;
        memset(&ch, 0, sizeof(ch));
        snprintf(ch.name, sizeof(ch.name), "test");
        for (size_t i = 0; i < sizeof(ch.secret); ++i) ch.secret[i] = (uint8_t)(i + 1);
        ch.hash = 0x42;

        char sender[32];
        char text[om::mc::kMaxSplitPartBytes + 1];
        fillName(sender, 31);
        fillText(text, worst);

        meshcore::ScopePlan unscoped{};
        uint8_t             frame[256];
        const size_t n1 = meshcore::buildScopedChannelText(ch, 1750000000u, sender, text,
                                                           meshcore::kFloodPathHashSize, unscoped, nullptr,
                                                           frame, sizeof(frame));
        CHECK(n1 != 0);

        meshcore::ScopePlan scoped{};
        scoped.mode   = meshcore::ScopeMode::Region;
        snprintf(scoped.region, sizeof(scoped.region), "si");
        const size_t n2 = meshcore::buildScopedChannelText(ch, 1750000000u, sender, text,
                                                           meshcore::kFloodPathHashSize, scoped, nullptr, frame,
                                                           sizeof(frame));
        CHECK(n2 != 0);
        CHECK(n2 <= sizeof(frame));
        printf("  ok   buildScopedChannelText accepts the 31+117 part: plain %u B, scoped %u B\n", (unsigned)n1,
               (unsigned)n2);
    }

    // dmCompose must accept a 158-byte part on the FIRST attempt, the LAST retry, a flood and the longest valid
    // direct path (32 x 2-byte hashes = 64 path bytes).
    {
        meshcore::Identity self;
        meshcore::Identity peer;
        uint8_t             seed[32];
        for (size_t i = 0; i < sizeof(seed); ++i) seed[i] = (uint8_t)i;
        CHECK(meshcore::identityFromSeed(self, seed));
        for (size_t i = 0; i < sizeof(seed); ++i) seed[i] = (uint8_t)(0x40 + i);
        CHECK(meshcore::identityFromSeed(peer, seed));

        uint8_t secret[meshcore::kSecretBytes];
        CHECK(meshcore::identitySharedSecret(self, peer.pub, secret));

        char text[om::mc::kMaxSplitPartBytes + 1];
        fillText(text, om::mc::dmPartLimit());
        CHECK(strlen(text) == 158);

        uint8_t path[meshcore::kMaxPath];
        for (size_t i = 0; i < sizeof(path); ++i) path[i] = (uint8_t)i;

        meshcore::DmComposed c;
        // attempt 0 flood (no route)
        CHECK(meshcore::dmCompose(self, peer.pub, secret, 1750000000u, 0, text, nullptr, 0, &c));
        CHECK(c.frame_len <= meshcore::kDmFrameBytes);
        printf("  ok   dmCompose accepts a 158-byte part (attempt 0 flood): %u B frame\n", (unsigned)c.frame_len);

        // attempt 3 is the last attempt whose text may exceed MAX_TEXT_LEN-2; 158 must still pass.
        CHECK(meshcore::dmCompose(self, peer.pub, secret, 1750000000u, 3, text, nullptr, 0, &c));
        CHECK(c.frame_len <= meshcore::kDmFrameBytes);

        // The longest valid direct path: hash_size 2 (path_len 0x40) with 32 hops -> 64 path bytes.
        const uint8_t out_path_len = (uint8_t)(((2 - 1) << 6) | 32);
        CHECK(meshcore::dmCompose(self, peer.pub, secret, 1750000000u, 0, text, path, out_path_len, &c));
        CHECK(!c.flood);
        CHECK(c.frame_len <= meshcore::kDmFrameBytes);
        printf("  ok   dmCompose accepts it direct on 64 path bytes: %u B <= %u\n", (unsigned)c.frame_len,
               (unsigned)meshcore::kDmFrameBytes);

        // ARMED against a 160-byte "limit": the same builder still takes it, but a RETRY past attempt 3 does
        // not (core/dm_send.cpp:35). A 160-byte part would therefore lose its last retries, which is why 158 is
        // the DM limit — proven here rather than assumed.
        char too_big[om::mc::kMaxSplitPartBytes + 2];
        fillText(too_big, 160);
        CHECK(meshcore::dmCompose(self, peer.pub, secret, 1750000000u, 3, too_big, nullptr, 0, &c));
        CHECK(!meshcore::dmCompose(self, peer.pub, secret, 1750000000u, 4, too_big, nullptr, 0, &c));
        printf("  armed 160-byte text: attempt 3 fits, attempt 4 refused (kMaxText-2 rule)\n");
    }

    printf("test_msg_limits: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
