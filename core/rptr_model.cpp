// SPDX-License-Identifier: MIT
// RPTR part 1's pure rules, ported from the L2's firmware/src/rptr_model.cpp (S514/EST-453).
#include "rptr_model.h"

#include <algorithm>
#include <stdio.h>
#include <string.h>

#include "clock.h"      // S529 M2: plausible(), the one "is this an epoch at all" rule
#include "mc_store.h"   // S529 M2: formatAge(), the NODES/HEARD ago formatter reused by the RPTR rows

namespace om {
namespace rptr {
namespace {

bool samePrefix(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }

// The row's name, or its 3-byte prefix when it has none — the same string the page draws.
void rowName(const Found& f, char* out, size_t cap) {
  if (f.name[0] != '\0')
    snprintf(out, cap, "%s", f.name);
  else
    snprintf(out, cap, "%02x%02x%02x", f.prefix[0], f.prefix[1], f.prefix[2]);
}

}  // namespace

// ------------------------------------------------------------------------------------------ password
bool passwordChar(char c) {
  const unsigned char u = (unsigned char)c;
  return u >= 0x20 && u <= 0x7E;
}

int passwordFilter(const char* src, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (src == nullptr) return 0;
  size_t n = 0;
  for (const char* p = src; *p != '\0' && n + 1 < cap && (int)n < kPasswordMax; ++p) {
    if (!passwordChar(*p)) continue;
    out[n++] = *p;
  }
  out[n] = '\0';
  return (int)n;
}

// S526 rE: SETTINGS › Admin password. The line is CommonCLI's `password <new>` (CommonCLI.cpp:267-272); the
// same rules the page enforces are enforced here, because the builder is the last gate before the air.
int cliPassword(char* out, size_t cap, const char* password) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (password == nullptr || password[0] == '\0') return 0;
  const size_t len = strlen(password);
  if (len > (size_t)kPasswordMax) return 0;
  bool any_non_space = false;
  for (size_t i = 0; i < len; ++i) {
    if (!passwordChar(password[i])) return 0;
    if (password[i] != ' ') any_non_space = true;
  }
  if (!any_non_space) return 0;   // spaces-only is not a password
  const int n = snprintf(out, cap, "password %s", password);
  return n > 0 && (size_t)n < cap ? n : 0;
}

bool passwordAnswerOk(const char* reply) {
  // CommonCLI.cpp:267-272 answers "password now: <pw>". Only the PREFIX is ever inspected.
  return reply != nullptr && strncmp(reply, "password now:", 13) == 0;
}

const char* passwordAnswerText(bool ok) { return ok ? "password changed" : "password not changed"; }

// S526 v104 (Claude): the outcome line, with the repeater's reason when its reply is one we know carries NO
// password (both are fixed strings in the rc-collector fork, CommonCLI.cpp:336/342). Anything else stays generic.
const char* passwordAnswerText(bool ok, const char* reply) {
  if (ok) return "password changed";
  if (reply != nullptr && strncmp(reply, "Error: wrong password", 21) == 0)
    return "password not changed: the repeater refused the old password";
  return "password not changed";
}

bool passwordAnswerWantsOld(const char* reply) {
  return reply != nullptr && strstr(reply, "usage: password <old> <new>") != nullptr;
}

int cliPasswordTwoArg(char* out, size_t cap, const char* old_pw, const char* new_pw) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (old_pw == nullptr || new_pw == nullptr || old_pw[0] == '\0' || new_pw[0] == '\0') return 0;
  // The fork splits at the FIRST space (strchr), so an old password with a space cannot be sent this way.
  if (strchr(old_pw, ' ') != nullptr) return 0;
  const int n = snprintf(out, cap, "password %s %s", old_pw, new_pw);
  if (n <= 0 || (size_t)n >= cap) {
    memset(out, 0, cap);
    return 0;
  }
  return n;
}

bool cliLineIsPassword(const char* line) {
  if (line == nullptr) return false;
  // The only line we ever build is "password <new>"; matching the bare word too costs nothing and covers a
  // hand-typed/edge case, so no variant can slip into a log.
  if (strncmp(line, "password", 8) != 0) return false;
  return line[8] == '\0' || line[8] == ' ';
}

int cliLogText(char* out, size_t cap, const char* line) {
  if (out == nullptr || cap == 0) return 0;
  if (cliLineIsPassword(line)) {
    const int n = snprintf(out, cap, "password <hidden>");
    return n > 0 ? n : 0;
  }
  const int n = snprintf(out, cap, "%s", line != nullptr ? line : "");
  return n > 0 ? n : 0;
}

// ---------------------------------------------------------------------------------------------- found
void FoundList::begin(uint32_t tagSeed, uint32_t nowMs) {
  count = 0;
  listening = true;
  scanned = true;   // S526 rE: the header keeps saying "· N answered" after the window closes
  startedMs = nowMs;
  this->nowMs = nowMs;
  tag = tagSeed;
  refusedCount = 0;   // S526 rG: a new scan rebuilds the list, so the refusal ledger starts empty
  ++serial;
}

int FoundList::indexOf(const uint8_t* prefix6) const {
  if (prefix6 == nullptr) return -1;
  for (int i = 0; i < count; ++i) {
    if (samePrefix(rows[i].prefix, prefix6)) return i;
  }
  return -1;
}

// S529 M2: the ONE comparable time is an AGE in seconds. A scan answer's source is monotonic millis since
// boot (its arrival); a contact's is its epoch heardAt. Only the wall clock can turn epoch into an age, and
// only when it is plausible. With an unset clock the contact source is simply absent — never a false "now"
// from 1970. A 60 s future slack absorbs clock rounding; a farther-future heardAt is ignored like a broken one.
uint32_t heardAgeSeconds(const Found& f, uint32_t nowEpoch, uint32_t nowMs) {
  uint32_t best = kNeverHeard;
  if (f.scanAnswer) {
    // millis_t wraps after 49 days; the signed difference is the correct elapsed time across the wrap.
    int32_t elapsed = (int32_t)(nowMs - f.scanMs);
    if (elapsed < 0) elapsed = 0;
    best = (uint32_t)elapsed / 1000u;
  }
  // A contact stored while the clock was at 1970 must not become "20000d ago" once the clock is real, so a
  // past heardAt is used only within ten years. The floor 2024-01-01 makes "3 h before the floor" legitimate,
  // which is why `heardAt` itself is not required to pass plausible(); the AGE is the sanity check instead.
  constexpr uint32_t kMaxContactAgeS = 10u * 365u * 24u * 3600u;
  if (f.heardAt != 0 && om::clock::plausible(nowEpoch)) {
    uint32_t age = kNeverHeard;
    if (f.heardAt <= nowEpoch) {
      const uint32_t diff = nowEpoch - f.heardAt;
      if (diff <= kMaxContactAgeS) age = diff;
    } else if (f.heardAt - nowEpoch <= 60u) {
      age = 0;   // a second or a minute of clock rounding, not a future timestamp to trust
    }
    // else: clearly in the future, so this clock/contact pair proves nothing (age stays "never")
    if (age < best) best = age;
  }
  return best;
}

void heardAgoText(const Found& f, uint32_t nowEpoch, uint32_t nowMs, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  const uint32_t age = heardAgeSeconds(f, nowEpoch, nowMs);
  if (age == kNeverHeard) {
    snprintf(out, cap, "never");
    return;
  }
  if (age < 60) {
    snprintf(out, cap, "just now");
    return;
  }
  // The NODES/HEARD formatter, unchanged: its thresholds and words are the app's one "time ago" grammar.
  // formatAge() takes epochs; feed it a synthetic pair whose difference is exactly `age`.
  char words[16];
  mc::formatAge(age + 1u, 1u, words, sizeof(words));
  snprintf(out, cap, "%s ago", words);
}

namespace {

// The DISPLAY order: newest heard first (smallest age); never-heard rows last; then by name (the name the
// page draws, so a nameless row uses its hex prefix); prefix is the final deterministic tie-break.
bool orderBefore(const Found& a, const Found& b, uint32_t nowEpoch, uint32_t nowMs) {
  const uint32_t aa = heardAgeSeconds(a, nowEpoch, nowMs);
  const uint32_t ab = heardAgeSeconds(b, nowEpoch, nowMs);
  if (aa != ab) return aa < ab;   // kNeverHeard is the largest value, so it lands last
  char na[40], nb[40];
  rowName(a, na, sizeof(na));
  rowName(b, nb, sizeof(nb));
  const int by_name = strcmp(na, nb);
  if (by_name != 0) return by_name < 0;
  return memcmp(a.prefix, b.prefix, 6) < 0;   // duplicate names still have one order
}

// S526 rG (1a): is a contact STRICTLY higher priority than another for a place in the 64 rows? Favourite
// beats plain, then last heard. A tie never evicts. This is EVICTION order, deliberately NOT display order.
bool contactHigher(bool favA, uint32_t heardA, bool favB, uint32_t heardB) {
  if (favA != favB) return favA;
  return heardA > heardB;
}

// The lowest-priority contact-only row: never a scan answer, a plain contact before a favourite, the oldest
// heard first, then the largest prefix (exactly the old "last row of the sorted groups" victim). Returns -1
// when every row answered the scan.
int evictionVictim(const Found* rows, int count) {
  int victim = -1;
  for (int i = 0; i < count; ++i) {
    if (rows[i].scanAnswer) continue;
    if (victim < 0) {
      victim = i;
      continue;
    }
    const Found& c = rows[i];
    const Found& v = rows[victim];
    if (c.favourite != v.favourite) {
      if (!c.favourite) victim = i;   // a plain contact is always the lower priority
    } else if (c.heardAt != v.heardAt) {
      if (c.heardAt < v.heardAt) victim = i;   // older heard = lower
    } else if (memcmp(c.prefix, v.prefix, 6) > 0) {
      victim = i;   // matches the old sorted-order final tie-break
    }
  }
  return victim;
}

}  // namespace

void FoundList::sort() {
  std::sort(rows, rows + count,
            [this](const Found& a, const Found& b) { return orderBefore(a, b, clockEpoch, nowMs); });
}

void FoundList::sortNow(uint32_t nowMsAt) {
  nowMs = nowMsAt;
  sort();
}

bool FoundList::refusalShouldLog(const uint8_t* prefix6) {
  if (prefix6 == nullptr) return false;
  for (int i = 0; i < refusedCount; ++i)
    if (memcmp(refused[i], prefix6, 6) == 0) return false;
  if (refusedCount >= kMaxRefused) return false;   // bounded ledger: never spam, never grow .bss
  memcpy(refused[refusedCount++], prefix6, 6);
  return true;
}

int FoundList::totalRepeaters(int contactRepeaters) const {
  int n = contactRepeaters;
  for (int i = 0; i < count; ++i) {
    // A scan answer already counted as a contact is the SAME repeater: count it once by key.
    if (rows[i].scanAnswer && !rows[i].inContacts) ++n;
  }
  return n;
}

int headerText(char* out, size_t cap, int listed, int total, bool scanning, int answered) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (total < 0) total = 0;
  if (listed < 0) listed = 0;
  if (total > listed) {
    const int n = scanning
                      ? snprintf(out, cap, "%d of %d repeaters \xC2\xB7 %d answered", listed, total, answered)
                      : snprintf(out, cap, "%d of %d repeaters", listed, total);
    return n > 0 && (size_t)n < cap ? n : 0;
  }
  const int n = scanning
                    ? snprintf(out, cap, "%d repeater%s \xC2\xB7 %d answered", listed, listed == 1 ? "" : "s",
                               answered)
                    : snprintf(out, cap, "%d repeater%s", listed, listed == 1 ? "" : "s");
  return n > 0 && (size_t)n < cap ? n : 0;
}

// S529 P3: the one-time linking of a legacy ("RPT1") saved login to its repeater. The old record has only a
// name: the contact's advertised name at login time, or the 3-byte hex prefix when the repeater had no contact
// yet. The contact table now knows the FULL key, so the rule below is the only guess this code ever makes and
// it must be exact: 0 or 2+ matches link NOTHING (the record stays in NVS and is tried again at the next boot).
namespace {
bool hex6(const char* s) {
  if (s == nullptr) return false;
  for (int i = 0; i < 6; ++i) {
    const char c = s[i];
    const bool d = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!d) return false;
  }
  return s[6] == '\0';
}
void hex3(const uint8_t* key, char out[7]) {
  snprintf(out, 7, "%02x%02x%02x", key[0], key[1], key[2]);
}
}  // namespace

int rptrLegacyLink(const char* recordName, const RememberedContact* contacts, int n,
                   uint8_t outKey[kPubKeyBytes]) {
  if (outKey != nullptr) memset(outKey, 0, kPubKeyBytes);
  if (recordName == nullptr || recordName[0] == '\0' || contacts == nullptr || n <= 0) return 0;
  int  matches = 0;
  int  found   = -1;
  bool refusedName = false;
  char own[7];
  for (int i = 0; i < n; ++i) {
    if (!contacts[i].keyKnown) continue;
    hex3(contacts[i].key, own);
    bool match      = false;
    bool nameMatch  = false;
    bool impersonator = false;
    if (contacts[i].name[0] != '\0') {
      // A name that IS six hex characters is the impersonation case unless they are this contact's OWN first
      // three key bytes: an advert naming itself another repeater's hex must never claim that repeater's login.
      if (hex6(contacts[i].name) && strcmp(contacts[i].name, own) != 0) {
        impersonator = (strcmp(contacts[i].name, recordName) == 0);
      } else {
        nameMatch = strcmp(contacts[i].name, recordName) == 0;
      }
    }
    // v117 also filed under hex3(own key) when the repeater had no contact row at login time. That hex is this
    // contact's OWN prefix, whether or not the contact now has a name (sweep probe A/B).
    const bool hexMatch = strcmp(own, recordName) == 0;
    match = nameMatch || hexMatch;   // one CONTACT, counted once even when both rules agree
    if (impersonator) refusedName = true;
    if (match) {
      ++matches;
      found = i;
      if (matches > 1) return 0;   // ambiguous: never linked
    }
  }
  // The impersonation guard refused a contact whose name is exactly this record's name. The record may be
  // that contact's own login, so a hex match on a DIFFERENT contact is not enough: link nothing rather than
  // send one repeater's password to another (sweep case 1: L named a1b2c3, M's own prefix a1b2c3).
  if (refusedName) return 0;
  if (matches != 1 || outKey == nullptr) return matches == 1 ? 1 : 0;
  memcpy(outKey, contacts[found].key, kPubKeyBytes);
  return 1;
}

uint8_t rptrLegacyMetaOnOverwrite(uint8_t convertedMask, uint8_t fromLegacySlot) {
  if (fromLegacySlot >= (uint8_t)kRememberedSlots) return convertedMask;
  return (uint8_t)(convertedMask & (uint8_t)~(1u << fromLegacySlot));
}

int rptrLegacySlotPlan(uint8_t convertedMask, int legacySlot, bool keyAlreadyKeyed,
                       const bool keyedOccupied[kRememberedSlots]) {
  if (legacySlot < 0 || legacySlot >= kRememberedSlots) return -1;
  if ((convertedMask & (uint8_t)(1u << legacySlot)) != 0) return -2;   // converted once, never again
  if (keyAlreadyKeyed) return -3;                                      // no duplicate record
  if (keyedOccupied == nullptr) return -1;
  for (int i = 0; i < kRememberedSlots; ++i)
    if (!keyedOccupied[i]) return i;
  return -1;   // all four keyed slots are full: never overwrite a keyed record
}

int FoundList::answeredCount() const {
  int n = 0;
  for (int i = 0; i < count; ++i)
    if (rows[i].scanAnswer) ++n;
  return n;
}

