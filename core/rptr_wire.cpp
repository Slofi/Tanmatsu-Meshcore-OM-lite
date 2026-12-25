// SPDX-License-Identifier: MIT
// See rptr_wire.h for the upstream file:line every layout below was taken from.
#include "rptr_wire.h"

#include <string.h>

namespace om {
namespace rptr {
namespace {

void putLe32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)((v >> 16) & 0xFF);
  p[3] = (uint8_t)((v >> 24) & 0xFF);
}

// Packet::isValidPathLen (Packet.cpp:13-18): hash_size 4 is reserved, and the count must fit MAX_PATH_SIZE.
bool validPathLen(uint8_t path_len) {
  const uint8_t hash_size = (uint8_t)((path_len >> 6) + 1);
  const uint8_t count = (uint8_t)(path_len & 63);
  if (hash_size == 4) return false;
  return (size_t)count * hash_size <= meshcore::kMaxPath;
}

// A shared route preamble: header already decided, then path_len/path. Returns bytes written or 0.
// S556 B-11: `flood_hash_bytes` (1..3) is the app's Path hash setting; the flood path_len byte is
// ((hash_size - 1) << 6) | 0 (Mesh.cpp:637-646 sendFlood -> Packet.h:83 setPathHashSizeAndCount).
size_t writeRoute(uint8_t* out, size_t cap, uint8_t header, const uint8_t* path, uint8_t path_len,
                  uint8_t flood_hash_bytes, size_t* path_bytes) {
  const bool flood = (path == nullptr);
  uint8_t len = 0;
  if (flood) {
    len = floodPathLen(flood_hash_bytes);
    if (len == 0xFF) return 0;
  } else {
    if (!validPathLen(path_len)) return 0;
    len = path_len;
  }
  const size_t bytes = (size_t)(len & 63) * (size_t)((len >> 6) + 1);
  if (2 + bytes > cap) return 0;
  out[0] = header;
  out[1] = len;
  if (!flood && bytes > 0) memcpy(&out[2], path, bytes);
  *path_bytes = bytes;
  return 2 + bytes;
}

}  // namespace

size_t buildScan(uint32_t tag, uint8_t* out, size_t cap) {
  if (out == nullptr || cap < 12) return 0;
  // sendZeroHop: header route becomes DIRECT and path_len is 0 (Mesh.cpp:717-726).
  out[0] = (uint8_t)((kTypeControl << 2) | kRouteDirect);
  out[1] = 0;
  out[2] = kCtlDiscoverReq;                     // prefix_only = 0: ask for the whole key
  out[3] = (uint8_t)(1u << kAdvTypeRepeater);   // the request's filter byte
  putLe32(&out[4], tag);
  putLe32(&out[8], 0);                          // "since"
  return 12;
}

size_t buildLogin(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                  const uint8_t secret[meshcore::kSecretBytes], uint32_t timestamp, const char* password,
                  const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                  uint8_t flood_hash_bytes) {
  if (dest_pub == nullptr || secret == nullptr || password == nullptr || out == nullptr) return 0;
  size_t pw_len = strlen(password);
  if (pw_len > (size_t)kPasswordMax) pw_len = (size_t)kPasswordMax;
  // S556: a BLANK password is the guest login upstream sends as tlen = 4 (BaseChatMesh.cpp:616-618). It is not a
  // malformed login: simple_repeater/MyMesh.cpp:92-105 first checks the ACL for a known sender, then compares the
  // empty string with `_prefs.password` and `_prefs.guest_password` (empty by default, CommonCLI.h:231).

  // temp = timestamp(4) | password          (BaseChatMesh.cpp:607-617; a room adds sync_since, not us)
  uint8_t temp[4 + kPasswordMax];
  putLe32(temp, timestamp);
  memcpy(&temp[4], password, pw_len);

  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), temp, 4 + pw_len);
  if (sealed_len == 0) return 0;

  const uint8_t header = (uint8_t)((path == nullptr ? kRouteFlood : kRouteDirect) | (kTypeAnonReq << 2));
  size_t path_bytes = 0;
  const size_t at = writeRoute(out, cap, header, path, path_len, flood_hash_bytes, &path_bytes);
  if (at == 0) return 0;

  // createAnonDatagram (Mesh.cpp:520-533): dest hash, the SENDER'S FULL PUBLIC KEY, then MAC+ciphertext.
  const size_t need = at + 1 + kPubKeyBytes + sealed_len;
  if (need > cap || need > 2 + path_bytes + meshcore::kMaxPayload) return 0;
  size_t o = at;
  out[o++] = dest_pub[0];
  memcpy(&out[o], self.pub, kPubKeyBytes);
  o += kPubKeyBytes;
  memcpy(&out[o], sealed, sealed_len);
  return o + sealed_len;
}

