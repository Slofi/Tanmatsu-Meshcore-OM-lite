// SPDX-License-Identifier: MIT
// What the app REMEMBERS: the nodes it has heard, and the messages on its channels.
//
// Step 4 needs a place for the screens to read from, and the screens are the wrong place to keep it: a ring
// buffer with a drop rule, a contact list keyed by public key, and the unread arithmetic are all decidable
// without a display, so they live here and the host tests pin them. `main/mc_link.cpp` writes, the pages read.
//
// Not here (deliberately): SD history (step 5 — the L2's store design), reply paths, favourites in NVS. The
// structs carry the fields those need so the shape does not change under the screens.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>   // memcpy in DmSummary's copy (S516)

#include "mc_wire.h"   // meshcore::kMaxPath: MeshCore's own limit on a stored route
// The L2's delivery states (firmware/src/ui/dm_delivery.h): Sending / Delivered / NotConfirmed / Failed, with
// dmStateToken() giving the words. Reused rather than re-invented — the same numbers go into the card log's
// `delivery` byte (firmware/src/history/history_log.h, Msg::delivery).
#include "../../firmware/src/ui/dm_delivery.h"

namespace om {
namespace mc {

// S515/EST-463: ONE node table, in PSRAM, holding everything the app has heard (the SD archive) and the nodes
// chosen for the radio alike. The 32-row limit was never the chip's: it was one NVS blob (148-158 B a row) in a
// 16 KB partition shared with channels, scopes, sounds and the name. The table now lives in PSRAM and only the
// `in_radio` rows persist to internal flash (/int/om-lite/radio.bin), so the old cap moves to kMaxRadio.
constexpr size_t kMaxNodes     = 2000;  // every node, archive + radio, one table
constexpr size_t kMaxRadio     = 300;   // how many of them may be marked in_radio at once (the /int file)
// S516/EST-472 item 6: with NO /int mount the radio list is the old NVS blob, which cannot carry more than the
// 32 rows it always held. That is a DIFFERENT cap, and the rule and every sentence must use the cap of the store
// actually in use (see radioCapFor() below) — before this, "Radio full (300 / 300)" was shown on a device whose
// radio stopped taking nodes at 32.
constexpr size_t kMaxRadioNvs  = 32;
// Kept as an alias so every existing user of kMaxContacts keeps working at the new capacity; the name is what
// the pages and the codecs were written against, and renaming 30 call sites would only add diff noise.
constexpr size_t kMaxContacts  = kMaxNodes;
// S524: these two are now PER CHAT, not one ring across every chat. Each channel keeps its own newest 64, each
// DM thread its own newest 64; the pools below are the RAM that makes that possible.
constexpr size_t kMaxChannels  = 8;     // matches meshcore::kMaxChannels
constexpr size_t kMaxMessages  = 64;    // per channel (and the per-view cap)
constexpr size_t kMaxDms       = 64;    // per DM thread (and the per-view cap)
constexpr size_t kMessagePool  = kMaxChannels * kMaxMessages;   // 8 * 64 = 512
constexpr size_t kDmPool       = 512;   // 8 * 64: the same room for threads, allocated
constexpr size_t kNameBytes    = 24;    // "TNMT (SI)" plus a NUL, the same width mc_link uses
constexpr size_t kTextBytes    = 160;   // one MeshCore group text, in bytes
constexpr size_t kMaxPathHops  = 8;
constexpr uint8_t kOutPathUnknown = 0xFF;   // OUT_PATH_UNKNOWN (ContactInfo.h; MeshCore.h:19) — never a route

// MeshCore's advert type, low bits of the flags byte (AdvertDataHelpers: CHAT 1, REPEATER 2, ROOM 3, SENSOR 4).
enum class NodeType : uint8_t { Chat = 1, Repeater = 2, Room = 3, Sensor = 4 };

struct Contact {
    uint8_t  pub[32] = {0};
    char     name[kNameBytes] = {0};
    uint8_t  type = 0;          // NodeType as it came off the air, 0 = unknown
    uint8_t  path_len = 0;      // hops the advert travelled, in BYTES of path
    uint32_t remote_ts = 0;     // the advert's own timestamp
    uint32_t heard_at = 0;      // our clock when we heard it (for "14h ago")
    int16_t  rssi = 0;
    // S525: the OLD misread SNR x10, kept because the contact blob/node files store it. On the Tanmatsu it is
    // (packet signal dBm / 4) * 10, NOT an SNR — never print it as "dB" (docs/DEVICE.md § 5b).
    int16_t  snr_x10 = 0;
    // S525: the exact packet SIGNAL RSSI in dBm from signalDbmFromRaw(), 0 = unknown. RAM only: the contact blob
    // and the node-file format are NOT changed (their record width is part of the format, and node_store refuses
    // a width mismatch whole), so a row restored after a restart has 0 and the UI falls back to
    // signalDbmFromSnrX10(snr_x10), the documented conversion of the stored field.
    int16_t  signal_dbm = 0;
    // S527 rA: our millis when this node was last heard FROM THE AIR in THIS boot (0 = not heard this boot).
    // RAM only, exactly like signal_dbm above: no file or NVS record has a slot for it (contact_blob.h keeps
    // its record width, node_store/radio.bin/NVS use that same record), so a row restored after a restart
    // starts at 0 and only a verified receive raises it again.
    uint32_t boot_heard_ms = 0;
    bool     favourite = false;
    // S515/EST-461: NEW = the row was created by the first verified advert of a key that was not in the table
    // (contactsUpsert's insert branch only — never a refresh, never a row restored from NVS/SD). It sorts
    // directly under the favourites, carries a red dot in Nodes, and clears when the selection box lands on it
    // (a key press, or a 1.5 s dwell). Persisted in blob version 3, so a restart does not lose it.
    bool     fresh = false;
    // S515/EST-461, for EST-463's map: the position the advert carried. Only `has_position` makes lat/lon
    // readable (an advert without ADV_LATLON_MASK leaves them zero). Not drawn anywhere yet.
    bool     has_position = false;
    int32_t  lat_e6 = 0;
    int32_t  lon_e6 = 0;
    // S513/EST-434: the highest DM sequence the user has seen in THIS contact's thread. Unread is counted from
    // it, exactly like a channel's ReadState — a restored seen point (SD, item 4) will seed it too.
    uint32_t dm_seen = 0;
    uint32_t dm_seen_log = 0;   // the log id the on-card Meta record already names (0 = none written this boot)
    uint32_t dm_log_next = 1;   // the next id in this contact's dm-<8 hex>.log (1 = a fresh file)
    // S513/EST-439: the route we learned from a PATH packet, exactly as MeshCore keeps ContactInfo::out_path /
    // out_path_len. OUT_PATH_UNKNOWN (0xFF) means "no route, flood"; a COUNT of 0 is a real DIRECT route to a
    // neighbour heard directly (BaseChatMesh.cpp:481-486 only tests against OUT_PATH_UNKNOWN).
    uint8_t  out_path_len = kOutPathUnknown;
    uint8_t  out_path[meshcore::kMaxPath] = {0};
    // S515/EST-463: this node is one of the chosen ones, kept in internal flash (/int/om-lite/radio.bin) so it
    // works without the SD card. EVERY other row is archive-only: it is fully usable (DMs decrypt, ping/trace
    // work) but it is not in the radio's own store. Nothing ever sets this from the air — only the user's
    // addToRadio() and the "Add heard nodes to the radio" setting (node_table.h) do, and the setting defaults Off.
    bool     in_radio = false;
    // S516/EST-476: heard while "Save heard nodes to SD" was OFF. The row is fully usable (Nodes, DM, Ping,
    // Trace, Map, the fresh dot) but it is RAM only: every encoder skips it, so `nodes.bin`, `radio.bin` and the
    // NVS fallback never contain it and it is gone after a restart. It is DELIBERATELY not part of any file
    // format (contact_blob.h): the flag cannot come back from a file, only from this boot. A user action on the
    // row (Add to radio, Favourite) clears it, because that act means "save this one".
    bool     session_only = false;
};

// MeshCore's ONE distinction: only OUT_PATH_UNKNOWN means "no route"; a zero-hop path is a direct neighbour.
inline bool contactHasOutPath(const Contact& c) { return c.out_path_len != kOutPathUnknown; }

// S552 M1: clear the stored route (the same fields a failed direct DM clears). False when there was none.
inline bool contactClearOutPath(Contact& c) {
    if (!contactHasOutPath(c)) return false;
    c.out_path_len = kOutPathUnknown;
    memset(c.out_path, 0, sizeof(c.out_path));
    return true;
}

// S515/EST-463: the table is ONE allocation, not an inline array — 2,000 rows are ~312 KB, which is PSRAM money,
// not internal RAM. `c` stays a plain pointer so every existing `s.c[i]` keeps compiling; the store allocates in
// its constructor through a hook the device installer points at PSRAM (main/mc_link.cpp) and the host tests
// leave at malloc. There is deliberately NO destructor: a ContactStore may be copied by value (the tests do),
// and two copies sharing one array must not free it twice. The device has exactly one long-lived store.
using ContactMemAlloc = void* (*)(size_t bytes);
using ContactMemFree  = void (*)(void* p);
void setContactAlloc(ContactMemAlloc alloc_fn, ContactMemFree free_fn);

struct ContactStore {
    Contact* c    = nullptr;   // kMaxNodes rows, PSRAM on the device (see setContactAlloc)
    size_t   count = 0;
    size_t   cap   = 0;        // rows `c` can hold; 0 means the allocation failed (every caller must cope)
    // S530 P5: bumped by every change that can move a DM unread count (insert/remove/seen point). The
    // main loop's unread cache key uses it, so the totals are recomputed only when the store moved.
    uint32_t serial = 0;