AddOutcome FoundList::addAnswer(const uint8_t* key, int keyLen, const char* name, bool inContacts, bool hasIn,
                                int8_t in4, bool hasSignal, int8_t signalDbm, uint8_t hops, uint32_t nowMs) {
  AddOutcome out;
  if (key == nullptr || keyLen <= 0) return out;
  this->nowMs = nowMs;   // the one monotonic instant this update is aged against
  int at = indexOf(key);   // compares the first six bytes, whatever the key length
  if (at < 0) {
    if (count >= kMaxFound) {
      // S526 rE (b): a SCAN ANSWER always gets a row. The victim comes from the SEPARATE eviction order
      // (plain before favourite, oldest heard first), never from the display order and never another answer.
      const int victim = evictionVictim(rows, count);
      if (victim < 0) return out;   // every row is a current-scan answer: refuse rather than lie
      memcpy(out.evictedPrefix, rows[victim].prefix, 6);
      out.evicted = true;
      for (int i = victim; i + 1 < count; ++i) rows[i] = rows[i + 1];
      --count;
    }
    at = count++;
    rows[at] = Found();
    memcpy(rows[at].prefix, key, 6);
  }
  Found& f = rows[at];
  // The name and the contact flag are ours (the answer carries only the key); a later answer for the same key
  // must not clear what we already know.
  if (name != nullptr && name[0] != '\0') {
    snprintf(f.name, sizeof(f.name), "%s", name);
    f.inContacts = inContacts;
  }
  // Keep the whole key when the answer carried one: the anonymous requests need it for the shared secret.
  if (keyLen >= kPubKeyBytes) {
    memcpy(f.key, key, kPubKeyBytes);
    f.keyLen = (uint8_t)kPubKeyBytes;
  } else if (keyLen > (int)f.keyLen) {
    memcpy(f.key, key, (size_t)keyLen);
    f.keyLen = (uint8_t)keyLen;
  }
  f.hasSnrIn = hasIn;
  if (hasIn) f.snrIn4 = in4;
  f.hasSignal = hasSignal;
  if (hasSignal) f.signalDbm = signalDbm;
  f.hops = hops;
  f.scanAnswer = true;   // this row answered the scan that is open now
  f.scanMs = nowMs;      // S529 M2: this answer's arrival on the monotonic timeline
  sort();
  ++serial;
  out.at = indexOf(key);
  return out;
}

AddOutcome FoundList::upsertContact(const uint8_t* key, const char* name, bool favourite, uint32_t heardAt,
                                    uint32_t nowMs) {
  AddOutcome out;
  if (key == nullptr) return out;
  this->nowMs = nowMs;
  int at = indexOf(key);
  if (at < 0) {
    if (count >= kMaxFound) {
      // S526 rG (1a): the lowest-priority CONTACT-ONLY row is the victim, from the separate eviction order.
      // A strictly higher-priority new contact may take its place; a scan answer is never a victim.
      const int victim = evictionVictim(rows, count);
      if (victim < 0) return out;   // every row answered the scan: a contact may not push one out
      if (!contactHigher(favourite, heardAt, rows[victim].favourite, rows[victim].heardAt)) return out;
      memcpy(out.evictedPrefix, rows[victim].prefix, 6);
      out.evicted = true;
      for (int i = victim; i + 1 < count; ++i) rows[i] = rows[i + 1];
      --count;
    }
    at = count++;
    rows[at] = Found();
    memcpy(rows[at].prefix, key, 6);
    memcpy(rows[at].key, key, kPubKeyBytes);
    rows[at].keyLen = (uint8_t)kPubKeyBytes;
  }
  Found& f = rows[at];
  if (name != nullptr && name[0] != '\0') snprintf(f.name, sizeof(f.name), "%s", name);
  f.inContacts = true;
  f.favourite = favourite;
  f.heardAt = heardAt;
  // Deliberately NOT touching scanAnswer / signal / hops: the contact table cannot un-answer a scan.
  sort();
  ++serial;
  out.at = indexOf(key);
  return out;
}

void FoundList::tick(uint32_t nowMs) {
  if (listening && (uint32_t)(nowMs - startedMs) >= kScanWindowMs) {
    listening = false;
    ++serial;
  }
}

void FoundList::stateText(char* out, size_t cap) const {
  if (out == nullptr || cap == 0) return;
  if (listening) {
    if (count == 0)
      snprintf(out, cap, "listening");
    else
      snprintf(out, cap, "%d found, listening", count);
  } else if (count == 0) {
    snprintf(out, cap, "none answered");
  } else {
    snprintf(out, cap, "%d found", count);
  }
}

// ---------------------------------------------------------------------------------------------- login
bool loginParse(const uint8_t* buf, int len, LoginAnswer* out) {
  if (buf == nullptr || out == nullptr || len <= 0) return false;
  *out = LoginAnswer();
  // A legacy repeater answers "OK" (v1 and earlier); MyMesh maps that to is_admin = false, but only an admin
  // could log in to those repeaters at all, so admin is the honest reading.
  if (len >= 2 && buf[0] == 'O' && buf[1] == 'K') {
    out->ok = true;
    out->legacy = true;
    out->admin = true;
    return true;
  }
  // Current MeshCore: [0] = 0 (RESP_SERVER_LOGIN_OK), [2] = is_admin, [3] = permissions, [8] = fw level.
  if (buf[0] == 0 && len >= 9) {
    out->ok = true;
    out->admin = (buf[2] & 1) != 0;
    out->permissions = buf[3];
    out->fwLevel = buf[8];
    return true;
  }
  // A reply that is neither shape: the repeater said something, and it was not a login.
  out->ok = false;
  return true;
}

const char* loginStateText(LoginState s) {
  switch (s) {
    case LoginState::Idle: return "not logged in";
    case LoginState::Sending: return "sending";
    case LoginState::Admin: return "admin";
    case LoginState::Guest: return "guest";
    case LoginState::Refused: return "refused";
    case LoginState::NoAnswer: return "no answer";
    default: return "";
  }
}

void LoginMachine::begin(uint32_t nowMs, uint32_t estTimeoutMs) {
  state = LoginState::Sending;
  sentMs = nowMs;
  deadlineMs = nowMs + estTimeoutMs + kLoginExtraMs;
  rttMs = 0;
  haveRtt = false;
  answer = LoginAnswer();
}

void LoginMachine::succeed(const LoginAnswer& a, uint32_t nowMs) {
  answer = a;
  if (!a.ok) {
    state = LoginState::Refused;
  } else {
    state = a.admin ? LoginState::Admin : LoginState::Guest;
  }
  rttMs = (uint32_t)(nowMs - sentMs);
  haveRtt = true;
}

void LoginMachine::refuse() {
  state = LoginState::Refused;
  haveRtt = false;
}

bool LoginMachine::tick(uint32_t nowMs) {
  if (state != LoginState::Sending) return false;
  // A signed difference: millis() wraps after 49 days and the deadline must still work.
  if ((int32_t)(nowMs - deadlineMs) < 0) return false;
  state = LoginState::NoAnswer;
  return true;
}

void LoginMachine::reset() {
  state = LoginState::Idle;
  sentMs = deadlineMs = rttMs = 0;
  haveRtt = false;
  answer = LoginAnswer();
}

// ---------------------------------------------------------------------------------------------- status
bool statusParse(const uint8_t* buf, int len, Status* out) {
  if (buf == nullptr || out == nullptr) return false;
  if (len < kRepeaterStatsBytes) return false;
  const uint8_t* p = buf;
  auto u16 = [&](int off) {
    uint16_t v;
    memcpy(&v, p + off, sizeof(v));
    return v;
  };
  auto i16 = [&](int off) {
    int16_t v;
    memcpy(&v, p + off, sizeof(v));
    return v;
  };
  auto u32 = [&](int off) {
    uint32_t v;
    memcpy(&v, p + off, sizeof(v));
    return v;
  };
  Status s;
  s.battMv = u16(0);
  s.txQueue = u16(2);
  s.noiseFloor = i16(4);
  s.lastRssi = i16(6);
  s.rxPackets = u32(8);
  s.txPackets = u32(12);
  s.airtimeSec = u32(16);
  s.uptimeSec = u32(20);
  s.sentFlood = u32(24);
  s.sentDirect = u32(28);
  s.recvFlood = u32(32);
  s.recvDirect = u32(36);
  s.errEvents = u16(40);
  s.lastSnr4 = i16(42);
  s.directDups = u16(44);
  s.floodDups = u16(46);
  s.rxAirtimeSec = u32(48);
  s.rxCrcErrors = u32(52);
  s.valid = true;
  *out = s;
  return true;
}

// ------------------------------------------------------------------------------------------ formatting
int uptimeText(char* out, size_t cap, uint32_t seconds) {
  if (out == nullptr || cap == 0) return 0;
  const uint32_t d = seconds / 86400u;
  const uint32_t h = (seconds / 3600u) % 24u;
  const uint32_t m = (seconds / 60u) % 60u;
  const uint32_t s = seconds % 60u;
  int n;
  if (d > 0)
    n = snprintf(out, cap, "%ud %02u:%02u", (unsigned)d, (unsigned)h, (unsigned)m);
  else if (h > 0)
    n = snprintf(out, cap, "%uh %02um", (unsigned)h, (unsigned)m);
  else
    n = snprintf(out, cap, "%um %02us", (unsigned)m, (unsigned)s);
  return n > 0 ? n : 0;
}

bool batteryPlausible(uint16_t milliVolts) {
  return milliVolts >= kBatteryMinMv && milliVolts <= kBatteryMaxMv;
}

int batteryVoltsText(char* out, size_t cap, uint16_t milliVolts) {
  if (out == nullptr || cap == 0) return 0;
  if (!batteryPlausible(milliVolts)) {
    snprintf(out, cap, "n/a");
    return (int)strlen(out);
  }
  const int n = snprintf(out, cap, "%u.%02u V", (unsigned)(milliVolts / 1000),
                         (unsigned)((milliVolts % 1000) / 10));
  return n > 0 ? n : 0;
}

int batteryPercent(uint16_t milliVolts) {
  // A single Li-ion cell: 3.0 V empty, 4.2 V full, linear (the same rough reading the status bar uses).
  if (milliVolts < 3000 || milliVolts > 4300) return -1;
  int pct = (int)(((int)milliVolts - 3000) * 100 / 1200);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  return pct;
}

int snrText(char* out, size_t cap, int8_t snr4) {
  if (out == nullptr || cap == 0) return 0;
  const bool neg = snr4 < 0;
  const int a = neg ? -(int)snr4 : (int)snr4;
  const int n = snprintf(out, cap, "%s%d.%02d dB", neg ? "-" : "", a / 4, (a % 4) * 25);
  return n > 0 ? n : 0;
}

// ====================================================================================== part 2a: settings
namespace {

const char* const kLabels[kSetRowCount] = {
    "Name",      "Owner info", "Position",   "Repeat",       "Power save",
    "TX power",  "Advert local", "Advert flood", "Clock sync", "Admin password", "Reboot",
    // S527 rB: no headings in this list; the groups stay in the user's order.
    "Radio freq", "Radio BW", "Radio SF", "Radio CR",
    "RX delay", "TX delay", "Direct TX delay", "Airtime factor", "Flood max", "Loop detect",
    "Multi acks", "Advert interval", "Flood advert interval", "Path hash mode",
    "Int threshold", "AGC reset interval", "CAD", "RX gain", "Duty cycle",
    // S528 v113: the REGIONS section. A region slot's label is dynamic (regionRowLabel), so its entry here is
    // empty; an empty slot is never drawn or focused. v116 adds the read-only Home line and the Add row.
    "REGIONS", "Default region", "Home region",
    "", "", "", "", "", "", "", "",
    "Add region", "Save regions"};

// A tiny strict parser: digits, one optional '.', digits. No signs, no exponents. Used by the coordinate and the
// TX-power readers, so a stray answer ("OK", "Error...") is refused rather than read as a number.
bool parseUnsigned(const char* s, unsigned long* whole, unsigned long* frac, int* frac_digits) {
  if (s == nullptr) return false;
  unsigned long w = 0, f = 0;
  int           digits = 0, fd = 0;
  bool          dot = false;
  while (*s) {
    if (*s == '.' && !dot) {
      dot = true;
      s++;
      continue;
    }
    if (*s < '0' || *s > '9') return false;
    if (!dot) {
      if (++digits > 9) return false;
      w = w * 10 + (unsigned long)(*s - '0');
    } else {
      if (++fd > 9) return false;
      f = f * 10 + (unsigned long)(*s - '0');
    }
    s++;
  }
  if (digits == 0 && fd == 0) return false;   // "" and "." are not numbers
  *whole = w;
  *frac = f;
  *frac_digits = fd;
  return true;
}

// The reads, in the order the link sends them: one value per row, Position taking two. S529 round L reorders the
// first six to be exactly the LOGIN's lines (name, lat, lon, repeat, tx, radio); Owner and Power save follow, so
// the login stops at six and every later row is still filled by its own `get` or by `a`'s full 23.
const char* const kReads[kSetReadCount] = {
    kCliGetName, kCliGetLat, kCliGetLon, kCliGetRepeat, kCliGetTx, kCliGetRadio,
    kCliGetOwner, kCliPowerSavingRead,
    kCliGetRxDelay, kCliGetTxDelay, kCliGetDirectTxDelay, kCliGetAf, kCliGetFloodMax, kCliGetLoopDetect,
    kCliGetMultiAcks, kCliGetAdvertInterval, kCliGetFloodAdvertInterval,
    kCliGetPathHash,
    kCliGetIntThresh, kCliGetAgcReset, kCliGetCad, kCliGetRxGain, kCliGetDutycycle};

// S527 rB: numeric rows' refused-value sentence, one home. nullptr = not a numeric text row.
const char* const kRanges[kSetRowCount] = {
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr,                                  // RadioFreq..RadioCr (read-only)
    "0-20 seconds", "0-2 seconds", "0-2 seconds", "0-9", "0-64",
    "off, minimal, moderate or strict", "on or off", "0 or 60-240 minutes", "0 or 3-168 hours",
    "0, 1 or 2", "0-255", "0-1020", "on or off", "on or off", "1-100",
    // S528 v113: no numeric range for the REGIONS rows (the default picker and the confirm own them).
    nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr};

const char* const kLoopText[4] = {"off", "minimal", "moderate", "strict"};
const char* const kLoopCmd[4] = {"set loop.detect off", "set loop.detect minimal",
                                 "set loop.detect moderate", "set loop.detect strict"};

}  // namespace

const char* setRowLabel(int row) {
  if (row < 0 || row >= kSetRowCount) return "";
  return kLabels[row];
}

bool setRowIsReadOnly(int row) {
  return row == (int)SetRow::RadioFreq || row == (int)SetRow::RadioBw || row == (int)SetRow::RadioSf ||
         row == (int)SetRow::RadioCr;
}
bool setRowIsCycle(int row) { return row == (int)SetRow::LoopDetect; }
bool setRowIsConfirm(int row) { return row == (int)SetRow::PathHash; }
const char* setRowRangeText(int row) {
  if (row < 0 || row >= kSetRowCount) return nullptr;
  return kRanges[row];
}
bool setRowIsText(int row) {
  if (row == (int)SetRow::Name || row == (int)SetRow::Owner || row == (int)SetRow::Position) return true;
  return setRowRangeText(row) != nullptr && !setRowIsCycle(row);
}
bool setRowIsToggle(int row) {
  return row == (int)SetRow::Repeat || row == (int)SetRow::PowerSave || row == (int)SetRow::MultiAcks ||
         row == (int)SetRow::Cad || row == (int)SetRow::RxGain;
}
bool setRowIsStepper(int row) { return row == (int)SetRow::TxPower; }
bool setRowIsPassword(int row) { return row == (int)SetRow::AdminPassword; }
bool setRowIsAction(int row) {
  return row == (int)SetRow::AdvertLocal || row == (int)SetRow::AdvertFlood ||
         row == (int)SetRow::ClockSync || row == (int)SetRow::Reboot;
}

