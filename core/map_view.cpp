// SPDX-License-Identifier: MIT
#include "map_view.h"

#include <math.h>
#include <stdio.h>

namespace om {
namespace map {

namespace {

int64_t worldSize(int z) { return (int64_t)kTilePx << z; }

// Floor division and modulo for the negative cases panning can produce.
int64_t floorDiv(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b) != 0 && ((a < 0) != (b < 0))) --q;
    return q;
}
int floorMod(int64_t a, int64_t b) {
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return (int)r;
}
// Mathematical ceil division (the screen -> source conversion needs it in both signs).
int64_t ceilDiv(int64_t a, int64_t b) {
    return -floorDiv(-a, b);
}

double scaleForZoom(int z2) {
    return zoom2Half(z2) ? (double)kHalfScaleNum / (double)kHalfScaleDen : 1.0;
}

}  // namespace

int64_t zoomWorldToScreen(int z2, int64_t delta) {
    if (z2 < kMinZoom2) z2 = kMinZoom2;
    if (z2 > kMaxZoom2) z2 = kMaxZoom2;
    if (zoom2Half(z2)) return floorDiv(delta * (int64_t)kHalfScaleNum, (int64_t)kHalfScaleDen);
    return delta;
}

int64_t zoomScreenToWorld(int z2, int64_t delta) {
    if (z2 < kMinZoom2) z2 = kMinZoom2;
    if (z2 > kMaxZoom2) z2 = kMaxZoom2;
    if (zoom2Half(z2)) return ceilDiv(delta * (int64_t)kHalfScaleDen, (int64_t)kHalfScaleNum);
    return delta;
}

int64_t zoomWorldSpanForScreen(int z2, int screen_px) {
    if (screen_px <= 0) return 0;
    return zoomScreenToWorld(z2, (int64_t)screen_px);
}

const char* zoomText(int z2, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return "";
    if (z2 < kMinZoom2) z2 = kMinZoom2;
    if (z2 > kMaxZoom2) z2 = kMaxZoom2;
    if (zoom2Half(z2)) snprintf(out, cap, "z%d.5", zoomWholeFloor(z2));
    else snprintf(out, cap, "z%d", zoomWholeFloor(z2));
    return out;
}

ViewTiles viewTilesForZoom(int z2, int64_t wx, int64_t wy, int w, int h) {
    ViewTiles v;
    if (z2 < kMinZoom2) z2 = kMinZoom2;
    if (z2 > kMaxZoom2) z2 = kMaxZoom2;
    if (w < 0) w = 0;
    if (h < 0) h = 0;

    // The SOURCE level's tiles. A half step covers more source pixels than screen pixels.
    const int     z      = zoomSourceZ(z2);
    const int64_t span_w = zoomWorldSpanForScreen(z2, w);
    const int64_t span_h = zoomWorldSpanForScreen(z2, h);
    const int64_t maxTile = ((int64_t)1 << z) - 1;

    const int64_t tx0 = floorDiv(wx, kTilePx);
    const int64_t ty0 = floorDiv(wy, kTilePx);
    const int     sx  = floorMod(wx, kTilePx);
    const int     sy  = floorMod(wy, kTilePx);

    v.cols = (int)((sx + span_w + kTilePx - 1) / kTilePx);
    v.rows = (int)((sy + span_h + kTilePx - 1) / kTilePx);
    v.shift_x = sx;
    v.shift_y = sy;

    if (tx0 < 0) {
        v.x0 = 0;
    } else if (tx0 > maxTile) {
        v.x0 = (uint32_t)maxTile;
    } else {
        v.x0 = (uint32_t)tx0;
    }
    if (ty0 < 0) {
        v.y0 = 0;
    } else if (ty0 > maxTile) {
        v.y0 = (uint32_t)maxTile;
    } else {
        v.y0 = (uint32_t)ty0;
    }

    if ((int64_t)v.x0 + v.cols - 1 > maxTile) v.cols = (int)(maxTile - (int64_t)v.x0 + 1);
    if ((int64_t)v.y0 + v.rows - 1 > maxTile) v.rows = (int)(maxTile - (int64_t)v.y0 + 1);
    if (v.cols < 1) v.cols = 1;
    if (v.rows < 1) v.rows = 1;
    v.count = v.cols * v.rows;
    return v;
}

ViewTiles viewTilesFor(int z, int64_t wx, int64_t wy, int w, int h) {
    return viewTilesForZoom(2 * z, wx, wy, w, h);
}

void clampWorldPixelZoom(int z2, int64_t* wx, int64_t* wy, int w, int h) {
    if (wx == nullptr || wy == nullptr) return;
    if (z2 < kMinZoom2) z2 = kMinZoom2;
    if (z2 > kMaxZoom2) z2 = kMaxZoom2;
    const int64_t size = worldSize(zoomSourceZ(z2));
    // The view covers this many SOURCE pixels. For a whole level it is exactly w/h, so the old behaviour holds.
    int64_t maxx = size - zoomWorldSpanForScreen(z2, w);
    int64_t maxy = size - zoomWorldSpanForScreen(z2, h);
    if (maxx < 0) maxx = 0;   // a view wider than the map: pin to the top left rather than oscillate
    if (maxy < 0) maxy = 0;
    if (*wx < 0) *wx = 0;
    if (*wy < 0) *wy = 0;
    if (*wx > maxx) *wx = maxx;
    if (*wy > maxy) *wy = maxy;
}