    ContactStore();
    // A copy owns its own allocation and copies only the live rows: the tests hand a small store back by value,
    // and a shared pointer with a destructor would be a double free. 2,000 empty rows cost nothing to copy.
    ContactStore(const ContactStore& o);
    ContactStore& operator=(const ContactStore& o);
    ~ContactStore();
};

// Bytes one full table costs, for the boot log ("the PSRAM bytes the table took").
size_t contactsTableBytes();

// Insert or refresh by public key. A repeat advert UPDATES the row (newer timestamp, new name/RSSI) rather
// than adding a second one — that is the whole point of identifying by key. Returns the index, or -1 when the
// store is full and the key is new. `s.cap == 0` (the PSRAM allocation failed) behaves like a full store.
// S556 A-B1: a verified advert whose timestamp is NOT newer than the stored row's is a replay and is ignored
// (upstream BaseChatMesh.cpp:131-137: `if (timestamp <= from->last_advert_timestamp) return;`); the function
// returns the existing index without changing any field. A key not in the table is always inserted.
int contactsUpsert(ContactStore& s, const uint8_t pub[32], const char* name, uint8_t type, uint8_t path_len,
                   uint32_t remote_ts, uint32_t heard_at, int rssi, int snr_x10, bool has_position = false,
                   int32_t lat_e6 = 0, int32_t lon_e6 = 0, int signal_dbm = 0);
int contactsFind(const ContactStore& s, const uint8_t pub[32]);

// S556 A-B1: MeshCore's advert replay predicate (BaseChatMesh.cpp:131-137), asked BEFORE the clock sample is
// recorded: true when the key is new (the insert path is unconditional) or when `remote_ts` is strictly newer
// than the row's stored advert timestamp.
bool contactAdvertNewer(const ContactStore& s, const uint8_t pub[32], uint32_t remote_ts);

// S556 A-B8: a channel text whose radio send FAILED (mc_link's doText). The channel chat has no delivery column
// (only DMs carry DmState), so the stored outgoing line ends with a plain " (not sent)" suffix and the notice
// names the split part when `text` starts with the splitter's "[i/N] " prefix. Pure, so the host test pins both.
void channelFailedLineText(char* out, size_t cap, const char* text);
void channelFailedNoticeText(char* out, size_t cap, const char* text);

// The order the Nodes list shows (S515/EST-461): favourites first, then rows that are still FRESH (newest
// heard first), then everything else by last heard. Writes indices, returns how many.
//
// S515/EST-463: ONE stable bottom-up merge sort instead of the three O(n^2) passes. The comparator is the same
// three groups plus heard_at descending, with the store index as the final tie-break, so a fill of 2,000 rows is
// O(n log n) and the order is identical to v58's for every input (pinned by test_store's ordering checks and by
// test_node_table's 2,000-row timing).
size_t contactsOrder(const ContactStore& s, int* out, size_t max_out);

// How many rows are still fresh (the Nodes sigil's dot). Same flag contactsOrder sorts by.
size_t contactsFreshCount(const ContactStore& s);

// "2 in the last hour": how many were heard within `window_s` of `now`.
size_t contactsHeardWithin(const ContactStore& s, uint32_t now, uint32_t window_s);

// S527 rA: a packet from this full key was verified from the air in THIS boot. Sets boot_heard_ms on the
// matching row only; a key that is not in the table changes nothing. `now_ms` is our monotonic millis and is
// clamped to 1, because 0 is the "not heard this boot" value. Returns true when a row was found.
bool contactsNoteBootHeard(ContactStore& s, const uint8_t pub[32], uint32_t now_ms);

// S527 rA: the NODES list's order — every row heard THIS boot, newest boot_heard_ms first. Never-heard rows are
// left out; rows WITHOUT a position are included. Equal millis keep the store order. Writes indices, returns
// how many. This is a different order from contactsOrder(): the user's decision (2026-11-30) is literally
// "heard this boot", not "favourite/fresh/last advert".
size_t contactsBootHeardOrder(const ContactStore& s, int* out, size_t max_out);
// The same rule's count, without sorting: the title line shows "NODES N" on BOTH tabs.
size_t contactsBootHeardCount(const ContactStore& s);

// S527 v108 (Claude, Filip: "it shows no nodes, although I have sent a MSG from L2 and ERA-3 responded"): two more
// "heard this boot" sources, both only when the match is UNIQUE, so the list never shows a guess.
//   * a channel text names its sender by NAME only (no key): the row whose name equals it exactly, if exactly one;
//   * a hop in a received packet's path is the first `hash_size` bytes of a repeater's key: the type-2 (repeater)
//     row whose key starts with those bytes, if exactly one. Two repeaters sharing the bytes: neither is marked.
// Both return true when a row was marked.
bool contactsNoteBootHeardByName(ContactStore& s, const char* name, uint32_t now_ms);
bool contactsNoteBootHeardRepeaterHash(ContactStore& s, const uint8_t* hash, uint8_t hash_size, uint32_t now_ms);

// ---- S513/EST-441: a contact is born ONLY from a verified advert --------------------------------------------------
// A DM log's name is `dm-<pubkey[0..3] 8 hex>.log`, so a thread restored from the card knows four bytes of its
// peer and nothing else. v41 turned those four bytes into a contact, and that invented row was then used for the
// shared secret and as the only RX candidate — a DM that could not be opened and a MAC that could not match.
// These four rules are the fix, and they are pure so the host tests can pin them.
//
// True when the key is only a prefix: a null key, or bytes 4..31 all zero. No real Ed25519 key looks like that.
bool contactKeyIncomplete(const uint8_t pub[32]);

// Drop every incomplete row (used straight after the NVS blob is decoded, so a bogus record already on a device
// is cleaned on the next boot). Returns how many were removed; the rest keep their order.
size_t contactsDropIncomplete(ContactStore& s);

// The ONE full-key contact whose key starts with these four bytes, -1 when there is none — and also -1 when two
// of them share the prefix. Two keys can start with the same byte (ours and ERA-3's both started 0x42), so a
// prefix that is not unique names nobody and the thread stays unbound until its advert arrives.
int contactsFindUniquePrefix(const ContactStore& s, const uint8_t prefix[4]);

// May a DM be composed to this peer? Only when it is a contact with a FULL key: the shared secret needs all 32
// bytes, and a prefix-only key would produce a secret the peer cannot derive. Fills `name` (may be empty).
bool dmPeerKey(const ContactStore& s, const uint8_t pub[32], char* name, size_t name_cap);

// S515/EST-462: how a frame travelled — MeshCore's own route field (Packet.h:14-17). TRANSPORT_FLOOD is a
// scoped flood (channel_scope.h builds one for a region). Unknown is honest: a restored record never carries it.
enum class RouteType : uint8_t { Unknown = 0, Flood = 1, ScopedFlood = 2, Direct = 3 };

struct Message {
    uint32_t seq = 0;           // assigned by messagesPush: monotonic, the thing unread is counted against
    uint8_t  channel = 0;
    bool     outgoing = false;
    char     sender[kNameBytes] = {0};
    char     text[kTextBytes] = {0};
    uint32_t ts = 0;            // the MeshCore timestamp in the frame
    uint32_t local_ts = 0;      // our clock when it arrived (ordering, and ages when ts is unusable)
    int16_t  snr_x10 = 0;
    bool     direct = false;    // path_len 0 in the received frame
    // S515/EST-462: the REAL path, not the fake direct/flood pair the history record used to carry. `path` holds
    // hash_size * hops bytes (a copy, because the frame buffer is reused); its LAST hash is the hop nearest us.
    // hops_known is false when there is no honest count: our own flood, or a pre-v58 record's fake value.
    bool     hops_known = false;
    uint8_t  hops       = 0;     // repeaters crossed; 0 = direct
    uint8_t  hash_size  = 0;     // path hash size in bytes (1..3); 0 = unknown
    uint8_t  path_bytes = 0;     // hash_size * hops actually kept in `path`
    uint8_t  path[meshcore::kMaxPath] = {0};
    // Bytes and route are live-radio facts; the L2 record keeps neither, so they stay 0/Unknown after a restart.
    uint16_t  frame_len = 0;     // the number the RX/TX log prints
    RouteType route     = RouteType::Unknown;
    // S524: the packet's SIGNAL RSSI in dBm (see chat_meta.h::signalDbmFromRaw), 0 = unknown. A live-radio fact:
    // the L2's SD record does not carry it, so a restored line stays 0.
    int8_t    signal_dbm = 0;
    // Copies heard: incoming = duplicate frames of this message; outgoing = our own frame heard back (the 0x42
    // self-echo). Counted by the seen ring, never invented for a restored line.
    uint16_t copies = 0;
    // The payload fingerprint the seen ring matches, so a dropped copy can find the line it belongs to.
    uint32_t frame_fp = 0;
    // The id this message has IN ITS LOG FILE (S503), 0 when it was never written to the card. It is what the
    // Meta record's seen point refers to, so unread can be restored after a restart — `seq` cannot do that
    // because messagesPush restarts it at 1 on every boot.
    uint32_t log_id = 0;
    // S515/EST-469: this line came back from the card's log, not from the air THIS boot. The record keeps the
    // path and one wall time, but not the route, the frame's bytes or the copy count (mc_history sets those
    // absent), so the Info sheet says "not kept after a restart" for them instead of printing a zero that
    // would read as a measurement. Set only by core/mc_history's restore paths.
    bool     restored = false;
};

// S524: a POOL of kMessagePool messages, held oldest-first (index 0 is the oldest). It is allocated, not a static
// array: main/mc_link.cpp installs the PSRAM allocator through setContactAlloc() before this global is built, and
// the host tests fall back to malloc. Push evicts the oldest message of the SAME channel first; only when the
// whole pool is full does it take the oldest message of the chat that holds the most.
struct MessageRing {
    Message* m        = nullptr;   // kMessagePool slots (PSRAM on the device)
    size_t   pool     = 0;         // slots `m` can hold; 0 means the allocation failed
    size_t   count    = 0;         // messages held, oldest first
    uint32_t next_seq = 0;         // the id the next pushed message gets

