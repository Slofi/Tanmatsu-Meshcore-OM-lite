// SPDX-License-Identifier: MIT
// RPTR part 1's device glue: see rptr_link.h. Every frame is handed to the radio task; nothing here transmits.
#include "rptr_link.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <string.h>

#include "mc_identity.h"
#include "mc_link.h"
#include "rptr_wire.h"
#include "dm_send.h"       // S514 (Claude): dmOpenPath, for a reply that comes back as a PATH
#include "time_source.h"   // S514 (Claude): the request timestamp is epoch seconds, as upstream

namespace om {
namespace rptrlink {
namespace {

// The L2 takes upstream's airtime estimate. This path has no packet-size model, so it uses the L2's own STATUS
// FLOOR as the estimate: a login waits 8 + 2.5 s, a status request 8 s. Slower than a perfect estimate, never
// shorter than an answer that is on its way (EST-364's lesson on the L2).
constexpr uint32_t kEstimateMs = 8000;
constexpr int kRemembered = 4;
constexpr uint32_t kRememberedMagic = 0x52505431;   // "RPT1"

struct Remembered {
    uint32_t magic;
    char     name[rptr::kNameMax + 1];
    char     password[rptr::kPasswordMax + 1];
};

SemaphoreHandle_t s_lock = nullptr;
rptr::FoundList   s_found;
rptr::LoginMachine s_login;
rptr::Status      s_status;
uint32_t          s_statusSerial = 0;
bool              s_statusPending = false;
// S526 v104 (Claude): the automatic lines (clock sync, the read ladder) wait until this login's status request has
// gone out AND answered or timed out. Glass/console 2026-11-29: the first `clock sync` after BOTH logins to Argus got
// no answer, because it and the status request went on the air back to back (15:31:08, 15:44:42) and the line's
// answer was lost while we were still transmitting the second frame; a hand-sent `clock sync` later answered at once.
bool              s_statusAsked = false;
// S526 v104: this session's login password, RAM only, never logged, cleared at logout. Needed for one thing: a
// repeater whose CLI over the air wants `password <old> <new>` (the rc-collector fork, CommonCLI.cpp:331-347).
char              s_sessionPassword[rptr::kPasswordMax + 1] = "";
bool              s_pwTwoArg = false;   // the password line in flight is the <old> <new> form
uint32_t          s_statusSentMs = 0;
uint32_t          s_statusDeadlineMs = 0;
// S526 rG (1a/1c): the number of type-2 contacts seen by the last merge (the header's total) and the last
// summary's N, so "rptr: list full: N ..." is printed ONLY when N changes, not on every 2 s pass.
int               s_contactRepeaters = 0;
int               s_missingLogged = -1;

// S527 rA: the Map's PING slot. Deliberately separate from the session above: pingStart() never writes
// s_haveTarget/s_targetKey/s_targetSecret/s_login/s_status. One ping at a time (s_ping.pending).
PingState s_ping;
uint32_t  s_pingSerial = 0;

// EST-470: part 2a's settings. ONE CLI line in flight, one read ladder, one last answer for the glass.
rptr::Settings    s_settings;
uint32_t          s_settingsSerial = 0;
rptr::CliPending  s_cli;
int               s_readStep = 0;          // next line of the read ladder
int               s_readStop = 0;          // where this pass stops (the whole ladder, or one row after a change)
// S528 v113/v116: the REGIONS section's own FOUR-line ladder (allowed, denied, default, tree), kept out of
// the login ladder so a login still reads eight lines. A flood switch re-reads just the two lists; a default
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

Remembered s_mem[kRemembered];
bool       s_remember = true;
nvs_handle_t s_nvs = 0;
bool         s_nvsOk = false;

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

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

int findRemembered(const char* name) {
    if (name == nullptr || name[0] == '\0') return -1;
    for (int i = 0; i < kRemembered; ++i) {
        if (s_mem[i].magic == kRememberedMagic && strcmp(s_mem[i].name, name) == 0) return i;
    }
    return -1;
}

void loadRemembered() {
    for (int i = 0; i < kRemembered; ++i) s_mem[i] = Remembered();
    s_remember = true;
    s_nvsOk = nvs_open("mcrp", NVS_READWRITE, &s_nvs) == ESP_OK;
    if (!s_nvsOk) return;
    uint8_t rem = 1;   // the L2's default: On
    if (nvs_get_u8(s_nvs, "rem", &rem) == ESP_OK) s_remember = (rem != 0);
    for (int i = 0; i < kRemembered; ++i) {
        char key[4] = {'e', (char)('0' + i), 0, 0};
        Remembered r;
        size_t len = sizeof(r);
        if (nvs_get_blob(s_nvs, key, &r, &len) != ESP_OK || len != sizeof(r)) continue;
        if (r.magic != kRememberedMagic || r.name[0] == '\0') continue;
        r.name[rptr::kNameMax] = '\0';
        r.password[rptr::kPasswordMax] = '\0';
        s_mem[i] = r;
    }
}

void saveRemembered(int i) {
    if (!s_nvsOk) return;
    char key[4] = {'e', (char)('0' + i), 0, 0};
    s_mem[i].magic = kRememberedMagic;
    nvs_set_blob(s_nvs, key, &s_mem[i], sizeof(Remembered));
    nvs_commit(s_nvs);
}

void rememberPassword(const char* name, const char* password) {
    if (!s_remember || name == nullptr || name[0] == '\0' || password == nullptr || password[0] == '\0')
        return;
    int slot = findRemembered(name);
    if (slot < 0) {
        slot = 0;
        for (int i = 0; i < kRemembered; ++i) {
            if (s_mem[i].magic != kRememberedMagic) {
                slot = i;
                break;
            }
        }
    }
    s_mem[slot] = Remembered();
    snprintf(s_mem[slot].name, sizeof(s_mem[slot].name), "%s", name);
    snprintf(s_mem[slot].password, sizeof(s_mem[slot].password), "%s", password);
    saveRemembered(slot);
    ESP_LOGI("rptr", "password remembered for this repeater (never printed)");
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
                                    sizeof(frame));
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

// S527 rA: a parsed status answer becomes the ping slot's result. The caller has already proved the packet
// opened with the ping secret and parsed; this only stores it, notes the node as heard this boot, and logs the
// ONE answer line (name prefix + rtt + uptime, never a key).
bool notePingAnswered(const uint8_t key[meshcore::kPubKeyBytes], const rptr::Status& st,
                      const meshcore::View& pkt, int signal_dbm) {
    char     name[40];
    uint32_t rtt = 0;
    uint32_t up  = 0;
    lock();
    if (!s_ping.pending) {
        unlock();
        return false;
    }
    const uint32_t at = nowMs();
    rtt = at - s_ping.sent_ms;
    s_ping.status      = st;
    s_ping.status.atMs = at;
    s_ping.status.rttMs = rtt;
    s_ping.status.haveRtt = true;
    s_ping.pending    = false;
    s_ping.answered   = true;
    s_ping.timed_out  = false;
    s_ping.cancelled  = false;
    s_ping.hops       = (uint8_t)pkt.hash_count;
    s_ping.hash_size  = (uint8_t)(pkt.hash_count > 0 ? pkt.hash_size : 0);
    s_ping.signal_dbm = (signal_dbm >= -128 && signal_dbm <= 127) ? (int8_t)signal_dbm : (int8_t)0;
    s_ping.have_signal = signal_dbm != 0;
    s_ping.rtt_ms     = rtt;
    s_ping.have_rtt   = true;
    s_ping.fp         = meshcore::frameFingerprint(pkt);
    snprintf(name, sizeof(name), "%s", s_ping.name);
    up = st.uptimeSec;
    ++s_pingSerial;
    unlock();

    // The RESPONSE/PATH from this repeater's FULL key is a packet verified from the air this boot.
    {
        mc::StoreLock l;
        mc::contactsNoteBootHeard(mc::contacts(), key, at);
    }
    ESP_LOGI("rptr", "ping %.20s: answer rtt %lu ms, up %lu s", name, (unsigned long)rtt,
             (unsigned long)up);
    return true;
}

}  // namespace

void begin() {
    lockInit();
    loadRemembered();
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
    if (s_statusPending && (int32_t)(nowMs() - s_statusDeadlineMs) >= 0) {
        s_statusPending = false;   // one honest "no answer yet" on the page; r tries again
        ESP_LOGW("rptr", "status: no answer within %lu ms", (unsigned long)(s_statusDeadlineMs - s_statusSentMs));
    }
    // S527 rA: the map ping's own deadline. It touches nothing of the session's status slot.
    if (s_ping.pending && (int32_t)(nowMs() - s_ping.deadline_ms) >= 0) {
        s_ping.pending   = false;
        s_ping.timed_out = true;
        s_ping.have_rtt  = false;
        ++s_pingSerial;
        ESP_LOGI("rptr", "ping %.20s: no status reply within %lu ms", s_ping.name,
                 (unsigned long)(s_ping.deadline_ms - s_ping.sent_ms));
    }
    // EST-470 item 4 / S516 (EST-474): ONE line at a time. A lost answer changes NOTHING on the repeater's side,
    // so the row keeps the value it was READ as. S516 adds the late window: a line that meets its deadline stays
    // in its slot for one more deadline, which HOLDS the next line and lets a slow answer land on the row that
    // asked (the model owns that rule; this loop only feeds it time). The held line goes out on the pass where the
    // window closes with nothing - or on the next pass after a late answer clears the slot.
    const uint32_t now = nowMs();
    const uint32_t cli_est_ms = s_cli.used ? (s_cli.deadlineMs - s_cli.sentMs) : 0;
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
    }
    // EST-470: `clock sync` goes out once per login, BEFORE the reads (OM sends it automatically too). Skipped
    // while our own clock is not real: the repeater would only answer "ERR: clock cannot go backwards".
    const bool status_clear = s_statusAsked && !s_statusPending;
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
                                      path_len == 0xFF ? nullptr : path, path_len, frame, sizeof(frame));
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
    s_statusPending = false;
    // EST-470: a login to a repeater starts with NOTHING read, so every settings row shows "…" until its own
    // answer arrives; the read ladder starts as soon as the login succeeds.
    s_settings.reset();
    ++s_settingsSerial;
    s_cli.clear();
    s_readStep = 0;
    s_readStop = 0;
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
    s_statusPending = false;
    s_settings.reset();
    ++s_settingsSerial;
    s_cli.clear();
    s_readStep = 0;
    s_readStop = 0;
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

bool statusRequest() {
    lock();
    s_statusAsked = true;   // S526 v104: asked (queued or not): the automatic lines may follow once it settles
    if (!s_haveTarget || !s_login.loggedIn()) {
        unlock();
        return false;
    }
    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) {
        unlock();
        return false;
    }
    const uint32_t tag = uniqueTimestamp();   // the request's timestamp: must be newer than the last (see above)
    uint8_t frame[128];
    const size_t n = rptr::buildStatusRequest(self, s_targetKey, s_targetSecret, tag, esp_random(),
                                              s_targetPathLen == 0xFF ? nullptr : s_targetPath,
                                              s_targetPathLen, frame, sizeof(frame));
    if (n == 0) {
        unlock();
        return false;
    }
    const bool queued = mc::queueRptrFrame(frame, n);
    if (queued) {
        s_statusPending = true;
        s_statusSentMs = nowMs();
        s_statusDeadlineMs = s_statusSentMs + rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs);
    }
    unlock();
    if (queued) ESP_LOGI("rptr", "status request queued");
    return queued;
}

