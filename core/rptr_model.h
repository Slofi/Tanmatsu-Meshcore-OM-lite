// SPDX-License-Identifier: MIT
// RPTR part 1 (S514/EST-453): the parts of repeater discovery, login and status that are plain arithmetic or
// plain text, ported from the L2 (`firmware/src/rptr_model.*`). No Arduino, no IDF, no drawing: the host test
// proves the list, the login state machine with its deadline, the status decode and the units.
//
// The shell (main/rptr_link.cpp) owns the radio and NVS; main/rptr_page.cpp owns the glass. This file owns only
// what can be checked on a laptop.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace rptr {

// --------------------------------------------------------------------------------------------- limits
// S526 rE: 64, not 16. The device has 103 archived contacts plus the radio's nodes, and mergeContacts()
// fills the list with every type-2 contact on every pass; at 16 the user's own Argus (a favourite, far down
// the table) could never hold a row. A scan answer now also always gets a row (see addAnswer), so this is the
// worst-case footprint, not a display limit: 64 x 84 B = 5376 B of .bss (was 16 x 84 = 1344 B; +4032 B).
constexpr int kMaxFound = 64;        // rows kept (current-scan answers + contact repeaters)
constexpr int kPasswordMax = 15;     // MeshCore's sendLogin() truncates at 15 characters (BaseChatMesh.cpp:612)
constexpr int kNameMax = 31;         // NodePrefs::node_name[32]
constexpr int kPubKeyBytes = 32;     // MeshCore's full public key

// ---------------------------------------------------------------------------------- S528 v113: regions
// Every number here is upstream's, read from the source of truth:
//   RegionMap.h:8   MAX_REGION_ENTRIES 32
//   RegionMap.h:18  char name[31]  (so a name is at most 30 bytes)
//   CommonCLI.cpp:890-1025 writes every region answer into `reply[160]`
// RegionMap.cpp:319-345 is the list writer: wildcard first ("*"), names WITHOUT '#', comma-separated,
// "-none-" when empty, and a name is SILENTLY skipped when it no longer fits (line 337).
constexpr int kRegionNameMax = 30;        // Room for the NUL in RegionEntry::name[31]
constexpr int kRegionReplyBytes = 160;    // the repeater's `reply` buffer
constexpr int kMaxRegionNames = 32;       // MAX_REGION_ENTRIES
// S528 rC choice: EIGHT region rows at most (the wildcard counts as one), then "+N more" on the REGIONS
// row's value. Small enough that the section stays a page, large enough for a normal region map.
constexpr int kMaxRegionRows = 8;

// S528 v116 (round E): the tree (`region` with no argument, RegionMap.cpp:288-305) is one more region
// answer. Its reply is also written into reply[160] through a BufStream, so it is cut silently. A tree
// line is at most (MAX_REGION_ENTRIES - 1) indent spaces + a 30-byte name + '^' + " F" + '\n' = 65 bytes
// (RegionMap.cpp:289-303); a reply within one such line of 160 may have lost a whole node.
constexpr int kRegionTreeLineMax = (kMaxRegionNames - 1) + kRegionNameMax + 1 + 2 + 1;   // 65
constexpr int kMaxRegionTreeNodes = kMaxRegionNames + 1;   // 32 named + the wildcard

// One lineage-preserving region node exactly as the tree printed it (depth = leading spaces).
struct RegionNode {
  char name[kRegionNameMax + 1] = "";
  int  depth = 0;
  bool wildcard = false;
  bool home = false;                    // '^' right after the name (RegionMap.cpp:297/300)
  bool floodOn = false;                 // trailing " F" (RegionMap.cpp:296-302)
  char parent[kRegionNameMax + 1] = ""; // the depth-1 line, or "*" for the wildcard
};

// One region as the two lists describe it, augmented with the tree's depth/home/parent. A '*'-only name is
// the wildcard row and is READ-ONLY on the page (denying it would stop the repeater relaying every unscoped
// flood: RegionMap.cpp:319-345).
struct RegionRow {
  char name[kRegionNameMax + 1] = "";   // as `region list` answered it, i.e. WITHOUT '#'
  bool wildcard = false;                // the '*' row
  bool floodOn = false;                 // in `region list allowed`
  int  depth = 0;                       // from the tree; 0 before the tree answer
  bool home = false;                    // the tree's '^'
  char parent[kRegionNameMax + 1] = ""; // tree parent name, "*" for top level
};

// The REGIONS section's state. It holds the FOUR answers' raw text so the rows are rebuilt by a pure
// function every time one of them changes; no row is ever guessed from a partial answer.
struct Regions {
  bool haveAllowed = false;             // the `region list allowed` answer has arrived
  bool haveDenied = false;              // the `region list denied` answer has arrived
  char allowed[kRegionReplyBytes + 1] = "";
  char denied[kRegionReplyBytes + 1] = "";
  bool incomplete = false;              // a name may have been skipped (the reply was full)
  char note[kRegionReplyBytes + 1] = "";   // the raw answer when the data is not usable
  bool noteBad = false;
  int  count = 0;                       // rows shown (<= kMaxRegionRows)
  int  more = 0;                        // parsed names beyond the cap
  RegionRow rows[kMaxRegionRows];

  // The tree. treeBad means the reply did not parse, or it disagrees with the two lists about which names
  // exist; then `note` carries the raw tree and NO row is guessed.
  bool haveTree = false;
  bool treeBad = false;
  bool treeIncomplete = false;          // the reply may have been cut (F1)
  char treeRaw[kRegionReplyBytes + 1] = "";
  int  treeCount = 0;
  RegionNode tree[kMaxRegionTreeNodes];
  bool homeKnown = false;               // the tree parsed
  bool hasHome = false;                 // false = no '^' anywhere
  char homeName[kRegionNameMax + 1] = "";   // "*" when the wildcard is home

  bool haveDefaultRead = false;
  bool defaultKnown = false;            // the `region default` answer parsed
  bool hasDefault = false;              // false = "<null>"
  char defaultName[kRegionNameMax + 1] = "";
  char defaultRaw[kRegionReplyBytes + 1] = "";   // shown verbatim when the answer did not parse
  bool defaultBad = false;
  bool unsaved = false;                 // a successful allowf/denyf since the last `region save`
};

// Discovery keeps listening this long after the request goes out. The request is zero-hop, so every
// repeater in range answers once with a random delay (rptr_model.h of the L2, EST-358).
constexpr uint32_t kScanWindowMs = 20000;
// S556 F8: the one home for the airtime estimate RPTR Manage and the Ping share. This path has no packet-size
// model, so it uses the L2's own STATUS FLOOR as the estimate: a login waits 8 + 2.5 s, a request 8 s.
constexpr uint32_t kEstimateMs = 8000;
// The login deadline is upstream's own estimate plus this margin (the L2's kLoginExtraMs).
constexpr uint32_t kLoginExtraMs = 2500;
// A status request's deadline never drops under this floor (the L2's EST-364 rule).
constexpr uint32_t kStatusMinMs = 8000;

constexpr uint32_t requestDeadlineMs(uint32_t estMs, uint32_t extraMs, uint32_t floorMs) {
  const uint32_t wanted = estMs + extraMs;
  return wanted > floorMs ? wanted : floorMs;
}

