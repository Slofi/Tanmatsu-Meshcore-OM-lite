// SPDX-License-Identifier: MIT
#include "mc_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace om {
namespace mc {
namespace {

void copyTrunc(char* dst, size_t n, const char* src) {
    if (n == 0) return;
    size_t i = 0;
    if (src != nullptr) {
        for (; i + 1 < n && src[i] != '\0'; i++) dst[i] = src[i];
    }
    dst[i] = '\0';
}

// The default is the host's malloc: the device replaces both with the PSRAM pair in main/mc_link.cpp BEFORE the
// long-lived store is constructed. Nothing else in core/ allocates (the counted allocator is the app's, this is
// the core's one fixed table).
ContactMemAlloc g_alloc = nullptr;
ContactMemFree  g_free  = nullptr;

void* defaultAlloc(size_t bytes) { return malloc(bytes); }

// S515/EST-463: the merge sort's own scratch. A file-scope array, never a stack frame: 8 KB of .bss is cheap and
// a 2,000-entry array on a task stack is not. contactsOrder() is not re-entrant, and it is called under the
// store lock by the one page that draws the list.
int g_order_scratch[kMaxNodes];

// 0 = favourites, 1 = fresh, 2 = the rest — the three passes v58 ran, as one key.
int orderGroup(const Contact& c) { return c.favourite ? 0 : (c.fresh ? 1 : 2); }

bool orderComesFirst(const ContactStore& s, int a, int b) {
    const int ga = orderGroup(s.c[a]);
    const int gb = orderGroup(s.c[b]);
    if (ga != gb) return ga < gb;
    if (s.c[a].heard_at != s.c[b].heard_at) return s.c[a].heard_at > s.c[b].heard_at;
    return a < b;   // stable: the store order breaks a tie, so two equal rows never swap
}

}  // namespace

void setContactAlloc(ContactMemAlloc alloc_fn, ContactMemFree free_fn) {
    g_alloc = alloc_fn;
    g_free  = free_fn;
}

size_t contactsTableBytes() { return kMaxNodes * sizeof(Contact); }

namespace {

void releaseTable(Contact* p) {
    if (p == nullptr) return;
    if (g_free != nullptr) g_free(p);
    else free(p);
}

// S524: the message pools use the SAME allocator hook as the contact table (PSRAM on the device, malloc on the
// host). They are allocated by their constructors, never a static array: main/mc_link.cpp installs the hook before
// its globals are built (NodeTableInstaller is declared above g_messages).
void* poolAlloc(size_t bytes) {
    ContactMemAlloc fn = g_alloc != nullptr ? g_alloc : &defaultAlloc;
    return fn(bytes);
}

void poolRelease(void* p) {
    if (p == nullptr) return;
    if (g_free != nullptr) g_free(p);
    else free(p);
}

}  // namespace

ContactStore::ContactStore() {
    ContactMemAlloc fn = g_alloc != nullptr ? g_alloc : &defaultAlloc;
    c   = static_cast<Contact*>(fn(kMaxNodes * sizeof(Contact)));
    cap = (c != nullptr) ? kMaxNodes : 0;
    count = 0;
}

ContactStore::ContactStore(const ContactStore& o) : ContactStore() {
    const size_t n = (o.count < cap) ? o.count : cap;
    if (c != nullptr && o.c != nullptr) {
        for (size_t i = 0; i < n; i++) c[i] = o.c[i];
    }
    count = n;
    serial = o.serial;
}

ContactStore& ContactStore::operator=(const ContactStore& o) {
    if (this == &o) return *this;
    const size_t n = (o.count < cap) ? o.count : cap;
    if (c != nullptr && o.c != nullptr) {
        for (size_t i = 0; i < n; i++) c[i] = o.c[i];
    }
    count = n;
    serial = o.serial;
    return *this;
}

ContactStore::~ContactStore() {
    releaseTable(c);
    c     = nullptr;
    cap   = 0;
    count = 0;
}

int contactsFind(const ContactStore& s, const uint8_t pub[32]) {
    if (pub == nullptr || s.c == nullptr) return -1;
    for (size_t i = 0; i < s.count; i++) {
        if (memcmp(s.c[i].pub, pub, sizeof(s.c[i].pub)) == 0) return (int)i;
    }
    return -1;
}

bool contactAdvertNewer(const ContactStore& s, const uint8_t pub[32], uint32_t remote_ts) {
    const int idx = contactsFind(s, pub);
    return idx < 0 || remote_ts > s.c[idx].remote_ts;
}

// S556 A-B8: append a plain marker so a failed channel line can never look like a sent one. If the buffer cannot
// hold even the marker, the text is cut rather than overflowing.
void channelFailedLineText(char* out, size_t cap, const char* text) {
    if (out == nullptr || cap == 0) return;
    const char* const t    = text != nullptr ? text : "";
    const char* const tail = " (not sent)";
    const size_t      tail_len = strlen(tail);
    if (cap <= tail_len + 1) {
        snprintf(out, cap, "%s", t);
        return;
    }
    const size_t max_text = cap - tail_len - 1;
    snprintf(out, cap, "%.*s%s", (int)max_text, t, tail);
}

// S556 A-B8: the notice for a failed channel text. A split part carries the splitter's "[i/N] " prefix, so the
// notice can name it ("Part 2/4 not sent"); anything else says "Message NOT sent". No em dash, plain words.
void channelFailedNoticeText(char* out, size_t cap, const char* text) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (text != nullptr && text[0] == '[') {
        const char* p = text + 1;
        int         part = 0;
        int         digits = 0;
        while (*p >= '0' && *p <= '9' && digits < 3) {
            part = part * 10 + (*p - '0');
            ++p;
            ++digits;
        }
        if (digits > 0 && *p == '/') {
            ++p;
            int total = 0;
            int tdigits = 0;
            while (*p >= '0' && *p <= '9' && tdigits < 3) {
                total = total * 10 + (*p - '0');
                ++p;
                ++tdigits;
            }
            if (tdigits > 0 && *p == ']' && p[1] == ' ' && part >= 1 && total >= part) {
                snprintf(out, cap, "Part %d/%d not sent", part, total);
                return;
            }
        }
    }
    snprintf(out, cap, "Message NOT sent");
}

