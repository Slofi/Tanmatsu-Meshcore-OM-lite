// SPDX-License-Identifier: MIT
// S525 round 3: the Map's LIVE animated traces, ported from OverMesh and the L2's ui/map_trace.*.
//
// A route is kept as GEO points (lat/lon e6) and projected through the CURRENT view on every frame, so a pan or a
// zoom during an animation moves the dot with the map instead of leaving it on a cached pixel. Resolving the
// row's hashes into positioned contacts happens ONCE, when the route is queued (traceBuildRoute).
//
// S551-E: the FALLING STAR (OverMesh S541, static/js/app.js around 23150-23420). The head runs the route at one
// on-screen speed (180 px/s, clamped 900..16000 ms); behind it hangs a long trail capped at 320 screen px, split into
// 10 pieces that fade 0.05 -> 0.95 and widen 1 -> 4.5 px from tail to head. A faint dotted guide (OM: 70 %, weight
// 2.5, dash 3 6, packet colour) shows alone for a 200 ms lead, then the head (white core + colour glow) runs on it.
// On arrival the head + glow + trail burn out over 1600 ms while the trail's back end keeps sliding into the target.
// A direct packet (0 hops) is still a ring 3 -> 26 px over 1400 ms, fading.
//
// Hop order (verified in the vendored MeshCore, Mesh.cpp:344-350): every forwarding repeater APPENDS its own hash
// at the end of the path, so path[0] is the repeater nearest the SENDER and the last hash is nearest us. The dot
// therefore travels sender -> hop[0] -> ... -> last hop -> US. When the user has set a manual My position
// (core/my_position.h), the last leg is the last hop -> me, exactly OM's sender -> hops -> me order; without
// one the route ends at the last resolved hop (the old behaviour). A direct packet with a known sender and a
// My position is ONE leg sender -> me; without a sender it stays a ring, drawn at me when set.
//
// Plain C++17, no LovyanGFX and no IDF: test/host/test_trace_anim.cpp drives every timing and the projection.
#pragma once

#include <algorithm>
#include <stdint.h>

#include "mc_store.h"
#include "rx_log.h"

