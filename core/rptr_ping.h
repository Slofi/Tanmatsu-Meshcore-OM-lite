// SPDX-License-Identifier: MIT
// S556: the repeater Ping's RULES — one engine for both entry points (Map panel NODES > Ping and
// Nodes page > Ping), the parsers for every answer it reads, the step machine, and the sheet's text.
//
// The protocol facts this port rests on (all read from the vendored repeater source and the newer upstream
// checkout, never guessed — the exact lines are in the comments beside each rule):
//   · simple_repeater/MyMesh.cpp:90-145 handleLoginReq: a blank password logs in when the sender is already in
//     the ACL; otherwise it matches `_prefs.password` (admin) then `_prefs.guest_password` (guest; empty by
//     default, CommonCLI.h:231). A refused login returns 0 and onAnonDataRecv:594 returns with NO reply at all.
//     LOGIN_OK = repeater now(4 LE) | 0 | 0 | is_admin | permissions | random(4) | FIRMWARE_VER_LEVEL (13 B).
//   · MyMesh.cpp:211-377 handleRequest: every REQ reply starts with OUR request tag reflected back (214);
//     STATUS (0x01) is RepeaterStats (guests allowed); TELEMETRY (0x03) is Cayenne-LPP (guests get base
//     telemetry: battery V + MCU temp); NEIGHBOURS (0x06) is total(2) | results(2) | entries of prefix +
//     heard_secs_ago(4) + snr*4(1); OWNER_INFO (0x07) is "firmware\nname\nowner_info".
//   · MyMesh.cpp:571-621 onAnonDataRecv: ANON_REQ REGIONS (0x01) and OWNER (0x02) are answered ONLY when
//     packet->isRouteDirect(); the request carries {reply-path-len}{reply-path}, and the reply starts with the
//     reflected tag then the repeater clock(4) then the body. All anonymous requests share anon_limiter(4, 180)
//     (MyMesh.h:98, MyMesh.cpp:869), so a Ping never sends more than two of them.
//   · MyMesh.cpp:659-693 onPeerDataRecv: a REQ is matched only against the repeater's ACL, and a node enters
//     that ACL only by a login. This is why the old Ping (a bare GET_STATUS without a login) only ever reached
//     repeaters this device had logged in to before.
//
// Plain C++17, no display / NVS / radio: main/rptr_link.cpp owns the device state and main/map_page.cpp /
// main/nodes_page.cpp only draw what pingSheetLineAt() produces. The host test drives every rule here.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mc_wire.h"
#include "rptr_model.h"
#include "rptr_wire.h"
#include "rx_menu.h"   // om::ui::RxSheetLine: the app's one sheet row (96 B label, 64 B value)