int contactsUpsert(ContactStore& s, const uint8_t pub[32], const char* name, uint8_t type, uint8_t path_len,
                   uint32_t remote_ts, uint32_t heard_at, int rssi, int snr_x10, bool has_position,
                   int32_t lat_e6, int32_t lon_e6, int signal_dbm) {
    if (pub == nullptr || s.c == nullptr) return -1;
    int idx = contactsFind(s, pub);
    // S556 A-B1: MeshCore rejects an advert that is not NEWER than the stored one (replay protection,
    // BaseChatMesh.cpp:131-137: `if (timestamp <= from->last_advert_timestamp) return;`). It must change NOTHING:
    // name, position, timestamp and last-heard stay as the newer advert set them. The insert branch below is
    // untouched, so a new key is always accepted whatever its timestamp.
    if (idx >= 0 && remote_ts <= s.c[idx].remote_ts) return idx;
    if (idx < 0) {
        if (s.count >= s.cap) return -1;   // full: a new node is dropped, an OLD one is not overwritten
        idx = (int)s.count++;
        s.c[idx] = Contact{};   // a reused slot must not inherit a stale route or flag
        memcpy(s.c[idx].pub, pub, sizeof(s.c[idx].pub));
        s.c[idx].out_path_len = kOutPathUnknown;
        s.c[idx].dm_log_next  = 1;
        s.c[idx].favourite = false;
        // S515/EST-461: NEW. This is the only place a row is born, and every caller of this function is the
        // verified-advert path (mc_link's kTypeAdvert branch), so "inserted here" IS "first verified advert of a
        // key that was not in the table". A restore from NVS/SD decodes the stored flag instead.
        s.c[idx].fresh = true;
        // S515/EST-463: an advert NEVER promotes a node into the radio by itself (Filip: "nothing goes into the
        // radio automatically"). node_table.h's advertInArchive() is the only code that may flip this on an
        // insert, and only when the user set "Add heard nodes to the radio" to Clients/All.
        s.c[idx].in_radio = false;
        // S516/EST-476: a row is born SAVED; advertInArchive() marks it session-only when the Save setting is
        // Off. A reused slot must never inherit the previous node's session-only mark.
        s.c[idx].session_only = false;
    }
    Contact& c = s.c[idx];
    // A name that arrives empty must not erase the one we already have (an app_data without the name mask).
    if (name != nullptr && name[0] != '\0') copyTrunc(c.name, sizeof(c.name), name);
    // The same rule for the position: an advert that carries none must not wipe a known one.
    if (has_position) {
        c.has_position = true;
        c.lat_e6       = lat_e6;
        c.lon_e6       = lon_e6;
    }
    c.type     = type;
    c.path_len = path_len;
    c.remote_ts = remote_ts;
    c.heard_at  = heard_at;
    c.rssi      = (int16_t)rssi;
    c.snr_x10   = (int16_t)snr_x10;
    // S525: the exact receive signal in dBm (RAM only; 0 when the caller has no stats).
    c.signal_dbm = (int16_t)signal_dbm;
    s.serial++;   // S530 P5: an insert can make an old DM count as unread
    return idx;
}

