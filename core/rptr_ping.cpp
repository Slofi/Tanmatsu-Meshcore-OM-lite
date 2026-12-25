// SPDX-License-Identifier: MIT
// See rptr_ping.h for the protocol facts (with upstream file:line) behind every rule here.
#include "rptr_ping.h"

#include <math.h>

#include "chat_meta.h"

namespace om {
namespace rptr {
namespace {

uint32_t le32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint16_t le16(const uint8_t* p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

// A bounded, NUL-terminated copy of the bytes before the first NUL (MeshCore pads every plaintext block with
// zeros). Never reads past `len`.
size_t textBeforeNul(const uint8_t* p, size_t len, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return 0;
  size_t n = 0;
  while (n < len && p[n] != 0 && n + 1 < cap) {
    out[n] = (char)p[n];
    ++n;
  }
  out[n] = '\0';
  return n;
}

// Trim leading/trailing ASCII space, CR, LF, TAB. Internal newlines are preserved for owner_info.
void trimInPlace(char* s) {
  if (s == nullptr) return;
  size_t n = strlen(s);
  size_t a = 0;
  while (a < n && (s[a] == ' ' || s[a] == '\r' || s[a] == '\n' || s[a] == '\t')) ++a;
  size_t b = n;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\r' || s[b - 1] == '\n' || s[b - 1] == '\t')) --b;
  if (a > 0) memmove(s, s + a, b - a);
  s[b - a] = '\0';
}

void trimCopy(const char* src, size_t len, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  size_t n = 0;
  while (n < len && n + 1 < cap) {
    char c = src[n];
    if (c == '\r') c = ' ';
    out[n++] = c;
  }
  out[n] = '\0';
  trimInPlace(out);
}

void hexBytes(const uint8_t* h, uint8_t len, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  size_t n = 0;
  for (uint8_t i = 0; i < len && n + 3 <= cap; ++i) {
    n += (size_t)snprintf(out + n, cap - n, "%02x", (unsigned)h[i]);
  }
  out[n] = '\0';
}

// Cayenne-LPP data sizes (LPPDataHelpers.h:69-119; the default branch returns 1 for an unknown type, but we
// stop there so an unknown/variable entry can never make the parser read the wrong offsets).
size_t lppTypeLen(uint8_t type) {
  switch (type) {
    case 0:   // digital input
    case 1:   // digital output
    case 102: // presence
    case 104: // relative humidity
    case 120: // percentage
    case 142: // switch
      return 1;
    case 2:   // analog input
    case 3:   // analog output
    case 101: // luminosity
    case 103: // temperature
    case 115: // barometric pressure
    case 116: // voltage
    case 117: // current
    case 121: // altitude
    case 125: // concentration
    case 128: // power
    case 132: // direction
      return 2;
    case 135: // colour
      return 3;
    case 100: // generic sensor
    case 118: // frequency
    case 130: // distance
    case 131: // energy
    case 133: // unix time
      return 4;
    case 113: // accelerometer
    case 134: // gyrometer
      return 6;
    case 136: // GPS
      return 9;
    default:
      return 0;
  }
}

bool regionTokenOk(const char* token, size_t len) {
  if (len == 0 || len > (size_t)kRegionNameMax) return false;
  if (len == 1 && token[0] == '*') return true;
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = (unsigned char)token[i];
    if (c < 0x20 || c > 0x7E) return false;
    if (c == ',') return false;
  }
  return true;
}

bool validPathLenByte(uint8_t path_len) {
  const uint8_t hash_size = (uint8_t)((path_len >> 6) + 1);
  const uint8_t count = (uint8_t)(path_len & 63);
  if (hash_size == 4) return false;
  return (size_t)count * hash_size <= meshcore::kMaxPath;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- login reply
bool parseLoginReplyStrict(const uint8_t* plain, size_t len, LoginAnswer* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  // S556 B-1: encryptThenMAC zero-pads to whole 16-byte blocks and returns the block-aligned plaintext
  // (mc_wire.cpp:14-35, 39-60). Upstream handleLoginReq's WHOLE record is 13 bytes: clock(4) +
  // RESP_SERVER_LOGIN_OK(1) + 0(1) + is_admin(1) + permissions(1) + random(4) + FIRMWARE_VER_LEVEL(1)
  // (MyMesh.cpp:135-144), so it arrives as 16 bytes. A legacy "OK" record (4+2) is 16 bytes too.
  // A longer plaintext is another answer: RepeaterStats is 4+56 = 60 bytes -> 64 padded, and its first
  // body bytes (battery mV, tx queue) can be zero, so the block bound is what keeps B-10's step matching
  // from ever calling that a login answer.
  if (len > meshcore::kBlockBytes) return false;
  const uint32_t clock = le32(plain);
  LoginAnswer a;
  // Legacy repeaters answered the two bytes "OK" (BaseChatMesh's companion MyMesh.cpp:695-710).
  if (len >= 6 && plain[4] == 'O' && plain[5] == 'K') {
    a.ok        = true;
    a.legacy    = true;
    a.admin     = true;
    a.clock     = clock;
    a.clockValid = clock >= kPingClockRealSince;
    *out = a;
    return true;
  }
  // Current MeshCore (MyMesh.cpp:135-144):
  //   clock(4) | RESP_SERVER_LOGIN_OK(0) | 0 | is_admin | permissions | random(4) | FIRMWARE_VER_LEVEL
  if (len < 13) return false;
  if (plain[4] != 0 || plain[5] != 0) return false;
  if (plain[6] > 1) return false;
  // S556: the low two bits are the ACL role (PERM_ACL_ROLE_MASK, ClientACL.h:7; isAdmin() tests them at
  // ClientACL.h:41). Upstream keeps any upper permission bits an admin gave with setperm
  // (ClientACL.cpp:139 applyPermissions) and only replaces the role on login
  // (MyMesh.cpp:122-123: permissions &= ~0x03; permissions |= perms), and the reply carries that whole
  // byte (MyMesh.cpp:140). So accept any byte here; role = plain[7] & 0x03, and keep the byte as sent.
  constexpr uint8_t kPermAclRoleMask = 0x03;
  constexpr uint8_t kPermAclAdmin    = 0x03;   // PERM_ACL_ADMIN (ClientACL.h:11)
  const uint8_t     role             = (uint8_t)(plain[7] & kPermAclRoleMask);
  a.ok          = true;
  a.admin       = role == kPermAclAdmin;
  a.permissions = plain[7];
  a.fwLevel     = plain[12];
  a.clock       = clock;
  a.clockValid  = clock >= kPingClockRealSince;
  *out = a;
  return true;
}

// ----------------------------------------------------------------------------------------------- telemetry
bool parseTelemetryAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, Telemetry* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  *out = Telemetry();
  if (le32(plain) != expected_tag) return false;

  const uint8_t* p = plain + 4;
  const size_t   n = len - 4;
  size_t         i = 0;
  bool           have_v = false, have_t = false;
  uint16_t       mv = 0;
  float          volts = 0.0f, temp = 0.0f;
  bool           saw_zero = false;
  bool           parsed_any = false;

  while (i + 2 <= n) {
    const uint8_t channel = p[i];
    const uint8_t type    = p[i + 1];
    // The repeater's block padding is zeroes after the LPP body. Channel 0 type 0 is never an entry this
    // device asks for (TELEM_CHANNEL_SELF = 1); stop there instead of decoding padding as digital inputs.
    if (channel == 0 && type == 0) break;
    const size_t dl = lppTypeLen(type);
    if (dl == 0 || i + 2 + dl > n) break;
    const uint8_t* d = p + i + 2;
    if (type == 116 && dl == 2) {   // LPP_VOLTAGE: 2 B unsigned, 0.01 V
      const uint16_t raw = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
      const float    v   = (float)raw / 100.0f;
      if (!have_v || channel == 1) {
        volts    = v;
        mv       = (uint16_t)(raw * 10u);   // 0.01 V = 10 mV
        have_v   = true;
        parsed_any = true;
      }
    } else if (type == 103 && dl == 2) {   // LPP_TEMPERATURE: 2 B signed, 0.1 C
      const uint16_t raw_u = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
      const int32_t  raw   = (raw_u & 0x8000u) ? ((int32_t)raw_u - 65536) : (int32_t)raw_u;
      if (raw == 0) {
        // 0.0 C cannot be told apart from a board with no sensor (ESP32Board.h:58-66 encodes 0.0 and
        // simple_repeater only tests isnan(), MyMesh.cpp:253-256). Keep no reading rather than a fake 0.0.
        saw_zero = true;
      } else if (!have_t || channel == 1) {
        temp = (float)raw / 10.0f;
        have_t = true;
        parsed_any = true;
      }
    } else {
      parsed_any = true;
    }
    i += 2 + dl;
  }
  out->valid       = parsed_any || (have_v || have_t || saw_zero);
  out->haveVoltage = have_v;
  out->voltageV    = volts;
  out->voltageMv   = mv;
  out->haveTemp    = have_t;
  out->tempC       = temp;
  out->sawZeroTemp = saw_zero;
  return out->valid;
}

// ---------------------------------------------------------------------------------------------- neighbours
bool parseNeighboursAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, uint8_t prefix_len,
                           PingNamer namer, void* namer_ctx, Neighbours* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  *out = Neighbours();
  if (le32(plain) != expected_tag) return false;
  if (prefix_len == 0 || prefix_len > sizeof(out->items[0].prefix)) return false;

