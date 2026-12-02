// SPDX-License-Identifier: MIT
// The Map page's arithmetic: which tiles fill the screen, how far to shift them, how panning and zooming move,
// and a small cache of already-decoded tiles so a pan does not re-decode the world.
//
// Nothing here touches a screen or a card. The page asks "these tiles", decodes what is missing, blits, and the
// host tests pin the answers (an off-by-one here shows up as a one-pixel seam or a missing row on the glass, which
// is slow to find by eye).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace map {

// The map is addressed in "world pixels" at a zoom: 256 * 2^z square. Panning is an integer pixel inside that.
constexpr int kTilePx = 256;
constexpr int kMinZoom = 9;
constexpr int kMaxZoom = 17;

// ----------------------------------------------------------------------------------------------- S531: half steps
// The pack only has whole levels z9..z17. A HALF step (Ctrl +/-) is drawn from the tiles of the next whole level
// up, scaled by 1/sqrt(2); there is no 17.5 because no z18 records exist.
//
// ONE representation everywhere: `z2 = 2 * zoom`. Whole levels are even (18 = z9, 34 = z17); half steps are odd
// (19 = z9.5 .. 33 = z16.5, but never 35 = z17.5). A function that takes an `int z` still means a WHOLE level and
// its name says so; every map function that can see a half step takes `z2` and is named ...Zoom. That is what
// keeps an old caller from silently reading 14.5 as 14.
constexpr int kMinZoom2 = 2 * kMinZoom;   // 18 = z9
constexpr int kMaxZoom2 = 2 * kMaxZoom;   // 34 = z17 (35 = z17.5 does not exist)
// 1/sqrt(2) as integer thousandths: 7071/10000. The error is 1e-5, under 0.01 px across a 1131 px half-step view.
constexpr int kHalfScaleNum = 7071;
constexpr int kHalfScaleDen = 10000;

constexpr bool zoom2Valid(int z2) { return z2 >= kMinZoom2 && z2 <= kMaxZoom2; }
constexpr bool zoom2Half(int z2) { return (z2 & 1) != 0; }
// The whole level at or below a zoom: 29 -> 14 (where a half step is saved for older builds).
constexpr int zoomWholeFloor(int z2) { return z2 / 2; }
// The level whose tiles are drawn: whole z -> z, half z+0.5 -> z+1.
constexpr int zoomSourceZ(int z2) { return (z2 + 1) / 2; }

// Ctrl +/-: the next HALF step (z2 +- 1), clamped at z9 and z17 (17.5 never exists).
constexpr int zoomHalfStep(int z2, int dir) {
    int n = z2 + (dir > 0 ? 1 : (dir < 0 ? -1 : 0));
    if (n < kMinZoom2) n = kMinZoom2;
    if (n > kMaxZoom2) n = kMaxZoom2;
    return n;
}

// Plain +/-: the next WHOLE level in that direction. From a half step it moves to the adjacent whole level
// (14.5 + -> 15, 14.5 - -> 14); from a whole level it moves a full level (14 + -> 16 in z2 terms).
constexpr int zoomPlainStep(int z2, int dir) {
    if (dir == 0) return z2;
    int n = (dir > 0) ? (zoom2Half(z2) ? z2 + 1 : z2 + 2) : (zoom2Half(z2) ? z2 - 1 : z2 - 2);
    if (n < kMinZoom2) n = kMinZoom2;
    if (n > kMaxZoom2) n = kMaxZoom2;
    return n;
}

struct ViewTiles {
    uint32_t x0 = 0;   // first tile column (absolute)
    uint32_t y0 = 0;   // first tile row (absolute)
    int      cols = 0; // how many columns the screen needs
    int      rows = 0;
    int      shift_x = 0;   // how far the first tile is shifted left, 0..255
    int      shift_y = 0;
    int      count = 0;     // cols * rows, for the caller's loop
};

// Tiles needed to fill w x h from world pixel (wx, wy) at zoom z. The caller clamps wx/wy first
// (clampWorldPixel below), because a view past the edge of the map is a normal state while panning.
// WHOLE LEVELS ONLY: kept for the z9..z17 arithmetic the pack itself uses. Map drawing uses viewTilesForZoom.
ViewTiles viewTilesFor(int z, int64_t wx, int64_t wy, int w, int h);

// S531: the same question for a zoom that may be a half step. wx/wy are at the SOURCE level (zoomSourceZ(z2)).
// A half step needs ceil(w / (1/sqrt2)) world pixels, so a 800 x 430 screen is 1132 x 609 source pixels and can
// need 6 x 4 = 24 source tiles when the view starts mid-tile.
ViewTiles viewTilesForZoom(int z2, int64_t wx, int64_t wy, int w, int h);