// S527 rA: a status request that does NOT log in and does NOT touch the RPTR session. Upstream matches a REQ
// only against the repeater's ACL, and this device enters that ACL only by a login at some earlier time; the
// sheet's timeout text says exactly that. Route: DIRECT when the contact has a known out_path, else FLOOD, the
// same rule buildStatusRequest's callers already use.
bool pingStart(const uint8_t pub[meshcore::kPubKeyBytes], const char* name) {
    if (pub == nullptr) return false;
    lock();
    if (s_ping.pending) {
        unlock();
        return false;   // one at a time; the page says "Ping already running"
    }
    unlock();

    meshcore::Identity self;
    if (!mc::selfIdentity(&self)) return false;
    uint8_t secret[meshcore::kSecretBytes];
    if (!meshcore::identitySharedSecret(self, pub, secret)) return false;

    uint8_t path[meshcore::kMaxPath];
    uint8_t path_len = 0xFF;
    {
        mc::StoreLock l;
        const mc::Contact* c = contactForKey(pub);
        if (c != nullptr && c->out_path_len != mc::kOutPathUnknown) {
            path_len           = c->out_path_len;
            const size_t bytes = (size_t)(path_len & 63) * (size_t)((path_len >> 6) + 1);
            if (bytes > 0) memcpy(path, c->out_path, bytes);
        }
    }

    uint8_t      frame[128];
    const size_t n = rptr::buildStatusRequest(self, pub, secret, uniqueTimestamp(), esp_random(),
                                              path_len == 0xFF ? nullptr : path, path_len, frame,
                                              sizeof(frame));
    if (n == 0) return false;

    lock();
    s_ping = PingState();
    memcpy(s_ping.key, pub, sizeof(s_ping.key));
    memcpy(s_ping.secret, secret, sizeof(s_ping.secret));
    snprintf(s_ping.name, sizeof(s_ping.name), "%s", name != nullptr && name[0] != '\0' ? name : "repeater");
    s_ping.sent_ms     = nowMs();
    s_ping.deadline_ms = s_ping.sent_ms + rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs);
    s_ping.pending     = true;
    ++s_pingSerial;
    const char* route = path_len == 0xFF ? "flood" : "direct";
    char        shown[40];
    snprintf(shown, sizeof(shown), "%s", s_ping.name);
    unlock();

    if (!mc::queueRptrFrame(frame, n)) {
        lock();
        s_ping.pending = false;
        ++s_pingSerial;
        unlock();
        return false;
    }
    ESP_LOGI("rptr", "ping %.20s: sent (%s, deadline %lu ms)", shown, route,
             (unsigned long)rptr::requestDeadlineMs(kEstimateMs, 0, rptr::kStatusMinMs));
    return true;
}