namespace om {
namespace rptr {

// --------------------------------------------------------------------------------------- protocol constants
constexpr uint8_t kReqTypeStatus     = kReqTypeGetStatus;   // the REQ type names live in rptr_wire.h
// kReqTypeTelemetry / kReqTypeNeighbours / kReqTypeOwnerInfo and kAnonTypeRegions / kAnonTypeOwner /
// kAnonTypeBasic are in rptr_wire.h beside the frame builders.
constexpr int     kPingNeighbourCount = 3;     // the 3 strongest (order_by = 2)
constexpr uint8_t kPingNeighbourPrefix = 4;    // bytes of the neighbour's public key to request

// Timing: S556 F8 matches RPTR Manage's deadlines, using the shared estimate in core/rptr_model.h: a login
// (first try and the one flood retry) waits kEstimateMs + kLoginExtraMs = 10.5 s, and every tag-bearing
// request waits requestDeadlineMs(kEstimateMs, 0, kStatusMinMs) = 8 s. The trace timeout stays full OM's
// (max(8, min(30, 10 + 2 * entries)) at mesh_mc.py:8514-8515; the 10 s floor is a little over the old 12 s
// node_ops trace deadline for short paths and grows with the out-and-back entries).
constexpr uint32_t kPingLoginTimeoutMs         = kEstimateMs + kLoginExtraMs;
constexpr uint32_t kPingRequestTimeoutMs       = requestDeadlineMs(kEstimateMs, 0, kStatusMinMs);
constexpr uint32_t kPingTraceTimeoutMinMs      = 10000;
constexpr uint32_t kPingTraceTimeoutPerEntryMs = 2000;
constexpr uint32_t kPingTraceMaxEntries        = 63;    // Mesh.cpp:43 (path_len < MAX_PATH_SIZE = 64)
constexpr uint32_t kPingTraceMaxPathBytes      = 175;   // 184 (MAX_PACKET_PAYLOAD) - 9 (TRACE head)

// ------------------------------------------------------------------------------------- reply routing (S556)
// Which slot takes a RESPONSE / PATH that both could open. The ordering rule from S527 is kept and extended:
// a LOGIN answer must still reach the RptR session when the session is logging in (so a Ping can never swallow
// Manage's login), while a tag-bearing answer whose reflected tag is the Ping's own goes to the Ping even when
// the session has a status request out to the same key. The shared secret is the same, so the tag/step — never
// "the next response from that key" — is what attributes a packet.
enum class PingReplyOwner : uint8_t { None = 0, Ping, PingDropped, Session };

inline PingReplyOwner routePingReplyEx(bool ping_open, bool ping_cancelled, bool opens_with_ping_secret,
                                       bool matches_ping_step, bool is_login_answer, bool session_takes) {
  if (!opens_with_ping_secret) return session_takes ? PingReplyOwner::Session : PingReplyOwner::None;
  if (is_login_answer && session_takes) return PingReplyOwner::Session;   // a login answer still reaches the session
  if (matches_ping_step) {
    if (ping_open) return PingReplyOwner::Ping;
    if (ping_cancelled) return PingReplyOwner::PingDropped;
  }
  if (session_takes) return PingReplyOwner::Session;
  return PingReplyOwner::None;
}

// The S527 wrapper for the old status-only tests and callers: the ping slot wins only when the packet really
// parses as a status answer, so a LOGIN answer sealed for the same key still reaches the session.
inline PingReplyOwner routePingReply(bool ping_pending, bool opens_with_ping_secret, bool is_status_answer,
                                     bool session_takes) {
  return routePingReplyEx(ping_pending, false, opens_with_ping_secret,
                          ping_pending && opens_with_ping_secret && is_status_answer, false, session_takes);
}

// S556 B-9: LOGIN_OK carries no request tag (MyMesh.cpp:135-144), so two logins to the SAME repeater must
// never be on the air together: the Ping's Login step waits while the RPTR Manage session is logging in to
// that key, and a Manage login to that key is refused while a Ping's Login step is in flight.
inline bool pingLoginMaySend(bool sameKeySessionLoginBusy) { return !sameKeySessionLoginBusy; }
inline bool sessionLoginMaySend(bool sameKeyPingLoginInFlight) { return !sameKeyPingLoginInFlight; }

// --------------------------------------------------------------------------------------------- parsers
// LOGIN_OK (simple_repeater/MyMesh.cpp:136-144). The body is the 4-byte repeater clock followed by either the
// 13-byte RESP_SERVER_LOGIN_OK record or legacy "OK". Stricter than loginParse(): a status reply whose first
// bytes happen to be zero can never be mistaken for a login answer here.
bool parseLoginReplyStrict(const uint8_t* plain, size_t len, LoginAnswer* out);

// GET_TELEMETRY_DATA (0x03): tag(4) | Cayenne-LPP. LPP is big-endian; voltage is type 116 (2 B unsigned,
// 0.01 V) and temperature is type 103 (2 B signed, 0.1 C) (LPPDataHelpers.h:12,16,41,45; upstream
// examples/simple_repeater/MyMesh.cpp:240-261). Channel 1 (TELEM_CHANNEL_SELF) is preferred, else the first
// matching entry, exactly full OM's _mc_pick_telemetry_sensor. A 0.0 C temperature entry is not a reading:
// ESP32Board::getMCUTemperature() averages temperatureRead() and simple_repeater only skips NAN
// (ESP32Board.h:58-66, MyMesh.cpp:253-256), so a board with no sensor can encode 0.0 C and it cannot be told
// apart from a real 0.0 C on the wire -> the row is omitted rather than showing a fake 0.0.
struct Telemetry {
  bool     valid       = false;
  bool     haveVoltage = false;
  float    voltageV    = 0.0f;
  uint16_t voltageMv   = 0;      // voltageV * 1000, rounded
  bool     haveTemp    = false;
  float    tempC       = 0.0f;
  bool     sawZeroTemp = false;  // a 0.0 C entry arrived and was deliberately not treated as a reading
};
bool parseTelemetryAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, Telemetry* out);

// GET_NEIGHBOURS (0x06): tag(4) | total(2 LE) | results(2 LE) | each [prefix(prefix_len) | heard_secs_ago(4 LE)
// | snr*4(1 signed)] (MyMesh.cpp:339-371). `namer` resolves a prefix to a contact name when EXACTLY ONE full
// key matches; otherwise the sheet shows the prefix as hex.
struct Neighbour {
  uint8_t  prefix[6]  = {};
  uint8_t  prefixLen  = 0;
  uint32_t secsAgo    = 0;
  int8_t   snr4       = 0;   // real SNR x4 reported by the repeater
  char     name[32]   = "";
  bool     named      = false;
};
struct Neighbours {
  bool      valid   = false;
  uint16_t  total   = 0;
  uint16_t  results = 0;
  Neighbour items[kPingNeighbourCount];
  int       count   = 0;
};
using PingNamer = bool (*)(const uint8_t* hash, uint8_t hash_len, void* ctx, char* out, size_t cap);
bool parseNeighboursAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, uint8_t prefix_len,
                           PingNamer namer, void* namer_ctx, Neighbours* out);