size_t buildStatusRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                          const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                          const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                          uint8_t flood_hash_bytes) {
  if (dest_pub == nullptr || secret == nullptr || out == nullptr) return 0;
  // temp = tag(4) | REQ_TYPE_GET_STATUS | reserved(4 zero) | random(4)   (BaseChatMesh.cpp:690-700)
  uint8_t temp[13];
  putLe32(temp, tag);
  temp[4] = kReqTypeGetStatus;
  memset(&temp[5], 0, 4);
  putLe32(&temp[9], random_blob);

  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), temp, sizeof(temp));
  if (sealed_len == 0) return 0;

  const uint8_t header = (uint8_t)((path == nullptr ? kRouteFlood : kRouteDirect) | (kTypeReq << 2));
  size_t path_bytes = 0;
  const size_t at = writeRoute(out, cap, header, path, path_len, flood_hash_bytes, &path_bytes);
  if (at == 0) return 0;

  // createDatagram (Mesh.cpp:490-509): dest hash, src hash, then MAC+ciphertext.
  const size_t need = at + 2 + sealed_len;
  if (need > cap) return 0;
  size_t o = at;
  out[o++] = dest_pub[0];
  out[o++] = self.pub[0];
  memcpy(&out[o], sealed, sealed_len);
  return o + sealed_len;
}

namespace {

// A REQ datagram built from a complete plaintext (which already begins with the 4-byte tag). Shared by the
// status/telemetry/neighbours/owner-info builders so the route preamble and the datagram layout cannot drift.
size_t sealReq(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
               const uint8_t secret[meshcore::kSecretBytes], const uint8_t* temp, size_t temp_len,
               const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap, uint8_t flood_hash_bytes) {
  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), temp, temp_len);
  if (sealed_len == 0) return 0;
  const uint8_t header = (uint8_t)((path == nullptr ? kRouteFlood : kRouteDirect) | (kTypeReq << 2));
  size_t path_bytes = 0;
  const size_t at = writeRoute(out, cap, header, path, path_len, flood_hash_bytes, &path_bytes);
  if (at == 0) return 0;
  const size_t need = at + 2 + sealed_len;
  if (need > cap) return 0;
  size_t o = at;
  out[o++] = dest_pub[0];
  out[o++] = self.pub[0];
  memcpy(&out[o], sealed, sealed_len);
  return o + sealed_len;
}

}  // namespace

size_t buildTelemetryRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                             const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                             const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                             uint8_t flood_hash_bytes) {
  (void)random_blob;   // the 16-byte block padding already makes the ciphertext unique
  if (dest_pub == nullptr || secret == nullptr || out == nullptr) return 0;
  uint8_t temp[5];
  putLe32(temp, tag);
  temp[4] = kReqTypeTelemetry;
  return sealReq(self, dest_pub, secret, temp, sizeof(temp), path, path_len, out, cap, flood_hash_bytes);
}

size_t buildNeighboursRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                              const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint8_t count,
                              uint16_t offset, uint8_t order_by, uint8_t prefix_len, uint32_t random_blob,
                              const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                              uint8_t flood_hash_bytes) {
  if (dest_pub == nullptr || secret == nullptr || out == nullptr) return 0;
  uint8_t temp[15];
  putLe32(temp, tag);
  temp[4] = kReqTypeNeighbours;
  temp[5] = 0;   // request_version 0 (MyMesh.cpp:277-278)
  temp[6] = count;
  temp[7] = (uint8_t)(offset & 0xFF);
  temp[8] = (uint8_t)((offset >> 8) & 0xFF);
  temp[9] = order_by;
  temp[10] = prefix_len;
  putLe32(&temp[11], random_blob);
  return sealReq(self, dest_pub, secret, temp, sizeof(temp), path, path_len, out, cap, flood_hash_bytes);
}

size_t buildOwnerInfoRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                             const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                             const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                             uint8_t flood_hash_bytes) {
  (void)random_blob;
  if (dest_pub == nullptr || secret == nullptr || out == nullptr) return 0;
  uint8_t temp[5];
  putLe32(temp, tag);
  temp[4] = kReqTypeOwnerInfo;
  return sealReq(self, dest_pub, secret, temp, sizeof(temp), path, path_len, out, cap, flood_hash_bytes);
}

bool buildReplyPath(uint8_t out_path_len, const uint8_t* out_path, uint8_t* out, size_t cap, size_t* written) {
  if (written != nullptr) *written = 0;
  if (out_path == nullptr || out == nullptr) return false;
  if (out_path_len == 0xFF || !validPathLen(out_path_len)) return false;
  const uint8_t hash_size = (uint8_t)((out_path_len >> 6) + 1);
  const uint8_t hops      = (uint8_t)(out_path_len & 63);
  const size_t  bytes     = (size_t)hops * hash_size;
  if (1 + bytes > cap) return false;
  out[0] = out_path_len;   // hash mode in the top two bits, hop count in the low six
  for (uint8_t i = 0; i < hops; ++i) {
    memcpy(&out[1 + (size_t)i * hash_size], &out_path[(size_t)(hops - 1 - i) * hash_size], hash_size);
  }
  if (written != nullptr) *written = 1 + bytes;
  return true;
}

