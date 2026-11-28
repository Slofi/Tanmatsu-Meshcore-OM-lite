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
    SelUp,
    SelDown,
    OpenMenu,    // Enter on the selected row
};

// One key -> one action. `ch` is the ASCII byte when the event was a KEYBOARD event and the key is Char
// ('\0' otherwise), so '+'/'-'/'t'/'a'/'d' follow the same spelling the rest of the page uses.
inline MapAction mapKeyAction(bool panel_open, MapFocus focus, tm::Key key, char ch) {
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
                if (ch == '+' || ch == '=') return MapAction::ZoomIn;
                if (ch == '-') return MapAction::ZoomOut;
                return MapAction::None;
            default: return MapAction::None;
        }
    }

    if (focus == MapFocus::List) {
        switch (key) {
            case tm::Key::Up: return MapAction::SelUp;
            case tm::Key::Down: return MapAction::SelDown;
            case tm::Key::Enter: return MapAction::OpenMenu;
            case tm::Key::Tab:
            case tm::Key::Esc: return MapAction::FocusMap;
            case tm::Key::Char:
                if (ch == 'd' || ch == 'D') return MapAction::ClosePanel;
                return MapAction::None;
            default: return MapAction::None;
        }
    }

    // MAP focus with the panel open: all four arrows pan, +/- zoom, T traces, A all, P my position, D closes,
    // Tab -> LIST.
    switch (key) {
        case tm::Key::Up: return MapAction::PanUp;
        case tm::Key::Down: return MapAction::PanDown;
        case tm::Key::Left: return MapAction::PanLeft;
        case tm::Key::Right: return MapAction::PanRight;
        case tm::Key::Tab: return MapAction::FocusList;
        case tm::Key::Esc: return MapAction::ClosePanel;
        case tm::Key::Char:
            if (ch == 'd' || ch == 'D') return MapAction::ClosePanel;
            if (ch == 't' || ch == 'T') return MapAction::ToggleTraces;
            if (ch == 'a' || ch == 'A') return MapAction::ToggleAll;
            if (ch == 'p' || ch == 'P') return MapAction::SetMyPosition;
            if (ch == '+' || ch == '=') return MapAction::ZoomIn;
            if (ch == '-') return MapAction::ZoomOut;
            return MapAction::None;
        default: return MapAction::None;
    }
}

}  // namespace ui
}  // namespace om
