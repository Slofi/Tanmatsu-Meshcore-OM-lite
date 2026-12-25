// SPDX-License-Identifier: MIT
#include "sd_history.h"

#include <stdio.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"

#include "mc_history.h"
#include "time_source.h"      // S556 A-I3: the wall time on the NotConfirmed Update written back at restore
#include "chrome.h"           // S552 K6: the task-safe one-shot notice
#include "sd_history_notice.h" // S552 K6: the transition rule and its exact words

namespace om {
namespace sdhistory {
namespace {

const char* TAG = "tm/hist";

// The L2 keeps its logs at /omlite/history; ours sit beside the app's own directory so the two never collide on
// a shared card, and the record format is what makes them readable by either device.
constexpr const char* kDir = "/sdcard/om-lite/history";

// How much of a log is read at boot. The ring keeps 64 messages and 64 full-size records are about 13 KB, so
// 32 KB is several times what the ring can hold. It is allocated for the read and freed again rather than parked
// in .bss: internal RAM is the scarce kind on this board, PSRAM is not.
constexpr long kReadBytes = 32 * 1024;

bool g_ready = false;

// S552 K6: a mid-run failure stops SD history, and every later message would be kept only in RAM. Raise the
// one-shot notice on the true -> false transition; subsequent calls see g_ready already false and stay quiet.
void disableMidRun() {
    const bool was_ready = g_ready;
    g_ready = false;
    if (om::ui::sdHistoryStopNeedsNotice(was_ready))
        om::ui::noticeSet(om::ui::kSdHistoryStoppedNotice, 5000);
}

void pathFor(char* out, size_t cap, uint8_t hash, const char* name) {
    char file[64];
    mc::historyFileName(hash, name, file, sizeof(file));
    snprintf(out, cap, "%s/%s", kDir, file);
}

// S513/EST-434: the L2's DM id, dm-<pubkey[0..3] 8 hex>. The name is the thread's identity on the card; only the
// first four bytes of the key fit in it, which is exactly why a restored thread starts with a prefix-only row.
void pathForDm(char* out, size_t cap, const uint8_t pub[32]) {
    snprintf(out, cap, "%s/dm-%02x%02x%02x%02x.log", kDir, pub[0], pub[1], pub[2], pub[3]);
}

// One record appended: open, write, flush, close. The same rule for a message and for a seen point, so a power
// cut costs at most the record being written, and the L2's torn-tail rule drops that one cleanly on the next read.
// S556 D-B1: the full check lives in core/mc_history's historyAppendFile — a full or pulled card reports the
// error at fflush()/fclose(), not at fwrite(), and that failure must reach the caller (and the SD history notice).
bool appendRecord(const char* path, const uint8_t* rec, int n) {
    if (!mc::historyAppendFile(path, rec, n)) {
        ESP_LOGW(TAG, "history: cannot write %s (%d B)", path, n);
        return false;
    }
    return true;
}

// The newest kReadBytes of a log, malloc'd. nullptr means "nothing to read" (no file yet, empty file, no memory):
// one answer for all three, because the caller treats them the same way.
uint8_t* readTail(const char* path, long* out_size) {
    *out_size = 0;
    FILE* f   = fopen(path, "rb");
    if (f == nullptr) return nullptr;   // no history for this channel yet: not an error
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return nullptr;
    }
    const long size = ftell(f);
    if (size <= 0) {
        fclose(f);
        return nullptr;
    }
    // Only the tail is read: the ring keeps 64 messages and the newest ones are at the end of the file.
    const long take = size > kReadBytes ? kReadBytes : size;
    if (fseek(f, size - take, SEEK_SET) != 0) {
        fclose(f);
        return nullptr;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)take);
    if (buf == nullptr) {
        fclose(f);
        ESP_LOGW(TAG, "history: no memory for a %ld-byte read", (long)take);
        return nullptr;
    }
    const size_t got = fread(buf, 1, (size_t)take, f);
    fclose(f);
    if (got == 0) {
        free(buf);
        return nullptr;
    }
    *out_size = (long)got;
    return buf;
}

// Where the first whole record starts in a window taken from the tail (the L2's own resynchronisation rule).
// S556 D-B2: readTail() always reads up to the end of the file, so the window ends at EOF and the L2's torn-tail
// rule applies (history_log.h:1453). Comparing st_size with the tail length turned tornOk off for every log
// bigger than kReadBytes; the rule itself is core/mc_history's historyTailWindowStart, host-tested.
int windowStart(const uint8_t* buf, long size) {
    return mc::historyTailWindowStart(buf, (size_t)size);
}

}  // namespace

