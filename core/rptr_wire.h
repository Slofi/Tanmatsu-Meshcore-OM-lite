// SPDX-License-Identifier: MIT
// RPTR part 1 (S514/EST-453): the four MeshCore packets this page needs, ported BYTE FOR BYTE from the
// upstream library the L2 vendors. The Tanmatsu does not link upstream, so every rule below was read there:
//
//   · frame on the air (Packet.cpp:37-80): header, [transport 4], path_len, path, payload. `path_len` is
//     ((hash_size - 1) << 6) | hash_count; a zero-hop packet is path_len 0.
//   · scan request (Mesh.cpp:621-633 createControlData + Mesh.cpp:717-726 sendZeroHop):
//         header = (PAYLOAD_TYPE_CONTROL(0x0B) << 2) | ROUTE_TYPE_DIRECT(0x02)
//         path_len = 0
//         payload = [0x80 | (prefix_only ? 0 : 0), filter, tag(4 LE), since(4 LE)]
//     The companion's CMD_SEND_CONTROL_DATA is exactly createControlData(&frame[1], len-1) + sendZeroHop,
//     and the L2 builds the same 10 bytes (firmware/src/rptr_link.cpp:478-491).
//   · login (helpers/BaseChatMesh.cpp:603-629 sendLogin + Mesh.cpp:512-538 createAnonDatagram):
//         header = (PAYLOAD_TYPE_ANON_REQ(0x07) << 2) | route
//         payload = dest_hash(1) + SENDER PUB_KEY(32) + encryptThenMAC(secret, temp)
//         temp    = RTC(4 LE) + password (at most 15 chars)
//     An unknown route is a flood (route 0x01, 2-byte path hashes, count 0); a known route is DIRECT.
//   · status request (helpers/BaseChatMesh.cpp:690-715 sendRequest + Mesh.cpp:490-509 createDatagram):
//         header = (PAYLOAD_TYPE_REQ(0x00) << 2) | route
//         payload = dest_hash(1) + src_hash(1) + encryptThenMAC(secret, temp)
//         temp    = tag(4 LE) + REQ_TYPE_GET_STATUS(0x01) + reserved(4 zero) + random(4)
//   · replies (Mesh.cpp:133-205): a RESPONSE payload is dest_hash(1) + src_hash(1) + sealed. The decrypted
//     plaintext starts with the repeater's 4-byte timestamp, then the login answer or the 56-byte
//     RepeaterStats. This file strips the timestamp and hands the body to rptr_model.
//
// Every length that came off the air is checked before it is used: the parsers are in the ASan stage.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mc_identity.h"
#include "mc_wire.h"
#include "rptr_model.h"