const char* setRowReadCmd(int row) {
  switch ((SetRow)row) {
    case SetRow::Name: return kCliGetName;
    case SetRow::Owner: return kCliGetOwner;
    case SetRow::Position: return kCliGetLat;
    case SetRow::Repeat: return kCliGetRepeat;
    case SetRow::PowerSave: return kCliPowerSavingRead;
    case SetRow::TxPower: return kCliGetTx;
    // S527 rB: one `get radio` fills all four RADIO rows; the other three are filled by it, not read again.
    case SetRow::RadioFreq: return kCliGetRadio;
    case SetRow::RxDelay: return kCliGetRxDelay;
    case SetRow::TxDelay: return kCliGetTxDelay;
    case SetRow::DirectTxDelay: return kCliGetDirectTxDelay;
    case SetRow::Af: return kCliGetAf;
    case SetRow::FloodMax: return kCliGetFloodMax;
    case SetRow::LoopDetect: return kCliGetLoopDetect;
    case SetRow::MultiAcks: return kCliGetMultiAcks;
    case SetRow::AdvertInterval: return kCliGetAdvertInterval;
    case SetRow::FloodAdvertInterval: return kCliGetFloodAdvertInterval;
    case SetRow::PathHash: return kCliGetPathHash;
    case SetRow::IntThresh: return kCliGetIntThresh;
    case SetRow::AgcReset: return kCliGetAgcReset;
    case SetRow::Cad: return kCliGetCad;
    case SetRow::RxGain: return kCliGetRxGain;
    case SetRow::Dutycycle: return kCliGetDutycycle;
    default: return nullptr;   // the actions have nothing to read
  }
}

const char* setRowReadCmd2(int row) { return row == (int)SetRow::Position ? kCliGetLon : nullptr; }

const char* setRowActionCmd(int row) {
  switch ((SetRow)row) {
    case SetRow::AdvertLocal: return kCliAdvertLocal;
    case SetRow::AdvertFlood: return kCliAdvertFlood;
    case SetRow::ClockSync: return kCliClockSync;
    case SetRow::Reboot: return kCliReboot;
    default: return nullptr;
  }
}

// S529 round K: the row family, in the SAME order the Enter body dispatches. Read-only comes first for the four
// RADIO rows (Enter never sends), and every REGIONS row is one family because its own sheet/read owns the row.
SetRowKind setRowKind(int row) {
  if (row < 0 || row >= kSetRowCount) return SetRowKind::None;
  if (setRowIsRegionHeading(row) || setRowIsRegionDefault(row) || setRowIsRegionHome(row) ||
      setRowIsRegionAdd(row) || setRowIsRegionSave(row) || setRowIsRegionSlot(row))
    return SetRowKind::Region;
  if (setRowIsReadOnly(row)) return SetRowKind::ReadOnly;
  if (setRowIsAction(row)) return SetRowKind::Action;
  if (setRowIsPassword(row)) return SetRowKind::Password;
  if (setRowIsStepper(row)) return SetRowKind::Stepper;
  if (setRowIsCycle(row)) return SetRowKind::Cycle;
  if (setRowIsConfirm(row)) return SetRowKind::Confirm;
  if (setRowIsToggle(row)) return SetRowKind::Toggle;
  if (setRowIsText(row)) return SetRowKind::Text;
  return SetRowKind::None;
}

SettingsEnterAction settingsEnterAction(SetRowKind kind, bool hasValue, bool readInFlight,
                                        bool focusStillOnRow, bool sheetOpen) {
  // A pending Enter belongs to the row and to the moment it was pressed. Moving the focus or opening any
  // sheet/edit makes it stale: doing the old row's action on the new screen would be a change nobody asked for.
  if (!focusStillOnRow || sheetOpen) return SettingsEnterAction::Drop;
  if (kind == SetRowKind::None || kind == SetRowKind::ReadOnly) return SettingsEnterAction::Refuse;
  if (hasValue) return SettingsEnterAction::RunNow;
  // These three have no value to wait for: an action has no read line, the password field is a NEW value, and
  // a region row does its own read/sheet (the REGIONS heading's Enter is the three-line region read).
  if (kind == SetRowKind::Action || kind == SetRowKind::Password || kind == SetRowKind::Region)
    return SettingsEnterAction::RunNow;
  // Text, toggle, cycle, confirm and the TX stepper all need the repeater's own value: a flip or a pre-filled
  // field built from a guess would be a value nobody read.
  if (readInFlight) return SettingsEnterAction::Refuse;
  return SettingsEnterAction::StartRead;
}

RequestRetryAction requestMissAction(bool loginRequest, bool alreadyRetried) {
  // Only the login's own seven requests retry, and only once each. A manual `r`/`a` miss is final: the user
  // asked for it and can ask again.
  if (!loginRequest) return RequestRetryAction::None;
  return alreadyRetried ? RequestRetryAction::Stop : RequestRetryAction::Retry;
}

bool setRowReadOnDemand(int row) {
  for (int i = kSetReadLoginCount; i < kSetReadCount; ++i) {
    if (setReadRow(kReads[i]) == row) return true;
  }
  return false;
}

const char* setReadCmd(int i) {
  if (i < 0 || i >= kSetReadCount) return nullptr;
  return kReads[i];
}

int setReadRow(const char* cmd) {
  if (cmd == nullptr) return -1;
  if (strcmp(cmd, kCliGetName) == 0) return (int)SetRow::Name;
  if (strcmp(cmd, kCliGetOwner) == 0) return (int)SetRow::Owner;
  if (strcmp(cmd, kCliGetLat) == 0 || strcmp(cmd, kCliGetLon) == 0) return (int)SetRow::Position;
  if (strcmp(cmd, kCliGetRepeat) == 0) return (int)SetRow::Repeat;
  if (strcmp(cmd, kCliPowerSavingRead) == 0) return (int)SetRow::PowerSave;
  if (strcmp(cmd, kCliGetTx) == 0) return (int)SetRow::TxPower;
  if (strcmp(cmd, kCliGetRadio) == 0) return (int)SetRow::RadioFreq;
  if (strcmp(cmd, kCliGetRxDelay) == 0) return (int)SetRow::RxDelay;
  if (strcmp(cmd, kCliGetTxDelay) == 0) return (int)SetRow::TxDelay;
  if (strcmp(cmd, kCliGetDirectTxDelay) == 0) return (int)SetRow::DirectTxDelay;
  if (strcmp(cmd, kCliGetAf) == 0) return (int)SetRow::Af;
  if (strcmp(cmd, kCliGetFloodMax) == 0) return (int)SetRow::FloodMax;
  if (strcmp(cmd, kCliGetLoopDetect) == 0) return (int)SetRow::LoopDetect;
  if (strcmp(cmd, kCliGetMultiAcks) == 0) return (int)SetRow::MultiAcks;
  if (strcmp(cmd, kCliGetAdvertInterval) == 0) return (int)SetRow::AdvertInterval;
  if (strcmp(cmd, kCliGetFloodAdvertInterval) == 0) return (int)SetRow::FloodAdvertInterval;
  if (strcmp(cmd, kCliGetPathHash) == 0) return (int)SetRow::PathHash;
  if (strcmp(cmd, kCliGetIntThresh) == 0) return (int)SetRow::IntThresh;
  if (strcmp(cmd, kCliGetAgcReset) == 0) return (int)SetRow::AgcReset;
  if (strcmp(cmd, kCliGetCad) == 0) return (int)SetRow::Cad;
  if (strcmp(cmd, kCliGetRxGain) == 0) return (int)SetRow::RxGain;
  if (strcmp(cmd, kCliGetDutycycle) == 0) return (int)SetRow::Dutycycle;
  return -1;
}