bool begin() {
    struct stat st;
    if (stat("/sdcard", &st) != 0) {
        ESP_LOGW(TAG, "history: no card mounted, history stays in RAM");
        g_ready = false;
        return false;
    }
    // mkdir on FATFS creates ONE level, so the parent must exist first. It did not on the first install and the
    // whole feature stayed off with a single console warning (S502, found in the v27 log: "cannot create").
    static const char* kDirs[] = {"/sdcard/om-lite", kDir};
    for (const char* dir : kDirs) {
        if (mkdir(dir, 0777) != 0 && stat(dir, &st) != 0) {
            ESP_LOGW(TAG, "history: cannot create %s (%s); history stays in RAM", dir, strerror(errno));
            g_ready = false;
            return false;
        }
    }
    g_ready = true;
    ESP_LOGI(TAG, "history: ON at %s", kDir);
    return true;
}

bool ready() { return g_ready; }

bool append(uint8_t channel, uint8_t hash, const char* name, const mc::Message& m, uint32_t log_id) {
    if (!g_ready) return false;
    uint8_t   rec[512];
    const int n = mc::historyEncode(m, log_id, rec, (int)sizeof(rec));
    if (n <= 0) {
        ESP_LOGW(TAG, "history: record does not fit (%d)", n);
        return false;
    }
    char path[96];
    pathFor(path, sizeof(path), hash, name);
    if (!appendRecord(path, rec, n)) {
        disableMidRun();   // a card that disappeared mid-run: stop trying on every message
        return false;
    }
    (void)channel;   // the file IS the channel
    return true;
}

// The seen point (the format's Meta record): what makes unread survive a restart. Written only when the value
// changed, so a channel left open does not append a record on every two-second refresh.
bool appendSeen(uint8_t channel, uint8_t hash, const char* name, uint32_t seen_log_id, uint16_t unread) {
    if (!g_ready) return false;
    uint8_t   rec[32];
    const int n = mc::historyEncodeMeta(seen_log_id, unread, rec, (int)sizeof(rec));
    if (n <= 0) return false;
    char path[96];
    pathFor(path, sizeof(path), hash, name);
    (void)channel;
    if (!appendRecord(path, rec, n)) {
        disableMidRun();   // S556 D-B1: a failed seen-point write stops history and raises the notice too
        return false;
    }
    return true;
}

// S556 D-B6: rename a channel's history file(s) on the card to follow a label change. `.log` and any rotated
// `.old` both move; nothing under the old name is not an error (no history written yet). An existing target is
// never overwritten, and a failed second rename rolls the first back, so a false return leaves the card as it was.
bool renameChannel(uint8_t hash, const char* old_name, const char* new_name) {
    const mc::HistoryRenamePlan plan = mc::historyRenamePlan(hash, old_name, new_name);
    if (!plan.needed) return true;   // both labels sanitise to the same file name: nothing to move
    struct stat st;
    if (stat("/sdcard", &st) != 0) {
        ESP_LOGI(TAG, "history: no card mounted; nothing to rename for %s", plan.from);
        return true;   // RAM-only history: there is no file to move, which is not an error
    }
    static const char* kExts[2] = {".log", ".old"};   // the log itself and a rotated file if one is present
    char old_path[2][96];
    char new_path[2][96];
    int  move_n = 0;
    const size_t from_len = strlen(plan.from);
    const size_t base_len = from_len > 4 ? from_len - 4 : from_len;   // without ".log"
    for (int e = 0; e < 2; ++e) {
        char old_base[64];
        char new_base[64];
        snprintf(old_base, sizeof(old_base), "%.*s", (int)base_len, plan.from);
        snprintf(new_base, sizeof(new_base), "%.*s", (int)base_len, plan.to);
        snprintf(old_path[move_n], sizeof(old_path[move_n]), "%s/%s%s", kDir, old_base, kExts[e]);
        snprintf(new_path[move_n], sizeof(new_path[move_n]), "%s/%s%s", kDir, new_base, kExts[e]);
        struct stat ost;
        if (stat(old_path[move_n], &ost) != 0) {
            if (errno == ENOENT) continue;   // no history under the old name: nothing to move
            ESP_LOGW(TAG, "history: cannot inspect %s (%s)", old_path[move_n], strerror(errno));
            return false;
        }
        struct stat nst;
        if (stat(new_path[move_n], &nst) == 0) {
            ESP_LOGW(TAG, "history: cannot rename %s: %s already exists", old_path[move_n], new_path[move_n]);
            return false;   // never overwrite a history file
        }
        ++move_n;
    }
    for (int i = 0; i < move_n; ++i) {
        if (rename(old_path[i], new_path[i]) != 0) {
            ESP_LOGW(TAG, "history: cannot rename %s to %s (%s)", old_path[i], new_path[i], strerror(errno));
            for (int r = i - 1; r >= 0; --r) {
                if (rename(new_path[r], old_path[r]) != 0)
                    ESP_LOGE(TAG, "history: rollback failed for %s (%s)", new_path[r], strerror(errno));
            }
            return false;
        }
        ESP_LOGI(TAG, "history: renamed %s to %s", old_path[i], new_path[i]);
    }
    return true;
}