// ------------------------------------------------------------------------------------------ password
// The admin password is taken literally: printable ASCII only. The page's field uses this filter, so no key can
// put a byte on the air that the repeater would never match.
bool passwordChar(char c);
int passwordFilter(const char* src, char* out, size_t cap);
// S526 rE (SETTINGS › Admin password): the CLI line `password <new>` and the one success test. Upstream's
// CommonCLI.cpp:267-272 answers `password now: <pw>` (it ECHOES it), so passwordAnswerOk() is the only reader;
// the reply text never reaches the glass or a log. cliPassword refuses empty, spaces-only and > kPasswordMax.
int  cliPassword(char* out, size_t cap, const char* password);
bool passwordAnswerOk(const char* reply);                 // reply starts with "password now:"
const char* passwordAnswerText(bool ok);                  // "password changed" / "password not changed"
const char* passwordAnswerText(bool ok, const char* reply);   // S526 v104: + the fork's "wrong password" reason
bool passwordAnswerWantsOld(const char* reply);           // S526 v104: "Error: usage: password <old> <new>"
int  cliPasswordTwoArg(char* out, size_t cap, const char* old_pw, const char* new_pw);   // "password <old> <new>"
// A password line must never print. cliLogText maps it to exactly "password <hidden>" and leaves every other
// line alone; cliLineIsPassword says which one it is.
bool cliLineIsPassword(const char* line);
int  cliLogText(char* out, size_t cap, const char* line);

// ---------------------------------------------------------------------------------------------- found
// One discovery answer. MeshCore's control-data DISCOVER_RESP carries the tag, the node type, the SNR the
// repeater heard us at (x4) and its public key (6 bytes or 32). The SNR we heard it at comes from the radio.
struct Found {
  uint8_t prefix[6] = {};            // what the row is keyed on
  uint8_t key[kPubKeyBytes] = {};    // the full key when the answer carried it
  uint8_t keyLen = 0;                // 32 for a full-key answer, 6/8 for a prefix-only one
  char name[32] = "";                // the contact name, or "" when this repeater is not in the table
  bool inContacts = false;           // already in our contact table
  bool hasSnrIn = false;             // the repeater told us how it heard us (a REAL SNR, kept)
  int8_t snrIn4 = 0;                 // x4, MeshCore's unit
  bool hasSignal = false;            // S525: WE measured how we heard it, in dBm (our SNR is a misread)
  int8_t signalDbm = 0;
  uint8_t hops = 0;                  // path length of the answer (0: it came straight to us)
  // S529 round M: the DISPLAY order is one rule now — when we last heard the repeater, newest first.
  // `scanAnswer`/`scanMs` is this session's answer arrival (monotonic millis, never the wall clock);
  // `heardAt` is the contact table's epoch seconds. They are compared as AGES against one now (see
  // heardAgeSeconds()), so an unset device clock can never turn a 1970 timestamp into "just now".
  // `favourite` no longer affects the display order; it still protects a row from eviction (evictionOrder).
  bool scanAnswer = false;           // this row answered the scan that is (or just was) open
  bool favourite = false;            // Contact::favourite, refreshed by mergeContacts()
  uint32_t heardAt = 0;              // the contact's own heard_at (epoch s); 0 = never heard
  uint32_t scanMs = 0;               // monotonic millis when this row's current-scan answer arrived
};

// Sentinel from heardAgeSeconds(): this row has never been heard, so it sorts last and draws "never".
constexpr uint32_t kNeverHeard = 0xFFFFFFFFu;
// The age (seconds) of the NEWEST source: a scan answer's monotonic arrival or the contact's heardAt.
// Contact time is used only while the wall clock is PLAUSIBLE (om::clock, >= 2024-01-01): with an unset
// clock the app runs at 1970, and subtracting a real heardAt from it would underflow into a false "now".
// A future heardAt within kFutureSlack is treated as 0 (a second's clock rounding); a farther one is
// ignored, exactly like an implausible one.
uint32_t heardAgeSeconds(const Found& f, uint32_t nowEpoch, uint32_t nowMs);
// The row's "time ago" words: "just now", "2m ago", "3h ago", "1d ago", or "never". It reuses
// mc::formatAge() (the NODES/HEARD formatter) for every threshold above a minute.
void heardAgoText(const Found& f, uint32_t nowEpoch, uint32_t nowMs, char* out, size_t cap);

// What one addAnswer()/upsertContact() did. `at` is the row's index in the ONE order, or -1 when the row was
// refused. `evicted` names the contact-only row a scan answer pushed out (the shell logs it: never silent).
struct AddOutcome {
  int     at = -1;
  bool    evicted = false;
  uint8_t evictedPrefix[6] = {};
};

struct FoundList {
  // S526 rG: one refusal line per contact per list lifetime (82 contacts fit; the array is deliberately
  // larger than the 64 rows, because the REFUSED ones are exactly the surplus).
  static constexpr int kMaxRefused = 128;
  Found rows[kMaxFound];
  int count = 0;
  bool listening = false;
  bool scanned = false;      // S526 rE: a scan has been started this session (the header's "· N answered")
  uint32_t startedMs = 0;
  uint32_t tag = 0;          // the random tag the request carried; answers must echo it
  uint32_t serial = 0;       // bumps on every change, so the shell knows to redraw
  uint8_t refused[kMaxRefused][6] = {};
  int refusedCount = 0;
  // The wall clock (epoch s) of the most recent sort; 0/implausible means contact heardAt values are not
  // comparable to the monotonic scan-answer arrival, so they are treated as "never heard" until the clock
  // is set. The shell sets it from time_source::epochNow() before every add/merge/draw sort.
  uint32_t clockEpoch = 0;
  uint32_t nowMs = 0;        // the monotonic instant of the most recent sort

  void begin(uint32_t tagSeed, uint32_t nowMs);
  // The wall clock of the NEXT sort. Safe to call every pass: an implausible value simply disables the
  // contact-time half of the order until the clock is real.
  void setClock(uint32_t nowEpoch) { clockEpoch = nowEpoch; }
  // Re-sort for the CURRENT instant (draw path): ages advance and a clock that just became real changes
  // whether contact heardAt values are comparable.
  void sortNow(uint32_t nowMsAt);
  // One SCAN answer. The row is found by prefix; a new one is appended, and when the list is full it REPLACES
  // the lowest-priority contact-only row (never another scan answer). Returns the row's index in the ONE order,
  // or -1 when even that is impossible (every row is an answer).
  AddOutcome addAnswer(const uint8_t* key, int keyLen, const char* name, bool inContacts, bool hasIn, int8_t in4,
                       bool hasSignal, int8_t signalDbm, uint8_t hops, uint32_t nowMs);
  // One contact repeater (mergeContacts). Updates the metadata of a row that already exists (its name, favourite
  // flag and heard_at) and never clears that row's scan-answer state; when the list is full a higher-priority
  // contact REPLACES the lowest-priority contact-only row (never a scan answer). Returns the row's index, or -1.
  AddOutcome upsertContact(const uint8_t* key, const char* name, bool favourite, uint32_t heardAt, uint32_t nowMs);
  // S526 rG (1b): true exactly ONCE per key per list lifetime, so the shell logs a refusal once and stays quiet
  // on the 2 s merge pass. begin() clears the ledger because it rebuilds the list for a new scan.
  bool refusalShouldLog(const uint8_t* prefix6);
  // The scan window closes: listening becomes false and one serial bump follows.
  void tick(uint32_t nowMs);
  int indexOf(const uint8_t* prefix6) const;
  // The page's count of rows from the current scan ("N repeaters · M answered").
  int answeredCount() const;
  // S526 rG (1c): repeater contacts + scan answers not in contacts, counted once by key.
  int totalRepeaters(int contactRepeaters) const;
  // THE one DISPLAY order: newest heard first (see heardAgeSeconds), never-heard rows last, then by name.
  // Favourites do NOT change this order. The 64-row eviction order is separate (evictionVictim) and still
  // protects favourites and never evicts a scan answer.
  void sort();
  // "N found" for the header ("listening, 2 found" while the window is open).
  void stateText(char* out, size_t cap) const;
};