bool pingActive() {
    lock();
    const bool on = s_ping.pending;
    unlock();
    return on;
}

void pingCancel() {
    lock();
    if (s_ping.pending) {
        s_ping.pending   = false;
        s_ping.cancelled = true;   // one quiet late-answer log is still allowed
        ++s_pingSerial;
        ESP_LOGI("rptr", "ping %.20s: stopped waiting", s_ping.name);
    }
    unlock();
}

uint32_t pingSerial() {
    lock();
    const uint32_t s = s_pingSerial;
    unlock();
    return s;
}

const PingState& ping() { return s_ping; }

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

    // ---- S527 rA: the PING slot is offered FIRST. It only consumes a packet that really parses as a status
    // answer, so a LOGIN answer sealed for the same key still reaches the session. `routePingReply` is the
    // host-tested rule; the two real proofs (opens with the ping secret, parses as status) are made here.
    bool    ping_pending   = false;
    bool    ping_cancelled = false;
    uint8_t ping_key[rptr::kPubKeyBytes] = {};
    uint8_t ping_secret[meshcore::kSecretBytes] = {};
    lock();
    ping_pending   = s_ping.pending;
    ping_cancelled = s_ping.cancelled;
    memcpy(ping_key, s_ping.key, sizeof(ping_key));
    memcpy(ping_secret, s_ping.secret, sizeof(ping_secret));
    unlock();
    if ((ping_pending || ping_cancelled) && pkt.payload_len >= 2 && pkt.payload[1] == ping_key[0]) {
        uint8_t plain[meshcore::kMaxPayload];
        size_t  plain_len = 0;
        if (rptr::openResponse(self, ping_key, ping_secret, pkt, plain, sizeof(plain), &plain_len)) {
            rptr::Status st;
            if (rptr::parseStatusAnswer(plain, plain_len, &st)) {
                if (ping_pending && notePingAnswered(ping_key, st, pkt, signal_dbm)) return true;
                if (ping_cancelled) {
                    // Esc closed the sheet: drop it quietly, ONE line, and let the session have its chance.
                    lock();
                    s_ping.cancelled = false;
                    ++s_pingSerial;
                    unlock();
                    ESP_LOGI("rptr", "ping: late answer after Esc dropped");
                }
            }
        }
    }

    // ---- the session's own slot, unchanged.
    lock();
    const bool login_busy = s_login.busy();
    const bool status_pending = s_statusPending;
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
            rememberPassword(s_target, s_pendingPassword);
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
        st.atMs = nowMs();
        st.rttMs = st.atMs - s_statusSentMs;
        st.haveRtt = true;
        st.fwLevel = s_login.answer.fwLevel;
        st.clock = s_login.answer.clock;
        st.clockValid = s_login.answer.clockValid;
        s_status = st;
        s_statusPending = false;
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

    // ---- S527 rA: the PING slot gets the first look at a PATH too. A flooded ping is answered exactly like a
    // flooded login (MyMesh.cpp:602-606: a PATH whose extra is the RESPONSE). Only a parseable status answer
    // is consumed, so the session's login reply cannot be swallowed.
    bool    ping_pending   = false;
    bool    ping_cancelled = false;
    uint8_t ping_key[rptr::kPubKeyBytes] = {};
    lock();
    ping_pending   = s_ping.pending;
    ping_cancelled = s_ping.cancelled;
    memcpy(ping_key, s_ping.key, sizeof(ping_key));
    unlock();
    if ((ping_pending || ping_cancelled) && pkt.payload_len >= 2 && pkt.payload[1] == ping_key[0]) {
        p = meshcore::DmPath{};
        if (meshcore::dmOpenPath(self, pkt, ping_key, 1, &p) && p.extra_type == rptr::kTypeResponse) {
            rptr::Status st;
            if (rptr::parseStatusAnswer(p.extra, p.extra_len, &st)) {
                if (ping_pending && notePingAnswered(ping_key, st, pkt, signal_dbm)) return true;
                if (ping_cancelled) {
                    lock();
                    s_ping.cancelled = false;
                    ++s_pingSerial;
                    unlock();
                    ESP_LOGI("rptr", "ping: late PATH answer after Esc dropped");
                }
            }
        }
    }

    // ---- the session's own PATH, unchanged.
    lock();
    const bool login_busy     = s_login.busy();
    const bool status_pending = s_statusPending;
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