size_t load(uint8_t channel, uint8_t hash, const char* name, mc::Message* out, size_t max_out,
            uint32_t* out_max_log_id) {
    if (!g_ready || out == nullptr || max_out == 0) return 0;
    char path[96];
    pathFor(path, sizeof(path), hash, name);

    long     size = 0;
    uint8_t* buf  = readTail(path, &size);
    if (buf == nullptr) return 0;

    const int start = windowStart(buf, size);
    if (start < 0) {
        ESP_LOGW(TAG, "history: %s has no readable records in its last %ld bytes", path, (long)size);
        free(buf);
        return 0;
    }
    const size_t n = mc::historyLoad(buf + start, (size_t)size - (size_t)start, channel, out, max_out,
                                     out_max_log_id);
    free(buf);
    ESP_LOGI(TAG, "history: %u message(s) from %s", (unsigned)n, path);
    return n;
}

mc::SeenPoint loadSeen(uint8_t channel, uint8_t hash, const char* name) {
    mc::SeenPoint sp;
    if (!g_ready) return sp;
    char path[96];
    pathFor(path, sizeof(path), hash, name);

    long     size = 0;
    uint8_t* buf  = readTail(path, &size);
    if (buf == nullptr) return sp;

    const int start = windowStart(buf, size);
    if (start >= 0) sp = mc::historyReadSeen(buf + start, (size_t)size - (size_t)start);
    free(buf);
    (void)channel;
    return sp;
}

// --------------------------------------------------------------------------------- DM logs (S513/EST-434)
bool appendDm(const uint8_t pub[32], const mc::DmMessage& m, uint32_t log_id) {
    if (!g_ready || pub == nullptr) return false;
    uint8_t   rec[512];
    const int n = mc::historyEncodeDm(m, log_id, rec, (int)sizeof(rec));
    if (n <= 0) {
        ESP_LOGW(TAG, "history: DM record does not fit (%d)", n);
        return false;
    }
    char path[96];
    pathForDm(path, sizeof(path), pub);
    if (!appendRecord(path, rec, n)) {
        disableMidRun();
        return false;
    }
    return true;
}

size_t loadDm(const uint8_t pub[32], const char* peer_name, mc::DmMessage* out, size_t max_out,
              uint32_t* out_max_log_id, uint32_t* out_downgraded_ids, size_t max_downgraded_ids,
              size_t* out_downgraded_count) {
    if (out_downgraded_count != nullptr) *out_downgraded_count = 0;
    if (!g_ready || pub == nullptr || out == nullptr || max_out == 0) return 0;
    char path[96];
    pathForDm(path, sizeof(path), pub);

    long     size = 0;
    uint8_t* buf  = readTail(path, &size);
    if (buf == nullptr) return 0;
    const int start = windowStart(buf, size);
    if (start < 0) {
        free(buf);
        return 0;
    }
    const size_t n = mc::historyLoadDm(buf + start, (size_t)size - (size_t)start, pub, peer_name, out, max_out,
                                       out_max_log_id, out_downgraded_ids, max_downgraded_ids,
                                       out_downgraded_count);
    free(buf);
    ESP_LOGI(TAG, "history: %u DM(s) from %s", (unsigned)n, path);
    return n;
}

bool appendDmSeen(const uint8_t pub[32], uint32_t seen_log_id, uint16_t unread) {
    if (!g_ready || pub == nullptr) return false;
    uint8_t   rec[32];
    const int n = mc::historyEncodeMeta(seen_log_id, unread, rec, (int)sizeof(rec));
    if (n <= 0) return false;
    char path[96];
    pathForDm(path, sizeof(path), pub);
    if (!appendRecord(path, rec, n)) {
        disableMidRun();   // S556 D-B1: same rule as appendSeen, the DM seen point included
        return false;
    }
    return true;
}

bool appendDmState(const uint8_t pub[32], uint32_t log_id, om::ui::DmState state, uint32_t ack_wall) {
    if (!g_ready || pub == nullptr || log_id == 0) return false;
    uint8_t   rec[64];
    const int n = mc::historyEncodeDmState(log_id, state, ack_wall, rec, (int)sizeof(rec));
    if (n <= 0) return false;
    char path[96];
    pathForDm(path, sizeof(path), pub);
    if (!appendRecord(path, rec, n)) {
        disableMidRun();
        return false;
    }
    return true;
}

