// SPDX-License-Identifier: MIT
// RPTR part 1's device glue: see rptr_link.h. Every frame is handed to the radio task; nothing here transmits.
#include "rptr_link.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <string.h>

#include "mc_identity.h"
#include "mc_link.h"
#include "rptr_wire.h"
#include "rptr_ping.h"     // S556: the one repeater Ping engine and its parsers
#include "node_ops.h"      // S556: ops::buildTraceFrame for the Ping's TRACE step (reused, not copied)
#include "radio_settings.h"// S556: the configured path-hash size for a direct neighbour's trace
#include "dm_send.h"       // S514 (Claude): dmOpenPath, for a reply that comes back as a PATH
#include "time_source.h"   // S514 (Claude): the request timestamp is epoch seconds, as upstream
#include <esp_random.h>

namespace om {
namespace rptrlink {
namespace {

// The L2 takes upstream's airtime estimate. This path has no packet-size model, so it uses the L2's own STATUS
// FLOOR as the estimate: a login waits 8 + 2.5 s, a status request 8 s. Slower than a perfect estimate, never
// shorter than an answer that is on its way (EST-364's lesson on the L2).
constexpr uint32_t kEstimateMs = 8000;
// S529 P (the user's decision, 2026-11-30): the record is keyed by the repeater's FULL 32-byte public key.
// The S528 "name, else the 3-byte hex prefix" rule is gone: one string namespace let an advert whose NAME was
// another repeater's hex reach its stored password, and two keys sharing their first 3 bytes collided.
//
// NVS namespace "mcrp":
//   rem   u8   Remember passwords (default On)
//   k0..k3     RPT2 blob: {magic 4, key 32, name 32 (DISPLAY ONLY), password 16} = 84 B
//   e0..e3     legacy RPT1 blob: {magic 4, name 32, password 16} = 52 B, written by v117 ONLY. This build has
//              no second writer of e*: it never writes or rewrites them. Each holds the password AS IT WAS
//              BEFORE v118, i.e. the rollback copy a v117 flash would find. A password changed or saved in
//              v118 is NOT in it (a change leaves the OLD password here; a fresh v118 save has no blob at
//              all). Only an explicit forget (r) erases the one legacy blob the forgotten record came from;
//              forget-all erases all.
//   lcv   u8   bitmask of the legacy slots already converted (never convert one twice)
//   lmap  blob 4 B: for each keyed slot, the legacy slot it was converted from (0xFF = not from a legacy one)
constexpr int kRemembered = rptr::kRememberedSlots;

struct LegacyRecord {                 // RPT1, read-only for us
    uint32_t magic;
    char     name[rptr::kNameMax + 1];
    char     password[rptr::kPasswordMax + 1];
};

SemaphoreHandle_t s_lock = nullptr;
rptr::FoundList   s_found;
rptr::LoginMachine s_login;
rptr::Status      s_status;
uint32_t          s_statusSerial = 0;
// S529 round J: the request's whole wait (pending -> late -> closed), shared with the host test. `used` is how
// the page knows a request is still out; the automatic lines below only wait for the PENDING part (the old
// v121 deadline), never for the late window's end, so a slow Argus answer does not hold the clock sync all day.
rptr::StatusPending s_statusWait;
// S526 v104 (Claude): the automatic lines (clock sync, the read ladder) wait until this login's status request has
// gone out AND answered or timed out. Glass/console 2026-11-29: the first `clock sync` after BOTH logins to Argus got
// no answer, because it and the status request went on the air back to back (15:31:08, 15:44:42) and the line's
// answer was lost while we were still transmitting the second frame; a hand-sent `clock sync` later answered at once.
bool              s_statusAsked = false;
// S526 v104: this session's login password, RAM only, never logged, cleared at logout. Needed for one thing: a
// repeater whose CLI over the air wants `password <old> <new>` (the rc-collector fork, CommonCLI.cpp:331-347).
char              s_sessionPassword[rptr::kPasswordMax + 1] = "";
bool              s_pwTwoArg = false;   // the password line in flight is the <old> <new> form
// S526 rG (1a/1c): the number of type-2 contacts seen by the last merge (the header's total) and the last
// summary's N, so "rptr: list full: N ..." is printed ONLY when N changes, not on every 2 s pass.
int               s_contactRepeaters = 0;
int               s_missingLogged = -1;

// S556: the ONE repeater Ping engine (both entry points share it). Deliberately separate from the session
// above: it never writes s_haveTarget/s_targetKey/s_targetSecret/s_login/s_status. One Ping at a time.
struct PingDevice {
    rptr::PingMachine machine;
    uint8_t           key[meshcore::kPubKeyBytes] = {};
    uint8_t           secret[meshcore::kSecretBytes] = {};
    /// S556 F5: the password used by this Ping's login (saved RPT2 or typed), never logged; wiped as soon as
    /// the login step ends (clearPingPasswordIfLoginOverLocked()).
    char              password[rptr::kPasswordMax + 1] = "";
    bool              havePassword = false;
    rptr::PingPasswordSource passwordSource = rptr::PingPasswordSource::Blank;
    bool              haveKey = false;   // S556 F5: a Ping target exists, so the sheet can Ping again with a password
    bool              finishLogged = false;
    bool              cancelLogged = false;
    bool              lateLogged   = false;
    bool              waitingSessionLogin = false;   // S556 B-9: logged once while the Manage login holds the key
    bool              waitingEarlierLogin = false;   // S556 F7-1: logged once while the restarted Ping's login holds
};
PingDevice s_ping;
uint32_t  s_pingSerial = 0;
// S556 B-I3: our own 4-per-180-s anonymous request budget, per repeater key (sliding window).
rptr::AnonBudget s_anonBudget;

// EST-470: part 2a's settings. ONE CLI line in flight, one read ladder, one last answer for the glass.
rptr::Settings    s_settings;
uint32_t          s_settingsSerial = 0;
rptr::CliPending  s_cli;
int               s_readStep = 0;          // next line of the read ladder
int               s_readStop = 0;          // where this pass stops (the whole ladder, or one row after a change)
// S529 round K: the ONE row Enter asked for while it was unread. Waiting is the only state the page polls; an
// answer that fills the row makes Answered (the shell replays Enter once), and a close with no answer makes
// NoAnswer (the shell says so and does NOT retry). The next settingsReadRow/login/logout replaces it.
SettingsRowReadState s_rowReadState = SettingsRowReadState::Idle;
int                       s_rowReadRow = -1;
// S529 round L: the login's own read pass. Only these first kSetReadLoginCount lines retry once when their
// deadline and late window close with no answer; every manual pass clears the flag FIRST, so nothing outside a
// login ever retries. `s_readRetried[i]` is that one second try for line i.
bool s_loginReads = false;
bool s_readRetried[rptr::kSetReadCount] = {};
// S529 round L: the status request has the same one-retry-at-login rule. A manual `r`/`a` status request clears
// s_statusLogin so its miss is final.
bool s_statusLogin = false;
bool s_statusRetried = false;
// S528 v113/v116: the REGIONS section's own FOUR-line ladder (allowed, denied, default, tree), kept out of
// the login ladder so a login still reads its six lines. A flood switch re-reads just the two lists; a default
// change just the default; put/remove/home re-read all four (nesting/home changed).
int               s_regionStep = 0;
int               s_regionStop = 0;
// A move may be followed by the automatic `region denyf` (round E item 4). When that second line answers,
// the flood branch below must read the TREE too, because the move re-parented the region.
bool              s_regionRereadAll = false;
bool              s_clock_sync = false;     // EST-470: send `clock sync` once after a login, as OM does
char              s_second[64] = "";        // the second half of a change (`set lon`), sent only after an OK
char              s_answer[96] = "";        // the repeater's last words, or "no answer"
bool              s_answerBad = false;
uint32_t          s_answerSerial = 0;

char     s_target[rptr::kNameMax + 1] = "";
uint8_t  s_targetKey[rptr::kPubKeyBytes] = {};
uint8_t  s_targetSecret[meshcore::kSecretBytes] = {};
uint8_t  s_targetPath[meshcore::kMaxPath] = {};
uint8_t  s_targetPathLen = 0xFF;
bool     s_haveTarget = false;
char     s_pendingPassword[rptr::kPasswordMax + 1] = "";

rptr::RememberedRecord s_mem[kRemembered];
LegacyRecord s_legacy[kRemembered];
bool         s_legacyValid[kRemembered] = {};
uint8_t      s_map[kRemembered] = {0xFF, 0xFF, 0xFF, 0xFF};   // keyed slot -> legacy slot
uint8_t      s_converted = 0;   // lcv: bit L = legacy slot L converted
bool       s_remember = true;
nvs_handle_t s_nvs = 0;
bool         s_nvsOk = false;

// S529 H7: the forget mutators below run on the UI task, while rememberPassword runs on the radio task under
// rptrlink::lock() (handleReply and onCliAnswer both take it around their calls). The two forget call sites,
// main.cpp's ConfirmApplied handler and its ForgetRptr handler, hold no rptrlink lock, so this non-recursive
// mutex is safe to take here and the whole table has one lock. RAII so every early return releases it.
struct LinkLock {
    LinkLock() { lock(); }
    ~LinkLock() { unlock(); }
};

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

// S556 B-11: the app's Path hash setting (1..3 bytes), clamped like pingStart does. Every flooded
// RPTR/Ping frame uses it instead of the old hardcoded 2-byte path (0x40).
uint8_t appPathHashBytes() {
    uint8_t ph = om::radiosettings::pathHash();
    if (ph < 1) ph = 1;
    if (ph > 3) ph = 3;
    return ph;
}

// S514 (Claude): upstream puts getCurrentTimeUnique() (epoch SECONDS, strictly increasing) in the first four bytes
// of a login (BaseChatMesh.cpp:608) and of a request (:694), and the repeater refuses anything not newer than the
// last value it stored for this client (reference/meshcore-repeater-v1.18.0/MyMesh.cpp:114 login, :676 request).
// v53 sent milliseconds-since-boot for the login and a RANDOM number for the status request, so a request was
// refused about half the time and every login after a reboot looked like a replay.
uint32_t uniqueTimestamp() {
    static uint32_t last = 0;
    uint32_t        t    = (uint32_t)om::time_source::epochNow();
    if (t <= last) t = last + 1;
    last = t;
    return t;
}

void lockInit() {
    if (s_lock == nullptr) s_lock = xSemaphoreCreateMutex();
}

// THE lookup: an exact 32-byte key match, nothing else. A row with no full key cannot match (it cannot log in
// either: loginStartByKey refuses a keyLen < 32 row).
int findRememberedKey(const uint8_t key[rptr::kPubKeyBytes]) {
    if (key == nullptr) return -1;
    for (int i = 0; i < kRemembered; ++i) {
        if (s_mem[i].magic == rptr::kRememberedMagicRpt2 &&
            memcmp(s_mem[i].key, key, rptr::kPubKeyBytes) == 0)
            return i;
    }
    return -1;
}

// Stage lcv/lmap WITHOUT committing. forget uses this so its key erases and the matching meta update reach
// NVS in ONE commit (S529 H5); the ordinary callers commit at once through saveMeta().
void writeMetaNoCommit(uint8_t converted, const uint8_t map[kRemembered]) {
    if (!s_nvsOk) return;
    nvs_set_u8(s_nvs, "lcv", converted);
    nvs_set_blob(s_nvs, "lmap", map, sizeof(uint8_t) * kRemembered);
}

void saveMeta() {
    if (!s_nvsOk) return;
    writeMetaNoCommit(s_converted, s_map);
    nvs_commit(s_nvs);
}

void loadRemembered() {
    for (int i = 0; i < kRemembered; ++i) {
        s_mem[i]     = rptr::RememberedRecord();
        s_legacy[i]  = LegacyRecord();
        s_legacyValid[i] = false;
        s_map[i]     = 0xFF;
    }
    s_converted = 0;
    s_remember  = true;
    s_nvsOk     = nvs_open("mcrp", NVS_READWRITE, &s_nvs) == ESP_OK;
    if (!s_nvsOk) return;
    uint8_t rem = 1;   // the L2's default: On
    if (nvs_get_u8(s_nvs, "rem", &rem) == ESP_OK) s_remember = (rem != 0);
    if (nvs_get_u8(s_nvs, "lcv", &s_converted) != ESP_OK) s_converted = 0;
    s_converted &= 0x0F;
    {
        uint8_t map[kRemembered];
        size_t  len = sizeof(map);
        if (nvs_get_blob(s_nvs, "lmap", map, &len) == ESP_OK && len == sizeof(map)) memcpy(s_map, map, sizeof(map));
        for (int i = 0; i < kRemembered; ++i)
            if (s_map[i] >= kRemembered) s_map[i] = 0xFF;
    }
    for (int i = 0; i < kRemembered; ++i) {
        // RPT2 first: the keyed record is the live one.
        char key[4] = {'k', (char)('0' + i), 0, 0};
        rptr::RememberedRecord r;
        size_t len = sizeof(r);
        if (nvs_get_blob(s_nvs, key, &r, &len) == ESP_OK && len == sizeof(r) &&
            r.magic == rptr::kRememberedMagicRpt2) {
            r.name[rptr::kNameMax]         = '\0';
            r.password[rptr::kPasswordMax] = '\0';
            s_mem[i] = r;
        }
        // The legacy blob is only READ (conversion/forget): this build has NO second writer of e*. It holds
        // the PRE-v118 password, not a copy of the live keyed one (see the namespace comment).
        char lkey[4] = {'e', (char)('0' + i), 0, 0};
        LegacyRecord l;
        len = sizeof(l);
        if (nvs_get_blob(s_nvs, lkey, &l, &len) == ESP_OK && len == sizeof(l) &&
            l.magic == rptr::kRememberedMagicRpt1) {
            l.name[rptr::kNameMax]         = '\0';
            l.password[rptr::kPasswordMax] = '\0';
            s_legacy[i]      = l;
            s_legacyValid[i] = true;
        }
    }
}

void saveRemembered(int i) {
    if (!s_nvsOk) return;
    char key[4] = {'k', (char)('0' + i), 0, 0};
    s_mem[i].magic = rptr::kRememberedMagicRpt2;
    nvs_set_blob(s_nvs, key, &s_mem[i], sizeof(rptr::RememberedRecord));
    nvs_commit(s_nvs);
}

// Write (or update) the record for THIS key. The name is kept for display only; the key is what finds it.
void rememberPassword(const uint8_t key[rptr::kPubKeyBytes], const char* name, const char* password) {
    if (!s_remember || key == nullptr || password == nullptr || password[0] == '\0') return;
    int        slot  = findRememberedKey(key);
    const bool fresh = slot < 0;   // no keyed record for this repeater yet
    if (fresh) {
        slot = 0;
        for (int i = 0; i < kRemembered; ++i) {
            if (s_mem[i].magic != rptr::kRememberedMagicRpt2) {
                slot = i;
                break;
            }
        }
    }
    // A FRESH save is not tied to a legacy blob; updating a converted record keeps its lmap entry, so a
    // later forget still erases exactly the legacy blob that record came from.
    // S529 H3: if this fresh save REUSES a slot whose previous record came from legacy slot L, release L in
    // lcv as well. eL is then a normal unlinked blob and the next boot retries it, instead of keeping the dead
    // "valid blob, marked converted, unmapped" state. 0xFF (no source) leaves the mask unchanged.
    // S529 H5: that meta (lmap cleared / lcv released) is committed BEFORE the new k record. A power cut
    // between them leaves the old k with no stale mapping, never the new k pointing at the old blob.
    const uint8_t released = fresh ? s_map[slot] : 0xFF;
    if (fresh) {
        s_converted = rptr::rptrLegacyMetaOnOverwrite(s_converted, released);
        s_map[slot] = 0xFF;
    }
    s_mem[slot] = rptr::RememberedRecord();
    memcpy(s_mem[slot].key, key, rptr::kPubKeyBytes);
    if (name != nullptr) snprintf(s_mem[slot].name, sizeof(s_mem[slot].name), "%s", name);
    snprintf(s_mem[slot].password, sizeof(s_mem[slot].password), "%s", password);
    if (fresh) saveMeta();
    saveRemembered(slot);
    ESP_LOGI("rptr", "password remembered for this repeater (never printed)");
}

// S529 P3: the ONE-TIME conversion of the legacy RPT1 records. Runs at boot, AFTER the contact table has been
// loaded: main.cpp calls mc::nodeStorageBegin() (mc_link.cpp: radio.bin, the NVS fallback and the SD archive
// into mc::contacts()) BEFORE core.start("om-lite"), whose omStart() calls mc::begin() and then
// rptrlink::begin(); begin() is this file's only call to convertLegacyLogins(). So every full key is known and
// no advert can arrive yet (the radio task is created after this). A legacy record links only when EXACTLY ONE
// type-2 contact matches (see rptrLegacyLink). Nothing is erased: a record that does not link stays in NVS
// and is tried again at the next boot. The contact copies are a temporary PSRAM array (never static RAM: the
// table holds up to 2000 rows); if it cannot be allocated nothing is converted this boot and the next boot
// tries again.
void convertLegacyLogins() {
    int keyed = 0;
    for (int i = 0; i < kRemembered; ++i)
        if (s_mem[i].magic == rptr::kRememberedMagicRpt2) ++keyed;
    size_t reps = 0;
    {
        mc::StoreLock l;
        mc::ContactStore& store = mc::contacts();
        if (store.c != nullptr)
            for (size_t i = 0; i < store.count; ++i)
                if (store.c[i].type == (uint8_t)mc::NodeType::Repeater) ++reps;
    }
    rptr::RememberedContact* cs = nullptr;
    if (reps > 0) {
        const size_t bytes = reps * sizeof(rptr::RememberedContact);
        cs = (rptr::RememberedContact*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (cs == nullptr) cs = (rptr::RememberedContact*)heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    int cn = 0;
    if (cs != nullptr) {
        mc::StoreLock l;
        mc::ContactStore& store = mc::contacts();
        for (size_t i = 0; i < store.count && cn < (int)reps; ++i) {
            if (store.c[i].type != (uint8_t)mc::NodeType::Repeater) continue;   // ADV_TYPE_REPEATER only
            cs[cn].keyKnown = true;                    // every contact row carries its full 32-byte key
            memcpy(cs[cn].key, store.c[i].pub, rptr::kPubKeyBytes);
            snprintf(cs[cn].name, sizeof(cs[cn].name), "%s", store.c[i].name);
            ++cn;
        }
    }
    int  linked  = 0;
    bool changed = false;
    for (int L = 0; L < kRemembered; ++L) {
        if (!s_legacyValid[L]) continue;
        // Already-linked slots are NEVER re-checked: this build has no un-link operation, and the two records
        // the device already linked stay linked. Every slot WITHOUT its lcv bit is retried here at every boot
        // under the current rptrLegacyLink rule; that is how an unlinked record gets its next chance.
        if ((s_converted & (uint8_t)(1u << L)) != 0) continue;   // converted once, never again
        uint8_t key[rptr::kPubKeyBytes];
        // A name-only match can still be a DIFFERENT contact that later took the old owner's name. An RPT1
        // record carries nothing else to tell them apart, and v117's name lookup had the same exposure by name,
        // so the conversion accepts it (the hex rule and the refusal veto close the cases it CAN decide).
        if (rptr::rptrLegacyLink(s_legacy[L].name, cs, cn, key) != 1) continue;
        bool occupied[rptr::kRememberedSlots];
        for (int i = 0; i < kRemembered; ++i)
            occupied[i] = (s_mem[i].magic == rptr::kRememberedMagicRpt2);
        const int plan = rptr::rptrLegacySlotPlan(s_converted, L, findRememberedKey(key) >= 0, occupied);
        if (plan == -2) continue;   // this slot's lcv bit is already set
        if (plan == -3) {
            // A keyed record for this repeater already exists (a login saved after a boot that could not
            // convert). Do not write a duplicate; just remember that this legacy slot is accounted for. The
            // RPT1 blob stays as the rollback copy.
            // S529 Claude review: map that keyed record to this legacy slot (when it has no source yet), so a
            // later `r` forget erases this old copy of the same repeater's password too, not only the new one.
            const int existing = findRememberedKey(key);
            if (existing >= 0 && s_map[existing] == 0xFF) s_map[existing] = (uint8_t)L;
            s_converted |= (uint8_t)(1u << L);
            changed = true;
            ++linked;
            continue;
        }
        if (plan < 0) continue;     // all four keyed slots are full: never overwrite a keyed record
        const int slot = plan;
        s_mem[slot] = rptr::RememberedRecord();
        s_mem[slot].magic = rptr::kRememberedMagicRpt2;
        memcpy(s_mem[slot].key, key, rptr::kPubKeyBytes);
        snprintf(s_mem[slot].name, sizeof(s_mem[slot].name), "%s", s_legacy[L].name);
        snprintf(s_mem[slot].password, sizeof(s_mem[slot].password), "%s", s_legacy[L].password);
        saveRemembered(slot);
        s_map[slot] = (uint8_t)L;
        s_converted |= (uint8_t)(1u << L);
        changed = true;
        ++linked;
        ++keyed;
    }
    int unlinked = 0;
    for (int L = 0; L < kRemembered; ++L) {
        if (!s_legacyValid[L]) continue;
        if ((s_converted & (uint8_t)(1u << L)) != 0) continue;
        ++unlinked;
    }
    if (changed) saveMeta();
    if (cs != nullptr) heap_caps_free(cs);
    // COUNTS ONLY: no name and no password ever reaches a log.
    ESP_LOGI("rptr", "saved logins: %d keyed, %d legacy linked now, %d legacy unlinked", keyed, linked, unlinked);
}

// EST-470: one CLI line on the air, under the lock that already protects the target and the pending slot.
bool sendCliLocked(const char* line, int row, bool is_read, uint32_t now) {
    if (s_cli.used || line == nullptr || line[0] == '\0') return false;
    if (!s_haveTarget || !s_login.loggedIn()) return false;
    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;
    // The timestamp is the login's own strictly-increasing clock: the repeater drops anything not newer than the
    // last value it stored for this client (MyMesh.cpp:714 `sender_timestamp >= client->last_timestamp`, and an
    // EQUAL one is treated as a retry that deliberately answers nothing, :727-731).
    uint8_t      frame[192];
    const size_t n = rptr::buildCli(self, s_targetKey, s_targetSecret, uniqueTimestamp(), line,
                                    s_targetPathLen == 0xFF ? nullptr : s_targetPath, s_targetPathLen, frame,
                                    sizeof(frame), appPathHashBytes());
    // S526 rE: `password <new>` and its echo are the only strings that must never reach a log. Every line log
    // goes through cliLogText, which maps that command to exactly "password <hidden>".
    char shown[80];
    rptr::cliLogText(shown, sizeof(shown), line);
    if (n == 0) {
        ESP_LOGW("rptr", "cli: \"%s\" could not be built", shown);
        return false;
    }
    if (!mc::queueRptrFrame(frame, n)) {
        ESP_LOGW("rptr", "cli: \"%s\" not queued (radio busy)", shown);
        return false;
    }
    s_cli.begin(line, (uint8_t)row, is_read, now, rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs));
    ESP_LOGI("rptr", "cli sent: \"%s\" (one line at a time, %lu ms deadline)", shown,
             (unsigned long)rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs));
    return true;
}

int readLadderIndex(const char* cmd) {
    if (cmd == nullptr) return -1;
    for (int i = 0; i < rptr::kSetReadCount; ++i) {
        if (strcmp(rptr::setReadCmd(i), cmd) == 0) return i;
    }
    return -1;
}

void noteAnswer(const char* text, bool bad) {
    snprintf(s_answer, sizeof(s_answer), "%s", text != nullptr ? text : "");
    s_answerBad = bad;
    ++s_answerSerial;
}

// The contact behind a full public key, or nullptr. Used for the name and the stored route.
const mc::Contact* contactForKey(const uint8_t pub[meshcore::kPubKeyBytes]) {
    mc::ContactStore& cs = mc::contacts();
    for (size_t i = 0; i < cs.count; ++i) {
        if (memcmp(cs.c[i].pub, pub, meshcore::kPubKeyBytes) == 0) return &cs.c[i];
    }
    return nullptr;
}

// ---------------------------------------------------------------- S556: the ONE repeater Ping engine
uint32_t pingLe32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// OUR clock is trustworthy only when the app's clock came from GPS or from two agreeing mesh adverts
// (om::clock::CurrentSource::Gps / Mesh, time_source.cpp currentSource()). A stored floor, an RTC boot or an
// unset clock is plausible at best, never authenticated.
bool localClockTrustworthy() {
    const char* src = om::time_source::currentSource();
    return strcmp(src, "GPS") == 0 || strcmp(src, "mesh") == 0;
}

// A relay prefix -> a contact name ONLY when exactly one full-key contact matches (otherwise the sheet prints
// the prefix as hex). Caller holds the contact store lock.
bool pingNamerFromContacts(const uint8_t* hash, uint8_t hash_len, void* ctx, char* out, size_t cap) {
    mc::ContactStore* cs = static_cast<mc::ContactStore*>(ctx);
    if (cs == nullptr || cs->c == nullptr || hash == nullptr || hash_len < 1 || hash_len > 6) return false;
    int matches = 0;
    const mc::Contact* hit = nullptr;
    for (size_t i = 0; i < cs->count; ++i) {
        if (mc::contactKeyIncomplete(cs->c[i].pub)) continue;
        if (memcmp(cs->c[i].pub, hash, hash_len) == 0) {
            ++matches;
            hit = &cs->c[i];
        }
    }
    if (matches != 1 || hit == nullptr || hit->name[0] == '\0') return false;
    snprintf(out, cap, "%s", hit->name);
    return true;
}

void wipePingPasswordLocked() {
    memset(s_ping.password, 0, sizeof(s_ping.password));
    s_ping.havePassword = false;
}

// The login's saved password is needed only until the login step is over (including the one flood retry).
void clearPingPasswordIfLoginOverLocked() {
    if (s_ping.machine.step() != rptr::PingStep::Login || !s_ping.machine.running()) wipePingPasswordLocked();
}

// The one finish log: "ping X: 6 packets, 41 s" (packets are what actually went on the air; retries count).
void finishPingLogLocked(uint32_t now) {
    (void)now;
    if (s_ping.machine.phase() != rptr::PingPhase::Done || s_ping.finishLogged) return;
    s_ping.finishLogged = true;
    const rptr::PingResult& r = s_ping.machine.result();
    ESP_LOGI("rptr", "ping %.20s: %u packets, %lu s", r.name, (unsigned)r.packets,
             (unsigned long)(r.elapsedMs / 1000u));
    wipePingPasswordLocked();
    memset(s_ping.secret, 0, sizeof(s_ping.secret));   // nothing more is accepted after the finish
}

// A flood is buildX(..., path == nullptr). Keeping the pointer null (not the 0xFF length) is the builders' rule.
inline const uint8_t* rootPathOrNull(bool known, const uint8_t* route) { return known ? route : nullptr; }

// Build and queue the frame for the machine's current Send step. Called with the link lock held, as the
// existing sendCliLocked does (the same radio queue, the same "never transmit here" rule).
void sendPingStepLocked(uint32_t now) {
    if (s_ping.machine.phase() != rptr::PingPhase::Send) return;
    const rptr::PingStep step = s_ping.machine.step();

    // S556 F7-1: LOGIN_OK has no request tag (MyMesh.cpp:135-144), so a restarted Ping's Login step stays in
    // Send until the earlier login to this key can no longer answer. Otherwise the old answer would be
    // credited to the new Ping and could save a typed, untested password. The sheet shows the wait row.
    if (step == rptr::PingStep::Login && s_ping.machine.heldForEarlierLogin(now)) {
        if (!s_ping.waitingEarlierLogin) {
            s_ping.waitingEarlierLogin = true;
            ESP_LOGI("rptr", "ping %.20s: login waits for the earlier login to time out",
                     s_ping.machine.result().name);
        }
        return;
    }
    if (step == rptr::PingStep::Login) s_ping.waitingEarlierLogin = false;

    // S556 B-9: LOGIN_OK has no request tag, so the Ping's Login step must not go on the air while the
    // RPTR Manage session is logging in to the SAME repeater. Stay in Send and retry on the next tick.
    if (step == rptr::PingStep::Login && s_haveTarget &&
        memcmp(s_targetKey, s_ping.key, meshcore::kPubKeyBytes) == 0 &&
        !rptr::pingLoginMaySend(s_login.busy())) {
        if (!s_ping.waitingSessionLogin) {
            s_ping.waitingSessionLogin = true;
            ESP_LOGI("rptr", "ping %.20s: login waits for the RPTR Manage login to this repeater",
                     s_ping.machine.result().name);
        }
        return;
    }

    if (step == rptr::PingStep::Trace && !s_ping.machine.tracePlanReady()) {
        if (!s_ping.machine.prepareTrace(now)) {
            ESP_LOGW("rptr", "ping %.20s: trace skipped (%s)", s_ping.machine.result().name,
                     s_ping.machine.result().traceSkipReason != nullptr
                         ? s_ping.machine.result().traceSkipReason
                         : "no route");
            ++s_pingSerial;
            finishPingLogLocked(now);
            return;
        }
    }

    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) {
        ESP_LOGW("rptr", "ping: no identity; step %s not sent", s_ping.machine.result().stepText);
        s_ping.machine.noteSendFailed(now);
        ++s_pingSerial;
        clearPingPasswordIfLoginOverLocked();
        finishPingLogLocked(now);
        return;
    }