namespace om {
namespace rptr {

// MeshCore constants this port names (Packet.h:8-30, helpers/BaseChatMesh.h:18-21).
constexpr uint8_t kTypeReq = 0x00;
constexpr uint8_t kTypeResponse = 0x01;
constexpr uint8_t kTypeTxtMsg = 0x02;   // Packet.h:22: a TXT_MSG datagram (a DM, and the CLI's own carrier)
constexpr uint8_t kTypeAnonReq = 0x07;
constexpr uint8_t kTypeControl = 0x0B;
constexpr uint8_t kRouteFlood = 0x01;
constexpr uint8_t kRouteDirect = 0x02;
constexpr uint8_t kReqTypeGetStatus = 0x01;
// S556: the rest of the Ping's request types (simple_repeater/MyMesh.cpp:46-57).
constexpr uint8_t kReqTypeTelemetry   = 0x03;
constexpr uint8_t kReqTypeNeighbours  = 0x06;
constexpr uint8_t kReqTypeOwnerInfo   = 0x07;
constexpr uint8_t kAnonTypeRegions    = 0x01;
constexpr uint8_t kAnonTypeOwner      = 0x02;
constexpr uint8_t kAnonTypeBasic      = 0x03;
constexpr uint8_t kCtlDiscoverReq = 0x80;
constexpr uint8_t kCtlDiscoverResp = 0x90;
constexpr uint8_t kAdvTypeRepeater = 2;
// S556 B-11: a flood's path_len byte comes from the app's Path hash setting (1..3 bytes), NOT a hardcoded
// 2-byte hash. Upstream sendFlood calls setPathHashSizeAndCount(path_hash_size, 0) (Mesh.cpp:637-646,
// Packet.h:83), so the byte is ((hash_size - 1) << 6) | 0: 0x00, 0x40, 0x80. A DIRECT frame copies the
// contact's stored path_len. `flood_hash_bytes` defaults to 2 so old callers keep today's frame; the
// device passes om::radiosettings::pathHash().
constexpr uint8_t kDefaultFloodHashBytes = 2;
inline uint8_t floodPathLen(uint8_t hash_bytes) {
  return (hash_bytes >= 1 && hash_bytes <= 3) ? (uint8_t)((hash_bytes - 1) << 6) : (uint8_t)0xFF;
}

// The scan request. `tag` is the random value the answers must echo. Returns the frame length or 0.
size_t buildScan(uint32_t tag, uint8_t* out, size_t cap);

// The login request. `path` nullptr means "no route yet" -> a flood; otherwise `path_len` is the contact's
// stored byte and the frame is DIRECT. `secret` is identitySharedSecret(self, dest_pub). S556: an EMPTY
// password is legal and is sent as a 4-byte timestamp only (upstream BaseChatMesh.cpp:616-618, tlen = 4 + len;
// simple_repeater/MyMesh.cpp:92-105 checks the ACL and then compares against `_prefs.guest_password`).
size_t buildLogin(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                  const uint8_t secret[meshcore::kSecretBytes], uint32_t timestamp, const char* password,
                  const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                  uint8_t flood_hash_bytes = kDefaultFloodHashBytes);

// The status request. Same route rule as buildLogin.
size_t buildStatusRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                          const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                          const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                          uint8_t flood_hash_bytes = kDefaultFloodHashBytes);

// ---- S556: the rest of the repeater Ping's requests (same route rule as buildStatusRequest) ----
// All REQ replies begin with the request tag reflected back (MyMesh.cpp:214) and a REQ timestamp must be newer
// than the client's last_timestamp (MyMesh.cpp:680).
// GET_TELEMETRY_DATA (0x03): tag(4) | 0x03, exactly BaseChatMesh::sendRequest(recipient, req_type, ...) after the
// companion's binary-request path (examples/companion_radio/MyMesh.cpp:1719-1730 with an empty payload).
size_t buildTelemetryRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                             const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                             const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                             uint8_t flood_hash_bytes = kDefaultFloodHashBytes);
// GET_NEIGHBOURS (0x06): tag(4) | 0x06 | version(0) | count | offset(2 LE) | order_by | pubkey_prefix_len |
// random(4)  (the request layout from MyMesh.cpp:276-291 and meshcore/commands/binary.py:155-166).
size_t buildNeighboursRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                              const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint8_t count,
                              uint16_t offset, uint8_t order_by, uint8_t prefix_len, uint32_t random_blob,
                              const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                              uint8_t flood_hash_bytes = kDefaultFloodHashBytes);
// GET_OWNER_INFO (0x07): tag(4) | 0x07 (FIRMWARE_VER_LEVEL >= 2, MyMesh.cpp:372-374).
size_t buildOwnerInfoRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                             const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint32_t random_blob,
                             const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                             uint8_t flood_hash_bytes = kDefaultFloodHashBytes);

// ANON_REQ OWNER (0x02) / REGIONS (0x01): DIRECT only, because the repeater answers anonymous requests only
// when packet->isRouteDirect() (MyMesh.cpp:584-589). The plaintext is
//   tag(4 LE) | anon_type(1) | reply-path-len(1) | reply-path
// where the reply path is the stored out_path's hops REVERSED (each hop keeps its hash bytes) with the same
// (hash_size - 1) << 6 bits (simple_repeater/MyMesh.cpp:147-182 and the companion library's encode_reply_path).
// `out_path_len` 0xFF (unknown route) or an invalid encoding returns 0: an anonymous request is never flooded.
size_t buildAnonRequest(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                        const uint8_t secret[meshcore::kSecretBytes], uint32_t tag, uint8_t anon_type,
                        const uint8_t* out_path, uint8_t out_path_len, uint8_t* out, size_t cap);