size_t contactsOrder(const ContactStore& s, int* out, size_t max_out) {
    if (out == nullptr || s.c == nullptr) return 0;
    const size_t n = s.count < s.cap ? s.count : s.cap;
    if (n == 0) return 0;
    // S515/EST-463: index the live rows, then one stable bottom-up merge sort (O(n log n)).
    for (size_t i = 0; i < n; i++) g_order_scratch[i] = (int)i;
    int* a = g_order_scratch;
    // `out` is the second buffer when it is large enough, so the sort needs no third 8 KB array. A caller that
    // wants fewer rows than the table holds still needs a globally sorted head, so it is sorted in the scratch
    // and only the head is copied out.
    const bool out_is_buffer = max_out >= n;
    if (!out_is_buffer) {
        for (size_t i = 1; i < n; i++) {
            const int key = a[i];
            size_t    j   = i;
            while (j > 0 && orderComesFirst(s, key, a[j - 1])) {
                a[j] = a[j - 1];
                j--;
            }
            a[j] = key;
        }
        const size_t take = max_out < n ? max_out : n;
        for (size_t i = 0; i < take; i++) out[i] = a[i];
        return take;
    }
    int* b = out;
    for (size_t width = 1; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * width) {
            const size_t mid = (lo + width < n) ? lo + width : n;
            const size_t hi  = (lo + 2 * width < n) ? lo + 2 * width : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) b[k++] = orderComesFirst(s, a[j], a[i]) ? a[j++] : a[i++];
            while (i < mid) b[k++] = a[i++];
            while (j < hi) b[k++] = a[j++];
        }
        int* t = a;
        a      = b;
        b      = t;
    }
    // `a` is the sorted run; copy it into the caller's buffer (it is `out` itself when the merge ended there).
    if (a != out) {
        const size_t take = max_out < n ? max_out : n;
        for (size_t i = 0; i < take; i++) out[i] = a[i];
        return take;
    }
    return n;
}

size_t contactsFreshCount(const ContactStore& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.count; i++)
        if (s.c[i].fresh) n++;
    return n;
}

size_t contactsHeardWithin(const ContactStore& s, uint32_t now, uint32_t window_s) {
    size_t n = 0;
    for (size_t i = 0; i < s.count; i++) {
        if (s.c[i].heard_at <= now && now - s.c[i].heard_at <= window_s) n++;
    }
    return n;
}

// S527 rA: RAM-only "heard from the air this boot". 0 is the sentinel, so a caller whose monotonic clock is
// still under a millisecond stores 1 rather than making a just-heard node look unheard.
bool contactsNoteBootHeard(ContactStore& s, const uint8_t pub[32], uint32_t now_ms) {
    const int idx = contactsFind(s, pub);
    if (idx < 0) return false;
    s.c[idx].boot_heard_ms = now_ms == 0 ? 1u : now_ms;
    return true;
}

bool contactsNoteBootHeardByName(ContactStore& s, const char* name, uint32_t now_ms) {
    if (s.c == nullptr || name == nullptr || name[0] == '\0') return false;
    const size_t live  = s.count < s.cap ? s.count : s.cap;
    int          found = -1;
    for (size_t i = 0; i < live; i++) {
        if (strncmp(s.c[i].name, name, sizeof(s.c[i].name)) != 0) continue;
        if (found >= 0) return false;   // two rows with this name: not unique, mark neither
        found = (int)i;
    }
    if (found < 0) return false;
    s.c[found].boot_heard_ms = now_ms == 0 ? 1u : now_ms;
    return true;
}

bool contactsNoteBootHeardRepeaterHash(ContactStore& s, const uint8_t* hash, uint8_t hash_size, uint32_t now_ms) {
    if (s.c == nullptr || hash == nullptr || hash_size < 1 || hash_size > 3) return false;
    const size_t live  = s.count < s.cap ? s.count : s.cap;
    int          found = -1;
    for (size_t i = 0; i < live; i++) {
        if (s.c[i].type != 2) continue;   // repeaters only: a client never appears in a path
        if (memcmp(s.c[i].pub, hash, hash_size) != 0) continue;
        if (found >= 0) return false;     // ambiguous hash: mark neither
        found = (int)i;
    }
    if (found < 0) return false;
    s.c[found].boot_heard_ms = now_ms == 0 ? 1u : now_ms;
    return true;
}

size_t contactsBootHeardCount(const ContactStore& s) {
    if (s.c == nullptr) return 0;
    const size_t live = s.count < s.cap ? s.count : s.cap;
    size_t       n    = 0;
    for (size_t i = 0; i < live; i++)
        if (s.c[i].boot_heard_ms != 0) n++;
    return n;
}