namespace om {
namespace ui {

constexpr int      kTraceMaxPoints   = 12;    // sender + 8 hops + us, with room to spare
constexpr int      kTraceMaxHops     = 8;     // MeshCore's own path limit
constexpr uint32_t kTraceSpeedPxS    = 180;   // S551-E (OM S541): one speed for every route, screen px/s
constexpr uint32_t kTraceMinMs       = 900;   // a very short path still reads as movement
constexpr uint32_t kTraceMaxMs       = 16000; // a path across a zoomed-in screen does not crawl forever
constexpr uint32_t kTraceTrailPx     = 320;   // longest trail behind the head, in screen pixels
constexpr int      kTraceTrailPieces = 10;    // OM MC_RX_TRAIL_PIECES: faint/thin tail -> bright/thick head
constexpr uint32_t kTraceHopMs       = 550;   // fallback ONLY when a route has no pixel length (S526: 550 ms/hop)
constexpr uint32_t kTraceGuideLeadMs = 200;   // the dotted guide shows first, then the head starts
constexpr uint32_t kTraceFadeMs      = 1600;  // S551-E (OM): burn-out once the head arrives; the trail slides in
constexpr uint32_t kTraceDirectMs    = 1400;
constexpr uint16_t kTraceTailPct     = 35;    // fallback trail fraction (0.35) when the path has no pixel length
constexpr uint8_t  kTraceGuideAlpha  = 179;   // OM MC_RX_GUIDE_OP 0.7 (178.5 -> 179 of 255)
constexpr uint8_t  kTraceGlowAlpha   = 89;    // OM MC_RX_GLOW_OP 0.35 (89.25 -> 89 of 255)
constexpr int16_t  kTraceGlowR       = 9;     // OM glow circleMarker radius 9
constexpr int16_t  kTraceCoreR       = 3;     // OM radius 3.5 px -> Screen::disc r=3 (7 px across)
constexpr int      kTraceGuideDashOn = 3;     // OM dashArray '3 6' (main map)
constexpr int      kTraceGuideDashPeriod = 9;
constexpr int      kTraceGuideWidth  = 2;     // OM weight 2.5 -> 2 px on this panel
constexpr int      kTraceDashOn      = 3;     // S526 rA: pinned bridged legs: 3 px on, 3 px off, 1 px
constexpr int      kTraceDashPeriod  = 6;
constexpr int16_t  kTraceRingStartR  = 3;
constexpr int16_t  kTraceRingMaxR    = 26;
constexpr int      kTraceInFlightMax = 8;     // OM runs 40; this panel's frame budget caps it at 8
constexpr int      kTracePendingMax  = 12;    // the replay seed, and a little headroom
constexpr uint32_t kTraceStaggerMs   = 260;   // the replay's stagger, oldest first (OM)
constexpr int      kTraceSeedMax     = 12;    // rows replayed when T is switched on (OM)

// One georeferenced route point: exactly what the row's resolver produces. This is what the queue and the
// animation keep; a screen pixel exists for one sample only.
struct TraceGeoPt {
    int32_t lat_e6 = 0;
    int32_t lon_e6 = 0;
};

// A screen pixel (the page has already added the map area's origin).
struct TracePt {
    int32_t x = 0;
    int32_t y = 0;
};

// S525 item 1: the ONE conversion from a view-local path pixel to the SCREEN pixel the page draws with. The path
// segments, the hop dots and the hop labels all go through this, so they cannot disagree about the map origin
// again (v90's segments were drawn 26 px above their own dots).
inline TracePt traceScreenPoint(int local_x, int local_y, int origin_x, int origin_y) {
    TracePt p;
    p.x = (int32_t)local_x + (int32_t)origin_x;
    p.y = (int32_t)local_y + (int32_t)origin_y;
    return p;
}

// The screen points of a path, in the SAME order as the resolver's hops. `ok[i]` false = that hop has no
// position; its slot is left untouched and the segment across it is a GAP, never a bridge. Both the segment loop
// and the dot loop read THIS array (see map_page.cpp drawPath), which is the invariant the host test pins.
inline void tracePathScreen(const int* local_x, const int* local_y, const bool* ok, int count, int origin_x,
                            int origin_y, TracePt* out) {
    if (local_x == nullptr || local_y == nullptr || out == nullptr || count <= 0) return;
    if (count > kTraceMaxPoints) count = kTraceMaxPoints;
    for (int i = 0; i < count; ++i) {
        if (ok != nullptr && !ok[i]) continue;
        out[i] = traceScreenPoint(local_x[i], local_y[i], origin_x, origin_y);
    }
}

// One route in micro-degrees, oldest hop first. `hops` is the packet's path hop count (0 = direct); `count` is
// the number of KNOWN points actually drawn. `kind` is the HEARD row's kind, so the page can colour by kind.
struct TraceRoute {
    TraceGeoPt pts[kTraceMaxPoints] = {};
    int        count  = 0;
    uint8_t    hops   = 0;
    uint8_t    kind   = 0;
    uint8_t    type   = 0;    // S526 rA: the MeshCore payload type (typeColour)
    uint32_t   fp     = 0;
    bool       direct = false;
    uint32_t   start_ms = 0;   // when the engine may begin this route (the replay stagger)
};

// Resolve one HEARD row into georeferenced points ONCE. The sender is used when a UNIQUE full-key contact has its
// name (the resolver's own rule); then every hop the whole-route resolver placed, in path order; a hop with no
// positioned contact is skipped, never guessed. S525 r4: when `have_me`, the manual My position is appended as
// the LAST point and is also the resolver's end anchor, so the dot arrives at us.
// False when there is nothing to animate: fewer than 2 points and not a direct route with (at least) one point.
// S526 rA: NO default arguments. Me is part of the route's END, so a caller that forgets it draws a trace that
// stops at the last repeater; the compiler now refuses that instead of falling back to (false, 0, 0).
bool traceBuildRoute(const mc::ContactStore& store, const mc::RxRow& row, TraceRoute* out, bool have_me,
                     int32_t me_lat_e6, int32_t me_lon_e6);

// The queue's OWN route-building path, pure and host-tested (map_page's traceQueueRow calls exactly this). The
// page reads the saved My position once per row and hands it in here; the two live paths (the T replay and the
// feed) cannot disagree about whether the route ends at us.
bool tracePrepareRoute(const mc::ContactStore& store, const mc::RxRow& row, bool have_me, int32_t me_lat_e6,
                       int32_t me_lon_e6, TraceRoute* out);

// The caller's current view: lat/lon e6 -> SCREEN pixel. False = this frame cannot be placed (draw nothing, keep
// the clock running).
typedef bool (*TraceProject)(int32_t lat_e6, int32_t lon_e6, int32_t* x, int32_t* y);

// One trail piece: its own slice of the polyline (including every hop vertex inside the slice), and its style.
// The outer pieces are the faint, thin tail end; the last piece is the bright, thick head end (OM S541).
constexpr int kTracePieceMaxPts = kTraceMaxPoints + 1;

// Deliberately POD (no default member initialisers): the page's g_trace_frames[8] is ~11 KB now, and a
// default-initialised global with constructors would live in .data (flash) instead of .bss. TraceEngine::sample
// writes every field the caller reads; unused piece slots are never looked at.
struct TraceTrailPiece {
    TracePt pts[kTracePieceMaxPts];
    uint8_t count;
    uint8_t alpha;   // 0..255, already multiplied by the burn-out fade
    uint8_t width;   // screen px: 1 at the tail .. 5 at the head (OM 1 .. 4.5)
};

// One route's drawing for ONE frame, valid only for the view it was sampled in.
struct TraceAnimFrame {
    uint32_t fp;
    uint8_t  kind;
    uint8_t  type;       // S526 rA: typeColour(f.type), carried from the row
    bool     live;       // something is animating
    bool     direct;     // a ring, no line
    TracePt  route[kTraceMaxPoints];
    int      routeCount;
    // S551-E: the whole-route dotted hint. OM draws it in the packet's colour, 0.7 opacity, and it fades WITH
    // the burn-out. Zero = no guide (projection failed or the burn-out is over).
    uint8_t  guideAlpha;
    // S551-E: the falling-star trail. 0 pieces during the guide lead and when the trail has collapsed.
    TraceTrailPiece pieces[kTraceTrailPieces];
    int      pieceCount;
    // S551-E: the head. `hasHead` is false during the 200 ms lead (the guide is alone, as in OM).
    TracePt  head;
    bool     hasHead;
    uint8_t  coreAlpha;  // white core; 255 in flight, fades to 0 during the burn-out
    uint8_t  glowAlpha;  // colour glow; kTraceGlowAlpha in flight, fades during the burn-out
    uint32_t durationMs; // flight time from the path's pixel length (or the hop fallback)
    uint16_t burnOutMs;  // ms into the 1600 ms burn-out (0 while in flight or during the lead)
    bool     arrived;
    TracePt  ring;
    int16_t  ringR;
    uint8_t  ringAlpha;
};

// Up to 8 routes in flight, a bounded pending queue, each packet animates ONCE (the caller keys by `fp`). Routes
// are started when their start_ms arrives (the replay staggers them); a late frame starts the clock on time.
class TraceEngine {
  public:
    void reset();
    void drop();                         // discard everything: leave the page / screen off / T off
    bool push(const TraceRoute& route);  // false when this fp is already active or pending
    int  inFlight() const;
    int  pending() const { return pending_count_; }
    bool busy() const { return inFlight() > 0 || pending_count_ > 0; }