bool settingsReadStart(bool all) {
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
    // S528 v113: `r` reads all means the REGIONS four lines too, at the END of this ladder. A login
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
    const bool held = s_cli.used;
    unlock();
    ESP_LOGI("rptr", "regions: reading allowed, denied, default and the tree%s", held ? " (after the line in flight)" : "");
    return true;
}

bool settingsSend(const char* line, int row, bool is_read, const char* second) {
    lock();
    const bool sent = sendCliLocked(line, row, is_read, nowMs());
    if (sent) {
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
            if (pw_ok && s_remember && findRemembered(s_target) >= 0) rememberPassword(s_target, new_pw);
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
bool statusPending() { return s_statusPending; }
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
        if (s_mem[i].magic == kRememberedMagic) ++n;
    return n;
}

bool hasRemembered(const char* name) { return findRemembered(name) >= 0; }

bool passwordFor(const char* name, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return false;
    out[0] = '\0';
    const int i = findRemembered(name);
    if (i < 0) return false;
    snprintf(out, cap, "%s", s_mem[i].password);
    return out[0] != '\0';
}

// S526 rE: `r` on the RPTR list. Forget THIS repeater's remembered login only; the contact (and the row) stay.
bool forgetPassword(const char* name) {
    const int i = findRemembered(name);
    if (i < 0) return false;
    s_mem[i] = Remembered();   // the password is gone from RAM before NVS is touched
    if (s_nvsOk) {
        char key[4] = {'e', (char)('0' + i), 0, 0};
        nvs_erase_key(s_nvs, key);
        nvs_commit(s_nvs);
    }
    ESP_LOGI("rptr", "stored login forgotten for \"%s\"", name);
    return true;
}

bool forgetAllPasswords() {
    for (int i = 0; i < kRemembered; ++i) s_mem[i] = Remembered();
    if (s_nvsOk) {
        for (int i = 0; i < kRemembered; ++i) {
            char key[4] = {'e', (char)('0' + i), 0, 0};
            nvs_erase_key(s_nvs, key);
        }
        nvs_commit(s_nvs);
    }
    ESP_LOGI("rptr", "all remembered passwords forgotten");
    return true;
}

}  // namespace rptrlink
}  // namespace om
