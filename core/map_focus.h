// SPDX-License-Identifier: MIT
// S524 round 8: the Map page's TWO focus places and the key routing between them.
//
// With the HEARD panel open there are two places the keys can work: the MAP (pan/zoom) and the LIST
// (pick a transmission). D opens the panel on the MAP, so all four arrows keep panning; Tab moves to the
// LIST; Tab or Esc moves back. This header is the ONE decision, pure and host-tested, so main.cpp only
// performs the action it names.
#pragma once

#include <stdint.h>

#include "keys.h"

namespace om {
namespace ui {

enum class MapFocus : uint8_t { Map = 0, List = 1 };

enum class MapAction : uint8_t {
    None = 0,
    OpenPanel,   // panel closed: D opens it ON THE MAP
    ClosePanel,  // panel open: D, or Esc with MAP focus, closes it (and removes the drawn path)
    LeavePage,   // panel closed + Esc: the router leaves the page
    FocusList,   // Tab with MAP focus
    FocusMap,    // Tab or Esc with LIST focus
    PanUp,
    PanDown,
    PanLeft,
    PanRight,
    ZoomIn,
    ZoomOut,
    ToggleTraces,
    ToggleAll,
    SetMyPosition,   // S525 r4: 'p' = take the map centre as the manual "My position" (local only, never sent)
    SavePick,        // S526 rB: Enter in PICK MODE = save the crosshair point
    CancelPick,      // S526 rB: Esc in PICK MODE = leave it unchanged
    SelUp,
    SelDown,
    TabPrev,         // S527 rA: Left with LIST focus = the previous panel tab (HEARD <- NODES)
    TabNext,         // S527 rA: Right with LIST focus = the next panel tab (HEARD -> NODES)
    OpenMenu,        // Enter on the selected row (NOTHING selected = None: Enter does nothing)
    ClearSelection,  // S526 rA: Esc with a row selected -> fp 0, no path, panel stays open, focus -> MAP
    ToggleNames,     // S526 rA: 'l' shows/hides the node + repeater name labels (markers stay)
    CentreFollow,    // S529 N2: 'c' = centre on My position and turn FOLLOW on (local only)
};

// S526 rA: the pan steps. 64 px is the old kTilePx/4 and stays the plain arrow's step; a modifier picks the
// other two. Kept here (not in map_view) so the key decision and its two steps are host-tested together.
constexpr int kMapPanPxNormal = 64;    // = map::kTilePx / 4 (256 / 4)
constexpr int kMapPanPxShift  = 256;   // = map::kTilePx, Shift ("x4")
constexpr int kMapPanPxCtrl   = 8;     // = map::kTilePx / 32, Ctrl ("/8")

inline int mapPanStepPx(bool shift, bool ctrl) {
    if (ctrl) return kMapPanPxCtrl;   // Ctrl wins if both are held: the finer step is never a surprise
    if (shift) return kMapPanPxShift;
    return kMapPanPxNormal;
}

// One key -> one action. `ch` is the ASCII byte when the event was a KEYBOARD event and the key is Char
// ('\0' otherwise), so '+'/'-'/'t'/'a'/'d' follow the same spelling the rest of the page uses.
// `has_selection` is the panel's sel_fp != 0. S526 rA: Esc is ONE LEVEL PER PRESS, and the ONE decision that needs
// to know whether a row is selected is this function (host-tested in test_map_focus.cpp).
// S526 rB: `picking` is the fixed-crosshair PICK MODE. It owns the keys: arrows pan (+ modifiers), +/- zoom,
// Enter saves, Esc cancels, and EVERY other map key (t/d/a/l/p/c/tab…) is None, so nothing else can change under
// the crosshair. The panel is closed while picking, so this branch is checked first.
// S529 N2: `c` (and `C`) -> CentreFollow wherever the MAP owns the keys: the panel closed, and the panel open
// with MAP focus. The LIST focus keeps Up/Down/Enter (its bar does not offer `c`, exactly as it does not offer
// `d`/`p`). The Chat page's `c` copy key lives inside the Chat branch; the Map page has no text field at all.
inline MapAction mapKeyAction(bool panel_open, MapFocus focus, bool has_selection, tm::Key key, char ch,
                              bool picking = false) {
    if (picking) {
        switch (key) {
            case tm::Key::Up: return MapAction::PanUp;
            case tm::Key::Down: return MapAction::PanDown;
            case tm::Key::Left: return MapAction::PanLeft;
            case tm::Key::Right: return MapAction::PanRight;
            case tm::Key::Enter: return MapAction::SavePick;
            case tm::Key::Esc: return MapAction::CancelPick;
            case tm::Key::Char:
                if (ch == '+' || ch == '=') return MapAction::ZoomIn;
                if (ch == '-') return MapAction::ZoomOut;
                return MapAction::None;   // t/d/a/l/p and every other letter are ignored while picking
            default: return MapAction::None;
        }
    }
    if (!panel_open) {
        switch (key) {
            case tm::Key::Up: return MapAction::PanUp;
            case tm::Key::Down: return MapAction::PanDown;
            case tm::Key::Left: return MapAction::PanLeft;
            case tm::Key::Right: return MapAction::PanRight;
            case tm::Key::Esc: return MapAction::LeavePage;
            case tm::Key::Char:
                if (ch == 'd' || ch == 'D') return MapAction::OpenPanel;
                if (ch == 't' || ch == 'T') return MapAction::ToggleTraces;
                if (ch == 'p' || ch == 'P') return MapAction::SetMyPosition;
                if (ch == 'l' || ch == 'L') return MapAction::ToggleNames;
                if (ch == 'c' || ch == 'C') return MapAction::CentreFollow;
                if (ch == '+' || ch == '=') return MapAction::ZoomIn;
                if (ch == '-') return MapAction::ZoomOut;
                return MapAction::None;
            default: return MapAction::None;
        }
    }

    if (focus == MapFocus::List) {
        switch (key) {
            // Up/Down with NOTHING selected select the newest (top) row; main.cpp does that when fp == 0.
            case tm::Key::Up: return MapAction::SelUp;
            case tm::Key::Down: return MapAction::SelDown;
            // S527 rA: with the LIST focused Left/Right switch the panel tab. With the MAP focused they still
            // pan (the switch below) — the focus place, not the panel, decides.
            case tm::Key::Left: return MapAction::TabPrev;
            case tm::Key::Right: return MapAction::TabNext;
            case tm::Key::Enter: return has_selection ? MapAction::OpenMenu : MapAction::None;
            case tm::Key::Tab: return MapAction::FocusMap;
            case tm::Key::Esc: return has_selection ? MapAction::ClearSelection : MapAction::ClosePanel;
            case tm::Key::Char:
                if (ch == 'd' || ch == 'D') return MapAction::ClosePanel;
                // S526 review (Claude): the LIST bar shows t and l as ON chips, so the keys must work here too
                // (nothing else on the list uses them).
                if (ch == 't' || ch == 'T') return MapAction::ToggleTraces;
                if (ch == 'l' || ch == 'L') return MapAction::ToggleNames;
                // S531 (Claude, Filip): 'a' (all packets) works from the LIST too; it changes what the list shows.
                if (ch == 'a' || ch == 'A') return MapAction::ToggleAll;
                return MapAction::None;
            default: return MapAction::None;
        }
    }

    // MAP focus with the panel open: all four arrows pan, +/- zoom, T traces, A all, L names, P my position,
    // C centre+follow, D closes, Esc clears a selection first (then closes), Tab -> LIST.
    switch (key) {
        case tm::Key::Up: return MapAction::PanUp;
        case tm::Key::Down: return MapAction::PanDown;
        case tm::Key::Left: return MapAction::PanLeft;
        case tm::Key::Right: return MapAction::PanRight;
        case tm::Key::Tab: return MapAction::FocusList;
        // S526 rA: Esc steps back one level: a selected row is cleared first (the panel STAYS open), and only
        // with nothing selected does it close the panel.
        case tm::Key::Esc: return has_selection ? MapAction::ClearSelection : MapAction::ClosePanel;
        case tm::Key::Char:
            if (ch == 'd' || ch == 'D') return MapAction::ClosePanel;
            if (ch == 't' || ch == 'T') return MapAction::ToggleTraces;
            if (ch == 'a' || ch == 'A') return MapAction::ToggleAll;
            if (ch == 'l' || ch == 'L') return MapAction::ToggleNames;
            if (ch == 'p' || ch == 'P') return MapAction::SetMyPosition;
            if (ch == 'c' || ch == 'C') return MapAction::CentreFollow;
            if (ch == '+' || ch == '=') return MapAction::ZoomIn;
            if (ch == '-') return MapAction::ZoomOut;
            return MapAction::None;
        default: return MapAction::None;
    }
}

// ------------------------------------------------------------------------ S529 N2: FOLLOW (the 'c' flag)
// FOLLOW means "the view is about My position": every change of My position re-centres the view (clamped like
// every other move) at the CURRENT zoom. It is RAM only — never an NVS byte — so a reboot can never leave a map
// that silently follows something the user has forgotten about.
//
// The five events, each one a pure decision, so main.cpp only performs them:
//   · 'c'               -> centre now and FOLLOW ON; with no My position, FOLLOW stays OFF and the caller says
//                          "My position is not set: Settings › MAP › My position" (2.5 s);
//   · a pan (any arrow, any modifier) -> FOLLOW OFF (the user chose to look somewhere else);
//   · a zoom            -> FOLLOW STAYS, and the view is re-centred on My position at the new zoom (the ticket:
//                          "zooms about My position");
//   · My position changed (manual save now, GPS later) while FOLLOW is ON -> re-centre at the current zoom;
//   · My position cleared while FOLLOW is ON -> FOLLOW OFF (nothing left to follow).
// Leaving the Map page keeps the flag: it is one bool, the view state already survives the page, and no write
// is involved, so "cheap and safe" is the honest answer (a GPS position that moves while the user is away is
// exactly what he asked to follow).
struct MapFollow {
    bool follow       = false;   // the flag AFTER this event
    bool centre       = false;   // re-centre the view on My position now (the caller clamps)
    bool notice_unset = false;   // My position is not set: say so, do not follow
};

constexpr MapFollow mapFollowCentre(bool my_set) {
    if (!my_set) return MapFollow{false, false, true};
    return MapFollow{true, true, false};
}

constexpr MapFollow mapFollowPan() { return MapFollow{false, false, false}; }

constexpr MapFollow mapFollowZoom(bool follow, bool my_set) {
    const bool on = follow && my_set;   // an unset position cannot be zoomed about: it turns FOLLOW off
    return MapFollow{on, on, false};
}

constexpr MapFollow mapFollowPosition(bool follow, bool my_set, bool moved) {
    if (!my_set) return MapFollow{false, false, false};
    if (follow && moved) return MapFollow{true, true, false};
    return MapFollow{follow, false, false};
}

}  // namespace ui
}  // namespace om