size_t contactsBootHeardOrder(const ContactStore& s, int* out, size_t max_out) {
    if (out == nullptr || s.c == nullptr || max_out == 0) return 0;
    const size_t live = s.count < s.cap ? s.count : s.cap;
    size_t       n    = 0;
    // The seen-this-boot rows only. g_order_scratch is this file's one sort scratch and is not re-entered:
    // contactsOrder and this function are both called from the main task.
    for (size_t i = 0; i < live; i++) {
        if (s.c[i].boot_heard_ms != 0) g_order_scratch[n++] = (int)i;
    }
    // Newest first; equal millis keep the store order (stable insertion sort).
    for (size_t i = 1; i < n; i++) {
        const int key = g_order_scratch[i];
        size_t    j   = i;
        while (j > 0 && s.c[g_order_scratch[j - 1]].boot_heard_ms < s.c[key].boot_heard_ms) {
            g_order_scratch[j] = g_order_scratch[j - 1];
            j--;
        }
        g_order_scratch[j] = key;
    }
    const size_t take = n < max_out ? n : max_out;
    for (size_t i = 0; i < take; i++) out[i] = g_order_scratch[i];
    return take;
}

// ---- S513/EST-441: no contact without a full key ------------------------------------------------------------
bool contactKeyIncomplete(const uint8_t pub[32]) {
    if (pub == nullptr) return true;
    for (size_t i = 4; i < 32; i++) {
        if (pub[i] != 0) return false;
    }
    return true;
}

size_t contactsDropIncomplete(ContactStore& s) {
    size_t kept    = 0;
    size_t dropped = 0;
    for (size_t i = 0; i < s.count && i < kMaxContacts; i++) {
        if (contactKeyIncomplete(s.c[i].pub)) {
            dropped++;
            continue;
        }
        if (kept != i) s.c[kept] = s.c[i];
        kept++;
    }
    s.count = kept;
    if (dropped > 0) s.serial++;
    return dropped;
}

int contactsFindUniquePrefix(const ContactStore& s, const uint8_t prefix[4]) {
    if (prefix == nullptr) return -1;
    int found = -1;
    for (size_t i = 0; i < s.count && i < kMaxContacts; i++) {
        // An incomplete row is not a key at all: it can never be the answer, so it is not a second candidate.
        if (contactKeyIncomplete(s.c[i].pub)) continue;
        if (memcmp(s.c[i].pub, prefix, 4) != 0) continue;
        if (found >= 0) return -1;   // two full keys share the prefix: refuse to guess which one it is
        found = (int)i;
    }
    return found;
}

bool dmPeerKey(const ContactStore& s, const uint8_t pub[32], char* name, size_t name_cap) {
    if (name != nullptr && name_cap > 0) name[0] = '\0';
    if (pub == nullptr || contactKeyIncomplete(pub)) return false;   // never a shared secret from 4 bytes
    const int i = contactsFind(s, pub);
    if (i < 0 || i >= (int)s.count || contactKeyIncomplete(s.c[i].pub)) return false;
    if (name != nullptr && name_cap > 0) snprintf(name, name_cap, "%s", s.c[i].name);
    return true;
}

MessageRing::MessageRing() {
    m    = static_cast<Message*>(poolAlloc(kMessagePool * sizeof(Message)));
    pool = (m != nullptr) ? kMessagePool : 0;
}

MessageRing::~MessageRing() {
    poolRelease(m);
    m    = nullptr;
    pool = 0;
    count = 0;
}

MessageRing::MessageRing(const MessageRing& o) : MessageRing() {
    const size_t n = (o.count < pool) ? o.count : pool;
    if (m != nullptr && o.m != nullptr) {
        for (size_t i = 0; i < n; i++) m[i] = o.m[i];
    }
    count    = n;
    next_seq = o.next_seq;
}

MessageRing& MessageRing::operator=(const MessageRing& o) {
    if (this == &o) return *this;
    const size_t n = (o.count < pool) ? o.count : pool;
    if (m != nullptr && o.m != nullptr) {
        for (size_t i = 0; i < n; i++) m[i] = o.m[i];
    }
    count    = n;
    next_seq = o.next_seq;
    return *this;
}