// One pan step: move the view by (dx, dy) pixels at zoom z, staying inside the world.
void panBy(int z, int64_t* wx, int64_t* wy, int dx, int dy, int w, int h);

// S531: (dx, dy) are SCREEN pixels, exactly as the key handler produces them; at a half step the source-world
// delta is ceil(dx * 10000 / 7071), whose projection back is dx (a pan still moves 8/64/256 screen px).
void panByZoom(int z2, int64_t* wx, int64_t* wy, int dx, int dy, int w, int h);

// Zoom while keeping the centre of the screen on the same place. Returns the new zoom; wx/wy are rewritten for it.
int zoomTo(int from_z, int to_z, int64_t* wx, int64_t* wy, int w, int h);

// S531: the same for z2, including a half step. The centre is converted through the source level and the display
// scale, so a lat/lon at the screen centre stays within a pixel (host-tested).
int zoomToZoom(int from_z2, int to_z2, int64_t* wx, int64_t* wy, int w, int h);

// Keep a world pixel inside the map at zoom z.
void clampWorldPixel(int z, int64_t* wx, int64_t* wy, int w, int h);
// S531: the same for z2; the visible width/height in SOURCE pixels is what the screen covers at this scale.
void clampWorldPixelZoom(int z2, int64_t* wx, int64_t* wy, int w, int h);

// S531: ONE projection rule for every pixel on the map. A source-world delta -> screen pixels (floor, so a point
// left of the view maps to a negative screen x); and a SCREEN delta -> source-world pixels (ceil, so panning by
// 8 screen px moves exactly 8 screen px after the projection). Both are exact for whole levels (factor 1).
int64_t zoomWorldToScreen(int z2, int64_t delta);
int64_t zoomScreenToWorld(int z2, int64_t delta);
// The source-world span a `screen_px` long screen edge covers (ceil; 800 -> 1132 at a half step).
int64_t zoomWorldSpanForScreen(int z2, int screen_px);

// "z14" / "z14.5", for the zoom chip and the per-frame view log. `out` must hold 8 bytes ("z16.5" is 5 + NUL).
const char* zoomText(int z2, char* out, size_t cap);

// S525: the canvas WIDTH changes when the HEARD panel opens (800 -> 600) or closes. The view is a top-left, so
// keeping the visible CENTRE still is one shift of half the width difference: open +100, close -100. The caller
// clamps afterwards exactly as it does for a pan.
inline void reanchorViewForWidth(int64_t* wx, int old_w, int new_w) {
    if (wx == nullptr || old_w <= 0 || new_w <= 0) return;
    *wx += (int64_t)(old_w - new_w) / 2;
}

// S531: the panel's 800 <-> 600 width change at a zoom that may be a half step. The screen centre is what stays,
// so at a half step the source-world shift is 100 * sqrt2 = 142 px, not 100.
inline void reanchorViewForZoomWidth(int z2, int64_t* wx, int old_w, int new_w) {
    if (wx == nullptr || old_w <= 0 || new_w <= 0) return;
    *wx += zoomScreenToWorld(z2, (old_w - new_w) / 2);
}

// ----------------------------------------------------------------------------------------------- tile cache
// A fixed number of decoded 256x256 RGB565 tiles (128 KiB each: 3.5 MiB of PSRAM at 28 slots), least-recently-used
// evicted. The pixels live with the caller; this only decides WHICH slot holds what.
// A whole-level view is up to 5 x 3 = 15 tiles (800x386 starting mid-tile). S531: a HALF-step view is 1132 x 609
// source pixels for 800 x 430 screen, which is up to 6 x 4 = 24 tiles (starting mid-tile on both axes). 20 slots
// would therefore thrash on every half-step redraw, so this is 28: the 24 visible tiles plus one 4-tile column
// reveal during a pan. Cost: 28 x 256 x 256 x 2 B = 3.5 MiB of PSRAM (each slot 128 KiB), +1.0 MiB over the old
// 20 slots / 2.5 MiB. Buffers are still allocated lazily by map_link, so an old path pays only for what it uses.
constexpr int kCacheSlots = 28;

// A slot is one of three things (S506). Decoding moved off the drawing task, so a slot can be *being written*:
//   Empty   — free; whatever its pixels hold is stale and must not be drawn.
//   Pending — reserved by the decoder, which is writing that buffer right now. It is NOT a hit (the pixels are
//             garbage until the decode finishes) and it must NEVER be evicted, because the decoder holds a raw
//             pointer into that buffer and an eviction would hand the same memory to a second tile.
//   Ready   — decoded; drawable, and evictable.
enum class SlotState : uint8_t { Empty = 0, Pending = 1, Ready = 2 };

struct CacheKey {
    SlotState state = SlotState::Empty;
    uint8_t   z = 0;
    uint32_t  x = 0;
    uint32_t  y = 0;
};