// =============================================================================== S528 v113: regions
namespace {

// RegionMap.cpp:52-55: '-' '$' '#' digits and c >= 'A' (so lowercase and UTF-8 bytes pass too).
bool regionNameChar(char c) {
  const unsigned char u = (unsigned char)c;   // upstream takes uint8_t, so UTF-8 bytes pass
  return u == '-' || u == '$' || u == '#' || (u >= '0' && u <= '9') || u >= 'A';
}

// A name the CLI can send: 1..kRegionNameMax bytes, RegionMap's own alphabet, and never the wildcard.
bool regionNameValid(const char* name) {
  if (name == nullptr || name[0] == '\0' || strcmp(name, "*") == 0) return false;
  int n = 0;
  for (const char* p = name; *p != '\0'; ++p) {
    if (++n > kRegionNameMax || !regionNameChar(*p)) return false;
  }
  return true;
}

// The list writer emits `name,name,...,name` with no spaces, '*' for the wildcard and "-none-" when empty
// (RegionMap.cpp:319-345). One token at a time; empty items and a trailing comma are simply skipped.
struct RegionIter {
  const char* p = nullptr;
  char        name[kRegionNameMax + 1] = "";
  bool        wildcard = false;
  bool        valid = false;
};

bool regionIterNext(RegionIter* it) {
  if (it == nullptr || it->p == nullptr) return false;
  while (*it->p != '\0') {
    const char* comma = strchr(it->p, ',');
    const size_t len  = comma != nullptr ? (size_t)(comma - it->p) : strlen(it->p);
    const char*  tok  = it->p;
    it->p = comma != nullptr ? comma + 1 : it->p + len;
    it->valid    = true;
    it->wildcard = false;
    it->name[0]  = '\0';
    if (len == 0) continue;                                      // an empty item
    if (len == 6 && memcmp(tok, "-none-", 6) == 0) continue;     // CommonCLI.cpp:1014
    if (len == 1 && tok[0] == '*') {
      it->wildcard = true;
      return true;
    }
    if (len > (size_t)kRegionNameMax) {
      it->valid = false;
      return true;
    }
    for (size_t i = 0; i < len; ++i) {
      if (!regionNameChar(tok[i])) {
        it->valid = false;
        return true;
      }
    }
    memcpy(it->name, tok, len);
    it->name[len] = '\0';
    return true;
  }
  return false;
}

bool regionListScanOk(const char* list, bool* hasWildcard) {
  if (hasWildcard != nullptr) *hasWildcard = false;
  RegionIter it{list};
  while (regionIterNext(&it)) {
    if (!it.valid) return false;
    if (it.wildcard && hasWildcard != nullptr) *hasWildcard = true;
  }
  return true;
}

bool regionListHasName(const char* list, const char* want, bool* wildcard) {
  if (wildcard != nullptr) *wildcard = false;
  RegionIter it{list};
  while (regionIterNext(&it)) {
    if (!it.valid) return false;
    if (it.wildcard) {
      if (wildcard != nullptr) *wildcard = true;
      continue;
    }
    if (strcmp(it.name, want) == 0) return true;
  }
  return false;
}

// S529 H6: count the tree's RAW node tokens exactly equal to `tok` (the text after the leading spaces and
// before " F" or the newline). When `before` is non-null, only lines that START before it are counted, which
// gives the occurrence index of the current token. Upstream prints one line per region, so these counts are
// the evidence used to read an ambiguous trailing '^'.
int countTreeTokens(const char* raw, const char* tok, size_t tokLen, const char* before) {
  int n = 0;
  for (const char* p = raw; p != nullptr && *p != '\0';) {
    if (before != nullptr && p >= before) break;
    const char* eol = strchr(p, '\n');
    if (eol == nullptr) break;   // a cut partial line is not a complete node
    const char* q = p;
    while (q < eol && *q == ' ') ++q;
    const char* e = q;
    while (e < eol && *e != ' ') ++e;
    if ((size_t)(e - q) == tokLen && strncmp(q, tok, tokLen) == 0) ++n;
    p = eol + 1;
  }
  return n;
}

const RegionNode* regionTreeFind(const Regions& r, const char* name) {
  if (name == nullptr || name[0] == '\0') return nullptr;
  const char* n = name[0] == '#' ? name + 1 : name;
  for (int i = 0; i < r.treeCount; ++i) {
    if (strcmp(r.tree[i].name, n) == 0) return &r.tree[i];
  }
  return nullptr;
}

// S529 G4: the two lists parsed and neither may have skipped a name. Both cross-checks below need that,
// because they use the lists as the authority on which names exist.
bool regionListsReady(const Regions& r) { return r.haveAllowed && r.haveDenied && !r.incomplete; }

// S529 G4(b): do the tree's named nodes and the two lists' names form the same SET? Used ONLY to release the
// 159-character cut test: if every complete line the cut payload held names exactly the names the lists name,
// the missing tail could not have held another name, so the tree is provably complete.
bool regionTreeNameSetMatchesLists(const Regions& r) {
  int treeNames = 0;
  for (int i = 1; i < r.treeCount; ++i) {
    if (!regionListHasName(r.allowed, r.tree[i].name, nullptr) &&
        !regionListHasName(r.denied, r.tree[i].name, nullptr))
      return false;
    ++treeNames;
  }
  int listNames = 0;
  RegionIter a{r.allowed};
  while (regionIterNext(&a)) {
    if (!a.valid) return false;
    if (a.wildcard) continue;
    if (regionTreeFind(r, a.name) == nullptr) return false;
    ++listNames;
  }
  RegionIter d{r.denied};
  while (regionIterNext(&d)) {
    if (!d.valid) return false;
    if (d.wildcard) continue;
    if (regionTreeFind(r, d.name) == nullptr) return false;
    ++listNames;
  }
  return treeNames == listNames;
}


// The tree writer (RegionMap.cpp:288-305 printChildRegions) prints one node per line:
//   <depth spaces><name without '#'>[^][ F]\n
// It cannot print a cycle (F3), so a name that `region list` reports but the tree never reaches is a
// DISAGREEMENT and takes the round C note path (the raw tree, no guessed row).
// S528 round F: a CUT tree is not a disagreement. BufStream::write (RegionMap.cpp:14-19) allows at most 159
// characters, so a cut reply either ends inside a line or fills the payload. Its complete lines are still
// validated here; if they parse, the caller keeps the two lists' rows (F6) and the tree data is dropped.
bool regionTreeParse(Regions* r) {
  r->treeCount      = 0;
  r->treeBad        = false;
  r->treeIncomplete = false;
  r->homeKnown      = false;
  r->hasHome        = false;
  r->homeName[0]    = '\0';
  if (r->treeRaw[0] == '\0') {
    r->treeBad = true;
    return false;
  }
  const size_t len = strlen(r->treeRaw);
  // S528 round F (F4): RegionMap.cpp:14-19 writes into reply[160] through BufStream, one byte at a time,
  // and refuses the byte that would land at index 159 (so the text is at most 159 chars). A cut reply
  // therefore stops inside a line, OR fills the payload exactly, where a complete node could have been the
  // one dropped. The old "+ one maximum line" term called every tree of 95+ bytes full (a complete 112-byte one
  // included). The LISTS keep their conservative test (regionRebuild): a list SKIPS a name that does not fit
  // (RegionMap.cpp:337) and leaves no trace, so one maximum name near the end may indeed be missing.
  // S529 G4(b): the 159-byte test is only the CONSERVATIVE default. A payload that ends in '\n' and whose
  // complete lines name exactly the two lists' names cannot have lost a node (a node needs a name the lists
  // would name), so it is released below, after every line has been parsed.
  const bool cutEol = r->treeRaw[len - 1] != '\n';
  const bool cutLen = len >= (size_t)kRegionReplyBytes - 1;
  r->treeIncomplete = cutEol || cutLen;

  const char* p         = r->treeRaw;
  int         prevDepth = -1;
  int         homes     = 0;
  bool        ambiguous = false;
  while (*p != '\0') {
    const char* eol = strchr(p, '\n');
    if (eol == nullptr) {   // the BufStream cut the last line
      if (!r->treeIncomplete) {   // only a reply F4 calls cut may have a missing final newline
        r->treeBad = true;
        return false;
      }
      break;   // the partial line is not a node; every complete line above was validated
    }
    int depth = 0;
    while (p + depth < eol && p[depth] == ' ') ++depth;
    if (depth >= kMaxRegionNames) {
      r->treeBad = true;
      return false;
    }
    const char* q      = p + depth;
    // S528 round F (F3): upstream prints the home marker as a trailing '^' ON the name
    // (`"%s%s F\n", skip_hash(name), id == home_id ? "^" : ""`, RegionMap.cpp:294-302). So '^' is the home
    // marker ONLY as the name token's last character; a '^' anywhere else is part of the name, because
    // RegionMap's alphabet (u >= 'A') allows it. "A^B F" is the region A^B with no home; "A^B^ F" is A^B
    // and home. The old scan stopped at the first '^' and then found B after it, calling the whole tree bad.
    const char* nameEnd = q;
    while (nameEnd < eol && *nameEnd != ' ') ++nameEnd;   // the whole token, up to the " F" or the newline
    bool home = false;
    if (nameEnd > q && nameEnd[-1] == '^') {
      // S529 G4(a): when BOTH lists are present and neither is cut they are the authority: the '^' is the home
      // marker UNLESS the stripped name is not in either list while the full token (with the '^') is. Then the
      // '^' is part of a region's name. '^' alone and '^^' go through the same rule. Without both lists this
      // is exactly v117's rule: a trailing '^' is the mark.
      home = true;
      if (regionListsReady(*r)) {
        const size_t fullLen = (size_t)(nameEnd - q);
        char         full[kRegionNameMax + 2];
        const bool   fullFits = fullLen <= (size_t)kRegionNameMax + 1;
        if (fullFits) {
          memcpy(full, q, fullLen);
          full[fullLen] = '\0';
        }
        char       stripped[kRegionNameMax + 1];
        const bool strippedFits = fullLen - 1 <= (size_t)kRegionNameMax;
        if (strippedFits) {
          memcpy(stripped, q, fullLen - 1);
          stripped[fullLen - 1] = '\0';
        }
        const bool strippedIn = strippedFits && (regionListHasName(r->allowed, stripped, nullptr) ||
                                                 regionListHasName(r->denied, stripped, nullptr));
        const bool fullIn = fullFits && (regionListHasName(r->allowed, full, nullptr) ||
                                         regionListHasName(r->denied, full, nullptr));
        if (!strippedIn && fullIn) {
          home = false;   // the '^' belongs to the name
        } else if (strippedIn && fullIn) {
          // S529 H6: BOTH readings name something the lists know. Upstream prints ONE LINE PER REGION, so
          // the rest of the tree decides. A plain `stripped` token anywhere already accounts for that name:
          // this token is then the full name with no home mark (probe: x^ not home, tree "x" + "x^"). With
          // no plain token, every token that could be x is another `full` token; the first in the writer's
          // order is taken as x with the home mark, the later one as x^ (probe: x home, tree "x^ F" + "x^").
          // S529 sweep 4 #2 (Claude): this is a GUESS, not a guarantee: the repeater prints regions in
          // CREATION order (RegionMap::printChildRegions walks regions[]), so if x^ was created before x the
          // badge lands on the wrong one of the two. Only the home badge / default name can be wrong; rows,
          // nesting and commands are right either way. Accepted: it needs regions named x and x^, x home.
          const int plain = countTreeTokens(r->treeRaw, stripped, fullLen - 1, nullptr);
          const int caret = countTreeTokens(r->treeRaw, full, fullLen, nullptr);
          if (plain > 0) {
            home = false;
          } else if (caret >= 2) {
            const int prior = countTreeTokens(r->treeRaw, full, fullLen, p);
            home = (prior == 0);
          } else {
            // One token cannot name two listed regions. Do not drop the whole section: the cut-tree path
            // below shows the two lists' rows with no nesting/home instead.
            ambiguous = true;
          }
        }
      }
      if (home) --nameEnd;   // the '^' is the marker, not part of the name
    }
    const size_t nlen = (size_t)(nameEnd - q);
    if (nlen == 0 || nlen > (size_t)kRegionNameMax) {
      r->treeBad = true;
      return false;
    }
    const bool is_wild = (r->treeCount == 0 && nlen == 1 && q[0] == '*');
    if (!is_wild) {
      for (size_t i = 0; i < nlen; ++i) {
        if (!regionNameChar(q[i])) {
          r->treeBad = true;
          return false;
        }
      }
    }
    const char* after = nameEnd;
    if (home) ++after;   // step over the '^' the writer put between the name and " F"
    bool flood = false;
    if (after < eol) {
      if (after + 2 == eol && after[0] == ' ' && after[1] == 'F') {
        flood = true;
      } else {
        r->treeBad = true;
        return false;
      }
    }
    if (r->treeCount == 0) {
      if (depth != 0 || nlen != 1 || q[0] != '*') {   // the wildcard is first at depth 0 (F1)
        r->treeBad = true;
        return false;
      }
    } else if (depth == 0 || depth > prevDepth + 1) {
      r->treeBad = true;
      return false;
    }

    // S528 round F (F1): a 160-byte answer holds 53 one-byte node lines (159 chars), but the array is 33
    // entries. Refuse BEFORE touching r->tree[r->treeCount]; without this the writes land in whatever follows
    // the static Settings object (ASan: "0 bytes after global variable 's'", a 72-byte RegionNode each).
    if (r->treeCount >= kMaxRegionTreeNodes) {
      r->treeBad = true;
      return false;
    }
    RegionNode& nd = r->tree[r->treeCount];
    nd             = RegionNode();
    memcpy(nd.name, q, nlen);
    nd.name[nlen] = '\0';
    nd.depth      = depth;
    nd.wildcard   = (r->treeCount == 0);
    nd.home       = home;
    nd.floodOn    = flood;
    if (depth == 0) {
      snprintf(nd.parent, sizeof(nd.parent), "*");
    } else {
      int parent = r->treeCount - 1;
      while (parent >= 0 && r->tree[parent].depth != depth - 1) --parent;
      if (parent < 0) {
        r->treeBad = true;
        return false;
      }
      char parent_name[kRegionNameMax + 1] = "";
      snprintf(parent_name, sizeof(parent_name), "%s", r->tree[parent].name);
      snprintf(nd.parent, sizeof(nd.parent), "%s", parent_name);
    }
    for (int i = 0; i < r->treeCount; ++i) {
      if (strcmp(r->tree[i].name, nd.name) == 0) {   // duplicate names cannot happen upstream
        r->treeBad = true;
        return false;
      }
    }
    if (home) {
      if (++homes > 1) {
        r->treeBad = true;
        return false;
      }
      r->hasHome = true;
      snprintf(r->homeName, sizeof(r->homeName), "%s", nd.name);
    }
    ++r->treeCount;
    prevDepth = depth;
    p         = eol + 1;
  }
  // S529 H6 fallback: one printed token could be either of two listed names (x or x^) and the tree has no
  // second line to decide it. Do NOT drop the section: mark it like a cut tree, which keeps the two lists'
  // rows with no nesting/home (regionRebuild's incomplete path).
  if (ambiguous) r->treeIncomplete = true;
  // S529 G4(b): the ONE release of the 159-byte cut test. Only a payload that ends in '\n' (no partial line),
  // has both lists parsed and not cut, and whose complete lines name exactly the lists' names is provably
  // complete. Anything else keeps v117's conservative answer.
  if (!ambiguous && r->treeIncomplete && cutLen && !cutEol && r->treeCount > 0 && regionListsReady(*r) &&
      regionTreeNameSetMatchesLists(*r)) {
    r->treeIncomplete = false;
  }
  if (r->treeIncomplete) {
    // S528 round F (F6): the reply was cut (F4) but every complete line parsed. The missing tail can hold
    // names, parents and the '^', so NONE of this tree is used for the rows: the two lists stay the source
    // (flood state only, no nesting, no home). `incomplete` keeps Add and Move off and the heading says why.
    // The next full read replaces this; there is no retry here.
    r->treeCount   = 0;
    r->homeKnown   = false;
    r->hasHome     = false;
    r->homeName[0] = '\0';
    return true;
  }
  if (r->treeCount == 0) {
    r->treeBad = true;
    return false;
  }
  r->homeKnown = true;
  return true;
}

// F2/F3: the tree and the lists must name the same set, or a row would be invented. The wildcard is in
// the tree always; the lists put it in exactly one of the two.
bool regionTreeMatchesLists(const Regions& r) {
  bool aw = false, dw = false;
  if (!regionListScanOk(r.allowed, &aw) || !regionListScanOk(r.denied, &dw)) return false;
  if (aw == dw) return false;   // the wildcard must appear in exactly one list
  for (int i = 1; i < r.treeCount; ++i) {
    if (!regionListHasName(r.allowed, r.tree[i].name, nullptr) &&
        !regionListHasName(r.denied, r.tree[i].name, nullptr))
      return false;
  }
  RegionIter a{r.allowed};
  while (regionIterNext(&a)) {
    if (a.valid && !a.wildcard && regionTreeFind(r, a.name) == nullptr) return false;
  }
  RegionIter d{r.denied};
  while (regionIterNext(&d)) {
    if (d.valid && !d.wildcard && regionTreeFind(r, d.name) == nullptr) return false;
  }
  return true;
}

void regionAddRow(Regions* r, const char* name, bool wildcard, bool on) {
  for (int i = 0; i < r->count; ++i) {
    if (r->rows[i].wildcard == wildcard &&
        (wildcard || strcmp(r->rows[i].name, name) == 0))
      return;
  }
  if (r->count >= kMaxRegionRows) {
    ++r->more;
    return;
  }
  RegionRow& row = r->rows[r->count++];
  row = RegionRow();
  if (!wildcard) snprintf(row.name, sizeof(row.name), "%s", name);
  row.wildcard = wildcard;
  row.floodOn  = on;
  const RegionNode* nd = nullptr;
  if (r->haveTree && !r->treeBad) {
    nd = wildcard ? (r->treeCount > 0 ? &r->tree[0] : nullptr) : regionTreeFind(*r, name);
  }
  if (nd != nullptr) {
    row.depth = nd->depth;
    row.home  = nd->home;
    snprintf(row.parent, sizeof(row.parent), "%s", nd->parent);
  } else if (wildcard) {
    snprintf(row.parent, sizeof(row.parent), "*");
  }
}

// Rebuild the page's rows from the raw answers. False = a list, the pair or the tree is not usable; the
// caller's note then carries the raw answer and NO row is guessed.
bool regionRebuild(Regions* r) {
  r->incomplete = false;
  r->note[0]    = '\0';
  r->noteBad    = false;
  r->count      = 0;
  r->more       = 0;
  r->treeBad    = false;
  if (!r->haveAllowed || !r->haveDenied) return true;

  // RegionMap.cpp:337 appends only when (used + name_len + 2) < 160. The longest name is 30 bytes, so a
  // reply of 128 bytes or more may have had one silently skipped. This is the exact fit test, not a guess.
  const size_t alen = strlen(r->allowed);
  const size_t dlen = strlen(r->denied);
  r->incomplete = alen + (size_t)kRegionNameMax + 2 >= (size_t)kRegionReplyBytes ||
                  dlen + (size_t)kRegionNameMax + 2 >= (size_t)kRegionReplyBytes;

  bool aw = false, dw = false;
  if (!regionListScanOk(r->allowed, &aw)) {
    snprintf(r->note, sizeof(r->note), "%s", r->allowed);
    r->noteBad = true;
    return false;
  }
  if (!regionListScanOk(r->denied, &dw)) {
    snprintf(r->note, sizeof(r->note), "%s", r->denied);
    r->noteBad = true;
    return false;
  }
  // A name in BOTH lists (or the wildcard in both) is an inconsistent pair: show the raw answer, guess nothing.
  if (aw && dw) {
    snprintf(r->note, sizeof(r->note), "%s", r->allowed);
    r->noteBad = true;
    return false;
  }
  {
    RegionIter a{r->allowed};
    while (regionIterNext(&a)) {
      if (!a.valid) {
        snprintf(r->note, sizeof(r->note), "%s", r->allowed);
        r->noteBad = true;
        return false;
      }
      if (a.wildcard) continue;
      if (regionListHasName(r->denied, a.name, nullptr)) {
        snprintf(r->note, sizeof(r->note), "%s", r->allowed);
        r->noteBad = true;
        return false;
      }
    }
  }
  if (r->haveTree) {
    if (!regionTreeParse(r)) {
      r->treeBad = true;
      snprintf(r->note, sizeof(r->note), "%s", r->treeRaw);
      r->noteBad = true;
      return false;
    }
    if (r->treeIncomplete) {
      // S528 round F (F6): ONLY the tree was cut; both lists parsed above. The rows below come from the
      // lists alone (regionTreeParse dropped the partial tree), and the heading says "may be incomplete".
      // The tree cannot be matched against the lists: its missing tail may name nodes, so a mismatch would
      // be a fact about the cut, not about the repeater. A malformed COMPLETE line already returned above.
      r->incomplete = true;
    } else if (!regionTreeMatchesLists(*r)) {
      r->treeBad = true;
      snprintf(r->note, sizeof(r->note), "%s", r->treeRaw);
      r->noteBad = true;
      return false;
    }
  }

  // The wildcard row first (RegionMap.cpp:321-325 writes it first), then the allowed names, then the
  // denied-only names, each in the repeater's own order. The tree supplies depth/home/parent only.
  if (aw || dw) regionAddRow(r, "", true, aw);
  {
    RegionIter a{r->allowed};
    while (regionIterNext(&a)) {
      if (a.valid && !a.wildcard) regionAddRow(r, a.name, false, true);
    }
  }
  {
    RegionIter d{r->denied};
    while (regionIterNext(&d)) {
      if (d.valid && !d.wildcard) regionAddRow(r, d.name, false, false);
    }
  }
  return true;
}

bool regionParseDefault(const char* reply, bool* has, char* name, size_t cap) {
  static const char kPrefix[] = " default scope is ";   // CommonCLI.cpp: " default scope is %s"
  const size_t pl = sizeof(kPrefix) - 1;
  if (reply == nullptr || strncmp(reply, kPrefix, pl) != 0) return false;
  const char* v = reply + pl;
  if (strcmp(v, "<null>") == 0) {
    *has = false;
    if (cap > 0) name[0] = '\0';
    return true;
  }
  if (!regionNameValid(v)) return false;
  *has = true;
  snprintf(name, cap, "%s", v);
  return true;
}

// THE one guard every region line passes through (round E item 7). `region load` starts the multi-line
// bulk mode (MyMesh.cpp:1199-1228) and `region def` rewrites the whole map (CommonCLI.cpp:892-905); neither
// may ever be built by this page, whatever name or parent was typed. We inspect the SECOND word of the
// finished line, so both the bare and the with-argument forms are refused.
int finishRegionLine(char* out, size_t cap, int n) {
  if (out == nullptr || cap == 0 || n <= 0 || (size_t)n >= cap) {
    if (out != nullptr && cap > 0) out[0] = '\0';
    return 0;
  }
  static const char kPrefix[] = "region ";
  const size_t      pl        = sizeof(kPrefix) - 1;
  if (strncmp(out, kPrefix, pl) == 0) {
    const char* w   = out + pl;
    const char* e   = w;
    while (*e != '\0' && *e != ' ') ++e;
    const size_t wl = (size_t)(e - w);
    if ((wl == 4 && memcmp(w, "load", 4) == 0) || (wl == 3 && memcmp(w, "def", 3) == 0)) {
      memset(out, 0, cap);   // never a forbidden line, not even half of one
      return 0;
    }
  }
  return n;
}

int buildRegionNameCmd(char* out, size_t cap, const char* verb, const char* name) {
  if (out == nullptr || cap == 0 || !regionNameValid(name)) {
    if (out != nullptr && cap > 0) out[0] = '\0';
    return 0;
  }
  const int n = snprintf(out, cap, "region %s %s", verb, name);
  return finishRegionLine(out, cap, n);
}

int buildRegionPutCmd(char* out, size_t cap, const char* name, const char* parent) {
  if (out == nullptr || cap == 0 || !regionNameValid(name)) {
    if (out != nullptr && cap > 0) out[0] = '\0';
    return 0;
  }
  const char* n = name[0] == '#' ? name + 1 : name;   // always one leading '#', never two
  const bool  top = parent == nullptr || parent[0] == '\0' || strcmp(parent, "*") == 0;
  int         len = 0;
  if (top) {
    len = snprintf(out, cap, "region put #%s", n);   // no parent argument = top level (CommonCLI.cpp:982)
  } else {
    if (!regionNameValid(parent)) {
      out[0] = '\0';
      return 0;
    }
    const char* pn = parent[0] == '#' ? parent + 1 : parent;
    len = snprintf(out, cap, "region put #%s #%s", n, pn);
  }
  return finishRegionLine(out, cap, len);
}

}  // namespace