    // Start what is due, sample every active route through `project`, write up to `cap` frames, and retire the
    // routes that have arrived AND faded. Returns the number of frames written (0 = nothing to draw).
    int sample(uint32_t now_ms, TraceProject project, TraceAnimFrame* out, int cap);

  private:
    struct Slot {
        bool       active = false;
        TraceRoute route;
        uint32_t   started = 0;
    };
    Slot       active_[kTraceInFlightMax];
    TraceRoute pending_[kTracePendingMax];
    int        pending_count_ = 0;

    bool known(uint32_t fp) const;   // already active or pending
    void promote(uint32_t now_ms);
};

// ------------------------------------------------------------------------ S526 rA: the line geometry, pure
// The offset that makes a bold line the SAME width whatever its angle: across the line's MAJOR axis, i.e. in x
// for a steep line (|dy| > |dx|) and in y for a flat one. The old code always offset in y, so a steep 2 px path
// read ~1 px wide and a flat one 2 px + a halo on one side only. The halo uses the same two offsets.
inline void traceBoldOffset(int x0, int y0, int x1, int y1, int* ox, int* oy) {
    if (ox == nullptr || oy == nullptr) return;
    const int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    const int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    if (dy > dx) {
        *ox = 1;
        *oy = 0;
    } else {
        *ox = 0;
        *oy = 1;
    }
}

// The dotted route line: one step per pixel along the major axis (integer only, no float, no per-pixel length),
// with ONE phase carried across the whole route so the 3-on/3-off pattern is continuous through every corner.
inline int traceDashSteps(int x0, int y0, int x1, int y1) {
    const int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    const int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    return dy > dx ? dy : dx;
}
inline bool traceDashLit(int phase) {
    int p = phase % kTraceDashPeriod;
    if (p < 0) p += kTraceDashPeriod;
    return p < kTraceDashOn;
}

// S551-E: the live trace's guide uses OM's '3 6' dash (period 9), unlike the pinned path's 3/3 bridged legs.
inline bool traceGuideDashLit(int phase) {
    int p = phase % kTraceGuideDashPeriod;
    if (p < 0) p += kTraceGuideDashPeriod;
    return p < kTraceGuideDashOn;
}

// S528 round F (U4): clip a segment to the half-open rect [rx, rx+rw) x [ry, ry+rh) BEFORE stepping it.
// A dotted leg between two antipodal positioned contacts is ~131 000 px at z9, i.e. one loop iteration per
// pixel while that row is selected; after clipping the step count is at most the rect's diagonal. This is the
// same integer Cohen-Sutherland arithmetic as Screen::line (main/screen.cpp), which lives behind the
// framebuffer and is not reachable from the pure core. True when any part remains; on true both endpoints are
// inside the rect (one pixel of each outside edge is brought to the edge).
inline bool traceClipToRect(int* x0, int* y0, int* x1, int* y1, int rx, int ry, int rw, int rh) {
    if (x0 == nullptr || y0 == nullptr || x1 == nullptr || y1 == nullptr) return false;
    if (rw <= 0 || rh <= 0) return false;
    const int cx1 = rx + rw;
    const int cy1 = ry + rh;
    enum : int { kLeft = 1, kRight = 2, kTop = 4, kBottom = 8 };
    auto outcode = [&](int x, int y) {
        int code = 0;
        if (x < rx) code |= kLeft;
        else if (x >= cx1) code |= kRight;
        if (y < ry) code |= kTop;
        else if (y >= cy1) code |= kBottom;
        return code;
    };
    int a0 = outcode(*x0, *y0);
    int a1 = outcode(*x1, *y1);
    if ((a0 | a1) == 0) return true;
    if ((a0 & a1) != 0) return false;   // both outside the same edge: nothing crosses the rect
    const long long dx = (long long)*x1 - *x0;
    const long long dy = (long long)*y1 - *y0;
    for (int guard = 0; guard < 32; ++guard) {
        if ((a0 | a1) == 0) break;
        if ((a0 & a1) != 0) return false;
        const int out = a0 != 0 ? a0 : a1;
        long long x = 0, y = 0;
        if (out & kTop) {
            y = ry;
            x = dx == 0 ? *x0 : (long long)*x0 + (long long)(ry - *y0) * dx / dy;
        } else if (out & kBottom) {
            y = cy1 - 1;
            x = dx == 0 ? *x0 : (long long)*x0 + (long long)(cy1 - 1 - *y0) * dx / dy;
        } else if (out & kLeft) {
            x = rx;
            y = dy == 0 ? *y0 : (long long)*y0 + (long long)(rx - *x0) * dy / dx;
        } else {
            x = cx1 - 1;
            y = dy == 0 ? *y0 : (long long)*y0 + (long long)(cx1 - 1 - *x0) * dy / dx;
        }
        if (out == a0) {
            *x0 = (int)x;
            *y0 = (int)y;
            a0 = outcode(*x0, *y0);
        } else {
            *x1 = (int)x;
            *y1 = (int)y;
            a1 = outcode(*x1, *y1);
        }
    }
    return (a0 | a1) == 0;
}

// S529 G6: the clip the dotted leg actually uses: a STEP-SPACE span, so clipping can neither drop nor add a
// pixel. The per-pixel DDA below advances one step per pixel of the major axis; x(i) and y(i) are monotone
// (integer floor of a linear function), so the steps whose pixel lands inside the half-open rect form ONE
// contiguous index range. Both bounds are binary searches over the SAME formula the loop uses (long long, no
// overflow at the map's coordinates), so the range is the unclipped per-pixel DDA's pixels, nothing else.
// The expanded rect (the map rect + 2 px on every side) bounds `last - first + 1` by the rect's major axis;
// the caller still checks each pixel against the REAL rect, because the expansion is allowed to hold one.
struct TraceStepSpan {
    int first = 0;
    int last  = -1;   // empty when first > last
};
inline TraceStepSpan traceDashSpanInRect(int x0, int y0, int x1, int y1, int rx, int ry, int rw, int rh) {
    TraceStepSpan span;
    if (rw <= 0 || rh <= 0) return span;
    const int n = traceDashSteps(x0, y0, x1, y1);
    if (n <= 0) {
        if (x0 >= rx && x0 < rx + rw && y0 >= ry && y0 < ry + rh) span.first = span.last = 0;
        return span;
    }
    const long long dx = (long long)x1 - x0;
    const long long dy = (long long)y1 - y0;
    auto at = [n](long long base, long long d, int i) {
        return base + d * (long long)i / (long long)n;
    };
    auto first_ge = [&](long long base, long long d, long long want) {   // first i with coord >= want
        int lo = 0, hi = n + 1;
        while (lo < hi) {
            const int m = lo + (hi - lo) / 2;
            if (at(base, d, m) >= want) hi = m;
            else lo = m + 1;
        }
        return lo;   // n + 1 = never
    };
    auto first_lt = [&](long long base, long long d, long long want) {   // first i with coord < want
        int lo = 0, hi = n + 1;
        while (lo < hi) {
            const int m = lo + (hi - lo) / 2;
            if (at(base, d, m) < want) hi = m;
            else lo = m + 1;
        }
        return lo;
    };
    int lo = 0, hi = n;
    if (dx > 0) {
        lo = std::max(lo, first_ge(x0, dx, rx));
        hi = std::min(hi, first_ge(x0, dx, rx + rw) - 1);
    } else if (dx < 0) {
        lo = std::max(lo, first_lt(x0, dx, rx + rw));
        hi = std::min(hi, first_lt(x0, dx, rx) - 1);
    } else if (x0 < rx || x0 >= rx + rw) {
        return span;
    }
    if (dy > 0) {
        lo = std::max(lo, first_ge(y0, dy, ry));
        hi = std::min(hi, first_ge(y0, dy, ry + rh) - 1);
    } else if (dy < 0) {
        lo = std::max(lo, first_lt(y0, dy, ry + rh));
        hi = std::min(hi, first_lt(y0, dy, ry) - 1);
    } else if (y0 < ry || y0 >= ry + rh) {
        return span;
    }
    if (lo <= hi) {
        span.first = lo;
        span.last  = hi;
    }
    return span;
}

// S528 (Filip, option a: "so some of the real path is still shown"): the legs of a SELECTED HEARD row's path.
// The chain is sender, hop 0 .. hop count-1 (path order, last nearest us), me. Every KNOWN point is joined to the
// previous known one: SOLID when they are neighbours in the real chain, BRIDGED (drawn dashed) when one or more
// unpositioned points lie between them, so the real part stays solid and the unknown part reads as unknown. An
// unknown sender or an unknown me is never bridged FROM or TO: the line starts at the first known point and ends
// at the last one. A direct row (count 0) with both ends known is one solid leg sender -> me (heard directly).
constexpr int kTraceLegSender = -1;
constexpr int kTraceLegMe     = -2;
struct TracePathLeg {
    int  from    = 0;      // kTraceLegSender, kTraceLegMe or a hop index
    int  to      = 0;
    bool bridged = false;  // true = unpositioned hop(s) in between: dashed
};
inline int tracePathLegs(bool sender_ok, const bool* hop_ok, int count, bool me_ok, TracePathLeg* out, int max) {
    if (out == nullptr || max <= 0 || count < 0 || (count > 0 && hop_ok == nullptr)) return 0;
    int  n    = 0;
    bool have = false;   // a known point has been seen
    int  prev = 0;
    bool gap  = false;   // an unknown point since `prev`
    auto visit = [&](int id, bool known) {
        if (!known) {
            if (have) gap = true;
            return;
        }
        if (have && n < max) {
            out[n].from    = prev;
            out[n].to      = id;
            out[n].bridged = gap;
            ++n;
        }
        have = true;
        prev = id;
        gap  = false;
    };
    visit(kTraceLegSender, sender_ok);
    for (int i = 0; i < count; ++i) visit(i, hop_ok[i]);
    visit(kTraceLegMe, me_ok);
    return n;
}

}  // namespace ui
}  // namespace om