// S530 P4: the ONE way a key handler names the focused row. It resolves the FULL key (the 6-byte row
// prefix is the page's identity; the key is never an index into another order). `g_rptr_focus` may
// have come from the drawn copy, but the answer is the same row in `list`, whatever order that is.
// Returns -1 when the focused key is gone (the caller does nothing and redraws) or there is no key yet.
inline int rptrFocusRow(const FoundList& list, bool key_valid, const uint8_t key[6]) {
  if (!key_valid || key == nullptr || list.count <= 0) return -1;
  return list.indexOf(key);
}

// S526 rG (1c): the REPEATERS line's right-aligned count. `listed` is FoundList::count, `total` is
// FoundList::totalRepeaters(). While all repeater contacts fit the old "N repeaters" is unchanged; when some do
// not, the real total is shown rather than the row count. `scanning` is listening || scanned.
int headerText(char* out, size_t cap, int listed, int total, bool scanning, int answered);

// ------------------------------------------- S529 v118: remembered logins keyed by the FULL public key
// The S528 F2 name rule (a record filed under a name, or the 3-byte hex when nameless) is GONE: one string
// namespace across repeaters let an advert whose NAME was another repeater's hex reach that repeater's stored
// password, and two keys sharing 3 bytes collided. A record now carries the full 32-byte key; the name in it is
// DISPLAY ONLY. A Found row with keyLen < kPubKeyBytes can never match (it also cannot log in).
constexpr uint32_t kRememberedMagicRpt1 = 0x52505431;   // "RPT1": the legacy blob (NVS keys "e0".."e3")
constexpr uint32_t kRememberedMagicRpt2 = 0x52505432;   // "RPT2": the keyed blob (NVS keys "k0".."k3")
constexpr int kRememberedSlots = 4;
// The RPT2 record, exactly as it is stored: magic 4 + key 32 + name 32 + password 16 = 84 bytes, no padding.
struct RememberedRecord {
  uint32_t magic = 0;
  uint8_t  key[kPubKeyBytes] = {};
  char     name[kNameMax + 1] = "";          // display only: never a lookup key
  char     password[kPasswordMax + 1] = "";  // never logged; shown only by the Saved login sheet (S529 I2)
};

// The ONE contact shape the legacy conversion may look at: type-2 repeaters with a FULL key. `name` is the
// contact table's advertised name (empty = nameless). The rule is pure so the host test owns it.
struct RememberedContact {
  bool    keyKnown = false;
  uint8_t key[kPubKeyBytes] = {};
  char    name[kNameMax + 1] = "";
};

// S529 H1 (round H): link ONE legacy RPT1 record to its repeater. v117 filed a record under the contact's
// advertised name, or under the hex of its own first 3 key bytes when the repeater had no contact row yet.
// A contact therefore matches when EITHER:
//   * its advertised name equals recordName, unless that name is 6 hex characters that are NOT its own first
//     3 key bytes (the impersonation guard), or
//   * the hex of its OWN first 3 key bytes equals recordName, whether or not it has a name.
// Count matching CONTACTS (one contact matching both ways counts once). EXACTLY ONE contact links: outKey is
// filled and 1 returned; 0 or 2+ return 0 and outKey is zeroed (the record stays untouched and is tried again
// at the next boot). If ANY contact's name equals recordName but the impersonation guard refuses it, NOTHING
// links: the record may belong to that contact, and a hex match on a different contact would send its
// password to the wrong repeater (sweep case 1).
//
// Known limit, accepted: if the original contact is gone and a DIFFERENT contact now carries its name, the
// name-only match links to the new one. An RPT1 record holds nothing else to tell them apart, and v117's name
// lookup already had the same exposure by name.
int rptrLegacyLink(const char* recordName, const RememberedContact* contacts, int n,
                   uint8_t outKey[kPubKeyBytes]);

// S529 P3: where ONE linked legacy record may be written, and what to remember. Pure; the device applies the
// answer under the same NVS lock the store uses.
//   -2 AlreadyConverted: this legacy slot's lcv bit is already set -> nothing to do, never a second record
//   -3 AlreadyKeyed:     the matched repeater ALREADY has a keyed record -> mark converted, write no duplicate
//   -1 Skip:             all kRememberedSlots keyed slots are taken -> write nothing, do NOT mark converted
//   0..3:                the keyed slot to write
int rptrLegacySlotPlan(uint8_t convertedMask, int legacySlot, bool keyAlreadyKeyed,
                       const bool keyedOccupied[kRememberedSlots]);

// S529 H3: a fresh keyed save may REUSE a slot whose previous record came from legacy slot L. The new record
// has no legacy source (lmap becomes 0xFF), so return the lcv mask with bit L CLEARED: eL is then a normal
// unlinked blob again and the next boot retries it, instead of keeping the dead "converted, unmapped" state.
// fromLegacySlot >= kRememberedSlots (0xFF = no source) leaves the mask unchanged. Pure so the host test owns
// the meta transition the device writes in one saveMeta().
uint8_t rptrLegacyMetaOnOverwrite(uint8_t convertedMask, uint8_t fromLegacySlot);

// A discovery answer as the wire parser hands it over (see rptr_wire.h).
struct ScanAnswer {
  uint32_t tag = 0;
  uint8_t nodeType = 0;
  int8_t snrIn4 = 0;
  const uint8_t* key = nullptr;
  int keyLen = 0;
};

// ---------------------------------------------------------------------------------------------- login
// MeshCore's login answer, decoded. The repeater's reply is
//   [0]=RESP_SERVER_LOGIN_OK(0), [1]=keep-alive/16 (0 since v7), [2]=is_admin, [3]=permissions,
//   [4..7]=random, [8]=FIRMWARE_VER_LEVEL   (simple_repeater/MyMesh.cpp handleLoginReq)
// and the 4-byte timestamp before it has already been stripped by the caller (rptr_wire.h).
// A legacy repeater answers the two bytes "OK" instead. A WRONG password gets NO answer at all.
struct LoginAnswer {
  bool ok = false;
  bool legacy = false;
  bool admin = false;
  uint8_t permissions = 0;
  uint8_t fwLevel = 0;
  uint32_t clock = 0;        // the repeater's own clock, from the answer's first four bytes
  bool clockValid = false;
};
bool loginParse(const uint8_t* buf, int len, LoginAnswer* out);

enum class LoginState : uint8_t { Idle = 0, Sending, Admin, Guest, Refused, NoAnswer };
const char* loginStateText(LoginState s);

struct LoginMachine {
  LoginState state = LoginState::Idle;
  uint32_t sentMs = 0;
  uint32_t deadlineMs = 0;
  uint32_t rttMs = 0;
  bool haveRtt = false;
  LoginAnswer answer;

  void begin(uint32_t nowMs, uint32_t estTimeoutMs);
  void succeed(const LoginAnswer& a, uint32_t nowMs);
  void refuse();
  // True when the state changed (a timeout), so the caller redraws once.
  bool tick(uint32_t nowMs);
  bool busy() const { return state == LoginState::Sending; }
  bool loggedIn() const { return state == LoginState::Admin || state == LoginState::Guest; }
  void reset();
};