RegionCmd regionCmdKind(const char* line) {
  if (line == nullptr) return RegionCmd::None;
  if (strcmp(line, kCliRegionListAllowed) == 0) return RegionCmd::ListAllowed;
  if (strcmp(line, kCliRegionListDenied) == 0) return RegionCmd::ListDenied;
  if (strcmp(line, kCliRegionDefaultRead) == 0) return RegionCmd::DefaultRead;
  if (strcmp(line, kCliRegionTree) == 0) return RegionCmd::TreeRead;
  if (strcmp(line, kCliRegionSave) == 0) return RegionCmd::Save;
  if (strncmp(line, "region allowf ", 14) == 0 && line[14] != '\0') return RegionCmd::AllowFlood;
  if (strncmp(line, "region denyf ", 13) == 0 && line[13] != '\0') return RegionCmd::DenyFlood;
  if (strncmp(line, "region default ", 15) == 0 && line[15] != '\0')
    return strcmp(line + 15, "<null>") == 0 ? RegionCmd::DefaultClear : RegionCmd::DefaultSet;
  if (strncmp(line, "region put ", 11) == 0 && line[11] != '\0') return RegionCmd::Put;
  if (strncmp(line, "region remove ", 14) == 0 && line[14] != '\0') return RegionCmd::Remove;
  if (strncmp(line, "region home ", 12) == 0 && line[12] != '\0') return RegionCmd::HomeSet;
  if (strncmp(line, "region load", 11) == 0 || strncmp(line, "region def", 10) == 0)
    return RegionCmd::None;   // the page never builds these; if one arrives it is not ours
  return RegionCmd::None;
}

bool regionCmdIsRead(RegionCmd c) {
  return c == RegionCmd::ListAllowed || c == RegionCmd::ListDenied || c == RegionCmd::DefaultRead ||
         c == RegionCmd::TreeRead;
}

bool regionCmdIsFlood(RegionCmd c) { return c == RegionCmd::AllowFlood || c == RegionCmd::DenyFlood; }

bool regionChangeAnswerOk(RegionCmd c, const char* reply) {
  if (reply == nullptr) return false;
  if (c == RegionCmd::DefaultSet || c == RegionCmd::DefaultClear) {
    // CommonCLI.cpp:962/973: " default scope is now <name>" / " default scope is now <null>".
    static const char kNow[] = " default scope is now ";
    const size_t      pl     = sizeof(kNow) - 1;
    return strncmp(reply, kNow, pl) == 0 && reply[pl] != '\0';
  }
  if (c == RegionCmd::HomeSet) {
    // CommonCLI.cpp:950: " home is now %s" (RAM only until `region save`, F7).
    static const char kHome[] = " home is now ";
    const size_t      pl      = sizeof(kHome) - 1;
    return strncmp(reply, kHome, pl) == 0 && reply[pl] != '\0';
  }
  if (c == RegionCmd::Put)
    return strcmp(reply, "OK - (flood allowed)") == 0;   // CommonCLI.cpp:991
  if (c == RegionCmd::AllowFlood || c == RegionCmd::DenyFlood || c == RegionCmd::Remove ||
      c == RegionCmd::Save)
    return strcmp(reply, "OK") == 0;   // CommonCLI.cpp:917/922/930/998 — exactly "OK"
  return false;
}

const char* regionReadCmd(int i) {
  switch (i) {
    case 0: return kCliRegionListAllowed;
    case 1: return kCliRegionListDenied;
    case 2: return kCliRegionDefaultRead;
    case 3: return kCliRegionTree;
    default: return nullptr;
  }
}

bool regionApplyAnswer(Settings* s, const char* read_cmd, const char* reply) {
  if (s == nullptr || read_cmd == nullptr || reply == nullptr) return false;
  Regions&    r = s->regions;
  const RegionCmd c = regionCmdKind(read_cmd);
  if (c == RegionCmd::ListAllowed || c == RegionCmd::ListDenied) {
    // A single unusable list is refused AT ONCE (its raw answer stays for the REGIONS row), rather than
    // waiting for the other list to arrive.
    bool wildcard = false;
    const bool ok = regionListScanOk(reply, &wildcard);
    if (c == RegionCmd::ListAllowed) {
      snprintf(r.allowed, sizeof(r.allowed), "%s", reply);
      r.haveAllowed = true;
    } else {
      snprintf(r.denied, sizeof(r.denied), "%s", reply);
      r.haveDenied = true;
    }
    if (!ok) {
      r.count   = 0;
      r.more    = 0;
      snprintf(r.note, sizeof(r.note), "%s", reply);
      r.noteBad = true;
      return false;
    }
    return regionRebuild(&r);
  }
  if (c == RegionCmd::DefaultRead) {
    r.haveDefaultRead = true;
    snprintf(r.defaultRaw, sizeof(r.defaultRaw), "%s", reply);
    bool has = false;
    char name[kRegionNameMax + 1] = "";
    if (!regionParseDefault(reply, &has, name, sizeof(name))) {
      r.defaultBad   = true;
      r.defaultKnown = false;
      r.hasDefault   = false;
      r.defaultName[0] = '\0';
      return false;
    }
    r.defaultBad   = false;
    r.defaultKnown = true;
    r.hasDefault   = has;
    snprintf(r.defaultName, sizeof(r.defaultName), "%s", name);
    return true;
  }
  if (c == RegionCmd::TreeRead) {
    r.haveTree = true;
    snprintf(r.treeRaw, sizeof(r.treeRaw), "%s", reply);
    return regionRebuild(&r);
  }
  return false;
}

int cliRegionAllow(char* out, size_t cap, const char* name) {
  return buildRegionNameCmd(out, cap, "allowf", name);
}
int cliRegionDeny(char* out, size_t cap, const char* name) {
  return buildRegionNameCmd(out, cap, "denyf", name);
}
int cliRegionDefault(char* out, size_t cap, bool has_default, const char* name) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!has_default) {
    const int n = snprintf(out, cap, "region default <null>");
    return finishRegionLine(out, cap, n);
  }
  if (!regionNameValid(name)) return 0;
  const int n = snprintf(out, cap, "region default %s", name);
  return finishRegionLine(out, cap, n);
}
int cliRegionPut(char* out, size_t cap, const char* name, const char* parent) {
  return buildRegionPutCmd(out, cap, name, parent);
}
int cliRegionRemove(char* out, size_t cap, const char* name) {
  return buildRegionNameCmd(out, cap, "remove", name);
}
int cliRegionHome(char* out, size_t cap, const char* name) {
  return buildRegionNameCmd(out, cap, "home", name);
}
int cliRegionDenyLine(char* out, size_t cap, const char* name) {
  return buildRegionNameCmd(out, cap, "denyf", name);
}
int cliRegionMoveSecond(char* out, size_t cap, const char* name, bool was_flood_on) {
  if (out != nullptr && cap > 0) out[0] = '\0';
  if (was_flood_on) return 0;   // a move of an allowed region needs no repair line
  return buildRegionNameCmd(out, cap, "denyf", name);
}
int regionLineGuard(char* out, size_t cap, int n) { return finishRegionLine(out, cap, n); }
int cliRegionToggle(char* out, size_t cap, const RegionRow& row) {
  if (out != nullptr && cap > 0) out[0] = '\0';
  if (row.wildcard) return 0;   // NEVER a command: denying '*' would stop every unscoped flood
  return row.floodOn ? cliRegionDeny(out, cap, row.name) : cliRegionAllow(out, cap, row.name);
}

int regionTreeNameCount(const Regions& r) {
  int n = 0;
  for (int i = 0; i < r.treeCount; ++i) {
    if (!r.tree[i].wildcard) ++n;
  }
  return n;
}

bool regionNameExists(const Regions& r, const char* name) {
  return regionTreeFind(r, name) != nullptr;
}

bool regionHasChildren(const Regions& r, const char* name) {
  if (name == nullptr || name[0] == '\0') return false;
  const char* n = name[0] == '#' ? name + 1 : name;
  int         base = -1;
  for (int i = 0; i < r.treeCount; ++i) {
    if (strcmp(r.tree[i].name, n) == 0) {
      base = r.tree[i].depth;
      ++i;
      for (; i < r.treeCount; ++i) {
        if (r.tree[i].depth <= base) return false;   // the subtree ended
        return true;                                  // the very next node is deeper: a child exists
      }
      return false;
    }
  }
  return false;
}

// S529 G2: Remove decides the same way Add and Move do. On a cut tree regionHasChildren() walks tree[0..0),
// so it reports "no children" for a region that has them and sees no home mark: the page must refuse before
// anything is sent. A complete tree with no children is allowed (the repeater still refuses a non-empty one).
RegionRemoveCheck regionRemoveCheck(const Regions& r, const char* name, char* why, size_t cap) {
  if (why != nullptr && cap > 0) why[0] = '\0';
  if (!r.haveTree || r.treeBad) {
    if (why != nullptr && cap > 0) snprintf(why, cap, "Read the regions first: Enter on REGIONS");
    return RegionRemoveCheck::NotRead;
  }
  if (!regionTreeComplete(r)) {
    if (why != nullptr && cap > 0) snprintf(why, cap, "The region list is cut off: Remove is off here");
    return RegionRemoveCheck::Cut;
  }
  if (regionHasChildren(r, name)) {
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "Remove the regions under #%s first", name != nullptr ? name : "");
    return RegionRemoveCheck::Children;
  }
  return RegionRemoveCheck::Ok;
}

RegionAddCheck regionAddCheck(const Regions& r, const char* typed, char* why, size_t cap) {
  if (why != nullptr && cap > 0) why[0] = '\0';
  const char* name = typed != nullptr ? typed : "";
  if (name[0] == '#') ++name;   // the CLI name is what follows the implicit '#'
  if (name[0] == '\0') {
    if (why != nullptr && cap > 0) snprintf(why, cap, "Type a name first");
    return RegionAddCheck::Empty;
  }
  if (name[0] == '$') {
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "Private regions need keys on the repeater; not supported here");
    return RegionAddCheck::Private;
  }
  // S528 round F (F3): the one printable char the tree cannot carry. Upstream prints the home marker as a
  // trailing '^' on the name, so a region we created as "a^b" would come back as "a^b F" and a later tree
  // read would be ambiguous. Refuse it here, before anything goes on the air.
  if (strchr(name, '^') != nullptr) {
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "'^' is not allowed (the repeater's tree uses it to mark the home region)");
    return RegionAddCheck::Caret;
  }
  size_t n = 0;
  for (const char* p = name; *p != '\0'; ++p) {
    ++n;
    if (!regionNameChar(*p)) {
      if (why != nullptr && cap > 0)
        snprintf(why, cap, "Use only letters, digits, '-', '$' or '#' (a space is not allowed)");
      return RegionAddCheck::BadChar;
    }
  }
  if (n > (size_t)kRegionNameMax - 1) {   // "#name" must fit RegionEntry::name[31] (F4)
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "The name must be at most 29 bytes; the sent name adds '#'");
    return RegionAddCheck::TooLong;
  }
  if (!r.haveTree || r.treeBad) {
    if (why != nullptr && cap > 0) snprintf(why, cap, "Read the regions first: Enter on REGIONS");
    return RegionAddCheck::NotRead;
  }
  if (regionNameExists(r, name)) {
    if (why != nullptr && cap > 0) snprintf(why, cap, "#%s already exists: use Move to…", name);
    return RegionAddCheck::Exists;
  }
  if (regionTreeNameCount(r) >= kMaxRegionNames) {
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "The repeater's 32-region table is full");
    return RegionAddCheck::Full;
  }
  if (r.incomplete) {   // Claude S528 review: a hidden name would be MOVED, not added (F2)
    if (why != nullptr && cap > 0)
      snprintf(why, cap, "The region list is cut off (too many regions): Add is off here");
    return RegionAddCheck::Cut;
  }
  return RegionAddCheck::Ok;
}

bool regionTreeComplete(const Regions& r) { return r.haveTree && !r.treeBad && !r.incomplete; }

bool regionParentPickName(const Regions& r, const char* exclude, int pick, const char** name, bool* top) {
  if (name != nullptr) *name = nullptr;
  if (top != nullptr) *top = false;
  if (pick < 0 || !r.haveTree || r.treeBad) return false;
  if (exclude != nullptr && r.incomplete) return false;   // Claude S528 review: no Move on a cut tree (F3)
  if (pick == 0) {
    if (top != nullptr) *top = true;
    return true;
  }
  const char* ex = exclude;
  if (ex != nullptr && ex[0] == '#') ++ex;
  // S528 round F (F1) defence in depth: the parser refuses > kMaxRegionTreeNodes now, but these loops must
  // never read past the fixed array even if a Regions were built some other way.
  const int treeCount = r.treeCount < kMaxRegionTreeNodes ? r.treeCount : kMaxRegionTreeNodes;
  int ex_index = -1;
  if (ex != nullptr && ex[0] != '\0') {
    for (int i = 0; i < treeCount; ++i) {
      if (strcmp(r.tree[i].name, ex) == 0) {
        ex_index = i;
        break;
      }
    }
  }
  int ex_depth = ex_index >= 0 ? r.tree[ex_index].depth : -1;
  int n        = 1;
  for (int i = 1; i < treeCount; ++i) {
    // F3: moving a region under itself or under its own descendant detaches a loop. Skip the whole
    // subtree (the tree is depth-first, so it is contiguous).
    if (ex_index >= 0 && (i == ex_index || (i > ex_index && r.tree[i].depth > ex_depth))) continue;
    if (n == pick) {
      if (name != nullptr) *name = r.tree[i].name;
      return true;
    }
    ++n;
  }
  return false;
}

int regionParentPickCount(const Regions& r, const char* exclude) {
  if (!r.haveTree || r.treeBad) return 0;
  if (exclude != nullptr && r.incomplete) return 0;   // Claude S528 review: no Move on a cut tree (F3)
  int n = 1;   // "* top level"
  const char* ex = exclude;
  if (ex != nullptr && ex[0] == '#') ++ex;
  const int treeCount = r.treeCount < kMaxRegionTreeNodes ? r.treeCount : kMaxRegionTreeNodes;   // F1
  int ex_index = -1;
  if (ex != nullptr && ex[0] != '\0') {
    for (int i = 0; i < treeCount; ++i) {
      if (strcmp(r.tree[i].name, ex) == 0) {
        ex_index = i;
        break;
      }
    }
  }
  const int ex_depth = ex_index >= 0 ? r.tree[ex_index].depth : -1;
  for (int i = 1; i < treeCount; ++i) {
    if (ex_index >= 0 && (i == ex_index || (i > ex_index && r.tree[i].depth > ex_depth))) continue;
    ++n;
  }
  return n;
}

