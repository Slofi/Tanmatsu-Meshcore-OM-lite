// SPDX-License-Identifier: MIT
#include "mc_dm.h"

#include <string.h>

#include "mc_crypto.h"

namespace meshcore {
namespace {

uint32_t readLe32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// helpers/BaseChatMesh.cpp:244-248 (PLAIN) and :294-297 (SIGNED_PLAIN). Both hash the plaintext UP TO the text
// (timestamp + flags [+ author prefix] + text, no NUL) and then a public key; which key differs:
//   · PLAIN: the SENDER's (peer) key, so the peer's own node can produce the ACK it waits for;
//   · SIGNED_PLAIN: OUR OWN key (`self_id.pub_key` in MeshCore, the receiver), because the peer we opened the
//     frame against is the room server, not the author. The room server computes the same hash with the
//     recipient's key, and only 4 bytes are hashed into the ACK — there is no extended-attempt byte and no
//     random byte for this type (BaseChatMesh.cpp:296-305).
void buildAck(const uint8_t* plain, size_t plain_len, size_t text_end, const uint8_t hash_pub[kPubKeyBytes],
              uint8_t random_byte, uint8_t ack[kAckBytes], uint8_t* ack_len) {
    uint8_t buf[9 + kMaxText + kPubKeyBytes];
    const size_t n = text_end;   // 5 or 9 + text_len, checked by the caller
    memcpy(buf, plain, n);
    memcpy(buf + n, hash_pub, kPubKeyBytes);
    uint8_t full[32];
    (void)sha256(buf, n + kPubKeyBytes, full);
    memcpy(ack, full, 4);
    if (ack_len != nullptr) *ack_len = 4;
    // One past the NUL is inside the (zero-padded) decrypted block; if a short frame left it outside, use 0
    // rather than reading past the buffer — the S513 rule.
    ack[4] = (text_end + 1 < plain_len) ? plain[text_end + 1] : 0;
    ack[5] = random_byte;
}

}  // namespace

bool dmOpen(const Identity& self, const View& pkt, const uint8_t* peer_pubs, size_t peer_count,
            uint8_t random_byte, DmMessage* out) {
    if (out == nullptr) return false;
    if (pkt.type() != kTypeTxtMsg) return false;

    // dest_hash(1) + src_hash(1) + MAC(2) + at least ONE cipher block (Mesh.cpp:135-139 and the MACThenDecrypt
    // rule). Refuse before any pointer arithmetic: payload_len is a length straight off the air.
    if (pkt.payload_len < 2 + kMacBytes + kBlockBytes) return false;
    if (pkt.payload == nullptr) return false;

    const uint8_t dest_hash = pkt.payload[0];
    const uint8_t src_hash  = pkt.payload[1];
    if (dest_hash != self.pub[0]) return false;   // self_id.isHashMatch(&dest_hash), Mesh.cpp:147

    const uint8_t* mac_and_data = pkt.payload + 2;
    const size_t   sealed_len   = (size_t)pkt.payload_len - 2;
    if (sealed_len <= kMacBytes || ((sealed_len - kMacBytes) % kBlockBytes) != 0) return false;

    uint8_t plain[kMaxPayload];
    if (peer_pubs == nullptr) return false;
    for (size_t i = 0; i < peer_count; i++) {
        const uint8_t* peer = peer_pubs + i * kPubKeyBytes;
        if (peer[0] != src_hash) continue;   // searchPeersByHash: only these are even tried

        uint8_t secret[kSecretBytes];
        if (!identitySharedSecret(self, peer, secret)) continue;
        const size_t n = openPayload(secret, plain, sizeof(plain), mac_and_data, sealed_len);
        if (n == 0) continue;   // wrong key / damaged MAC: the next contact with this hash gets its turn

        if (n < 6) continue;    // BaseChatMesh.cpp:222 `len > 5`: ts(4) + flags(1) + at least one byte

        DmMessage m;
        m.peer      = (int)i;
        m.timestamp = readLe32(plain);
        m.txt_type  = (uint8_t)(plain[4] >> 2);
        m.attempt   = (uint8_t)(plain[4] & 0x03);

        // S525: a SIGNED_PLAIN DM (what a MeshCore room server sends its clients, BaseChatMesh.cpp:290-293) puts
        // the AUTHOR's 4-byte public-key prefix at plain[5..8] and the text from plain[9]; a PLAIN DM's text is
        // at plain[5]. v94 read every type at 5, so a room message showed the author bytes as garbage text and
        // answered with an ACK the room server never matches.
        const size_t text_start = (m.txt_type == kTxtTypeSignedPlain) ? 9 : 5;
        if (n < text_start + 1) continue;   // not even one text byte: refuse, never over-read

        m.author_valid = (m.txt_type == kTxtTypeSignedPlain);
        if (m.author_valid) memcpy(m.author, &plain[5], 4);

        // The text ends at the first NUL inside the decrypted block (MeshCore zero-pads the last block).
        size_t end = text_start;
        while (end < n && plain[end] != '\0') end++;
        const size_t text_len = end - text_start;
        if (text_len > kMaxText) continue;   // longer than MeshCore's MAX_TEXT_LEN: refuse, do not cut blindly
        // A signed-plain frame with only the timestamp/flags/author header (its tail is the cipher's zero padding)
        // is not a message: refuse it rather than turn padding into an empty line.
        if (m.txt_type == kTxtTypeSignedPlain && text_len == 0) continue;

        m.text_len = (uint16_t)text_len;
        memcpy(m.text, &plain[text_start], text_len);
        m.text[text_len] = '\0';

        if (m.txt_type == kTxtTypePlain) {
            m.ack_len = (uint8_t)kAckBytes;
            buildAck(plain, n, end, peer, random_byte, m.ack, nullptr);
            m.ack_valid = true;
        } else if (m.txt_type == kTxtTypeSignedPlain) {
            // BaseChatMesh.cpp:295-297: 4 bytes, hashed with OUR key (`self_id.pub_key`), no extended-attempt
            // byte and no random byte. The room server checks exactly this against the recipient (us).
            buildAck(plain, n, end, self.pub, random_byte, m.ack, &m.ack_len);
            m.ack[4] = 0;
            m.ack[5] = 0;
            m.ack_valid = true;
        }
        *out = m;
        return true;
    }
    return false;
}

size_t dmBuildAck(const uint8_t* out_path, uint8_t out_path_len, const uint8_t ack[kAckBytes], uint8_t* out,
                  size_t out_size, uint8_t ack_len, uint8_t flood_hash_size) {
    if (ack == nullptr || out == nullptr) return 0;
    if (ack_len < 4 || ack_len > kAckBytes) return 0;
    if (ack_len > kMaxPayload) return 0;

    if (out_path == nullptr) {
        // OUT_PATH_UNKNOWN: sendAckTo takes the createAck() branch and floods it (BaseChatMesh.cpp:44-47). A
        // fresh flood with the app's configured path hash size (S556 A-I2), exactly like our other floods; the
        // payload is the ACK bytes and nothing else (6 for PLAIN, 4 for SIGNED_PLAIN — BaseChatMesh.cpp:256
        // and :305).
        if (flood_hash_size < 1 || flood_hash_size > 3) return 0;   // Mesh.cpp:643-646
        const size_t need = 2 + ack_len;
        if (need > out_size) return 0;
        out[0] = (uint8_t)((kTypeAck << 2) | kRouteFlood);
        out[1] = (uint8_t)((flood_hash_size - 1) << 6);   // count 0
        memcpy(&out[2], ack, ack_len);
        return need;
    }

    // A stored route: copyPath()'s length, so path_len's hash mode still says how many bytes each hash is.
    const uint8_t hash_size  = (uint8_t)((out_path_len >> 6) + 1);
    const uint8_t hash_count = (uint8_t)(out_path_len & 63);
    const size_t  path_bytes = (size_t)hash_count * hash_size;
    if (path_bytes > kMaxPath) return 0;
    const size_t need = 2 + path_bytes + ack_len;
    if (need > out_size) return 0;

    out[0] = (uint8_t)((kTypeAck << 2) | kRouteDirect);   // Mesh.cpp:565 + sendDirect's route bits
    out[1] = out_path_len;                                // the route the contact stored, copied back
    if (path_bytes > 0) memcpy(&out[2], out_path, path_bytes);
    memcpy(&out[2 + path_bytes], ack, ack_len);
    return need;
}

size_t dmBuildPathReturn(const View& arrived, uint8_t peer_src_hash, const uint8_t self_pub[kPubKeyBytes],
                         const uint8_t secret[kSecretBytes], const uint8_t ack[kAckBytes], uint8_t* out,
                         size_t out_size, uint8_t ack_len, uint8_t flood_hash_size) {
    if (self_pub == nullptr || secret == nullptr || ack == nullptr || out == nullptr) return 0;
    if (arrived.path_bytes > 0 && arrived.path == nullptr) return 0;
    if (ack_len < 4 || ack_len > kAckBytes) return 0;
    if (flood_hash_size < 1 || flood_hash_size > 3) return 0;   // Mesh.cpp:643-646

    // createPathReturn's size check: path bytes + extra + path_len byte + extra_type byte + 2 hashes <= the
    // payload MeshCore will accept (MAX_PACKET_PAYLOAD - 2 - CIPHER_BLOCK_SIZE, Mesh.cpp:440).
    const size_t data_len = 1 + arrived.path_bytes + 1 + ack_len;
    if (arrived.path_bytes + (size_t)ack_len + 5 > kMaxPayload - 2 - kBlockBytes) return 0;
    if (data_len > kMaxPayload) return 0;

    uint8_t data[kMaxPayload];
    data[0] = arrived.path_len;   // the route TO us: this is what the sender stores as out_path
    if (arrived.path_bytes > 0) memcpy(&data[1], arrived.path, arrived.path_bytes);
    data[1 + arrived.path_bytes] = kTypeAck;   // extra_type (Mesh.cpp:466)
    memcpy(&data[2 + arrived.path_bytes], ack, ack_len);

    uint8_t sealed[kMaxPayload];
    const size_t sealed_len = sealPayload(secret, sealed, sizeof(sealed), data, data_len);
    if (sealed_len == 0) return 0;

    const size_t payload_len = kPathHashSize + kPathHashSize + sealed_len;
    const size_t need        = 2 + payload_len;
    if (payload_len > kMaxPayload || need > out_size) return 0;

    out[0] = (uint8_t)((kTypePath << 2) | kRouteFlood);   // Mesh.cpp:456 + sendFlood's route bits
    // S556 A-I2: the fresh flood header carries the app's Path hash size, not a hardcoded 2 bytes.
    out[1] = (uint8_t)((flood_hash_size - 1) << 6);      // count 0
    out[2] = peer_src_hash;                              // dest hash: the sender's pub_key[0]
    out[3] = self_pub[0];                                // src hash: ours
    memcpy(&out[4], sealed, sealed_len);
    return need;
}

size_t dmBuildDirectPathReturn(const uint8_t* out_path, uint8_t out_path_len, uint8_t peer_src_hash,
                               const uint8_t self_pub[kPubKeyBytes], const uint8_t secret[kSecretBytes],
                               const View& arrived, const uint8_t random4[4], uint8_t* out, size_t out_size) {
    if (self_pub == nullptr || secret == nullptr || out == nullptr || random4 == nullptr) return 0;
    if (out_path_len == 0xFF) return 0;   // OUT_PATH_UNKNOWN is not a route a direct frame can carry
    const uint8_t hash_size  = (uint8_t)((out_path_len >> 6) + 1);
    const uint8_t hash_count = (uint8_t)(out_path_len & 63);
    if (hash_size == 4) return 0;   // reserved (Packet.cpp:13-18)
    const size_t route_bytes = (size_t)hash_count * hash_size;
    if (route_bytes > kMaxPath) return 0;
    if (route_bytes > 0 && out_path == nullptr) return 0;

    // The arriving frame's header path is the route the PEER can use to reach us; copy it into the payload
    // exactly as createPathReturn(..., path, path_len, 0, NULL, 0) does (Mesh.cpp:448-486). Its path_len byte
    // carries the hash mode + count, so decode the byte count the same way.
    const uint8_t arr_hash_size  = (uint8_t)((arrived.path_len >> 6) + 1);
    const uint8_t arr_hash_count = (uint8_t)(arrived.path_len & 63);
    if (arr_hash_size == 4) return 0;
    const size_t arr_bytes = (size_t)arr_hash_count * arr_hash_size;
    if (arr_bytes > kMaxPath) return 0;
    if (arr_bytes > 0 && arrived.path == nullptr) return 0;
    // createPathReturn's own size check: path bytes + extra (0) + 5 <= MAX_PACKET_PAYLOAD - 2 - CIPHER_BLOCK_SIZE.
    if (arr_bytes + 5 > kMaxPayload - 2 - kBlockBytes) return 0;

    uint8_t data[kMaxPayload];
    data[0] = arrived.path_len;
    if (arr_bytes > 0) memcpy(&data[1], arrived.path, arr_bytes);
    data[1 + arr_bytes] = 0xFF;   // dummy payload type (Mesh.cpp:474)
    memcpy(&data[2 + arr_bytes], random4, 4);

    uint8_t sealed[kMaxPayload];
    const size_t sealed_len = sealPayload(secret, sealed, sizeof(sealed), data, 2 + arr_bytes + 4);
    if (sealed_len == 0) return 0;

    const size_t payload_len = kPathHashSize + kPathHashSize + sealed_len;
    const size_t need        = 2 + route_bytes + payload_len;
    if (payload_len > kMaxPayload || need > out_size) return 0;

    out[0] = (uint8_t)((kTypePath << 2) | kRouteDirect);   // sendDirect's route bits (Mesh.cpp:692-712)
    out[1] = out_path_len;                                 // copyPath: the stored route to the peer
    if (route_bytes > 0) memcpy(&out[2], out_path, route_bytes);
    out[2 + route_bytes] = peer_src_hash;                  // dest hash: the sender's pub_key[0]
    out[3 + route_bytes] = self_pub[0];                    // src hash: ours
    memcpy(&out[4 + route_bytes], sealed, sealed_len);
    return need;
}

}  // namespace meshcore