// ---------------------------------------------------------------------------------------------- status
// RepeaterStats, as simple_repeater sends it (MyMesh.h of that example, 56 bytes, naturally packed):
//   uint16 batt_mv, uint16 tx_queue, int16 noise_floor, int16 last_rssi,
//   uint32 recv, sent, air_time, up_time, sent_flood, sent_direct, recv_flood, recv_direct,
//   uint16 err_events, int16 last_snr (x4), uint16 direct_dups, uint16 flood_dups,
//   uint32 rx_air_time, uint32 recv_errors.
// The status reply is [timestamp 4][stats 56]; the caller strips the timestamp (rptr_wire.h).
struct Status {
  bool valid = false;
  uint32_t atMs = 0;
  uint16_t battMv = 0;
  uint16_t txQueue = 0;
  int16_t noiseFloor = 0;
  int16_t lastRssi = 0;
  uint32_t rxPackets = 0;
  uint32_t txPackets = 0;
  uint32_t airtimeSec = 0;
  uint32_t uptimeSec = 0;
  uint32_t sentFlood = 0;
  uint32_t sentDirect = 0;
  uint32_t recvFlood = 0;
  uint32_t recvDirect = 0;
  uint16_t errEvents = 0;
  int16_t lastSnr4 = 0;
  uint16_t directDups = 0;
  uint16_t floodDups = 0;
  uint32_t rxAirtimeSec = 0;
  uint32_t rxCrcErrors = 0;
  uint8_t fwLevel = 0;       // from the login answer, not the status reply
  uint32_t clock = 0;        // the repeater's clock from the login answer
  bool clockValid = false;
  uint32_t rttMs = 0;
  bool haveRtt = false;
};
constexpr int kRepeaterStatsBytes = 56;
bool statusParse(const uint8_t* buf, int len, Status* out);

// ------------------------------------------------------------------------------------------ formatting
// The L2's units on the glass, one home each. Every string is NUL-terminated; the return value is the length.
int uptimeText(char* out, size_t cap, uint32_t seconds);           // "3d 04:12", "4h 02m", "12m 30s"
int batteryVoltsText(char* out, size_t cap, uint16_t milliVolts);  // "4.11 V" or "n/a"
int batteryPercent(uint16_t milliVolts);                           // -1 when implausible
int snrText(char* out, size_t cap, int8_t snr4);                   // "8.25 dB"
constexpr uint16_t kBatteryMinMv = 2500;
constexpr uint16_t kBatteryMaxMv = 4500;
bool batteryPlausible(uint16_t milliVolts);

// ====================================================================================== part 2a: settings
// The SAFE settings EST-470 changes, and only those. Every LINE below is the one the repeater's own CLI parses
// (firmware/lib/meshcore/helpers/CommonCLI.cpp and CommonRadioPrefs.cpp, both read, never guessed) and every
// REPLY format is what that same handler answers. Radio, path hash, loop detect, advert timers, flood.max,
// regions, silent mode and a free-form line are 2b.
//
// Upstream:  line                      handler                        answer
//   set name <x>                       CommonCLI.cpp:531-537          "OK" / "Error, bad chars"
//   set owner.info <x>                 CommonCLI.cpp:585-594          "OK"  ('|' becomes a newline on the repeater)
//   set lat <x> / set lon <x>          CommonCLI.cpp:557-563          "OK"
//   set repeat on|off                  CommonCLI.cpp:538-542          "OK - repeat is now ON" / "... OFF"
//   powersaving on|off                 CommonCLI.cpp:439-457          "on - After 2 minutes" (ESP32) / "off"  [NO "set "]
//   set tx <n>                         CommonRadioPrefs.cpp:141-145   "OK"
//   advert.zerohop                     CommonCLI.cpp:203-206          "OK - zerohop advert sent"
//   advert                             CommonCLI.cpp:207-210          "OK - Advert sent"
//   clock sync                         CommonCLI.cpp:211-221          "OK - clock set: HH:MM - d/m/yyyy UTC"
//   reboot                             CommonCLI.cpp:199-200          NO answer (board reboot() never returns)
// Reads: `get <cfg>` answers "> <value>" (CommonCLI.cpp:701-...); `powersaving` answers a bare "on"/"off"
// (:457-462); `get tx` answers "> <dbm>" (CommonRadioPrefs.cpp:137-139).

constexpr int kOwnerMax = 119;    // NodePrefs::owner_info[120] (CommonCLI.h)
// The 23-byte name cap: an advert's app_data is MAX_ADVERT_DATA_SIZE = 32 bytes (MeshCore.h:12) and a position
// takes 1 flag byte + lat(4) + lon(4) = 9 of them (helpers/AdvertDataHelpers.cpp encodeTo), so a node that shares
// its position keeps 32 - 9 = 23 for the name. Without a shared position the stored name may use 31
// (NodePrefs::node_name[32], the L2's kNameMax).
constexpr int kNameSharedMax = 23;
constexpr uint8_t kTxMin = 1;     // the CLI's 1-22 dBm; upstream does NOT clamp `set tx` (CommonRadioPrefs.cpp
constexpr uint8_t kTxMax = 22;    // stores atoi() straight), so the range is ours to enforce.

// One row of the SETTINGS section, in the order the page draws them.
enum class SetRow : uint8_t {
  Name = 0,
  Owner,
  Position,
  Repeat,
  PowerSave,
  TxPower,
  AdvertLocal,
  AdvertFlood,
  ClockSync,
  AdminPassword,
  Reboot,
  // ===================================================================================== part 2b (S527 rB)
  // The user's own decisions (2026-11-29): RADIO read-only, then TIMING + ROUTING, PATH HASH MODE behind a
  // confirm, and RADIO TUNING. The list has no headings, so these groups are kept in exactly this order (the
  // report names it). Every command word and range is upstream's (CommonRadioPrefs.cpp and CommonCLI.cpp).
  RadioFreq,
  RadioBw,
  RadioSf,
  RadioCr,
  RxDelay,
  TxDelay,
  DirectTxDelay,
  Af,
  FloodMax,
  LoopDetect,
  MultiAcks,
  AdvertInterval,
  FloodAdvertInterval,
  PathHash,
  IntThresh,
  AgcReset,
  Cad,
  RxGain,
  Dutycycle,
  // ===================================================================================== S528 v113: regions
  // The user's "look and switch" option. Regions are NOT in the login ladder: Enter on the REGIONS heading
  // (or `r`) reads the three lines. The heading, the default and Save are fixed rows; RegionFirst..RegionLast
  // are the page's capped region slots (a slot past Regions::count is hidden). SaveRegions keeps its OWN
  // value after the slots, so its enum value is fixed while its LIST position follows the parsed count.
  RegionsHeading,
  RegionDefault,
  RegionHome,          // v116: read-only, from the tree's '^'
  RegionFirst,
  RegionLast = RegionFirst + kMaxRegionRows - 1,
  AddRegion,           // v116: after the visible slots, before Save
  SaveRegions,
  Count
};
constexpr int kSetRowCount = (int)SetRow::Count;

