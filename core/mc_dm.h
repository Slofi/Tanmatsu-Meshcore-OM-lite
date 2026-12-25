// SPDX-License-Identifier: MIT
// Direct messages (TXT_MSG), portable: open against a contact list, and the two frames that answer one.
//
// Every rule below is a port of the L2's own MeshCore library, read in S513/EST-433:
//   · packet layout and receive (Mesh.cpp:133-205):
//         payload = dest_hash(1) src_hash(1) MAC(2) ciphertext
//     accepted only when dest_hash == our pub_key[0]; EVERY contact whose pub_key[0] == src_hash is tried
//     and the 2-byte MAC decides; the first that opens wins ("first packet wins", Mesh.cpp:143);
//   · shared secret (Identity.cpp:155): ed25519_key_exchange(their_pub, our_prv), i.e. the vendored
//     core/ed25519/key_exchange.c — the same X25519 every other MeshCore node computes;
//   · MAC-then-decrypt (Utils.cpp), reusing mc_wire's helpers: the 32-byte secret keys an HMAC-SHA256 over the
//     ciphertext, and AES-128-ECB uses its first 16 bytes;
//   · plaintext (helpers/BaseChatMesh.cpp:222-270): ts(4, little-endian), flags, text. txt_type = flags >> 2,
//     attempt = flags & 3. Only TXT_TYPE_PLAIN is shown; the others are reported and NOT acknowledged;
//   · the 6-byte ACK (BaseChatMesh.cpp:244-248): sha256(data[0 .. 5+text_len) || SENDER pub)[0..3],
//     byte 4 = the extended attempt byte (data[5+text_len+1]), byte 5 = random;
//   · createPathReturn (Mesh.cpp:448-486) on a FLOOD arrival, createAck (Mesh.cpp:560-573) on a DIRECT one.
//
// Nothing here allocates, and every length that came off the air is checked before it is used: the parser is in
// the ASan stage of test/host/run.sh (the S513 advert overflow is the reason).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mc_identity.h"
#include "mc_wire.h"

