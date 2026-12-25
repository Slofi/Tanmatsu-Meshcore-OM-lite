// SPDX-License-Identifier: MIT
// S524 round 8: the transmission MENU, the HOP LIST sheet and the DETAILS sheet, as pure text.
//
// The Map page's HEARD list selects a transmission; Enter opens a menu (centre on sender / hop list /
// details). The words in that menu and in both sheets live here, so the host test pins them and the page
// only draws them. Honesty rules carried over from rx_path/chat_meta: a position or a name is printed only
// when the store proves it; a zero-match hop says "unknown", two or more say "N matches", and a leg distance
// appears only when BOTH ends are placed.
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "chat_meta.h"  // S527 rB: signalReadingText, the ONE packet-signal label
#include "mc_dm.h"     // kTypeTxtMsg / kTypeAck / kTypePath
#include "mc_wire.h"   // the MeshCore Packet.h type numbers
#include "rx_log.h"    // mc::rxTypeTag: the ONE short type name

namespace om {
namespace ui {

constexpr int kMaxRxMenuRows  = 3;
constexpr int kRxSheetMaxRows = 8;    // an 8-hop path, or the 8 Details rows
// S527 rA: 96, not 64. The ping timeout's second line is 77 bytes and has to be readable in one sheet row;
// the value column is unchanged, so every existing sheet keeps its layout.
constexpr int kRxSheetLabel   = 96;
constexpr int kRxSheetValue   = 64;
constexpr int kRxHopName      = 24;

// S527 rA: the last three actions belong to the NODES panel's menu. Reusing this one enum means the page's
// existing menu switch and sheet look need no second menu type.
enum class RxMenuAction : uint8_t { CentreSender = 0, HopList, Details, Ping, Manage, ShowOnMap };

struct RxMenuRow {
    RxMenuAction action = RxMenuAction::CentreSender;
    const char*  label  = "";
    const char*  value  = "";
    bool         dim    = false;
};

// The three rows are always present; "Centre on sender" is DIM with the reason when no unique positioned
// contact answers the sender's name. Enter on a dim row runs nothing.
inline int rxMenuRows(bool sender_positioned, RxMenuRow* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    int n = 0;
    out[n++] = {RxMenuAction::CentreSender, "Centre on sender", sender_positioned ? "" : "position unknown",
                !sender_positioned};
    if (n < max) out[n++] = {RxMenuAction::HopList, "Hop list", "", false};
    if (n < max) out[n++] = {RxMenuAction::Details, "Details", "", false};
    return n;
}

// S527 rA: Enter on a NODES row. A repeater (adv type 2) gets Ping and Manage; every other type gets
// "Show on map" and only when the advert carried a position. Returns 0 when there is nothing to offer.
inline int nodeMapMenuRows(uint8_t adv_type, bool has_position, RxMenuRow* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    int n = 0;
    if (adv_type == 2) {
        out[n++] = {RxMenuAction::Ping, "Ping", "", false};
        if (n < max) out[n++] = {RxMenuAction::Manage, "Manage", "", false};
        return n;
    }
    if (has_position && n < max) out[n++] = {RxMenuAction::ShowOnMap, "Show on map", "", false};
    return n;
}

struct RxSheetLine {
    char label[kRxSheetLabel] = "";
    char value[kRxSheetValue] = "";
    bool dim                  = false;
};

// One hop as the page saw it. `matches` is the number of COMPLETE-key contacts whose key starts with the
// hash; `name` is filled only when that number is exactly one. `positioned` means a drawable advert position.
struct RxHopInfo {
    uint8_t hash[3] = {0};
    uint8_t len     = 0;
    int     matches = 0;
    char    name[kRxHopName] = "";
    bool    positioned       = false;
    int32_t lat_e6           = 0;
    int32_t lon_e6           = 0;
};

// The packet's hops in RECEIVED order (index 0 = nearest us, index count-1 = nearest the sender), exactly
// as mc::RxPathResult orders them. The sender end is separate and may be unknown.
struct RxHopPath {
    int       count = 0;
    RxHopInfo hop[kRxSheetMaxRows];
    bool      sender_positioned = false;
    int32_t   sender_lat_e6     = 0;
    int32_t   sender_lon_e6     = 0;
};

inline void rxHashHex(const RxHopInfo& h, char* out, size_t n) {
    if (out == nullptr || n == 0) return;
    size_t at = 0;
    for (uint8_t i = 0; i < h.len && i < 3 && at + 2 < n; ++i)
        at += (size_t)snprintf(out + at, n - at, "%02x", (unsigned)h.hash[i]);
    out[at] = '\0';
}

inline double rxKmBetween(int32_t lat1_e6, int32_t lon1_e6, int32_t lat2_e6, int32_t lon2_e6) {
    constexpr double kPi  = 3.14159265358979323846;
    constexpr double kR   = 6371.0088;
    const double     lat1 = (double)lat1_e6 / 1000000.0;
    const double     lon1 = (double)lon1_e6 / 1000000.0;
    const double     lat2 = (double)lat2_e6 / 1000000.0;
    const double     lon2 = (double)lon2_e6 / 1000000.0;
    const double     dlat = (lat2 - lat1) * kPi / 180.0;
    const double     dlon = (lon2 - lon1) * kPi / 180.0;
    const double     s1   = sin(dlat / 2.0);
    const double     s2   = sin(dlon / 2.0);
    double           h    = s1 * s1 + cos(lat1 * kPi / 180.0) * cos(lat2 * kPi / 180.0) * s2 * s2;
    if (h < 0.0) h = 0.0;
    if (h > 1.0) h = 1.0;
    return 2.0 * kR * atan2(sqrt(h), sqrt(1.0 - h));
}

// Nearest-to-sender first. A direct packet (no repeaters) is one honest line.
inline int rxHopSheetLines(const RxHopPath& p, RxSheetLine* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    if (p.count <= 0) {
        snprintf(out[0].label, sizeof(out[0].label), "Direct, no repeaters");
        out[0].value[0] = '\0';
        out[0].dim      = false;
        return 1;
    }
    int n = 0;
    const int count = p.count > kRxSheetMaxRows ? kRxSheetMaxRows : p.count;
    for (int j = 0; j < count && n < max; ++j, ++n) {
        const int        k = count - 1 - j;   // nearest sender first
        const RxHopInfo& h = p.hop[k];
        char hash[8];
        rxHashHex(h, hash, sizeof(hash));
        const char* who = "unknown";
        char        matches[24];
        if (h.matches > 1) {
            snprintf(matches, sizeof(matches), "%d matches", h.matches);
            who = matches;
        } else if (h.matches == 1 && h.name[0] != '\0') {
            who = h.name;
        }
        snprintf(out[n].label, sizeof(out[n].label), "%d %s %s", j + 1, hash, who);
        out[n].dim = (h.matches == 0);

        if (!h.positioned) {
            snprintf(out[n].value, sizeof(out[n].value), "no position");
        } else {
            int   at   = snprintf(out[n].value, sizeof(out[n].value), "%.5f, %.5f",
                                  (double)h.lat_e6 / 1000000.0, (double)h.lon_e6 / 1000000.0);
            bool  leg  = false;
            double km  = 0.0;
            if (j == 0 && p.sender_positioned) {
                km  = rxKmBetween(p.sender_lat_e6, p.sender_lon_e6, h.lat_e6, h.lon_e6);
                leg = true;
            } else if (j > 0 && p.hop[k + 1].positioned) {
                km  = rxKmBetween(p.hop[k + 1].lat_e6, p.hop[k + 1].lon_e6, h.lat_e6, h.lon_e6);
                leg = true;
            }
            if (leg && at > 0 && (size_t)at < sizeof(out[n].value))
                snprintf(out[n].value + at, sizeof(out[n].value) - (size_t)at, " \xC2\xB7 %.1f km", km);
        }
    }
    return n;
}

// What the Details sheet needs. `heard` is the caller's HH:MM:SS ("" or "unknown" when the clock was not
// usable); `from` is the row's own label ("" when the frame carried none).
// S526 v100 (Claude; Filip: "those labels should be at least more clear what they represent.. and also change the
// 'h' to a capital 'H', otherwise it looks like an hour abbreviation", and "0H -> DIR (as 'direct')").
// The HEARD row's hop badge: "DIR" = 0 hops (heard straight from the sender, flood or direct route alike),
// "3H" = 3 hops all on the map, "3/4H" = 4 hops of which 3 are on the map.
inline void rxHopBadge(uint8_t hops, int placed, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    if (hops == 0) snprintf(out, cap, "DIR");
    else if (placed >= (int)hops) snprintf(out, cap, "%uH", (unsigned)hops);
    else snprintf(out, cap, "%d/%uH", placed < 0 ? 0 : placed, (unsigned)hops);
}

// The copies mark: "" for one copy, else "\xC3\x97N" (the multiplication sign, Latin-1 U+00D7) = heard N times in
// all. It replaces v99's "+N" (= N MORE copies), which read like a count of something else.
inline void rxCopiesMark(uint8_t copies, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    if (copies <= 1) out[0] = '\0';
    else snprintf(out, cap, "\xC3\x97%u", (unsigned)copies);
}

struct RxDetailInfo {
    uint8_t type       = 0;
    char    heard[16]  = "";
    char    from[32]   = "";   // S556 B-5: meshcore::kMaxNameChars (31) + NUL
    uint8_t hops       = 0;
    uint8_t hash_size  = 0;
    int8_t  signal_dbm = 0;
    uint8_t copies     = 1;
    uint8_t route      = 0;   // mc::RouteType as a byte
    int     placed     = -1;  // S526 v100: hops placed on the map; -1 = not known (the row then says only the count)
};

inline const char* rxTypeLongName(uint8_t type) {
    switch (type) {
        case meshcore::kTypeReq: return "request";
        case meshcore::kTypeResponse: return "response";
        case meshcore::kTypeTxtMsg: return "text message";
        case meshcore::kTypeAck: return "ack";
        case meshcore::kTypeAdvert: return "advert";
        case meshcore::kTypeGrpTxt: return "group text";
        case meshcore::kTypeGrpData: return "group data";
        case meshcore::kTypeAnonReq: return "anonymous request";
        case meshcore::kTypePath: return "path";
        case meshcore::kTypeTrace: return "trace";
        case meshcore::kTypeMultipart: return "multipart";
        case meshcore::kTypeControl: return "control";
        case meshcore::kTypeRawCustom: return "raw custom";
        default: return "unknown";
    }
}

inline int rxDetailSheetLines(const RxDetailInfo& d, RxSheetLine* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    int n = 0;
    auto row = [&](const char* label, const char* value) {
        if (n >= max) return;
        snprintf(out[n].label, sizeof(out[n].label), "%s", label);
        snprintf(out[n].value, sizeof(out[n].value), "%s", value);
        out[n].dim = false;
        ++n;
    };
    char tag[8];
    mc::rxTypeTag(d.type, tag);
    char type[32];
    snprintf(type, sizeof(type), "%s %s", tag, rxTypeLongName(d.type));
    row("Type", type);
    row("Heard at", d.heard[0] != '\0' ? d.heard : "unknown");
    row("From", d.from[0] != '\0' ? d.from : "unknown");

    char hops[24];
    // S526 v100: 0 hops reads "Direct" whatever the route (the Route row below still says flood / direct), and a
    // path only partly on the map says how much of it is.
    if (d.hops > 0 && d.placed >= 0 && d.placed < (int)d.hops)
        snprintf(hops, sizeof(hops), "%u, %d on the map", (unsigned)d.hops, d.placed);
    else if (d.hops > 0) snprintf(hops, sizeof(hops), "%u hops", (unsigned)d.hops);
    else snprintf(hops, sizeof(hops), "Direct");
    row("Hops", hops);

    char hash[8];
    if (d.hash_size >= 1 && d.hash_size <= 3) snprintf(hash, sizeof(hash), "%uB", (unsigned)d.hash_size);
    else snprintf(hash, sizeof(hash), "unknown");
    row("Path hash", hash);

    char signal[24];
    mc::signalReadingText(signal, sizeof(signal), (int)d.signal_dbm);
    if (signal[0] != '\0') row("Signal", signal);   // S528: no reading = no row

    char copies[8];
    snprintf(copies, sizeof(copies), "%u", (unsigned)d.copies);
    row("Copies heard", copies);

    const char* route = "unknown";
    if (d.route == 1) route = "flood";
    else if (d.route == 2) route = "scoped flood";
    else if (d.route == 3) route = "direct";
    row("Route", route);
    return n;
}

}  // namespace ui
}  // namespace om