const char* setRowLabel(int row);       // "Name", "Owner info", ... ("" out of range)
bool        setRowIsText(int row);      // Name/Owner/Position: the shared text field
bool        setRowIsToggle(int row);    // Repeat/Power save: Enter flips it (behind the confirm)
bool        setRowIsStepper(int row);   // TX power: `+`/`-` move the draft, Enter opens the confirm
bool        setRowIsPassword(int row);  // Admin password: a text field shown in clear, then the confirm
bool        setRowIsAction(int row);    // Advert local/flood, Clock sync, Reboot
// S527 rB: the new groups' own kinds. A READ-ONLY row never sends; Enter only says so. A CYCLE row is
// loop.detect (upstream's four words); a CONFIRM row is path.hash.mode, whose Enter raises the shared sheet and
// only Apply sends. `setRowRangeText` is the sentence an out-of-range value is refused with.
bool        setRowIsReadOnly(int row);
bool        setRowIsCycle(int row);
bool        setRowIsConfirm(int row);
const char* setRowRangeText(int row);
const char* setRowReadCmd(int row);     // the first `get` line that fills this row, nullptr for an action
const char* setRowReadCmd2(int row);    // Position's second line ("get lon"), nullptr otherwise
const char* setRowActionCmd(int row);   // the line Enter sends for an action row, nullptr otherwise

// S529 round K: which family Enter is in. The page's predicates above say WHAT a row accepts; this says whether
// Enter needs the repeater's value before it can act (a toggle has nothing to flip until it is read) or acts at
// once (an action has no read line, a password field is a NEW value, a region row owns its own sheet).
enum class SetRowKind : uint8_t {
  None = 0,
  Action,     // advert local/flood, clock sync, reboot: no read, Enter raises its sheet at once
  ReadOnly,   // the four RADIO rows: Enter never sends
  Text,       // name, owner, position, every numeric row: Enter opens the shared field
  Toggle,     // repeat, power save, multi.acks, cad, radio.rxgain
  Cycle,      // loop.detect
  Confirm,    // path.hash.mode
  Stepper,    // tx power
  Password,   // admin password: a new value, never read back
  Region      // the REGIONS heading/default/home/slots/Add/Save: their own sheets/reads
};
SetRowKind setRowKind(int row);

// S529 round K: the ONE pure rule behind Enter on a settings row, shared by the finger and by the automatic
// replay when a one-row read answers. Given the row's family, whether its value is already known, whether a line
// or read pass is in flight, whether the focus is still on that row, and whether a sheet/edit is open:
//   Drop     - the focus moved or a sheet/edit opened: a pending Enter is no longer valid (nothing happens)
//   Refuse   - the row is read-only, or its value is needed and another line/read pass owns the radio
//   RunNow   - the existing Enter action can run (a value, or a row that needs none: action/password/region)
//   StartRead- no value yet and the radio is free: read THIS row, then run the same Enter action on its answer
enum class SettingsEnterAction : uint8_t { Refuse = 0, StartRead, RunNow, Drop };
SettingsEnterAction settingsEnterAction(SetRowKind kind, bool hasValue, bool readInFlight,
                                        bool focusStillOnRow, bool sheetOpen);

// S529 round L: what a missed LOGIN request does. The login sends the status request and six reads; each one that
// meets its own deadline AND late window with no answer is sent exactly ONCE more. A second miss is final, and a
// manual `r`/`a` request is never retried (Filip: "keep it manual"). `alreadyRetried` is that one second try.
//   None  - not a login request: show the normal "not read" state, send nothing
//   Retry - the first miss of a login request: send the same line exactly once more
//   Stop  - the retry missed too: show the normal "not read" state, never send a third time
enum class RequestRetryAction : uint8_t { None = 0, Retry, Stop };
RequestRetryAction requestMissAction(bool loginRequest, bool alreadyRetried);

// What the repeater has ANSWERED so far. `*Ok == false` means "not read yet" and the page draws "…", never a
// placeholder. reset() is what a fresh login (or a logout) starts from.
struct Settings {
  bool    nameOk = false;
  char    name[kNameMax + 1] = "";
  bool    ownerOk = false;
  char    owner[kOwnerMax + 1] = "";
  bool    latOk = false;
  int32_t latE6 = 0;
  bool    lonOk = false;
  int32_t lonE6 = 0;
  bool    repeatOk = false;
  bool    repeat = true;
  bool    psOk = false;
  bool    powerSave = false;
  bool    txOk = false;
  uint8_t tx = 0;
  // S526 rE: the Admin password row shows "••••" until the repeater answers "password now:", then
  // "password changed" for the rest of this session. It is a notice, never a value that was read back.
  bool    passwordChanged = false;
  // ---- S527 rB. `get radio` fills FOUR rows from ONE answer; `radioOk` says all four are known.
  bool    radioOk = false;
  char    radioFreq[16] = "";   // the repeater's own text, e.g. "869.618"
  char    radioBw[16] = "";     // e.g. "62.5"
  uint8_t radioSf = 0;
  uint8_t radioCr = 0;
  bool    rxDelayOk = false;
  double  rxDelay = 0;
  bool    txDelayOk = false;
  double  txDelay = 0;
  bool    directTxDelayOk = false;
  double  directTxDelay = 0;
  bool    afOk = false;
  double  af = 0;
  bool    floodMaxOk = false;
  uint8_t floodMax = 0;
  bool    loopDetectOk = false;
  uint8_t loopDetect = 0;        // upstream's LOOP_DETECT_OFF..STRICT: off, minimal, moderate, strict
  bool    multiAcksOk = false;
  uint8_t multiAcks = 0;         // upstream constrains this to 0..1
  bool    advertIntervalOk = false;
  uint16_t advertIntervalMin = 0;   // get answers minutes (stored intervals x2); set takes minutes
  bool    floodAdvertOk = false;
  uint16_t floodAdvertHours = 0;    // get answers hours
  bool    pathHashOk = false;
  uint8_t pathHash = 0;             // 0 = 1 byte, 1 = 2 bytes, 2 = 3 bytes
  bool    intThreshOk = false;
  uint8_t intThresh = 0;
  bool    agcResetOk = false;
  uint16_t agcReset = 0;            // upstream's get/set unit (0..1020)
  bool    cadOk = false;
  bool    cad = false;
  bool    rxGainOk = false;
  bool    rxGain = false;
  bool    dutycycleOk = false;
  double  dutycycle = 0;            // percent, 1..100
  // ---- S528 v113: the REGIONS section. Its rows are rebuilt from the three raw answers (below).
  Regions regions;
  void    reset() { *this = Settings(); }
  bool    positionOk() const { return latOk && lonOk; }
};

// The row's value as the glass shows it. False = nothing read yet (the caller draws "…"); `out` is left empty.
// Position is ONE row: "46.25000, 14.40000" only when BOTH halves have been answered.
bool settingsRowValue(const Settings& s, int row, char* out, size_t cap);

// The read-after-login script, in order: the `get` lines a repeater really answers. A row is read again after
// every change (and the whole script on `a`), so no row ever keeps a value the finger made up.
constexpr int kSetReadCount = 23;
// S529 round L (Filip's design): a LOGIN reads only what the info page needs - name, lat, lon, repeat, tx and
// `get radio` = six lines. Owner info and Power save are NOT read at login any more; they are read by `r` on
// their own row (or by `a`, which still runs all 23). The first six entries of kReads are exactly these lines.
constexpr int kSetReadLoginCount = 6;
// True when `row` is filled only by a read past kSetReadLoginCount (so the page can say "r reads" instead of "…").
bool setRowReadOnDemand(int row);
const char* setReadCmd(int i);                 // i < 0 or >= kSetReadCount -> nullptr
int         setReadRow(const char* cmd);       // the SetRow a read fills, -1 when it is not one of ours

// Read one answer into its row, keyed by the LINE that asked (not by the row: lat and lon share the Position
// row, and only the line says which half this answer is). Returns false when the text is not that line's
// format (a stray answer, an error line), in which case the row keeps what it had.
bool settingsApplyRead(Settings* s, const char* read_cmd, const char* reply);