    uint8_t  frame[192];
    size_t   n    = 0;
    uint32_t tag  = 0;
    bool     flood = false;
    const bool known = s_ping.machine.routeKnown();
    const uint8_t* route = known ? s_ping.machine.routeBytes() : nullptr;
    const uint8_t  route_len = known ? s_ping.machine.routeLen() : (uint8_t)0xFF;

    const uint8_t flood_hash = appPathHashBytes();   // S556 B-11: the app's Path hash setting
    switch (step) {
        case rptr::PingStep::Login: {
            tag = uniqueTimestamp();
            flood = s_ping.machine.loginIsFlood();
            n = rptr::buildLogin(self, s_ping.key, s_ping.secret, tag, s_ping.password,
                                 flood ? nullptr : route, flood ? 0 : route_len, frame, sizeof(frame),
                                 flood_hash);
            break;
        }
        case rptr::PingStep::Status:
            tag = uniqueTimestamp();
            flood = !known;
            n = rptr::buildStatusRequest(self, s_ping.key, s_ping.secret, tag, esp_random(),
                                         rootPathOrNull(known, route), route_len, frame, sizeof(frame),
                                         flood_hash);
            break;
        case rptr::PingStep::Telemetry:
            tag = uniqueTimestamp();
            flood = !known;
            n = rptr::buildTelemetryRequest(self, s_ping.key, s_ping.secret, tag, esp_random(),
                                            rootPathOrNull(known, route), route_len, frame, sizeof(frame),
                                            flood_hash);
            break;
        case rptr::PingStep::Neighbours:
            tag = uniqueTimestamp();
            flood = !known;
            n = rptr::buildNeighboursRequest(self, s_ping.key, s_ping.secret, tag,
                                             (uint8_t)rptr::kPingNeighbourCount, 0, 2,
                                             rptr::kPingNeighbourPrefix, esp_random(),
                                             rootPathOrNull(known, route), route_len, frame, sizeof(frame),
                                             flood_hash);
            break;
        case rptr::PingStep::OwnerInfo:
            tag = uniqueTimestamp();
            flood = !known;
            n = rptr::buildOwnerInfoRequest(self, s_ping.key, s_ping.secret, tag, esp_random(),
                                            rootPathOrNull(known, route), route_len, frame, sizeof(frame),
                                            flood_hash);
            break;
        case rptr::PingStep::AnonOwner:
        case rptr::PingStep::AnonRegions: {
            if (!known) break;   // anonymous requests are never sent on a flood route
            // S556 B-I3: never put an anonymous request on the air that the repeater's 4-per-180-s
            // limiter is known to refuse (MyMesh.cpp:869, denied requests get no reply at :594).
            uint32_t retry_sec = 0;
            if (!s_anonBudget.canSend(s_ping.key, now, &retry_sec)) {
                ESP_LOGW("rptr", "ping %.20s: step %s not sent (anonymous rate limit, try again in %lu s)",
                         s_ping.machine.result().name, s_ping.machine.result().stepText,
                         (unsigned long)retry_sec);
                s_ping.machine.onAnonRateLimited(retry_sec, now);
                ++s_pingSerial;
                clearPingPasswordIfLoginOverLocked();
                finishPingLogLocked(now);
                return;
            }
            tag = uniqueTimestamp();
            const uint8_t type = step == rptr::PingStep::AnonOwner ? rptr::kAnonTypeOwner : rptr::kAnonTypeRegions;
            n = rptr::buildAnonRequest(self, s_ping.key, s_ping.secret, tag, type, route, route_len, frame,
                                       sizeof(frame));
            flood = false;
            break;
        }
        case rptr::PingStep::Trace: {
            const rptr::TracePlan& plan = s_ping.machine.tracePlan();
            tag = esp_random();
            if (tag == 0) tag = 1;
            n = om::ops::buildTraceFrame(tag, 0, plan.hashSize, plan.path, plan.pathBytes, frame, sizeof(frame));
            flood = false;
            break;
        }
        default:
            break;
    }