    MessageRing();
    ~MessageRing();
    MessageRing(const MessageRing& o);
    MessageRing& operator=(const MessageRing& o);
};

uint32_t       messagesPush(MessageRing& r, const Message& msg);   // returns the id the message got
const Message* messagesAt(const MessageRing& r, size_t i);   // 0 = oldest retained
Message*       messagesAt(MessageRing& r, size_t i);         // the same, for the copy counter

// --------------------------------------------------------------------------------- direct-message threads (S513/EST-434)
// A DM is not a channel message with a different label: it belongs to ONE contact, it is acknowledged on the air,
// and it is stored in that contact's own log (item 4). The RAM shape matches: one ring of messages, each tagged
// with the peer's full public key, so a thread is a filtered view over one allocated pool.
struct DmMessage {
    uint32_t seq = 0;           // assigned by dmPush: monotonic, the thing unread is counted against
    uint8_t  peer_pub[32] = {0};
    char     peer_name[kNameBytes] = {0};   // the name as it was when the message arrived
    bool     outgoing = false;
    char     text[kTextBytes] = {0};
    uint32_t ts = 0;            // the MeshCore timestamp in the frame (NOT a clock source)
    uint32_t local_ts = 0;      // our clock when it arrived (ordering and local HH:MM)
    int16_t  snr_x10 = 0;
    bool     direct = false;    // path_len 0 in the received frame
    // S515/EST-462: the same real-path facts a channel message carries (see Message above). A DM has one thread
    // per peer, but the route is the message's own: one line can arrive direct and the next through repeaters.
    bool     hops_known = false;
    uint8_t  hops       = 0;
    uint8_t  hash_size  = 0;
    uint8_t  path_bytes = 0;
    uint8_t  path[meshcore::kMaxPath] = {0};
    uint16_t  frame_len = 0;
    RouteType route     = RouteType::Unknown;
    int8_t    signal_dbm = 0;   // S524: the packet's SIGNAL RSSI in dBm, 0 = unknown; not in the SD record
    uint16_t  copies    = 0;
    uint32_t  frame_fp  = 0;
    uint32_t log_id = 0;        // id in that contact's log file (item 4), 0 = not written
    // S513/EST-439: for OUR outgoing DMs, the delivery state the ACK proves (the L2's DmState). An incoming
    // message leaves this at Sending; only an outgoing one is ever advanced, and the log's Update record keeps it
    // across a restart (dm_delivery.h + history_log.h).
    om::ui::DmState delivery = om::ui::DmState::Sending;
    // S515/EST-469: read back from the card's log, not heard this boot (see Message::restored).
    bool restored = false;
};

// S524: a POOL of kDmPool messages, oldest first, allocated exactly like MessageRing. A thread is identified the
// same way dmForPeer() matches one: the peer bytes, compared in full (a prefix-only restored thread is its own
// thread until an advert rebinds it).
struct DmRing {
    DmMessage* m        = nullptr;   // kDmPool slots (PSRAM on the device)
    size_t     pool     = 0;
    size_t     count    = 0;
    uint32_t   next_seq = 0;