// S528 round F (F5): keep the focus in a window of `visible` rows with the least movement; the window does
// not jump while the focus moves inside it. The page's picker and the host test use the same rule.
int regionListFirst(int first, int focus, int count, int visible) {
  if (count <= 0 || visible <= 0) return 0;
  if (first > count - visible) first = count - visible;
  if (first < 0) first = 0;
  if (focus < 0) focus = 0;
  if (focus >= count) focus = count - 1;
  if (focus < first) first = focus;
  if (focus >= first + visible) first = focus - visible + 1;
  return first;
}

// S529 G5: the picker's focus is CLAMPED, not just the window it draws in. A region read that lands while the
// picker is open shrinks `total`; v117 left the focus past the end, so no ring was drawn, Down did nothing and
// Enter said "No parent chosen". The caller stores this on every key press, on every draw and before Enter
// uses the focus.
int regionFocusClamp(int focus, int total) {
  if (total <= 0) return 0;
  if (focus < 0) return 0;
  if (focus >= total) return total - 1;
  return focus;
}

int regionSelectableCount(const Regions& r) {
  int n = 0;
  for (int i = 0; i < r.count; ++i)
    if (!r.rows[i].wildcard) ++n;
  return n;
}

bool regionSelectableName(const Regions& r, int pick, const char** name) {
  if (name != nullptr) *name = nullptr;
  if (pick < 0) return false;
  int n = 0;
  for (int i = 0; i < r.count; ++i) {
    if (r.rows[i].wildcard) continue;
    if (n == pick) {
      if (name != nullptr) *name = r.rows[i].name;
      return true;
    }
    ++n;
  }
  return false;
}

int cliRegionDefaultPick(char* out, size_t cap, const Regions& r, int pick) {
  const int n = regionSelectableCount(r);
  if (pick == n) return cliRegionDefault(out, cap, false, nullptr);   // "<null> (no default)"
  const char* name = nullptr;
  if (!regionSelectableName(r, pick, &name)) {
    if (out != nullptr && cap > 0) out[0] = '\0';
    return 0;
  }
  return cliRegionDefault(out, cap, true, name);
}

int settingsRowCount(const Settings& s) {
  int n = s.regions.count;
  if (n < 0) n = 0;
  if (n > kMaxRegionRows) n = kMaxRegionRows;
  return (int)SetRow::RegionFirst + n + 2;   // empty slots hidden; Add then Save follow the count
}

int settingsListIndex(const Settings& s, int row) {
  if (row < 0) return -1;
  if (row < (int)SetRow::RegionFirst) return row < kSetRowCount ? row : -1;
  if (row <= (int)SetRow::RegionLast) {
    const int slot = row - (int)SetRow::RegionFirst;
    return slot < s.regions.count ? row : -1;
  }
  if (row == (int)SetRow::AddRegion) return (int)SetRow::RegionFirst + s.regions.count;
  if (row == (int)SetRow::SaveRegions) return (int)SetRow::RegionFirst + s.regions.count + 1;
  return -1;
}

int settingsRowAtIndex(const Settings& s, int index) {
  if (index < 0) return -1;
  int n = s.regions.count;
  if (n < 0) n = 0;
  if (n > kMaxRegionRows) n = kMaxRegionRows;
  if (index < (int)SetRow::RegionFirst) return index < kSetRowCount ? index : -1;
  if (index < (int)SetRow::RegionFirst + n) return index;
  if (index == (int)SetRow::RegionFirst + n) return (int)SetRow::AddRegion;
  if (index == (int)SetRow::RegionFirst + n + 1) return (int)SetRow::SaveRegions;
  return -1;
}

int settingsRowStep(const Settings& s, int row, int dir) {
  if (row < 0) return dir > 0 ? settingsRowAtIndex(s, 0) : -1;   // Up from the stats stays on the stats
  int idx = settingsListIndex(s, row);
  if (idx < 0) {
    if (row >= (int)SetRow::RegionFirst && row <= (int)SetRow::RegionLast) {
      // A region slot that a newer answer no longer fills: step from just before Add/Save.
      idx = (int)SetRow::RegionFirst + s.regions.count;
    } else {
      idx = dir > 0 ? -1 : settingsRowCount(s);                   // a stale/hidden row is normalised
    }
  }
  idx += dir;
  if (idx < 0) return -1;
  if (idx >= settingsRowCount(s)) idx = settingsRowCount(s) - 1;
  return settingsRowAtIndex(s, idx);
}

const char* regionRowLabel(const RegionRow& row, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return "";
  char name[48];
  if (row.wildcard)
    snprintf(name, sizeof(name), "* all other traffic");
  else
    snprintf(name, sizeof(name), "#%s", row.name);
  // Round E choice: TWO spaces per tree level and the word " · home" (a glyph the font may lack is not
  // worth the risk). Depth comes only from the parsed tree; without one every row stays at 0.
  int indent = row.depth * 2;
  if (indent > 24) indent = 24;   // keep the name readable in the 48-byte row label
  snprintf(out, cap, "%*s%s%s", indent, "", name, row.home ? " · home" : "");
  return out;
}

bool setRowIsRegionHeading(int row) { return row == (int)SetRow::RegionsHeading; }
bool setRowIsRegionDefault(int row) { return row == (int)SetRow::RegionDefault; }
bool setRowIsRegionHome(int row) { return row == (int)SetRow::RegionHome; }
bool setRowIsRegionAdd(int row) { return row == (int)SetRow::AddRegion; }
bool setRowIsRegionSave(int row) { return row == (int)SetRow::SaveRegions; }
bool setRowIsRegionSlot(int row) {
  return row >= (int)SetRow::RegionFirst && row <= (int)SetRow::RegionLast;
}

int confirmRegionFloodText(char* out, size_t cap, const char* name, bool turning_off) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!regionNameValid(name)) return 0;
  const int n = turning_off
                    ? snprintf(out, cap,
                               "Stop repeating floods scoped to #%s? Takes effect now, kept after a reboot "
                               "only after Save regions.",
                               name)
                    : snprintf(out, cap,
                               "Repeat floods scoped to #%s again? Takes effect now, kept after a reboot "
                               "only after Save regions.",
                               name);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRegionDefaultText(char* out, size_t cap, bool has_default, const char* name) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  int n = 0;
  if (has_default) {
    if (!regionNameValid(name)) return 0;
    n = snprintf(out, cap, "Make #%s the default scope? The repeater saves this at once.", name);
  } else {
    n = snprintf(out, cap, "Clear the default scope? The repeater saves this at once.");
  }
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRegionAddText(char* out, size_t cap, const char* name, const char* parent) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!regionNameValid(name)) return 0;
  int n;
  if (parent == nullptr || parent[0] == '\0' || strcmp(parent, "*") == 0)
    n = snprintf(out, cap,
                 "Add #%s at top level? New regions start with flood ON (the repeater's rule).", name);
  else
    n = snprintf(out, cap,
                 "Add #%s under #%s? New regions start with flood ON (the repeater's rule).", name, parent);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRegionMoveText(char* out, size_t cap, const char* name, const char* parent, bool was_flood_on) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!regionNameValid(name)) return 0;
  char where[48];
  if (parent == nullptr || parent[0] == '\0' || strcmp(parent, "*") == 0)
    snprintf(where, sizeof(where), "to top level");
  else
    snprintf(where, sizeof(where), "to #%s", parent);   // S529 Filip: "move to", not "under"
  int n;
  if (was_flood_on)
    n = snprintf(out, cap, "Move #%s %s? A move turns flood ON (it already is).", name, where);
  else
    n = snprintf(out, cap,
                 "Move #%s %s? A move turns flood ON, so it is set back off right after (it is off now).",
                 name, where);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRegionRemoveText(char* out, size_t cap, const char* name, bool is_default, bool is_home) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!regionNameValid(name)) return 0;
  // S528 round F (F8): build into the FINAL buffer, so the two effect sentences can never be cut. The old
  // effects[96] held 107 bytes when the region was both default and home and lost "home region." mid-word.
  // Longest possible: "Remove #" + 30 + "?" + both sentences + " Save regions..." = 186 bytes; the caller's
  // buffer is 224.
  const char* def = is_default ? " It is the default scope, so the default becomes <null>." : "";
  const char* home = is_home ? " It is the home region, so there is no home region." : "";
  const int n = snprintf(out, cap, "Remove #%s?%s%s Save regions makes it survive a reboot.", name, def, home);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRegionHomeText(char* out, size_t cap, const char* name, bool was_wildcard_home) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (!regionNameValid(name)) return 0;
  int n;
  if (was_wildcard_home)
    n = snprintf(out, cap, "Make #%s the home region instead of '*'? RAM only until Save regions.", name);
  else
    n = snprintf(out, cap, "Make #%s the home region? RAM only until Save regions.", name);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int degreesText(char* out, size_t cap, int32_t e6) {
  if (out == nullptr || cap == 0) return 0;
  const bool neg = e6 < 0;
  const int64_t v = neg ? -(int64_t)e6 : (int64_t)e6;
  const int64_t hundred_thousandths = (v + 5) / 10;   // e6 -> 1e-5 units, rounded
  const int n = snprintf(out, cap, "%s%lld.%05lld", neg ? "-" : "", (long long)(hundred_thousandths / 100000),
                         (long long)(hundred_thousandths % 100000));
  return n > 0 ? n : 0;
}

// S527 rB: a value as the field shows it: no trailing zeros, no invented precision.
int formatDecimal(char* out, size_t cap, double v) {
  if (out == nullptr || cap == 0) return 0;
  char buf[32];
  snprintf(buf, sizeof(buf), "%.3f", v);
  size_t n = strlen(buf);
  while (n > 0 && buf[n - 1] == '0') buf[--n] = '\0';
  if (n > 0 && buf[n - 1] == '.') buf[--n] = '\0';
  if (strcmp(buf, "-0") == 0) snprintf(buf, sizeof(buf), "0");
  const int w = snprintf(out, cap, "%s", buf);
  return w > 0 ? w : 0;
}

// Parse one reply's numeric body: cliStripPrefix, then strict unsigned or decimal.
bool parseGetUInt(const char* reply, unsigned long max, unsigned long* out) {
  char buf[24];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  unsigned long w = 0, f = 0;
  int           fd = 0;
  if (!parseUnsigned(buf, &w, &f, &fd) || fd != 0 || w > max) return false;
  *out = w;
  return true;
}

bool parseGetDecimal(const char* reply, double min, double max, double* out) {
  char buf[24];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  double v = 0;
  if (!cliParseDecimal(buf, &v) || v < min || v > max) return false;
  *out = v;
  return true;
}

// dutycycle's `get` answers "> 12.5%" (CommonRadioPrefs.cpp:81-86).
bool parseGetPercent(const char* reply, double min, double max, double* out) {
  char buf[24];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  size_t n = strlen(buf);
  while (n > 0 && (buf[n - 1] == '%' || buf[n - 1] == ' ')) buf[--n] = '\0';
  double v = 0;
  if (!cliParseDecimal(buf, &v) || v < min || v > max) return false;
  *out = v;
  return true;
}

// "freq,bw,sf,cr" exactly as CommonRadioPrefs.cpp:32-37 answers it.
bool parseGetRadio(const char* reply, Settings* s) {
  char buf[64];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  char* parts[4] = {nullptr, nullptr, nullptr, nullptr};
  int   n       = 0;
  char* p       = buf;
  parts[n++]    = p;
  while (*p != '\0' && n < 4) {
    if (*p == ',') {
      *p++          = '\0';
      parts[n++]    = p;
    } else {
      ++p;
    }
  }
  if (n != 4 || strchr(parts[3], ',') != nullptr) return false;
  for (int i = 0; i < 4; ++i) {
    char* q = parts[i];
    while (*q == ' ') ++q;
    char* e = q + strlen(q);
    while (e > q && e[-1] == ' ') *--e = '\0';
    parts[i] = q;
  }
  double freq = 0, bw = 0;
  unsigned long sf = 0, cr = 0;
  if (!cliParseDecimal(parts[0], &freq) || freq < 150 || freq > 2500) return false;
  if (!cliParseDecimal(parts[1], &bw) || bw < 7 || bw > 500) return false;
  unsigned long f0 = 0, f1 = 0;
  int           d0 = 0, d1 = 0;
  if (!parseUnsigned(parts[2], &sf, &f0, &d0) || d0 != 0 || sf < 5 || sf > 12) return false;
  if (!parseUnsigned(parts[3], &cr, &f1, &d1) || d1 != 0 || cr < 5 || cr > 8) return false;
  snprintf(s->radioFreq, sizeof(s->radioFreq), "%s", parts[0]);
  snprintf(s->radioBw, sizeof(s->radioBw), "%s", parts[1]);
  s->radioSf = (uint8_t)sf;
  s->radioCr = (uint8_t)cr;
  s->radioOk = true;
  return true;
}

