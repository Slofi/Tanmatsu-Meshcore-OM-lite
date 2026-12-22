// SPDX-License-Identifier: MIT
// S552-Q / S553-A: the Map's 'p' Position source pop-up (GPS / Pick on map).
//
// 'p' first asks WHERE the position should come from. Row 0 is GPS, row 1 is Pick on map; the row of the
// CURRENT pos_choice is marked current and starts focused. Up/Down move, Enter chooses the focused row,
// 'g'/'G' chooses GPS at once, and 'p'/'P' (S553-A, Filip) closes the pop-up with NO change, exactly like
// Esc: pressing 'p' again while the pop-up is open never starts the pick or selects a position. Pick on map
// is chosen with Down + Enter from the 'p' door. This header is the ONE pure decision; main.cpp only
// performs the action it names.
//
// The pick door matters for the exit rule: a pick started from THIS pop-up (Pick on map + Enter) makes Enter
// in pick mode switch pos_choice to Picked, so the just-picked point is the one used instead of a fresh GPS
// fix. The Settings door (Settings > MAP > My position) keeps today's rule and never touches pos_choice.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "gps.h"
#include "keys.h"

namespace om {
namespace ui {

constexpr int kPosSourceRowCount = 2;

enum class PosSourceRow : uint8_t { Gps = 0, PickOnMap = 1 };

inline constexpr const char* kPosSourceTitle     = "Position source";
inline constexpr const char* kPosSourceGpsLabel  = "GPS";
inline constexpr const char* kPosSourcePickLabel = "Pick on map";
inline constexpr const char* kPosSourceNotSet    = "not set";

inline constexpr const char* kPosSourceGpsNotice         = "Position: GPS";
inline constexpr const char* kPosSourceGpsWaitingNotice  = "Position: GPS, waiting for a fix";
inline constexpr const char* kPosSourceNotSavedNotice    = "Position source not saved";

inline const char* posSourceRowLabel(int row) {
    return row == 1 ? kPosSourcePickLabel : kPosSourceGpsLabel;
}

// Row order is GPS (0) then Pick on map (1). pos_choice 1 = GPS, 0 = Picked (NVS mcgps/pos).
inline int posSourceCurrentRow(bool gps_choice) { return gps_choice ? 0 : 1; }
inline int posSourceInitialFocus(bool gps_choice) { return posSourceCurrentRow(gps_choice); }
inline bool posSourceRowIsCurrent(int row, bool gps_choice) { return row == posSourceCurrentRow(gps_choice); }

inline int posSourceFocusMove(int focus, int delta) {
    int f = focus + delta;
    if (f < 0) f = 0;
    if (f >= kPosSourceRowCount) f = kPosSourceRowCount - 1;
    return f;
}

enum class PosSourceAction : uint8_t { None = 0, MoveUp, MoveDown, ChooseGps, ChoosePick, Close };

// One key -> one action. 'ch' is the ASCII byte only for a KEYBOARD Char event ('\0' otherwise), the same
// spelling core/map_focus.h uses. Enter chooses the focused row; Esc and 'p'/'P' close with no change,
// and only 'g'/'G' is a fast choose key (GPS).
inline PosSourceAction posSourceKeyAction(tm::Key key, char ch, int focus) {
    switch (key) {
        case tm::Key::Up: return PosSourceAction::MoveUp;
        case tm::Key::Down: return PosSourceAction::MoveDown;
        case tm::Key::Esc: return PosSourceAction::Close;
        case tm::Key::Enter:
            return focus <= 0 ? PosSourceAction::ChooseGps : PosSourceAction::ChoosePick;
        case tm::Key::Char:
            if (ch == 'g' || ch == 'G') return PosSourceAction::ChooseGps;
            if (ch == 'p' || ch == 'P') return PosSourceAction::Close;
            return PosSourceAction::None;
        default: return PosSourceAction::None;
    }
}

// "Position: GPS" is only claimed when choosePosition() will really use GNSS: the transport is on AND the
// fix is FRESH. Otherwise the notice says the truth ("waiting for a fix"), while the existing fallback to
// the picked point stays exactly as it is in core/gps.cpp::choosePosition.
inline bool posSourceFreshFix(gps::Source transport, const gps::Fix& fix, uint32_t now_ms) {
    return transport != gps::Source::Off && gps::fixFresh(fix, now_ms);
}

inline const char* posSourceGpsNotice(bool fresh_fix) {
    return fresh_fix ? kPosSourceGpsNotice : kPosSourceGpsWaitingNotice;
}

// The saved picked record as the row's value: "46.051 N 14.506 E" or "not set".
inline const char* posSourcePickedValueText(char* out, size_t cap, bool set, int32_t lat_e6, int32_t lon_e6) {
    if (out == nullptr || cap == 0) return "";
    if (!set) {
        snprintf(out, cap, "%s", kPosSourceNotSet);
        return out;
    }
    char lat[16], lon[16];
    gps::formatCoordinate3(lat, sizeof(lat), lat_e6, true);
    gps::formatCoordinate3(lon, sizeof(lon), lon_e6, false);
    snprintf(out, cap, "%s %s", lat, lon);
    return out;
}

// S553-A2: the Map's fitted pop-up must keep one width while the live GPS status changes. These helpers
// enumerate the real strings core/gps::statusShortText can return (every status word and every uint8_t
// sats count, so no wording is invented here), and let the Map measure them in its real Meta face and use
// the widest for the fitted width while still DRAWING the live string.
inline constexpr size_t kPosSourceGpsStatusBuf = 24;   // longest: "3D fix, 255 sats" plus NUL

template <typename Visit>
inline void posSourceVisitGpsStatusTexts(Visit visit) {
    char     buf[kPosSourceGpsStatusBuf];
    gps::Fix none;
    visit(gps::statusShortText(buf, sizeof(buf), gps::Source::Off, false, false, none, 0));
    visit(gps::statusShortText(buf, sizeof(buf), gps::Source::Uart, false, true, none, 0));
    visit(gps::statusShortText(buf, sizeof(buf), gps::Source::Uart, true, false, none, 0));
    visit(gps::statusShortText(buf, sizeof(buf), gps::Source::Uart, true, true, none, 0));
    gps::Fix fresh;
    fresh.pos_valid  = true;
    fresh.updated_ms = 0;
    // "3D fix" first and sats descending: a tie keeps the longest wording / largest count (255 sats on the
    // shipped tabular-digit Meta face), while any wider digit combination still wins strictly.
    static const uint8_t kKinds[] = {3, 2, 0};
    for (uint8_t kind : kKinds) {
        fresh.fix_type = kind;
        for (int sats = 255; sats >= 0; --sats) {
            fresh.sats = (uint8_t)sats;
            visit(gps::statusShortText(buf, sizeof(buf), gps::Source::Uart, true, true, fresh, 0));
        }
    }
}

// The widest statusShortText output under `measure`, copied into out. A tie keeps the earlier candidate.
template <typename Measure>
inline const char* posSourceWidestGpsStatusText(char* out, size_t cap, Measure measure) {
    if (out == nullptr || cap == 0) return "";
    out[0] = '\0';
    int widest = -1;
    posSourceVisitGpsStatusTexts([&](const char* text) {
        const int w = measure(text);
        if (w > widest) {
            widest = w;
            snprintf(out, cap, "%s", text);
        }
    });
    return out;
}

// Which door started PICK MODE. The flag is cleared to None on every exit (save, cancel, page change).
enum class PickDoor : uint8_t { None = 0, Settings = 1, MapP = 2 };

inline PickDoor pickDoorFrom(bool from_settings) { return from_settings ? PickDoor::Settings : PickDoor::MapP; }

// Enter in pick mode (SavePick) also selects Picked ONLY when this door was the Map's 'p' pop-up.
inline bool pickSaveChoosesPicked(PickDoor door) { return door == PickDoor::MapP; }

// Esc in pick mode (CancelPick) never changes the source (nor the saved point).
inline bool pickCancelChoosesPicked(PickDoor door) {
    (void)door;
    return false;
}

}  // namespace ui
}  // namespace om
