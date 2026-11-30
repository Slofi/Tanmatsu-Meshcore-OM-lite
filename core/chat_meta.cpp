// SPDX-License-Identifier: MIT
#include "chat_meta.h"

#include <stdio.h>
#include <string.h>

namespace om {
namespace mc {
namespace {

void appendStr(char* out, size_t cap, size_t* n, const char* s) {
    if (s == nullptr || *n + 1 >= cap) return;
    const int w = snprintf(out + *n, cap - *n, "%s", s);
    if (w > 0) *n += (size_t)w;
    if (*n >= cap) *n = cap - 1;
    out[*n] = '\0';
}

// " · " between two segments, and nothing at the start of the line.
void appendSep(char* out, size_t cap, size_t* n) {
    if (*n > 0) appendStr(out, cap, n, " \xC2\xB7 ");
}

}  // namespace

int signalDbmFromRaw(uint8_t rssi_raw, int8_t snr_raw, uint8_t signal_raw) {
    // The misread on this device (docs/DEVICE.md § 5b addendum): both documented fields are zero and the SNR
    // byte carries the packet's SIGNAL RSSI in whole dBm.
    const int snr = (int)snr_raw;
    if (rssi_raw == 0 && signal_raw == 0 && snr >= -130 && snr <= -20) return snr;
    // A future, fixed radio firmware fills the documented signal field: -raw/2 dBm.
    if (signal_raw != 0) return -(int)signal_raw / 2;
    return 0;   // unknown: never invented
}

void signalText(char* out, size_t cap, int signal_dbm) {
    if (out == nullptr || cap == 0) return;
    if (signal_dbm == 0) { out[0] = '\0'; return; }
    snprintf(out, cap, "%d dBm", signal_dbm);
}

void signalReadingText(char* out, size_t cap, int signal_dbm) {
    if (out == nullptr || cap == 0) return;
    if (signal_dbm == 0) {
        snprintf(out, cap, "no reading");
        return;
    }
    snprintf(out, cap, "%d dBm", signal_dbm);
}

int signalDbmFromSnrX10(int snr_x10) {
    // 0 = unknown (never heard with stats, or a row from before this build); -90 is the stored form of -36 dBm.
    if (snr_x10 == 0) return 0;
    return (snr_x10 / 10) * 4;
}

bool pathHopLabel(const ContactStore& s, const uint8_t* hash, uint8_t len, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return false;
    out[0] = '\0';
    // 4 bytes too: S525's SIGNED_PLAIN author prefix uses the same rule through authorLabel() below.
    if (hash == nullptr || len < 1 || len > 4) return false;

    int    match = -1;
    size_t found = 0;
    for (size_t i = 0; i < s.count && i < kMaxContacts; ++i) {
        const Contact& c = s.c[i];
        if (contactKeyIncomplete(c.pub)) continue;   // a prefix-only row is not a node
        if (memcmp(c.pub, hash, len) != 0) continue;
        ++found;
        match = (int)i;
        if (found > 1) break;                         // two is already "never guess"
    }
    if (found == 1 && match >= 0 && s.c[match].name[0] != '\0') {
        snprintf(out, cap, "%s", s.c[match].name);
        return true;
    }

    // The hash itself, byte for byte: "86a8" for a 2-byte hash. Lowercase, like every other key we print.
    size_t n = 0;
    for (uint8_t i = 0; i < len && n + 3 <= cap; ++i) {
        const int w = snprintf(out + n, cap - n, "%02x", (unsigned)hash[i]);
        if (w <= 0) break;
        n += (size_t)w;
    }
    return false;
}

bool authorLabel(const ContactStore& s, const uint8_t prefix[4], char* out, size_t cap) {
    // S525: the author of a SIGNED_PLAIN room message is only a 4-byte public-key prefix on the air
    // (BaseChatMesh.cpp:293). Same honesty rule as a path hop: a name only when EXACTLY ONE full-key contact
    // starts with those bytes, otherwise the 8 lowercase hex digits themselves. Never a guess.
    return pathHopLabel(s, prefix, 4, out, cap);
}

void chatMetaText(const MsgMeta& m, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    size_t n = 0;

    if (!m.outgoing) {
        if (m.hops_known) {
            if (m.hops == 0) {
                appendStr(out, cap, &n, "direct");
            } else {
                char hops[24];
                snprintf(hops, sizeof(hops), "%u hop%s", (unsigned)m.hops, m.hops == 1 ? "" : "s");
                appendStr(out, cap, &n, hops);
                if (m.via[0] != '\0') {
                    appendStr(out, cap, &n, " via ");
                    appendStr(out, cap, &n, m.via);
                }
            }
        }
        // S524/S527 rB: the signal replaces the frame size. A live line whose hops are known always names
        // its reading; the vendor's 0 says "no reading", never "0 dBm". A record from before this build
        // (hops_known false, no live signal) stays empty rather than inventing a reading.
        if (m.signal_dbm != 0 || m.hops_known) {
            appendSep(out, cap, &n);
            char s[24];
            signalReadingText(s, sizeof(s), (int)m.signal_dbm);
            appendStr(out, cap, &n, s);
        }
        // `copies` counts the EXTRA copies (the seen ring's drops), so the times heard is copies + 1. Shown from
        // two: one is just "the line that arrived". (S515, Claude review: it printed copies, one too low.)
        if (m.copies >= 1) {
            appendSep(out, cap, &n);
            char c[24];
            snprintf(c, sizeof(c), "heard %u\xC3\x97", (unsigned)m.copies + 1u);
            appendStr(out, cap, &n, c);
        }
        return;
    }

    // Our own line: the delivery word already follows the time, so only echoes live here. S524: no bytes.
    // Our own frame heard back: each echo is a repeat, so ONE echo is already "repeated 1×" (S515, Claude review:
    // it needed two, so a message the mesh repeated once showed nothing).
    if (m.copies >= 1) {
        appendSep(out, cap, &n);
        char c[24];
        snprintf(c, sizeof(c), "repeated %u\xC3\x97", (unsigned)m.copies);
        appendStr(out, cap, &n, c);
    }
}

}  // namespace mc
}  // namespace om