// --------------------------------------------------------------------------------- S528 v113: regions
// The four read lines, the two flood switches, the default, the save and (v116) put/remove/home, exactly
// as upstream's region handler parses them (CommonCLI.cpp:890-1025). Names in the ROUND C commands are
// sent WITHOUT '#' (findByNamePrefix skips a '#' anyway, RegionMap.cpp:219-237); `region put` always sends
// the leading '#' because that is the name the user is creating (item 3 of round E).
constexpr const char* kCliRegionListAllowed = "region list allowed";
constexpr const char* kCliRegionListDenied = "region list denied";
constexpr const char* kCliRegionDefaultRead = "region default";
constexpr const char* kCliRegionTree = "region";   // RegionMap.cpp:288-305 exportTo
constexpr const char* kCliRegionSave = "region save";

enum class RegionCmd : uint8_t {
  None = 0,
  ListAllowed,     // `region list allowed` (read)
  ListDenied,      // `region list denied` (read)
  DefaultRead,     // `region default` (read)
  TreeRead,        // `region` (read; the nesting tree, RegionMap.cpp:288-305)
  AllowFlood,      // `region allowf <name>` (change)
  DenyFlood,       // `region denyf <name>` (change)
  DefaultSet,      // `region default <name>` (change; auto-creates AND saves)
  DefaultClear,    // `region default <null>` (change; saves)
  Put,             // `region put #name [#parent]` (add OR move; CommonCLI.cpp:981-993)
  Remove,          // `region remove <name>` (CommonCLI.cpp:994-1004)
  HomeSet,         // `region home <name>` (CommonCLI.cpp:946-953; RAM until save)
  Save             // `region save` (change)
};
RegionCmd regionCmdKind(const char* line);
bool      regionCmdIsRead(RegionCmd c);
bool      regionCmdIsFlood(RegionCmd c);
// The read script: 0 allowed, 1 denied, 2 default, 3 tree. nullptr out of range.
const char* regionReadCmd(int i);
constexpr int kRegionReadCount = 4;

// The pure parsers. regionApplyAnswer stores a raw answer and rebuilds the rows; false = the answer (or the
// set) could not be used, in which case Regions::note holds the raw text and NO row is guessed.
bool regionApplyAnswer(Settings* s, const char* read_cmd, const char* reply);

// The command builders. 0 = refused (empty name, '*', spaces, > kRegionNameMax).
int cliRegionAllow(char* out, size_t cap, const char* name);
int cliRegionDeny(char* out, size_t cap, const char* name);
int cliRegionDefault(char* out, size_t cap, bool has_default, const char* name);
int cliRegionToggle(char* out, size_t cap, const RegionRow& row);   // wildcard -> 0: NEVER a command
int cliRegionDefaultPick(char* out, size_t cap, const Regions& r, int pick);  // names, then `<null>`
// v116. `name` is WITHOUT '#'; `parent` is nullptr or "*" for top level. The name is sent as "#name".
int cliRegionPut(char* out, size_t cap, const char* name, const char* parent);
int cliRegionRemove(char* out, size_t cap, const char* name);
int cliRegionHome(char* out, size_t cap, const char* name);
int cliRegionDenyLine(char* out, size_t cap, const char* name);   // the automatic post-move denyf
// Item 4's decision, in ONE host-tested place: a moved region whose flood was OFF gets the denyf line;
// an already-allowed one gets 0 (nothing). The caller puts this in the existing second-line slot.
int cliRegionMoveSecond(char* out, size_t cap, const char* name, bool was_flood_on);
// Item 7's guard, public so the host test can aim at it directly: it clears any finished line whose
// second word is `load` or `def` and returns 0. EVERY region builder ends here.
int regionLineGuard(char* out, size_t cap, int n);
// A change's success test: allowf/denyf/save answer exactly "OK"; a default change answers
// " default scope is now <name>"/"<null>" (CommonCLI.cpp:961-973); put answers
// "OK - (flood allowed)" (:991); home answers " home is now <name>" (:950). Anything else is an error.
bool regionChangeAnswerOk(RegionCmd c, const char* reply);

// The default picker's rows are the NAMED parsed regions only (the wildcard and stale text can never be
// picked); pick == regionSelectableCount() is the "<null> (no default)" choice.
int  regionSelectableCount(const Regions& r);
bool regionSelectableName(const Regions& r, int pick, const char** name);

// v116: the tree-backed facts. Count of NAMED tree nodes (the wildcard is not one of the 32).
int  regionTreeNameCount(const Regions& r);
bool regionNameExists(const Regions& r, const char* name);   // strcmp, case-sensitive, '#' ignored
bool regionHasChildren(const Regions& r, const char* name); // any deeper node before the next same-depth one
// Client-side ADD checks (no send). 0 = OK; otherwise a plain sentence in `why`.
// Round F adds Caret: the tree cannot carry '^' inside a name (upstream prints it as the home marker), so Add
// refuses it rather than sending a name whose automatic re-read would blank the section.
enum class RegionAddCheck : uint8_t { Ok = 0, NotRead, Empty, TooLong, BadChar, Private, Caret, Exists, Full, Cut };
// Claude S528 review: Add and Move decide from the TREE (does the name exist? which nodes are descendants?).
// A cut answer (Regions::incomplete) can hide a region: an Add of a hidden name would MOVE it and turn its
// flood on (F2), a Move could nest a region under a hidden descendant (F3, a detached loop). So both are
// refused while the list may be incomplete. Remove stays: the repeater refuses "Err - not empty" itself.
bool regionTreeComplete(const Regions& r);
RegionAddCheck regionAddCheck(const Regions& r, const char* typed, char* why, size_t cap);
// S529 G2: Remove has the SAME cut gate as Add and Move. On a cut tree regionHasChildren() walks an empty
// tree, so it cannot prove "not empty" and cannot see the home mark: the page used to offer Remove and sent
// `region remove` for the real home region (which succeeds upstream). Pure, so the host test owns it.
enum class RegionRemoveCheck : uint8_t { Ok = 0, NotRead, Cut, Children };
RegionRemoveCheck regionRemoveCheck(const Regions& r, const char* name, char* why, size_t cap);
// S529 G5: the parent picker's focus clamp: total-1 when the focus is past the end, 0 when total is 0. Used on
// every key press, on every draw and before Enter reads it, so a re-read that shrinks the list cannot strand it.
int  regionFocusClamp(int focus, int total);
// Parent choices: pick 0 = "* top level", then the tree's named nodes in tree order. For a MOVE, `exclude`
// is the moved name; its whole subtree is left out (F3's cycle guard). nullptr = add (nothing excluded).
int  regionParentPickCount(const Regions& r, const char* exclude);
bool regionParentPickName(const Regions& r, const char* exclude, int pick, const char** name, bool* top);
// S528 round F (F5): the picker's viewport. `visible` rows fit; keep `focus` inside that window and move the
// window as little as possible (it does not jump when the focus moves within it). Returns the first row to
// draw. Pure, so the page's geometry and the host test share one rule.
int  regionListFirst(int first, int focus, int count, int visible);

