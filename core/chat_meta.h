// SPDX-License-Identifier: MIT
// The chat "time row" (S515/EST-462, S524): what the head line above one message can HONESTLY say about the way
// the frame travelled — hops, the last repeater, the packet's SIGNAL level, and how many copies were heard.
//
// Everything here is pure and host-tested, for two reasons the ticket gives:
//   · the last-repeater resolver must never guess between two contacts whose keys share a prefix, so the rule
//     has to be pinned by a test, not by the glass;
//   · EST-463 will extend the resolver to the SD node archive — the same function, one more source of keys.
//
// S524: the frame SIZE is no longer shown (the user: bytes are not useful). The time row shows the packet's
// SIGNAL RSSI when it is known, through signalDbmFromRaw() below. The real RSSI/SNR fields are unusable on this
// device (docs/DEVICE.md § 5b and its 2026-11-27 addendum); the vendor driver's misread puts the signal RSSI in
// snr_pkt_raw, which is the one strong lead this conversion follows.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mc_store.h"

namespace om {
namespace mc {

// The worst honest line: "65535 hops via <24-byte name> · -128 dBm · repeated 65535×" is far below this.
constexpr size_t kChatMetaCap = 96;

// S524: the one conversion from the SX126x stats this device actually delivers. The vendor driver reads
// GET_PACKET_STATUS one byte too far, so rssi_pkt_raw and signal_rssi_pkt_raw arrive 0 and snr_pkt_raw (int8)
// carries the packet's SIGNAL RSSI in whole dBm (observed -37..-112). A future, fixed driver would fill the
// documented signal field instead. 0 means UNKNOWN and is never printed.
int signalDbmFromRaw(uint8_t rssi_raw, int8_t snr_raw, uint8_t signal_raw);

// S525: the ONE label for OUR OWN receive signal. "-37 dBm", or an empty string when unknown (0) — a UI that has
// no honest number writes nothing rather than a guess.
void signalText(char* out, size_t cap, int signal_dbm);

// S527 rB (to-do 7): the vendor C6 firmware writes a negative RSSI into a uint8, so every packet reads 0 dBm.
// This is the ONE label every DISPLAY site uses: any non-zero value is "<n> dBm"; exactly 0 is an EMPTY string
// (S528, Filip: "just empty"), and each site drops its row, label or separator when the text is empty.
void signalReadingText(char* out, size_t cap, int signal_dbm);

// S525: a Contact's stored `snr_x10` is the OLD misread (see docs/DEVICE.md § 5b): it was written as
// (snr_pkt_raw / 4) * 10, where snr_pkt_raw is this device's packet SIGNAL RSSI in whole dBm. The contact blob
// and the node files keep that field's meaning, so a row restored from NVS/SD recovers the signal as
// (snr_x10 / 10) * 4 — in the right unit, within 0..3 dB (truncation toward zero), never the old "dB SNR".
int signalDbmFromSnrX10(int snr_x10);

// The one line above a message, as the formatter sees it. Absent means UNKNOWN and is never invented:
// `signal_dbm` and `copies` are live-radio facts the L2 record does not carry, and `hops_known` is false for a
// record written before this build (its hops/pathCount were fake).
struct MsgMeta {
    bool     outgoing   = false;
    bool     hops_known = false;
    uint8_t  hops       = 0;      // 0 = direct
    char     via[40]    = "";     // the resolved last repeater's label (a name or its hex)
    int8_t   signal_dbm = 0;      // the packet's SIGNAL RSSI in dBm; 0 = unknown (a restored message)
    uint16_t copies     = 0;      // incoming copies heard / echoes of our own frame heard back
};

// The last path hash -> a label. Its contact name when EXACTLY ONE full-key contact's key starts with those
// bytes; otherwise the lowercase hex of the hash itself ("86a8"). Two matches is not a near miss: it names
// nobody, because picking one would be a guess. Returns true when the label is a contact's name.
bool pathHopLabel(const ContactStore& s, const uint8_t* hash, uint8_t len, char* out, size_t cap);

// S525: a SIGNED_PLAIN room message names its author with a 4-byte public-key prefix. The label follows the
// SAME rule as a path hop: the contact's name only when exactly one full-key contact starts with those bytes,
// else the 8 lowercase hex digits. Returns true when it is a name.
bool authorLabel(const ContactStore& s, const uint8_t prefix[4], char* out, size_t cap);

// The dim text drawn after the sender (incoming) or left of "you" (our own), WITHOUT a leading separator:
//   incoming: "direct" / "3 hops via TEST-RPT-A" [+ " · -98 dBm"] [+ " · heard 2×"]
//   our own:  [" · repeated 2×"]                     (no bytes; the delivery word stays after the time)
// "heard N×" and "repeated N×" appear only from two copies up (the ticket's test list); one copy is not worth
// the ink. An unknown field contributes nothing at all — a restored record carries neither signal nor copies.
void chatMetaText(const MsgMeta& m, char* out, size_t cap);

// ---- the head line's pixel arithmetic, shared by the page and the host test ------------------------------
// The meta must never reach the age column on the right of an incoming line, and never overlap "you" on one of
// ours. These are the only places the gap exists.
constexpr int kChatMetaGap = 10;

// Incoming: the meta starts after the sender's own width.
constexpr int metaIncomingX(int sender_x, int sender_width) {
    return sender_x + (sender_width > 0 ? sender_width : 0) + kChatMetaGap;
}
// Incoming: how much room is left before the age column (0 = nowhere honest to draw it).
constexpr int metaIncomingMaxW(int sender_x, int sender_width, int age_x) {
    const int x = metaIncomingX(sender_x, sender_width);
    return age_x > x + kChatMetaGap ? age_x - kChatMetaGap - x : 0;
}
// Our own: the meta is right-aligned to end just left of "you".
constexpr int metaOutgoingRight(int body_right, int you_width) {
    return body_right - (you_width > 0 ? you_width : 0) - kChatMetaGap;
}
constexpr int metaOutgoingMaxW(int body_x, int body_right, int you_width) {
    const int right = metaOutgoingRight(body_right, you_width);
    return right > body_x ? right - body_x : 0;
}

}  // namespace mc
}  // namespace om