mc::SeenPoint loadDmSeen(const uint8_t pub[32]) {
    mc::SeenPoint sp;
    if (!g_ready || pub == nullptr) return sp;
    char path[96];
    pathForDm(path, sizeof(path), pub);
    long     size = 0;
    uint8_t* buf  = readTail(path, &size);
    if (buf == nullptr) return sp;
    const int start = windowStart(buf, size);
    if (start >= 0) sp = mc::historyReadSeen(buf + start, (size_t)size - (size_t)start);
    free(buf);
    return sp;
}

bool deleteDmThread(const uint8_t pub[32]) {
    if (pub == nullptr) return false;
    // S524 r2: g_ready is NOT "the card is gone". A failed write clears it while the card is still mounted
    // (append() above), and returning true then would leave the file in place and bring the thread back at the
    // next boot. The MOUNT is the question, so ask the mount point; only a card that is not there has no file.
    struct stat st;
    if (stat("/sdcard", &st) != 0) {
        ESP_LOGI(TAG, "history: no card mounted; DM thread has no file to delete");
        return true;   // RAM-only history: there is nothing on the card, which is not an error
    }
    char path[96];
    pathForDm(path, sizeof(path), pub);
    if (remove(path) == 0) {
        ESP_LOGI(TAG, "history: deleted DM log %s", path);
        return true;
    }
    if (errno == ENOENT) {
        ESP_LOGI(TAG, "history: DM log %s was already absent", path);
        return true;
    }
    ESP_LOGW(TAG, "history: cannot delete DM log %s (%s)", path, strerror(errno));
    return false;
}

size_t restoreDmThreads(mc::DmRing& ring, mc::ContactStore& contacts) {
    if (!g_ready) return 0;
    DIR* d = opendir(kDir);
    if (d == nullptr) {
        ESP_LOGW(TAG, "history: cannot scan %s (%s)", kDir, strerror(errno));
        return 0;
    }
    static mc::DmMessage loaded[mc::kMaxDms];   // one thread at a time; the main task only, before the radio task
    size_t restored = 0;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        const char* name = e->d_name;
        // Exactly the L2's DM id: dm-<8 hex>.log.
        if (strlen(name) != 15 || strncmp(name, "dm-", 3) != 0 || strcmp(name + 11, ".log") != 0) continue;
        unsigned b0 = 0, b1 = 0, b2 = 0, b3 = 0;
        if (sscanf(name + 3, "%2x%2x%2x%2x", &b0, &b1, &b2, &b3) != 4) continue;

        uint8_t pub[32] = {0};   // prefix only: the file name is all the identity the card keeps
        pub[0] = (uint8_t)b0;
        pub[1] = (uint8_t)b1;
        pub[2] = (uint8_t)b2;
        pub[3] = (uint8_t)b3;
        char label[24];
        snprintf(label, sizeof(label), "%.*s", 8, name + 3);

        // S556 A-I3: historyLoadDm turns an outgoing Sending record into NotConfirmed (no live pending entry
        // after a reboot); collect its log id(s) so the state is written back the same way a live give-up is.
        uint32_t     downgraded[mc::kMaxDms];
        size_t       downgraded_n = 0;
        const size_t n = loadDm(pub, label, loaded, mc::kMaxDms, nullptr, downgraded, mc::kMaxDms, &downgraded_n);
        if (n == 0) continue;
        for (size_t i = 0; i < downgraded_n; ++i) {
            // Silent restore: no sound here (unlike a live dmTick give-up). Best effort, like other state writes.
            (void)appendDmState(pub, downgraded[i], om::ui::DmState::NotConfirmed,
                                (uint32_t)om::time_source::epochNow());
        }
        // The Meta record names the last READ log id. It is read before the messages are pushed: core/mc_history
        // maps that log id onto the seq dmPush gives the records.
        const mc::SeenPoint sp = loadDmSeen(pub);
        // S513/EST-441: this creates a THREAD, never a contact. Four bytes out of a file name are not a key: v41
        // upserted them, and that invented row was then used for the shared secret and as the only RX candidate —
        // a DM ERA-3 could not open, and a MAC that could not match its real frames. The thread keeps its prefix
        // (named from its own records) until a verified advert rebinds it, or until a full-key row already in the
        // table matches the prefix uniquely.
        mc::RestoredDm r;
        (void)mc::dmRestoreThread(ring, contacts, pub, loaded, n, sp, &r);
        restored++;
        ESP_LOGI(TAG, "history: restored DM thread %s (%u message(s), %s%s)", r.label, (unsigned)r.messages,
                 r.seen_found ? "with a seen point" : "no seen point",
                 r.rebound ? ", bound to a known contact" : ", waiting for its advert");
    }
    closedir(d);
    return restored;
}

}  // namespace sdhistory
}  // namespace om