// The REGIONS rows: the dynamic slot label ("" for an empty slot), and the section's list arithmetic.
// A slot past the parsed count is hidden, so AddRegion/SaveRegions' LIST positions follow the count while
// their enum values stay fixed.
int  settingsRowCount(const Settings& s);          // RegionFirst + count + 2 (Add + Save)
int  settingsListIndex(const Settings& s, int row);// -1 when a dynamic slot is hidden
int  settingsRowAtIndex(const Settings& s, int index);  // list index -> SetRow, -1 out of range
int  settingsRowStep(const Settings& s, int row, int dir);  // -1 = the stats page
// 2 spaces per tree level, "#name", and " · home" for the '^' node (a word, not a glyph: the font need not
// carry a house). The wildcard keeps "* all other traffic".
const char* regionRowLabel(const RegionRow& row, char* out, size_t cap);
constexpr const char* kRegionSaveQuestion = "Save the region settings on the repeater?";
bool setRowIsRegionHeading(int row);
bool setRowIsRegionDefault(int row);
bool setRowIsRegionHome(int row);
bool setRowIsRegionAdd(int row);
bool setRowIsRegionSave(int row);
bool setRowIsRegionSlot(int row);
// The confirm sheet's plain sentences (S528 rC's own words, then round E's).
int confirmRegionFloodText(char* out, size_t cap, const char* name, bool turning_off);
int confirmRegionDefaultText(char* out, size_t cap, bool has_default, const char* name);
int confirmRegionAddText(char* out, size_t cap, const char* name, const char* parent);
int confirmRegionMoveText(char* out, size_t cap, const char* name, const char* parent, bool was_flood_on);
int confirmRegionRemoveText(char* out, size_t cap, const char* name, bool is_default, bool is_home);
int confirmRegionHomeText(char* out, size_t cap, const char* name, bool was_wildcard_home);

// ------------------------------------------------------------------------------------- the CLI line builders
// Each writes the exact line and returns its length, or 0 for a refused argument (out left empty).
int cliName(char* out, size_t cap, const char* name, bool positionShared);
int cliOwner(char* out, size_t cap, const char* owner);   // "" clears it (S526 v104)
int cliLat(char* out, size_t cap, int32_t latE6);                       // "set lat 46.25000"
int cliLon(char* out, size_t cap, int32_t lonE6);                       // "set lon 14.40000"
int cliPosition(char* out, size_t cap, int32_t latE6, int32_t lonE6);   // both, " · " between (as cliRadioApply)
int cliRepeat(char* out, size_t cap, bool on);
int cliPowerSaving(char* out, size_t cap, bool on);
int cliTx(char* out, size_t cap, unsigned dbm);                         // clamped to kTxMin..kTxMax
// S527 rB: each returns the exact line and its length, or 0 when the value is outside the range above.
int cliAf(char* out, size_t cap, double af);
int cliDutycycle(char* out, size_t cap, double percent);
int cliRxDelay(char* out, size_t cap, double seconds);
int cliTxDelay(char* out, size_t cap, double seconds);
int cliDirectTxDelay(char* out, size_t cap, double seconds);
int cliFloodMax(char* out, size_t cap, unsigned max);
int cliLoopDetect(char* out, size_t cap, unsigned mode);        // 0..3 -> off/minimal/moderate/strict
int cliMultiAcks(char* out, size_t cap, bool on);
int cliAdvertInterval(char* out, size_t cap, unsigned minutes); // 0 or 60..240
int cliFloodAdvertInterval(char* out, size_t cap, unsigned hours);// 0 or 3..168
int cliPathHash(char* out, size_t cap, unsigned mode);          // 0..2
int cliIntThresh(char* out, size_t cap, unsigned value);
int cliAgcReset(char* out, size_t cap, unsigned value);         // 0..1020
int cliCad(char* out, size_t cap, bool on);
int cliRxGain(char* out, size_t cap, bool on);
// ONE entry for a numeric text row: parses the typed draft, enforces the row's range and builds its line.
int buildSetLine(int row, const char* typed, char* out, size_t cap);
bool cliParseDecimal(const char* s, double* out);                // strict: digits and one '.', no exponent
const char* loopDetectText(unsigned mode);                       // "off"/"minimal"/"moderate"/"strict"
int loopDetectFromText(const char* text);                        // -1 when it is not one of the four
// S527 rB: the path.hash.mode confirm sentence (the user's example), and the row's own value text.
int confirmPathHashText(char* out, size_t cap, unsigned mode);
int pathHashBytes(unsigned mode);                                // 0->1, 1->2, 2->3
int pathHashRowText(char* out, size_t cap, unsigned mode);
int degreesText(char* out, size_t cap, int32_t e6);                     // "46.25000" (five decimals)

constexpr const char* kCliAdvertLocal = "advert.zerohop";
constexpr const char* kCliAdvertFlood = "advert";
constexpr const char* kCliClockSync = "clock sync";
constexpr const char* kCliClockRead = "clock";
constexpr const char* kCliReboot = "reboot";
constexpr const char* kCliGetName = "get name";
constexpr const char* kCliGetOwner = "get owner.info";
constexpr const char* kCliGetLat = "get lat";
constexpr const char* kCliGetLon = "get lon";
constexpr const char* kCliGetRepeat = "get repeat";
constexpr const char* kCliPowerSavingRead = "powersaving";
constexpr const char* kCliGetTx = "get tx";
// ---- S527 rB: every line below is matched by upstream's own parser; the comment gives its get/set branch.
constexpr const char* kCliGetRadio = "get radio";                 // CommonRadioPrefs.cpp:32-37
constexpr const char* kCliGetRxDelay = "get rxdelay";             // CommonRadioPrefs.cpp:148-150
constexpr const char* kCliGetTxDelay = "get txdelay";             // CommonRadioPrefs.cpp:201-203
constexpr const char* kCliGetDirectTxDelay = "get direct.txdelay";// CommonRadioPrefs.cpp:216-218
constexpr const char* kCliGetAf = "get af";                       // CommonRadioPrefs.cpp:65-67
constexpr const char* kCliGetFloodMax = "get flood.max";          // CommonCLI.cpp:728-729
constexpr const char* kCliGetLoopDetect = "get loop.detect";      // CommonCLI.cpp:740-749
constexpr const char* kCliGetMultiAcks = "get multi.acks";        // CommonRadioPrefs.cpp:191-193
constexpr const char* kCliGetAdvertInterval = "get advert.interval";        // CommonCLI.cpp:707-708
constexpr const char* kCliGetFloodAdvertInterval = "get flood.advert.interval";  // CommonCLI.cpp:705-706
constexpr const char* kCliGetPathHash = "get path.hash.mode";     // CommonRadioPrefs.cpp:175-177
constexpr const char* kCliGetIntThresh = "get int.thresh";        // CommonRadioPrefs.cpp:102-104
constexpr const char* kCliGetAgcReset = "get agc.reset.interval"; // CommonRadioPrefs.cpp:163-165
constexpr const char* kCliGetCad = "get cad";                     // CommonRadioPrefs.cpp:112-114
constexpr const char* kCliGetRxGain = "get radio.rxgain";         // CommonRadioPrefs.cpp:122-124
constexpr const char* kCliGetDutycycle = "get dutycycle";         // CommonRadioPrefs.cpp:81-86

