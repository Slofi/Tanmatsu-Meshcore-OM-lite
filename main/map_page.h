// SPDX-License-Identifier: MIT
// The Map page: the offline Esri Topo tiles from the card, pan and zoom, and the attribution the licence needs.
//
// The page owns no logic it can be wrong about: which tiles a view needs comes from core/map_view.* (host-tested),
// the pixels come from maplink::tile() (cached, decoded from the pack). This file only places them on the panel.
#pragma once

#include <stdint.h>

#include "mc_store.h"
#include "rx_log.h"   // S524 r5: the HEARD panel view
#include "rx_menu.h"  // S524 r8: the transmission menu / hop list / Details sheet text
#include "screen.h"

namespace om {
namespace ui {

struct MapView {
    int64_t wx = 0;   // SOURCE-level world pixel at the view's top-left (zoomSourceZ(z2))
    int64_t wy = 0;
    // S531: z2 = 2 * zoom (whole levels are even, half steps odd). Renamed from `z` on purpose: every caller that
    // used to read a whole level must now say what it does with a half step, and the compiler finds them all.
    int     z2 = 32;   // z16

    // Chrome
    const char* clock = "--:--:--";
    int         battery_pct = -1;
    bool        charging = false;

    // Why the map cannot be drawn, when it cannot: stated on screen instead of an empty page.
    const char* problem = "";

    // S515/EST-466: the nodes ON the map. ONE table holds the radio's nodes and the SD archive's alike, so this is
    // the same store the Nodes page reads and both stores are drawn. Null = no marker layer at all.
    const mc::ContactStore* store = nullptr;
    // The node the node menu's Map item centred on: a gold ring around its marker until the user pans or zooms
    // (main.cpp owns that state, so a key press anywhere clears it the same way).
    const uint8_t* highlight_pub = nullptr;

    // S524 r5: the HEARD panel and the static trace overlay. `rx` null = no panel data (the same honest empty
    // state as an empty ring). The selection and the pinned fingerprint live in main.cpp; this view only draws.
    const mc::RxLog* rx = nullptr;
    // S527 rA: the two tabs. The HEARD tab is the old panel unchanged; NODES is every contact heard this boot,
    // newest first. `now_ms` is the caller's monotonic millis (the age column).
    int      tab          = 0;   // 0 = HEARD, 1 = NODES
    uint32_t now_ms       = 0;
    bool     panel_open   = false;
    bool     traces       = false;
    bool     show_names   = true;    // S526 rA: 'l' — node/repeater label plates (markers always stay)
    bool     screen_on    = true;    // S525: no animation sampling while the panel is dark (nothing costs)
    bool     show_all     = false;   // A: every decoded packet, not only messages + DMs + adverts
    int      panel_sel    = 0;       // index into the newest-first filtered view
    int      panel_scroll = 0;
    // S527 rA: the NODES tab. `nodes_order` is the boot-heard order (indices into `store`); the selection is a
    // KEY (`nodes_sel_pub`, null = nothing selected), so a newer advert inserting a row cannot move the box.
    const int*      nodes_order    = nullptr;
    int             nodes_count    = 0;
    int             nodes_sel      = 0;
    int             nodes_scroll   = 0;
    const uint8_t*  nodes_sel_pub  = nullptr;
    // S527 rA: a ping answer's PATH row fingerprint. The page draws it with the SAME resolver/drawPath the
    // selected HEARD row uses; 0 = none.
    uint32_t ping_fp = 0;
    // S524 r8: WHICH focus place has the keys. D opens the panel on the MAP; Tab moves to the LIST.
    bool     list_focus = false;
    // The selected transmission's fingerprint: its path is drawn whenever the panel is open (on the MAP
    // focus too), so the old separate "pin" state is gone. 0 = NOTHING SELECTED (S526 rA): no path, and no
    // selection box on any row either — the panel opens in this state.
    uint32_t sel_fp = 0;

    // S525 r4: the manual My position (local only, never sent). Drawn as a 2 px accent ring with a dot when
    // `my_set`; `show_my_centre` adds the "centre taken" crosshair for 2 s after 'p'.
    bool    my_set         = false;
    int32_t my_lat_e6      = 0;
    int32_t my_lon_e6      = 0;
    bool    my_gps         = false;   // S535 V: the marker's label says which source it is
    bool    show_my_centre = false;
    // S526 rB: PICK MODE. The centre crosshair gets the steady (not 2 s) centre mark, the top edge says what
    // Enter does, and the hint bar carries only move/zoom/save/cancel. The panel is closed, so it is full width.
    bool    picking        = false;
    // S552-Q: the 'p' Position source pop-up (GPS / Pick on map), over the page and under the hint bar. The
    // two value strings are the live GPS short status and the saved picked coordinate.
    bool pos_source_open  = false;
    int  pos_source_focus = 0;
    bool pos_choice_gps   = false;
    char pos_gps_value[48]    = "";
    char pos_picked_value[40] = "";
    // S529 N2: FOLLOW ('c'): the view is about My position, so the `c` chip reads "follow" and is drawn as an
    // ON chip (gold cap + outline + label) like `t traces` / `a all` / `l names`.
    bool    follow         = false;