  const uint8_t* p = plain + 4;
  const size_t   n = len - 4;
  if (n < 4) return false;
  const uint16_t total   = le16(p);
  const uint16_t results = le16(p + 2);
  p += 4;
  const size_t remain = n - 4;
  const size_t entry = (size_t)prefix_len + 4 + 1;
  if ((size_t)results * entry > remain) return false;   // every declared entry must be present
  if (results == 0) {
    // S556 B-1/B-10: a zero-result answer ends after total/results; the rest of the block-aligned
    // plaintext is zero padding. A login reply carries a random 4-byte blob there, so it cannot
    // pose as a zero-neighbour answer.
    for (size_t i = 0; i < remain; ++i) {
      if (p[i] != 0) return false;
    }
  }

  out->valid   = true;
  out->total   = total;
  out->results = results;
  for (uint16_t i = 0; i < results && out->count < kPingNeighbourCount; ++i) {
    Neighbour& nb = out->items[out->count];
    nb.prefixLen = prefix_len;
    memcpy(nb.prefix, p, prefix_len);
    p += prefix_len;
    nb.secsAgo = le32(p);
    p += 4;
    nb.snr4 = (int8_t)*p++;
    nb.named = false;
    nb.name[0] = '\0';
    if (namer != nullptr) {
      char tmp[32] = "";
      if (namer(nb.prefix, nb.prefixLen, namer_ctx, tmp, sizeof(tmp)) && tmp[0] != '\0') {
        snprintf(nb.name, sizeof(nb.name), "%s", tmp);
        nb.named = true;
      }
    }
    ++out->count;
  }
  return true;
}

// ----------------------------------------------------------------------------------------------- owner info
bool parseOwnerInfoAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, OwnerInfo* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  *out = OwnerInfo();
  if (le32(plain) != expected_tag) return false;

  char text[196] = "";
  textBeforeNul(plain + 4, len - 4, text, sizeof(text));
  // MyMesh.cpp:373: sprintf("%s\n%s\n%s", FIRMWARE_VERSION, node_name, owner_info).
  // Full OM's parser falls back to 2 lines -> (name, owner) when firmware is absent.
  const char* l1 = strchr(text, '\n');
  char fw[24] = "", nm[32] = "", ow[120] = "";
  if (l1 == nullptr) {
    trimCopy(text, strlen(text), nm, sizeof(nm));
  } else {
    const char* l2 = strchr(l1 + 1, '\n');
    if (l2 == nullptr) {
      // 2-line form: name \n owner
      trimCopy(l1 + 1, strlen(l1 + 1), ow, sizeof(ow));
      trimCopy(text, (size_t)(l1 - text), nm, sizeof(nm));
    } else {
      trimCopy(text, (size_t)(l1 - text), fw, sizeof(fw));
      trimCopy(l1 + 1, (size_t)(l2 - (l1 + 1)), nm, sizeof(nm));
      trimCopy(l2 + 1, strlen(l2 + 1), ow, sizeof(ow));
    }
  }
  snprintf(out->firmware, sizeof(out->firmware), "%s", fw);
  snprintf(out->name, sizeof(out->name), "%s", nm);
  snprintf(out->owner, sizeof(out->owner), "%s", ow);
  out->valid = out->firmware[0] != '\0' || out->name[0] != '\0' || out->owner[0] != '\0';
  return out->valid;
}

// ---------------------------------------------------------------------------------------------- anon owner
bool parseAnonOwnerAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, AnonOwner* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  *out = AnonOwner();
  if (le32(plain) != expected_tag) return false;
  if (len < 4 + 4 + 1) return false;   // the handler always writes at least the "name\nowner" newline

  out->clock      = le32(plain + 4);
  out->clockValid = out->clock >= kPingClockRealSince;
  char text[196] = "";
  textBeforeNul(plain + 8, len - 8, text, sizeof(text));
  const char* nl = strchr(text, '\n');
  if (nl == nullptr) {
    trimCopy(text, strlen(text), out->name, sizeof(out->name));
  } else {
    trimCopy(text, (size_t)(nl - text), out->name, sizeof(out->name));
    trimCopy(nl + 1, strlen(nl + 1), out->owner, sizeof(out->owner));
  }
  out->valid = true;   // the repeater answered with its clock; an empty name/owner is still an answer
  return true;
}

// --------------------------------------------------------------------------------------------- anon regions
bool parseAnonRegionsAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, AnonRegions* out) {
  if (plain == nullptr || out == nullptr || len < 4) return false;
  *out = AnonRegions();
  if (le32(plain) != expected_tag) return false;
  if (len < 4 + 4) return false;

  out->clock      = le32(plain + 4);
  out->clockValid = out->clock >= kPingClockRealSince;

  char body[196] = "";
  textBeforeNul(plain + 8, len - 8, body, sizeof(body));
  // RegionMap::exportNamesTo (RegionMap.cpp:319-345) writes comma-separated names, no spaces, no trailing
  // comma, "*" for the wildcard. Split on ',' — full OM's glued string came from not splitting.
  const char* p = body;
  while (*p != '\0') {
    const char* comma = strchr(p, ',');
    const size_t raw_len = comma != nullptr ? (size_t)(comma - p) : strlen(p);
    // Trim ASCII spaces/CR around each token.
    size_t a = 0, b = raw_len;
    while (a < b && (p[a] == ' ' || p[a] == '\r' || p[a] == '\n' || p[a] == '\t')) ++a;
    while (b > a && (p[b - 1] == ' ' || p[b - 1] == '\r' || p[b - 1] == '\n' || p[b - 1] == '\t')) --b;
    const size_t tlen = b - a;
    char token[kRegionNameMax + 1] = "";
    if (regionTokenOk(p + a, tlen)) {
      const size_t copy = tlen <= (size_t)kRegionNameMax ? tlen : (size_t)kRegionNameMax;
      memcpy(token, p + a, copy);
      token[copy] = '\0';
      bool dup = false;
      for (int i = 0; i < out->count; ++i) {
        if (strcmp(out->names[i], token) == 0) {
          dup = true;
          break;
        }
      }
      if (!dup) {
        if (out->count < kPingMaxRegions) {
          snprintf(out->names[out->count], sizeof(out->names[out->count]), "%s", token);
          ++out->count;
        } else {
          out->truncated = true;
        }
      }
    } else if (tlen > 0) {
      out->truncated = true;   // a token we could not represent (too long / strange bytes)
    }
    if (comma == nullptr) break;
    p = comma + 1;
  }
  out->valid = true;
  return true;
}