bool settingsRowValue(const Settings& s, int row, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return false;
  out[0] = '\0';
  // S528 v113: the dynamic region slots (empty slots are never shown by the page).
  if (setRowIsRegionSlot(row)) {
    const int slot = row - (int)SetRow::RegionFirst;
    if (slot < 0 || slot >= s.regions.count) return false;
    snprintf(out, cap, "%s", s.regions.rows[slot].floodOn ? "flood on" : "flood off");
    return true;
  }
  switch ((SetRow)row) {
    case SetRow::Name:
      if (!s.nameOk) return false;
      snprintf(out, cap, "%s", s.name);
      return true;
    case SetRow::Owner:
      if (!s.ownerOk) return false;
      snprintf(out, cap, "%s", s.owner);
      return true;
    case SetRow::Position: {
      if (!s.positionOk()) return false;
      char lat[24], lon[24];
      degreesText(lat, sizeof(lat), s.latE6);
      degreesText(lon, sizeof(lon), s.lonE6);
      snprintf(out, cap, "%s, %s", lat, lon);
      return true;
    }
    case SetRow::Repeat:
      if (!s.repeatOk) return false;
      snprintf(out, cap, "%s", s.repeat ? "on" : "off");
      return true;
    case SetRow::PowerSave:
      if (!s.psOk) return false;
      snprintf(out, cap, "%s", s.powerSave ? "on" : "off");
      return true;
    case SetRow::TxPower:
      if (!s.txOk) return false;
      snprintf(out, cap, "%u dBm", (unsigned)s.tx);
      return true;
    // ---- S527 rB
    case SetRow::RadioFreq:
      if (!s.radioOk) return false;
      snprintf(out, cap, "%s MHz", s.radioFreq);
      return true;
    case SetRow::RadioBw:
      if (!s.radioOk) return false;
      snprintf(out, cap, "%s kHz", s.radioBw);
      return true;
    case SetRow::RadioSf:
      if (!s.radioOk) return false;
      snprintf(out, cap, "SF %u", (unsigned)s.radioSf);
      return true;
    case SetRow::RadioCr:
      if (!s.radioOk) return false;
      snprintf(out, cap, "CR 4/%u", (unsigned)s.radioCr);
      return true;
    case SetRow::RxDelay:
      if (!s.rxDelayOk) return false;
      formatDecimal(out, cap, s.rxDelay);
      return true;
    case SetRow::TxDelay:
      if (!s.txDelayOk) return false;
      formatDecimal(out, cap, s.txDelay);
      return true;
    case SetRow::DirectTxDelay:
      if (!s.directTxDelayOk) return false;
      formatDecimal(out, cap, s.directTxDelay);
      return true;
    case SetRow::Af:
      if (!s.afOk) return false;
      formatDecimal(out, cap, s.af);
      return true;
    case SetRow::FloodMax:
      if (!s.floodMaxOk) return false;
      snprintf(out, cap, "%u", (unsigned)s.floodMax);
      return true;
    case SetRow::LoopDetect:
      if (!s.loopDetectOk) return false;
      snprintf(out, cap, "%s", loopDetectText(s.loopDetect));
      return true;
    case SetRow::MultiAcks:
      if (!s.multiAcksOk) return false;
      snprintf(out, cap, "%s", s.multiAcks ? "on" : "off");
      return true;
    case SetRow::AdvertInterval:
      if (!s.advertIntervalOk) return false;
      snprintf(out, cap, "%u min", (unsigned)s.advertIntervalMin);
      return true;
    case SetRow::FloodAdvertInterval:
      if (!s.floodAdvertOk) return false;
      snprintf(out, cap, "%u h", (unsigned)s.floodAdvertHours);
      return true;
    case SetRow::PathHash:
      if (!s.pathHashOk) return false;
      pathHashRowText(out, cap, s.pathHash);
      return true;
    case SetRow::IntThresh:
      if (!s.intThreshOk) return false;
      snprintf(out, cap, "%u", (unsigned)s.intThresh);
      return true;
    case SetRow::AgcReset:
      if (!s.agcResetOk) return false;
      snprintf(out, cap, "%u", (unsigned)s.agcReset);
      return true;
    case SetRow::Cad:
      if (!s.cadOk) return false;
      snprintf(out, cap, "%s", s.cad ? "on" : "off");
      return true;
    case SetRow::RxGain:
      if (!s.rxGainOk) return false;
      snprintf(out, cap, "%s", s.rxGain ? "on" : "off");
      return true;
    case SetRow::Dutycycle:
      if (!s.dutycycleOk) return false;
      formatDecimal(out, cap, s.dutycycle);
      return true;
    case SetRow::AdminPassword:
      // NEVER a password: four bullets until the repeater answers "password now:", then the notice.
      snprintf(out, cap, "%s", s.passwordChanged ? "password changed" : "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");
      return true;
    // ---- S528 v113
    case SetRow::RegionsHeading:
      if (!s.regions.haveAllowed || !s.regions.haveDenied) return false;
      if (s.regions.unsaved) {
        snprintf(out, cap, "Unsaved changes");
      } else if (s.regions.note[0] != '\0') {
        // An unusable answer is shown VERBATIM, even if the reply also looked full: the raw text is the
        // honest note and no row was guessed from it.
        snprintf(out, cap, "%s", s.regions.note);
      } else if (s.regions.incomplete) {
        snprintf(out, cap, "List may be incomplete (the repeater's reply is full)");
      } else if (s.regions.more > 0) {
        snprintf(out, cap, "%d regions · +%d more", s.regions.count + s.regions.more, s.regions.more);
      } else if (s.regions.count == 1) {
        snprintf(out, cap, "1 region");
      } else {
        snprintf(out, cap, "%d regions", s.regions.count);
      }
      return true;
    case SetRow::RegionDefault:
      if (s.regions.defaultBad) {
        snprintf(out, cap, "%s", s.regions.defaultRaw);
        return true;
      }
      if (!s.regions.defaultKnown) return false;
      if (!s.regions.hasDefault)
        snprintf(out, cap, "<null>");
      else
        snprintf(out, cap, "#%s", s.regions.defaultName);
      return true;
    case SetRow::RegionHome:
      // The tree's '^' (F1). No tree yet reads "…"; a tree with no '^' is honestly "none".
      if (!s.regions.haveTree || !s.regions.homeKnown) return false;
      if (!s.regions.hasHome)
        snprintf(out, cap, "none");
      else if (strcmp(s.regions.homeName, "*") == 0)
        snprintf(out, cap, "*");
      else
        snprintf(out, cap, "#%s", s.regions.homeName);
      return true;
    case SetRow::AddRegion:
      snprintf(out, cap, "%s", s.regions.haveTree && !s.regions.treeBad ? "add" : "read first");
      return true;
    case SetRow::SaveRegions:
      snprintf(out, cap, "%s", s.regions.unsaved ? "save now" : "save");
      return true;
    default:
      return false;
  }
}