uint32_t messagesPush(MessageRing& r, const Message& msg) {
    if (r.m == nullptr || r.pool == 0) return 0;   // the allocation failed: the store is honestly empty

    // How many messages this message's own channel holds, and where its oldest is.
    size_t same_count = 0;
    size_t same_oldest = 0;
    bool   same_seen = false;
    for (size_t i = 0; i < r.count; i++) {
        if (r.m[i].channel != msg.channel) continue;
        if (!same_seen) {
            same_seen   = true;
            same_oldest = i;
        }
        same_count++;
    }

    if (same_count >= kMaxMessages) {
        // The chat itself is full: its own oldest goes.
        if (same_oldest + 1 < r.count) {
            memmove(&r.m[same_oldest], &r.m[same_oldest + 1], (r.count - same_oldest - 1) * sizeof(Message));
        }
        r.count--;
    } else if (r.count >= r.pool) {
        // The pool is full and this chat still has room: drop the oldest message of the chat holding the MOST.
        // Ties go to the chat whose oldest message is oldest (the first maximum in oldest-first order).
        size_t best_oldest = 0;
        size_t best_count  = 0;
        bool   best_found  = false;
        for (size_t i = 0; i < r.count; i++) {
            const uint8_t ch = r.m[i].channel;
            bool appeared = false;
            for (size_t j = 0; j < i; j++) {
                if (r.m[j].channel == ch) {
                    appeared = true;
                    break;
                }
            }
            if (appeared) continue;
            size_t n = 0;
            for (size_t j = i; j < r.count; j++) {
                if (r.m[j].channel == ch) n++;
            }
            if (!best_found || n > best_count) {
                best_found  = true;
                best_count  = n;
                best_oldest = i;
            }
        }
        if (best_found) {
            if (best_oldest + 1 < r.count) {
                memmove(&r.m[best_oldest], &r.m[best_oldest + 1],
                        (r.count - best_oldest - 1) * sizeof(Message));
            }
            r.count--;
        }
    }

    r.m[r.count] = msg;
    r.m[r.count].seq = ++r.next_seq;   // ids start at 1, so a zeroed ReadState means "nothing read"
    r.count++;
    return r.m[r.count - 1].seq;
}

const Message* messagesAt(const MessageRing& r, size_t i) {
    if (r.m == nullptr || i >= r.count) return nullptr;
    return &r.m[i];
}

Message* messagesAt(MessageRing& r, size_t i) {
    if (r.m == nullptr || i >= r.count) return nullptr;
    return &r.m[i];
}

size_t messagesForChannel(const MessageRing& r, uint8_t ch, int* out, size_t max_out) {
    if (out == nullptr) return 0;
    size_t n = 0;
    for (size_t i = 0; i < r.count && n < max_out; i++) {
        if (messagesAt(r, i)->channel == ch) out[n++] = (int)i;
    }
    return n;
}

uint32_t messagesCountForChannel(const MessageRing& r, uint8_t ch) {
    uint32_t n = 0;
    for (size_t i = 0; i < r.count; i++)
        if (messagesAt(r, i)->channel == ch) n++;
    return n;
}

uint32_t unreadForChannel(const MessageRing& r, const ReadState& rs, uint8_t ch) {
    if (ch >= kMaxChannels) return 0;
    uint32_t n = 0;
    for (size_t i = 0; i < r.count; i++) {
        const Message* m = messagesAt(r, i);
        // S516 (Claude; Filip: "when I send a MSG, the 'new MSG' icon and the LED3 are triggered if I switch the
        // page right after I send it"): our OWN messages are never unread. Before, only opening/Esc moved the
        // seen point past them, so leaving Chat with a page key right after a send counted the send as unread.
        if (m->channel == ch && !m->outgoing && m->seq > rs.seen[ch]) n++;
    }
    return n;
}

void markChannelRead(const MessageRing& r, ReadState& rs, uint8_t ch) {
    if (ch >= kMaxChannels) return;
    if (rs.seen[ch] != r.next_seq) rs.serial++;   // S530 P5: the unread cache key
    rs.seen[ch] = r.next_seq;   // everything pushed so far, on every channel: ids are global
}

ChannelSummary channelSummary(const MessageRing& r, uint8_t ch) {
    ChannelSummary s;
    for (size_t i = r.count; i > 0; i--) {
        const Message* m = messagesAt(r, i - 1);
        if (m->channel != ch) continue;
        s.has    = true;
        s.sender = m->sender;
        s.text   = m->text;
        s.ts     = m->local_ts ? m->local_ts : m->ts;
        break;
    }
    return s;
}

void formatAge(uint32_t now, uint32_t ts, char* out, size_t n) {
    if (out == nullptr || n == 0) return;
    if (ts == 0) {
        snprintf(out, n, "-");
        return;
    }
    if (ts >= now) {
        snprintf(out, n, "now");
        return;
    }
    const uint32_t d = now - ts;
    if (d < 60) snprintf(out, n, "now");
    else if (d < 3600) snprintf(out, n, "%um", (unsigned)(d / 60));
    else if (d < 86400) snprintf(out, n, "%uh", (unsigned)(d / 3600));
    else snprintf(out, n, "%ud", (unsigned)(d / 86400));
}

