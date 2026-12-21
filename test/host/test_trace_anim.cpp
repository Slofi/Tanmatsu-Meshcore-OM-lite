// SPDX-License-Identifier: MIT
// S525 round 3: the live trace model, the screen-point invariant and the two viewport fixes. Every timing here is
// driven by explicit milliseconds. S551-E pins the falling-star schedule (OM S541): 180 px/s clamped 900..16000 ms,
// the 320 px trail cap, 10 pieces fading 0.05 -> 0.95 and widening 1 -> 4.5 px, the 200 ms guide lead, the 1600 ms
// burn-out with the trail sliding into the target, and the direct 1400 ms ring.
#include <math.h>
#include <set>
#include <utility>
#include <stdio.h>
#include <string.h>

#include "map_settings.h"
#include "map_view.h"
#include "rx_log.h"
#include "trace_anim.h"
#include "type_colour.h"   // S526 rA: payload-type colours

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
            return;                                                       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
            return;                                                                  \
        }                                                                            \
    } while (0)

int addContact(om::mc::ContactStore& s, const uint8_t* key, uint8_t type, const char* name, int32_t lat_e6,
               int32_t lon_e6, bool has_pos = true) {
    if (s.count >= s.cap) return -1;
    const int        i = (int)s.count++;
    om::mc::Contact& c = s.c[i];
    c                  = om::mc::Contact{};
    memcpy(c.pub, key, 32);
    if (c.pub[4] == 0) c.pub[4] = 0xA5;
    snprintf(c.name, sizeof(c.name), "%s", name);
    c.type         = type;
    c.has_position = has_pos;
    c.lat_e6       = lat_e6;
    c.lon_e6       = lon_e6;
    return i;
}

void key1(uint8_t* out, uint8_t a) {
    memset(out, 0, 32);
    out[0] = a;
    out[1] = 0x77;
    out[2] = 0x55;
    out[3] = 0x33;
    out[4] = 0x11;
}

// Identity-ish projection: e6 -> /1000 px, with a pan offset the test can move between frames.
int32_t g_pan_x = 0;
int32_t g_pan_y = 0;
bool projectLatLon(int32_t lat_e6, int32_t lon_e6, int32_t* x, int32_t* y) {
    if (x == nullptr || y == nullptr) return false;
    *x = lon_e6 / 1000 + g_pan_x;
    *y = lat_e6 / 1000 + g_pan_y;
    return true;
}

bool projectFail(int32_t, int32_t, int32_t*, int32_t*) { return false; }

// --------------------------------------------------------------- item 1: segments and dots share the screen point
void testScreenPointInvariant() {
    // Three view-local path points. S525's bug: drawSeg got these numbers raw while the dots added kMapAreaY.
    const int  lx[3] = {10, 200, 330};
    const int  ly[3] = {0, 40, 90};
    const bool ok[3] = {true, true, true};
    om::ui::TracePt out[3];
    om::ui::tracePathScreen(lx, ly, ok, 3, 0, 26, out);

    // The hop dots' centres (what drawPath uses for s.disc) and the segment ends (what drawSeg uses) are THE SAME
    // array. For every hop this is the invariant v90 broke: got y 0 (view-local), want y 26 (screen).
    for (int i = 0; i < 3; ++i) {
        CHECK_EQ(out[i].x, lx[i]);
        CHECK_EQ(out[i].y, ly[i] + 26);
    }
    // A segment A->B ends exactly on B's dot centre.
    CHECK_EQ(out[1].x, 200);
    CHECK_EQ(out[1].y, 66);

    // A missing hop is a GAP: its slot must not be used, and the caller checks ok[] before drawing.
    const bool gap[3] = {true, false, true};
    om::ui::TracePt g[3];
    g[1].x = 12345;
    g[1].y = 54321;
    om::ui::tracePathScreen(lx, ly, gap, 3, 0, 26, g);
    CHECK_EQ(g[1].x, 12345);   // untouched
    CHECK_EQ(g[1].y, 54321);
}

// ------------------------------------------------------------ item 2: the canvas width changes, the centre does not
void testReanchor() {
    int64_t wx = 5000;
    // HEARD panel OPEN: 800 -> 600, the top-left moves right by half the difference (100).
    om::map::reanchorViewForWidth(&wx, 800, 600);
    CHECK_EQ(wx, 5100);
    // The centre in world pixels is identical: old 5000 + 400, new 5100 + 300.
    CHECK_EQ(5000 + 800 / 2, 5100 + 600 / 2);
    // CLOSE: 600 -> 800, the reverse shift.
    om::map::reanchorViewForWidth(&wx, 600, 800);
    CHECK_EQ(wx, 5000);
    // nullptr is a no-op, never a crash.
    om::map::reanchorViewForWidth(nullptr, 800, 600);
}

void testSavedView() {
    // An OLD record: no width key existed, so 800 is what it means. Restoring at 800 must be unchanged.
    om::map::SavedView old;
    old.valid = true;
    old.wx    = 1000;
    old.wy    = 2000;
    old.z     = 16;
    int64_t wx = 0, wy = 0;
    CHECK(om::map::startViewFromSaved(old, 16, 800, 430, &wx, &wy));
    CHECK_EQ(wx, 1000);
    CHECK_EQ(wy, 2000);

    // A view saved with the panel OPEN (600 wide, top-left 1100). Its centre is 1100 + 300 = 1400, so restoring
    // with the panel CLOSED (800) must give 1400 - 400 = 1000. v90 used area_w for the saved centre and answered
    // 1100: got 1100, want 1000 (the "100 px off" report).
    om::map::SavedView open;
    open.valid = true;
    open.wx    = 1100;
    open.wy    = 2000;
    open.z     = 16;
    open.w     = 600;
    CHECK(om::map::startViewFromSaved(open, 16, 800, 430, &wx, &wy));
    CHECK_EQ(wx, 1000);
    CHECK_EQ(wy, 2000);

    // The same at z17: the 100 px difference doubles to 200 (1400<<1 - 400 = 2400; the old rule said 2600).
    CHECK(om::map::startViewFromSaved(open, 17, 800, 430, &wx, &wy));
    CHECK_EQ(wx, 2400);

    // And the other direction: saved CLOSED (800), restored with the panel OPEN (600) keeps the centre.
    om::map::SavedView closed;
    closed.valid = true;
    closed.wx    = 1000;
    closed.wy    = 2000;
    closed.z     = 16;
    CHECK(om::map::startViewFromSaved(closed, 16, 600, 430, &wx, &wy));
    CHECK_EQ(wx, 1100);
}