    if (n == 0) {
        ESP_LOGW("rptr", "ping %.20s: step %s could not be built", s_ping.machine.result().name,
                 s_ping.machine.result().stepText);
        s_ping.machine.noteSendFailed(now);
        ++s_pingSerial;
        clearPingPasswordIfLoginOverLocked();
        finishPingLogLocked(now);
        return;
    }
    if (!mc::queueRptrFrame(frame, n)) {
        ESP_LOGW("rptr", "ping %.20s: step %s not queued (radio busy)", s_ping.machine.result().name,
                 s_ping.machine.result().stepText);
        s_ping.machine.noteSendFailed(now);
        ++s_pingSerial;
        clearPingPasswordIfLoginOverLocked();
        finishPingLogLocked(now);
        return;
    }
    // S556 B-I3: only a request that actually left the radio spends a slot in the budget.
    if (step == rptr::PingStep::AnonOwner || step == rptr::PingStep::AnonRegions)
        s_anonBudget.noteSent(s_ping.key, now);
    if (step == rptr::PingStep::Login) s_ping.waitingSessionLogin = false;
    const rptr::PingResult& res = s_ping.machine.result();
    const unsigned idx = res.stepIndex;
    const unsigned total = res.stepTotal;
    const char* step_txt = res.stepText;
    // S556 F5: the password SOURCE may be logged; the text itself never is.
    const char* pw_src = rptr::pingPasswordSourceText(s_ping.passwordSource);
    s_ping.machine.noteSent(tag, now);
    ++s_pingSerial;
    ESP_LOGI("rptr", "ping %.20s: step %u/%u %s queued (%s, tag %08lx)", res.name, idx, total, step_txt,
             flood ? "flood" : "direct", (unsigned long)tag);
    if (step == rptr::PingStep::Login)
        ESP_LOGI("rptr", "ping %.20s: login password source %s (text never logged)", res.name, pw_src);
}

// S556 B-1 + B-10: does the payload parse as the tag-bearing step's own answer? Used only to keep a
// 16-byte zero-filled real answer (a zero-neighbour Neighbours reply) from being routed as a login.
bool pingPlainIsStepAnswer(rptr::PingStep step, const uint8_t* plain, size_t len, uint32_t expected) {
    switch (step) {
        case rptr::PingStep::Status: {
            rptr::Status st;
            return rptr::parseStatusAnswer(plain, len, &st);
        }
        case rptr::PingStep::Telemetry: {
            rptr::Telemetry t;
            return rptr::parseTelemetryAnswer(plain, len, expected, &t);
        }
        case rptr::PingStep::Neighbours: {
            rptr::Neighbours nb;
            return rptr::parseNeighboursAnswer(plain, len, expected, rptr::kPingNeighbourPrefix, nullptr, nullptr,
                                               &nb);
        }
        case rptr::PingStep::OwnerInfo: {
            rptr::OwnerInfo o;
            return rptr::parseOwnerInfoAnswer(plain, len, expected, &o);
        }
        case rptr::PingStep::AnonOwner: {
            rptr::AnonOwner o;
            return rptr::parseAnonOwnerAnswer(plain, len, expected, &o);
        }
        case rptr::PingStep::AnonRegions: {
            rptr::AnonRegions r;
            return rptr::parseAnonRegionsAnswer(plain, len, expected, &r);
        }
        default:
            return false;
    }
}

// 0 = not claimed by the Ping (fall through), 1 = consumed by the Ping (or dropped late),
// 2 = belongs to the RPTR session (fall through so the session handles it).
int takePingReply(const uint8_t* plain, size_t len, int signal_dbm, uint32_t now, const uint8_t key[32]) {
    if (plain == nullptr || len < 4 || key == nullptr) return 0;
    rptr::LoginAnswer la;
    bool is_login = rptr::parseLoginReplyStrict(plain, len, &la);
    const uint32_t tag = pingLe32(plain);

    rptr::PingStep step = rptr::PingStep::Idle;
    uint32_t expected = 0;
    lock();
    if (memcmp(s_ping.key, key, meshcore::kPubKeyBytes) != 0) {
        unlock();
        return 0;
    }
    const rptr::PingPhase ph = s_ping.machine.phase();
    bool active = false;
    bool want = false;
    if (ph == rptr::PingPhase::Wait) {
        active = true;
        step = s_ping.machine.step();
        expected = s_ping.machine.expectedTag();
        // S556 B-1 + B-10: a tag-bearing answer that parses as its own step's answer is never reclassified
        // as a login reply; otherwise a login-shaped reply cannot pose as a tag match (its first four
        // bytes are the repeater's clock, which can equal our epoch-second request tag).
        const bool step_answer_parses =
            is_login ? pingPlainIsStepAnswer(step, plain, len, expected) : false;
        is_login = rptr::pingReplyIsLoginForStep(is_login, step, tag, expected, step_answer_parses);
        want = rptr::pingReplyMatchesStep(true, step, is_login, tag, expected);
    } else if (ph == rptr::PingPhase::Cancelled) {
        want = s_ping.machine.cancelledMatches(is_login, tag);
    } else {
        unlock();
        return 0;
    }
    const bool same_session_key = s_haveTarget && memcmp(s_targetKey, key, meshcore::kPubKeyBytes) == 0;
    const bool session_takes = same_session_key && (is_login ? s_login.busy() : s_statusWait.accepts(now));
    const rptr::PingReplyOwner owner =
        rptr::routePingReplyEx(active, ph == rptr::PingPhase::Cancelled, true, want, is_login, session_takes);
    if (owner == rptr::PingReplyOwner::PingDropped) {
        if (!s_ping.lateLogged) {
            s_ping.lateLogged = true;
            ESP_LOGI("rptr", "ping %.20s: late answer after Esc dropped", s_ping.machine.result().name);
        }
        unlock();
        return 1;
    }
    if (owner != rptr::PingReplyOwner::Ping) {
        unlock();
        return owner == rptr::PingReplyOwner::Session ? 2 : 0;
    }
    unlock();

    // Parse the body outside the lock (the neighbour namer takes the contact store lock).
    bool ok = false;
    rptr::Status st;
    rptr::Telemetry tm;
    rptr::Neighbours nb;
    rptr::OwnerInfo oi;
    rptr::AnonOwner ao;
    rptr::AnonRegions ar;
    switch (step) {
        case rptr::PingStep::Login:
            ok = is_login;
            break;
        case rptr::PingStep::Status:
            ok = rptr::parseStatusAnswer(plain, len, &st);
            break;
        case rptr::PingStep::Telemetry:
            ok = rptr::parseTelemetryAnswer(plain, len, expected, &tm);
            break;
        case rptr::PingStep::Neighbours: {
            mc::StoreLock sl;
            ok = rptr::parseNeighboursAnswer(plain, len, expected, rptr::kPingNeighbourPrefix,
                                             pingNamerFromContacts, &mc::contacts(), &nb);
            break;
        }
        case rptr::PingStep::OwnerInfo:
            ok = rptr::parseOwnerInfoAnswer(plain, len, expected, &oi);
            break;
        case rptr::PingStep::AnonOwner:
            ok = rptr::parseAnonOwnerAnswer(plain, len, expected, &ao);
            break;
        case rptr::PingStep::AnonRegions:
            ok = rptr::parseAnonRegionsAnswer(plain, len, expected, &ar);
            break;
        default:
            ok = false;
            break;
    }

    // A RESPONSE that decrypted with this repeater's FULL key was verified from the air this boot.
    {
        mc::StoreLock l;
        mc::contactsNoteBootHeard(mc::contacts(), key, now);
    }

    lock();
    if (memcmp(s_ping.key, key, meshcore::kPubKeyBytes) != 0 ||
        s_ping.machine.phase() != rptr::PingPhase::Wait || s_ping.machine.step() != step ||
        (step != rptr::PingStep::Login && s_ping.machine.expectedTag() != expected)) {
        unlock();
        return 1;   // the state moved on (timeout / cancel / new Ping): drop quietly
    }
    switch (step) {
        case rptr::PingStep::Login:
            if (ok) {
                s_ping.machine.onLoginReply(la, signal_dbm, signal_dbm != 0, now);
                // S556 F5: save ONLY after LOGIN_OK (guest or admin), ONLY a typed password, and ONLY with
                // Remember passwords On, into the SAME keyed RPT2 record RPTR Manage uses. Do this before
                // clearPingPasswordIfLoginOverLocked() wipes the text below.
                const rptr::PingResult& lr = s_ping.machine.result();
                if (rptr::pingShouldSaveTypedPassword(s_ping.passwordSource, lr.loginOk, s_remember)) {
                    rememberPassword(s_ping.key, lr.name, s_ping.password);
                }
            } else {
                s_ping.machine.onBadReply(now);
            }
            break;
        case rptr::PingStep::Status:
            if (ok) s_ping.machine.onStatusReply(st, now);
            else s_ping.machine.onBadReply(now);
            break;
        case rptr::PingStep::Telemetry:
            if (ok) s_ping.machine.onTelemetryReply(tm, now);
            else s_ping.machine.onBadReply(now);
            break;
        case rptr::PingStep::Neighbours:
            if (ok) s_ping.machine.onNeighboursReply(nb, now);
            else s_ping.machine.onBadReply(now);
            break;
        case rptr::PingStep::OwnerInfo:
            if (ok) s_ping.machine.onOwnerInfoReply(oi, now);
            else s_ping.machine.onBadReply(now);
            break;
        case rptr::PingStep::AnonOwner:
            if (ok) s_ping.machine.onAnonOwnerReply(ao, now);
            else s_ping.machine.onBadReply(now);
            break;
        case rptr::PingStep::AnonRegions:
            if (ok) s_ping.machine.onAnonRegionsReply(ar, now);
            else s_ping.machine.onBadReply(now);
            break;
        default:
            break;
    }
    ++s_pingSerial;
    clearPingPasswordIfLoginOverLocked();
    finishPingLogLocked(now);
    unlock();
    return 1;
}

}  // namespace

// S529 round L: declared here because tick() may send the login's one status retry; defined with statusRequest.
bool statusRequestLocked(bool login);

void begin() {
    lockInit();
    loadRemembered();
    // S529 P3: the legacy RPT1 records are converted here, and only here, because rptrlink::begin() runs after
    // the contact table is loaded: main.cpp: om::mc::nodeStorageBegin(g_sd_mounted) (mc_link.cpp: radio.bin /
    // the NVS fallback + the SD archive merged into mc::contacts()) BEFORE core.start("om-lite"); omStart()
    // then calls om::mc::begin() and om::rptrlink::begin(). The radio task is created after both, so no advert
    // can add a contact between the load and the conversion. Line numbers are in the S529 report.
    convertLegacyLogins();
    ESP_LOGI("rptr", "remembered repeaters: %d, Remember passwords %s", rememberedCount(),
             s_remember ? "On" : "Off");
}

void lock() {
    lockInit();
    if (s_lock != nullptr) xSemaphoreTake(s_lock, portMAX_DELAY);
}

void unlock() {
    if (s_lock != nullptr) xSemaphoreGive(s_lock);
}

// The list also shows repeater CONTACTS heard from adverts (the ticket's second half of item 2), not only the
// answers to this scan. They enter the SAME FoundList, so the row index the page uses is the index loginStart()
// resolves — one list, one order. A contact is merged at most once per two seconds; the model keys on the
// public-key prefix, so a repeater that both advertises and answers a scan is still one row.
// S526 rE: the merge now carries the contact's favourite flag and heard_at, because that is what the ONE order
// uses after the current scan answers (favourites first, then newest heard). It UPDATES an existing row's
// metadata instead of skipping it, so a contact that becomes a favourite is re-sorted on the next pass.
void mergeContacts() {
    struct Row {
        uint8_t  pub[meshcore::kPubKeyBytes];
        char     name[rptr::kNameMax + 1];
        bool     favourite;
        uint32_t heard_at;
    };
    // S515/EST-463: only REPEATERS are merged, and the radio may hold 300 of them (kMaxRadio). This used to be
    // sized by the contact table, which is now 2,000 rows and would have cost ~130 KB of .bss for a list that
    // can never be longer than the repeaters in the table.
    static Row rows[om::mc::kMaxRadio];
    size_t n = 0;
    {
        mc::StoreLock l;
        mc::ContactStore& cs = mc::contacts();
        for (size_t i = 0; i < cs.count && n < om::mc::kMaxRadio; ++i) {
            if (cs.c[i].type != 2) continue;   // ADV_TYPE_REPEATER only
            memcpy(rows[n].pub, cs.c[i].pub, meshcore::kPubKeyBytes);
            snprintf(rows[n].name, sizeof(rows[n].name), "%s", cs.c[i].name);
            rows[n].favourite = cs.c[i].favourite;
            rows[n].heard_at  = cs.c[i].heard_at;
            ++n;
        }
    }
    lock();
    // S529 M2: the display order compares contact heardAt (epoch) with this session's answer arrival
    // (monotonic millis), so every add/merge needs the wall clock of THIS sort. epochNow() is 0/1970 when
    // the clock is unset; the model then treats heardAt as "never heard" rather than inventing "just now".
    s_found.setClock(time_source::epochNow());
    s_contactRepeaters = (int)n;
    int listed = 0;
    for (size_t i = 0; i < n; ++i) {
        const rptr::AddOutcome out =
            s_found.upsertContact(rows[i].pub, rows[i].name, rows[i].favourite, rows[i].heard_at, nowMs());
        if (out.at >= 0) {
            ++listed;
            if (out.evicted) {
                // S526 v106 (Claude, review of rG): a contact pushing out a lower-priority contact is logged too.
                ESP_LOGI("rptr", "rptr: list full: %02x%02x%02x listed, evicted %02x%02x%02x (lower priority)",
                         rows[i].pub[0], rows[i].pub[1], rows[i].pub[2], out.evictedPrefix[0],
                         out.evictedPrefix[1], out.evictedPrefix[2]);
            }
        } else if (s_found.refusalShouldLog(rows[i].pub)) {
            // S526 rG (1b): ONCE per contact per list lifetime. The ledger is in FoundList, so the 2 s merge
            // pass cannot repeat this line, and begin() clears it for the next scan.
            ESP_LOGW("rptr", "rptr: list full: %02x%02x%02x refused (contact, no room; %d rows)",
                     rows[i].pub[0], rows[i].pub[1], rows[i].pub[2], s_found.count);
        }
    }
    const int missing = (int)n - listed;
    if (missing != s_missingLogged) {
        s_missingLogged = missing;
        if (missing > 0) {
            ESP_LOGW("rptr", "rptr: list full: %d repeater contacts not listed (%d rows)", missing,
                     s_found.count);
        }
    }
    unlock();
}

void tick() {
    lock();
    s_found.tick(nowMs());
    s_login.tick(nowMs());
    // S529 round J: the status request's own wait. At the deadline it does NOT become "no answer" yet: it enters
    // the late window (one more deadline, the CLI's rule) in which a slow answer is still parsed and shown. Only
    // when that window closes does the page say "No status yet"; `r` starts a fresh wait (begin() replaces this).
    // S529 Claude: the "waiting more" line needs the phase of the PREVIOUS tick. Comparing phase(now) with
    // tick(now) at the same instant made before == now always, so this line never printed (Argus capture 09:44).
    static rptr::StatusWait s_statusLogged = rptr::StatusWait::Idle;
    const rptr::StatusWait status_now = s_statusWait.tick(nowMs());
    const rptr::StatusWait status_before = s_statusLogged;
    s_statusLogged = status_now;
    if (status_now == rptr::StatusWait::Late && status_before != rptr::StatusWait::Late) {
        ESP_LOGW("rptr", "status: no answer within %lu ms yet; waiting %lu ms more",
                 (unsigned long)(s_statusWait.deadlineMs - s_statusWait.sentMs),
                 (unsigned long)rptr::kStatusLateMs);
    } else if (status_now == rptr::StatusWait::Closed) {
        ESP_LOGW("rptr", "status: no answer after the late window");
        // S529 round L: the LOGIN's status request is sent once more; a second miss is final. A manual
        // `r`/`a` request has s_statusLogin false, so its miss never retries.
        if (s_statusLogin) {
            const rptr::RequestRetryAction retry = rptr::requestMissAction(true, s_statusRetried);
            if (retry == rptr::RequestRetryAction::Retry && statusRequestLocked(true)) {
                s_statusRetried = true;
                ESP_LOGW("rptr", "status: login retry sent once");
            } else {
                s_statusLogin = false;
                ESP_LOGW("rptr", "status: login retry missed or not sent; leaving it unread");
            }
        }
    }
    // EST-470 item 4 / S516 (EST-474): ONE line at a time. A lost answer changes NOTHING on the repeater's side,
    // so the row keeps the value it was READ as. S516 adds the late window: a line that meets its deadline stays
    // in its slot for one more deadline, which HOLDS the next line and lets a slow answer land on the row that
    // asked (the model owns that rule; this loop only feeds it time). The held line goes out on the pass where the
    // window closes with nothing - or on the next pass after a late answer clears the slot.
    const uint32_t now = nowMs();
    const uint32_t cli_est_ms = s_cli.used ? (s_cli.deadlineMs - s_cli.sentMs) : 0;
    // S529 round L: remember the line that is about to close. Only a login READ in the first six may retry.
    char missed_line[sizeof(s_cli.line)] = "";
    if (s_cli.used) snprintf(missed_line, sizeof(missed_line), "%s", s_cli.line);
    const bool missed_read = s_cli.used && s_cli.isRead;
    const int  missed_idx  = missed_read ? readLadderIndex(missed_line) : -1;
    const rptr::CliEvent cli_event = s_cli.tick(now);
    if (cli_event == rptr::CliEvent::TimedOut) {
        // The same estimate the line was sent with is how long the next line is held (the model already moved the
        // deadline on; tick() is the only place that does). The line itself is masked: a password never prints.
        char shown[80];
        rptr::cliLogText(shown, sizeof(shown), s_cli.line);
        ESP_LOGW("rptr", "cli: no answer to \"%s\" within %lu ms yet; holding the next line %lu ms", shown,
                 (unsigned long)cli_est_ms, (unsigned long)cli_est_ms);
        // A paired change stops here: its first half is unproven, so `set lon` is never sent after a lost `set lat`.
        s_second[0] = '\0';
    } else if (cli_event == rptr::CliEvent::Closed) {
        ESP_LOGW("rptr", "cli: no answer after the late window");
        noteAnswer("no answer", true);
        // S529 round K: the ONE row Enter asked for had its line's deadline AND late window pass with nothing.
        // Only when no further line of that row is queued (Position's `get lon` keeps it Waiting). The shell
        // drops the pending Enter and says "No answer from the repeater; Enter tries again" - it never retries
        // on its own.
        if (s_rowReadState == SettingsRowReadState::Waiting && s_readStep >= s_readStop) {
            s_rowReadState = SettingsRowReadState::NoAnswer;
            ESP_LOGW("rptr", "settings: no answer for row %d; Enter will try again", s_rowReadRow);
        }
        // S529 round L: a LOGIN read line (the first six) is sent once more after its first miss. The retry
        // goes out through the SAME ladder, so the next line still waits for this one. A manual pass clears
        // s_loginReads, so it never retries.
        if (s_loginReads && missed_read && missed_idx >= 0 && missed_idx < rptr::kSetReadLoginCount && missed_idx < s_readStop) {
            const rptr::RequestRetryAction retry = rptr::requestMissAction(true, s_readRetried[missed_idx]);
            if (retry == rptr::RequestRetryAction::Retry) {
                s_readRetried[missed_idx] = true;
                s_readStep = missed_idx;
                ESP_LOGW("rptr", "settings: login retry for line %d (%s)", missed_idx, missed_line);
            } else {
                ESP_LOGW("rptr", "settings: login retry for line %d missed too; leaving it unread", missed_idx);
            }
        }
    }
    // EST-470: `clock sync` goes out once per login, BEFORE the reads (OM sends it automatically too). Skipped
    // while our own clock is not real: the repeater would only answer "ERR: clock cannot go backwards".
    // S529 round J: the automatic lines release at the request's DEADLINE (Late is clear), exactly as v121 did,
    // not at the end of the late window: the status answer and these lines do not share a slot, and holding the
    // clock sync / read ladder for another 8 s would only make the page look stuck. `Pending` is the only wait.
    const bool status_clear = s_statusAsked && s_statusWait.releasesAutomatic(now);
    if (s_clock_sync && status_clear && !s_cli.used && s_login.loggedIn() && s_haveTarget) {
        if (om::time_source::epochNow() < (int64_t)rptr::kClockRealSince) {
            s_clock_sync = false;
            ESP_LOGW("rptr", "clock sync skipped: this device's clock is not set");
        } else if (sendCliLocked(rptr::kCliClockSync, (int)rptr::SetRow::ClockSync, false, now)) {
            s_clock_sync = false;
        }
    }
    // The ladder: one read in flight at a time, only once logged in, and only when nothing else is pending.
    if (status_clear && !s_cli.used && s_login.loggedIn() && s_haveTarget && s_readStep < s_readStop) {
        const char* cmd = rptr::setReadCmd(s_readStep);
        if (cmd == nullptr) {
            s_readStep = s_readStop;
        } else if (sendCliLocked(cmd, rptr::setReadRow(cmd), true, now)) {
            ++s_readStep;   // the answer (or its deadline) releases the next line
        }
    }
    // S528 v113: the REGIONS reads run AFTER the ordinary ladder, never before it and never as part of a login.
    if (status_clear && !s_cli.used && s_login.loggedIn() && s_haveTarget && s_readStep >= s_readStop &&
        s_regionStep < s_regionStop) {
        const char* cmd = rptr::regionReadCmd(s_regionStep);
        if (cmd == nullptr) {
            s_regionStep = s_regionStop;
        } else if (sendCliLocked(cmd, (int)rptr::SetRow::RegionsHeading, true, now)) {
            ++s_regionStep;
        }
    }
    // S529 round L: the login's retry window ends with its last line. Everything after it (a row read, `a`)
    // has already cleared the flag; this clears it when the login pass itself finishes.
    if (s_loginReads && !s_cli.used && s_readStep >= s_readStop) s_loginReads = false;
    // S556: the repeater Ping step machine. Each step waits for its own answer or deadline on this loop's clock;
    // a timed-out DIRECT login returns true once for the single flood retry, which the send path below emits.
    if (s_ping.machine.running()) {
        const uint32_t pnow = nowMs();
        if (s_ping.machine.waiting() && (int32_t)(pnow - s_ping.machine.deadlineMs()) >= 0) {
            const bool retry = s_ping.machine.onTimeout(pnow);
            ++s_pingSerial;
            if (retry) {
                ESP_LOGW("rptr", "ping %.20s: direct login timed out; retrying once as a flood",
                         s_ping.machine.result().name);
            } else {
                ESP_LOGW("rptr", "ping %.20s: step %s timed out (no answer)", s_ping.machine.result().name,
                         s_ping.machine.result().stepText);
            }
            clearPingPasswordIfLoginOverLocked();
            finishPingLogLocked(pnow);
        }
        if (s_ping.machine.needsSend()) sendPingStepLocked(nowMs());
    }
    unlock();
    static uint32_t last_merge = 0;
    const uint32_t t = nowMs();
    if ((uint32_t)(t - last_merge) >= 2000) {
        last_merge = t;
        mergeContacts();
    }
}

bool scanStart() {
    uint8_t frame[32];
    const uint32_t tag = esp_random();
    const size_t n = rptr::buildScan(tag, frame, sizeof(frame));
    if (n == 0) return false;
    if (!mc::queueRptrFrame(frame, n)) return false;
    lock();
    s_found.begin(tag, nowMs());
    s_missingLogged = -1;   // S526 rG: the list was rebuilt, so the summary may speak again
    unlock();
    ESP_LOGI("rptr", "scan: discover tag %08lx, listening %lu ms", (unsigned long)tag,
             (unsigned long)rptr::kScanWindowMs);
    return true;
}

bool loginStartByKey(const uint8_t* prefix6, const char* password) {
    char pw[rptr::kPasswordMax + 1];
    rptr::passwordFilter(password, pw, sizeof(pw));
    if (pw[0] == '\0' || prefix6 == nullptr) return false;

    lock();
    const int found_index = s_found.indexOf(prefix6);
    if (found_index < 0) {
        unlock();
        return false;
    }
    const rptr::Found f = s_found.rows[found_index];
    unlock();
    if (f.keyLen < rptr::kPubKeyBytes) {
        ESP_LOGW("rptr", "login: this answer carried no full key, cannot derive the secret");
        return false;
    }

    // S556 B-9: LOGIN_OK has no request tag, so do not put a second login on the air while a Ping's
    // Login step to this SAME repeater is in flight (the Ping waits for this session symmetrically).
    lock();
    const bool ping_login_in_flight =
        s_ping.machine.running() && s_ping.machine.step() == rptr::PingStep::Login &&
        memcmp(s_ping.key, f.key, meshcore::kPubKeyBytes) == 0;
    unlock();
    if (!rptr::sessionLoginMaySend(ping_login_in_flight)) {
        ESP_LOGW("rptr", "login: not sent (a Ping's login to this repeater is in flight)");
        return false;
    }

    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;

    uint8_t secret[meshcore::kSecretBytes];
    if (!meshcore::identitySharedSecret(self, f.key, secret)) return false;

    uint8_t path[meshcore::kMaxPath];
    uint8_t path_len = 0xFF;
    char name[rptr::kNameMax + 1] = "";
    {
        mc::StoreLock l;
        const mc::Contact* c = contactForKey(f.key);
        if (c != nullptr) {
            snprintf(name, sizeof(name), "%s", c->name);
            if (c->out_path_len != mc::kOutPathUnknown) {
                path_len = c->out_path_len;
                const size_t bytes = (size_t)(path_len & 63) * (size_t)((path_len >> 6) + 1);
                memcpy(path, c->out_path, bytes);
            }
        }
    }
    if (name[0] == '\0') {
        snprintf(name, sizeof(name), "%02x%02x%02x", f.prefix[0], f.prefix[1], f.prefix[2]);
    }

    uint8_t frame[128];
    const size_t n = rptr::buildLogin(self, f.key, secret, uniqueTimestamp(), pw,
                                      path_len == 0xFF ? nullptr : path, path_len, frame, sizeof(frame),
                                      appPathHashBytes());
    if (n == 0 || !mc::queueRptrFrame(frame, n)) {
        ESP_LOGW("rptr", "login: nothing went on the air");
        return false;
    }

    lock();
    snprintf(s_target, sizeof(s_target), "%s", name);
    memcpy(s_targetKey, f.key, sizeof(s_targetKey));
    memcpy(s_targetSecret, secret, sizeof(s_targetSecret));
    if (path_len != 0xFF) {
        s_targetPathLen = path_len;
        memcpy(s_targetPath, path, (size_t)(path_len & 63) * (size_t)((path_len >> 6) + 1));
    } else {
        s_targetPathLen = 0xFF;
    }
    s_haveTarget = true;
    s_status = rptr::Status();
    s_statusWait.clear();   // S529 round J: a new session has no late window left over
    // EST-470: a login to a repeater starts with NOTHING read, so every settings row shows "…" until its own
    // answer arrives; the read ladder starts as soon as the login succeeds.
    s_settings.reset();
    ++s_settingsSerial;
    s_cli.clear();
    s_readStep = 0;
    s_readStop = 0;
    s_rowReadState = SettingsRowReadState::Idle;   // S529 round K: a fresh login has no pending row Enter
    s_rowReadRow = -1;
    s_loginReads = false;   // S529 round L: armed again by the login's own settingsReadStart(false, true)
    for (int i = 0; i < rptr::kSetReadCount; ++i) s_readRetried[i] = false;
    s_statusLogin = false;
    s_statusRetried = false;
    s_regionStep = 0;   // S528 v113: a fresh login starts with no region read queued
    s_regionStop = 0;
    s_regionRereadAll = false;
    s_clock_sync = true;   // EST-470: the repeater's clock is synced right after the login, as OM does
    s_statusAsked = false;  // S526 v104: ...but only after the status request (statusRequest sets it)
    // S528 round F (U1): a NEW target starts with no second half left over. A stale automatic `region denyf`
    // (or `set lon`) from the previous session must never ride on an unrelated answer on this repeater.
    s_second[0] = '\0';
    snprintf(s_sessionPassword, sizeof(s_sessionPassword), "%s", pw);
    s_pwTwoArg = false;
    s_answer[0] = '\0';
    s_answerBad = false;
    ++s_answerSerial;
    snprintf(s_pendingPassword, sizeof(s_pendingPassword), "%s", pw);
    s_login.begin(nowMs(), kEstimateMs);
    unlock();
    ESP_LOGI("rptr", "login sent to \"%s\" (%s), waiting %lu ms", name,
             path_len == 0xFF ? "flood" : "direct", (unsigned long)(kEstimateMs + rptr::kLoginExtraMs));
    return true;
}

// The index form: resolve it ONCE under the lock and hand the identity (the prefix) to the same path, so a
// re-sort between the caller's read and this call cannot send the password to the wrong repeater.
bool loginStart(int found_index, const char* password) {
    lock();
    if (found_index < 0 || found_index >= s_found.count) {
        unlock();
        return false;
    }
    uint8_t prefix[6];
    memcpy(prefix, s_found.rows[found_index].prefix, sizeof(prefix));
    unlock();
    return loginStartByKey(prefix, password);
}

void logout() {
    lock();
    s_login.reset();
    s_pendingPassword[0] = '\0';
    s_haveTarget = false;
    s_target[0] = '\0';
    memset(s_targetKey, 0, sizeof(s_targetKey));
    memset(s_targetSecret, 0, sizeof(s_targetSecret));
    s_status = rptr::Status();
    s_statusWait.clear();   // S529 round J: logout drops the late window too; no stale answer lands later
    s_settings.reset();
    ++s_settingsSerial;
    s_cli.clear();
    s_readStep = 0;
    s_readStop = 0;
    s_rowReadState = SettingsRowReadState::Idle;   // S529 round K: leaving drops a pending row Enter
    s_rowReadRow = -1;
    s_loginReads = false;   // S529 round L: no login retry survives the session
    s_statusLogin = false;
    s_statusRetried = false;
    s_regionStep = 0;   // S528 v113: leaving the repeater drops the region read too
    s_regionStop = 0;
    s_regionRereadAll = false;
    s_clock_sync = false;
    s_statusAsked = false;
    memset(s_sessionPassword, 0, sizeof(s_sessionPassword));
    s_pwTwoArg = false;
    s_second[0] = '\0';
    s_answer[0] = '\0';
    s_answerBad = false;
    ++s_answerSerial;
    unlock();
    ESP_LOGI("rptr", "session closed");
}

// S529 round L: the one status request, with the lock held. `login` arms the login's ONE retry on a miss;
// every manual `r`/`a` passes false, so its miss is final.
bool statusRequestLocked(bool login) {
    s_statusAsked = true;   // S526 v104: asked (queued or not): the automatic lines may follow once it settles
    if (!s_haveTarget || !s_login.loggedIn()) return false;
    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;
    const uint32_t tag = uniqueTimestamp();   // the request's timestamp: must be newer than the last (see above)
    uint8_t frame[128];
    const size_t n = rptr::buildStatusRequest(self, s_targetKey, s_targetSecret, tag, esp_random(),
                                              s_targetPathLen == 0xFF ? nullptr : s_targetPath,
                                              s_targetPathLen, frame, sizeof(frame), appPathHashBytes());
    if (n == 0) return false;
    const bool queued = mc::queueRptrFrame(frame, n);
    if (queued) {
        // S529 round J: a fresh request REPLACES any old wait (pending or late) with its own sent/deadline/late
        // end. The late window is the CLI's rule: one more deadline of the length this request waits.
        const uint32_t deadline = rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs);
        s_statusWait.begin(nowMs(), deadline, rptr::kStatusLateMs);
        s_statusLogin   = login;
        s_statusRetried = false;
    }
    return queued;
}

