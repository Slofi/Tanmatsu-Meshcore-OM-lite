// SPDX-License-Identifier: MIT
// S527 rA: the Map panel's PING (a status request WITHOUT a login) — the two pure decisions and the sheet text.
//
// Upstream fact this port rests on (meshcore-repeater-v1.18.0/MyMesh.cpp): a REQ packet is matched only against
// the repeater's ACL (:623-630 and :663-670), and a node enters that ACL only by a successful login, admin or
// guest (handleLoginReq :90-118). The ACL is saved to flash (:1255, :1324) and loaded at boot (:950), and
// REQ_TYPE_GET_STATUS itself is open to guests (:216). So a status request without a login is answered only by
// a repeater this device logged in to at some time before.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rptr_model.h"
#include "rx_menu.h"   // RxSheetLine: the app's one sheet row

namespace om {
namespace rptr {

// Which slot takes a RESPONSE/PATH that both slots could open. The ping slot is tried FIRST, and only when
// the packet really parses as a status answer: a LOGIN answer sealed for the same key must still reach the
// session, or a ping would swallow its own login. `session_takes` is the session's own decision (a login
// answer while it is logging in, a status answer while it is waiting for one).
enum class PingReplyOwner : uint8_t { None = 0, Ping, Session };

inline PingReplyOwner routePingReply(bool ping_pending, bool opens_with_ping_secret, bool is_status_answer,
                                     bool session_takes) {
    if (ping_pending && opens_with_ping_secret && is_status_answer) return PingReplyOwner::Ping;
    if (session_takes) return PingReplyOwner::Session;
    return PingReplyOwner::None;
}

// Everything the ping sheet draws. Kept plain so the page only copies fields under the link's lock.
struct PingSheet {
    bool     pending   = false;
    bool     answered  = false;
    bool     timed_out = false;
    uint32_t uptimeSec = 0;
    uint16_t battMv    = 0;
    bool     haveSignal = false;
    int8_t   signalDbm  = 0;
    bool     haveRtt    = false;
    uint32_t rttMs      = 0;
    uint8_t  hops       = 0;
};

// The ping sheet's lines, in the app's sheet idiom. Returns the count.
inline int pingSheetLines(const PingSheet& p, om::ui::RxSheetLine* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    auto add = [&](int n, const char* label, const char* value, bool dim = false) {
        if (n >= max) return n;
        out[n].label[0] = '\0';
        out[n].value[0] = '\0';
        if (label != nullptr) snprintf(out[n].label, sizeof(out[n].label), "%s", label);
        if (value != nullptr) snprintf(out[n].value, sizeof(out[n].value), "%s", value);
        out[n].dim = dim;
        return n + 1;
    };

    if (p.pending) return add(0, "Pinging\xE2\x80\xA6", "");

    if (p.answered) {
        char uptime[24] = "n/a";
        char battery[16] = "n/a";
        if (p.uptimeSec != 0) uptimeText(uptime, sizeof(uptime), p.uptimeSec);
        batteryVoltsText(battery, sizeof(battery), p.battMv);
        int n = 0;
        n = add(n, "Uptime", uptime);
        n = add(n, "Battery", battery);
        char signal[24];
        om::mc::signalReadingText(signal, sizeof(signal), p.haveSignal ? (int)p.signalDbm : 0);
        if (signal[0] != '\0') n = add(n, "Signal", signal);   // S528: no reading = no row
        char rtt[20] = "unknown";
        if (p.haveRtt) snprintf(rtt, sizeof(rtt), "%lu ms", (unsigned long)p.rttMs);
        n = add(n, "RTT", rtt);
        char hops[16];
        // The same badge the HEARD rows use ("DIR" / "3H"), with every hop counted as on this reply's path.
        om::ui::rxHopBadge(p.hops, (int)p.hops, hops, sizeof(hops));
        n = add(n, "Hops", hops);
        return n;
    }

    if (p.timed_out) {
        int n = add(0, "No status reply.", "");
        n = add(n, "Repeaters answer only nodes that logged in once (Manage).", "", true);
        n = add(n, "A blank password gives guest access when the repeater has no guest password.", "", true);
        return n;
    }
    return 0;
}

}  // namespace rptr
}  // namespace om