// S527 rB ranges, upstream's own where it has one (it does NOT validate int.thresh or multi.acks: those follow
// the stored field/upstream's load-time constrain). A builder refuses outside its range; main shows the text.
constexpr double kRxDelayMin = 0.0, kRxDelayMax = 20.0;
constexpr double kTxDelayMin = 0.0, kTxDelayMax = 2.0;
constexpr double kAfMin = 0.0, kAfMax = 9.0;
constexpr double kDutycycleMin = 1.0, kDutycycleMax = 100.0;
constexpr unsigned kFloodMaxMax = 64;
constexpr unsigned kIntThreshMax = 255;
constexpr unsigned kAgcResetMax = 255 * 4;
constexpr unsigned kAdvertIntervalMin = 60, kAdvertIntervalMax = 240;
constexpr unsigned kFloodAdvertMin = 3, kFloodAdvertMax = 168;
constexpr unsigned kPathHashMax = 2;
// 2025-01-01. Anything earlier is not a real clock: 0 is an unset RTC and 2024 is MeshCore's restart clock
// (the L2's kClockRealSince). The automatic clock sync after a login is skipped while ours is below this, because
// `clock sync` would only answer "ERR: clock cannot go backwards" (CommonCLI.cpp:211-221).
constexpr uint32_t kClockRealSince = 1735689600u;

// -------------------------------------------------------------------------------------- the answer parsers
// A `set` answers "OK...", "ok", an "Error..." or an "ERR:..." line, and `??: <cfg>` is an unknown config.
enum class CliAnswer : uint8_t { Ok = 0, Error, Unknown };
CliAnswer cliAnswerKind(const char* text);
// S526 rG (3): upstream CommonCLI.cpp:210-219 answers "ERR: clock cannot go backwards" when the sender's time
// is not newer than the repeater's own clock (the clock is ALREADY set). For the `clock sync` line only that
// exact answer is a calm note, not an error; every other line keeps cliAnswerKind()'s verdict.
bool cliClockAlreadySet(const char* line, const char* reply);
bool      cliStripPrefix(const char* reply, char* out, size_t cap);   // "> value" -> "value"
bool      cliParseOnOff(const char* reply, bool* out);                // "> on" / "on" / "off"
bool      cliParseTx(const char* reply, uint8_t* out);                // "> 14"
bool      cliParseCoord(const char* reply, int32_t* e6);              // "> 46.25000"
// "lat, lon" as TYPED (the Position row's one field). Accepts an optional space after the comma and refuses an
// empty half or an out-of-range value, so a typo never becomes a command.
bool cliParseTypedPosition(const char* typed, int32_t* latE6, int32_t* lonE6);

// ---------------------------------------------------------------------------------- the confirm sheet's words
// Every change names the exact line that will go on the air and the value the row shows now (EST-470 item 3).
// S516 (EST-473): when there IS no value — an action row (advert, clock sync), or a setting not read yet — the
// question is the line alone; it never claims the repeater "says nothing", which is a different statement.
int confirmWriteText(char* out, size_t cap, const char* line, const char* current);
int confirmRebootText(char* out, size_t cap, const char* name);   // "Reboot X? It is off the mesh for ~10 s."

// What CliPending::tick() saw. Idle means nothing is in flight, so the next line may go now; Waiting means the
// line is still inside its own deadline or its late window (the next line is held); TimedOut means this call
// opened the late window; Closed means the late window ended with no answer and the slot is free again.
enum class CliEvent : uint8_t { Idle = 0, Waiting, TimedOut, Closed };

// ------------------------------------------------------------------------ one line on the air at a time
// A queue of ONE pending CLI line (EST-470 item 4). Nothing else is sent while `used`; a lost answer changes
// nothing on the repeater's side, so every row keeps the value it was READ as.
//
// S516 (EST-474): meeting the deadline does NOT release the next line. The line stays `used` for ONE MORE
// DEADLINE (the same estimate it was sent with, its own `deadlineMs - sentMs`) because the repeater's answer may
// still be on its way and must not land in the NEXT line's row. While that window is open every send is refused,
// which is exactly what holds the next line; a late answer still finds THIS line's `line`/`row`/`isRead`, so the
// shell routes it to the row that asked. When the window closes with nothing the line is cleared like a plain
// timeout ("no answer") and the held line goes out. One window per timed-out line, never stacked (the slot is
// released before the next line is sent); clear() — logout, leaving the repeater — drops the window too.
struct CliPending {
  bool     used = false;
  bool     isRead = false;   // a read (the answer becomes a value) or a change (the answer becomes a notice)
  uint8_t  row = 0xFF;       // the SetRow this answer belongs to
  char     line[64] = "";
  uint32_t sentMs = 0;
  uint32_t deadlineMs = 0;
  bool     late = false;     // S516: its deadline passed and the late-answer window is open

  void begin(const char* l, uint8_t r, bool read, uint32_t nowMs, uint32_t deadline);
  void clear() { *this = CliPending(); }
  // S516: the one place time moves this line. Idle (nothing in flight), Waiting (still in its own deadline or in
  // its late window), TimedOut (this call opened the late window — the caller drops a paired second half and
  // keeps every row as it was), Closed (the late window ended with no answer — the line is cleared, so the line
  // held behind it may go NOW). One call per pass; the window is never opened twice and never stacked.
  CliEvent tick(uint32_t nowMs);
  // The "one line at a time" rule: false while a line waits for its answer OR its late window is open.
  bool canSend() const { return !used; }
};

// S529 round J: what a status request's wait is doing at one instant. Pending = inside its own deadline; Late =
// past the deadline but inside the late window, where a slow answer still fills the status page; Closed = the
// late window ended with nothing (the page may then say "No status yet"); Idle = no request is out.
enum class StatusWait : uint8_t { Idle = 0, Pending, Late, Closed };

// S529 round J: a status request's late window, the SAME rule as a CLI line's (CliPending::tick): one more
// deadline of exactly the length the request waited. kEstimateMs is 8000 and the kStatusMinMs floor is 8000, so
// this is 8000 ms — a request has 8 s to answer and a slow answer is still accepted during the next 8 s.
constexpr uint32_t kStatusLateMs = kStatusMinMs;

// S529 round J (Filip: "if info arrives 'late' it is not shown there"): v121 cleared s_statusPending at the
// deadline, so a status RESPONSE that arrived after it was dropped. This is the wait's whole timing rule, in one
// host-testable place: begin() records sent/deadline/late-end, phase() names the instant, and tick() closes the
// window exactly once (clearing it) so no stale answer can land in a later session. It deliberately has no
// radio, no page and no serial: the shell owns the Status and the serial.
struct StatusPending {
  bool     used = false;      // a request is out and has not answered or closed
  uint32_t sentMs = 0;
  uint32_t deadlineMs = 0;    // sentMs + the request's own deadline
  uint32_t lateEndMs = 0;     // deadlineMs + kStatusLateMs

  void begin(uint32_t nowMs, uint32_t deadlineMs_, uint32_t lateMs);
  void clear() { *this = StatusPending(); }
  StatusWait phase(uint32_t nowMs) const;
  // One pass, under the shell's lock: returns Closed on the pass that ends the window (and clears the slot), so
  // the caller logs it once; every other pass returns the phase it is in.
  StatusWait tick(uint32_t nowMs);
  // An answer is accepted at an instant only while the window is Pending or Late — never after Closed, even if
  // the main loop has not ticked the slot away yet (the radio task may see the boundary first).
  bool accepts(uint32_t nowMs) const {
    const StatusWait p = phase(nowMs);
    return p == StatusWait::Pending || p == StatusWait::Late;
  }
  // S529 round J: the automatic lines wait for the request's OWN deadline only, never for the late window's end
  // (v104's behaviour stays: Late is already "clear"), or the clock sync / read ladder would stall for 8 s more.
  bool releasesAutomatic(uint32_t nowMs) const { return phase(nowMs) != StatusWait::Pending; }
};

}  // namespace rptr
}  // namespace om