bool statusRequest(bool login) {
    lock();
    const bool queued = statusRequestLocked(login);
    unlock();
    if (queued) ESP_LOGI("rptr", "status request queued%s", login ? " (login)" : "");
    return queued;
}

namespace {

// S556: the ONE Ping start path (B-I2 added the scan-list entry). The saved RPT2 password is used when
// one exists, else a BLANK password (= guest). `requireRepeaterContact` is true for the NODES/Map entry
// points; the RPTR scan list passes false because a scanned repeater with a full key needs no contact
// row (route = flood when no stored contact route is known). False when another Ping is running, when
// a required contact is missing / not a repeater, or when the identity cannot derive a secret.
//
// S556 F5: `useExplicit` is the Ping sheet's Password action. The entered text is filtered again here; an
// empty entry is a blank login (the caller has already cleared the saved record), and a non-empty entry is
// the typed source unless it equals the saved password (then it is the saved source). A blank or saved login
// never writes NVS; a typed one is saved only after LOGIN_OK in takePingReply.
bool pingStartImplEx(const uint8_t pub[meshcore::kPubKeyBytes], const char* name, bool requireRepeaterContact,
                     const char* typedPassword, bool useExplicit, bool passwordCleared) {
    if (pub == nullptr) return false;
    lock();
    const bool busy = s_ping.machine.running();
    unlock();
    if (busy) return false;
    if (mc::nodePingActive()) return false;

    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;
    uint8_t secret[meshcore::kSecretBytes];
    if (!meshcore::identitySharedSecret(self, pub, secret)) return false;

    uint8_t out_path[meshcore::kMaxPath] = {};
    uint8_t out_path_len = 0xFF;
    char    cname[40] = "";
    bool    found = false;
    uint8_t ctype = 0;
    {
        mc::StoreLock l;
        const mc::Contact* c = contactForKey(pub);
        if (c != nullptr) {
            found = true;
            ctype = c->type;
            snprintf(cname, sizeof(cname), "%s", c->name);
            if (c->out_path_len != mc::kOutPathUnknown) {
                const uint8_t hs = (uint8_t)((c->out_path_len >> 6) + 1);
                const uint8_t hops = (uint8_t)(c->out_path_len & 63);
                const size_t bytes = (size_t)hops * hs;
                if (hs == 4 || bytes > sizeof(out_path)) {
                    out_path_len = 0xFF;
                } else {
                    out_path_len = c->out_path_len;
                    if (bytes > 0) memcpy(out_path, c->out_path, bytes);
                }
            }
        }
    }
    if (requireRepeaterContact && (!found || ctype != rptr::kAdvTypeRepeater)) return false;

    // Saved RPT2 password, if any, and the Remember passwords switch. A blank password is never stored as
    // a saved one, and neither the saved nor the typed text is ever logged.
    char saved_pw[rptr::kPasswordMax + 1] = "";
    bool remember = true;
    lock();
    const int mi = findRememberedKey(pub);
    if (mi >= 0) snprintf(saved_pw, sizeof(saved_pw), "%s", s_mem[mi].password);
    remember = s_remember;
    unlock();

    char pw[rptr::kPasswordMax + 1] = "";
    rptr::PingPasswordSource source = rptr::PingPasswordSource::Blank;
    bool cleared = false;
    if (useExplicit) {
        char filtered[rptr::kPasswordMax + 1] = "";
        rptr::passwordFilter(typedPassword, filtered, sizeof(filtered));
        if (filtered[0] == '\0') {
            source  = rptr::PingPasswordSource::Blank;
            cleared = passwordCleared;
        } else if (saved_pw[0] != '\0' && strcmp(saved_pw, filtered) == 0) {
            source = rptr::PingPasswordSource::Saved;
            snprintf(pw, sizeof(pw), "%s", filtered);
        } else {
            source = rptr::PingPasswordSource::Typed;
            snprintf(pw, sizeof(pw), "%s", filtered);
        }
        memset(filtered, 0, sizeof(filtered));
    } else if (saved_pw[0] != '\0') {
        source = rptr::PingPasswordSource::Saved;
        snprintf(pw, sizeof(pw), "%s", saved_pw);
    }
    memset(saved_pw, 0, sizeof(saved_pw));

    rptr::PingConfig cfg;
    memcpy(cfg.key, pub, sizeof(cfg.key));
    const char* who = cname[0] != '\0' ? cname : (name != nullptr && name[0] != '\0' ? name : "repeater");
    snprintf(cfg.name, sizeof(cfg.name), "%s", who);
    cfg.routeKnown = out_path_len != 0xFF;
    cfg.outPathLen = out_path_len;
    if (cfg.routeKnown) memcpy(cfg.outPath, out_path, sizeof(cfg.outPath));
    cfg.hasSavedPassword = source == rptr::PingPasswordSource::Saved;
    cfg.passwordSource = source;
    cfg.rememberPasswords = remember;
    cfg.passwordCleared = cleared;
    cfg.directHashBytes = appPathHashBytes();
    cfg.ourEpoch = (uint32_t)om::time_source::epochNow();
    cfg.ourClockPlausible = om::time_source::haveTime();
    cfg.ourClockTrustworthy = localClockTrustworthy();

    lock();
    (void)s_ping.machine.start(cfg, nowMs());
    memcpy(s_ping.key, pub, sizeof(s_ping.key));
    memcpy(s_ping.secret, secret, sizeof(s_ping.secret));
    wipePingPasswordLocked();
    if (source != rptr::PingPasswordSource::Blank) {
        snprintf(s_ping.password, sizeof(s_ping.password), "%s", pw);
        s_ping.havePassword = true;
    }
    s_ping.passwordSource = source;
    s_ping.haveKey = true;
    s_ping.finishLogged = false;
    s_ping.cancelLogged = false;
    s_ping.lateLogged   = false;
    s_ping.waitingSessionLogin = false;
    s_ping.waitingEarlierLogin = false;
    ++s_pingSerial;
    unlock();
    memset(pw, 0, sizeof(pw));
    ESP_LOGI("rptr", "ping %.20s: started (%s password, %s route)", cfg.name,
             rptr::pingPasswordSourceText(source), cfg.routeKnown ? "direct" : "flood");
    return true;
}

bool pingStartImpl(const uint8_t pub[meshcore::kPubKeyBytes], const char* name, bool requireRepeaterContact) {
    return pingStartImplEx(pub, name, requireRepeaterContact, nullptr, false, false);
}

}  // namespace

