// SPDX-License-Identifier: MIT
// S526 rA: the Map's colours by MeshCore PAYLOAD TYPE, OverMesh's table (overmesh static/js/app.js:19826-19831,
// OM commit 611e65f). One function, one table, host-tested: the live traces, the panel's selected path and the
// panel rows' type tag / badge / label all read THIS, so a packet's colour cannot mean two things on one page.
//
// RGB888 -> RGB565 here by hand (no LovyanGFX, no theme header), so test/host can compile it on its own.
#pragma once

#include <stdint.h>

namespace om {
namespace ui {

// The MeshCore payload type bytes (firmware/lib/meshcore/Packet.h:19-32).
constexpr uint8_t kTypeReq       = 0x00;
constexpr uint8_t kTypeResponse  = 0x01;
constexpr uint8_t kTypeTxtMsg    = 0x02;
constexpr uint8_t kTypeAck       = 0x03;
constexpr uint8_t kTypeAdvert    = 0x04;
constexpr uint8_t kTypeGrpTxt    = 0x05;
constexpr uint8_t kTypeGrpData   = 0x06;
constexpr uint8_t kTypeAnonReq   = 0x07;
constexpr uint8_t kTypePath      = 0x08;
constexpr uint8_t kTypeTrace     = 0x09;
constexpr uint8_t kTypeMultipart = 0x0A;
constexpr uint8_t kTypeControl   = 0x0B;

inline uint16_t typeRgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (uint16_t)(b >> 3));
}

// OM's table. Anything not listed is #94a3b8 (slate), including 0x0C.. and every future type: a colour is a
// label, never a claim about what the packet contains.
inline uint16_t typeColour(uint8_t type) {
    switch (type) {
        case kTypeReq: return typeRgb565(0xEA, 0xB3, 0x08);        // #eab308 amber
        case kTypeResponse: return typeRgb565(0xF5, 0x9E, 0x0B);   // #f59e0b orange
        case kTypeTxtMsg: return typeRgb565(0x8B, 0x5C, 0xF6);     // #8b5cf6 violet
        case kTypeAck: return typeRgb565(0x22, 0xC5, 0x5E);        // #22c55e green
        case kTypeAdvert: return typeRgb565(0x3B, 0x82, 0xF6);     // #3b82f6 blue
        case kTypeGrpTxt: return typeRgb565(0xA8, 0x55, 0xF7);     // #a855f7 purple
        case kTypeGrpData: return typeRgb565(0xA8, 0x55, 0xF7);    // #a855f7 purple
        case kTypeAnonReq: return typeRgb565(0xEA, 0xB3, 0x08);    // #eab308 amber
        case kTypePath: return typeRgb565(0x14, 0xB8, 0xA6);       // #14b8a6 teal
        case kTypeTrace: return typeRgb565(0xF9, 0x73, 0x16);      // #f97316 orange-red
        case kTypeMultipart: return typeRgb565(0x64, 0x74, 0x8B);  // #64748b slate
        case kTypeControl: return typeRgb565(0x64, 0x74, 0x8B);    // #64748b slate
        default: return typeRgb565(0x94, 0xA3, 0xB8);              // #94a3b8 slate light
    }
}

}  // namespace ui
}  // namespace om