// The reply-path encoding for a stored route: reverses the hops and writes {len byte}{reversed path bytes}.
// Returns false for an invalid path encoding or a short buffer; `written` receives the total bytes.
bool buildReplyPath(uint8_t out_path_len, const uint8_t* out_path, uint8_t* out, size_t cap, size_t* written);

// Open a RESPONSE addressed to us and sourced by `from_pub`. True and the decrypted bytes (still starting with
// the repeater's 4-byte timestamp) on success. False for another type, another destination, a bad MAC or a
// frame too short to be a datagram.
bool openResponse(const meshcore::Identity& self, const uint8_t from_pub[kPubKeyBytes],
                  const uint8_t secret[meshcore::kSecretBytes], const meshcore::View& pkt, uint8_t* plain,
                  size_t plain_cap, size_t* plain_len);

// The discovery answer. False for another frame, another node type, another scan's tag, or a key shorter than
// six bytes. `signal_dbm` is OUR receive signal for the frame (S525: the radio's SNR byte is a misread on the
// Tanmatsu, so it is never stored as an SNR here); the repeater's own SNR of us is inside the packet (`snrIn4`).
bool parseScanAnswer(const meshcore::View& pkt, uint32_t want_tag, int signal_dbm, Found* out);

// The bodies after the 4-byte repeater timestamp has been stripped.
bool parseLoginAnswer(const uint8_t* plain, size_t len, LoginAnswer* out);
bool parseStatusAnswer(const uint8_t* plain, size_t len, Status* out);

// ------------------------------------------------------------------------------- EST-470: the CLI path
// Upstream BaseChatMesh::sendCommandData (helpers/BaseChatMesh.cpp:492-516) builds a TXT_MSG datagram whose
// plaintext is
//     ts(4 LE) | flags | text,   flags = (attempt & 3) | (TXT_TYPE_CLI_DATA << 2)
// TXT_TYPE_CLI_DATA = 1 (helpers/TxtDataHelpers.h:7), so the flags byte is 0x04 for attempt 0. The datagram is
// dest_hash(1) + src_hash(1) + encryptThenMAC(secret, plaintext) (Mesh.cpp:490-509), sent DIRECT down the route
// learned at login or as a flood when there is none, which is sendCommandData's `out_path_len == OUT_PATH_UNKNOWN`
// branch. `path` nullptr means "no route yet" -> flood.
constexpr uint8_t kTxtTypeCliData = 1;

size_t buildCli(const meshcore::Identity& self, const uint8_t dest_pub[kPubKeyBytes],
                const uint8_t secret[meshcore::kSecretBytes], uint32_t timestamp, const char* line,
                const uint8_t* path, uint8_t path_len, uint8_t* out, size_t cap,
                uint8_t flood_hash_bytes = kDefaultFloodHashBytes);

// The repeater's ANSWER: a TXT_MSG with the SAME CLI type, from the node whose key we logged in to (usually not in
// the contact table). openCliAnswer accepts a frame addressed to us and sourced by `from_pub` whose MAC opens with
// `secret`; the TYPE check is parseCliReply's job below, so a PLAIN text from that same node still falls through
// to the DM path and is never swallowed here.
bool openCliAnswer(const meshcore::Identity& self, const uint8_t from_pub[kPubKeyBytes],
                   const uint8_t secret[meshcore::kSecretBytes], const meshcore::View& pkt, uint8_t* plain,
                   size_t plain_cap, size_t* plain_len);

// The decrypted CLI answer. Upstream (reference/meshcore-repeater-v1.18.0/MyMesh.cpp:743-757) sends
//     ts(4 LE) | (TXT_TYPE_CLI_DATA << 2) | text
// where ts is the repeater's own clock. Only a CLI-typed text is accepted, so this is also the routing decision:
// a frame that is not a CLI answer returns false and the DM code gets its chance.
struct CliReply {
  uint32_t timestamp = 0;
  uint8_t  txt_type = 0;
  char     text[meshcore::kMaxText + 1] = "";
};
bool parseCliReply(const uint8_t* plain, size_t len, CliReply* out);

}  // namespace rptr
}  // namespace om