// GET_OWNER_INFO (0x07): tag(4) | "FIRMWARE_VERSION\nnode_name\nowner_info" (MyMesh.cpp:372-375).
struct OwnerInfo {
  bool valid    = false;
  char firmware[24] = "";
  char name[32]     = "";
  char owner[120]   = "";
};
bool parseOwnerInfoAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, OwnerInfo* out);

// ANON_REQ OWNER (0x02): tag(4) | repeater clock(4 LE) | "node_name\nowner_info" (MyMesh.cpp:165-181).
struct AnonOwner {
  bool     valid      = false;
  uint32_t clock      = 0;
  bool     clockValid = false;
  char     name[32]   = "";
  char     owner[120] = "";
};
bool parseAnonOwnerAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, AnonOwner* out);

// ANON_REQ REGIONS (0x01): tag(4) | repeater clock(4 LE) | region names comma-separated, NUL-terminated.
// The real separator is ',' (RegionMap.cpp:319-345 exportNamesTo: wildcard "*" first, then each name WITHOUT
// '#', each followed by ',' and the trailing comma removed). Full OM's glued '*sisi-notsi-goreueurope' was a
// display bug: parsing must split on ','. Names are filtered like full OM's _MC_REGION_NAME_RE and deduped.
constexpr int kPingMaxRegions = 32;   // RegionMap.h:8 MAX_REGION_ENTRIES
struct AnonRegions {
  bool     valid      = false;
  uint32_t clock      = 0;
  bool     clockValid = false;
  char     names[kPingMaxRegions][kRegionNameMax + 1] = {};
  int      count      = 0;
  bool     truncated  = false;
};
bool parseAnonRegionsAnswer(const uint8_t* plain, size_t len, uint32_t expected_tag, AnonRegions* out);

// ------------------------------------------------------------------------------------------- TRACE path
// Out-and-back TRACE (Mesh.cpp:42-67, 693-715; full OM build_mc_trace_path/mesh_mc.py:7125-7185 and
// _mc_ping_trace_plan:8420-8517): the far repeater appears ONCE,
//     path = P (relays in order) + [target hash] + reverse(P)
// and a direct neighbour has no relays, so its path is just [target hash]. A DIRECT packet's empty header
// path does not mean zero hops in general; for TRACE the header path carries SNRs, never hashes.
struct TracePlan {
  uint8_t  path[meshcore::kMaxPath] = {};
  uint8_t  pathBytes = 0;
  uint8_t  entries   = 0;   // 2 * relays + 1
  uint8_t  relays    = 0;   // |P|
  uint8_t  hashSize  = 0;   // 1 or 2 bytes (TRACE flags code hashSize - 1 in the low two bits)
  uint8_t  flags     = 0;
  uint32_t timeoutMs = kPingTraceTimeoutMinMs;
};
// `relays` are the stored out_path bytes (relayHops * hashSize); `targetPub` is the far repeater's full key.
// Refuses a bad hash size (3-byte stored hashes have no TRACE encoding in our builder), a short buffer, or a
// path beyond MeshCore's limits.
bool buildOutAndBackTracePath(uint8_t hashSize, const uint8_t* relays, uint8_t relayHops,
                              const uint8_t targetPub[meshcore::kPubKeyBytes], TracePlan* out);

