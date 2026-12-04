// SPDX-License-Identifier: MIT
// The Map page's link: get a tile by (z, x, y), cached, and decode what is missing.
// The rules (which tiles a view needs, panning, zooming, the cache policy, what to fetch and in which order) live
// in core/map_view.* and are tested on the host; this file owns the card handles, the PSRAM buffers, the two
// decoders and the worker task that runs them.
//
// ⚠️ S506: decoding is NOT done on the drawing task any more. A zoom makes twelve tiles miss at once, and twelve
// decodes inside one compose froze the panel for 1.3 s (measured S503). Now drawTile() only hands out tiles that
// are already decoded, showView() tells a worker task what is still missing, and the page repaints as tiles land.
#pragma once

#include <stdint.h>

#include "map_settings.h"   // S514/EST-447: the MAP rows' choices and the last-position write rule
#include "map_packs.h"      // S534 round T: a discovered pack and the pure rules around it
#include "my_position.h"    // S525 r4: the manual "My position" (local only, never sent)
#include "map_view.h"

namespace om {
namespace maplink {

// Once the card is up. Safe to call again after the card is remounted (the worker is started once).
void begin();
bool ready();

// ---------------------------------------------------------------------------------- the page (never decodes here)
// Copy one decoded tile into the caller's panel through `blit`. Returns false when the tile is not decoded yet or
// the pack does not have it: the caller leaves the void colour there, and the worker brings it if it exists.
// The cache lock is held for the length of the blit, so the buffer cannot be evicted out from under the copy.
using TileBlit = void (*)(const uint16_t* px, int tw, int th, int dx, int dy, void* ctx);
bool drawTile(uint8_t z, uint32_t x, uint32_t y, int dx, int dy, TileBlit blit, void* ctx);

// S514: a placeholder blit. Draw a REGION of a decoded tile into a destination rectangle, NEAREST NEIGHBOUR,
// without touching the cache's LRU: a stand-in must never evict a tile the fill still needs. Returns false when
// the source tile is not Ready or every argument is empty.
using TileBlitScaled = void (*)(const uint16_t* px, int tw, int th, int sx, int sy, int sw, int sh, int dx, int dy,
                                int dw, int dh, void* ctx);
bool drawTileScaled(uint8_t z, uint32_t x, uint32_t y, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                    int dh, TileBlitScaled blit, void* ctx);

// S531: a HALF-STEP tile is drawn, not a placeholder, so it must use find() and mark the tile just used. Same
// scaled-nearest-neighbour blit as drawTileScaled, but the source is READY and the LRU sees the read.
bool drawTileScaledAt(uint8_t z, uint32_t x, uint32_t y, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                      int dh, TileBlitScaled blit, void* ctx);

// Hand the worker the tiles this view is missing, centre-out. Cheap and idempotent, so the page calls it on every
// compose. Returns how many tiles were queued, or -1 when the view needs more than the queue holds.
int showView(uint8_t z, const om::map::ViewTiles& vt);

// The worker still has tiles to fetch. While this is true the page keeps its input latency short.
bool busy();
// One or more tiles finished (decoded, or found missing) since the last call: the page should repaint.
bool takeLanded();

// ---------------------------------------------------------------------------------- boot checks (synchronous)
// One-shot: read and decode one tile per pack and log the numbers. The cheapest proof the card and packs are alive.
void probe(double lat, double lon);

// Read one tile and decode it with BOTH decoders, then compare the pixels. The hardware codec is what makes the
// map fast, so this is how the boot log proves it agrees with the software one, colour order included.
void verifyDecoders(double lat, double lon);

// ------------------------------------------------------------------- S514/EST-447: the MAP settings
// The two rows above the map, and the last place it was left. The DECISIONS (which byte is which choice,
// the zoom range, and WHEN a write is allowed) are core/map_settings.h and host-tested; these functions
// only read and write NVS "mcset" after the card/NVS are up. All values are cached, so a Settings row's
// getter called on every draw does no flash read.
// S529 N1: 0 = Ljubljana, 1 = Last position, 2 = My position. The getter returns the RESOLVED choice: a device
// with no `mapstart` key answers My position (the new default), a stored 0 stays an explicit Ljubljana.
uint8_t  mapStartPosition();
bool     setMapStartPosition(uint8_t value); // 0, 1 or 2; anything else is refused
uint8_t  mapStartZoom();                     // 12..17, default 16
bool     setMapStartZoom(uint8_t zoom);

// The Map page's last view. `loadLastView` is false when nothing valid is stored; the caller then starts at
// Ljubljana. `saveLastView` is a no-op for an invalid view, and updates the cache only after NVS accepted it.
bool loadLastView(om::map::SavedView* out);
bool saveLastView(const om::map::SavedView& view);

// S525 r4: the manual MY POSITION, in the same NVS "mcset" namespace (mylat/mylon/myset). Absent = not set.
// Never sent on the air: this board has no GPS and an advert carrying a hand-typed position would be a claim
// the user did not make. Cached like the rows above, so a draw opens no flash.
// S526 rA: 'l' — the node / repeater NAME labels on the map. ON by default, remembered in NVS "mcset" under
// "mapnames" (the same namespace as mylat/lastw), so it survives a restart. Cached like the rows above.
bool namesShown();
bool setNamesShown(bool on);

bool loadMyPosition(om::map::MyPosition* out);
bool saveMyPosition(const om::map::MyPosition& p);   // refused (and the old value kept) when not drawable
bool clearMyPosition();

// One pack's presence and size, for the read-only rows in the MAP section. `dir` is the pack directory name.
// The answer comes from discovery's list, so it costs no card read here.
struct PackStatus {
    bool     present = false;
    uint32_t tiles   = 0;
    uint64_t bytes   = 0;
};
bool packStatus(const char* dir, PackStatus* out);

// ------------------------------------------------------------------------------------ S534 round T: pack list
// What discovery found at boot (or the last begin()), in NAME order, and the switches behind the MAP rows.
int  packCount();
bool packAt(int index, om::map::PackInfo* out);
// T3: on/off by folder name, stored as the NVS OFF list (mcset/mapoffpacks, a slash-separated string; absent
// means every pack ON). Switching OFF frees that pack's caches and drops its decoded tiles. S535 T2 (F4): the
// result says which failure it was (the map still loading vs NVS refusing); the old switch is kept on a failure.
om::map::PackSwitch setPackEnabled(int index, bool on);
// T5: the first ON pack with known bounds (its CENTRE only; the caller keeps the user's Start zoom).
bool firstOnPackStart(om::map::PackStart* out);
// T4: the current frame's attribution (the pack that drew most visible tiles, else the first ON pack covering the
// zoom). Empty when none is known. Bounded; the page clips it to the available pixels.
const char* attributionForFrame();

}  // namespace maplink
}  // namespace om
