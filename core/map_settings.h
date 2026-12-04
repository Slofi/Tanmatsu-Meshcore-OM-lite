// SPDX-License-Identifier: MIT
// The MAP section's rules (S514/EST-447): which start position, the start zoom range, and WHEN the last
// position may be written to NVS.
//
// The map itself is `map_view.h` + `map_pack.h`; this header is the two settings rows above them and the
// one write rule that keeps a pan from turning into a flash write per keypress.
//
//   * Start position (S529 N1): My position (the NEW default), Last position (where the Map page was left)
//     or Ljubljana. The stored byte is 0 Ljubljana / 1 Last / 2 My position.
//     MIGRATION, and it is a stored-byte question: "never set" and "explicitly Ljubljana" BOTH look like 0 in
//     the byte, so the byte alone cannot tell them apart. What CAN tell them apart is the NVS key's PRESENCE
//     (`nvs_get_u8` returns ESP_OK only when the key exists), so `present` is an argument:
//       · key absent  -> My position (nothing was ever chosen; the ticket's new default);
//       · key 0       -> Ljubljana (the user stored that choice on purpose: kept as it is);
//       · key 1       -> Last position (unchanged);
//       · key 2       -> My position (written by this round);
//       · corrupt     -> Ljubljana, as before (a bad byte must not silently move the map to a stale place).
//     v127 writes nothing to `mapstart` except Settings › MAP › Start position's Enter (main.cpp
//     mapCycleStartPosition -> maplink::setMapStartPosition), so a device that never touched that row has no key.
//   * Start zoom: 12..17, default 16 (today's). A stored value outside the range is the default, not a
//     clamped edge: a corrupt byte must not pick a zoom the user never chose.
//   * The last position is written ON LEAVING the Map page, and while on it at most once a minute. Time is
//     an argument (milliseconds, the device's monotonic clock), so the host tests drive exact instants and
//     the 32-bit wrap is testable.
//
// Plain C++17: no Arduino, no LovyanGFX, no IDF, no NVS, no drawing.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace map {

// --------------------------------------------------------------------------------------------- start position
constexpr uint8_t kStartLjubljana  = 0;   // explicit Ljubljana: the user stored this choice
constexpr uint8_t kStartLast       = 1;   // Last position (the saved view)
constexpr uint8_t kStartMyPosition = 2;   // S529 N1: My position, and the default when nothing is stored

// The NEW default: what a device with no `mapstart` key uses.
constexpr uint8_t kStartPositionDefault = kStartMyPosition;

// One stored byte (+ whether the key exists at all) -> the choice. A present 0 is an EXPLICIT Ljubljana and is
// kept; only an ABSENT key gets the new default; a corrupt byte falls back to Ljubljana, never to a guess.
constexpr uint8_t startPositionFromStored(uint32_t value, bool present) {
    if (!present) return kStartPositionDefault;
    if (value == kStartLjubljana || value == kStartLast || value == kStartMyPosition) return (uint8_t)value;
    return kStartLjubljana;
}

constexpr bool startPositionValid(uint8_t position) {
    return position == kStartLjubljana || position == kStartLast || position == kStartMyPosition;
}

// The row's value: short enough for the value column.
constexpr const char* startPositionLabel(uint8_t position) {
    if (position == kStartLast) return "Last position";
    if (position == kStartMyPosition) return "My position";
    return "Ljubljana";
}

// The sub-page/preview wording, where the default may be spelled out.
constexpr const char* startPositionLongLabel(uint8_t position) {
    if (position == kStartLast) return "Last position";
    if (position == kStartMyPosition) return "My position (default)";
    return "Ljubljana";
}

// Enter: My position -> Last position -> Ljubljana -> My position. A value that is none of the three is
// normalised to the default first, never carried into a neighbour.
constexpr uint8_t startPositionCycle(uint8_t position) {
    if (position == kStartMyPosition) return kStartLast;
    if (position == kStartLast) return kStartLjubljana;
    if (position == kStartLjubljana) return kStartMyPosition;
    return kStartPositionDefault;
}

// S529 N1: WHAT the first draw centres on, once the stored choice is known. The decision is pure; main.cpp does
// the pixels (map_pack's own slippy maths) and the clamp, exactly as it does for every other move.
//   · Last position asked for and a valid saved view exists -> that view (unchanged since S514);
//   · Last position asked for but nothing usable is saved  -> Ljubljana, as today (never a surprise place);
//   · My position asked for and one is stored              -> My position;
//   · My position asked for but none is stored             -> Ljubljana (the ticket's fallback);
//   · Ljubljana                                            -> Ljubljana.
enum class StartCentre : uint8_t { Ljubljana = 0, SavedView = 1, MyPosition = 2, PackBounds = 3 };

// The three-choice rule above, kept with its exact pre-S534 meaning for the tests that pin it.
constexpr StartCentre startCentreFor(uint8_t choice, bool my_set, bool saved_view_ok) {
    if (choice == kStartLast) return saved_view_ok ? StartCentre::SavedView : StartCentre::Ljubljana;
    if (choice == kStartMyPosition && my_set) return StartCentre::MyPosition;
    return StartCentre::Ljubljana;
}