// ------------------------------------------------------------------- hop order + the route the dot travels
void testRouteOrderAndSkip() {
    om::mc::ContactStore s;
    uint8_t             ks[32], ka[32], kb[32], kx[32];
    key1(ks, 0x01);
    key1(ka, 0x0A);
    key1(kb, 0x0B);
    key1(kx, 0x0C);
    // The sender is a Chat node with a position; hop A and B are positioned repeaters; X is a repeater WITHOUT a
    // position (it must be skipped, never guessed).
    addContact(s, ks, (uint8_t)om::mc::NodeType::Chat, "SENDER", 10000000, 20000000);
    addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "RPTR-A", 11000000, 21000000);
    addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "RPTR-B", 12000000, 22000000);
    addContact(s, kx, (uint8_t)om::mc::NodeType::Repeater, "RPTR-X", 0, 0, false);

    om::mc::RxRow row;
    row.kind      = (uint8_t)om::mc::RxKind::Msg;
    row.type      = om::ui::kTypeGrpTxt;
    row.fp        = 0xABCD1234;
    row.hops      = 3;
    row.hash_size = 1;
    row.path[0]   = 0x0A;   // nearest the SENDER (MeshCore appends: Mesh.cpp:344-350)
    row.path[1]   = 0x0C;   // no position -> skipped
    row.path[2]   = 0x0B;   // nearest us
    snprintf(row.label, sizeof(row.label), "SENDER");

    om::ui::TraceRoute r;
    CHECK(om::ui::traceBuildRoute(s, row, &r, false, 0, 0));
    // sender -> A -> B (X skipped), in path order. This is the order the dot must travel.
    CHECK_EQ(r.count, 3);
    CHECK_EQ(r.pts[0].lat_e6, 10000000);
    CHECK_EQ(r.pts[1].lat_e6, 11000000);
    CHECK_EQ(r.pts[2].lat_e6, 12000000);
    CHECK_EQ(r.pts[2].lon_e6, 22000000);
    CHECK_EQ(r.type, om::ui::kTypeGrpTxt);   // S526 rA: the payload type rides with the route

    // Fewer than two points and not direct = no animation.
    om::mc::RxRow lonely;
    lonely.kind      = (uint8_t)om::mc::RxKind::Other;
    lonely.fp        = 0x77;
    lonely.hops      = 1;
    lonely.hash_size = 1;
    lonely.path[0]   = 0x0C;   // only the unpositioned repeater
    om::ui::TraceRoute none;
    CHECK(!om::ui::traceBuildRoute(s, lonely, &none, false, 0, 0));

    // A direct row with its sender position is one point, and it DOES animate (the ring).
    om::mc::RxRow direct;
    direct.kind = (uint8_t)om::mc::RxKind::Advert;
    direct.fp   = 0x99;
    direct.hops = 0;
    snprintf(direct.label, sizeof(direct.label), "SENDER");
    om::ui::TraceRoute d;
    CHECK(om::ui::traceBuildRoute(s, direct, &d, false, 0, 0));
    CHECK(d.direct);
    CHECK_EQ(d.count, 1);
}