// One labelled hop of the answer. `label` names WHO HEARD WHOM: "us -> A", "A -> B", "B -> A", "A -> us".
constexpr int kMaxPingTraceSegments = 16;
struct PingTraceSegment {
  char    label[72]     = "";
  bool    haveSnr       = false;
  int8_t  snr4          = 0;   // repeater-reported SNR x4 (dB)
  bool    haveSignal    = false;
  int8_t  signalDbm     = 0;   // the final leg to us: OUR receive signal (dBm), never a misread SNR
  bool    dim           = false;
};
struct PingTrace {
  bool     valid         = false;
  int      count         = 0;      // segments kept (<= kMaxPingTraceSegments)
  int      totalSegments = 0;      // all segments the answer carried
  PingTraceSegment seg[kMaxPingTraceSegments];
  uint8_t  entries       = 0;
  uint8_t  hashSize      = 0;
  uint32_t rttMs         = 0;
  bool     haveRtt       = false;
};
// S556 B-3: upstream Mesh.cpp:53-57 only calls onTraceRecv when the header path has consumed the whole
// planned hash path: `offset = pkt->path_len << path_sz; if (offset >= len)`. A relay's copy still on the
// way has offset < len and must keep the Ping's Trace step waiting, never finish it as a partial answer.
bool pingTracePathComplete(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan);
bool pingTraceIsPartialCopy(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan);

// Parse a received TRACE answer against the plan we sent. `pkt.path` holds one SNR (x4) per forwarding entry;
// `signal_dbm` is OUR receive signal for the frame that came back (the final "-> us" leg). The parser checks
// the reflected tag, route DIRECT, the flags' hash size, the complete end-of-path rule, and bounds every read
// by the frame lengths.
bool parsePingTraceAnswer(const meshcore::View& pkt, uint32_t expected_tag, const TracePlan& plan,
                          const char* targetName, PingNamer namer, void* namer_ctx, int signal_dbm,
                          PingTrace* out);

// --------------------------------------------------------------------------------------- battery and clock
// Battery: volts + an approximate percent marked "~". The app's own battery percentage comes from the
// Tanmatsu BSP (g_batt.remaining_percentage) and no curve of ours exists, so this uses full OM's mapping
// (_mc_battery_approx_pct/_mc_ping_fmt_battery, mesh_mc.py:906-985): linear 3.30 V = 0 %, 4.20 V = 100 %.
constexpr uint16_t kPingBatteryEmptyMv = 3300;
constexpr uint16_t kPingBatteryFullMv  = 4200;
int  batteryApproxPercent(uint16_t milliVolts);   // 0..100 (clamped), like full OM
// "4.11 V (~90 %)" or "n/a" when milliVolts is outside the plausible cell range (kBatteryMinMv..kBatteryMaxMv).
int  batteryPingText(char* out, size_t cap, uint16_t milliVolts);

// Clock: the repeater's clock vs OUR clock. The offset is shown whenever our clock is plausible; it is flagged
// "wrong" (more than 5 minutes, full OM _MC_PING_CLOCK_WRONG_S = 300 at mesh_mc.py:909) ONLY when our clock
// is trustworthy (the app's GPS / mesh-agreed source, om::clock::CurrentSource::Gps / Mesh). A stored floor,
// an RTC boot or an unset clock never accuses the repeater.
constexpr int32_t  kPingClockWrongSec = 300;
constexpr uint32_t kPingClockRealSince = kClockRealSince;   // 2025-01-01, the same plausibility floor
struct ClockOffset {
  bool     have      = false;   // a plausible repeater clock was reported
  bool     checked   = false;   // our own clock was plausible enough to compare
  bool     wrong     = false;   // checked && trustworthy && |delta| > 300
  int32_t  deltaSec  = 0;       // repeater clock - our clock
  char     text[40]  = "";      // "+12 s", "-301 s (wrong)", "unknown", ...
};
void pingClockInfo(uint32_t repeaterClock, uint32_t ourEpoch, bool ourClockPlausible,
                   bool ourClockTrustworthy, ClockOffset* out);

// --------------------------------------------------------------------------------------------- the step machine
// One Ping on a REPEATER performs, in this order, each step waiting for its own answer or its timeout:
//   1. LOGIN: saved RPT2 password if one exists, else a BLANK password (= guest). Flood when no route is known,
//      direct otherwise. ONE flood retry when a DIRECT login times out (stale route).
//   2. If logged in: STATUS, TELEMETRY, NEIGHBOURS, OWNER INFO 0x07.
//   3. ANONYMOUS, only when the route is DIRECT (known out_path, zero hops included): login failed -> OWNER
//      then REGIONS; login succeeded -> REGIONS only. Never more than 2 anonymous requests per Ping.
//   4. TRACE, only when a route is known, out and back.
// Nothing else goes on the air (no logout packet exists in MeshCore).
enum class PingStep : uint8_t { Idle = 0, Login, Status, Telemetry, Neighbours, OwnerInfo, AnonOwner, AnonRegions, Trace, Done };
enum class PingPhase : uint8_t { Idle = 0, Send, Wait, Done, Cancelled };