// S530 P5: a tiny open-hash index over the contact table, built in ONE pass, so a DM-ring walk can ask
// "is this peer in the table?" without contactsFind() inside a ring/contact loop. 256 buckets x
// kMaxNodes int16 links = ~4.3 KB of .bss; the caller holds the store lock (the UI and the tests are
// single-threaded here), and the arrays are only scratch for the duration of one call.
namespace {

constexpr int kPeerBuckets = 256;
int16_t       s_peer_head[kPeerBuckets];
int16_t       s_peer_next[kMaxNodes];

inline int peerBucket(const uint8_t pub[32]) { return (int)((pub[0] | ((uint32_t)pub[1] << 8)) & (kPeerBuckets - 1)); }

void buildPeerIndex(const ContactStore& s) {
    for (int b = 0; b < kPeerBuckets; ++b) s_peer_head[b] = -1;
    for (size_t i = 0; i < s.count && i < kMaxNodes; ++i) {
        if (contactKeyIncomplete(s.c[i].pub)) continue;   // the old rule: only a full key can hold unread
        const int h  = peerBucket(s.c[i].pub);
        s_peer_next[i] = s_peer_head[h];
        s_peer_head[h] = (int16_t)i;
    }
}

int peerIndex(const ContactStore& s, const uint8_t pub[32]) {
    if (pub == nullptr) return -1;
    for (int i = s_peer_head[peerBucket(pub)]; i >= 0; i = s_peer_next[i]) {
        if (memcmp(s.c[i].pub, pub, sizeof(s.c[i].pub)) == 0) return (int)i;
    }
    return -1;
}

}  // namespace

void unreadTotals(const MessageRing& r, const ReadState& rs, size_t channel_count, const DmRing& d,
                  const ContactStore& s, uint32_t* channel_unread, uint32_t* dm_unread) {
    uint32_t ch = 0;
    for (size_t i = 0; i < channel_count && i < kMaxChannels; i++) ch += unreadForChannel(r, rs, (uint8_t)i);
    // A DM thread's unread is counted against its contact row (dm_seen), so only peers IN the table can have
    // any. S530 P5: build the peer index once, then walk the DM ring ONCE — no contactsFind in a loop over
    // contacts, no ring scan per contact.
    buildPeerIndex(s);
    uint32_t dm = 0;
    for (size_t i = 0; i < d.count; ++i) {
        const DmMessage* m = dmAt(d, i);
        if (m == nullptr || m->outgoing) continue;   // our own DMs are never unread
        const int ci = peerIndex(s, m->peer_pub);
        if (ci >= 0 && m->seq > s.c[ci].dm_seen) ++dm;
    }
    if (channel_unread != nullptr) *channel_unread = ch;
    if (dm_unread != nullptr) *dm_unread = dm;
}

// ------------------------------------------------------------------------------------- direct messages (S513/EST-434)
// The same ring rule as channels: overwrite the OLDEST when full, ids start at 1 so a zeroed seen point means
// "nothing read". A thread is not a second ring — it is this ring filtered by the peer's public key.
DmRing::DmRing() {
    m    = static_cast<DmMessage*>(poolAlloc(kDmPool * sizeof(DmMessage)));
    pool = (m != nullptr) ? kDmPool : 0;
}

DmRing::~DmRing() {
    poolRelease(m);
    m    = nullptr;
    pool = 0;
    count = 0;
}

DmRing::DmRing(const DmRing& o) : DmRing() {
    const size_t n = (o.count < pool) ? o.count : pool;
    if (m != nullptr && o.m != nullptr) {
        for (size_t i = 0; i < n; i++) m[i] = o.m[i];
    }
    count    = n;
    next_seq = o.next_seq;
}

DmRing& DmRing::operator=(const DmRing& o) {
    if (this == &o) return *this;
    const size_t n = (o.count < pool) ? o.count : pool;
    if (m != nullptr && o.m != nullptr) {
        for (size_t i = 0; i < n; i++) m[i] = o.m[i];
    }
    count    = n;
    next_seq = o.next_seq;
    return *this;
}

namespace {

bool samePub(const uint8_t* a, const uint8_t* b) { return a != nullptr && b != nullptr && memcmp(a, b, 32) == 0; }

}  // namespace

