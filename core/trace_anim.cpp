// SPDX-License-Identifier: MIT
// S525 round 3: the Map's live trace model. No LovyanGFX, no IDF: test/host builds this file directly.
#include "trace_anim.h"

#include <math.h>
#include <string.h>

#include "map_nodes.h"   // positionDrawable
#include "rx_path.h"

namespace om {
namespace ui {
namespace {

void appendPoint(TraceRoute* out, int32_t lat_e6, int32_t lon_e6) {
    if (out == nullptr || out->count >= kTraceMaxPoints) return;
    if (out->count > 0 && out->pts[out->count - 1].lat_e6 == lat_e6 &&
        out->pts[out->count - 1].lon_e6 == lon_e6)
        return;   // the sender is the first hop: one point, no zero-length leg
    out->pts[out->count].lat_e6 = lat_e6;
    out->pts[out->count].lon_e6 = lon_e6;
    ++out->count;
}

int32_t isegLen(const TracePt& a, const TracePt& b) {
    const double dx = (double)b.x - (double)a.x;
    const double dy = (double)b.y - (double)a.y;
    return (int32_t)lround(sqrt(dx * dx + dy * dy));
}

// The route as pixels in THIS frame, with the cumulative geometry the pieces/dot need.
struct Geom {
    int     count = 0;
    int32_t total = 0;
    double  exact = 0.0;   // unrounded length, for OM's speed/trail timing
    int32_t start[kTraceMaxPoints] = {};
    int32_t len[kTraceMaxPoints]   = {};
};

void geomOf(const TracePt* pts, int count, Geom* g) {
    g->count = 0;
    g->total = 0;
    g->exact = 0.0;
    if (pts == nullptr || count < 2) return;
    if (count > kTraceMaxPoints) count = kTraceMaxPoints;
    g->count = count;
    for (int i = 0; i < count - 1; ++i) {
        const int32_t l = isegLen(pts[i], pts[i + 1]);
        const double  dx = (double)pts[i + 1].x - (double)pts[i].x;
        const double  dy = (double)pts[i + 1].y - (double)pts[i].y;
        g->start[i] = g->total;
        g->len[i]   = l;
        g->total += l;
        g->exact += sqrt(dx * dx + dy * dy);
    }
}

bool pointAt(const Geom& g, const TracePt* pts, double frac, TracePt* out) {
    if (out == nullptr || pts == nullptr || g.count < 2) return false;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    const double target = frac * (double)g.total;
    double       walked = 0.0;
    for (int i = 0; i < g.count - 1; ++i) {
        const double len = (double)g.len[i];
        if (target <= walked + len || i == g.count - 2) {
            double t = (len > 0.0) ? (target - walked) / len : 0.0;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            out->x = (int32_t)lround((double)pts[i].x + ((double)pts[i + 1].x - (double)pts[i].x) * t);
            out->y = (int32_t)lround((double)pts[i].y + ((double)pts[i + 1].y - (double)pts[i].y) * t);
            return true;
        }
        walked += len;
    }
    return false;
}

// The visible tail between two fractions, including every vertex in between (the L2's traceSlice).
int slice(const Geom& g, const TracePt* pts, double from, double to, TracePt* out, int cap) {
    if (out == nullptr || cap <= 0 || pts == nullptr || g.count < 2) return 0;
    if (from < 0.0) from = 0.0;
    if (to > 1.0) to = 1.0;
    if (to < from) {
        const double t = from;
        from = to;
        to = t;
    }
    int     n = 0;
    TracePt first;
    if (!pointAt(g, pts, from, &first)) return 0;
    out[n++] = first;
    const double a = from * (double)g.total;
    const double b = to * (double)g.total;
    for (int i = 0; i < g.count - 1 && n < cap; ++i) {
        const double end = (double)g.start[i] + (double)g.len[i];
        if (end > a && end < b) out[n++] = pts[i + 1];
    }
    TracePt last;
    if (n < cap && pointAt(g, pts, to, &last)) out[n++] = last;
    return n;
}

void ringAt(const TracePt& p, double t, TraceAnimFrame* out) {
    out->direct    = true;
    out->ring      = p;
    out->ringR     = (int16_t)lround((double)kTraceRingStartR + t * (double)(kTraceRingMaxR - kTraceRingStartR));
    out->ringAlpha = (uint8_t)lround((1.0 - t) * 255.0);
}

}  // namespace

bool traceBuildRoute(const mc::ContactStore& store, const mc::RxRow& row, TraceRoute* out, bool have_me,
                     int32_t me_lat_e6, int32_t me_lon_e6) {
    if (out == nullptr) return false;
    out->count  = 0;
    out->hops   = row.hops;
    out->kind   = row.kind;
    out->type   = row.type;
    out->fp     = row.fp;
    out->direct = row.hops == 0;

    // S556 B-I4: the sender resolves by the row's verified key prefix when it has one (DM/advert), else by
    // the exact sender name (a group text); no match or two matches = no sender point.
    const int sender = mc::rxPathSenderNode(store, row.sender_key, row.sender_key_len, row.label);
    if (sender >= 0 && (size_t)sender < store.count &&
        om::map::positionDrawable(store.c[sender].has_position, store.c[sender].lat_e6, store.c[sender].lon_e6)) {
        appendPoint(out, store.c[sender].lat_e6, store.c[sender].lon_e6);
    }

    // S525 r4: OUR end, when set. It is the END anchor of the resolver too (the last hop is the one nearest us),
    // and it is appended below as the route's final point. Local only: nothing here is ever sent.
    const bool me_ok = have_me && om::map::positionDrawable(true, me_lat_e6, me_lon_e6);

    // The hops, in path order (path[0] nearest the SENDER, last nearest us). Unresolved or unpositioned hops are
    // SKIPPED: the line breaks, it is never bridged through a guess (OM's rule).
    mc::RxPathResult p;
    if (row.hops > 0 &&
        mc::resolveRxPath(store, row.path, row.hops, row.hash_size, &p, me_ok, me_lat_e6, me_lon_e6)) {
        for (int i = 0; i < (int)p.count; ++i) {
            const int node = p.hop[i].node;
            if (node < 0 || (size_t)node >= store.count) continue;
            const mc::Contact& c = store.c[node];
            if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) continue;
            appendPoint(out, c.lat_e6, c.lon_e6);
        }
    }