// S556 B-10: which answer belongs to the step that is waiting. A login reply has no request tag (it starts
// with the repeater's clock, MyMesh.cpp:135-144), so ONLY the Login step may take one; `tag == expected`
// is not enough for a tag-bearing step, because a login reply's first 4 bytes (the repeater's clock in
// epoch seconds) can equal our epoch-second request tag on a clock-synced mesh.
inline bool pingReplyMatchesStep(bool waiting, PingStep step, bool is_login, uint32_t tag, uint32_t expected) {
  if (!waiting) return false;
  if (step == PingStep::Login) return is_login;
  if (step == PingStep::Trace) return false;
  return !is_login && tag == expected;
}

// S556 B-1 + B-10: a 16-byte tag-bearing answer whose body is all zeros (a zero-neighbour
// Neighbours reply is the real case) also fits parseLoginReplyStrict's LOGIN_OK shape. When the
// waiting step is tag-bearing and the tag matches AND the payload parses as that step's answer,
// it IS the answer, not a login reply; only a login-shaped record that does not parse as the
// waiting step's answer is routed as a login.
inline bool pingReplyIsLoginForStep(bool is_login_strict, PingStep step, uint32_t tag, uint32_t expected,
                                    bool step_answer_parses) {
  if (step != PingStep::Login && step != PingStep::Trace && tag == expected && step_answer_parses) return false;
  return is_login_strict;
}

// S556 B-I2: the RPTR scan list can Ping any row carrying the repeater's full 32-byte key (no contact row
// needed). Returns 1 when the row can be pinged (message untouched), else fills the honest reason and 0.
inline int pingFoundKeyNotice(uint8_t keyLen, char* out, size_t cap) {
  if (keyLen >= meshcore::kPubKeyBytes) return 1;
  if (out != nullptr && cap > 0)
    snprintf(out, cap, "Ping needs the full key: this row has %u of %u bytes", (unsigned)keyLen,
             (unsigned)meshcore::kPubKeyBytes);
  return 0;
}

// S556 B-I3: the repeater's anonymous budget. Upstream simple_repeater keeps anon_limiter(4, 180)
// (examples/simple_repeater/MyMesh.cpp:869; RateLimiter.h: 4 per 180 s window) and a denied anonymous request
// gets NO reply at all (onAnonDataRecv returns when reply_len == 0, MyMesh.cpp:594). Full OM tracks the four
// slots per repeater key so it never puts a request on the air that the repeater will refuse
// (mesh_mc.py:687-710, `_mc_anon_rate_check`): a sliding 180 s window of the last four send times.
constexpr int      kAnonMaxRequests = 4;
constexpr uint32_t kAnonWindowMs    = 180000;
constexpr int      kAnonBudgetKeys  = 8;   // Pings are one at a time; a Ping spends at most 2 slots

struct AnonBudgetEntry {
  uint8_t  key[meshcore::kPubKeyBytes] = {};
  uint8_t  count = 0;                          // live stamps, oldest first
  uint32_t stamps[kAnonMaxRequests] = {};      // monotonic ms
};

struct AnonBudget {
  AnonBudgetEntry entries[kAnonBudgetKeys];

  // True when one more anonymous request to `key` is allowed at `nowMs`. False and *waitSec (1..180)
  // when all four slots inside the 180 s window are already spent.
  bool canSend(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs, uint32_t* waitSec = nullptr) const;
  // Record a request that actually went on the air (the caller reserves via canSend() first).
  void noteSent(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs);
  // Seconds until the oldest live slot expires; 0 when a request is allowed now.
  uint32_t waitSeconds(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs) const;
};

// S556 F5: the Ping sheet's Password action. The key is free on the sheet: its handler already uses only
// Up, Down and Esc (the page keys and volume keys are the core's), so a plain letter cannot steal one.
// `p` is the Password mnemonic; on the RPTR list it starts a Ping, and inside the Ping sheet it opens the
// password field (the modal sheet's own key context).
constexpr char kPingPasswordKey = 'p';
constexpr const char* kPingPasswordPrompt =
    "Has a guest password? Enter it to read battery and status.";
constexpr const char* kPingPasswordNotSavedNoAnswer = "Not saved: no answer to this password.";
constexpr const char* kPingPasswordNotSavedRememberOff = "Not saved: Remember passwords is Off.";
constexpr const char* kPingPasswordCleared = "Saved password cleared";
constexpr const char* kPingPasswordNoSavedToClear = "No saved password to clear";

enum class PingPasswordSource : uint8_t { Blank = 0, Saved, Typed };
const char* pingPasswordSourceText(PingPasswordSource s);

