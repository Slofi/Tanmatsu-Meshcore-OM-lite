// SPDX-License-Identifier: MIT
// S525 round 4: MANUAL "My position" (the Tanmatsu has no GPS yet).
//
// The position is OURS, typed by the user from the Map page ('p' = the map centre) or from
// Settings > OM Lite > MAP > My position. It is LOCAL ONLY: it is never put into our adverts, never sent on the
// air. A radio that announces a position it was told by hand is a decision the user has to make, not a side
// effect of a settings row.
//
// This header is the pure part: the stored bytes' validation, the row text, and the map centre of a view.
// NVS lives in main/map_link.cpp; drawing in main/map_page.cpp.
//
// Plain C++17: no IDF, no NVS, no LovyanGFX.
#pragma once

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "map_pack.h"   // lonForWorldPx / latForWorldPx: the SAME slippy maths the markers are placed with
#include "map_view.h"   // kMinZoom / kMaxZoom: the map's own zoom range

namespace om {
namespace map {

struct MyPosition {
    bool    set   = false;
    int32_t lat_e6 = 0;
    int32_t lon_e6 = 0;
};

// A stored position, validated: the same drawable range as positionDrawable() (lat ±90, lon ±180, never 0,0,
// which is what a wiped field looks like). `present` false or a bad value is "not set" — never a guessed place.
inline bool myPositionFromStored(bool present, int32_t lat_e6, int32_t lon_e6, MyPosition* out) {
    if (out == nullptr) return false;
    out->set    = false;
    out->lat_e6 = 0;
    out->lon_e6 = 0;
    if (!present) return false;
    if (lat_e6 < -90000000 || lat_e6 > 90000000) return false;
    if (lon_e6 < -180000000 || lon_e6 > 180000000) return false;
    if (lat_e6 == 0 && lon_e6 == 0) return false;
    out->set    = true;
    out->lat_e6 = lat_e6;
    out->lon_e6 = lon_e6;
    return true;
}

// One micro-degree value at 5 decimals (the ticket's wording: "46.05123"), rounded, sign kept.
inline void myPositionDeg(char* out, size_t cap, int32_t e6) {
    if (out == nullptr || cap == 0) return;
    const bool neg = e6 < 0;
    int64_t    v   = neg ? -(int64_t)e6 : (int64_t)e6;
    // 1e-5 degree = 10 micro-degrees, so rounding to 5 decimals is rounding v/10.
    v = (v + 5) / 10;
    snprintf(out, cap, "%s%lld.%05lld", neg ? "-" : "", (long long)(v / 100000), (long long)(v % 100000));
}

// The MAP row's value: "Not set", or "46.05123, 14.50567".
inline const char* myPositionText(char* out, size_t cap, const MyPosition& p) {
    if (out == nullptr || cap == 0) return "";
    if (!p.set) {
        snprintf(out, cap, "Not set");
        return out;
    }
    char lat[20], lon[20];   // ±180.00000 is 11 bytes; 20 leaves room and keeps the compiler's range check happy
    myPositionDeg(lat, sizeof(lat), p.lat_e6);
    myPositionDeg(lon, sizeof(lon), p.lon_e6);
    snprintf(out, cap, "%s, %s", lat, lon);
    return out;
}

// The centre of a view (top-left world pixel, width/height at zoom z) as micro-degrees. This is what "Set to the
// map centre" stores; it goes through map_pack's inverse, not a second copy of the formula.
inline bool myPositionCentre(int z, int64_t wx, int64_t wy, int w, int h, MyPosition* out) {
    if (out == nullptr || w <= 0 || h <= 0) return false;
    if (z < kMinZoom || z > kMaxZoom) return false;
    const double lat = latForWorldPx(wy + h / 2, z);
    const double lon = lonForWorldPx(wx + w / 2, z);
    return myPositionFromStored(true, (int32_t)llround(lat * 1000000.0), (int32_t)llround(lon * 1000000.0), out);
}

// S531: the same at a zoom that may be a half step. (wx, wy) are at zoomSourceZ(z2); the screen centre is
// converted through the ONE map projection (zoomScreenToWorld), so pick mode's saved point is the crosshair.
inline bool myPositionCentreZoom(int z2, int64_t wx, int64_t wy, int w, int h, MyPosition* out) {
    if (out == nullptr || w <= 0 || h <= 0) return false;
    if (!zoom2Valid(z2)) return false;
    const int     src = zoomSourceZ(z2);
    const int64_t cx  = wx + zoomScreenToWorld(z2, w / 2);
    const int64_t cy  = wy + zoomScreenToWorld(z2, h / 2);
    const double  lat = latForWorldPx(cy, src);
    const double  lon = lonForWorldPx(cx, src);
    return myPositionFromStored(true, (int32_t)llround(lat * 1000000.0), (int32_t)llround(lon * 1000000.0), out);
}

}  // namespace map
}  // namespace om