// S556: start ONE repeater Ping from the NODES/Map entry points (the contact row must be a repeater).
bool pingStart(const uint8_t pub[meshcore::kPubKeyBytes], const char* name) {
    return pingStartImpl(pub, name, true);
}

// S556 B-I2: start a Ping from the RPTR scan list for any scanned repeater carrying the full 32-byte
// key. False when the row is gone, the key is not full (the page shows pingFoundKeyNotice()), or
// another Ping is running. Nothing is added to the radio's contact table.
bool pingStartFoundByKey(const uint8_t* prefix6) {
    if (prefix6 == nullptr) return false;
    lock();
    const int at = s_found.indexOf(prefix6);
    rptr::Found f;
    const bool have = at >= 0;
    if (have) f = s_found.rows[at];
    unlock();
    if (!have) return false;
    if (f.keyLen < rptr::kPubKeyBytes) return false;
    char nm[40] = "";
    if (f.name[0] != '\0')
        snprintf(nm, sizeof(nm), "%s", f.name);
    else
        snprintf(nm, sizeof(nm), "%02x%02x%02x", f.prefix[0], f.prefix[1], f.prefix[2]);
    return pingStartImpl(f.key, nm, false);
}

// S556 F5: the Ping sheet's Password action. Restart the CURRENT Ping (same key and name) with `password`:
// an empty entry clears the saved RPT2 record for this key and Pings blank (one-way: forgetPasswordByKey
// returns false when there was none or storage failed); a non-empty entry is filtered again, used as the
// typed source, and saved only after LOGIN_OK when Remember passwords is On. The new Ping goes through the
// same step machine as pingStart, so B-9's session-login serialisation still applies (the Login step waits
// while RPTR Manage is logging in to the same key). False when no Ping target exists or nodePing is active.
bool pingRestartWithPassword(const char* password, bool* passwordCleared) {
    if (passwordCleared != nullptr) *passwordCleared = false;
    uint8_t key[meshcore::kPubKeyBytes] = {};
    char    name[40] = "";
    bool    have = false;
    lock();
    if (s_ping.haveKey) {
        have = true;
        memcpy(key, s_ping.key, sizeof(key));
        snprintf(name, sizeof(name), "%s", s_ping.machine.result().name);
        if (s_ping.machine.running()) {
            s_ping.machine.cancel(nowMs());
            wipePingPasswordLocked();
            ++s_pingSerial;
        }
    }
    unlock();
    if (!have) return false;

    char filtered[rptr::kPasswordMax + 1] = "";
    rptr::passwordFilter(password, filtered, sizeof(filtered));
    bool cleared = false;
    if (filtered[0] == '\0') cleared = forgetPasswordByKey(key);
    // S556 F7-1: clear-on-empty is the user's confirmed choice and stays; report it even if the start below
    // fails, so the UI can say the saved password WAS cleared.
    if (passwordCleared != nullptr) *passwordCleared = cleared;
    const bool ok = pingStartImplEx(key, name, false, filtered, true, cleared);
    memset(filtered, 0, sizeof(filtered));
    return ok;
}