// S556 F5: what an entry in the Ping password field does. An empty entry (after passwordFilter) clears the
// saved password for this key and Pings blank; a non-empty entry is used as typed text for this Ping.
struct PingPasswordEntryPlan {
  PingPasswordSource source = PingPasswordSource::Blank;
  bool clearSaved = false;
};
inline PingPasswordEntryPlan pingPlanPasswordEntry(const char* entry) {
  PingPasswordEntryPlan p;
  if (entry == nullptr || entry[0] == '\0') {
    p.source = PingPasswordSource::Blank;
    p.clearSaved = true;
    return p;
  }
  p.source = PingPasswordSource::Typed;
  p.clearSaved = false;
  return p;
}

// S556 F5: save ONLY a password the user typed, ONLY after LOGIN_OK (guest or admin), and ONLY when
// Remember passwords is On. A blank login never saves, and a saved password is already stored.
inline bool pingShouldSaveTypedPassword(PingPasswordSource source, bool loginOk, bool rememberOn) {
  return source == PingPasswordSource::Typed && loginOk && rememberOn;
}

// S556 F7-1: LOGIN_OK carries no request tag (examples/simple_repeater/MyMesh.cpp:135-144), so an answer
// can only be credited to a login that could have produced it. Remember, per repeater key, when the last
// login was sent and how long its wait was; a restarted Ping's Login step stays in Send until that earlier
// login's wait window has passed, and only then sends its own login.
constexpr int kPingLoginHistoryKeys = 8;
struct PingLoginHistory {
  struct Entry {
    uint8_t  key[meshcore::kPubKeyBytes] = {};
    uint32_t sentMs = 0;
    uint32_t waitMs = 0;
    bool     used   = false;
  };
  Entry entries[kPingLoginHistoryKeys];
  // Record a login that actually went on the air. `waitMs` is that login's own answer window.
  void noteSent(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs, uint32_t waitMs);
  // True when an earlier login to `key` is still inside its wait window at `nowMs`; *untilMs (optional)
  // receives the absolute monotonic ms when that window ends.
  bool holdAt(const uint8_t key[meshcore::kPubKeyBytes], uint32_t nowMs, uint32_t* untilMs = nullptr) const;
};

constexpr const char* kPingWaitingEarlierLogin = "Waiting for the earlier login to time out";
// S556 F7-1: the notice when the Password restart could not start the new Ping. If an empty entry had
// already cleared the saved record, the user is told that too (clear-on-empty is the confirmed choice).
inline const char* pingRestartFailNotice(bool passwordCleared) {
  return passwordCleared ? "Saved password cleared; Ping not sent (radio busy)"
                         : "Ping not sent (radio busy)";
}

struct PingConfig {
  uint8_t  key[meshcore::kPubKeyBytes] = {};
  char     name[40]                    = "";
  bool     routeKnown                  = false;   // out_path_len != 0xFF
  uint8_t  outPathLen                  = 0xFF;
  uint8_t  outPath[meshcore::kMaxPath] = {};
  bool     hasSavedPassword            = false;   // a non-empty RPT2 record exists (the text is never copied here)
  PingPasswordSource passwordSource    = PingPasswordSource::Blank;   // S556 F5: blank / saved / typed
  bool     rememberPasswords           = true;    // S556 F5: Remember passwords when this Ping started
  bool     passwordCleared             = false;   // S556 F5: an empty entry cleared the saved password
  uint8_t  directHashBytes             = 2;       // app pathHash() for a direct neighbour's trace hash (1..3)
  // S556 B-8: OUR clock at start. The reply handlers add the elapsed time since start, so the clock-offset
  // row compares the repeater's reply against OUR clock at the moment that reply arrived.
  uint32_t ourEpoch                    = 0;
  bool     ourClockPlausible           = false;
  bool     ourClockTrustworthy         = false;   // GPS or mesh-adopted source
};

struct PingResult {
  bool     active    = false;
  bool     cancelled = false;
  bool     finished  = false;
  uint8_t  packets   = 0;       // frames queued on the air (each login retry counts)
  uint32_t startedMs = 0;
  uint32_t elapsedMs = 0;
  char     name[40]  = "";
  uint8_t  key[meshcore::kPubKeyBytes] = {};
  bool     hasSavedPassword = false;
  PingPasswordSource passwordSource = PingPasswordSource::Blank;   // S556 F5: never the password itself
  bool     rememberPasswords = true;   // S556 F5: so the sheet can say when a typed password was not saved
  bool     passwordCleared = false;    // S556 F5: an empty entry cleared the saved password
  bool     initialRouteKnown = false;
  bool     routeKnown       = false;   // current route (can become true after a flood login PATH)
  uint8_t  routeLen         = 0xFF;