// Tiles the pack does not have (holes at the edge of the data) or that failed to decode are remembered, because
// otherwise the worker asks for them again on every repaint: a permanent hole would become a permanent retry.
constexpr int kFailedSlots = 24;

struct FailedKey {
    bool     used = false;
    uint8_t  z = 0;
    uint32_t x = 0;
    uint32_t y = 0;
};

struct TileCache {
    CacheKey  key[kCacheSlots];
    uint32_t  use[kCacheSlots] = {0};   // higher = more recently used
    uint32_t  tick = 0;
    FailedKey failed[kFailedSlots];
    int       failed_next = 0;

    // Slot holding this tile, or -1. READY tiles only, and it marks the slot as just used. This is the DRAWING
    // path: handing out a pending slot would draw a half-decoded tile.
    int find(uint8_t z, uint32_t x, uint32_t y);

    // Read-only query, no LRU effect: what state is this tile in? Empty when it is in no slot.
    SlotState stateOf(uint8_t z, uint32_t x, uint32_t y) const;

    // Read-only READY lookup, no LRU effect: the slot holding this decoded tile, or -1. The placeholder path
    // uses this instead of find(), because a stand-in must never evict a tile the fill still needs.
    int peek(uint8_t z, uint32_t x, uint32_t y) const;

    // Reserve a slot to decode into: an empty one if there is, else the least recently used READY one. Returns
    // -1 when every slot is pending, which the caller must treat as "try again in a moment", never as a miss.
    // The slot comes back Pending.
    int take(uint8_t z, uint32_t x, uint32_t y);

    // The decode finished. `ok` -> the slot becomes drawable; a failure sends the tile to the failed ring and
    // frees the slot, so its stale pixels are never drawn.
    void commit(int slot, bool ok);

    // The pack has no such tile: remember it, so it is not asked for again.
    void markFailed(uint8_t z, uint32_t x, uint32_t y);
    bool isFailed(uint8_t z, uint32_t x, uint32_t y) const;

    // Clear (e.g. when the pack changes or the card goes away).
    void reset();
};

// ----------------------------------------------------------------------------------------------- placeholders
// While a tile is still Pending/Empty the page draws a scaled stand-in from a tile the cache ALREADY holds,
// rather than the void colour. This section is geometry only; the caller asks the cache whether the named source
// is Ready and blits it without touching the cache's LRU (TileCache::peek).
//
// Zooming IN the stand-in is the parent (z-1) tile's quarter that covers the target, upscaled 2x. Zooming OUT it
// is the four children (z+1), each downscaled 1/2 into its quadrant; a missing child leaves its quadrant void.
constexpr int kPlaceholderMax = 4;

struct Placeholder {
    uint8_t  z = 0;    // source tile
    uint32_t x = 0;
    uint32_t y = 0;
    int      sx = 0;   // source rectangle inside the source 256x256 tile
    int      sy = 0;
    int      sw = 0;
    int      sh = 0;
    int      dx = 0;   // destination rectangle inside the target 256x256 tile
    int      dy = 0;
    int      dw = 0;
    int      dh = 0;
};

// Which way the view is moving decides which stand-in is the right one. Same = first draw or a pan: the
// parent is used, because it is the cheaper single read.
enum class ZoomDir : uint8_t { In = 0, Out = 1, Same = 2 };

// The parent stand-in for tile (z,x,y): exactly one entry. Returns 0 at kMinZoom, where no z8 records exist.
int parentPlaceholder(int z, uint32_t x, uint32_t y, Placeholder* out);

// The four child stand-ins, row-major (top-left, top-right, bottom-left, bottom-right). Returns 0 at kMaxZoom,
// where no z18 records exist, and skips a child past the last tile of z+1.
int childPlaceholder(int z, uint32_t x, uint32_t y, Placeholder* out, int cap);

// ----------------------------------------------------------------------------------------------- what to fetch
// One tile for the worker to decode.
struct TileRequest {
    uint8_t  z = 0;
    uint32_t x = 0;
    uint32_t y = 0;
};

// The most tiles one view can ask for. 5 x 3 fills 800x386; this is headroom for a bigger panel.
constexpr int kMaxRequests = 40;

// The tiles this view is still missing, in the order a person notices them: CENTRE-OUT, so what is under the
// middle of the screen is decoded first and the edges fill in while the eye is still there. Tiles that are
// already Ready, already Pending (the worker is on them) or known missing are not requested.
// Returns the count, or -1 when the view needs more than `cap` requests: a caller bug, said out loud rather
// than silently dropping the edges of the map.
int planTiles(const ViewTiles& vt, uint8_t z, const TileCache& cache, TileRequest* out, int cap);

}  // namespace map
}  // namespace om