bool settingsApplyRead(Settings* s, const char* read_cmd, const char* reply) {
  if (s == nullptr || read_cmd == nullptr || reply == nullptr) return false;
  // S528 v113: the region reads have their own small state and rebuild their rows from both raw lists.
  if (regionCmdKind(read_cmd) != RegionCmd::None) return regionApplyAnswer(s, read_cmd, reply);
  if (strcmp(read_cmd, kCliGetName) == 0) {
    char v[kNameMax + 1];
    if (!cliStripPrefix(reply, v, sizeof(v))) return false;
    snprintf(s->name, sizeof(s->name), "%s", v);
    s->nameOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetOwner) == 0) {
    // S556 B-4: CommonCLI.cpp:730-739 answers exactly "> " when owner_info is empty (the default on a
    // fresh repeater, and the state after clearing it), so an empty body is a VALID empty value. The
    // ">" prefix is still required, so an Error/ERR line can never clear the row.
    if (reply[0] != '>') return false;
    const char* p = reply + 1;
    while (*p == ' ') p++;
    snprintf(s->owner, sizeof(s->owner), "%s", p);
    s->ownerOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetLat) == 0 || strcmp(read_cmd, kCliGetLon) == 0) {
    int32_t e6 = 0;
    if (!cliParseCoord(reply, &e6)) return false;
    if (strcmp(read_cmd, kCliGetLat) == 0) {
      if (e6 < -90000000 || e6 > 90000000) return false;
      s->latE6 = e6;
      s->latOk = true;
    } else {
      if (e6 < -180000000 || e6 > 180000000) return false;
      s->lonE6 = e6;
      s->lonOk = true;
    }
    return true;
  }
  if (strcmp(read_cmd, kCliGetRepeat) == 0) {
    bool on = false;
    if (!cliParseOnOff(reply, &on)) return false;
    s->repeat = on;
    s->repeatOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliPowerSavingRead) == 0) {
    bool on = false;
    if (!cliParseOnOff(reply, &on)) return false;
    s->powerSave = on;
    s->psOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetTx) == 0) {
    uint8_t dbm = 0;
    if (!cliParseTx(reply, &dbm)) return false;
    s->tx = dbm;
    s->txOk = true;
    return true;
  }
  // ---- S527 rB ------------------------------------------------------------------------------------------
  if (strcmp(read_cmd, kCliGetRadio) == 0) return parseGetRadio(reply, s);
  if (strcmp(read_cmd, kCliGetRxDelay) == 0) {
    double v = 0;
    if (!parseGetDecimal(reply, kRxDelayMin, kRxDelayMax, &v)) return false;
    s->rxDelay = v;
    s->rxDelayOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetTxDelay) == 0) {
    double v = 0;
    if (!parseGetDecimal(reply, kTxDelayMin, kTxDelayMax, &v)) return false;
    s->txDelay = v;
    s->txDelayOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetDirectTxDelay) == 0) {
    double v = 0;
    if (!parseGetDecimal(reply, kTxDelayMin, kTxDelayMax, &v)) return false;
    s->directTxDelay = v;
    s->directTxDelayOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetAf) == 0) {
    double v = 0;
    if (!parseGetDecimal(reply, kAfMin, kAfMax, &v)) return false;
    s->af = v;
    s->afOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetFloodMax) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kFloodMaxMax, &v)) return false;
    s->floodMax = (uint8_t)v;
    s->floodMaxOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetLoopDetect) == 0) {
    char v[24];
    if (!cliStripPrefix(reply, v, sizeof(v))) return false;
    const int mode = loopDetectFromText(v);
    if (mode < 0) return false;
    s->loopDetect = (uint8_t)mode;
    s->loopDetectOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetMultiAcks) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, 1, &v)) return false;
    s->multiAcks = (uint8_t)v;
    s->multiAcksOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetAdvertInterval) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kAdvertIntervalMax, &v)) return false;
    if (v != 0 && v < kAdvertIntervalMin) return false;
    s->advertIntervalMin = (uint16_t)v;
    s->advertIntervalOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetFloodAdvertInterval) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kFloodAdvertMax, &v)) return false;
    if (v != 0 && v < kFloodAdvertMin) return false;
    s->floodAdvertHours = (uint16_t)v;
    s->floodAdvertOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetPathHash) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kPathHashMax, &v)) return false;
    s->pathHash = (uint8_t)v;
    s->pathHashOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetIntThresh) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kIntThreshMax, &v)) return false;
    s->intThresh = (uint8_t)v;
    s->intThreshOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetAgcReset) == 0) {
    unsigned long v = 0;
    if (!parseGetUInt(reply, kAgcResetMax, &v)) return false;
    s->agcReset = (uint16_t)v;
    s->agcResetOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetCad) == 0) {
    bool on = false;
    if (!cliParseOnOff(reply, &on)) return false;
    s->cad = on;
    s->cadOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetRxGain) == 0) {
    bool on = false;
    if (!cliParseOnOff(reply, &on)) return false;
    s->rxGain = on;
    s->rxGainOk = true;
    return true;
  }
  if (strcmp(read_cmd, kCliGetDutycycle) == 0) {
    double v = 0;
    if (!parseGetPercent(reply, kDutycycleMin, kDutycycleMax, &v)) return false;
    s->dutycycle = v;
    s->dutycycleOk = true;
    return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------- the CLI line builders
int cliName(char* out, size_t cap, const char* name, bool positionShared) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (name == nullptr || name[0] == '\0') return 0;
  const size_t len = strlen(name);
  const size_t max = positionShared ? (size_t)kNameSharedMax : (size_t)kNameMax;
  if (len > max) return 0;
  // The repeater refuses only the seven characters its own isValidName forbids (CommonCLI.cpp:27-33). MeshCore
  // names are UTF-8 (AdvertDataParser::isValidName checks `u < 0x20 || u == 0x7F`, then those seven ASCII
  // bytes), so a 4-byte emoji is a legitimate name character. S529 M4: the cap above is BYTES, exactly as the
  // repeater's `node_name[32]` is; the editor refuses the WHOLE emoji when it would cross that cap, so a half
  // UTF-8 sequence can never reach `set name`.
  for (size_t i = 0; i < len; i++) {
    const unsigned char c = (unsigned char)name[i];
    if (c < 0x20 || c == 0x7F) return 0;
    if (c == '[' || c == ']' || c == '\\' || c == ':' || c == ',' || c == '?' || c == '*') return 0;
  }
  const int n = snprintf(out, cap, "set name %s", name);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliOwner(char* out, size_t cap, const char* owner) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  // S526 v104 (Claude; Filip: a dot was left on Argus because the field could not be emptied): an EMPTY owner is
  // sent as "set owner.info " and clears it (CommonCLI.cpp:577-584: the 11-byte match includes the space, an
  // empty rest leaves owner_info ""). Was refused as "the L2's rule".
  if (owner == nullptr || owner[0] == '\0') {
    const int n = snprintf(out, cap, "set owner.info ");
    return n > 0 && (size_t)n < cap ? n : 0;
  }
  // '|' is how the repeater stores a newline in this field (CommonCLI.cpp:585-594 turns it back into '\n'), so a
  // typed newline is sent as '|' and the round trip is lossless. The value must fit owner_info[120].
  char   value[kOwnerMax + 1];
  size_t o = 0;
  for (const char* p = owner; *p; ++p) {
    if (o >= (size_t)kOwnerMax) return 0;
    value[o++] = (*p == '\n') ? '|' : *p;
  }
  value[o] = '\0';
  const int n = snprintf(out, cap, "set owner.info %s", value);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliLat(char* out, size_t cap, int32_t latE6) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (latE6 < -90000000 || latE6 > 90000000) return 0;
  char deg[24];
  degreesText(deg, sizeof(deg), latE6);
  const int n = snprintf(out, cap, "set lat %s", deg);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliLon(char* out, size_t cap, int32_t lonE6) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (lonE6 < -180000000 || lonE6 > 180000000) return 0;
  char deg[24];
  degreesText(deg, sizeof(deg), lonE6);
  const int n = snprintf(out, cap, "set lon %s", deg);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliPosition(char* out, size_t cap, int32_t latE6, int32_t lonE6) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  char a[40], b[40];
  if (cliLat(a, sizeof(a), latE6) == 0 || cliLon(b, sizeof(b), lonE6) == 0) return 0;
  const int n = snprintf(out, cap, "%s \xC2\xB7 %s", a, b);   // two lines, cliRadioApply's separator
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliRepeat(char* out, size_t cap, bool on) {
  if (out == nullptr || cap == 0) return 0;
  const int n = snprintf(out, cap, "set repeat %s", on ? "on" : "off");
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliPowerSaving(char* out, size_t cap, bool on) {
  if (out == nullptr || cap == 0) return 0;
  // NO "set " prefix: CommonCLI.cpp:439-462 matches "powersaving on"/"powersaving off" in the TOP-LEVEL handler.
  // "set powersaving on" would reach handleSetCmd and be answered "unknown config: powersaving on".
  const int n = snprintf(out, cap, "powersaving %s", on ? "on" : "off");
  return n > 0 && (size_t)n < cap ? n : 0;
}

int cliTx(char* out, size_t cap, unsigned dbm) {
  if (out == nullptr || cap == 0) return 0;
  unsigned v = dbm;
  if (v < (unsigned)kTxMin) v = kTxMin;
  if (v > (unsigned)kTxMax) v = kTxMax;
  const int n = snprintf(out, cap, "set tx %u", v);
  return n > 0 && (size_t)n < cap ? n : 0;
}

// ------------------------------------------------------------------------------- S527 rB: the new CLI lines
bool cliParseDecimal(const char* s, double* out) {
  if (s == nullptr || out == nullptr) return false;
  while (*s == ' ') ++s;
  bool neg = false;
  if (*s == '-' || *s == '+') {
    neg = (*s == '-');
    ++s;
  }
  unsigned long w = 0, f = 0;
  int           digits = 0, fd = 0;
  bool          dot = false;
  while (*s != '\0') {
    if (*s == '.' && !dot) {
      dot = true;
      ++s;
      continue;
    }
    if (*s < '0' || *s > '9') break;
    if (!dot) {
      if (++digits > 9) return false;
      w = w * 10 + (unsigned long)(*s - '0');
    } else {
      if (++fd > 6) return false;
      f = f * 10 + (unsigned long)(*s - '0');
    }
    ++s;
  }
  while (*s == ' ') ++s;
  if (*s != '\0' || (digits == 0 && fd == 0)) return false;
  double scale = 1.0;
  for (int i = 0; i < fd; ++i) scale *= 10.0;
  double v = (double)w + (double)f / scale;
  *out = neg ? -v : v;
  return true;
}

namespace {
// One `set <key> <formatted decimal>` line, range-checked.
int cliDecimalLine(char* out, size_t cap, const char* key, double v, double min, double max) {
  if (out == nullptr || cap == 0 || key == nullptr) return 0;
  out[0] = '\0';
  if (v < min || v > max) return 0;
  char num[32];
  formatDecimal(num, sizeof(num), v);
  const int n = snprintf(out, cap, "set %s %s", key, num);
  return n > 0 && (size_t)n < cap ? n : 0;
}
}  // namespace

int cliAf(char* out, size_t cap, double af) {
  return cliDecimalLine(out, cap, "af", af, kAfMin, kAfMax);
}
int cliDutycycle(char* out, size_t cap, double percent) {
  return cliDecimalLine(out, cap, "dutycycle", percent, kDutycycleMin, kDutycycleMax);
}
int cliRxDelay(char* out, size_t cap, double seconds) {
  return cliDecimalLine(out, cap, "rxdelay", seconds, kRxDelayMin, kRxDelayMax);
}
int cliTxDelay(char* out, size_t cap, double seconds) {
  return cliDecimalLine(out, cap, "txdelay", seconds, kTxDelayMin, kTxDelayMax);
}
int cliDirectTxDelay(char* out, size_t cap, double seconds) {
  return cliDecimalLine(out, cap, "direct.txdelay", seconds, kTxDelayMin, kTxDelayMax);
}
int cliFloodMax(char* out, size_t cap, unsigned max) {
  if (out == nullptr || cap == 0 || max > kFloodMaxMax) return 0;
  const int n = snprintf(out, cap, "set flood.max %u", max);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliLoopDetect(char* out, size_t cap, unsigned mode) {
  if (out == nullptr || cap == 0 || mode > 3) return 0;
  const int n = snprintf(out, cap, "%s", kLoopCmd[mode]);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliMultiAcks(char* out, size_t cap, bool on) {
  if (out == nullptr || cap == 0) return 0;
  const int n = snprintf(out, cap, "set multi.acks %u", on ? 1u : 0u);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliAdvertInterval(char* out, size_t cap, unsigned minutes) {
  if (out == nullptr || cap == 0) return 0;
  if (minutes != 0 && (minutes < kAdvertIntervalMin || minutes > kAdvertIntervalMax)) return 0;
  const int n = snprintf(out, cap, "set advert.interval %u", minutes);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliFloodAdvertInterval(char* out, size_t cap, unsigned hours) {
  if (out == nullptr || cap == 0) return 0;
  if (hours != 0 && (hours < kFloodAdvertMin || hours > kFloodAdvertMax)) return 0;
  const int n = snprintf(out, cap, "set flood.advert.interval %u", hours);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliPathHash(char* out, size_t cap, unsigned mode) {
  if (out == nullptr || cap == 0 || mode > kPathHashMax) return 0;
  const int n = snprintf(out, cap, "set path.hash.mode %u", mode);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliIntThresh(char* out, size_t cap, unsigned value) {
  if (out == nullptr || cap == 0 || value > kIntThreshMax) return 0;
  const int n = snprintf(out, cap, "set int.thresh %u", value);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliAgcReset(char* out, size_t cap, unsigned value) {
  if (out == nullptr || cap == 0 || value > kAgcResetMax) return 0;
  const int n = snprintf(out, cap, "set agc.reset.interval %u", value);
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliCad(char* out, size_t cap, bool on) {
  if (out == nullptr || cap == 0) return 0;
  const int n = snprintf(out, cap, "set cad %s", on ? "on" : "off");
  return n > 0 && (size_t)n < cap ? n : 0;
}
int cliRxGain(char* out, size_t cap, bool on) {
  if (out == nullptr || cap == 0) return 0;
  const int n = snprintf(out, cap, "set radio.rxgain %s", on ? "on" : "off");
  return n > 0 && (size_t)n < cap ? n : 0;
}

int buildSetLine(int row, const char* typed, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (typed == nullptr) return 0;
  switch ((SetRow)row) {
    case SetRow::RxDelay:
    case SetRow::TxDelay:
    case SetRow::DirectTxDelay:
    case SetRow::Af:
    case SetRow::Dutycycle: {
      double v = 0;
      if (!cliParseDecimal(typed, &v)) return 0;
      switch ((SetRow)row) {
        case SetRow::RxDelay: return cliRxDelay(out, cap, v);
        case SetRow::TxDelay: return cliTxDelay(out, cap, v);
        case SetRow::DirectTxDelay: return cliDirectTxDelay(out, cap, v);
        case SetRow::Af: return cliAf(out, cap, v);
        default: return cliDutycycle(out, cap, v);
      }
    }
    case SetRow::FloodMax:
    case SetRow::AdvertInterval:
    case SetRow::FloodAdvertInterval:
    case SetRow::IntThresh:
    case SetRow::AgcReset: {
      unsigned long w = 0, f = 0;
      int           fd = 0;
      if (!parseUnsigned(typed, &w, &f, &fd) || fd != 0) return 0;
      switch ((SetRow)row) {
        case SetRow::FloodMax: return cliFloodMax(out, cap, (unsigned)w);
        case SetRow::AdvertInterval: return cliAdvertInterval(out, cap, (unsigned)w);
        case SetRow::FloodAdvertInterval: return cliFloodAdvertInterval(out, cap, (unsigned)w);
        case SetRow::IntThresh: return cliIntThresh(out, cap, (unsigned)w);
        default: return cliAgcReset(out, cap, (unsigned)w);
      }
    }
    default: return 0;
  }
}

const char* loopDetectText(unsigned mode) { return mode <= 3 ? kLoopText[mode] : ""; }

int loopDetectFromText(const char* text) {
  if (text == nullptr) return -1;
  for (int i = 0; i < 4; ++i)
    if (strcmp(text, kLoopText[i]) == 0) return i;
  return -1;
}

int pathHashBytes(unsigned mode) { return mode <= 2 ? (int)mode + 1 : 0; }

int pathHashRowText(char* out, size_t cap, unsigned mode) {
  if (out == nullptr || cap == 0) return 0;
  const int bytes = pathHashBytes(mode);
  if (bytes == 0) return 0;
  const int n = snprintf(out, cap, "%u (%d byte%s)", mode, bytes, bytes == 1 ? "" : "s");
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmPathHashText(char* out, size_t cap, unsigned mode) {
  if (out == nullptr || cap == 0) return 0;
  const int bytes = pathHashBytes(mode);
  if (bytes == 0) return 0;
  // The second sentence is the project's own warning (pocket-mesh.md:1265, :1270): <=1.13 repeaters drop
  // multi-byte paths. The user's example says "before 1.14"; that is the same boundary in MeshCore terms.
  const int n = snprintf(out, cap,
                         "Change path hash mode to %d byte%s? Older repeaters (before 1.14) cannot route "
                         "2- and 3-byte paths.",
                         bytes, bytes == 1 ? "" : "s");
  return n > 0 && (size_t)n < cap ? n : 0;
}

// -------------------------------------------------------------------------------------- the answer parsers
bool cliStripPrefix(const char* reply, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return false;
  out[0] = '\0';
  // Every `get` reply CommonCLI writes is "> <value>" (CommonCLI.cpp:701-..., CommonRadioPrefs.cpp:137-139).
  if (reply == nullptr || reply[0] != '>') return false;
  const char* p = reply + 1;
  while (*p == ' ') p++;
  if (*p == '\0') return false;
  snprintf(out, cap, "%s", p);
  return true;
}

bool cliParseOnOff(const char* reply, bool* out) {
  if (reply == nullptr || out == nullptr) return false;
  const char* p = reply;
  if (*p == '>') {
    p++;
    while (*p == ' ') p++;
  }
  if (p[0] == 'o' && p[1] == 'n' && (p[2] == '\0' || p[2] == ' ' || p[2] == '-')) {
    *out = true;
    return true;
  }
  if (p[0] == 'o' && p[1] == 'f' && p[2] == 'f' && (p[3] == '\0' || p[3] == ' ' || p[3] == '-')) {
    *out = false;
    return true;
  }
  return false;
}

bool cliParseTx(const char* reply, uint8_t* out) {
  if (reply == nullptr || out == nullptr) return false;
  char buf[16];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  unsigned long w = 0, f = 0;
  int           fd = 0;
  if (!parseUnsigned(buf, &w, &f, &fd)) return false;
  if (fd != 0 || w > 255) return false;
  *out = (uint8_t)w;
  return true;
}

bool cliParseCoord(const char* reply, int32_t* e6) {
  if (reply == nullptr || e6 == nullptr) return false;
  char buf[24];
  if (!cliStripPrefix(reply, buf, sizeof(buf))) return false;
  bool        neg = false;
  const char* p = buf;
  if (*p == '-') {
    neg = true;
    p++;
  } else if (*p == '+') {
    p++;
  }
  unsigned long w = 0, f = 0;
  int           fd = 0;
  if (!parseUnsigned(p, &w, &f, &fd)) return false;
  if (w > 180) return false;
  // Scale to micro-degrees. StrHelper::ftoa prints up to 7 decimals with trailing zeros trimmed, so "46.25" and
  // "46.2500000" are both legal answers.
  int64_t v = (int64_t)w * 1000000;
  if (fd <= 6) {
    int64_t scale = 1;
    for (int i = fd; i < 6; i++) scale *= 10;
    v += (int64_t)f * scale;
  } else {
    int64_t div = 1;
    for (int i = 6; i < fd; i++) div *= 10;
    v += (int64_t)((f + (unsigned long)div / 2) / (unsigned long)div);   // round the 7th digit away
  }
  if (v > 180000000) return false;
  *e6 = (int32_t)(neg ? -v : v);
  return true;
}

bool cliParseTypedPosition(const char* typed, int32_t* latE6, int32_t* lonE6) {
  if (typed == nullptr || latE6 == nullptr || lonE6 == nullptr) return false;
  const char* comma = strchr(typed, ',');
  if (comma == nullptr) return false;
  char   lat[24], lon[24];
  const size_t la = (size_t)(comma - typed);
  if (la >= sizeof(lat)) return false;
  memcpy(lat, typed, la);
  lat[la] = '\0';
  const char* p = comma + 1;
  while (*p == ' ') p++;
  snprintf(lon, sizeof(lon), "%s", p);
  // Trim the spaces a finger or a paste can leave on either side.
  for (size_t i = strlen(lat); i > 0 && lat[i - 1] == ' '; i--) lat[i - 1] = '\0';
  for (size_t i = strlen(lon); i > 0 && lon[i - 1] == ' '; i--) lon[i - 1] = '\0';
  if (lat[0] == '\0' || lon[0] == '\0') return false;
  int32_t a = 0, b = 0;
  char    wrappedLat[32], wrappedLon[32];
  snprintf(wrappedLat, sizeof(wrappedLat), "> %s", lat);
  snprintf(wrappedLon, sizeof(wrappedLon), "> %s", lon);
  if (!cliParseCoord(wrappedLat, &a) || !cliParseCoord(wrappedLon, &b)) return false;
  if (a < -90000000 || a > 90000000) return false;
  if (b < -180000000 || b > 180000000) return false;
  *latE6 = a;
  *lonE6 = b;
  return true;
}

CliAnswer cliAnswerKind(const char* text) {
  if (text == nullptr) return CliAnswer::Unknown;
  if (text[0] == 'O' && text[1] == 'K') return CliAnswer::Ok;                    // "OK", "OK - ...", "OK, reboot..."
  if (text[0] == 'o' && text[1] == 'k' && (text[2] == '\0' || text[2] == ' ')) return CliAnswer::Ok;
  if (strncmp(text, "Error", 5) == 0) return CliAnswer::Error;                  // "Error, bad chars"
  if (strncmp(text, "ERR:", 4) == 0) return CliAnswer::Error;                   // "ERR: clock cannot go backwards"
  if (strncmp(text, "??:", 3) == 0) return CliAnswer::Unknown;                  // an unknown config
  return CliAnswer::Unknown;
}

bool cliClockAlreadySet(const char* line, const char* reply) {
  // The EXACT line and the EXACT answer, nothing looser: "clock sync" already done is a note; the same text on
  // any other line is still an error, which is what the shell's `bad` flag keeps saying.
  return line != nullptr && reply != nullptr && strcmp(line, kCliClockSync) == 0 &&
         strcmp(reply, "ERR: clock cannot go backwards") == 0;
}

// ---------------------------------------------------------------------------------- the confirm sheet's words
int confirmWriteText(char* out, size_t cap, const char* line, const char* current) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (line == nullptr || line[0] == '\0') return 0;
  // S516 (EST-473): "The repeater says nothing now" was wrong in BOTH cases it was produced. An ACTION row
  // (advert.zerohop / advert / clock sync) has no value to compare against at all, and a SETTING row that has not
  // been read yet has an UNKNOWN value — neither is "nothing", and the second one reads like an answer. The line
  // is the whole question then; a value clause is only added when there is a value.
  if (current == nullptr || current[0] == '\0') {
    const int n = snprintf(out, cap, "Send \"%s\"?", line);
    return n > 0 && (size_t)n < cap ? n : 0;
  }
  const int n = snprintf(out, cap, "Send \"%s\"? The repeater says %s now.", line, current);
  return n > 0 && (size_t)n < cap ? n : 0;
}

int confirmRebootText(char* out, size_t cap, const char* name) {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (name == nullptr || name[0] == '\0') name = "the repeater";
  const int n = snprintf(out, cap, "Reboot %s? It is off the mesh for ~10 s.", name);
  return n > 0 && (size_t)n < cap ? n : 0;
}

// ------------------------------------------------------------------------ one line on the air at a time
void CliPending::begin(const char* l, uint8_t r, bool read, uint32_t nowMs, uint32_t deadline) {
  used = true;
  isRead = read;
  row = r;
  snprintf(line, sizeof(line), "%s", (l != nullptr) ? l : "");
  sentMs = nowMs;
  deadlineMs = nowMs + deadline;
  late = false;
}

// S516 (EST-474): the whole rule in one place, so the shell only asks "what happened" and the host test can drive
// every instant exactly. The late window is the SAME length as the line's own estimate and is measured from the
// original deadline, so a late main-loop pass shortens nothing - it can only make the window close on the first
// pass after it.
CliEvent CliPending::tick(uint32_t nowMs) {
  if (!used) return CliEvent::Idle;
  if (!late) {
    if ((int32_t)(nowMs - deadlineMs) < 0) return CliEvent::Waiting;
    // Its deadline passed but it is NOT released: an answer may still be on its way. Keeping `used` true is what
    // holds the next line; keeping line/row/isRead is what makes a late answer land on the row that asked.
    const uint32_t estMs = deadlineMs - sentMs;
    late = true;
    sentMs = deadlineMs;
    deadlineMs = deadlineMs + estMs;
    return CliEvent::TimedOut;
  }
  if ((int32_t)(nowMs - deadlineMs) < 0) return CliEvent::Waiting;
  // One window per line, and it is over: the line becomes a plain "no answer" and the slot is free again, so the
  // line that was held behind it can go out on this same pass.
  clear();
  return CliEvent::Closed;
}

// S529 round J: the status request's wait, the same one-more-deadline rule as CliPending above. The deadline and
// the late end are recorded once, from `nowMs`, so a late main-loop pass can only make the window close on the
// first pass after it — never shorten it.
void StatusPending::begin(uint32_t nowMs, uint32_t deadlineMs_, uint32_t lateMs) {
  used = true;
  sentMs = nowMs;
  deadlineMs = nowMs + deadlineMs_;
  lateEndMs = deadlineMs + lateMs;
}

StatusWait StatusPending::phase(uint32_t nowMs) const {
  if (!used) return StatusWait::Idle;
  if ((int32_t)(nowMs - deadlineMs) < 0) return StatusWait::Pending;
  if ((int32_t)(nowMs - lateEndMs) < 0) return StatusWait::Late;
  return StatusWait::Closed;
}

StatusWait StatusPending::tick(uint32_t nowMs) {
  const StatusWait now = phase(nowMs);
  if (now == StatusWait::Closed) {
    // One window per request, and it is over: the page may now say "No status yet" (or keep the status that did
    // arrive), and a later answer is no longer this request's.
    clear();
    return StatusWait::Closed;
  }
  return now;
}

}  // namespace rptr
}  // namespace om