  // Progress for the "step i/N: ..." row.
  PingStep step       = PingStep::Idle;
  uint8_t  stepIndex  = 0;       // 1-based
  uint8_t  stepTotal  = 0;
  char     stepText[16] = "";
  // S556 F7-1: the restarted Ping's Login step is in Send waiting for the earlier login's window to pass.
  bool     waitEarlierLogin = false;

  // 1. Login
  bool     loginTried      = false;
  bool     loginAnswered   = false;
  bool     loginOk         = false;
  bool     loginAdmin      = false;
  bool     loginLegacy     = false;
  uint8_t  loginPermissions = 0;
  uint8_t  loginFwLevel    = 0;
  uint32_t loginClock      = 0;
  bool     loginClockValid = false;
  bool     loginHaveRtt    = false;
  uint32_t loginRttMs      = 0;
  bool     loginHaveSignal = false;
  int8_t   loginSignalDbm  = 0;
  bool     loginFloodRetried = false;
  ClockOffset clock;

  // 2. Logged-in answers
  bool     statusTried     = false;
  bool     statusAnswered  = false;
  Status   status;
  bool     telemetryTried    = false;
  bool     telemetryAnswered = false;
  Telemetry telemetry;
  bool     neighboursTried     = false;
  bool     neighboursAnswered  = false;
  Neighbours neighbours;
  bool     ownerInfoTried     = false;
  bool     ownerInfoAnswered  = false;
  OwnerInfo ownerInfo;

  // 3. Anonymous answers
  bool     anonOwnerTried     = false;
  bool     anonOwnerAnswered  = false;
  AnonOwner anonOwner;
  bool     anonOwnerRateLimited = false;   // S556 B-I3: not sent (local 4/180 s budget exhausted)
  uint32_t anonOwnerRetrySec    = 0;
  bool     anonRegionsTried    = false;
  bool     anonRegionsAnswered = false;
  AnonRegions anonRegions;
  bool     anonRegionsRateLimited = false;
  uint32_t anonRegionsRetrySec    = 0;

  // 4. Trace
  bool     traceTried     = false;
  bool     traceAnswered  = false;
  bool     traceSkipped   = false;
  const char* traceSkipReason = nullptr;
  PingTrace trace;

  bool anyAnswered = false;
};

// The three honest wordings (full OM _MC_PING_* at mesh_mc.py:919-931, reworded by the ticket):
//  · saved password, login silent;
//  · blank login silent, but an anonymous answer came;
//  · nothing answered.
constexpr const char* kPingNoAnswerSaved =
    "No answer to the login: the saved password may be wrong, or the repeater did not hear us.";
constexpr const char* kPingNoAnswerReachable =
    "Reached, but it has a guest password: battery and status need a login (RPTR Manage).";
constexpr const char* kPingNoAnswerNothing =
    "No answer: the repeater did not hear us, or it has a guest password.";
// S556 B-I3: when our own budget stopped the anonymous steps, say so instead of "no answer".
constexpr const char* kPingRateLimited =
    "Rate limited: the repeater allows 4 anonymous requests per 180 s.";
const char* pingHonestResult(const PingResult& r);

// S556 F5: the Password action is prominent ONLY when the login got no answer (one of the three wordings
// above). A rate-limited Ping is not a password problem and keeps the action quiet.
bool pingPasswordActionProminent(const PingResult& r);

class PingMachine {
 public:
  PingMachine() { reset(); }
  void reset();

  bool start(const PingConfig& cfg, uint32_t nowMs);
  bool running() const { return ph_ == PingPhase::Send || ph_ == PingPhase::Wait; }
  bool needsSend() const { return ph_ == PingPhase::Send; }
  bool waiting() const { return ph_ == PingPhase::Wait; }
  PingPhase phase() const { return ph_; }
  PingStep  step() const { return st_; }
  const PingResult& result() const { return r_; }
  uint32_t expectedTag() const { return expected_tag_; }
  uint32_t deadlineMs() const { return deadline_ms_; }
  bool routeKnown() const { return route_len_ != 0xFF; }
  uint8_t routeLen() const { return route_len_; }
  const uint8_t* routeBytes() const { return route_; }
  bool loginIsFlood() const { return login_flood_; }
  const TracePlan& tracePlan() const { return plan_; }
  bool tracePlanReady() const { return plan_ready_; }

  // Build the TRACE plan for the CURRENT route. False leaves the trace skipped (reason set) and advances.
  bool prepareTrace(uint32_t nowMs);