bool pingActive() {
    lock();
    const bool on = s_ping.machine.running();
    unlock();
    return on;
}

void pingCancel() {
    lock();
    if (s_ping.machine.running()) {
        const uint32_t now = nowMs();
        s_ping.machine.cancel(now);
        wipePingPasswordLocked();
        ++s_pingSerial;
        if (!s_ping.cancelLogged) {
            s_ping.cancelLogged = true;
            const rptr::PingResult& r = s_ping.machine.result();
            ESP_LOGI("rptr", "ping %.20s: stopped waiting; %u packets already sent cannot be recalled, %lu s",
                     r.name, (unsigned)r.packets, (unsigned long)(r.elapsedMs / 1000u));
        }
    }
    unlock();
}

uint32_t pingSerial() {
    lock();
    const uint32_t s = s_pingSerial;
    unlock();
    return s;
}

void pingSnapshot(rptr::PingResult* out) {
    if (out == nullptr) return;
    lock();
    *out = s_ping.machine.result();
    unlock();
}

bool pingPendingFor(const uint8_t pub[meshcore::kPubKeyBytes]) {
    if (pub == nullptr) return false;
    lock();
    const bool on = s_ping.machine.running() && memcmp(s_ping.key, pub, meshcore::kPubKeyBytes) == 0;
    unlock();
    return on;
}

void onControl(const meshcore::View& pkt, int signal_dbm) {
    lock();
    const uint32_t tag = s_found.tag;
    const bool listening = s_found.listening;
    unlock();
    if (!listening) return;

    rptr::Found f;
    if (!rptr::parseScanAnswer(pkt, tag, signal_dbm, &f)) {
        // S526 (Claude, diagnostic): Argus (a few metres away) never showed up in a scan although a 40 B CONTROL
        // packet at its signal level arrived 1-5 s after each request. Name WHY a discover answer is dropped,
        // with the bytes that decide it, so one scan settles it. Only for CONTROL packets during a scan.
        const uint8_t* p = pkt.payload;
        if (p != nullptr && pkt.payload_len >= 1) {
            uint32_t got_tag = 0;
            if (pkt.payload_len >= 6) memcpy(&got_tag, &p[2], 4);
            ESP_LOGW("rptr", "scan: CONTROL dropped: len %u sub 0x%02x node-type %u tag %08lx (want %08lx) hops %u "
                     "signal %d dBm", (unsigned)pkt.payload_len, (unsigned)(p[0] & 0xF0), (unsigned)(p[0] & 0x0F),
                     (unsigned long)got_tag, (unsigned long)tag, (unsigned)pkt.hash_count, signal_dbm);
        }
        return;
    }

    char name[rptr::kNameMax + 1] = "";
    bool in_contacts = false;
    {
        mc::StoreLock l;
        const mc::Contact* c = contactForKey(f.key);
        if (c != nullptr) {
            snprintf(name, sizeof(name), "%s", c->name);
            in_contacts = true;
        }
    }
    lock();
    s_found.setClock(time_source::epochNow());   // S529 M2: the wall clock this answer is aged against
    const rptr::AddOutcome out = s_found.addAnswer(f.key, f.keyLen, name, in_contacts, f.hasSnrIn, f.snrIn4,
                                                   f.hasSignal, f.signalDbm, f.hops, nowMs());
    unlock();
    if (out.at >= 0) {
        // S526 rE (d): an eviction is never silent either. Both lines carry the 3-byte prefixes only.
        if (out.evicted) {
            ESP_LOGW("rptr", "rptr: list full: %02x%02x%02x evicted %02x%02x%02x (contact only)",
                     f.prefix[0], f.prefix[1], f.prefix[2], out.evictedPrefix[0], out.evictedPrefix[1],
                     out.evictedPrefix[2]);
        }
        ESP_LOGI("rptr", "answer %02x%02x%02x: snr in %d/4 (repeater's), signal %d dBm (ours), key %u B, %d found",
                 f.prefix[0], f.prefix[1], f.prefix[2], (int)f.snrIn4, (int)f.signalDbm, (unsigned)f.keyLen,
                 out.at + 1);
    } else {
        ESP_LOGW("rptr", "rptr: list full: %02x%02x%02x refused (every row is this scan's answer)",
                 f.prefix[0], f.prefix[1], f.prefix[2]);
    }
}

bool handleReply(const uint8_t* plain, size_t plain_len, bool login_busy, bool status_pending);

bool onResponse(const meshcore::View& pkt, int signal_dbm) {
    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;

    // ---- S556: the ONE Ping slot is offered FIRST. The shared secret is the same as the session's, so the
    // attribution is the host-tested routePingReplyEx: a LOGIN answer still reaches the session when it is
    // logging in; a tag-bearing answer whose reflected tag is the Ping's own belongs to the Ping even when the
    // session has a status request out to the same key. takePingReply re-checks the key and step under the
    // lock after decrypting, so a timeout/cancel while this frame was in flight cannot misattribute it.
    {
        bool    ping_watch = false;
        uint8_t ping_key[rptr::kPubKeyBytes] = {};
        uint8_t ping_secret[meshcore::kSecretBytes] = {};
        lock();
        ping_watch = s_ping.machine.running() || s_ping.machine.phase() == rptr::PingPhase::Cancelled;
        if (ping_watch) {
            memcpy(ping_key, s_ping.key, sizeof(ping_key));
            memcpy(ping_secret, s_ping.secret, sizeof(ping_secret));
        }
        unlock();
        if (ping_watch && pkt.payload_len >= 2 && pkt.payload[1] == ping_key[0]) {
            uint8_t plain[meshcore::kMaxPayload];
            size_t  plain_len = 0;
            if (rptr::openResponse(self, ping_key, ping_secret, pkt, plain, sizeof(plain), &plain_len)) {
                const int taken = takePingReply(plain, plain_len, signal_dbm, nowMs(), ping_key);
                if (taken == 1) return true;
                // taken == 2: the session owns it (the login ordering rule) -> falls through below.
            }
        }
    }

    // ---- the session's own slot, unchanged.
    lock();
    const bool login_busy = s_login.busy();
    const bool status_pending = s_statusWait.accepts(nowMs());   // Pending OR Late, never after Closed
    const bool have = s_haveTarget;
    uint8_t key[rptr::kPubKeyBytes];
    uint8_t secret[meshcore::kSecretBytes];
    memcpy(key, s_targetKey, sizeof(key));
    memcpy(secret, s_targetSecret, sizeof(secret));
    unlock();
    if (!have) return false;
    if (pkt.payload_len < 2 || pkt.payload[1] != key[0]) return false;

    uint8_t plain[meshcore::kMaxPayload];
    size_t plain_len = 0;
    if (!rptr::openResponse(self, key, secret, pkt, plain, sizeof(plain), &plain_len)) return false;
    // S527 rA: a RESPONSE that decrypts with the session target's FULL key was verified from the air this boot.
    {
        mc::StoreLock l;
        mc::contactsNoteBootHeard(mc::contacts(), key, nowMs());
    }
    return handleReply(plain, plain_len, login_busy, status_pending);
}

// The decrypted reply data of a login or a status request, whichever is pending. The same bytes arrive either as
// a RESPONSE datagram or inside a PATH return (S514: a repeater answers a FLOODED login with
// createPathReturn(..., PAYLOAD_TYPE_RESPONSE, reply_data, ...), reference/meshcore-repeater-v1.18.0/MyMesh.cpp:602-606).
bool handleReply(const uint8_t* plain, size_t plain_len, bool login_busy, bool status_pending) {
    if (login_busy) {
        rptr::LoginAnswer a;
        if (!rptr::parseLoginAnswer(plain, plain_len, &a)) return false;
        lock();
        s_login.succeed(a, nowMs());
        const uint32_t rtt = s_login.rttMs;
        if (s_login.loggedIn() && s_pendingPassword[0] != '\0') {
            rememberPassword(s_targetKey, s_target, s_pendingPassword);
            s_pendingPassword[0] = '\0';
        }
        unlock();
        ESP_LOGI("rptr", "login: %s, rtt %lu ms, fw %u, permissions %u",
                 rptr::loginStateText(a.ok ? (a.admin ? rptr::LoginState::Admin : rptr::LoginState::Guest)
                                           : rptr::LoginState::Refused),
                 (unsigned long)rtt, (unsigned)a.fwLevel, (unsigned)a.permissions);
        return true;
    }

    if (status_pending) {
        rptr::Status st;
        if (!rptr::parseStatusAnswer(plain, plain_len, &st)) return false;
        lock();
        // S529 round J: the snapshot above may name a wait that tick() closed while this frame was being
        // decrypted. Re-check the PHASE at this instant under the lock; a response after the late window is not a
        // status at all.
        const uint32_t now = nowMs();
        if (!s_statusWait.accepts(now)) {
            unlock();
            return false;
        }
        st.atMs = now;
        st.rttMs = st.atMs - s_statusWait.sentMs;   // a late answer reports its REAL round trip
        st.haveRtt = true;
        st.fwLevel = s_login.answer.fwLevel;
        st.clock = s_login.answer.clock;
        st.clockValid = s_login.answer.clockValid;
        s_status = st;
        s_statusWait.clear();   // answered: no late window is left
        ++s_statusSerial;
        unlock();
        ESP_LOGI("rptr", "status: up %lu s, %u mV, air %lu s, rx %lu tx %lu, noise %d",
                 (unsigned long)st.uptimeSec, (unsigned)st.battMv, (unsigned long)st.airtimeSec,
                 (unsigned long)st.rxPackets, (unsigned long)st.txPackets, (int)st.noiseFloor);
        return true;
    }
    return false;
}

// S514 (Claude; Filip: "stuck on sending, no reply"): v53 dropped the repeater's login answer, because a FLOODED
// login is answered with a PATH packet (route back + the RESPONSE as its extra) and PATH packets were only offered
// to the contact table, where a scanned repeater is not. The login target's own key is tried here; the route it
// carries is kept for the next request, and an embedded RESPONSE goes to the same parser as a RESPONSE datagram.
bool onPathReply(const meshcore::View& pkt, int signal_dbm) {
    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;
    static meshcore::DmPath p;   // radio task only; large (extra buffer), so not on its stack

    // ---- S556: the Ping gets the first look at a PATH too. A flooded login (and a flooded REQ) is answered
    // with createPathReturn(..., PAYLOAD_TYPE_RESPONSE, ...) (MyMesh.cpp:602-606). The PATH itself carries the
    // route to the repeater: store it on the contact the way the generic PATH handler already does, and teach
    // the Ping step machine so its later steps go DIRECT. The reply extra goes through the SAME tag/step
    // routing as a RESPONSE datagram, so a session login answer is never swallowed.
    {
        bool    ping_watch = false;
        uint8_t ping_key[rptr::kPubKeyBytes] = {};
        uint8_t ping_secret[meshcore::kSecretBytes] = {};
        char    ping_name[40] = "";
        lock();
        ping_watch = s_ping.machine.running() || s_ping.machine.phase() == rptr::PingPhase::Cancelled;
        if (ping_watch) {
            memcpy(ping_key, s_ping.key, sizeof(ping_key));
            memcpy(ping_secret, s_ping.secret, sizeof(ping_secret));
            snprintf(ping_name, sizeof(ping_name), "%s", s_ping.machine.result().name);
        }
        unlock();
        if (ping_watch && pkt.payload_len >= 2 && pkt.payload[1] == ping_key[0]) {
            p = meshcore::DmPath{};
            if (meshcore::dmOpenPath(self, pkt, ping_key, 1, &p)) {
                if (p.out_path_len != 0xFF) {
                    (void)mc::contactSetOutPath(ping_key, p.out_path, p.out_path_len);
                    lock();
                    if (memcmp(s_ping.key, ping_key, meshcore::kPubKeyBytes) == 0 &&
                        s_ping.machine.running()) {
                        s_ping.machine.onRouteLearned(p.out_path, p.out_path_len, nowMs());
                        ++s_pingSerial;
                    }
                    unlock();
                    ESP_LOGI("rptr", "ping %.20s: reply came as a PATH (route 0x%02X, %u hop(s))", ping_name,
                             (unsigned)p.out_path_len, (unsigned)(p.out_path_len & 63));
                }
                if (p.extra_type == rptr::kTypeResponse) {
                    const int taken = takePingReply(p.extra, p.extra_len, signal_dbm, nowMs(), ping_key);
                    if (taken == 1) return true;
                    // taken == 2: the session handles it below (the login ordering rule).
                }
            }
        }
    }

    // ---- the session's own PATH, unchanged.
    lock();
    const bool login_busy     = s_login.busy();
    const bool status_pending = s_statusWait.accepts(nowMs());   // S529 round J: Pending OR Late
    const bool have           = s_haveTarget;
    uint8_t    key[rptr::kPubKeyBytes];
    memcpy(key, s_targetKey, sizeof(key));
    unlock();
    if (!have) return false;
    if (pkt.payload_len < 2 || pkt.payload[1] != key[0]) return false;

    p = meshcore::DmPath{};
    if (!meshcore::dmOpenPath(self, pkt, key, 1, &p)) return false;
    // S527 rA: this PATH decrypted with the session target's full key — a verified receive this boot.
    {
        mc::StoreLock l;
        mc::contactsNoteBootHeard(mc::contacts(), key, nowMs());
    }
    // S556: the generic PATH handler would have stored this route on the contact; rptrlink intercepts the PATH
    // first, so persist it here through the same helper (the Ping login does the same).
    if (p.out_path_len != 0xFF) (void)mc::contactSetOutPath(key, p.out_path, p.out_path_len);

    lock();
    if (p.out_path_len != 0xFF) {
        s_targetPathLen = p.out_path_len;
        memcpy(s_targetPath, p.out_path, (size_t)(p.out_path_len & 63) * (size_t)((p.out_path_len >> 6) + 1));
    }
    unlock();
    ESP_LOGI("rptr", "reply came as a PATH (route 0x%02X, extra type %u, %u B)", (unsigned)p.out_path_len,
             (unsigned)p.extra_type, (unsigned)p.extra_len);
    if (p.extra_type == rptr::kTypeResponse) (void)handleReply(p.extra, p.extra_len, login_busy, status_pending);
    return true;   // it was ours either way: the route alone is worth keeping
}