// ------------------------------------------------------------------------- the animation timings and re-projection
void testAnimation() {
    g_pan_x = 0;
    g_pan_y = 0;
    om::ui::TraceRoute r;
    r.count  = 2;
    r.hops   = 1;
    r.fp     = 1;
    r.kind   = (uint8_t)om::mc::RxKind::Msg;
    r.direct = false;
    r.pts[0] = {0, 0};        // x = 0,  y = 0
    r.pts[1] = {0, 100000};   // x = 100, y = 0 (lon e6 / 1000)
    r.start_ms = 1000;

    om::ui::TraceEngine e;
    CHECK(e.push(r));
    CHECK(!e.push(r));   // same fp: each packet animates ONCE
    CHECK(e.busy());
    CHECK_EQ(e.inFlight(), 0);
    CHECK_EQ(e.pending(), 1);

    om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];

    // S551-E (OM S541): the dotted guide shows alone for 200 ms. 100 px is below 180 px/s * 0.9 s, so the
    // flight time clamps to kTraceMinMs = 900 ms; the trail fraction is min(1, 320/100) = 1 (whole path).
    CHECK_EQ(e.sample(1000, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(e.inFlight(), 1);
    CHECK(f[0].live);
    CHECK_EQ(f[0].durationMs, om::ui::kTraceMinMs);
    CHECK_EQ(f[0].guideAlpha, om::ui::kTraceGuideAlpha);
    CHECK(!f[0].hasHead);
    CHECK_EQ(f[0].pieceCount, 0);
    CHECK_EQ(f[0].routeCount, 2);
    CHECK(!f[0].arrived);

    // Still the guide alone one ms before the lead ends.
    CHECK_EQ(e.sample(1199, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK(!f[0].hasHead);
    CHECK_EQ(f[0].guideAlpha, om::ui::kTraceGuideAlpha);

    // The lead ends at +200 ms: the head lights at the sender, the trail is still zero-length.
    CHECK_EQ(e.sample(1200, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK(f[0].hasHead);
    CHECK_EQ(f[0].head.x, 0);
    CHECK_EQ(f[0].head.y, 0);
    CHECK_EQ(f[0].coreAlpha, 255);
    CHECK_EQ(f[0].glowAlpha, om::ui::kTraceGlowAlpha);
    CHECK_EQ(f[0].pieceCount, 0);

    // Halfway through the 900 ms flight (run = 450 ms): head x = 50. The trail is the whole travelled path
    // (trailFrac = 1), split into OM's 10 pieces: faint/thin at x 0 -> bright/thick at x 50.
    CHECK_EQ(e.sample(1200 + 450, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].head.x, 50);
    CHECK_EQ(f[0].pieceCount, om::ui::kTraceTrailPieces);
    CHECK_EQ(f[0].pieces[0].pts[0].x, 0);
    CHECK_EQ(f[0].pieces[0].pts[0].y, 0);
    CHECK_EQ(f[0].pieces[9].pts[f[0].pieces[9].count - 1].x, 50);
    CHECK_EQ(f[0].pieces[0].width, 1);
    CHECK_EQ(f[0].pieces[9].width, 5);
    for (int i = 0; i + 1 < f[0].pieceCount; ++i) {
        CHECK(f[0].pieces[i].alpha > 0);
        CHECK(f[0].pieces[i].alpha < f[0].pieces[i + 1].alpha);       // opacity monotone tail -> head
        CHECK(f[0].pieces[i].width <= f[0].pieces[i + 1].width);      // width monotone tail -> head
        CHECK_EQ(f[0].pieces[i + 1].pts[0].x, f[0].pieces[i].pts[f[0].pieces[i].count - 1].x);
        CHECK_EQ(f[0].pieces[i + 1].pts[0].y, f[0].pieces[i].pts[f[0].pieces[i].count - 1].y);
    }

    // PAN the view by +100 px between two samples at the SAME animation time: the head and trail move with the map.
    g_pan_x = 100;
    CHECK_EQ(e.sample(1200 + 450, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].head.x, 150);   // 50 on the route + 100 pan
    CHECK_EQ(f[0].pieces[9].pts[f[0].pieces[9].count - 1].x, 150);
    g_pan_x = 0;

    // Arrival at lead + 900 ms: the head is at the target, still full-strength; the trail covers the whole path.
    CHECK_EQ(e.sample(2100, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].head.x, 100);
    CHECK_EQ(f[0].coreAlpha, 255);
    CHECK_EQ(f[0].glowAlpha, om::ui::kTraceGlowAlpha);
    CHECK(!f[0].arrived);
    CHECK_EQ(f[0].burnOutMs, 0);
    CHECK_EQ(f[0].pieceCount, om::ui::kTraceTrailPieces);
    CHECK_EQ(f[0].pieces[0].pts[0].x, 0);
    CHECK_EQ(f[0].pieces[9].pts[f[0].pieces[9].count - 1].x, 100);

    // Burn-out, 800 ms in: the head stays AT the target and every layer fades (1600 ms total); the trail's
    // back end slides toward the target at the flight's pace (800/900 of the path on a trailFrac=1 route).
    CHECK_EQ(e.sample(2100 + 800, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK(f[0].arrived);
    CHECK_EQ(f[0].burnOutMs, 800);
    CHECK_EQ(f[0].head.x, 100);
    CHECK_EQ(f[0].coreAlpha, 128);
    CHECK_EQ(f[0].glowAlpha, 45);
    CHECK_EQ(f[0].guideAlpha, 90);
    CHECK_EQ(f[0].pieceCount, om::ui::kTraceTrailPieces);
    CHECK_EQ(f[0].pieces[0].pts[0].x, 89);   // lround(0.8889 * 100)
    CHECK_EQ(f[0].pieces[9].pts[f[0].pieces[9].count - 1].x, 100);
    CHECK(f[0].pieces[9].alpha < 242);

    // 1600 ms after arrival the route is retired and costs nothing.
    CHECK_EQ(e.sample(2100 + 1600, projectLatLon, f, om::ui::kTraceInFlightMax), 0);
    CHECK(!e.busy());

    // A projection that fails draws nothing but does not lose the route (it runs out and retires): fallback
    // duration = one 550 ms hop, plus the 200 ms lead and the 1600 ms burn-out.
    om::ui::TraceEngine e2;
    CHECK(e2.push(r));
    CHECK_EQ(e2.sample(1000, projectFail, f, om::ui::kTraceInFlightMax), 1);
    CHECK(f[0].live);
    CHECK_EQ(f[0].routeCount, 0);
    CHECK(!f[0].hasHead);
    CHECK_EQ(f[0].durationMs, om::ui::kTraceHopMs);
    CHECK_EQ(e2.sample(1000 + 200 + 550 + 1600, projectFail, f, om::ui::kTraceInFlightMax), 0);
}

// S551-E: the falling-star geometry across hops, the 320 px trail cap, and the 10-piece monotone styling.
void testFallingStarGeometry() {
    g_pan_x = 0;
    g_pan_y = 0;
    // A 3-hop route, axis-aligned so every point can be checked exactly:
    //   (0,0) -> (100,0) -> (100,200) -> (200,200), total 400 px.
    om::ui::TraceRoute r;
    r.count  = 4;
    r.hops   = 3;
    r.fp     = 7;
    r.kind   = (uint8_t)om::mc::RxKind::Msg;
    r.direct = false;
    r.pts[0] = {0, 0};
    r.pts[1] = {0, 100000};
    r.pts[2] = {200000, 100000};
    r.pts[3] = {200000, 200000};
    r.start_ms = 0;

    om::ui::TraceEngine e;
    CHECK(e.push(r));
    om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];

    // 400 px at 180 px/s = 2222 ms (rounded); the trail cap is 320/400 = 0.8 of the route.
    CHECK_EQ(e.sample(0, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].durationMs, 2222);
    CHECK_EQ(f[0].routeCount, 4);
    CHECK_EQ(f[0].guideAlpha, om::ui::kTraceGuideAlpha);
    CHECK_EQ(f[0].pieceCount, 0);

    // Halfway (1111 ms of flight): head at 200 px along the path = halfway up the long vertical leg (100,100).
    CHECK_EQ(e.sample(200 + 1111, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].head.x, 100);
    CHECK_EQ(f[0].head.y, 100);
    CHECK_EQ(f[0].pieceCount, om::ui::kTraceTrailPieces);
    CHECK_EQ(f[0].pieces[0].pts[0].x, 0);   // trailFrac 0.8 covers the 200 travelled px from the sender
    CHECK_EQ(f[0].pieces[0].pts[0].y, 0);
    {
        const om::ui::TracePt last = f[0].pieces[9].pts[f[0].pieces[9].count - 1];
        CHECK_EQ(last.x, f[0].head.x);
        CHECK_EQ(last.y, f[0].head.y);
    }
    // Every piece stays on the polyline (axis-aligned legs) and the pieces join end to end.
    for (int i = 0; i < f[0].pieceCount; ++i) {
        const om::ui::TraceTrailPiece& p = f[0].pieces[i];
        CHECK(p.count >= 2);
        if (i > 0) {
            const om::ui::TraceTrailPiece& q = f[0].pieces[i - 1];
            CHECK_EQ(p.pts[0].x, q.pts[q.count - 1].x);
            CHECK_EQ(p.pts[0].y, q.pts[q.count - 1].y);
        }
        for (int k = 0; k < (int)p.count; ++k) {
            const bool on = (p.pts[k].y == 0 && p.pts[k].x >= 0 && p.pts[k].x <= 100) ||
                            (p.pts[k].x == 100 && p.pts[k].y >= 0 && p.pts[k].y <= 200) ||
                            (p.pts[k].y == 200 && p.pts[k].x >= 100 && p.pts[k].x <= 200);
            CHECK(on);
            if (k > 0) CHECK(p.pts[k].x == p.pts[k - 1].x || p.pts[k].y == p.pts[k - 1].y);
        }
    }

    // Arrival (lead 200 + 2222): the 320 px cap leaves the tail starting 80 px along the first leg (x = 80).
    CHECK_EQ(e.sample(200 + 2222, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].head.x, 200);
    CHECK_EQ(f[0].head.y, 200);
    CHECK_EQ(f[0].pieces[0].pts[0].x, 80);
    CHECK_EQ(f[0].pieces[0].pts[0].y, 0);
    CHECK(!f[0].arrived);

    // Both intermediate hop vertices are INSIDE the trail and must appear in the pieces (slice keeps vertices).
    bool sawHop1 = false, sawHop2 = false;
    for (int i = 0; i < f[0].pieceCount; ++i) {
        for (int k = 0; k < (int)f[0].pieces[i].count; ++k) {
            if (f[0].pieces[i].pts[k].x == 100 && f[0].pieces[i].pts[k].y == 0) sawHop1 = true;
            if (f[0].pieces[i].pts[k].x == 100 && f[0].pieces[i].pts[k].y == 200) sawHop2 = true;
        }
    }
    CHECK(sawHop1);
    CHECK(sawHop2);
    // Piece styling is monotone tail -> head (alpha strictly, width nondecreasing) and spans OM's range.
    CHECK_EQ(f[0].pieces[0].width, 1);
    CHECK_EQ(f[0].pieces[9].width, 5);
    CHECK_EQ(f[0].pieces[0].alpha, 13);    // 0.05 * 255
    CHECK_EQ(f[0].pieces[9].alpha, 242);   // 0.95 * 255
    for (int i = 0; i + 1 < f[0].pieceCount; ++i) {
        CHECK(f[0].pieces[i].alpha < f[0].pieces[i + 1].alpha);
        CHECK(f[0].pieces[i].width <= f[0].pieces[i + 1].width);
    }

    // Burn-out ends AT the target: sample just before the 1600 ms burn-out finishes, then it retires.
    CHECK_EQ(e.sample(200 + 2222 + 1599, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK(f[0].arrived);
    CHECK_EQ(f[0].burnOutMs, 1599);
    CHECK_EQ(f[0].head.x, 200);
    CHECK_EQ(f[0].head.y, 200);
    CHECK_EQ(e.sample(200 + 2222 + 1600, projectLatLon, f, om::ui::kTraceInFlightMax), 0);
    CHECK(!e.busy());
}

// S551-E: the 320 px cap is a cap (not the whole path) on a long route, and the shortest route collapses its
// trail into the target during the burn-out while the head/glow keep fading to 1600 ms.
void testTrailCapAndBurnOut() {
    g_pan_x = 0;
    g_pan_y = 0;
    // Long straight route: 1000 px. Duration 5556 ms; at halfway the head is x 500 and the trail's tail x 180.
    {
        om::ui::TraceRoute r;
        r.count  = 2;
        r.hops   = 1;
        r.fp     = 21;
        r.direct = false;
        r.pts[0] = {0, 0};
        r.pts[1] = {0, 1000000};   // x = 1000
        om::ui::TraceEngine e;
        CHECK(e.push(r));
        om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];
        CHECK_EQ(e.sample(0, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK_EQ(f[0].durationMs, 5556);
        // Early: head at 10 % (x 100); the trail cannot be 320 yet, so it reaches back to the sender.
        CHECK_EQ(e.sample(200 + 556, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK_EQ(f[0].head.x, 100);
        CHECK_EQ(f[0].pieces[0].pts[0].x, 0);
        // Halfway: head 500, tail exactly 320 px behind it (180).
        CHECK_EQ(e.sample(200 + 2778, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK_EQ(f[0].head.x, 500);
        CHECK_EQ(f[0].pieces[0].pts[0].x, 500 - om::ui::kTraceTrailPx);
        // Arrival: cap still 320 px.
        CHECK_EQ(e.sample(200 + 5556, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK_EQ(f[0].head.x, 1000);
        CHECK_EQ(f[0].pieces[0].pts[0].x, 1000 - om::ui::kTraceTrailPx);
    }
    // Very long route: 4000 px would be 22222 ms, clamped to kTraceMaxMs.
    {
        om::ui::TraceRoute r;
        r.count  = 2;
        r.hops   = 1;
        r.fp     = 22;
        r.direct = false;
        r.pts[0] = {0, 0};
        r.pts[1] = {0, 4000000};
        om::ui::TraceEngine e;
        CHECK(e.push(r));
        om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];
        CHECK_EQ(e.sample(0, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK_EQ(f[0].durationMs, om::ui::kTraceMaxMs);
    }
    // Short route: 100 px, duration clamped 900 ms, trailFrac 1. 950 ms into the burn-out the trail has slid
    // all the way into the target (0 pieces) while the head is still fading; at 1600 ms it retires.
    {
        om::ui::TraceRoute r;
        r.count  = 2;
        r.hops   = 1;
        r.fp     = 23;
        r.direct = false;
        r.pts[0] = {0, 0};
        r.pts[1] = {0, 100000};
        om::ui::TraceEngine e;
        CHECK(e.push(r));
        om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];
        CHECK_EQ(e.sample(200 + 900 + 950, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
        CHECK(f[0].arrived);
        CHECK_EQ(f[0].burnOutMs, 950);
        CHECK_EQ(f[0].head.x, 100);
        CHECK_EQ(f[0].pieceCount, 0);   // trail collapsed into the target
        CHECK(f[0].coreAlpha > 0 && f[0].coreAlpha < 255);
        CHECK(f[0].glowAlpha > 0 && f[0].glowAlpha < om::ui::kTraceGlowAlpha);
        CHECK_EQ(e.sample(200 + 900 + 1600, projectLatLon, f, om::ui::kTraceInFlightMax), 0);
        CHECK(!e.busy());
    }
}

void testDirectRing() {
    om::ui::TraceRoute r;
    r.count  = 1;
    r.hops   = 0;
    r.fp     = 2;
    r.direct = true;
    r.pts[0] = {0, 0};

    om::ui::TraceEngine e;
    CHECK(e.push(r));
    om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];

    CHECK_EQ(e.sample(0, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK(f[0].direct);
    CHECK_EQ(f[0].ringR, om::ui::kTraceRingStartR);
    CHECK_EQ(f[0].ringAlpha, 255);

    // Halfway through 1400 ms: radius 3 + 0.5 * (26 - 3) = 14.5 -> 15 (lround).
    CHECK_EQ(e.sample(700, projectLatLon, f, om::ui::kTraceInFlightMax), 1);
    CHECK_EQ(f[0].ringR, 15);
    CHECK_EQ(f[0].ring.x, 0);

    CHECK_EQ(e.sample(1400, projectLatLon, f, om::ui::kTraceInFlightMax), 0);
    CHECK(!e.busy());
}

void testConcurrencyCap() {
    om::ui::TraceEngine e;
    for (int i = 0; i < 10; ++i) {
        om::ui::TraceRoute r;
        r.count  = 2;
        r.fp     = 100 + (uint32_t)i;
        r.pts[0] = {0, 0};
        r.pts[1] = {0, 100000};
        CHECK(e.push(r));
    }
    om::ui::TraceAnimFrame f[om::ui::kTraceInFlightMax];
    CHECK_EQ(e.sample(0, projectLatLon, f, om::ui::kTraceInFlightMax), om::ui::kTraceInFlightMax);
    CHECK_EQ(e.inFlight(), om::ui::kTraceInFlightMax);
    CHECK_EQ(e.pending(), 2);
}

}  // namespace

// S525 r4: the route ends at US. No own position = the old last-hop end; sender -> hops -> me with one;
// direct + known sender + me = ONE leg; direct with no sender = the ring, at me when set.
void testRouteEndsAtMe() {
    om::mc::ContactStore s;
    uint8_t             ks[32], ka[32], kb[32];
    key1(ks, 0x31);
    key1(ka, 0x3A);
    key1(kb, 0x3B);
    addContact(s, ks, (uint8_t)om::mc::NodeType::Chat, "SENDER2", 10000000, 20000000);
    addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "RPTR-A2", 11000000, 21000000);
    addContact(s, kb, (uint8_t)om::mc::NodeType::Repeater, "RPTR-B2", 12000000, 22000000);

    om::mc::RxRow row;
    row.kind      = (uint8_t)om::mc::RxKind::Msg;
    row.fp        = 0x5151;
    row.hops      = 2;
    row.hash_size = 1;
    row.path[0]   = 0x3A;
    row.path[1]   = 0x3B;
    snprintf(row.label, sizeof(row.label), "SENDER2");

    om::ui::TraceRoute r;
    CHECK(om::ui::traceBuildRoute(s, row, &r, false, 0, 0));
    CHECK_EQ(r.count, 3);   // sender + A + B, no me (old behaviour)

    // Me at 13,23: appended LAST (the packet arrives at us), and the resolver uses it as the end anchor.
    CHECK(om::ui::traceBuildRoute(s, row, &r, true, 13000000, 23000000));
    CHECK_EQ(r.count, 4);
    CHECK_EQ(r.pts[3].lat_e6, 13000000);
    CHECK_EQ(r.pts[3].lon_e6, 23000000);
    CHECK(!r.direct);

    // Direct + known sender + me: one leg sender -> me, animated as a line (no ring).
    om::mc::RxRow direct;
    direct.kind = (uint8_t)om::mc::RxKind::Advert;
    direct.fp   = 0x5252;
    direct.hops = 0;
    snprintf(direct.label, sizeof(direct.label), "SENDER2");
    CHECK(om::ui::traceBuildRoute(s, direct, &r, true, 13000000, 23000000));
    CHECK(!r.direct);
    CHECK_EQ(r.count, 2);
    CHECK_EQ(r.pts[1].lat_e6, 13000000);

    // Direct + UNKNOWN sender + me: still a ring, and the ring's one point is ME.
    snprintf(direct.label, sizeof(direct.label), "NOBODY");
    CHECK(om::ui::traceBuildRoute(s, direct, &r, true, 13000000, 23000000));
    CHECK(r.direct);
    CHECK_EQ(r.count, 1);
    CHECK_EQ(r.pts[0].lat_e6, 13000000);

    // Direct + unknown sender + NO me: exactly the old ring at the (absent) sender point = nothing to draw.
    CHECK(!om::ui::traceBuildRoute(s, direct, &r, false, 0, 0));
}

// S526 rA item 1: the QUEUE's own path (tracePrepareRoute, what map_page's traceQueueRow calls on BOTH the T
// replay and the feed) ends at the saved My position and arms "me" from the caller, never from a default.
void testPrepareRouteEndsAtMe() {
    om::mc::ContactStore s;
    uint8_t             ks[32], ka[32];
    key1(ks, 0x41);
    key1(ka, 0x4A);
    addContact(s, ks, (uint8_t)om::mc::NodeType::Chat, "SENDER3", 10000000, 20000000);
    addContact(s, ka, (uint8_t)om::mc::NodeType::Repeater, "RPTR-A3", 11000000, 21000000);

    om::mc::RxRow row;
    row.kind      = (uint8_t)om::mc::RxKind::Msg;
    row.type      = om::ui::kTypeAck;
    row.fp        = 0x6161;
    row.hops      = 1;
    row.hash_size = 1;
    row.path[0]   = 0x4A;
    snprintf(row.label, sizeof(row.label), "SENDER3");

    om::ui::TraceRoute r;
    CHECK(om::ui::tracePrepareRoute(s, row, true, 13000000, 23000000, &r));
    CHECK_EQ(r.count, 3);                       // sender + hop + ME
    CHECK_EQ(r.pts[2].lat_e6, 13000000);        // ARMED: last point is me
    CHECK_EQ(r.pts[2].lon_e6, 23000000);
    CHECK_EQ(r.type, om::ui::kTypeAck);

    // Without a position the same path stops at the last hop (the old behaviour, explicit now).
    CHECK(om::ui::tracePrepareRoute(s, row, false, 0, 0, &r));
    CHECK_EQ(r.count, 2);
}

// S526 rA item 3: the bold line's second copy/halo is offset ACROSS the line, so every angle is 2 px + halo.
void testBoldOffset() {
    int ox = -9, oy = -9;
    om::ui::traceBoldOffset(0, 0, 100, 0, &ox, &oy);    // flat: offset in y
    CHECK_EQ(ox, 0);
    CHECK_EQ(oy, 1);
    om::ui::traceBoldOffset(0, 0, 0, 100, &ox, &oy);    // vertical: offset in x
    CHECK_EQ(ox, 1);
    CHECK_EQ(oy, 0);
    om::ui::traceBoldOffset(0, 0, 10, 90, &ox, &oy);    // steep: x
    CHECK_EQ(ox, 1);
    CHECK_EQ(oy, 0);
    om::ui::traceBoldOffset(0, 0, 90, 10, &ox, &oy);    // flat-ish: y
    CHECK_EQ(ox, 0);
    CHECK_EQ(oy, 1);
    om::ui::traceBoldOffset(0, 0, 40, 40, &ox, &oy);    // 45 deg: y (|dy| == |dx|)
    CHECK_EQ(oy, 1);
    // The dotted route: 3 on / 3 off, and the step count is the segment's major axis (integer only).
    CHECK(om::ui::traceDashLit(0));
    CHECK(om::ui::traceDashLit(2));
    CHECK(!om::ui::traceDashLit(3));
    CHECK(!om::ui::traceDashLit(5));
    CHECK(om::ui::traceDashLit(6));
    // S551-E: the live trace's guide is OM's 3-on / 6-off dash (period 9), separate from the pinned path's 3/3.
    CHECK(om::ui::traceGuideDashLit(0));
    CHECK(om::ui::traceGuideDashLit(2));
    CHECK(!om::ui::traceGuideDashLit(3));
    CHECK(!om::ui::traceGuideDashLit(8));
    CHECK(om::ui::traceGuideDashLit(9));
    CHECK(om::ui::traceGuideDashLit(-9));    // -9 % 9 == 0 -> lit (phase is always non-negative in the caller)
    CHECK(!om::ui::traceGuideDashLit(-6));   // -6 -> 3 -> off
    CHECK_EQ(om::ui::traceDashSteps(0, 0, 100, 0), 100);
    CHECK_EQ(om::ui::traceDashSteps(0, 0, 0, 100), 100);
    CHECK_EQ(om::ui::traceDashSteps(10, 10, 13, 14), 4);
}

// S526 rA item 5: OM's payload-type table, a few entries and the default, in RGB565.
void testTypeColours() {
    CHECK_EQ(om::ui::typeColour(0x00), om::ui::typeRgb565(0xEA, 0xB3, 0x08));   // REQ
    CHECK_EQ(om::ui::typeColour(0x01), om::ui::typeRgb565(0xF5, 0x9E, 0x0B));   // RESPONSE
    CHECK_EQ(om::ui::typeColour(0x04), om::ui::typeRgb565(0x3B, 0x82, 0xF6));   // ADVERT
    CHECK_EQ(om::ui::typeColour(0x09), om::ui::typeRgb565(0xF9, 0x73, 0x16));   // TRACE
    CHECK_EQ(om::ui::typeColour(0x05), om::ui::typeColour(0x06));              // GRP_TXT == GRP_DATA
    CHECK_EQ(om::ui::typeColour(0x0A), om::ui::typeColour(0x0B));              // MULTIPART == CONTROL
    CHECK_EQ(om::ui::typeColour(0xFF), om::ui::typeRgb565(0x94, 0xA3, 0xB8));   // anything else
    CHECK_EQ(om::ui::typeColour(0x0C), om::ui::typeRgb565(0x94, 0xA3, 0xB8));   // the next unknown byte too
}

// S528 (Filip, option a): solid where the real chain is known, dashed across unpositioned hops, nothing invented
// past an unknown end.
void testPathLegs() {
    using om::ui::TracePathLeg;
    using om::ui::tracePathLegs;
    using om::ui::kTraceLegSender;
    using om::ui::kTraceLegMe;
    TracePathLeg l[8];
    // 1. The case Filip saw: sender known, ONE hop with no position, me set -> one BRIDGED leg sender -> me.
    {
        const bool h[1] = {false};
        CHECK_EQ(tracePathLegs(true, h, 1, true, l, 8), 1);
        CHECK_EQ(l[0].from, kTraceLegSender);
        CHECK_EQ(l[0].to, kTraceLegMe);
        CHECK(l[0].bridged);
    }
    // 2. Everything known: all legs solid (the old drawing, unchanged).
    {
        const bool h[2] = {true, true};
        CHECK_EQ(tracePathLegs(true, h, 2, true, l, 8), 3);
        CHECK(!l[0].bridged && !l[1].bridged && !l[2].bridged);
        CHECK_EQ(l[0].from, kTraceLegSender); CHECK_EQ(l[0].to, 0);
        CHECK_EQ(l[1].from, 0);               CHECK_EQ(l[1].to, 1);
        CHECK_EQ(l[2].from, 1);               CHECK_EQ(l[2].to, kTraceLegMe);
    }
    // 3. A gap in the middle: sender -> h0 solid, h0 -> h2 bridged, h2 -> me solid.
    {
        const bool h[3] = {true, false, true};
        CHECK_EQ(tracePathLegs(true, h, 3, true, l, 8), 3);
        CHECK(!l[0].bridged);
        CHECK_EQ(l[1].from, 0); CHECK_EQ(l[1].to, 2); CHECK(l[1].bridged);
        CHECK(!l[2].bridged);
    }
    // 4. Unknown sender: the line starts at the first known hop, nothing bridged from nowhere.
    {
        const bool h[2] = {false, true};
        CHECK_EQ(tracePathLegs(false, h, 2, true, l, 8), 1);
        CHECK_EQ(l[0].from, 1); CHECK_EQ(l[0].to, kTraceLegMe); CHECK(!l[0].bridged);
    }
    // 5. No me: the line ends at the last known point; an unknown last hop is not bridged to nothing.
    {
        const bool h[2] = {true, false};
        CHECK_EQ(tracePathLegs(true, h, 2, false, l, 8), 1);
        CHECK(!l[0].bridged);
    }
    // 6. Direct row: sender -> me, solid; with me unset, nothing at all.
    CHECK_EQ(tracePathLegs(true, nullptr, 0, true, l, 8), 1);
    CHECK(!l[0].bridged);
    CHECK_EQ(tracePathLegs(true, nullptr, 0, false, l, 8), 0);
    // 7. Only one known point anywhere: no leg.
    {
        const bool h[2] = {false, false};
        CHECK_EQ(tracePathLegs(false, h, 2, true, l, 8), 0);
    }
    // 8. The output cap is respected.
    {
        const bool h[3] = {true, true, true};
        CHECK_EQ(tracePathLegs(true, h, 3, true, l, 2), 2);
    }
}

// S528 round F (U4): the dotted leg is clipped to the map rect BEFORE stepping. These cases pin the crossing
// part, the "fully outside" refusal, and the bound that makes the per-frame cost the rect, not the world.
void testClipToRect() {
    const int rx = 100, ry = 50, rw = 200, rh = 100;   // a map-sized rect
    int x0 = 120, y0 = 60, x1 = 180, y1 = 120;
    CHECK(om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, rw, rh));   // already inside
    CHECK_EQ(x0, 120);
    CHECK_EQ(y0, 60);
    CHECK_EQ(x1, 180);
    CHECK_EQ(y1, 120);

    // Far outside to far outside, crossing the rect: only the crossing part survives.
    x0 = -5000;
    y0 = 100;
    x1 = 5000;
    y1 = 100;
    CHECK(om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, rw, rh));
    CHECK_EQ(y0, 100);
    CHECK_EQ(y1, 100);
    CHECK(x0 >= rx && x0 < rx + rw);
    CHECK(x1 >= rx && x1 < rx + rw);
    CHECK(x1 - x0 >= rw - 2);   // it spans the rect's width, not two pixels
    CHECK(om::ui::traceDashSteps(x0, y0, x1, y1) <= 223);   // <= the 200x100 diagonal

    // Fully outside the same edge: nothing.
    x0 = 0;
    y0 = 0;
    x1 = 90;
    y1 = 40;
    CHECK(!om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, rw, rh));

    // One end inside.
    x0 = 0;
    y0 = 100;
    x1 = 200;
    y1 = 100;
    CHECK(om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, rw, rh));
    CHECK_EQ(x0, 100);
    CHECK_EQ(x1, 200);
    CHECK_EQ(y0, 100);
    CHECK_EQ(y1, 100);

    // A world-scale diagonal through the rect: both ends land inside and the steps stay bounded.
    x0 = -100000;
    y0 = -100000;
    x1 = 100000;
    y1 = 100000;
    CHECK(om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, rw, rh));
    CHECK(x0 >= rx && x0 < rx + rw && y0 >= ry && y0 < ry + rh);
    CHECK(x1 >= rx && x1 < rx + rw && y1 >= ry && y1 < ry + rh);
    CHECK(om::ui::traceDashSteps(x0, y0, x1, y1) <= 223);

    // A degenerate rect draws nothing.
    x0 = 120;
    y0 = 60;
    x1 = 180;
    y1 = 120;
    CHECK(!om::ui::traceClipToRect(&x0, &y0, &x1, &y1, rx, ry, 0, rh));
}

// S529 G6: the exact, step-space clip the dotted leg uses. Every pixel the unclipped per-pixel DDA draws
// inside the rect is in the span (no misses), the span is bounded by the expanded rect, and the step INDICES
// are the leg's own, so the dash pattern is continuous across a clipped leg.
void testDashSpanInRect() {
    const int rx = 0, ry = 26, rw = 800, rh = 430;   // the real map rect
    // 1. The sweep's corner-graze case: the v117 exact-rect clip returned false while the DDA drew (0,369).
    {
        const om::ui::TraceStepSpan sp = om::ui::traceDashSpanInRect(-2308, -599, 641, 639, rx - 2, ry - 2,
                                                                     rw + 4, rh + 4);
        CHECK(sp.last >= sp.first);
        const int n = om::ui::traceDashSteps(-2308, -599, 641, 639);
        bool drewInside = false;
        for (int i = sp.first; i <= sp.last; ++i) {
            const int x = -2308 + (2949 * (long long)i) / n;
            const int y = -599 + (1238 * (long long)i) / n;
            if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) drewInside = true;
            CHECK(x >= rx - 2 && x < rx + rw + 2 && y >= ry - 2 && y < ry + rh + 2);
        }
        CHECK(drewInside);
    }
    // 2. A leg fully outside the same edge has an empty span; a leg fully inside has one per inside step.
    {
        const om::ui::TraceStepSpan sp = om::ui::traceDashSpanInRect(-900, -900, -500, -500, rx - 2, ry - 2,
                                                                     rw + 4, rh + 4);
        CHECK(sp.last < sp.first);
        const om::ui::TraceStepSpan in = om::ui::traceDashSpanInRect(100, 100, 200, 150, rx, ry, rw, rh);
        CHECK_EQ(in.first, 0);
        CHECK_EQ(in.last, om::ui::traceDashSteps(100, 100, 200, 150));
    }
    // 3. A spread of long and map-local legs: every pixel of the unclipped DDA inside the rect is INSIDE the
    // span and drawn with the same formula; nothing outside the rect is in the span, and the span's length is
    // bounded by the expanded rect's major axis (so a world-scale leg costs the rect, not the world).
    {
        unsigned s = 987654321u;
        auto rnd = [&]() { s = s * 1664525u + 1013904223u; return (int)(s >> 16); };
        auto coord = [&]() { return rnd() % 500001 - 250000; };
        long missed = 0, outside = 0, worst = 0;
        for (int r = 0; r < 20000; ++r) {
            const int x0 = coord(), y0 = coord(), x1 = coord(), y1 = coord();
            const int n = om::ui::traceDashSteps(x0, y0, x1, y1);
            if (n <= 0) continue;
            std::set<std::pair<int,int>> oldPx, newPx;
            for (int i = 0; i <= n; ++i) {
                const long long x = x0 + (long long)(x1 - x0) * i / n;
                const long long y = y0 + (long long)(y1 - y0) * i / n;
                if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) oldPx.insert({(int)x, (int)y});
            }
            const om::ui::TraceStepSpan sp =
                om::ui::traceDashSpanInRect(x0, y0, x1, y1, rx - 2, ry - 2, rw + 4, rh + 4);
            for (int i = sp.first; i <= sp.last; ++i) {
                const long long x = x0 + (long long)(x1 - x0) * i / n;
                const long long y = y0 + (long long)(y1 - y0) * i / n;
                if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) newPx.insert({(int)x, (int)y});
            }
            for (const auto& px : oldPx)
                if (newPx.find(px) == newPx.end()) ++missed;
            for (const auto& px : newPx)
                if (!(px.first >= rx && px.first < rx + rw && px.second >= ry && px.second < ry + rh)) ++outside;
            if (sp.last >= sp.first && sp.last - sp.first + 1 > worst) worst = sp.last - sp.first + 1;
        }
        CHECK_EQ(missed, 0);
        CHECK_EQ(outside, 0);
        CHECK(worst <= rw + 4);   // the expanded rect: 804 wide
    }
    // 4. The phase rule: after a clipped leg the phase is the leg's FULL step count mod the period, and the
    // lit steps inside the leg are the leg's own indices (phase + i), so the 3-on/3-off pattern is the one a
    // continuous line would have. One leg draws steps i = 0..n inclusive, i.e. n + 1 pattern steps:
    //   phase_next = (phase + n + 1) mod kTraceDashPeriod.
    // Here: leg 1 is huge and mostly off screen; leg 2 starts where leg 1 ended.
    {
        const int period = om::ui::kTraceDashPeriod;
        const int n1 = om::ui::traceDashSteps(-5000, 300, 130000, 200);
        CHECK(n1 > rw + rh);   // the leg is far wider than the clip
        int phase = 2;
        phase = (phase + n1 + 1) % period;   // the code's one advance
        CHECK_EQ(phase, (2 + n1 + 1) % period);
        // The first step inside the clipboard uses index sp.first, not 0, so it is lit like the continuous
        // sequence's step sp.first would be.
        const om::ui::TraceStepSpan sp =
            om::ui::traceDashSpanInRect(-5000, 300, 130000, 200, rx - 2, ry - 2, rw + 4, rh + 4);
        CHECK(sp.last >= sp.first);
        CHECK(sp.first > 1000);   // the clip really skipped a long lead-in
        for (int k = 0; k < 12; ++k)
            CHECK(om::ui::traceDashLit(2 + sp.first + k) == om::ui::traceDashLit((2 + sp.first + k) % period));
        // leg 2 (fully inside) continues from `phase`, exactly as the unbroken line would.
        for (int k = 0; k < 12; ++k)
            CHECK(om::ui::traceDashLit(phase + k) == om::ui::traceDashLit((2 + n1 + 1 + k) % period));
    }
}

int main() {
    testPathLegs();
    testScreenPointInvariant();
    testReanchor();
    testSavedView();
    testRouteOrderAndSkip();
    testAnimation();
    testFallingStarGeometry();
    testTrailCapAndBurnOut();
    testDirectRing();
    testConcurrencyCap();
    testRouteEndsAtMe();
    testPrepareRouteEndsAtMe();
    testBoldOffset();
    testClipToRect();
    testDashSpanInRect();
    testTypeColours();
    if (g_failures != 0) {
        printf("test_trace_anim: %d checks, %d failures\n", g_checks, g_failures);
        return 1;
    }
    printf("test_trace_anim: %d checks, 0 failures\n", g_checks);
    return 0;
}