    // The transmission menu and its two sheets. The rows/lines are file-scope buffers in main.cpp (no large
    // object on a task stack); this view only points at them.
    bool                menu_open = false;
    int                 menu_focus = 0;
    int                 menu_count = 0;
    const RxMenuRow*    menu_rows = nullptr;
    char                menu_title[40] = "";
    char                menu_sub[48] = "";
    int                 sheet = 0;   // 0 = none, 1 = hop list, 2 = Details, 3 = Ping
    int                 sheet_count = 0;
    const RxSheetLine*  sheet_lines = nullptr;
    char                sheet_title[40] = "";
    char                sheet_sub[48] = "";
    // S556: true when the sheet has more rows than kRxSheetMaxRows and Up/Down scroll it (the Ping sheet).
    bool                sheet_scrollable = false;
    // S556 F5: the Ping sheet's Password entry drawn over the sheet while the user types.
    bool                sheet_pw_edit = false;
    const char*         sheet_pw_text = "";
    size_t              sheet_pw_len = 0;
    size_t              sheet_pw_cursor = 0;
    bool                sheet_pw_remember = true;
};

void drawMap(Screen& s, const MapView& v);

// S531 (Claude): the diagnostic split of drawMap, summed until mapSplitReset() (main task only). Steps in draw
// order: the full clear + status bar, the map/panel background fills, the tiles, the wait for the store lock,
// everything drawn under it (traces, the selected path, node markers, me), the panel (its lock included), the
// per-frame "view z…" log line, and the rest (crosshair, zoom chip, credits, overlay sheets, hint bar).
struct MapSplit {
    int64_t  clear_us = 0, fills_us = 0, tiles_us = 0, lock_us = 0, overlay_us = 0, panel_us = 0, log_us = 0,
             rest_us = 0;
    uint32_t frames = 0;
};
const MapSplit& mapSplit();
void            mapSplitReset();

// S525 round 3: the LIVE trace engine's glue. main.cpp owns the T toggle, the clock and the page/screen state;
// these functions resolve a row once, feed the engine and answer the loop's questions. All are main-task only.
// `show_all` is the panel's A filter (messages + adverts, or every packet).
void mapTracesEnable(uint32_t now_ms, bool show_all);   // T on: replay the newest 12 rows, oldest first, 260 ms apart
void mapTracesDisable();                                // T off: drop everything, spend nothing
void mapTracesFeed(uint32_t now_ms, bool show_all);     // a new HEARD row the panel lists starts its animation
void mapTracesMarkSeenAndDrop(bool show_all);          // away/screen off: drop queued work, never replay it later
bool mapTraceAnimating();                               // in flight or a staggered route still waiting to start
int  mapTraceInFlight();
long mapTraceLastComposeMs();                           // the last frame's compose time, for the cost log

// The map area on the panel, below the chrome. Shared with the key handler so panning and drawing agree.
// S516/EST-482: the Map page has NO page-head band any more (it only said "Map" and "z16"); the canvas now
// starts at the status bar's bottom edge and is 44 px taller. Both numbers keep the hint bar clear.
constexpr int kMapAreaX = 0;
constexpr int kMapAreaY = 26;                    // = kTmStatusH: the status bar's bottom
constexpr int kMapAreaW = 800;
constexpr int kMapAreaH = 480 - 26 - 24;        // = 430: down to the hint bar

// S524 r5: the HEARD panel on the RIGHT is 200 px of the 800, full map height. The map SHRINKS to the remaining
// 600 px — it is not an overlay. This ONE helper is used by the page and by main.cpp's pan/zoom, so the two can
// never disagree about how wide the canvas is.
constexpr int kMapPanelW = 200;
inline int mapDrawW(bool panel_open) { return kMapAreaW - (panel_open ? kMapPanelW : 0); }

// One panel row is 26 px under a 24 px header: 15 rows fit in the 430 px canvas.
constexpr int kHeardHeaderH  = 24;
constexpr int kHeardRowH     = 26;
constexpr int kHeardRows     = (kMapAreaH - kHeardHeaderH) / kHeardRowH;

// The trace overlay's cap, as OM seeds its replay with the newest 12.
constexpr int kMapTraceCap = 12;

}  // namespace ui
}  // namespace om