    // The last leg ends at US (OM: sender -> hops -> me). A direct packet with a known sender becomes ONE leg
    // sender -> me (no ring); with no sender it stays a ring, and the ring is drawn at ME when set (below), else
    // at the sender as before.
    if (me_ok) appendPoint(out, me_lat_e6, me_lon_e6);
    if (out->direct && me_ok && out->count >= 2) out->direct = false;

    // Fewer than two points and not a direct arrival = nothing to animate. A direct arrival with its one point
    // still animates: the expanding ring. With me set and no sender, that one point IS me.
    if (out->count < 2 && !(out->direct && out->count == 1)) return false;
    return true;
}

// S526 rA: the queue path. NOTHING here may substitute a default for ME: the caller passes what it read from the
// saved position, and the route either ends there or (with have_me false) at the last positioned hop.
bool tracePrepareRoute(const mc::ContactStore& store, const mc::RxRow& row, bool have_me, int32_t me_lat_e6,
                       int32_t me_lon_e6, TraceRoute* out) {
    return traceBuildRoute(store, row, out, have_me, me_lat_e6, me_lon_e6);
}

void TraceEngine::reset() {
    for (int i = 0; i < kTraceInFlightMax; ++i) active_[i] = Slot{};
    pending_count_ = 0;
}

void TraceEngine::drop() { reset(); }

bool TraceEngine::known(uint32_t fp) const {
    if (fp == 0) return false;
    for (int i = 0; i < kTraceInFlightMax; ++i) {
        if (active_[i].active && active_[i].route.fp == fp) return true;
    }
    for (int i = 0; i < pending_count_; ++i) {
        if (pending_[i].fp == fp) return true;
    }
    return false;
}

bool TraceEngine::push(const TraceRoute& route) {
    if (route.count <= 0) return false;
    if (known(route.fp)) return false;   // each packet animates ONCE
    if (pending_count_ >= kTracePendingMax) {
        // A full queue drops its oldest pending route (OM/L2 behaviour), never an active one.
        for (int i = 0; i + 1 < pending_count_; ++i) pending_[i] = pending_[i + 1];
        --pending_count_;
    }
    pending_[pending_count_++] = route;
    return true;
}

int TraceEngine::inFlight() const {
    int n = 0;
    for (int i = 0; i < kTraceInFlightMax; ++i)
        if (active_[i].active) ++n;
    return n;
}

void TraceEngine::promote(uint32_t now_ms) {
    int free_slot = -1;
    for (int i = 0; i < kTraceInFlightMax; ++i) {
        if (!active_[i].active) {
            free_slot = i;
            break;
        }
    }
    while (free_slot >= 0 && pending_count_ > 0) {
        int due = -1;
        for (int i = 0; i < pending_count_; ++i) {
            if ((int32_t)(now_ms - pending_[i].start_ms) >= 0) {
                due = i;
                break;
            }
        }
        if (due < 0) break;
        active_[free_slot].active  = true;
        active_[free_slot].route   = pending_[due];
        active_[free_slot].started = pending_[due].start_ms;   // a late frame does not slow the route down
        for (int i = due; i + 1 < pending_count_; ++i) pending_[i] = pending_[i + 1];
        --pending_count_;
        free_slot = -1;
        for (int i = 0; i < kTraceInFlightMax; ++i) {
            if (!active_[i].active) {
                free_slot = i;
                break;
            }
        }
    }
}

int TraceEngine::sample(uint32_t now_ms, TraceProject project, TraceAnimFrame* out, int cap) {
    if (out == nullptr || cap <= 0) return 0;
    promote(now_ms);

    int written = 0;
    for (int i = 0; i < kTraceInFlightMax && written < cap; ++i) {
        Slot&      slot = active_[i];
        TraceRoute& r    = slot.route;
        if (!slot.active) continue;

        TraceAnimFrame f;
        f.fp         = r.fp;
        f.kind       = r.kind;
        f.type       = r.type;
        f.live       = false;
        f.direct     = false;
        f.routeCount = 0;
        f.guideAlpha = 0;
        f.pieceCount = 0;
        f.head       = TracePt{};
        f.hasHead    = false;
        f.coreAlpha  = 0;
        f.glowAlpha  = 0;
        f.durationMs = 0;
        f.burnOutMs  = 0;
        f.arrived    = false;
        f.ring       = TracePt{};
        f.ringR      = 0;
        f.ringAlpha  = 0;

        // Project the GEO route through THIS frame's view: the pan/zoom fix. A point that cannot be placed makes
        // this frame draw nothing, but the clock keeps running (the route is not lost).
        TracePt px[kTraceMaxPoints];
        bool    ok = (project != nullptr);
        if (ok) {
            for (int k = 0; k < r.count; ++k) {
                int32_t x = 0, y = 0;
                if (!project(r.pts[k].lat_e6, r.pts[k].lon_e6, &x, &y)) {
                    ok = false;
                    break;
                }
                px[k].x = x;
                px[k].y = y;
            }
        }

        const uint32_t elapsed = now_ms - slot.started;   // wrap-safe unsigned difference
        if (r.direct) {
            const uint32_t dur = kTraceDirectMs;
            if (elapsed >= dur) {
                slot.active = false;
                continue;
            }
            f.live = true;
            if (ok && r.count > 0) ringAt(px[0], (double)elapsed / (double)dur, &f);
            out[written++] = f;
            continue;
        }

        // S551-E: the falling-star schedule (OM S541, app.js:23160-23240).
        //  · flight time = path's screen pixel length / 180 px/s, clamped 900..16000 ms;
        //  · a route with no pixel length falls back to the old per-hop timing and 35 % trail;
        //  · trail fraction = min(1, 320 px / path length), so a short path trails back to its sender;
        //  · 200 ms of guide alone, then the head runs, then a 1600 ms burn-out while the trail slides in.
        const int      legs = r.count > 1 ? r.count - 1 : 1;
        uint32_t       dur  = (uint32_t)legs * kTraceHopMs;
        double         trailFrac = (double)kTraceTailPct / 100.0;

        if (!ok || r.count < 2) {
            if (elapsed >= kTraceGuideLeadMs + dur + kTraceFadeMs) {
                slot.active = false;
                continue;
            }
            f.durationMs = dur;
            f.live       = true;   // live, but no pixels this frame
            out[written++] = f;
            continue;
        }

        Geom g;
        geomOf(px, r.count, &g);
        f.routeCount = r.count;
        for (int k = 0; k < r.count; ++k) f.route[k] = px[k];

        if (g.exact > 0.0) {
            const double ms = g.exact * 1000.0 / (double)kTraceSpeedPxS;
            dur = (uint32_t)lround(ms);
            if (dur < kTraceMinMs) dur = kTraceMinMs;
            if (dur > kTraceMaxMs) dur = kTraceMaxMs;
            trailFrac = (double)kTraceTrailPx / g.exact;
            if (trailFrac > 1.0) trailFrac = 1.0;
        }
        f.durationMs = dur;

        const uint32_t total = kTraceGuideLeadMs + dur + kTraceFadeMs;
        if (elapsed >= total) {
            slot.active = false;
            continue;
        }
        f.live = true;

        double   headF = 0.0;
        double   backF = 0.0;
        double   fade  = 1.0;
        if (elapsed < kTraceGuideLeadMs) {
            // The dotted guide shows alone first (OM MC_RX_GUIDE_LEAD_MS): no head, no trail.
            f.guideAlpha = kTraceGuideAlpha;
            out[written++] = f;
            continue;
        }

        const uint32_t run = elapsed - kTraceGuideLeadMs;
        if (run <= dur) {
            headF = dur > 0 ? (double)run / (double)dur : 1.0;
            backF = headF > trailFrac ? headF - trailFrac : 0.0;
        } else {
            // Arrived: the head + glow fade out while the trail's back end keeps sliding INTO the
            // target at the flight's own pace — like a meteor burning out (OM S541).
            const uint32_t into = run - dur;
            fade                = 1.0 - (double)into / (double)kTraceFadeMs;
            f.arrived           = true;
            f.burnOutMs         = (uint16_t)into;
            headF               = 1.0;
            backF               = 1.0 - trailFrac + (double)into / (double)dur;
            if (backF < 0.0) backF = 0.0;
            if (backF > 1.0) backF = 1.0;
        }

        f.guideAlpha = (uint8_t)lround(fade * (double)kTraceGuideAlpha);
        if (!f.arrived) {
            f.coreAlpha = 255;
            f.glowAlpha = kTraceGlowAlpha;
        } else {
            f.coreAlpha = (uint8_t)lround(fade * 255.0);
            f.glowAlpha = (uint8_t)lround(fade * (double)kTraceGlowAlpha);
        }
        f.hasHead = pointAt(g, px, headF, &f.head);

        // The visible trail [backF, headF] split into OM's 10 equal pieces, each sliced along the polyline
        // (slice() keeps every hop vertex inside a piece, so a piece can bend across a hop).
        const double lenF = headF - backF;
        if (lenF > 0.0) {
            f.pieceCount = kTraceTrailPieces;
            for (int i = 0; i < kTraceTrailPieces; ++i) {
                TraceTrailPiece& p = f.pieces[i];
                const double t = kTraceTrailPieces > 1 ? (double)i / (double)(kTraceTrailPieces - 1) : 1.0;
                int w = (int)lround(1.0 + 3.5 * t);   // OM: 1 -> 4.5 px
                if (w < 1) w = 1;
                p.width = (uint8_t)w;
                p.alpha = (uint8_t)lround((0.05 + 0.9 * t) * fade * 255.0);   // OM: 0.05 -> 0.95
                const double from = backF + lenF * (double)i / (double)kTraceTrailPieces;
                const double to   = backF + lenF * (double)(i + 1) / (double)kTraceTrailPieces;
                p.count           = (uint8_t)slice(g, px, from, to, p.pts, kTracePieceMaxPts);
            }
        }
        out[written++] = f;
    }
    return written;
}

}  // namespace ui
}  // namespace om