size_t buildAnonRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                        const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint8_t anon_type,
                        const uint8_t* out_path, uint8_t out_path_len, uint8_t* out, size_t cap) {
  if (dest_pub == nullptr || secret == nullptr || out_path == nullptr || out == nullptr) return 0;
  if (out_path_len == 0xFF || !validPathLen(out_path_len)) return 0;   // never flood an anonymous request
  uint8_t reply_path[1 + meshcore::kMaxPath];
  size_t  reply_len = 0;
  if (!buildReplyPath(out_path_len, out_path, reply_path, sizeof(reply_path), &reply_len)) return 0;

  // temp = tag(4) | anon_type(1) | reply-path-len(1) | reply-path (MyMesh.cpp:147-182).
  uint8_t temp[4 + 1 + 1 + meshcore::kMaxPath];
  if (5 + reply_len > sizeof(temp)) return 0;
  putLe32(temp, tag);
  temp[4] = anon_type;
  memcpy(&temp[5], reply_path, reply_len);
  const size_t temp_len = 5 + reply_len;

  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), temp, temp_len);
  if (sealed_len == 0) return 0;

  const uint8_t header = (uint8_t)(kRouteDirect | (kTypeAnonReq << 2));
  size_t path_bytes = 0;
  const size_t at = writeRoute(out, cap, header, out_path, out_path_len, kDefaultFloodHashBytes, &path_bytes);
  if (at == 0) return 0;
  const size_t need = at + 1 + kPubKeyBytes + sealed_len;
  if (need > cap || need > 2 + path_bytes + meshcore::kMaxPayload) return 0;
  size_t o = at;
  out[o++] = dest_pub[0];
  memcpy(&out[o], self.pub, kPubKeyBytes);
  o += kPubKeyBytes;
  memcpy(&out[o], sealed, sealed_len);
  return o + sealed_len;
}

bool openResponse(const meshcore::Identity& self, const uint8_t from_pub[kPubKeyBytes],
                  const uint8_t secret[meshcore::kSecretBytes], const meshcore::View& pkt, uint8_t* plain,
                  size_t plain_cap, size_t* plain_len) {
  if (plain == nullptr || plain_len == nullptr || from_pub == nullptr || secret == nullptr) return false;
  *plain_len = 0;
  if (pkt.type() != kTypeResponse || pkt.payload == nullptr) return false;
  if (pkt.payload_len < 2 + meshcore::kMacBytes + meshcore::kBlockBytes) return false;
  if (pkt.payload[0] != self.pub[0]) return false;    // not addressed to us
  if (pkt.payload[1] != from_pub[0]) return false;    // not the repeater we asked
  const uint8_t* mac_and_data = pkt.payload + 2;
  const size_t sealed_len = (size_t)pkt.payload_len - 2;
  const size_t n = meshcore::openPayload(secret, plain, plain_cap, mac_and_data, sealed_len);
  if (n == 0) return false;
  *plain_len = n;
  return true;
}

bool parseScanAnswer(const meshcore::View& pkt, uint32_t want_tag, int signal_dbm, Found* out) {
  if (out == nullptr || pkt.payload == nullptr) return false;
  if (pkt.type() != kTypeControl || pkt.payload_len < 6) return false;
  const uint8_t* p = pkt.payload;
  if ((p[0] & 0xF0) != kCtlDiscoverResp) return false;
  if ((p[0] & 0x0F) != kAdvTypeRepeater) return false;
  uint32_t tag = 0;
  memcpy(&tag, &p[2], 4);
  if (tag != want_tag) return false;                  // another scan's answer
  const int key_len = (int)pkt.payload_len - 6;
  if (key_len < 6) return false;

  *out = Found();
  memcpy(out->prefix, &p[6], 6);
  if (key_len >= kPubKeyBytes) {
    memcpy(out->key, &p[6], kPubKeyBytes);
    out->keyLen = (uint8_t)kPubKeyBytes;
  } else {
    memcpy(out->key, &p[6], (size_t)key_len);
    out->keyLen = (uint8_t)key_len;
  }
  out->hasSnrIn = true;
  out->snrIn4 = (int8_t)p[1];          // the repeater's OWN SNR of our frame, from the payload: real, kept
  out->hasSignal = signal_dbm != 0;    // S525: OUR reading of the answer, in dBm (0 = unknown)
  out->signalDbm = (int8_t)signal_dbm;
  out->hops = pkt.hash_count;
  return true;
}