// -------------------------------------------------------------------------------------------------- trace
bool buildOutAndBackTracePath(uint8_t hashSize, const uint8_t* relays, uint8_t relayHops,
                              const uint8_t targetPub[meshcore::kPubKeyBytes], TracePlan* out) {
  if (out == nullptr || targetPub == nullptr) return false;
  if (relays == nullptr && relayHops > 0) return false;
  // Our TRACE frame builder (node_ops.cpp:88-104) encodes hashSize 1 or 2 in flags bits 0..1. A stored
  // 3-byte route cannot be expressed (upstream Mesh.cpp:50 uses 1 << (flags & 3): 1, 2, 4, 8 bytes).
  if (hashSize != 1 && hashSize != 2) return false;
  const size_t entries = (size_t)relayHops * 2u + 1u;
  if (entries > (size_t)kPingTraceMaxEntries) return false;
  const size_t bytes = entries * hashSize;
  if (bytes > (size_t)kPingTraceMaxPathBytes || bytes > meshcore::kMaxPath) return false;

  TracePlan p;
  p.entries  = (uint8_t)entries;
  p.relays   = relayHops;
  p.hashSize = hashSize;
  p.flags    = (uint8_t)(hashSize - 1);
  p.pathBytes = (uint8_t)bytes;
  size_t at = 0;
  for (uint8_t i = 0; i < relayHops; ++i) {
    memcpy(&p.path[at], &relays[(size_t)i * hashSize], hashSize);
    at += hashSize;
  }
  memcpy(&p.path[at], targetPub, hashSize);   // the far repeater appears ONCE
  at += hashSize;
  for (uint8_t i = relayHops; i > 0; --i) {
    memcpy(&p.path[at], &relays[(size_t)(i - 1) * hashSize], hashSize);
    at += hashSize;
  }
  uint32_t timeout = kPingTraceTimeoutMinMs + kPingTraceTimeoutPerEntryMs * (uint32_t)entries;
  if (timeout < kPingTraceTimeoutMinMs) timeout = kPingTraceTimeoutMinMs;
  if (timeout > 30000u) timeout = 30000u;
  p.timeoutMs = timeout;
  *out = p;
  return true;
}

namespace {

// The shared TRACE head check, plus the upstream end-of-path test (Mesh.cpp:53-57):
//   offset = pkt->path_len << path_sz;  if (offset >= hashes_len) -> onTraceRecv.
// `pkt.path_len` on a TRACE is the count of appended SNR bytes (Mesh.cpp:58), not a hash-count encoding.
bool traceHead(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan, size_t* hashes_len,
               uint32_t* offset) {
  if (pkt.type() != 0x09 || pkt.route() != kRouteDirect) return false;
  if (pkt.payload == nullptr || pkt.payload_len < 9) return false;
  if (plan.entries == 0 || plan.hashSize == 0 || plan.pathBytes == 0) return false;
  if (le32(pkt.payload) != expected_tag) return false;
  const uint8_t flags    = pkt.payload[8];
  const uint8_t hashSize = (uint8_t)(1u << (flags & 0x03u));
  if (hashSize != plan.hashSize) return false;
  const size_t n = (size_t)pkt.payload_len - 9;
  if (n < (size_t)plan.entries * plan.hashSize) return false;
  if (hashes_len != nullptr) *hashes_len = n;
  if (offset != nullptr) *offset = (uint32_t)pkt.path_len << (flags & 0x03u);
  return true;
}

}  // namespace

bool pingTracePathComplete(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan) {
  size_t hashes_len = 0;
  uint32_t offset = 0;
  if (!traceHead(pkt, expected_tag, plan, &hashes_len, &offset)) return false;
  return offset >= (uint32_t)hashes_len;
}

bool pingTraceIsPartialCopy(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan) {
  size_t hashes_len = 0;
  uint32_t offset = 0;
  if (!traceHead(pkt, expected_tag, plan, &hashes_len, &offset)) return false;
  return offset < (uint32_t)hashes_len;
}

bool parsePingTraceAnswer(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan,
                          const char* targetName, PingNamer namer, void* namer_ctx, int signal_dbm,
                          PingTrace* out) {
  if (out == nullptr) return false;
  *out = PingTrace();
  // S556 B-3: only a COMPLETE out-and-back answer is accepted; a relay's partial copy keeps the step waiting
  // (Mesh.cpp:53-57's end-of-path rule).
  if (!pingTracePathComplete(pkt, expected_tag, plan)) return false;

  // The received TRACE frame's header path holds one SNR byte per forwarding entry (Mesh.cpp:50-58 increments
  // pkt->path_len directly), so pkt.path_len is that count (<= 63, never a hash-count encoding).
  const uint8_t snr_hops = (uint8_t)(pkt.path_len > plan.entries ? plan.entries : pkt.path_len);
  if (snr_hops == 0) return false;

  auto entryName = [&](uint8_t idx, char* dst, size_t cap) {
    if (idx >= plan.entries) {
      snprintf(dst, cap, "?");
      return;
    }
    const uint8_t* h = &plan.path[(size_t)idx * plan.hashSize];
    if (idx == plan.relays && targetName != nullptr && targetName[0] != '\0') {
      snprintf(dst, cap, "%s", targetName);
      return;
    }
    if (namer != nullptr) {
      char tmp[32] = "";
      if (namer(h, plan.hashSize, namer_ctx, tmp, sizeof(tmp)) && tmp[0] != '\0') {
        snprintf(dst, cap, "%s", tmp);
        return;
      }
    }
    hexBytes(h, plan.hashSize, dst, cap);
  };

  PingTrace t;
  t.entries  = plan.entries;
  t.hashSize = plan.hashSize;
  t.valid    = true;

  const int total_segments = (int)snr_hops + 1;
  t.totalSegments = total_segments;
  char prev[32] = "us";
  for (int i = 0; i < (int)snr_hops && t.count < kMaxPingTraceSegments; ++i) {
    char to[32] = "";
    entryName((uint8_t)i, to, sizeof(to));
    PingTraceSegment& s = t.seg[t.count];
    snprintf(s.label, sizeof(s.label), "%s -> %s", prev, to);
    s.haveSnr = true;
    s.snr4    = pkt.path != nullptr ? (int8_t)pkt.path[i] : 0;
    s.dim     = false;
    ++t.count;
    snprintf(prev, sizeof(prev), "%s", to);
  }
  // The final leg back to us: our own reading of the returning frame (dBm when the radio gave one).
  if (t.count < kMaxPingTraceSegments) {
    PingTraceSegment& s = t.seg[t.count];
    snprintf(s.label, sizeof(s.label), "%s -> us", prev);
    s.haveSignal = (signal_dbm >= -128 && signal_dbm <= 127 && signal_dbm != 0);
    s.signalDbm  = s.haveSignal ? (int8_t)signal_dbm : 0;
    s.dim        = !s.haveSignal;
    ++t.count;
  }
  *out = t;
  return true;
}

// -------------------------------------------------------------------------------------- battery and clock
int batteryApproxPercent(uint16_t milliVolts) {
  // full OM _mc_battery_approx_pct (mesh_mc.py:906-975): 4.20 V = 100 %, 3.30 V = 0 %, linear clamped.
  if (milliVolts <= kPingBatteryEmptyMv) return 0;
  if (milliVolts >= kPingBatteryFullMv) return 100;
  const float pct = ((float)milliVolts - (float)kPingBatteryEmptyMv) * 100.0f /
                    (float)(kPingBatteryFullMv - kPingBatteryEmptyMv);
  int out = (int)(pct + 0.5f);
  if (out < 0) out = 0;
  if (out > 100) out = 100;
  return out;
}

int batteryPingText(char* out, size_t cap, uint16_t milliVolts) {
  if (out == nullptr || cap == 0) return 0;
  if (!batteryPlausible(milliVolts)) {
    snprintf(out, cap, "n/a");
    return (int)strlen(out);
  }
  const int n = snprintf(out, cap, "%u.%02u V (~%d %%)", (unsigned)(milliVolts / 1000),
                         (unsigned)((milliVolts % 1000) / 10), batteryApproxPercent(milliVolts));
  return n > 0 ? n : 0;
}

void pingClockInfo(uint32_t repeaterClock, uint32_t ourEpoch, bool ourClockPlausible,
                   bool ourClockTrustworthy, ClockOffset* out) {
  if (out == nullptr) return;
  *out = ClockOffset();
  if (repeaterClock < kPingClockRealSince) {
    snprintf(out->text, sizeof(out->text), "unknown");
    return;
  }
  out->have = true;
  if (!ourClockPlausible) {
    snprintf(out->text, sizeof(out->text), "unknown");
    return;
  }
  out->checked  = true;
  out->deltaSec = (int32_t)(repeaterClock - ourEpoch);
  const int32_t absd = out->deltaSec < 0 ? -out->deltaSec : out->deltaSec;
  out->wrong = ourClockTrustworthy && absd > kPingClockWrongSec;
  if (out->wrong)
    snprintf(out->text, sizeof(out->text), "%+ld s (wrong)", (long)out->deltaSec);
  else
    snprintf(out->text, sizeof(out->text), "%+ld s", (long)out->deltaSec);
}

