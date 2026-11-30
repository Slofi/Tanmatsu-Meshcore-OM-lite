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
// Enter saves, Esc cancels, and EVERY other map key (t/d/a/l/p/tab…) is None, so nothing else can change under
// the crosshair. The panel is closed while picking, so this branch is checked first.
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
                return MapAction::None;
            default: return MapAction::None;
        }
    }

    // MAP focus with the panel open: all four arrows pan, +/- zoom, T traces, A all, L names, P my position,
    // D closes, Esc clears a selection first (then closes), Tab -> LIST.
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
            if (ch == '+' || ch == '=') return MapAction::ZoomIn;
            if (ch == '-') return MapAction::ZoomOut;
            return MapAction::None;
        default: return MapAction::None;
    }
}

}  // namespace ui
}  // namespace om