bool parseLoginAnswer(const uint8_t* plain, size_t len, LoginAnswer* out) {
  if (plain == nullptr || out == nullptr) return false;
  if (len < 4) return false;
  uint32_t clock = 0;
  memcpy(&clock, plain, 4);
  LoginAnswer a;
  if (!loginParse(plain + 4, (int)(len - 4), &a)) return false;
  a.clock = clock;
  a.clockValid = clock >= 1735689600u;   // 2025-01-01: 2024 is the MeshCore restart clock
  *out = a;
  return true;
}

bool parseStatusAnswer(const uint8_t* plain, size_t len, Status* out) {
  if (plain == nullptr || out == nullptr) return false;
  if (len < 4 + (size_t)kRepeaterStatsBytes) return false;
  return statusParse(plain + 4, (int)(len - 4), out);
}

// ------------------------------------------------------------------------------- EST-470: the CLI path
size_t buildCli(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                const uint8_t secret[meshcore::kSecretBytes], uint32_t timestamp, const char* line,
                const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                uint8_t flood_hash_bytes) {
  if (dest_pub == nullptr || secret == nullptr || line == nullptr || out == nullptr) return 0;
  const size_t text_len = strlen(line);
  if (text_len == 0 || text_len > meshcore::kMaxText) return 0;

  // sendCommandData's temp[]: ts(4) | (attempt & 3) | (TXT_TYPE_CLI_DATA << 2) | text
  uint8_t temp[5 + meshcore::kMaxText + 1];
  putLe32(temp, timestamp);
  temp[4] = (uint8_t)(kTxtTypeCliData << 2);   // attempt 0: one line goes out once, no retry attempts of its own
  memcpy(&temp[5], line, text_len + 1);        // the trailing NUL goes into the plaintext, as upstream does

  uint8_t sealed[meshcore::kMaxPayload];
  const size_t sealed_len = meshcore::sealPayload(secret, sealed, sizeof(sealed), temp, 5 + text_len);
  if (sealed_len == 0) return 0;

  const uint8_t header = (uint8_t)((path == nullptr ? kRouteFlood : kRouteDirect) | (kTypeTxtMsg << 2));
  size_t path_bytes = 0;
  const size_t at = writeRoute(out, cap, header, path, path_len, flood_hash_bytes, &path_bytes);
  if (at == 0) return 0;

  // createDatagram (Mesh.cpp:490-509): dest hash, src hash, then MAC+ciphertext.
  const size_t need = at + 2 + sealed_len;
  if (need > cap) return 0;
  size_t o = at;
  out[o++] = dest_pub[0];
  out[o++] = self.pub[0];
  memcpy(&out[o], sealed, sealed_len);
  return o + sealed_len;
}

bool openCliAnswer(const meshcore::Identity& self, const uint8_t from_pub[kPubKeyBytes],
                   const uint8_t secret[meshcore::kSecretBytes], const meshcore::View& pkt, uint8_t* plain,
                   size_t plain_cap, size_t* plain_len) {
  if (plain == nullptr || plain_len == nullptr || from_pub == nullptr || secret == nullptr) return false;
  *plain_len = 0;
  if (pkt.type() != kTypeTxtMsg || pkt.payload == nullptr) return false;
  if (pkt.payload_len < 2 + meshcore::kMacBytes + meshcore::kBlockBytes) return false;
  if (pkt.payload[0] != self.pub[0]) return false;    // not addressed to us
  if (pkt.payload[1] != from_pub[0]) return false;    // not the repeater we are talking to
  const size_t n = meshcore::openPayload(secret, plain, plain_cap, pkt.payload + 2,
                                         (size_t)pkt.payload_len - 2);
  if (n == 0) return false;
  *plain_len = n;
  return true;
}

bool parseCliReply(const uint8_t* plain, size_t len, CliReply* out) {
  if (plain == nullptr || out == nullptr) return false;
  if (len < 6) return false;   // ts(4) + flags + at least one character, as BaseChatMesh's len > 5
  uint32_t ts = 0;
  memcpy(&ts, plain, 4);
  const uint8_t flags = plain[4];
  const uint8_t txt_type = (uint8_t)(flags >> 2);
  if (txt_type != kTxtTypeCliData) return false;   // a PLAIN text from the same node is the DM path's

  // The plaintext is block-padded, so the text ends at the first NUL and never runs past `len`.
  size_t text_len = 0;
  while (text_len < len - 5 && plain[5 + text_len] != 0) text_len++;
  if (text_len == 0) return false;
  if (text_len > meshcore::kMaxText) text_len = meshcore::kMaxText;

  *out = CliReply();
  out->timestamp = ts;
  out->txt_type = txt_type;
  memcpy(out->text, plain + 5, text_len);
  out->text[text_len] = '\0';
  return true;
}

}  // namespace rptr
}  // namespace om