// ------------------------------------------------------------------------------------------- honest words
const char* pingPasswordSourceText(PingPasswordSource s) {
  switch (s) {
    case PingPasswordSource::Saved: return "saved";
    case PingPasswordSource::Typed: return "typed";
    case PingPasswordSource::Blank:
    default: return "blank";
  }
}

const char* pingHonestResult(const PingResult& r) {
  if (r.loginOk) return "";
  if (!r.finished) return "";
  if (r.anyAnswered) return r.hasSavedPassword ? kPingNoAnswerSaved : kPingNoAnswerReachable;
  // S556 B-I3: our own budget stopped every anonymous step, so the repeater was never asked.
  if (r.anonOwnerRateLimited || r.anonRegionsRateLimited) return kPingRateLimited;
  if (r.hasSavedPassword) return kPingNoAnswerSaved;
  return kPingNoAnswerNothing;
}

// S556 F5: the Password action is prominent only when the login got no answer (one of the three wordings);
// a rate-limited Ping is not a password problem and keeps it quiet (exclude it even when another anonymous
// step answered, so a partially refused result never nags for a password).
bool pingPasswordActionProminent(const PingResult& r) {
  if (!r.finished || r.cancelled || r.loginOk || !r.loginTried) return false;
  if (r.anonOwnerRateLimited || r.anonRegionsRateLimited) return false;
  const char* w = pingHonestResult(r);
  return w == kPingNoAnswerSaved || w == kPingNoAnswerReachable || w == kPingNoAnswerNothing;
}

// ------------------------------------------------------------------------------------- anonymous budget (B-I3)
namespace {

// Live stamps are the ones inside the sliding 180 s window, oldest first. Returns the live count.
int pruneStamps(const AnonBudgetEntry& e, uint32_t nowMs, uint32_t* live) {
  int n = 0;
  for (int i = 0; i < (int)e.count && i < kAnonMaxRequests; ++i) {
    if ((uint32_t)(nowMs - e.stamps[i]) < kAnonWindowMs) live[n++] = e.stamps[i];
  }
  return n;
}

const AnonBudgetEntry* findBudgetKey(const AnonBudget& b, const uint8_t key[meshcore::kPubKeyBytes]) {
  if (key == nullptr) return nullptr;
  for (int i = 0; i < kAnonBudgetKeys; ++i) {
    if (b.entries[i].count > 0 && memcmp(b.entries[i].key, key, meshcore::kPubKeyBytes) == 0)
      return &b.entries[i];
  }
  return nullptr;
}

// The entry for `key`: the existing one, a free slot, or the slot whose newest stamp is oldest (LRU).
AnonBudgetEntry& slotFor(AnonBudget& b, const uint8_t key[meshcore::kPubKeyBytes]) {
  int free_slot = -1;
  int oldest_slot = 0;
  uint32_t oldest_newest = 0;
  bool have_oldest = false;
  for (int i = 0; i < kAnonBudgetKeys; ++i) {
    AnonBudgetEntry& e = b.entries[i];
    if (e.count > 0 && memcmp(e.key, key, meshcore::kPubKeyBytes) == 0) return e;
    if (e.count == 0) {
      if (free_slot < 0) free_slot = i;
      continue;
    }
    const uint32_t newest = e.stamps[e.count - 1];
    if (!have_oldest || (int32_t)(newest - oldest_newest) < 0) {
      oldest_newest = newest;
      oldest_slot = i;
      have_oldest = true;
    }
  }
  return b.entries[free_slot >= 0 ? free_slot : oldest_slot];
}

}  // namespace

uint32_t AnonBudget::waitSeconds(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs) const {
  const AnonBudgetEntry* e = findBudgetKey(*this, key);
  if (e == nullptr) return 0;
  uint32_t live[kAnonMaxRequests];
  const int n = pruneStamps(*e, nowMs, live);
  if (n < kAnonMaxRequests) return 0;
  const uint32_t elapsed = (uint32_t)(nowMs - live[0]);
  const uint32_t remain = kAnonWindowMs > elapsed ? kAnonWindowMs - elapsed : 1;
  return (remain + 999u) / 1000u;
}

bool AnonBudget::canSend(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs, uint32_t* waitSec) const {
  const uint32_t wait = waitSeconds(key, nowMs);
  if (waitSec != nullptr) *waitSec = wait;
  return wait == 0;
}

void AnonBudget::noteSent(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs) {
  if (key == nullptr) return;
  AnonBudgetEntry& e = slotFor(*this, key);
  if (e.count == 0 || memcmp(e.key, key, meshcore::kPubKeyBytes) != 0) {
    e = AnonBudgetEntry();
    memcpy(e.key, key, meshcore::kPubKeyBytes);
  }
  uint32_t live[kAnonMaxRequests];
  int n = pruneStamps(e, nowMs, live);
  if (n >= kAnonMaxRequests) {
    // Defensive: never called when canSend() refused. Keep the newest four.
    for (int i = 1; i < n; ++i) live[i - 1] = live[i];
    n = kAnonMaxRequests - 1;
  }
  memcpy(e.stamps, live, (size_t)n * sizeof(uint32_t));
  e.stamps[n++] = nowMs;
  e.count = (uint8_t)n;
}

// S556 F7-1: remember when each repeater's last login went out and how long it waits. Only a login that
// really went on the air must be recorded (the caller records after queueing), and the record survives the
// current Ping's cancel/restart so the next Ping cannot mistake its LOGIN_OK for the earlier one's.
void PingLoginHistory::noteSent(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs, uint32_t waitMs) {
  if (key == nullptr || waitMs == 0) return;
  int match = -1, free_slot = -1, oldest = 0;
  for (int i = 0; i < kPingLoginHistoryKeys; ++i) {
    Entry& e = entries[i];
    if (!e.used) {
      if (free_slot < 0) free_slot = i;
      continue;
    }
    if (memcmp(e.key, key, meshcore::kPubKeyBytes) == 0) {
      match = i;
      break;
    }
    if ((int32_t)(e.sentMs - entries[oldest].sentMs) < 0) oldest = i;
  }
  const int idx = match >= 0 ? match : (free_slot >= 0 ? free_slot : oldest);
  Entry& e = entries[idx];
  memcpy(e.key, key, meshcore::kPubKeyBytes);
  e.sentMs = nowMs;
  e.waitMs = waitMs;
  e.used = true;
}