namespace meshcore {

// Payload types (Packet.h:21-27). Route bits have ONE home now: mc_wire.h's kRouteDirect/kRouteFlood
// (S526 rC moved the duplicate here so the advert's zero-hop frame and a DM's direct frame cannot disagree).
constexpr uint8_t kTypeTxtMsg   = 0x02;
constexpr uint8_t kTypeAck      = 0x03;
constexpr uint8_t kTypePath     = 0x08;

// helpers/BaseChatMesh: txt types live in the top 6 bits of the flags byte.
// helpers/TxtDataHelpers.h:6-9: PLAIN 0, CLI_DATA 1, SIGNED_PLAIN 2, CLI_COMMAND 3. (S516, Claude review: CLI_COMMAND
// was 2 here, which is SIGNED_PLAIN, a room server's message; it was unused until EST-472's classifier.)
constexpr uint8_t kTxtTypeCliData     = 1;
constexpr uint8_t kTxtTypeSignedPlain = 2;
constexpr uint8_t kTxtTypeCliCommand  = 3;

// S516/EST-472 item 5: a TXT_MSG of a CLI type is REPEATER TRAFFIC, never a person's DM. rptr_link consumes the
// logged-in repeater's answers before this code; this classifier is the second door: if such a text still reaches
// the DM path (not logged in, a late answer, a contact repeater), it must be dropped, not shown — otherwise it
// raises a DM thread, a new-message pop-up and an unread dot for what is a CLI answer.
inline bool isRepeaterCliText(uint8_t txt_type) {
    return txt_type == kTxtTypeCliData || txt_type == kTxtTypeCliCommand;
}

constexpr size_t kAckBytes     = 6;   // BaseChatMesh.cpp:244-248 (PLAIN; SIGNED_PLAIN sends only 4)
constexpr size_t kPathHashSize = 1;   // PATH_HASH_SIZE (MeshCore.h:18), the dest/src hashes in the payload

// One opened TXT_MSG. `peer` is the index into the caller's contact array, never a hash (two contacts can share
// one first byte, and the MAC is what tells them apart).
struct DmMessage {
    int      peer      = -1;
    uint32_t timestamp = 0;
    uint8_t  txt_type  = 0;
    uint8_t  attempt   = 0;
    uint16_t text_len  = 0;
    char     text[kMaxText + 1] = {0};
    // S525: SIGNED_PLAIN only — the author's 4-byte public-key prefix, plain[5..8]. The peer we opened against is
    // the ROOM SERVER; the person who wrote the line is named by these bytes (BaseChatMesh.cpp:293).
    bool     author_valid = false;
    uint8_t  author[4] = {0};
    // Valid for TXT_TYPE_PLAIN and TXT_TYPE_SIGNED_PLAIN, the two types MeshCore acknowledges
    // (BaseChatMesh.cpp:244-256 and :295-305). `ack_len` is 6 for PLAIN, 4 for SIGNED_PLAIN.
    bool     ack_valid = false;
    uint8_t  ack_len   = 0;
    uint8_t  ack[kAckBytes] = {0};
};

// True when a signed-plain author prefix is OUR OWN key: the room server echoing back a line we sent. The caller
// can then skip the new-incoming-line path (we store our own posts once, on send).
inline bool dmAuthorIsSelf(const uint8_t author[4], const uint8_t self_pub[kPubKeyBytes]) {
    return author != nullptr && self_pub != nullptr &&
           author[0] == self_pub[0] && author[1] == self_pub[1] && author[2] == self_pub[2] &&
           author[3] == self_pub[3];
}

// Open a TXT_MSG frame against `peer_count` contacts packed as 32-byte public keys (`peer_pubs + 32*i`).
// False when: the frame is not TXT_MSG, dest_hash is not ours, no contact with that src_hash exists, or no MAC
// matches. `random_byte` is ACK byte 5; it is a parameter so the host test can pin it (the device passes
// esp_random()).
bool dmOpen(const Identity& self, const View& pkt, const uint8_t* peer_pubs, size_t peer_count,
            uint8_t random_byte, DmMessage* out);

// The ACK of a DIRECT arrival, as BaseChatMesh::sendAckTo (BaseChatMesh.cpp:43-58) sends it:
//   · `out_path` nullptr = the contact's route is still OUT_PATH_UNKNOWN (we do not store PATH packets yet):
//     upstream then sends createAck() as a FLOOD (Mesh.cpp:560-573 + sendFloodScoped), so the frame is
//         header (ACK << 2) | flood, path_len 0x40 (2-byte hashes, count 0), payload = the ACK bytes.
//   · otherwise `out_path_len` is the contact's stored path_len byte (hash mode in bits 6-7, count in 0-5) and
//     `out_path` its path bytes; the frame is a DIRECT one that copies that route back (Mesh.cpp:693-712).
// `ack_len` defaults to the 6-byte PLAIN ACK; a SIGNED_PLAIN arrival passes its DmMessage::ack_len (4).
// S556 A-I2: a FLOOD ACK uses the app's Path hash size (`flood_hash_size`, 1..3), not a hardcoded 2 bytes.
size_t dmBuildAck(const uint8_t* out_path, uint8_t out_path_len, const uint8_t ack[kAckBytes], uint8_t* out,
                  size_t out_size, uint8_t ack_len = kAckBytes, uint8_t flood_hash_size = kFloodPathHashSize);

// The path return of a FLOOD arrival: a PATH packet that carries the route back TO us and the ACK as its extra
// data, exactly as createPathReturn builds it (Mesh.cpp:448-486):
//   payload = dest_hash(1) src_hash(1) + encryptThenMAC(secret, path_len || path || 0x03 || ack)
// The frame itself is a fresh flood (count 0), which is what sendFlood does to it (Mesh.cpp:641-676).
// `peer_src_hash` is the sender's pub_key[0] from the received payload, `self_pub` ours.
// S556 A-I2: `flood_hash_size` is the app's Path hash size for that fresh flood header.
size_t dmBuildPathReturn(const View& arrived, uint8_t peer_src_hash, const uint8_t self_pub[kPubKeyBytes],
                         const uint8_t secret[kSecretBytes], const uint8_t ack[kAckBytes], uint8_t* out,
                         size_t out_size, uint8_t ack_len = kAckBytes,
                         uint8_t flood_hash_size = kFloodPathHashSize);

// S556 A-B4: should an arriving PATH / ACK get the reciprocal DIRECT path return? Upstream sends it after a
// PATH only when the PATH itself arrived as a flood (Mesh.cpp:174-178), and after an ACK only when the ACK
// matched a pending DM, arrived as a flood, and we have a stored direct route to that peer
// (BaseChatMesh.cpp:371-390). A DIRECT arrival never triggers one, which is what stops a ping-pong.
inline bool dmWantsReturnPath(bool arrival_is_flood, bool peer_has_direct_route) {
    return arrival_is_flood && peer_has_direct_route;
}

// S556 A-B4: the reciprocal DIRECT path return Mesh::createPathReturn(..., 0, NULL, 0) + sendDirect() builds
// (Mesh.cpp:448-486, 174-178; BaseChatMesh.cpp:371-390). The frame is DIRECT:
//   header = (PATH << 2) | ROUTE_DIRECT, path_len = out_path_len (our stored route to the peer), path = out_path
//   payload = peer_src_hash | self_pub[0] |
//             encryptThenMAC(secret, arrived.path_len || arrived.path || 0xFF || random4)
// `arrived` is the flood PATH or ACK we just received; its header path is the route the PEER can use to reach us.
// 0xFF + 4 random bytes is createPathReturn's own no-extra-data form (Mesh.cpp:473-476: "dummy payload type").
// Returns 0 on bad arguments / no room.
size_t dmBuildDirectPathReturn(const uint8_t* out_path, uint8_t out_path_len, uint8_t peer_src_hash,
                               const uint8_t self_pub[kPubKeyBytes], const uint8_t secret[kSecretBytes],
                               const View& arrived, const uint8_t random4[4], uint8_t* out, size_t out_size);

}  // namespace meshcore