  // The device has just queued (or failed to queue) the frame for the Send phase.
  void noteSent(uint32_t tag, uint32_t nowMs);
  void noteSendFailed(uint32_t nowMs);

  // S556 F7-1: true while the Login step must stay in Send because an earlier login to this key may still
  // be answered. Updates result().waitEarlierLogin for the sheet. False once the window has passed.
  bool heldForEarlierLogin(uint32_t nowMs);

  // Replies. Each returns true only when it was for the step that is waiting.
  bool onLoginReply(const LoginAnswer& a, int signalDbm, bool haveSignal, uint32_t nowMs);
  bool onStatusReply(const Status& s, uint32_t nowMs);
  bool onTelemetryReply(const Telemetry& t, uint32_t nowMs);
  bool onNeighboursReply(const Neighbours& n, uint32_t nowMs);
  bool onOwnerInfoReply(const OwnerInfo& o, uint32_t nowMs);
  bool onAnonOwnerReply(const AnonOwner& o, uint32_t nowMs);
  bool onAnonRegionsReply(const AnonRegions& regs, uint32_t nowMs);
  // S556 B-I3: the budget table refused this anonymous Send step before anything went on the air.
  // Marks the step rate-limited with the wait seconds and advances (false when not an anon Send step).
  bool onAnonRateLimited(uint32_t waitSec, uint32_t nowMs);
  bool onTraceReply(const PingTrace& tr, uint32_t nowMs);
  // The reflected tag matched the waiting step but the payload did not parse: the step is a no-answer.
  bool onBadReply(uint32_t nowMs);

  // Timeout: true when a new frame must be sent (the one flood login retry); false when the step was abandoned
  // and the machine advanced to the next step or finished.
  bool onTimeout(uint32_t nowMs);
  // A PATH packet taught us the route to the repeater (and, for a flood login, carried the login answer too).
  void onRouteLearned(const uint8_t* path, uint8_t pathLen, uint32_t nowMs);
  void cancel(uint32_t nowMs);
  // Late-answer matching after cancel(): true when this reply belongs to the cancelled Ping's last wait.
  bool cancelledMatches(bool is_login, uint32_t tag) const;

 private:
  void enterStep(PingStep ns, uint32_t nowMs);
  void advance(uint32_t nowMs);
  void finish(uint32_t nowMs);
  void refreshProgress();
  // S556 B-8: OUR epoch seconds at the reply instant (start epoch + elapsed monotonic ms).
  uint32_t ourEpochAt(uint32_t nowMs) const;

  PingResult r_;
  PingPhase  ph_ = PingPhase::Idle;
  PingStep   st_ = PingStep::Idle;
  uint32_t   deadline_ms_ = 0;
  uint32_t   expected_tag_ = 0;
  uint8_t    route_[meshcore::kMaxPath] = {};
  uint8_t    route_len_ = 0xFF;
  bool       login_flood_ = false;
  bool       plan_ready_ = false;
  TracePlan  plan_;
  uint8_t    started_count_ = 0;
  uint32_t   our_epoch_ = 0;
  bool       our_plausible_ = false;
  bool       our_trustworthy_ = false;
  uint8_t    direct_hash_bytes_ = 2;
  // The step/tag that was waiting when cancel() ran, for one quiet late-answer drop.
  PingStep   cancelled_step_ = PingStep::Idle;
  uint32_t   cancelled_tag_ = 0;
  uint32_t   attempt_sent_ms_ = 0;
  // S556 F7-1: per-key login send history, kept across reset()/start() so a restarted Ping still knows
  // when the cancelled Ping's login window ends.
  PingLoginHistory login_history_;
  bool       login_held_ = false;
  uint32_t   login_hold_until_ = 0;
};

// ---------------------------------------------------------------------------------------------- sheet rows
// The Ping sheet is generated row by row, so a long result (32 regions, trace segments, ...) needs no large
// static array. The page shows a window of kRxSheetMaxRows (8) rows and scrolls with Up/Down.
int  pingSheetLineCount(const PingResult& r);
bool pingSheetLineAt(const PingResult& r, int index, om::ui::RxSheetLine* out);
// Convenience for the tests and small callers: up to `max` rows from index 0.
inline int pingSheetLines(const PingResult& r, om::ui::RxSheetLine* out, int max) {
  if (out == nullptr || max <= 0) return 0;
  const int total = pingSheetLineCount(r);
  int n = 0;
  for (int i = 0; i < total && n < max; ++i) {
    if (pingSheetLineAt(r, i, &out[n])) ++n;
  }
  return n;
}

}  // namespace rptr
}  // namespace om