    DmRing();
    ~DmRing();
    DmRing(const DmRing& o);
    DmRing& operator=(const DmRing& o);
};

uint32_t        dmPush(DmRing& r, const DmMessage& msg);
const DmMessage* dmAt(const DmRing& r, size_t i);
DmMessage*       dmAt(DmRing& r, size_t i);

// Indices of one peer's messages, oldest first. Returns how many were written.
size_t dmForPeer(const DmRing& r, const uint8_t pub[32], int* out, size_t max_out);

// S524: delete a whole DM conversation from RAM and reset the contact's log ids. Removes every message whose peer
// matches `pub` exactly as dmForPeer() groups them; other threads keep their messages and order. When a contact
// row exists and something was removed, dm_seen = dm_seen_log = 0 and dm_log_next = 1 (the node itself stays).
// Returns how many messages were removed; an empty or unknown thread removes 0 and changes nothing.
size_t dmDeletePeer(DmRing& r, ContactStore& s, const uint8_t pub[32]);

// S524 r2: a MERGED thread can hold more than kMaxDms. rebindRestoredDmPeer() rewrites a prefix-only restored
// thread's peer to the full key; when newer messages from that peer were already in the pool under the full key,
// the two groups become ONE thread of up to 2 x kMaxDms. dmForPeer() is oldest first and the view caps at
// max_out, so without a trim the user would see the OLDEST 64 and the newest would be hidden. Removes that peer's
// oldest messages until the thread holds at most `keep`; every other thread keeps its order (the pool is
// compacted). Returns how many were removed; a thread already within `keep` removes 0.
size_t dmTrimPeer(DmRing& r, const uint8_t pub[32], size_t keep);

// A peer's messages newer than its contact row's `dm_seen`. The contact row is the seen point (item 3); a peer
// that is not in the table cannot have a thread yet, so the answer is 0 rather than a guess.
uint32_t dmUnreadForPeer(const DmRing& r, const ContactStore& s, const uint8_t pub[32]);
void     dmMarkPeerRead(const DmRing& r, ContactStore& s, const uint8_t pub[32]);

// The newest log id in a peer's thread (0 when it has none): the value the SD seen point moves to.
uint32_t dmNewestLogId(const DmRing& r, const uint8_t pub[32]);

// One line for the DM column: the newest message and how much of the thread is unread. `contact` is the row in
// the ContactStore, or -1 when the peer left the table (the preview is still real).
struct DmSummary {
    bool        has = false;
    int         contact = -1;
    uint8_t     pub[32] = {0};   // the thread's key (prefix-only for a restored thread not yet rebound)
    const char* name = "";
    // S516/EST-472 item 9: where `name` points when the thread has NO name of its own. A deleted node's thread
    // must still be listed and NAMED — from its own last message, else from the short key. The buffer lives here,
    // in the summary, so the pointer is valid as long as the summary is (never into the ring or the table).
    char        short_name[9] = {0};
    const char* text = "";
    uint32_t    ts = 0;
    uint32_t    unread = 0;