void clampWorldPixel(int z, int64_t* wx, int64_t* wy, int w, int h) {
    clampWorldPixelZoom(2 * z, wx, wy, w, h);
}

void panByZoom(int z2, int64_t* wx, int64_t* wy, int dx, int dy, int w, int h) {
    if (wx == nullptr || wy == nullptr) return;
    *wx += zoomScreenToWorld(z2, dx);
    *wy += zoomScreenToWorld(z2, dy);
    clampWorldPixelZoom(z2, wx, wy, w, h);
}

void panBy(int z, int64_t* wx, int64_t* wy, int dx, int dy, int w, int h) {
    panByZoom(2 * z, wx, wy, dx, dy, w, h);
}

int zoomToZoom(int from_z2, int to_z2, int64_t* wx, int64_t* wy, int w, int h) {
    if (wx == nullptr || wy == nullptr) return from_z2;
    if (from_z2 < kMinZoom2) from_z2 = kMinZoom2;
    if (from_z2 > kMaxZoom2) from_z2 = kMaxZoom2;
    if (to_z2 < kMinZoom2) to_z2 = kMinZoom2;
    if (to_z2 > kMaxZoom2) to_z2 = kMaxZoom2;
    if (to_z2 == from_z2) return from_z2;

    // Keep the CENTRE of the screen on the same place. Convert the centre to the source level of the OLD view,
    // then scale it by the level difference (world pixels double per whole level), then go back through the NEW
    // display scale. Whole -> whole is exactly the old integer shift.
    const double kf = scaleForZoom(from_z2);
    const double kt = scaleForZoom(to_z2);
    const int    sf = zoomSourceZ(from_z2);
    const int    st = zoomSourceZ(to_z2);
    double       cx = (double)*wx + ((double)w / 2.0) / kf;
    double       cy = (double)*wy + ((double)h / 2.0) / kf;
    cx = ldexp(cx, st - sf);
    cy = ldexp(cy, st - sf);
    *wx = (int64_t)llround(cx - ((double)w / 2.0) / kt);
    *wy = (int64_t)llround(cy - ((double)h / 2.0) / kt);
    clampWorldPixelZoom(to_z2, wx, wy, w, h);
    return to_z2;
}

int zoomTo(int from_z, int to_z, int64_t* wx, int64_t* wy, int w, int h) {
    return zoomToZoom(2 * from_z, 2 * to_z, wx, wy, w, h) / 2;
}

// ----------------------------------------------------------------------------------------------- placeholders

int parentPlaceholder(int z, uint32_t x, uint32_t y, Placeholder* out) {
    if (out == nullptr) return 0;
    // z9 is the lowest pack zoom: a parent would be z8, which the pack does not have.
    if (z <= kMinZoom) return 0;
    Placeholder p;
    p.z  = (uint8_t)(z - 1);
    p.x  = x >> 1;
    p.y  = y >> 1;
    p.sx = (int)(x & 1u) * (kTilePx / 2);
    p.sy = (int)(y & 1u) * (kTilePx / 2);
    p.sw = kTilePx / 2;
    p.sh = kTilePx / 2;
    p.dx = 0;
    p.dy = 0;
    p.dw = kTilePx;
    p.dh = kTilePx;
    *out = p;
    return 1;
}

int childPlaceholder(int z, uint32_t x, uint32_t y, Placeholder* out, int cap) {
    if (out == nullptr || cap <= 0) return 0;
    // z17 is the highest zoom: children would be z18, which the pack does not have.
    if (z >= kMaxZoom) return 0;
    if (cap > kPlaceholderMax) cap = kPlaceholderMax;

    const uint32_t child_z    = (uint32_t)(z + 1);
    const uint32_t last_child = (1u << child_z) - 1u;   // z+1 <= 17, so this cannot overflow
    int            n          = 0;
    for (int row = 0; row < 2; row++) {
        for (int col = 0; col < 2; col++) {
            const uint32_t cx = x * 2u + (uint32_t)col;
            const uint32_t cy = y * 2u + (uint32_t)row;
            if (cx > last_child || cy > last_child) continue;   // belt and braces at the world edge
            if (n >= cap) return n;
            Placeholder p;
            p.z  = (uint8_t)child_z;
            p.x  = cx;
            p.y  = cy;
            p.sx = 0;
            p.sy = 0;
            p.sw = kTilePx;
            p.sh = kTilePx;
            p.dx = col * (kTilePx / 2);
            p.dy = row * (kTilePx / 2);
            p.dw = kTilePx / 2;
            p.dh = kTilePx / 2;
            out[n++] = p;
        }
    }
    return n;
}

// ----------------------------------------------------------------------------------------------- tile cache