// S556: the Ping's out-and-back TRACE answer. Consumed only when the trace tag is the Ping's own waiting one;
// any other trace falls through to the old Nodes-menu trace handler.
bool onTrace(const meshcore::View& pkt, int signal_dbm) {
    if (pkt.type() != 0x09 || pkt.route() != meshcore::kRouteDirect ||
        pkt.payload == nullptr || pkt.payload_len < 9)
        return false;
    const uint32_t tag = pingLe32(pkt.payload);

    rptr::TracePlan plan;
    char            target[40] = "";
    bool            waiting_trace = false;
    bool            cancelled_trace = false;
    lock();
    if (s_ping.machine.phase() == rptr::PingPhase::Wait && s_ping.machine.step() == rptr::PingStep::Trace &&
        s_ping.machine.tracePlanReady() && s_ping.machine.expectedTag() == tag) {
        waiting_trace = true;
        plan = s_ping.machine.tracePlan();
        snprintf(target, sizeof(target), "%s", s_ping.machine.result().name);
    } else if (s_ping.machine.phase() == rptr::PingPhase::Cancelled &&
               s_ping.machine.cancelledMatches(false, tag)) {
        cancelled_trace = true;
    }
    unlock();
    if (!waiting_trace && !cancelled_trace) return false;
    if (cancelled_trace) {
        lock();
        if (!s_ping.lateLogged) {
            s_ping.lateLogged = true;
            ESP_LOGI("rptr", "ping: late trace after Esc dropped");
        }
        unlock();
        return true;
    }

    // S556 B-3: a relay's partial copy of our trace carries the same tag but has not consumed the whole
    // planned path (Mesh.cpp:53-57). Consume it and keep the Trace step waiting; only the complete
    // out-and-back answer finishes the step.
    const bool partial = rptr::pingTraceIsPartialCopy(pkt, tag, plan);
    rptr::PingTrace tr;
    bool            ok = false;
    if (!partial) {
        mc::StoreLock sl;
        ok = rptr::parsePingTraceAnswer(pkt, tag, plan, target, pingNamerFromContacts, &mc::contacts(),
                                        signal_dbm, &tr);
    }
    lock();
    if (s_ping.machine.phase() == rptr::PingPhase::Wait && s_ping.machine.step() == rptr::PingStep::Trace &&
        s_ping.machine.expectedTag() == tag) {
        if (partial) {
            // still on the way: no state change, no serial bump, the deadline keeps running
        } else {
            if (ok) s_ping.machine.onTraceReply(tr, nowMs());
            else s_ping.machine.onBadReply(nowMs());
            ++s_pingSerial;
            finishPingLogLocked(nowMs());
        }
    }
    unlock();
    return true;
}

bool settingsReadStart(bool all, bool login) {
    lock();
    if (!s_haveTarget || !s_login.loggedIn()) {
        unlock();
        return false;
    }
    // S516/EST-475 (A6): the pending line is NOT dropped here any more. Clearing it (as this did) put the NEXT
    // `get` on the air while the old line's answer was still coming: a late `get tx` answer ("14") then landed on
    // `get name`, and a `set`'s answer besides. The v68 late window exists to attribute an answer to the line that
    // asked; dropping that line from under it defeats the window, and 'r' is exactly what a user presses while
    // the page says "waiting for the repeater...". So only the LADDER restarts: the slot stays `used` (which
    // already holds the ladder) until the answer, the late window's end or a timeout clears it, and the full
    // re-read then starts at step 0. Cost: after 'r' the first line can wait up to one deadline (8 s) or one
    // late window (16 s) — the page already says it is waiting.
    s_readStep = 0;
    s_readStop = all ? rptr::kSetReadCount : rptr::kSetReadLoginCount;
    // S529 round L: only the login passes `login == true`; every manual `r`/`a` clears the retry flag so a miss
    // is final (Filip: "keep it manual"). The per-line retry ledger starts empty for each login pass.
    s_loginReads = login;
    for (int i = 0; i < rptr::kSetReadCount; ++i) s_readRetried[i] = false;
    // S529 round K: an explicit full/login pass replaces Enter's one-row read, so a pending Enter is not
    // replayed from a value this pass happens to fill minutes later. The shell also drops its own pending Enter.
    s_rowReadState = SettingsRowReadState::Idle;
    s_rowReadRow = -1;
    // S528 v113: `a` reads all means the REGIONS four lines too, at the END of this ladder. A login
    // (all == false) never queues them, so the login stays at kSetReadLoginCount lines.
    s_regionStep = 0;
    s_regionStop = all ? rptr::kRegionReadCount : 0;
    s_regionRereadAll = false;
    const int  lines = s_readStop;
    const bool held = s_cli.used;   // read under the lock; the log line below says whether the re-read waits
    unlock();
    ESP_LOGI("rptr", "settings: reading %d of the repeater's %d value line(s)%s", lines, rptr::kSetReadCount,
             held ? " (after the line in flight)" : "");
    if (all) ESP_LOGI("rptr", "regions: %d line(s) queued after the settings ladder", rptr::kRegionReadCount);
    return true;
}

// S529 round K: one line (Position's two) for ONE settings row, through the existing ladder. A second line is
// never queued beside one in flight, and a running pass owns the ladder until its last line answers or closes.
bool settingsReadBusy() {
    return s_cli.used || s_readStep < s_readStop || s_regionStep < s_regionStop;
}

bool settingsReadRow(int row) {
    lock();
    const char* cmd = rptr::setRowReadCmd(row);
    if (!s_haveTarget || !s_login.loggedIn() || cmd == nullptr || settingsReadBusy()) {
        unlock();
        return false;
    }
    const int idx = readLadderIndex(cmd);
    if (idx < 0) {
        unlock();
        return false;
    }
    const int lines = row == (int)rptr::SetRow::Position ? 2 : 1;
    s_readStep = idx;
    s_readStop = idx + lines;
    s_loginReads = false;   // S529 round L: a row read is manual, never the login's one-retry pass
    s_rowReadState = SettingsRowReadState::Waiting;
    s_rowReadRow = row;
    unlock();
    ESP_LOGI("rptr", "settings: row %d read only (%d line(s), no full pass)", row, lines);
    return true;
}

SettingsRowReadState settingsRowReadState() { return s_rowReadState; }
int settingsRowReadRow() { return s_rowReadRow; }

// S528 v113: Enter on the REGIONS heading. The three lines go out after any line already in flight (the
// ordinary ladder, if one is running, first); false only when there is no logged-in target.
bool regionsReadStart() {
    lock();
    if (!s_haveTarget || !s_login.loggedIn()) {
        unlock();
        return false;
    }
    s_regionStep = 0;
    s_regionStop = rptr::kRegionReadCount;
    s_regionRereadAll = false;
    s_loginReads = false;   // S529 round L: a region read is manual, never the login's retry pass
    const bool held = s_cli.used;
    unlock();
    ESP_LOGI("rptr", "regions: reading allowed, denied, default and the tree%s", held ? " (after the line in flight)" : "");
    return true;
}

bool settingsSend(const char* line, int row, bool is_read, const char* second) {
    lock();
    const bool sent = sendCliLocked(line, row, is_read, nowMs());
    if (sent) {
        s_loginReads = false;   // S529 round L: a change is user-armed; its read-back never retries
        s_second[0] = '\0';
        if (second != nullptr && second[0] != '\0') snprintf(s_second, sizeof(s_second), "%s", second);
    }
    if (sent && row == (int)rptr::SetRow::AdminPassword) {
        s_pwTwoArg = false;
        // A new attempt starts from the bullets again; only the repeater's answer may say "password changed".
        s_settings.passwordChanged = false;
        ++s_settingsSerial;
    }
    if (sent && row == (int)rptr::SetRow::Reboot) {
        // `reboot` is the ONE line that can never answer: CommonCLI.cpp:199-200 calls board->reboot(), which
        // does not return, so no reply is ever built. Holding the slot for 8 s would only paint "no answer"
        // over a command that worked, so the answer here is the SEND itself.
        s_cli.clear();
        s_second[0] = '\0';
        noteAnswer("reboot sent - it is off the mesh for ~10 s", false);
    }
    unlock();
    return sent;
}