    // S516 (Claude, review of EST-472): a summary is RETURNED BY VALUE and COPIED into arrays
    // (`out[n++] = dmSummaryForPeer(...)`). A memberwise copy would leave `name` pointing at the SOURCE's
    // short_name, i.e. at a dead temporary. These two re-point it at the copy's own buffer.
    DmSummary() = default;
    DmSummary(const DmSummary& o) { copyFrom(o); }
    DmSummary& operator=(const DmSummary& o) {
        if (this != &o) copyFrom(o);
        return *this;
    }

private:
    void copyFrom(const DmSummary& o) {
        has     = o.has;
        contact = o.contact;
        memcpy(pub, o.pub, sizeof(pub));
        memcpy(short_name, o.short_name, sizeof(short_name));
        name    = (o.name == o.short_name) ? short_name : o.name;
        text    = o.text;
        ts      = o.ts;
        unread  = o.unread;
    }
};
DmSummary dmSummaryForPeer(const DmRing& r, const ContactStore& s, const uint8_t pub[32]);

// The DM column's order: threads that have messages, newest first. Writes one summary per thread (up to
// `max_out`) and returns how many; a thread with no contact row still appears, named from its own message or the
// 8-hex short key (S516/EST-472 item 9: "Delete everywhere" removes the node, never the thread).
size_t dmThreadSummaries(const DmRing& r, const ContactStore& s, DmSummary* out, size_t max_out);


// Indices of one channel's messages, oldest first. Returns how many were written (may be fewer than the total).
size_t messagesForChannel(const MessageRing& r, uint8_t ch, int* out, size_t max_out);

// How many messages a channel holds — the cheapest thing to compare when deciding "unread".
uint32_t messagesCountForChannel(const MessageRing& r, uint8_t ch);

// Unread is counted by SEQUENCE, not by how many messages the channel holds. The ring drops its oldest, so a
// count-based rule is wrong exactly when the ring is full (a new message does not change the count) — the case
// that matters most. `seen[ch]` is the highest sequence number already read on that channel; anything newer and
// still in the ring is unread, and an evicted message can never come back to haunt the count.
struct ReadState {
    uint32_t seen[kMaxChannels] = {0};   // 0 = nothing read yet (ids start at 1, see messagesPush)
    uint32_t serial = 0;                 // S530 P5: bumped by markChannelRead when a seen point moves
};
uint32_t unreadForChannel(const MessageRing& r, const ReadState& rs, uint8_t ch);
void     markChannelRead(const MessageRing& r, ReadState& rs, uint8_t ch);

// One line for the channel list: the newest message's sender and text, plus the age to print on the right.
struct ChannelSummary {
    bool        has = false;
    const char* sender = "";
    const char* text = "";
    uint32_t    ts = 0;
};
ChannelSummary channelSummary(const MessageRing& r, uint8_t ch);

// "now" / "12m" / "4h" / "3d" — the same shape the L2 prints on its lists. `now` and `ts` are epoch seconds;
// a ts in the future (a peer's clock ahead of ours) reads "now" rather than a negative age.
void formatAge(uint32_t now, uint32_t ts, char* out, size_t n);

// S515/EST-461: the ONE counter behind both the chat list's badges and the Chat sigil's dot. Channels are
// counted with unreadForChannel() and DMs with dmUnreadForPeer() — the very functions the cards use, so a dot
// can never disagree with the badge beside it. `channel_count` is clamped to kMaxChannels; a null out gets
// nothing written.
void unreadTotals(const MessageRing& r, const ReadState& rs, size_t channel_count, const DmRing& d,
                  const ContactStore& s, uint32_t* channel_unread, uint32_t* dm_unread);

}  // namespace mc
}  // namespace om