int TileCache::find(uint8_t z, uint32_t x, uint32_t y) {
    for (int i = 0; i < kCacheSlots; i++) {
        // Ready only: a pending slot's pixels are being written by the decoder right now.
        if (key[i].state == SlotState::Ready && key[i].z == z && key[i].x == x && key[i].y == y) {
            use[i] = ++tick;
            return i;
        }
    }
    return -1;
}

SlotState TileCache::stateOf(uint8_t z, uint32_t x, uint32_t y) const {
    for (int i = 0; i < kCacheSlots; i++) {
        if (key[i].state != SlotState::Empty && key[i].z == z && key[i].x == x && key[i].y == y) {
            return key[i].state;
        }
    }
    return SlotState::Empty;
}

int TileCache::peek(uint8_t z, uint32_t x, uint32_t y) const {
    for (int i = 0; i < kCacheSlots; i++) {
        // No ++tick, no use[] write: a placeholder must not disturb the eviction order.
        if (key[i].state == SlotState::Ready && key[i].z == z && key[i].x == x && key[i].y == y) return i;
    }
    return -1;
}

int TileCache::take(uint8_t z, uint32_t x, uint32_t y) {
    int empty = -1;
    int lru   = -1;
    for (int i = 0; i < kCacheSlots; i++) {
        if (key[i].state == SlotState::Empty) {
            if (empty < 0) empty = i;
            continue;
        }
        // A Pending slot is never a victim: the decoder holds a raw pointer into its buffer.
        if (key[i].state == SlotState::Ready) {
            if (lru < 0 || use[i] < use[lru]) lru = i;
        }
    }
    const int victim = (empty >= 0) ? empty : lru;
    if (victim < 0) return -1;   // everything is pending; the caller must wait, not overwrite

    key[victim].state = SlotState::Pending;
    key[victim].z     = z;
    key[victim].x     = x;
    key[victim].y     = y;
    use[victim]       = ++tick;
    return victim;
}

void TileCache::commit(int slot, bool ok) {
    if (slot < 0 || slot >= kCacheSlots) return;
    if (slot < kCacheSlots && key[slot].state != SlotState::Pending) return;   // not ours to commit
    if (!ok) {
        // Do not leave a half-decoded tile where a draw could find it AND remember the hole, so the worker does
        // not ask for it again on the next repaint.
        markFailed(key[slot].z, key[slot].x, key[slot].y);
        key[slot] = CacheKey{};
        use[slot] = 0;
        return;
    }
    key[slot].state = SlotState::Ready;
    use[slot]       = ++tick;
}

void TileCache::markFailed(uint8_t z, uint32_t x, uint32_t y) {
    failed[failed_next].used = true;
    failed[failed_next].z    = z;
    failed[failed_next].x    = x;
    failed[failed_next].y    = y;
    failed_next              = (failed_next + 1) % kFailedSlots;
}

bool TileCache::isFailed(uint8_t z, uint32_t x, uint32_t y) const {
    for (int i = 0; i < kFailedSlots; i++) {
        const FailedKey& f = failed[i];
        if (f.used && f.z == z && f.x == x && f.y == y) return true;
    }
    return false;
}

void TileCache::reset() {
    for (int i = 0; i < kCacheSlots; i++) {
        key[i] = CacheKey{};
        use[i] = 0;
    }
    for (int i = 0; i < kFailedSlots; i++) failed[i] = FailedKey{};
    failed_next = 0;
    tick        = 0;
}

int planTiles(const ViewTiles& vt, uint8_t z, const TileCache& cache, TileRequest* out, int cap) {
    if (out == nullptr || cap <= 0) return -1;
    if (vt.count > cap) return -1;   // cannot name every tile: say so instead of planning a view with holes

    const int cc = vt.cols - 1;
    const int rr = vt.rows - 1;
    int       n  = 0;
    for (int row = 0; row < vt.rows; row++) {
        for (int col = 0; col < vt.cols; col++) {
            const uint32_t tx = vt.x0 + (uint32_t)col;
            const uint32_t ty = vt.y0 + (uint32_t)row;
            if (cache.stateOf(z, tx, ty) != SlotState::Empty) continue;   // cached, or the worker is on it
            if (cache.isFailed(z, tx, ty)) continue;                      // a hole in the pack: stop asking
            const int dx2   = 2 * col - cc;
            const int dy2   = 2 * row - rr;
            const int score = dx2 * dx2 + dy2 * dy2;
            // Insertion sort, stable: equal scores keep the row-major order they were added in, so the plan is
            // the same list on every call (a test can pin it, and the worker's behaviour does not wander).
            int i = n++;
            while (i > 0) {
                const int pcol = (int)(out[i - 1].x - vt.x0);
                const int prow = (int)(out[i - 1].y - vt.y0);
                const int pc2  = 2 * pcol - cc;
                const int pr2  = 2 * prow - rr;
                if (pc2 * pc2 + pr2 * pr2 <= score) break;
                out[i] = out[i - 1];
                --i;
            }
            out[i].z = z;
            out[i].x = tx;
            out[i].y = ty;
        }
    }
    return n;
}

}  // namespace map
}  // namespace om