// EST-470: the CLI answer. This runs on the radio task, BEFORE mc_link's DM code, for two reasons that S514 got
// wrong once already for the login reply: the answering node is usually NOT in the contact table, and a CLI answer
// must never land in a DM thread. Everything that is not a CLI-typed text from the login target is refused here
// and falls through to the DM path untouched.
bool onCliAnswer(const meshcore::View& pkt) {
    if (pkt.type() != rptr::kTypeTxtMsg) return false;
    lock();
    const bool    have = s_haveTarget && s_login.loggedIn();
    uint8_t       key[rptr::kPubKeyBytes];
    uint8_t       secret[meshcore::kSecretBytes];
    memcpy(key, s_targetKey, sizeof(key));
    memcpy(secret, s_targetSecret, sizeof(secret));
    unlock();
    if (!have) return false;
    if (pkt.payload_len < 2 || pkt.payload[1] != key[0]) return false;

    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;

    static uint8_t plain[meshcore::kMaxPayload];   // radio task only, and large: not on its stack
    size_t         plain_len = 0;
    if (!rptr::openCliAnswer(self, key, secret, pkt, plain, sizeof(plain), &plain_len)) return false;

    rptr::CliReply reply;
    if (!rptr::parseCliReply(plain, plain_len, &reply)) return false;   // a PLAIN text: the DM code's

    // S527 rA: this CLI answer decrypted with the login target's FULL key — a verified receive this boot.
    {
        mc::StoreLock l;
        mc::contactsNoteBootHeard(mc::contacts(), key, nowMs());
    }

    lock();
    const bool    pending = s_cli.used;
    const bool    was_read = s_cli.isRead;
    const uint8_t row = s_cli.row;
    // S528 v113: the line is inspected BEFORE the slot is cleared, because a region change schedules its
    // own small re-read from here.
    char region_line[sizeof(s_cli.line)] = "";
    if (pending) snprintf(region_line, sizeof(region_line), "%s", s_cli.line);
    const rptr::RegionCmd region_cmd = pending ? rptr::regionCmdKind(region_line) : rptr::RegionCmd::None;
    const bool region_read = was_read && rptr::regionCmdIsRead(region_cmd);
    // S526 rE: the password command's reply ECHOES the password ("password now: <pw>"). Recognise it from
    // the pending line AND from the reply itself, so even a reply that arrives after the late window closed
    // is logged masked and never becomes a notice.
    const bool pw_line  = pending && rptr::cliLineIsPassword(s_cli.line);
    const bool pw_reply = rptr::passwordAnswerOk(reply.text);
    const bool pw_ok    = pw_line && pw_reply;
    // S526 rG (3): only `clock sync` may turn this one answer into a calm note. Everything else keeps the
    // old Error verdict, so the same text on another line is still red.
    const bool clock_already = pending && rptr::cliClockAlreadySet(s_cli.line, reply.text);
    bool       bad      = pw_line ? !pw_ok
                                  : (rptr::cliAnswerKind(reply.text) != rptr::CliAnswer::Ok && !clock_already);
    char       new_pw[rptr::kPasswordMax + 1] = "";
    if (pw_line && s_cli.line[8] == ' ') {
        // The new password is the whole argument of `password <new>`, and what follows <old> in the two-arg form.
        const char* arg = s_cli.line + 9;
        if (s_pwTwoArg) {
            const char* sp = strchr(arg, ' ');
            arg = sp != nullptr ? sp + 1 : "";
        }
        snprintf(new_pw, sizeof(new_pw), "%.*s", rptr::kPasswordMax, arg);
    }
    // S526 v104: a repeater that wants the old password too (the rc-collector fork over the air answers exactly
    // "Error: usage: password <old> <new>") gets the same change once more in that form, with this session's login
    // password as <old>. Only once per attempt; the reply text carries no password, the line is masked as always.
    const bool pw_wants_old = pw_line && !pw_ok && !s_pwTwoArg && rptr::passwordAnswerWantsOld(reply.text) &&
                              s_sessionPassword[0] != '\0' && new_pw[0] != '\0';
    if (was_read) {
        // A read's answer becomes the row's VALUE - and only when it parses as that line's format.
        const bool applied = rptr::settingsApplyRead(&s_settings, s_cli.line, reply.text);
        if (applied || region_read) ++s_settingsSerial;
        // S556 B-4: a successfully parsed read is a VALUE, not an error. In particular `get owner.info`
        // answers "> " when the value is empty (CommonCLI.cpp:730-739); that must not leave a red notice.
        if (applied) bad = false;
        // S529 round K: if this was Enter's one-row read and the row is now complete (Position waits for BOTH
        // halves), the shell may replay the same Enter action. The check is the row VALUE, not the reply text.
        if (applied && s_rowReadState == SettingsRowReadState::Waiting &&
            s_rowReadRow == (int)row) {
            char got[64];
            if (rptr::settingsRowValue(s_settings, s_rowReadRow, got, sizeof(got)))
                s_rowReadState = SettingsRowReadState::Answered;
        }
        // A valid region list/default answer is a VALUE, not a red notice, even though its text is not
        // "OK" (cliAnswerKind would call it Unknown). An unusable one stays bad and shows its raw answer.
        if (region_read) bad = !applied;
    }
    // S528 v113: a region CHANGE's success is its own text, not cliAnswerKind's: `region default ...`
    // answers " default scope is now ..." (not "OK"), and only an exact "OK" is success for allowf/
    // denyf/save. This keeps a successful default change out of the red-error look.
    if (!was_read && region_cmd != rptr::RegionCmd::None)
        bad = !rptr::regionChangeAnswerOk(region_cmd, reply.text);
    // Round E: a successful move may be followed by the automatic denyf (sent by the generic second-line
    // branch below). Remember that the tree must be read again when that second line answers.
    if (!was_read && region_cmd == rptr::RegionCmd::Put && !bad) s_regionRereadAll = true;
    // A read's own text ("> RPT-Test-A") is not a notice: the VALUE is the feedback. An error on a read is.
    if (pw_line && pw_wants_old) {
        noteAnswer("the repeater wants the old password too, sending again", false);
    } else if (pw_line) {
        // The ROW and the answer line say the outcome, never the reply (which carries the new password).
        s_settings.passwordChanged = pw_ok;
        ++s_settingsSerial;
        noteAnswer(rptr::passwordAnswerText(pw_ok, reply.text), !pw_ok);
    } else if (!pw_reply && clock_already) {
        // S526 rG (3): the repeater's clock is already set — a calm note, never a red error.
        noteAnswer("clock already set", false);
    } else if (!pw_reply && (!was_read || bad)) {
        noteAnswer(reply.text, bad);
    }
    if (pending && (pw_line || !pw_reply)) {
        s_cli.clear();
        if (pw_line && pw_wants_old) {
            char two[sizeof(s_cli.line)];
            const int n2 = rptr::cliPasswordTwoArg(two, sizeof(two), s_sessionPassword, new_pw);
            s_second[0] = '\0';
            if (n2 > 0 && sendCliLocked(two, (int)rptr::SetRow::AdminPassword, false, nowMs())) {
                s_pwTwoArg = true;
            } else {
                noteAnswer("password not changed (the second form could not be sent)", true);
            }
            memset(two, 0, sizeof(two));
        } else if (pw_line) {
            // Remember passwords On AND this repeater already had a remembered login: keep it in step with the
            // new password. No remembered login means nothing is written (the user never asked us to store it).
            if (pw_ok && s_remember && findRememberedKey(s_targetKey) >= 0)
                rememberPassword(s_targetKey, s_target, new_pw);
            // The session's own login password follows the change, so a later change in this session is right.
            if (pw_ok) snprintf(s_sessionPassword, sizeof(s_sessionPassword), "%s", new_pw);
            s_pwTwoArg = false;
            s_second[0] = '\0';
            // No read ladder: `password` is a write, and there is no `get password` to read back.
        } else if (!was_read && !bad && s_second[0] != '\0') {
            // The first half of a PAIRED change (`set lat`) answered OK, so the second (`set lon`) goes out now,
            // on its own; the answer to THAT one is what triggers the re-read. A refused or lost first half drops
            // the second, so the repeater never ends up with a half-applied position.
            char next[64];
            snprintf(next, sizeof(next), "%s", s_second);
            s_second[0] = '\0';
            if (!sendCliLocked(next, (int)row, false, nowMs())) {
                // S528 round F (U2): DROP it. Keeping it meant the next unrelated OK (a flood toggle, a read)
                // would send this stale line. The only second halves are `set lon` and the automatic
                // `region denyf`; neither carries a password, and the page shows the error look.
                //
                // S529 G3: the dropped line's ANSWER would have run the bookkeeping below, and the first
                // half has ALREADY been applied by the repeater. Run the same bookkeeping here, or the glass
                // keeps the pre-change rows and the heading never says "save now":
                //   * `region denyf` after a move -> the second-line answer's flood branch (line 1259+):
                //     regions.unsaved + the FOUR-line re-read (the move re-parented the region);
                //   * `set lon` after `set lat` -> the Position row's two-line re-read, exactly as that
                //     answer's generic branch does (row == SetRow::Position).
                // The command that matters is the DROPPED line's, not the first half's: `next` is
                // "region denyf ..." after a Put and "set lon ..." after a Position change.
                if (rptr::regionCmdIsFlood(rptr::regionCmdKind(next))) {
                    s_settings.regions.unsaved = true;
                    ++s_settingsSerial;
                    s_regionStep = 0;
                    s_regionStop = rptr::kRegionReadCount;   // a move already asked for the tree
                    s_regionRereadAll = false;
                } else {
                    const int idx = readLadderIndex(rptr::setRowReadCmd((int)row));
                    if (idx >= 0) {
                        s_readStep = idx;
                        s_readStop = idx + (row == (uint8_t)rptr::SetRow::Position ? 2 : 1);
                    }
                }
                char msg[128];   // room for the text + the line; noteAnswer then fits s_answer
                snprintf(msg, sizeof(msg), "Second line not sent (radio busy): %s", next);
                noteAnswer(msg, true);
            }
        } else if (!was_read) {
            s_second[0] = '\0';
            // A change: the answer is a notice, and the row is read again so the glass shows the repeater's own
            // new value. Reboot gets no answer at all (CommonCLI.cpp:199-200 never returns), so it is a change
            // with nothing to re-read.
            if (rptr::regionCmdIsFlood(region_cmd)) {
                // S528 v113: allowf/denyf change RAM only. Mark the section unsaved on OK and re-read the
                // TWO lists (the default did not change). Round E: when this is the automatic denyf after a
                // move, read the TREE too (the move re-parented the region).
                if (!bad) {
                    s_settings.regions.unsaved = true;
                    ++s_settingsSerial;
                }
                s_regionStep = 0;
                s_regionStop = s_regionRereadAll ? rptr::kRegionReadCount : 2;
                s_regionRereadAll = false;
            } else if (region_cmd == rptr::RegionCmd::DefaultSet ||
                       region_cmd == rptr::RegionCmd::DefaultClear) {
                // The default auto-saves on the repeater, so it is never an "unsaved" change; read just it back.
                s_regionStep = 2;
                s_regionStop = 3;
            } else if (region_cmd == rptr::RegionCmd::Put ||
                       region_cmd == rptr::RegionCmd::Remove ||
                       region_cmd == rptr::RegionCmd::HomeSet) {
                // Round E: add/move/remove/home change the tree (and home is RAM only, F7). An OK marks the
                // section unsaved; a failure keeps the repeater's own Err on the glass. Read all four back.
                if (!bad) {
                    s_settings.regions.unsaved = true;
                    ++s_settingsSerial;
                }
                s_regionStep = 0;
                s_regionStop = rptr::kRegionReadCount;
                s_regionRereadAll = false;
            } else if (region_cmd == rptr::RegionCmd::Save) {
                // "OK" clears the mark; an "Err" answer is already on the glass (noteAnswer above) and keeps it.
                if (!bad) {
                    s_settings.regions.unsaved = false;
                    ++s_settingsSerial;
                }
            } else if (row == (uint8_t)rptr::SetRow::Reboot) {
                s_readStep = s_readStop;
            } else {
                const int idx = readLadderIndex(rptr::setRowReadCmd((int)row));
                if (idx >= 0) {
                    s_readStep = idx;
                    s_readStop = idx + (row == (uint8_t)rptr::SetRow::Position ? 2 : 1);
                }
            }
        }
    }
    unlock();
    if (pw_line || pw_reply) {
        // THE masked line: the command and its echo never print.
        ESP_LOGI("rptr", "cli: password <hidden> -> %s", (pw_line ? pw_ok : pw_reply) ? "ok" : "error");
    } else {
        // S527 rB: a read that returned a value is labelled "(read)", not "(not OK)". The page's own
        // classification still comes from cliAnswerKind()/bad above; only this log word changes.
        const char* verdict = bad ? " (not OK)" : (was_read ? " (read)" : "");
        ESP_LOGI("rptr", "cli answer: \"%s\"%s", reply.text, verdict);
    }
    return true;
}

const rptr::Settings& settings() { return s_settings; }
uint32_t settingsSerial() { return s_settingsSerial; }
const rptr::CliPending& cli() { return s_cli; }
bool cliBusy() { return s_cli.used; }
bool settingsReadingAll() { return s_readStop == rptr::kSetReadCount && s_readStep < s_readStop; }
const char* lastAnswer() { return s_answer; }
bool lastAnswerBad() { return s_answerBad; }
uint32_t answerSerial() { return s_answerSerial; }

const rptr::FoundList& found() { return s_found; }
int repeaterContactTotal() { return s_contactRepeaters; }
const rptr::LoginMachine& login() { return s_login; }
const rptr::Status& status() { return s_status; }
uint32_t statusSerial() { return s_statusSerial; }
bool statusPending() { return s_statusWait.used; }
const char* target() { return s_target; }
bool haveTarget() { return s_haveTarget; }

bool rememberEnabled() { return s_remember; }

bool setRememberEnabled(bool on) {
    s_remember = on;
    if (s_nvsOk) {
        nvs_set_u8(s_nvs, "rem", on ? 1 : 0);
        nvs_commit(s_nvs);
    }
    return true;
}

int rememberedCount() {
    int n = 0;
    for (int i = 0; i < kRemembered; ++i)
        if (s_mem[i].magic == rptr::kRememberedMagicRpt2) ++n;
    return n;
}

bool hasRememberedKey(const uint8_t key[rptr::kPubKeyBytes]) { return findRememberedKey(key) >= 0; }

bool passwordForKey(const uint8_t key[rptr::kPubKeyBytes], char* out, size_t cap) {
    if (out == nullptr || cap == 0) return false;
    out[0] = '\0';
    const int i = findRememberedKey(key);
    if (i < 0) return false;
    snprintf(out, cap, "%s", s_mem[i].password);
    return out[0] != '\0';
}

// S526 rE: `r` on the RPTR list, now by KEY. Forget this repeater's record only (the contact stays). If that
// record came from a legacy slot, its RPT1 blob is erased too -- the ONE legacy erase the user asked for. Any
// other legacy blob is never touched.
//
// S529 H7: the UI task and the radio task both mutate this table, so the whole function runs under the same
// lock rememberPassword uses. H5: the k/e erases and the matching lcv/lmap update go to NVS in ONE commit.
// A failed k erase or a failed final commit returns false (the sheet must not claim success); an already
// absent e key (ESP_ERR_NVS_NOT_FOUND) is fine, because a converted record may have lost it to an earlier
// state. The RAM copy is changed only after the commit succeeded.
bool forgetPasswordByKey(const uint8_t key[rptr::kPubKeyBytes]) {
    LinkLock guard;
    const int i = findRememberedKey(key);
    if (i < 0) return false;
    char shown[rptr::kNameMax + 1] = "";
    snprintf(shown, sizeof(shown), "%s", s_mem[i].name);   // display only; never a password
    const uint8_t from = s_map[i];
    uint8_t newConverted = s_converted;
    if (from < kRemembered) newConverted = rptr::rptrLegacyMetaOnOverwrite(newConverted, from);
    uint8_t newMap[kRemembered];
    memcpy(newMap, s_map, sizeof(newMap));
    newMap[i] = 0xFF;
    bool ok = false;
    if (s_nvsOk) {
        char keyed[4] = {'k', (char)('0' + i), 0, 0};
        esp_err_t err = nvs_erase_key(s_nvs, keyed);
        if (err != ESP_OK) {
            ESP_LOGE("rptr", "stored login not forgotten: k erase failed (%d)", (int)err);
        } else {
            ok = true;
            if (from < kRemembered) {
                char legacy[4] = {'e', (char)('0' + from), 0, 0};
                err = nvs_erase_key(s_nvs, legacy);
                // The blob may already be gone; only a real erase error is a failure.
                if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
                    ok = false;
                    ESP_LOGE("rptr", "stored login not forgotten: e erase failed (%d)", (int)err);
                }
            }
            if (ok) {
                writeMetaNoCommit(newConverted, newMap);
                err = nvs_commit(s_nvs);
                if (err != ESP_OK) {
                    ok = false;
                    ESP_LOGE("rptr", "stored login not forgotten: commit failed (%d)", (int)err);
                }
            }
        }
    }
    if (!ok) return false;
    s_mem[i] = rptr::RememberedRecord();
    s_map[i] = 0xFF;
    s_converted = newConverted;
    if (from < kRemembered) {
        s_legacy[from]      = LegacyRecord();
        s_legacyValid[from] = false;
    }
    ESP_LOGI("rptr", "stored login forgotten for \"%s\"", shown);
    return true;
}

// S529 H7: same lock, same one-commit shape. Every k record must erase and the final commit must succeed;
// an absent e/lcv/lmap key is not a failure. The RAM table is cleared only on success.
bool forgetAllPasswords() {
    LinkLock guard;
    bool ok = false;
    if (s_nvsOk) {
        ok = true;
        for (int i = 0; i < kRemembered; ++i) {
            char keyed[4]  = {'k', (char)('0' + i), 0, 0};
            char legacy[4] = {'e', (char)('0' + i), 0, 0};
            esp_err_t err = nvs_erase_key(s_nvs, keyed);
            // S529 sweep 4 #1 (Claude fix): an EMPTY slot has no k key, and NOT_FOUND means "already forgotten".
            // v120 treated it as a failure, so with fewer than four saved logins (the user's device has 2)
            // Forget all could never succeed and left the earlier erases of this loop applied behind a
            // "not forgotten" notice.
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
                ok = false;
                ESP_LOGE("rptr", "not all passwords forgotten: k%d erase failed (%d)", i, (int)err);
                break;
            }
            err = nvs_erase_key(s_nvs, legacy);
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
                ok = false;
                ESP_LOGE("rptr", "not all passwords forgotten: e%d erase failed (%d)", i, (int)err);
                break;
            }
        }
        if (ok) {
            esp_err_t err = nvs_erase_key(s_nvs, "lcv");
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ok = false;
            err = nvs_erase_key(s_nvs, "lmap");
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ok = false;
        }
        if (ok) {
            const esp_err_t err = nvs_commit(s_nvs);
            if (err != ESP_OK) {
                ok = false;
                ESP_LOGE("rptr", "not all passwords forgotten: commit failed (%d)", (int)err);
            }
        }
    }
    if (!ok) return false;
    for (int i = 0; i < kRemembered; ++i) {
        s_mem[i]         = rptr::RememberedRecord();
        s_legacy[i]      = LegacyRecord();
        s_legacyValid[i] = false;
        s_map[i]         = 0xFF;
    }
    s_converted = 0;
    ESP_LOGI("rptr", "all remembered passwords forgotten");
    return true;
}

}  // namespace rptrlink
}  // namespace om