// S534 round T (T5): start where the maps are. When the stored choice would FALL BACK to Ljubljana (Last asked
// for with nothing saved, or My position asked for with none stored) and an ON pack has known bounds, the start
// CENTRE is that pack's centre. S535 T2 (F5): the ZOOM is never the pack's — see startZoomForPackFallback. An
// EXPLICIT Ljubljana (stored 0) is never overridden: the user chose that place. A saved view and a stored My
// position are also unchanged — only the fallback moves.
constexpr StartCentre startCentreForMaps(uint8_t choice, bool my_set, bool saved_view_ok, bool pack_bounds_known) {
    if (choice == kStartLast) {
        if (saved_view_ok) return StartCentre::SavedView;
        return pack_bounds_known ? StartCentre::PackBounds : StartCentre::Ljubljana;
    }
    if (choice == kStartMyPosition) {
        if (my_set) return StartCentre::MyPosition;
        return pack_bounds_known ? StartCentre::PackBounds : StartCentre::Ljubljana;
    }
    return StartCentre::Ljubljana;
}


// ------------------------------------------------------------------------------------------------- start zoom
constexpr int kStartZoomMin     = 12;
constexpr int kStartZoomMax     = 17;
constexpr int kStartZoomDefault = 16;

constexpr int startZoomFromStored(uint32_t value, bool present) {
    if (!present || value < (uint32_t)kStartZoomMin || value > (uint32_t)kStartZoomMax) return kStartZoomDefault;
    return (int)value;
}

// S535 T2 (F5): the whole-level zoom the pack fallback start opens at. Round T took the pack's min zoom here (the
// owner's would have been 9); Start zoom is the user's SAVED choice and a derived value must never override it.
// The pack supplies only the centre, so this returns the Start zoom exactly as stored.
constexpr int startZoomForPackFallback(int start_zoom) { return start_zoom; }

// Enter: 12 -> 13 -> ... -> 17 -> 12. A value outside the range is normalised to the default first, never
// turned into an edge the user did not choose.
constexpr int startZoomCycle(int zoom) {
    if (zoom < kStartZoomMin || zoom > kStartZoomMax) return kStartZoomDefault;
    return zoom >= kStartZoomMax ? kStartZoomMin : zoom + 1;
}

// ----------------------------------------------------------------------------------------- last position write
// At most one write per minute while the map is being panned, plus one when the page is left. A write that
// would not change the stored view is not made at all.
constexpr uint32_t kLastPositionWriteMs = 60u * 1000u;

// `leaving` = the Map page is being left; `changed` = the view moved since the last write; `last_write_ms`
// is 0 when nothing has been written this boot. The subtraction is unsigned on purpose: a 32-bit millisecond
// clock wrapping is a normal event on a device left running for weeks, and it must make the write due rather
// than postpone it for 49 days.
constexpr bool lastPositionWriteDue(bool leaving, bool changed, uint32_t now_ms, uint32_t last_write_ms) {
    if (!changed) return false;
    if (leaving) return true;
    if (last_write_ms == 0) return true;
    return (uint32_t)(now_ms - last_write_ms) >= kLastPositionWriteMs;
}

// -------------------------------------------------------------------------------------------- the saved view
// The Map page's top-left world pixel at the zoom it was left at (`map_view.h` addresses the map in world
// pixels; at z17 the whole world is 256 * 2^17 = 33,554,432 px, so int32 is enough). Kept as the view, not
// as a coordinate, because that is what the page can restore without re-deriving anything.
//
// The SAVED zoom may be any the map itself allows (9..17), not only a start zoom: a view left at z9 must be
// restorable when the start zoom has since been set to z14.
constexpr int kSavedZoomMin = 9;
constexpr int kSavedZoomMax = 17;

struct SavedView {
    bool    valid = false;
    int32_t wx    = 0;     // the top-left world pixel AT THE WIDTH `w`
    int32_t wy    = 0;
    uint8_t z     = 0;
    // S525: the width the top-left was taken at. Records written before this field (no `lastw` key) are 800 wide:
    // that was the only width the map had. A view saved with the HEARD panel open is 600 wide.
    uint16_t w    = 800;
};

// The top-left world pixel for `start_z` that keeps the saved view's CENTRE in the same place. World pixels
// scale by 2 per zoom step, so this is a shift on the centre; the caller clamps the result with
// `map::clampWorldPixel` exactly as it does for the default Ljubljana placement. False when the saved view
// is invalid or either zoom is outside the map's range; the caller then falls back to Ljubljana.
inline bool startViewFromSaved(const SavedView& saved, int start_z, int area_w, int area_h, int64_t* out_wx,
                               int64_t* out_wy) {
    if (!saved.valid || out_wx == nullptr || out_wy == nullptr) return false;
    if (area_w <= 0 || area_h <= 0) return false;
    if ((int)saved.z < kSavedZoomMin || (int)saved.z > kSavedZoomMax) return false;
    if (start_z < kSavedZoomMin || start_z > kSavedZoomMax) return false;

    // S525: the saved top-left belongs to the saved WIDTH. A view saved with the HEARD panel open must restore at
    // the same CENTRE when the panel is closed (and the reverse), so the centre is derived from saved.w, not from
    // today's area_w. Old records have w = 800, which is exactly the old behaviour.
    const int saved_w = saved.w > 0 ? (int)saved.w : area_w;
    int64_t cx = (int64_t)saved.wx + saved_w / 2;
    int64_t cy = (int64_t)saved.wy + area_h / 2;
    const int dz = start_z - (int)saved.z;
    if (dz > 0) {
        cx <<= dz;
        cy <<= dz;
    } else if (dz < 0) {
        cx >>= -dz;
        cy >>= -dz;
    }
    *out_wx = cx - area_w / 2;
    *out_wy = cy - area_h / 2;
    return true;
}

}  // namespace map
}  // namespace om