uint32_t dmPush(DmRing& r, const DmMessage& msg) {
    if (r.m == nullptr || r.pool == 0) return 0;   // the allocation failed: the store is honestly empty

    // The message's own thread: exactly dmForPeer()'s grouping (the full peer bytes).
    size_t same_count  = 0;
    size_t same_oldest = 0;
    bool   same_seen   = false;
    for (size_t i = 0; i < r.count; i++) {
        if (!samePub(r.m[i].peer_pub, msg.peer_pub)) continue;
        if (!same_seen) {
            same_seen   = true;
            same_oldest = i;
        }
        same_count++;
    }

    if (same_count >= kMaxDms) {
        if (same_oldest + 1 < r.count) {
            memmove(&r.m[same_oldest], &r.m[same_oldest + 1], (r.count - same_oldest - 1) * sizeof(DmMessage));
        }
        r.count--;
    } else if (r.count >= r.pool) {
        size_t best_oldest = 0;
        size_t best_count  = 0;
        bool   best_found  = false;
        for (size_t i = 0; i < r.count; i++) {
            bool appeared = false;
            for (size_t j = 0; j < i; j++) {
                if (samePub(r.m[j].peer_pub, r.m[i].peer_pub)) {
                    appeared = true;
                    break;
                }
            }
            if (appeared) continue;
            size_t n = 0;
            for (size_t j = i; j < r.count; j++) {
                if (samePub(r.m[j].peer_pub, r.m[i].peer_pub)) n++;
            }
            if (!best_found || n > best_count) {
                best_found  = true;
                best_count  = n;
                best_oldest = i;
            }
        }
        if (best_found) {
            if (best_oldest + 1 < r.count) {
                memmove(&r.m[best_oldest], &r.m[best_oldest + 1],
                        (r.count - best_oldest - 1) * sizeof(DmMessage));
            }
            r.count--;
        }
    }

    r.m[r.count] = msg;
    r.m[r.count].seq = ++r.next_seq;
    r.count++;
    return r.m[r.count - 1].seq;
}

const DmMessage* dmAt(const DmRing& r, size_t i) {
    if (r.m == nullptr || i >= r.count) return nullptr;
    return &r.m[i];
}

DmMessage* dmAt(DmRing& r, size_t i) {
    if (r.m == nullptr || i >= r.count) return nullptr;
    return &r.m[i];
}

size_t dmForPeer(const DmRing& r, const uint8_t pub[32], int* out, size_t max_out) {
    if (pub == nullptr || out == nullptr) return 0;
    size_t n = 0;
    for (size_t i = 0; i < r.count && n < max_out; i++) {
        const DmMessage* m = dmAt(r, i);
        if (samePub(m->peer_pub, pub)) out[n++] = (int)i;
    }
    return n;
}

size_t dmDeletePeer(DmRing& r, ContactStore& s, const uint8_t pub[32]) {
    if (pub == nullptr || r.m == nullptr) return 0;
    size_t kept = 0;
    for (size_t i = 0; i < r.count; i++) {
        if (samePub(r.m[i].peer_pub, pub)) continue;   // this thread's line goes
        if (kept != i) r.m[kept] = r.m[i];              // others keep their order
        kept++;
    }
    const size_t removed = r.count - kept;
    r.count              = kept;
    if (removed == 0) return 0;   // an empty or unknown thread changes nothing

    // The contact row is the thread's seen point; the node itself is NOT deleted and the radio list is untouched.
    const int ci = contactsFind(s, pub);
    if (ci >= 0) {
        s.c[ci].dm_seen     = 0;
        s.c[ci].dm_seen_log = 0;
        s.c[ci].dm_log_next = 1;
        s.serial++;   // S530 P5
    }
    return removed;
}

// S524 r2: drop a merged thread's OLDEST lines until it holds at most `keep`, leaving every other thread in its
// own order. The pool is compacted in place, so the ring stays "oldest first, no holes" like every other writer.
size_t dmTrimPeer(DmRing& r, const uint8_t pub[32], size_t keep) {
    if (pub == nullptr || r.m == nullptr) return 0;
    size_t thread = 0;
    for (size_t i = 0; i < r.count; i++) {
        if (samePub(r.m[i].peer_pub, pub)) thread++;
    }
    if (thread <= keep) return 0;   // within the per-thread cap: nothing to do

    size_t first_drop = thread - keep;   // how many of this thread's oldest lines go
    size_t kept       = 0;
    for (size_t i = 0; i < r.count; i++) {
        if (samePub(r.m[i].peer_pub, pub) && first_drop > 0) {
            first_drop--;   // this is one of the thread's oldest: drop it
            continue;
        }
        if (kept != i) r.m[kept] = r.m[i];   // everyone else keeps its order
        kept++;
    }
    const size_t removed = r.count - kept;
    r.count              = kept;
    return removed;
}

uint32_t dmUnreadForPeer(const DmRing& r, const ContactStore& s, const uint8_t pub[32]) {
    const int idx = contactsFind(s, pub);
    if (idx < 0) return 0;
    uint32_t n = 0;
    for (size_t i = 0; i < r.count; i++) {
        const DmMessage* m = dmAt(r, i);
        if (samePub(m->peer_pub, pub) && !m->outgoing && m->seq > s.c[idx].dm_seen) n++;   // S516: own DMs never unread
    }
    return n;
}