bool PingLoginHistory::holdAt(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs,
                              uint32_t* untilMs) const {
  if (key == nullptr) return false;
  for (int i = 0; i < kPingLoginHistoryKeys; ++i) {
    const Entry& e = entries[i];
    if (!e.used || memcmp(e.key, key, meshcore::kPubKeyBytes) != 0) continue;
    const uint32_t until = e.sentMs + e.waitMs;
    if ((int32_t)(until - nowMs) <= 0) return false;
    if (untilMs != nullptr) *untilMs = until;
    return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------------- step machine
void PingMachine::reset() {
  r_ = PingResult();
  ph_ = PingPhase::Idle;
  st_ = PingStep::Idle;
  deadline_ms_ = 0;
  expected_tag_ = 0;
  memset(route_, 0, sizeof(route_));
  route_len_ = 0xFF;
  login_flood_ = false;
  plan_ready_ = false;
  plan_ = TracePlan();
  started_count_ = 0;
  our_epoch_ = 0;
  our_plausible_ = false;
  our_trustworthy_ = false;
  direct_hash_bytes_ = 2;
  cancelled_step_ = PingStep::Idle;
  cancelled_tag_ = 0;
  attempt_sent_ms_ = 0;
  // S556 F7-1: only the current Ping's hold resets; login_history_ stays across starts.
  login_held_ = false;
  login_hold_until_ = 0;
}

bool PingMachine::start(const PingConfig& cfg, uint32_t nowMs) {
  reset();
  r_.startedMs = nowMs;
  r_.active = true;
  memcpy(r_.key, cfg.key, sizeof(r_.key));
  snprintf(r_.name, sizeof(r_.name), "%s", cfg.name);
  r_.hasSavedPassword = cfg.hasSavedPassword;
  // S556 F5: older callers only set hasSavedPassword; a true value means the saved source unless the caller
  // named one explicitly.
  r_.passwordSource = cfg.passwordSource;
  if (r_.passwordSource == PingPasswordSource::Blank && cfg.hasSavedPassword)
    r_.passwordSource = PingPasswordSource::Saved;
  r_.rememberPasswords = cfg.rememberPasswords;
  r_.passwordCleared = cfg.passwordCleared;
  r_.initialRouteKnown = cfg.routeKnown && cfg.outPathLen != 0xFF && validPathLenByte(cfg.outPathLen);
  r_.routeKnown = r_.initialRouteKnown;
  our_epoch_ = cfg.ourEpoch;
  our_plausible_ = cfg.ourClockPlausible;
  our_trustworthy_ = cfg.ourClockTrustworthy;
  direct_hash_bytes_ = cfg.directHashBytes;
  if (r_.initialRouteKnown) {
    route_len_ = cfg.outPathLen;
    const uint8_t hash_size = (uint8_t)((route_len_ >> 6) + 1);
    const uint8_t hops = (uint8_t)(route_len_ & 63);
    if (hops > 0) memcpy(route_, cfg.outPath, (size_t)hops * hash_size);
    r_.routeLen = route_len_;
  } else {
    route_len_ = 0xFF;
    r_.routeLen = 0xFF;
  }
  login_flood_ = (route_len_ == 0xFF);
  // S556 F7-1: a restarted Ping (or one to the same repeater inside the earlier login's wait) keeps its
  // Login step in Send until the earlier login could no longer be the one answering.
  if (login_history_.holdAt(r_.key, nowMs, &login_hold_until_)) {
    login_held_ = true;
    r_.waitEarlierLogin = true;
  }
  enterStep(PingStep::Login, nowMs);
  return true;
}

void PingMachine::enterStep(PingStep ns, uint32_t nowMs) {
  st_ = ns;
  r_.step = ns;
  expected_tag_ = 0;
  deadline_ms_ = 0;
  if (ns == PingStep::Done) {
    finish(nowMs);
    return;
  }
  ph_ = PingPhase::Send;
  ++started_count_;
  if (ns == PingStep::Trace) {
    plan_ready_ = false;
    plan_ = TracePlan();
  }
  if (ns == PingStep::Login) login_flood_ = (route_len_ == 0xFF);
  switch (ns) {
    case PingStep::Login:      snprintf(r_.stepText, sizeof(r_.stepText), "login"); break;
    case PingStep::Status:     snprintf(r_.stepText, sizeof(r_.stepText), "status"); break;
    case PingStep::Telemetry:  snprintf(r_.stepText, sizeof(r_.stepText), "telemetry"); break;
    case PingStep::Neighbours: snprintf(r_.stepText, sizeof(r_.stepText), "neighbours"); break;
    case PingStep::OwnerInfo:  snprintf(r_.stepText, sizeof(r_.stepText), "owner info"); break;
    case PingStep::AnonOwner:  snprintf(r_.stepText, sizeof(r_.stepText), "owner"); break;
    case PingStep::AnonRegions: snprintf(r_.stepText, sizeof(r_.stepText), "regions"); break;
    case PingStep::Trace:      snprintf(r_.stepText, sizeof(r_.stepText), "trace"); break;
    default:                   r_.stepText[0] = '\0'; break;
  }
  refreshProgress();
}

void PingMachine::refreshProgress() {
  r_.stepIndex = started_count_;
  const bool rk = route_len_ != 0xFF;
  uint8_t after = 0;
  switch (st_) {
    case PingStep::Login:
      // Before the login result we show the success branch's plan; it shrinks when the login fails.
      after = (uint8_t)(4 + (rk ? 1 : 0) + (rk ? 1 : 0));
      break;
    case PingStep::Status:     after = (uint8_t)(3 + (rk ? 2 : 0)); break;
    case PingStep::Telemetry:  after = (uint8_t)(2 + (rk ? 2 : 0)); break;
    case PingStep::Neighbours: after = (uint8_t)(1 + (rk ? 2 : 0)); break;
    case PingStep::OwnerInfo:  after = (uint8_t)(rk ? 2 : 0); break;
    case PingStep::AnonOwner:  after = (uint8_t)(1 + (rk ? 1 : 0)); break;
    case PingStep::AnonRegions: after = (uint8_t)(rk ? 1 : 0); break;
    default: after = 0; break;
  }
  uint8_t total = (uint8_t)(started_count_ + after);
  if (total < r_.stepIndex) total = r_.stepIndex;
  r_.stepTotal = total;
}

bool PingMachine::prepareTrace(uint32_t nowMs) {
  if (st_ != PingStep::Trace || ph_ != PingPhase::Send) return false;
  if (plan_ready_) return true;
  const uint8_t hops = (route_len_ == 0xFF) ? 0 : (uint8_t)(route_len_ & 63);
  uint8_t hs = (hops == 0) ? direct_hash_bytes_ : (uint8_t)((route_len_ >> 6) + 1);
  TracePlan p;
  bool ok = false;
  if (hs == 1 || hs == 2) ok = buildOutAndBackTracePath(hs, route_, hops, r_.key, &p);
  if (!ok) {
    r_.traceTried = true;
    r_.traceSkipped = true;
    r_.traceSkipReason = (hs != 1 && hs != 2) ? "3-byte path hashes" : "route too long";
    advance(nowMs);
    return false;
  }
  plan_ = p;
  plan_ready_ = true;
  return true;
}

void PingMachine::noteSent(uint32_t tag, uint32_t nowMs) {
  if (ph_ != PingPhase::Send) return;
  // S556 F7-1: never accept a Login send while the earlier login's answer window is still open.
  if (st_ == PingStep::Login && heldForEarlierLogin(nowMs)) return;
  expected_tag_ = tag;
  // S556 F8: one wait value for every step, and the login history records the login's REAL wait so a
  // restarted Ping holds for the whole window the earlier login could still be answered in.
  const uint32_t waitMs = (st_ == PingStep::Login) ? kPingLoginTimeoutMs
                        : (st_ == PingStep::Trace && plan_ready_) ? plan_.timeoutMs
                        : kPingRequestTimeoutMs;
  if (st_ == PingStep::Login) {
    r_.loginTried = true;
    login_history_.noteSent(r_.key, nowMs, waitMs);
    login_held_ = false;
    login_hold_until_ = 0;
    r_.waitEarlierLogin = false;
  } else if (st_ == PingStep::Status) {
    r_.statusTried = true;
  } else if (st_ == PingStep::Telemetry) {
    r_.telemetryTried = true;
  } else if (st_ == PingStep::Neighbours) {
    r_.neighboursTried = true;
  } else if (st_ == PingStep::OwnerInfo) {
    r_.ownerInfoTried = true;
  } else if (st_ == PingStep::AnonOwner) {
    r_.anonOwnerTried = true;
  } else if (st_ == PingStep::AnonRegions) {
    r_.anonRegionsTried = true;
  } else if (st_ == PingStep::Trace) {
    r_.traceTried = true;
  }
  attempt_sent_ms_ = nowMs;
  deadline_ms_ = nowMs + waitMs;
  ph_ = PingPhase::Wait;
  ++r_.packets;
}

void PingMachine::noteSendFailed(uint32_t nowMs) {
  if (ph_ != PingPhase::Send) return;
  if (st_ == PingStep::Login) {
    r_.loginTried = true;
    login_held_ = false;
    login_hold_until_ = 0;
    r_.waitEarlierLogin = false;
  } else if (st_ == PingStep::Status) r_.statusTried = true;
  else if (st_ == PingStep::Telemetry) r_.telemetryTried = true;
  else if (st_ == PingStep::Neighbours) r_.neighboursTried = true;
  else if (st_ == PingStep::OwnerInfo) r_.ownerInfoTried = true;
  else if (st_ == PingStep::AnonOwner) r_.anonOwnerTried = true;
  else if (st_ == PingStep::AnonRegions) r_.anonRegionsTried = true;
  else if (st_ == PingStep::Trace) r_.traceTried = true;
  advance(nowMs);
}

uint32_t PingMachine::ourEpochAt(uint32_t nowMs) const {
  // S556 B-8: our clock at the instant this reply arrived, not the one captured at Ping start.
  const uint32_t elapsed = nowMs >= r_.startedMs ? nowMs - r_.startedMs : 0;
  return our_epoch_ + elapsed / 1000u;
}

bool PingMachine::heldForEarlierLogin(uint32_t nowMs) {
  if (ph_ != PingPhase::Send || st_ != PingStep::Login) {
    r_.waitEarlierLogin = false;
    login_held_ = false;
    login_hold_until_ = 0;
    return false;
  }
  if (!login_held_) {
    r_.waitEarlierLogin = false;
    return false;
  }
  if ((int32_t)(nowMs - login_hold_until_) >= 0) {
    login_held_ = false;
    login_hold_until_ = 0;
    r_.waitEarlierLogin = false;
    return false;
  }
  r_.waitEarlierLogin = true;
  return true;
}

bool PingMachine::onLoginReply(const LoginAnswer& a, int signalDbm, bool haveSignal, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::Login) return false;
  // S556 F7-1: a reply can only answer a login this Ping actually sent, never an earlier one still open.
  if (login_held_) return false;
  r_.loginAnswered = true;
  r_.loginOk       = a.ok;
  r_.loginAdmin    = a.admin;
  r_.loginLegacy   = a.legacy;
  r_.loginPermissions = a.permissions;
  r_.loginFwLevel  = a.fwLevel;
  r_.loginClock    = a.clock;
  r_.loginClockValid = a.ok && a.clockValid;
  if (r_.loginOk) {
    r_.loginHaveRtt = true;
    // The RTT is measured from THIS login attempt's send, not from the Ping's start (the direct -> flood retry
    // would otherwise add the first attempt's timeout to the real round trip).
    r_.loginRttMs = attempt_sent_ms_ != 0 && nowMs >= attempt_sent_ms_ ? nowMs - attempt_sent_ms_ : 0;
    r_.loginHaveSignal = haveSignal && signalDbm != 0;
    r_.loginSignalDbm  = (signalDbm >= -128 && signalDbm <= 127) ? (int8_t)signalDbm : 0;
    if (r_.loginClockValid) {
      pingClockInfo(r_.loginClock, ourEpochAt(nowMs), our_plausible_, our_trustworthy_, &r_.clock);
    }
    r_.anyAnswered = true;
  }
  advance(nowMs);
  return true;
}

bool PingMachine::onStatusReply(const Status& s, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::Status) return false;
  r_.statusTried = true;
  r_.statusAnswered = s.valid;
  if (s.valid) {
    r_.status = s;
    r_.anyAnswered = true;
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onTelemetryReply(const Telemetry& t, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::Telemetry) return false;
  r_.telemetryTried = true;
  r_.telemetryAnswered = t.valid;
  if (t.valid) {
    r_.telemetry = t;
    r_.anyAnswered = true;
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onNeighboursReply(const Neighbours& n, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::Neighbours) return false;
  r_.neighboursTried = true;
  r_.neighboursAnswered = n.valid;
  if (n.valid) {
    r_.neighbours = n;
    r_.anyAnswered = true;
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onOwnerInfoReply(const OwnerInfo& o, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::OwnerInfo) return false;
  r_.ownerInfoTried = true;
  r_.ownerInfoAnswered = o.valid;
  if (o.valid) {
    r_.ownerInfo = o;
    r_.anyAnswered = true;
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onAnonOwnerReply(const AnonOwner& o, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::AnonOwner) return false;
  r_.anonOwnerTried = true;
  r_.anonOwnerAnswered = o.valid;
  if (o.valid) {
    r_.anonOwner = o;
    r_.anyAnswered = true;
    if (o.clockValid && (!r_.clock.have || !r_.loginClockValid)) {
      pingClockInfo(o.clock, ourEpochAt(nowMs), our_plausible_, our_trustworthy_, &r_.clock);
    }
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onAnonRegionsReply(const AnonRegions& regs, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::AnonRegions) return false;
  r_.anonRegionsTried = true;
  r_.anonRegionsAnswered = regs.valid;
  if (regs.valid) {
    r_.anonRegions = regs;
    r_.anyAnswered = true;
    if (regs.clockValid && (!r_.clock.have || !r_.loginClockValid)) {
      pingClockInfo(regs.clock, ourEpochAt(nowMs), our_plausible_, our_trustworthy_, &r_.clock);
    }
    advance(nowMs);
  } else {
    advance(nowMs);
  }
  return true;
}

bool PingMachine::onAnonRateLimited(uint32_t waitSec, uint32_t nowMs) {
  // S556 B-I3: nothing was transmitted; the step is honestly limited, not "no answer".
  if (ph_ != PingPhase::Send) return false;
  if (st_ != PingStep::AnonOwner && st_ != PingStep::AnonRegions) return false;
  if (waitSec < 1) waitSec = 1;
  if (st_ == PingStep::AnonOwner) {
    r_.anonOwnerRateLimited = true;
    r_.anonOwnerRetrySec = waitSec;
  } else {
    r_.anonRegionsRateLimited = true;
    r_.anonRegionsRetrySec = waitSec;
  }
  advance(nowMs);
  return true;
}

bool PingMachine::onTraceReply(const PingTrace& tr, uint32_t nowMs) {
  if (ph_ != PingPhase::Wait || st_ != PingStep::Trace) return false;
  r_.traceTried = true;
  r_.traceAnswered = tr.valid;
  if (tr.valid) {
    r_.trace = tr;
    r_.trace.haveRtt = true;
    r_.trace.rttMs = attempt_sent_ms_ != 0 && nowMs >= attempt_sent_ms_ ? nowMs - attempt_sent_ms_ : 0;
    r_.anyAnswered = true;
  }
  advance(nowMs);
  return true;
}

bool PingMachine::onBadReply(uint32_t nowMs) {
  if (ph_ != PingPhase::Wait) return false;
  if (st_ == PingStep::Login) {
    r_.loginAnswered = false;
    r_.loginOk = false;
  }
  advance(nowMs);
  return true;
}

bool PingMachine::onTimeout(uint32_t nowMs) {
  if (ph_ != PingPhase::Wait) return false;
  if ((int32_t)(nowMs - deadline_ms_) < 0) return false;
  if (st_ == PingStep::Login) {
    if (!login_flood_ && !r_.loginFloodRetried) {
      // ONE flood retry after a DIRECT login times out (stale route), as full OM does.
      r_.loginFloodRetried = true;
      login_flood_ = true;
      ph_ = PingPhase::Send;
      deadline_ms_ = 0;
      expected_tag_ = 0;
      refreshProgress();
      return true;
    }
    r_.loginAnswered = false;
    r_.loginOk = false;
    advance(nowMs);
    return false;
  }
  advance(nowMs);
  return false;
}

void PingMachine::advance(uint32_t nowMs) {
  switch (st_) {
    case PingStep::Login:
      if (r_.loginOk) enterStep(PingStep::Status, nowMs);
      else if (route_len_ != 0xFF) enterStep(PingStep::AnonOwner, nowMs);
      else enterStep(PingStep::Done, nowMs);
      break;
    case PingStep::Status:     enterStep(PingStep::Telemetry, nowMs); break;
    case PingStep::Telemetry:  enterStep(PingStep::Neighbours, nowMs); break;
    case PingStep::Neighbours: enterStep(PingStep::OwnerInfo, nowMs); break;
    case PingStep::OwnerInfo:
      if (route_len_ != 0xFF) enterStep(PingStep::AnonRegions, nowMs);
      else enterStep(PingStep::Done, nowMs);
      break;
    case PingStep::AnonOwner: enterStep(PingStep::AnonRegions, nowMs); break;
    case PingStep::AnonRegions:
      if (route_len_ != 0xFF) enterStep(PingStep::Trace, nowMs);
      else enterStep(PingStep::Done, nowMs);
      break;
    case PingStep::Trace: enterStep(PingStep::Done, nowMs); break;
    default: enterStep(PingStep::Done, nowMs); break;
  }
}

void PingMachine::onRouteLearned(const uint8_t* path, uint8_t pathLen, uint32_t nowMs) {
  (void)nowMs;
  if (path == nullptr || pathLen == 0xFF || !validPathLenByte(pathLen)) return;
  const uint8_t hash_size = (uint8_t)((pathLen >> 6) + 1);
  const uint8_t hops = (uint8_t)(pathLen & 63);
  route_len_ = pathLen;
  memset(route_, 0, sizeof(route_));
  if (hops > 0) memcpy(route_, path, (size_t)hops * hash_size);
  r_.routeKnown = true;
  r_.routeLen = pathLen;
  if (st_ == PingStep::Login) refreshProgress();
}

void PingMachine::finish(uint32_t nowMs) {
  st_ = PingStep::Done;
  r_.step = PingStep::Done;
  ph_ = PingPhase::Done;
  r_.active = false;
  r_.finished = true;
  r_.elapsedMs = nowMs >= r_.startedMs ? nowMs - r_.startedMs : 0;
  r_.stepIndex = started_count_;
  r_.stepTotal = started_count_;
  r_.waitEarlierLogin = false;
  login_held_ = false;
  login_hold_until_ = 0;
}

void PingMachine::cancel(uint32_t nowMs) {
  if (!running()) return;
  cancelled_step_ = (ph_ == PingPhase::Wait) ? st_ : PingStep::Idle;
  cancelled_tag_  = (ph_ == PingPhase::Wait) ? expected_tag_ : 0;
  r_.active = false;
  r_.cancelled = true;
  r_.finished = true;
  r_.elapsedMs = nowMs >= r_.startedMs ? nowMs - r_.startedMs : 0;
  r_.waitEarlierLogin = false;
  login_held_ = false;
  login_hold_until_ = 0;
  ph_ = PingPhase::Cancelled;
}

bool PingMachine::cancelledMatches(bool is_login, uint32_t tag) const {
  if (ph_ != PingPhase::Cancelled || cancelled_step_ == PingStep::Idle) return false;
  if (cancelled_step_ == PingStep::Login) return is_login;
  return !is_login && tag == cancelled_tag_;
}

// ------------------------------------------------------------------------------------------- sheet rows
namespace {

bool addRowSink(const char* label, const char* value, bool dim, bool (*sink)(void*, bool, const char*, const char*, bool), void* ctx) {
  return sink(ctx, true, label != nullptr ? label : "", value != nullptr ? value : "", dim);
}

struct SheetCounter { int n = 0; };
bool countSink(void* c, bool, const char*, const char*, bool) {
  static_cast<SheetCounter*>(c)->n++;
  return true;
}

struct SheetAt {
  int target = 0;
  int seen   = 0;
  bool found = false;
  om::ui::RxSheetLine* out = nullptr;
};
bool atSink(void* c, bool, const char* label, const char* value, bool dim) {
  SheetAt* a = static_cast<SheetAt*>(c);
  if (a->found) return false;
  if (a->seen == a->target) {
    if (a->out != nullptr) {
      snprintf(a->out->label, sizeof(a->out->label), "%s", label);
      snprintf(a->out->value, sizeof(a->out->value), "%s", value);
      a->out->dim = dim;
    }
    a->found = true;
    return false;
  }
  a->seen++;
  return true;
}

}  // namespace

// Emit every sheet row in order. The sink returns false to stop early (used by lineAt).
template <typename F>
static void emitPingRows(const PingResult& r, F&& add) {
  if (!r.active && !r.finished) return;

  // A long value (owner_info can hold 119 bytes and newlines) is split across sheet rows of at most 63 bytes
  // (the 64-byte value column), keeping newlines as row breaks and never cutting a UTF-8 sequence in half.
  auto addLongValue = [&](const char* label, const char* text, bool dim) {
    const char* p = text != nullptr ? text : "";
    if (*p == '\0') {
      add(label, "", dim);
      return;
    }
    bool first = true;
    while (*p != '\0') {
      size_t n = 0;
      while (p[n] != '\0' && p[n] != '\n' && n < 63) ++n;
      if (n == 63 && p[n] != '\0' && p[n] != '\n') {
        while (n > 0 && ((unsigned char)p[n] & 0xC0) == 0x80) --n;
        if (n == 0) n = 1;
      }
      char chunk[64];
      memcpy(chunk, p, n);
      chunk[n] = '\0';
      add(first ? label : "", chunk, dim);
      first = false;
      p += n;
      if (*p == '\n') {
        ++p;
        if (*p == '\0') break;
      }
    }
  };

  const bool password_prominent = pingPasswordActionProminent(r);
  const char* pw_src = pingPasswordSourceText(r.passwordSource);
  char quiet_pw[40];
  snprintf(quiet_pw, sizeof(quiet_pw), "%s, %c", pw_src, kPingPasswordKey);
  char prominent_pw[48];
  snprintf(prominent_pw, sizeof(prominent_pw), "%c Password, %s", kPingPasswordKey, pw_src);
  auto loginSummary = [&](char* out, size_t cap) {
    const char* role = r.loginAdmin ? "admin" : "guest";
    char rtt[24] = "";
    if (r.loginHaveRtt) snprintf(rtt, sizeof(rtt), "%.1f s", (double)r.loginRttMs / 1000.0);
    // S556 F5: the role (guest/admin) and the password source (typed/saved/blank), never the password.
    if (r.loginLegacy)
      snprintf(out, cap, "%s, %s, legacy%s%s", role, pw_src, rtt[0] ? ", " : "", rtt);
    else
      snprintf(out, cap, "%s, %s%s%s", role, pw_src, rtt[0] ? ", " : "", rtt);
  };

  // 0. Progress while running, or the result line when finished.
  if (r.active) {
    if (r.waitEarlierLogin) {
      // S556 F7-1: the restarted Ping's Login stays in Send until the earlier login's window has passed.
      add(kPingWaitingEarlierLogin, "", false);
    } else {
      char label[96];
      snprintf(label, sizeof(label), "step %u/%u: %s...", (unsigned)r.stepIndex, (unsigned)r.stepTotal,
               r.stepText[0] ? r.stepText : "ping");
      add(label, "", false);
    }
  } else if (r.finished && !r.cancelled) {
    if (r.loginOk) {
      char val[64];
      loginSummary(val, sizeof(val));
      add("Reached", val, false);
    } else {
      // S556 F5: a login with no answer (the three no-answer wordings) shows the Password action first.
      if (password_prominent) add(kPingPasswordPrompt, prominent_pw, false);
      const char* w = pingHonestResult(r);
      if (w != nullptr && w[0] != '\0') add(w, "", false);
    }
  }
  if (r.passwordCleared) add(kPingPasswordCleared, "", false);

  // 1. Login (shown once answered or once the login step is over; while waiting only the progress row is shown).
  const bool login_done = r.loginOk || r.loginAnswered || !r.active || r.step != PingStep::Login;
  if (r.loginTried && login_done) {
    if (r.loginOk) {
      char val[64];
      loginSummary(val, sizeof(val));
      add("Login", val, false);
    } else {
      add("Login", "no answer", true);
    }
  }
  if (r.passwordSource == PingPasswordSource::Typed && r.loginTried) {
    if (!r.loginOk && login_done) add(kPingPasswordNotSavedNoAnswer, "", false);
    else if (r.loginOk && !r.rememberPasswords) add(kPingPasswordNotSavedRememberOff, "", false);
  }
  // S556 F5: the Password action stays available as a quiet row once the Ping has finished; while it is still
  // running the hint bar names its key (and the sheet keeps its one progress row, as before).
  if (r.finished && !r.cancelled && !password_prominent) add("Password", quiet_pw, false);
  if (r.loginOk && r.loginHaveSignal) {
    char val[24];
    snprintf(val, sizeof(val), "%d dBm", (int)r.loginSignalDbm);
    add("Signal", val, false);
  }
  if (r.ownerInfoAnswered && r.ownerInfo.firmware[0] != '\0') {
    char val[64];
    if (r.loginOk && r.loginFwLevel > 0)
      snprintf(val, sizeof(val), "%s (level %u)", r.ownerInfo.firmware, (unsigned)r.loginFwLevel);
    else
      snprintf(val, sizeof(val), "%s", r.ownerInfo.firmware);
    add("Firmware", val, false);
  } else if (r.loginOk && r.loginFwLevel > 0) {
    char val[24];
    snprintf(val, sizeof(val), "level %u", (unsigned)r.loginFwLevel);
    add("Firmware", val, false);
  }
  if (r.clock.have || (r.loginOk && r.loginClock != 0) || (r.anonOwnerAnswered && r.anonOwner.clock != 0)) {
    add("Clock", r.clock.text[0] ? r.clock.text : "unknown", r.clock.wrong);
  }

  // 2. Status.
  const bool status_known = r.statusAnswered || !r.active || r.step != PingStep::Status;
  bool batt_shown = false;
  if (r.statusTried && status_known) {
    if (r.statusAnswered && r.status.valid) {
      char val[64];
      if (batteryPingText(val, sizeof(val), r.status.battMv) > 0 && strcmp(val, "n/a") != 0) {
        add("Battery", val, false);
        batt_shown = true;
      }
      char up[24];
      uptimeText(up, sizeof(up), r.status.uptimeSec);
      add("Uptime", up, false);
      snprintf(val, sizeof(val), "%d dBm", (int)r.status.noiseFloor);
      add("Noise floor", val, false);
      char snr[24];
      snrText(snr, sizeof(snr), r.status.lastSnr4);
      add("Last SNR", snr, false);
      snprintf(val, sizeof(val), "rx %lu \xC2\xB7 tx %lu", (unsigned long)r.status.rxPackets,
               (unsigned long)r.status.txPackets);
      add("Packets", val, false);
    } else {
      add("Status", "no answer", true);
    }
  }

  // Telemetry (battery fallback and the MCU temperature row; 0.0 C is omitted by the parser).
  const bool telem_known = r.telemetryAnswered || !r.active || r.step != PingStep::Telemetry;
  if (r.telemetryTried && telem_known) {
    if (r.telemetryAnswered) {
      bool tel_row = false;
      if (!batt_shown && r.telemetry.haveVoltage) {
        char val[64];
        if (batteryPingText(val, sizeof(val), r.telemetry.voltageMv) > 0 && strcmp(val, "n/a") != 0) {
          add("Battery", val, false);
          batt_shown = true;
          tel_row = true;
        }
      }
      if (r.telemetry.haveTemp) {
        char val[24];
        snprintf(val, sizeof(val), "%.1f \xC2\xB0" "C", (double)r.telemetry.tempC);
        add("MCU temp", val, false);
        tel_row = true;
      }
      if (!tel_row) {
        const bool readings = r.telemetry.haveVoltage || r.telemetry.haveTemp;
        add("Telemetry", readings ? "ok" : "no readings", !readings);
      }
    } else {
      add("Telemetry", "no answer", true);
    }
  }

  // Neighbours: total + the 3 strongest, names when exactly one contact matches else hex.
  const bool nb_known = r.neighboursAnswered || !r.active || r.step != PingStep::Neighbours;
  if (r.neighboursTried && nb_known) {
    if (r.neighboursAnswered) {
      char val[64];
      if (r.neighbours.total == 0)
        snprintf(val, sizeof(val), "0 total");
      else
        snprintf(val, sizeof(val), "%u total", (unsigned)r.neighbours.total);
      add("Neighbours", val, false);
      for (int i = 0; i < r.neighbours.count; ++i) {
        const Neighbour& nb = r.neighbours.items[i];
        char who[32] = "";
        if (nb.named && nb.name[0] != '\0') {
          snprintf(who, sizeof(who), "%s", nb.name);
        } else {
          hexBytes(nb.prefix, nb.prefixLen, who, sizeof(who));
        }
        char snr[24];
        snrText(snr, sizeof(snr), nb.snr4);
        snprintf(val, sizeof(val), "%s, %lu s ago", snr, (unsigned long)nb.secsAgo);
        add(who[0] ? who : "?", val, false);
      }
    } else {
      add("Neighbours", "no answer", true);
    }
  }

  // Owner info 0x07 (logged in).
  const bool owner_known = r.ownerInfoAnswered || !r.active || r.step != PingStep::OwnerInfo;
  if (r.ownerInfoTried && owner_known) {
    if (r.ownerInfoAnswered) {
      add("Owner name", r.ownerInfo.name[0] ? r.ownerInfo.name : "(empty)", !r.ownerInfo.name[0]);
      if (r.ownerInfo.owner[0])
        addLongValue("Owner info", r.ownerInfo.owner, false);
      else
        add("Owner info", "(none)", true);
    } else {
      add("Owner info", "no answer", true);
    }
  }

  // Anonymous OWNER (only when the login got no answer and the route is direct).
  const bool anon_owner_known = r.anonOwnerAnswered || r.anonOwnerRateLimited || !r.active ||
                                r.step != PingStep::AnonOwner;
  if ((r.anonOwnerTried || r.anonOwnerRateLimited) && anon_owner_known) {
    if (r.anonOwnerRateLimited) {
      char val[64];
      snprintf(val, sizeof(val), "rate limited, try again in %u s", (unsigned)r.anonOwnerRetrySec);
      add("Owner info", val, true);
    } else if (r.anonOwnerAnswered) {
      add("Owner name", r.anonOwner.name[0] ? r.anonOwner.name : "(empty)", !r.anonOwner.name[0]);
      if (r.anonOwner.owner[0])
        addLongValue("Owner info", r.anonOwner.owner, false);
      else
        add("Owner info", "(none)", true);
    } else {
      add("Owner info", "no answer", true);
    }
  }

  // Anonymous REGIONS: a proper list, one row per name.
  const bool reg_known = r.anonRegionsAnswered || r.anonRegionsRateLimited || !r.active ||
                         r.step != PingStep::AnonRegions;
  if ((r.anonRegionsTried || r.anonRegionsRateLimited) && reg_known) {
    if (r.anonRegionsRateLimited) {
      char val[64];
      snprintf(val, sizeof(val), "rate limited, try again in %u s", (unsigned)r.anonRegionsRetrySec);
      add("Regions", val, true);
    } else if (r.anonRegionsAnswered) {
      char val[24];
      if (r.anonRegions.count == 0)
        snprintf(val, sizeof(val), "none");
      else
        snprintf(val, sizeof(val), "%d", r.anonRegions.count);
      add("Regions", val, false);
      for (int i = 0; i < r.anonRegions.count; ++i) {
        add(r.anonRegions.names[i], "", false);
      }
      if (r.anonRegions.truncated) add("Regions", "more...", true);
    } else {
      add("Regions", "no answer", true);
    }
  }

  // Trace: each hop labelled by WHO HEARD WHOM, both ways.
  const bool trace_known = r.traceAnswered || r.traceSkipped || !r.active || r.step != PingStep::Trace;
  if (trace_known && (r.traceTried || r.traceSkipped)) {
    if (r.traceSkipped) {
      add("Trace", r.traceSkipReason != nullptr ? r.traceSkipReason : "skipped", true);
    } else if (r.traceAnswered) {
      char val[64];
      if (r.trace.haveRtt)
        snprintf(val, sizeof(val), "%u hop%s \xC2\xB7 %.1f s", (unsigned)r.trace.entries,
                 r.trace.entries == 1 ? "" : "s", (double)r.trace.rttMs / 1000.0);
      else
        snprintf(val, sizeof(val), "%u hop%s", (unsigned)r.trace.entries, r.trace.entries == 1 ? "" : "s");
      add("Trace", val, false);
      for (int i = 0; i < r.trace.count; ++i) {
        const PingTraceSegment& s = r.trace.seg[i];
        char value[32] = "";
        bool dim = s.dim;
        if (s.haveSnr) {
          snrText(value, sizeof(value), s.snr4);
        } else if (s.haveSignal) {
          snprintf(value, sizeof(value), "%d dBm", (int)s.signalDbm);
        } else {
          snprintf(value, sizeof(value), "no reading");
          dim = true;
        }
        add(s.label[0] ? s.label : "?", value, dim);
      }
      if (r.trace.totalSegments > r.trace.count) {
        char more[32];
        snprintf(more, sizeof(more), "+%d more", r.trace.totalSegments - r.trace.count);
        add("Trace", more, true);
      }
    } else if (r.traceTried) {
      add("Trace", "no answer", true);
    }
  }
}

int pingSheetLineCount(const PingResult& r) {
  SheetCounter c;
  emitPingRows(r, [&](const char* l, const char* v, bool d) {
    return addRowSink(l, v, d, countSink, &c);
  });
  return c.n;
}

bool pingSheetLineAt(const PingResult& r, int index, om::ui::RxSheetLine* out) {
  if (out == nullptr || index < 0) return false;
  out->label[0] = '\0';
  out->value[0] = '\0';
  out->dim = false;
  SheetAt a;
  a.target = index;
  a.out    = out;
  emitPingRows(r, [&](const char* l, const char* v, bool d) {
    return addRowSink(l, v, d, atSink, &a);
  });
  return a.found;
}

}  // namespace rptr
}  // namespace om