void dmMarkPeerRead(const DmRing& r, ContactStore& s, const uint8_t pub[32]) {
    const int idx = contactsFind(s, pub);
    if (idx < 0) return;
    if (s.c[idx].dm_seen != r.next_seq) s.serial++;   // S530 P5
    s.c[idx].dm_seen = r.next_seq;
}

uint32_t dmNewestLogId(const DmRing& r, const uint8_t pub[32]) {
    if (pub == nullptr) return 0;
    uint32_t newest = 0;
    for (size_t i = 0; i < r.count; i++) {
        const DmMessage* m = dmAt(r, i);
        if (samePub(m->peer_pub, pub) && m->log_id > newest) newest = m->log_id;
    }
    return newest;
}

DmSummary dmSummaryForPeer(const DmRing& r, const ContactStore& s, const uint8_t pub[32]) {
    DmSummary out;
    if (pub == nullptr) return out;
    memcpy(out.pub, pub, sizeof(out.pub));
    const int idx = contactsFind(s, pub);
    for (size_t i = r.count; i > 0; i--) {
        const DmMessage* m = dmAt(r, i - 1);
        if (!samePub(m->peer_pub, pub)) continue;
        out.has     = true;
        out.contact = idx;
        out.name    = (idx >= 0 && s.c[idx].name[0] != '\0') ? s.c[idx].name : m->peer_name;
        // S516 (EST-472 item 9): the node is gone AND its last message carried no name (an outgoing-only thread,
        // or a restored one). The thread is still real, so name it from the short key — the same 8 hex the DM
        // log's file name carries — instead of returning an empty name that reads as "which chat?".
        if (out.name == nullptr || out.name[0] == '\0') {
            snprintf(out.short_name, sizeof(out.short_name), "%02x%02x%02x%02x", pub[0], pub[1], pub[2], pub[3]);
            out.name = out.short_name;
        }
        out.text    = m->text;
        out.ts      = m->local_ts ? m->local_ts : m->ts;
        break;
    }
    out.unread = dmUnreadForPeer(r, s, pub);
    return out;
}

size_t dmThreadSummaries(const DmRing& r, const ContactStore& s, DmSummary* out, size_t max_out) {
    if (out == nullptr) return 0;
    size_t n = 0;
    // S530 P5: newest-first, one pass. A peer already in `out` (at most max_out, 8 on the Chat page)
    // is skipped; the summary is filled here instead of dmSummaryForPeer()+dmUnreadForPeer(), so this
    // call does not scan the ring once per thread.
    for (size_t i = r.count; i > 0 && n < max_out; i--) {
        const DmMessage* m = dmAt(r, i - 1);
        if (m == nullptr) continue;
        bool taken = false;
        for (size_t j = 0; j < n; ++j) {
            if (samePub(out[j].pub, m->peer_pub)) {
                taken = true;
                break;
            }
        }
        if (taken) continue;

        DmSummary sum;
        memcpy(sum.pub, m->peer_pub, sizeof(sum.pub));
        // The summary's contact/name rule is the old dmSummaryForPeer()'s: contactsFind() (which does
        // see a restored prefix-only row), not the full-key unread index.
        const int ci = contactsFind(s, m->peer_pub);
        sum.has      = true;
        sum.contact  = ci;
        sum.name     = (ci >= 0 && s.c[ci].name[0] != '\0') ? s.c[ci].name : m->peer_name;
        if (sum.name == nullptr || sum.name[0] == '\0') {
            snprintf(sum.short_name, sizeof(sum.short_name), "%02x%02x%02x%02x", m->peer_pub[0],
                     m->peer_pub[1], m->peer_pub[2], m->peer_pub[3]);
            sum.name = sum.short_name;
        }
        sum.text   = m->text;
        sum.ts     = m->local_ts ? m->local_ts : m->ts;
        sum.unread = 0;
        out[n++]   = sum;
    }
    // One more ring pass counts every shown thread's unread against its contact row (dm_seen). A thread
    // whose contact left the table keeps 0, exactly as dmUnreadForPeer() says.
    for (size_t i = 0; i < r.count; ++i) {
        const DmMessage* m = dmAt(r, i);
        if (m == nullptr || m->outgoing) continue;
        for (size_t j = 0; j < n; ++j) {
            if (!samePub(out[j].pub, m->peer_pub)) continue;
            const int ci = out[j].contact;
            if (ci >= 0 && m->seq > s.c[ci].dm_seen) ++out[j].unread;
            break;
        }
    }
    return n;
}

}  // namespace mc
}  // namespace om
