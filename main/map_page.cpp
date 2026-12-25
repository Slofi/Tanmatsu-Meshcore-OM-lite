// SPDX-License-Identifier: MIT
#include "map_page.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "chrome.h"
#include "chat_page.h"   // S524 r8: drawChatSheet / SheetLine, the app's ONE sheet look
#include "esp_log.h"
#include "esp_timer.h"
#include "launcher_page.h"
#include "gps_link.h"   // S535 round V: the EFFECTIVE My position (GPS or picked)
#include "pos_source_pick.h"   // S552-Q: the 'p' Position source pop-up (rows, current mark)
#include "settings_page.h"     // S552-Q: the ONE shared picker pop-up (drawRadioPicker)
#include "map_link.h"
#include "map_pack.h"     // worldPxXForLon/worldPxYForLat: the raw projection for path points
#include "mc_link.h"      // StoreLock: the node table and the HEARD ring are written by the radio task
#include "map_nodes.h"    // S515/EST-466: projection, culling, the label greedy
#include "map_panel.h"    // S527 rA: the NODES tab's age/hop/type text and its key-following order
#include "map_view.h"
#include "nodes_page.h"   // drawTextClipped, drawTextRightClipped, nodeTypeColour
#include "rptr_page.h"    // S556 F5: the shared Ping password field painter
#include "rx_path.h"      // S524 r5: hash -> positioned hop (whole-route rule)
#include "time_source.h"  // hhmmOf: the panel row's HH:MM
#include "diag_log.h"     // S552 K7: gate the per-frame view log on a USB host
#include "driver/usb_serial_jtag.h"   // S552 K7: is a host attached to the USB console?
#include "trace_anim.h"   // S525 r3: the live animated traces (pure, host-tested)
#include "rx_menu.h"      // S526 v100: rxHopBadge / rxCopiesMark (host-tested)
#include "type_colour.h"  // S526 rA: the Map's colours by MeshCore payload type (OM's table)
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"

namespace om {
namespace ui {
namespace {

// Dark grey for the sea/void: the tiles are opaque, so this only shows where the pack has no data (outside
// Slovenia's bounds) and where a tile has not been decoded yet.
constexpr uint16_t kMapVoid = rgb565(0x1A1A18);

// S531 (Claude): the map's right edge for this frame (kMapAreaX + drawW), set by drawMap before its tile loop.
// With the HEARD panel open, a whole-level tile used to be copied under the panel and then painted over.
int g_tile_x1 = kMapAreaX + kMapAreaW;

// S553-A2: the GPS row's fitted-width text is the widest string statusShortText can return, measured once in
// the real Meta face. The picker still DRAWS the live value; only the measurement stays fixed, so an open
// pop-up cannot change width when the fix text changes ("3D fix, 9 sats" -> "3D fix, 10 sats").
const char* mapGpsFitText() {
    static char s_text[kPosSourceGpsStatusBuf] = "";
    static bool s_measured                       = false;
    if (!s_measured) {
        const Font* hf = fontFor(Face::Meta);
        if (hf == nullptr || !hf->ready()) return "";
        posSourceWidestGpsStatusText(s_text, sizeof(s_text),
                                     [hf](const char* text) { return hf->textWidth(text); });
        s_measured = true;
    }
    return s_text;
}

// Place one decoded tile into the framebuffer, clipped to the map area. Direct writes: the panel is blitted once
// after the whole page is composed, so there is no flicker to hide.
void blitTile(Screen& s, const uint16_t* px, int tw, int th, int dx, int dy) {
    if (px == nullptr || tw <= 0 || th <= 0) return;
    uint16_t* fb = static_cast<uint16_t*>(s.fb());
    if (fb == nullptr) return;
    const int stride = s.width();
    for (int ty = 0; ty < th; ty++) {
        const int y = dy + ty;
        if (y < kMapAreaY || y >= kMapAreaY + kMapAreaH) continue;
        const int x0 = dx < kMapAreaX ? kMapAreaX : dx;
        const int x1 = dx + tw;
        const int xe = x1 > g_tile_x1 ? g_tile_x1 : x1;
        if (xe <= x0) continue;
        uint16_t*       dst = fb + (size_t)y * (size_t)stride + (size_t)x0;
        const uint16_t* src = px + (size_t)ty * (size_t)tw + (size_t)(x0 - dx);
        memcpy(dst, src, sizeof(uint16_t) * (size_t)(xe - x0));
    }
}

// The callback form map_link wants: it holds the cache lock across the copy.
void blitCallback(const uint16_t* px, int tw, int th, int dx, int dy, void* ctx) {
    blitTile(*static_cast<Screen*>(ctx), px, tw, th, dx, dy);
}

// S514: a placeholder is a REGION of a decoded tile scaled into a destination rectangle.
void blitTileScaled(const uint16_t* px, int tw, int th, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                    int dh, void* ctx) {
    if (px == nullptr || tw <= 0 || th <= 0 || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    Screen& s = *static_cast<Screen*>(ctx);
    uint16_t* fb = static_cast<uint16_t*>(s.fb());
    if (fb == nullptr) return;
    if (sx < 0 || sy < 0 || sx + sw > tw || sy + sh > th) return;
    if (dw > om::map::kTilePx || dh > om::map::kTilePx) return;

    const int y0 = dy < kMapAreaY ? kMapAreaY : dy;
    const int y1 = dy + dh > kMapAreaY + kMapAreaH ? kMapAreaY + kMapAreaH : dy + dh;
    const int x0 = dx < kMapAreaX ? kMapAreaX : dx;
    const int x1 = dx + dw > kMapAreaX + kMapAreaW ? kMapAreaX + kMapAreaW : dx + dw;
    if (x1 <= x0 || y1 <= y0) return;

    int src_x[om::map::kTilePx];
    const int cols = dw <= om::map::kTilePx ? dw : om::map::kTilePx;
    for (int i = 0; i < cols; i++) src_x[i] = sx + (i * sw) / dw;

    const int stride = s.width();
    for (int y = y0; y < y1; y++) {
        const int row = y - dy;
        const int syy = sy + (row * sh) / dh;
        if (syy >= th) continue;
        const uint16_t* src = px + (size_t)syy * (size_t)tw;
        uint16_t*       dst = fb + (size_t)y * (size_t)stride;
        for (int x = x0; x < x1; x++) dst[x] = src[src_x[x - dx]];
    }
}

// S531: a half-step tile is a whole z+1 tile drawn at 1/sqrt(2). Each destination pixel reads ONE source pixel
// (nearest neighbour), and the write is clipped to the map area AND to drawW (the HEARD panel), so a scaled tile
// can never leak into the panel.
struct HalfBlitCtx {
    Screen* s = nullptr;
    int     drawW = 0;
};

void blitHalfTile(const uint16_t* px, int tw, int th, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh,
                  void* ctx) {
    HalfBlitCtx* c = static_cast<HalfBlitCtx*>(ctx);
    if (c == nullptr || c->s == nullptr || px == nullptr || tw <= 0 || th <= 0 || sw <= 0 || sh <= 0 || dw <= 0 ||
        dh <= 0)
        return;
    if (sx < 0 || sy < 0 || sx + sw > tw || sy + sh > th) return;
    if (dw > om::map::kTilePx || dh > om::map::kTilePx) return;

    Screen&       s  = *c->s;
    uint16_t*     fb = static_cast<uint16_t*>(s.fb());
    if (fb == nullptr) return;
    const int map_x1 = kMapAreaX + (c->drawW > 0 ? c->drawW : kMapAreaW);
    const int y0     = dy < kMapAreaY ? kMapAreaY : dy;
    const int y1     = dy + dh > kMapAreaY + kMapAreaH ? kMapAreaY + kMapAreaH : dy + dh;
    const int x0     = dx < kMapAreaX ? kMapAreaX : dx;
    const int x1     = dx + dw > map_x1 ? map_x1 : dx + dw;
    if (x1 <= x0 || y1 <= y0) return;

    const int stride = s.width();
    // S531 (Claude's review): the source column of each destination column, once per tile (dw <= 256, checked
    // above), so the inner loop is a table read and a store; the old form divided for every pixel. Same rule,
    // same pixels: sxx = sx + ((x - dx) * sw) / dw.
    int16_t src_x[om::map::kTilePx];
    for (int x = x0; x < x1; ++x) {
        const int sxx  = sx + ((x - dx) * sw) / dw;
        src_x[x - x0]  = (int16_t)((sxx >= 0 && sxx < tw) ? sxx : -1);
    }
    for (int y = y0; y < y1; ++y) {
        const int row = y - dy;
        const int syy = sy + (row * sh) / dh;
        if (syy < 0 || syy >= th) continue;
        const uint16_t* src = px + (size_t)syy * (size_t)tw;
        uint16_t*       dst = fb + (size_t)y * (size_t)stride;
        for (int x = x0; x < x1; ++x) {
            const int sxx = src_x[x - x0];
            if (sxx < 0) continue;
            dst[x] = src[sxx];
        }
    }
}

bool drawPlaceholders(Screen& s, uint8_t z, uint32_t tx, uint32_t ty, int dx, int dy, om::map::ZoomDir dir) {
    om::map::Placeholder ph[om::map::kPlaceholderMax];
    const int n = (dir == om::map::ZoomDir::Out)
                      ? om::map::childPlaceholder(z, tx, ty, ph, om::map::kPlaceholderMax)
                      : om::map::parentPlaceholder(z, tx, ty, ph);
    bool any = false;
    for (int i = 0; i < n; i++) {
        if (om::maplink::drawTileScaled(ph[i].z, ph[i].x, ph[i].y, ph[i].sx, ph[i].sy, ph[i].sw, ph[i].sh,
                                        dx + ph[i].dx, dy + ph[i].dy, ph[i].dw, ph[i].dh, &blitTileScaled, &s)) {
            any = true;
        }
    }
    return any;
}

int g_prev_z = -1;

// ---------------------------------------------------------------------------------- S515/EST-466: the nodes
constexpr int kMarkerR        = 4;
constexpr int kFavRingR       = 6;
constexpr int kHighlightRingR = 10;
constexpr int kHighlightRingW = 2;

constexpr uint16_t kLabelPlate = kMapVoid;
constexpr int      kLabelCap   = 32;
constexpr uint32_t kMarkerLogMs = 3000;

om::map::LabelCandidate g_label_cand[kLabelCap];
om::map::MapLabel       g_labels[kLabelCap];

// S524 r8: the transmission menu / sheet rows, converted to the shared sheet's view. File-scope on purpose:
// drawMap already lives on the 16 KB main task stack, so nothing this large is put there.
SheetLine g_menu_lines[om::ui::kMaxRxMenuRows];
SheetLine g_sheet_lines[om::ui::kRxSheetMaxRows];

int measureLabel(void* ctx, const char* utf8) {
    const Font* f = static_cast<const Font*>(ctx);
    return (f != nullptr && f->ready()) ? f->textWidth(utf8) : 0;
}

// Every positioned node in the view gets a marker, then the names that fit. `drawW` is the map's width with the
// panel respected, so a marker can never be drawn under the panel.
void drawMapNodes(Screen& s, const MapView& v, int drawW, bool names) {
    if (v.store == nullptr || v.store->c == nullptr) return;

    const int64_t t0 = esp_timer_get_time();
    const Font*   lf = fontFor(Face::Hint);
    int           markers = 0;
    int           labels  = 0;

    for (int i = 0; i < (int)v.store->count; ++i) {
        const mc::Contact& c = v.store->c[i];
        if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) continue;
        int x = 0, y = 0;
        if (!om::map::projectForView(v.z2, v.wx, v.wy, drawW, kMapAreaH, c.lat_e6, c.lon_e6, &x, &y)) continue;

        ++markers;
        const int px = kMapAreaX + x;
        const int py = kMapAreaY + y;
        s.disc(px, py, kMarkerR + 1, (uint16_t)kBg);
        s.disc(px, py, kMarkerR, nodeTypeColour(c.type));
        if (c.favourite) s.ring(px, py, kFavRingR, 1, kAcc);
        if (v.highlight_pub != nullptr && memcmp(c.pub, v.highlight_pub, 32) == 0)
            s.ring(px, py, kHighlightRingR, kHighlightRingW, kAcc);
    }

    if (names && v.z2 >= 2 * om::map::kLabelMinZoom) {
        const int nc = om::map::collectLabelCandidates(*v.store, v.z2, v.wx, v.wy, drawW, kMapAreaH, g_label_cand,
                                                       kLabelCap);
        labels = om::map::placeLabels(*v.store, g_label_cand, nc, drawW, kMapAreaH, &measureLabel,
                                      const_cast<Font*>(lf), g_labels, kLabelCap);
        for (int i = 0; i < labels; ++i) {
            const om::map::LabelRect& b = g_labels[i].box;
            s.fillRect(kMapAreaX + b.x0, kMapAreaY + b.y0, b.x1 - b.x0, b.y1 - b.y0, kLabelPlate);
            drawText(s, Face::Hint, kMapAreaX + b.x0 + om::map::kLabelPadX,
                     textBaseline(s, Face::Hint, kMapAreaY + b.y0, b.y1 - b.y0), g_labels[i].text, kInk);
        }
    }

    const long us = (long)(esp_timer_get_time() - t0);
    static uint32_t s_log_ms      = 0;
    static int      s_log_markers = 0;
    const uint32_t  now_ms        = (uint32_t)(esp_timer_get_time() / 1000);
    if (markers > 0) {
        const bool fresh = (s_log_markers == 0);
        if (fresh || (uint32_t)(now_ms - s_log_ms) >= kMarkerLogMs) {
            ESP_LOGI("tm/map", "map: %d nodes in view, %d labels, %ld us", markers, labels, us);
            s_log_ms      = now_ms;
            s_log_markers = markers;
        }
    } else {
        s_log_markers = 0;
    }
}

// ------------------------------------------------------------------ S524 r5: the traces, the pinned path, the panel
// The raw projection: unlike projectForView it does NOT cull, because a path segment has to be clipped at the
// map edge, not dropped when one end is off-screen.
bool projectRaw(const MapView& v, int32_t lat_e6, int32_t lon_e6, int* x, int* y) {
    if (x == nullptr || y == nullptr) return false;
    if (!om::map::zoom2Valid(v.z2)) return false;
    if (!om::map::positionDrawable(true, lat_e6, lon_e6)) return false;
    const int     src = om::map::zoomSourceZ(v.z2);
    const int64_t px  = om::map::worldPxXForLon((double)lon_e6 / 1000000.0, src);
    const int64_t py  = om::map::worldPxYForLat((double)lat_e6 / 1000000.0, src);
    const int64_t sx  = om::map::zoomWorldToScreen(v.z2, px - v.wx);
    const int64_t sy  = om::map::zoomWorldToScreen(v.z2, py - v.wy);
    if (sx < INT_MIN || sx > INT_MAX || sy < INT_MIN || sy > INT_MAX) return false;
    *x = (int)sx;
    *y = (int)sy;
    return true;
}

void drawSeg(Screen& s, int drawW, int x0, int y0, int x1, int y1, uint16_t col, bool bold) {
    if (bold) {
        // S526 rA: the second copy (and its halo) is offset ACROSS the line's major axis, not always in y. The
        // old y-only offset made a steep bold line ~1 px wide and a flat one 2 px + a one-sided halo; this makes
        // every angle the same 2 px + halo. traceBoldOffset is the pure, host-tested rule.
        int ox = 0, oy = 1;
        traceBoldOffset(x0, y0, x1, y1, &ox, &oy);
        s.line(x0 - ox, y0 - oy, x1 - ox, y1 - oy, (uint16_t)kMapVoid, kMapAreaX, kMapAreaY, kMapAreaX + drawW,
               kMapAreaY + kMapAreaH);
        s.line(x0 + ox, y0 + oy, x1 + ox, y1 + oy, (uint16_t)kMapVoid, kMapAreaX, kMapAreaY, kMapAreaX + drawW,
               kMapAreaY + kMapAreaH);
        s.line(x0, y0, x1, y1, col, kMapAreaX, kMapAreaY, kMapAreaX + drawW, kMapAreaY + kMapAreaH);
        s.line(x0 + ox, y0 + oy, x1 + ox, y1 + oy, col, kMapAreaX, kMapAreaY, kMapAreaX + drawW,
               kMapAreaY + kMapAreaH);
    } else {
        s.line(x0, y0, x1, y1, col, kMapAreaX, kMapAreaY, kMapAreaX + drawW, kMapAreaY + kMapAreaH);
    }
}

void drawHopLabels(Screen& s, const MapView& v, const mc::RxPathResult& p, int drawW) {
    if (p.count == 0) return;
    for (int i = 0; i < (int)p.count; ++i) {
        if (i != 0 && i != (int)p.count - 1) continue;   // only the two ends, as the ticket asks
        if (p.hop[i].node < 0 || v.store == nullptr) continue;
        const mc::Contact& c = v.store->c[p.hop[i].node];
        int x = 0, y = 0;
        if (!projectRaw(v, c.lat_e6, c.lon_e6, &x, &y)) continue;
        const int px = kMapAreaX + x;
        const int py = kMapAreaY + y;
        if (px < kMapAreaX + 4 || px > kMapAreaX + drawW - 4 || py < kMapAreaY + 8 ||
            py > kMapAreaY + kMapAreaH - 4)
            continue;
        char text[4 * om::map::kLabelMaxChars + 4];
        om::map::mapLabelText(text, sizeof(text), p.hop[i].label);
        const Font* f = fontFor(Face::Hint);
        const int   tw = (f != nullptr && f->ready()) ? f->textWidth(text) : 30;
        const int   ph = 15;
        const int   plateW = tw + 8;
        int         bx = px + om::map::kLabelGap;
        if (bx + plateW > kMapAreaX + drawW) bx = px - om::map::kLabelGap - plateW;
        if (bx < kMapAreaX) bx = kMapAreaX;
        s.fillRect(bx, py - ph / 2, plateW, ph, kLabelPlate);
        drawText(s, Face::Hint, bx + 4, textBaseline(s, Face::Hint, py - ph / 2, ph), text, kInk);
    }
}

void drawDottedSeg(Screen& s, int x0, int y0, int x1, int y1, uint16_t col, int* phase, int drawW);   // below

// Returns how many segments were drawn (0 = nothing drawable, so a trace is not counted).
// S525 item 1: the segment endpoints, the hop dots and the labels all come from tracePathScreen(), which adds the
// map area's origin ONCE. v90 fed the view-local pixels straight to drawSeg/dots, so every line sat kMapAreaY px
// above its own hop dots (26 px) and the labels.
int drawPath(Screen& s, const MapView& v, const mc::RxPathResult& p, int sender_node, int drawW, bool bold,
             bool dots, bool labels, uint16_t col) {
    int  lx[mc::kRxPathMaxHops], ly[mc::kRxPathMaxHops];
    bool hok[mc::kRxPathMaxHops];
    int  sx = 0, sy = 0;
    bool sok = false;
    if (sender_node >= 0 && v.store != nullptr) {
        const mc::Contact& c = v.store->c[sender_node];
        sok = projectRaw(v, c.lat_e6, c.lon_e6, &sx, &sy);
    }
    for (int i = 0; i < (int)p.count; ++i) {
        hok[i] = false;
        if (p.hop[i].node < 0 || v.store == nullptr) continue;
        const mc::Contact& c = v.store->c[p.hop[i].node];
        hok[i] = projectRaw(v, c.lat_e6, c.lon_e6, &lx[i], &ly[i]);
    }

    // View-local -> SCREEN, once, and both loops read THIS array (the invariant the host test pins).
    TracePt hp[mc::kRxPathMaxHops];
    tracePathScreen(lx, ly, hok, (int)p.count, kMapAreaX, kMapAreaY, hp);
    const TracePt sp = traceScreenPoint(sx, sy, kMapAreaX, kMapAreaY);

    // S525 r4: the last leg ends at US (when My position is set).
    bool    mok = false;
    TracePt mp  = {};
    if (v.my_set) {
        int mx = 0, my = 0;
        mok = projectRaw(v, v.my_lat_e6, v.my_lon_e6, &mx, &my);
        if (mok) mp = traceScreenPoint(mx, my, kMapAreaX, kMapAreaY);
    }

    // S528 (Filip, option a): the legs come from ONE host-tested rule (tracePathLegs): neighbours in the real chain
    // are joined SOLID (the old drawing), and a run of unpositioned hops is BRIDGED with the live traces' dotted
    // 1 px line, so the real part of the path stays visible and the unknown part reads as unknown. The colour
    // belongs to the ROW's kind; every leg uses it.
    TracePathLeg legs[mc::kRxPathMaxHops + 2];
    const int    nlegs = tracePathLegs(sok, hok, (int)p.count, mok, legs, mc::kRxPathMaxHops + 2);
    auto at = [&](int id) -> TracePt { return id == kTraceLegSender ? sp : (id == kTraceLegMe ? mp : hp[id]); };
    int segs = 0;
    for (int i = 0; i < nlegs; ++i) {
        const TracePt a = at(legs[i].from), b = at(legs[i].to);
        if (legs[i].bridged) {
            int phase = 0;
            drawDottedSeg(s, a.x, a.y, b.x, b.y, col, &phase, drawW);
        } else {
            drawSeg(s, drawW, a.x, a.y, b.x, b.y, col, bold);
        }
        ++segs;
    }

    if (dots) {
        for (int i = 0; i < (int)p.count; ++i) {
            if (!hok[i]) continue;
            if (p.hop[i].ambiguous) {
                s.ring(hp[i].x, hp[i].y, 3, 1, col);   // hollow: ambiguous
            } else {
                s.disc(hp[i].x, hp[i].y, 4, (uint16_t)kMapVoid);
                s.disc(hp[i].x, hp[i].y, 3, col);
            }
        }
    }
    if (labels) drawHopLabels(s, v, p, drawW);
    return segs;
}

// ------------------------------------------------------- S525 r3: the LIVE animated traces (T), from OM and the L2
TraceEngine g_trace_engine;
const MapView* g_trace_view = nullptr;
int            g_trace_drawW = 0;
TraceAnimFrame g_trace_frames[kTraceInFlightMax];
int            g_trace_frame_count = 0;
long           g_trace_compose_ms = 0;

// The engine projects through the view of the frame being composed (the pan/zoom fix).
bool traceProjectScreen(int32_t lat_e6, int32_t lon_e6, int32_t* x, int32_t* y) {
    if (g_trace_view == nullptr || x == nullptr || y == nullptr) return false;
    int lx = 0, ly = 0;
    if (!projectRaw(*g_trace_view, lat_e6, lon_e6, &lx, &ly)) return false;
    *x = lx + kMapAreaX;
    *y = ly + kMapAreaY;
    return true;
}

// S551-E: true RGB565 blending into the map pixel happens in Screen (lineBlend / discBlend / ring's alpha /
// blendPx), so the falling-star trail and guide fade into whatever tile is underneath instead of being pre-mixed
// toward the void colour. The old fade565() helper is gone with the old solid-trail look.

// Which fingerprints have already been queued: each packet animates ONCE.
constexpr int kTraceSeenMax = 256;
static_assert((size_t)kTraceSeenMax >= mc::kRxLogCap, "the seen memory must hold the whole HEARD ring");
uint32_t      g_seen_fp[kTraceSeenMax];
int           g_seen_next = 0;

bool traceSeen(uint32_t fp) {
    if (fp == 0) return false;
    for (int i = 0; i < kTraceSeenMax; ++i)
        if (g_seen_fp[i] == fp) return true;
    return false;
}

void traceMarkSeen(uint32_t fp) {
    if (fp == 0) return;
    g_seen_fp[g_seen_next] = fp;
    g_seen_next            = (g_seen_next + 1) % kTraceSeenMax;
}

// S525 review (Claude): marks the WHOLE ring, whatever the A filter shows. Marking only the listed rows let a
// later A press ("All packets") turn every old ACK/PATH row into a "new" one, and the next packet would flood the
// engine with old traffic. `show_all` is kept for the callers; the ring (200) fits the seen memory (256).
void traceMarkViewSeen(bool /*show_all*/) {
    const mc::RxLog& log   = mc::rxLog();
    const size_t     count = mc::rxLogViewCount(log, true);
    for (size_t n = 0; n < count; ++n) {
        const mc::RxRow* r = mc::rxLogAt(log, (size_t)mc::rxLogViewIndex(log, true, n));
        if (r != nullptr && !traceSeen(r->fp)) traceMarkSeen(r->fp);
    }
}

// Resolve the row ONCE and queue it. A row with fewer than two positioned points (and not a direct arrival) is
// named once at debug level and never animated: no guessed hop, no invented endpoint.
bool traceQueueRow(const mc::RxRow& r, uint32_t start_ms) {
    TraceRoute route;
    // S526 rA: the saved My position goes on BOTH live paths (the T replay and the feed). loadMyPosition is
    // cached in map_link (no flash read here), exactly as main.cpp:3247 reads it for the draw. The build has no
    // default arguments any more, so this cannot silently fall back to "no me".
    om::map::MyPosition mp;
    (void)om::gpslink::effective(&mp, nullptr);
    if (!tracePrepareRoute(mc::contacts(), r, mp.set, mp.lat_e6, mp.lon_e6, &route)) {
        ESP_LOGD("tm/map", "trace: %08lx has fewer than 2 positioned points, not animated", (unsigned long)r.fp);
        return false;
    }
    route.start_ms = start_ms;
    return g_trace_engine.push(route);
}

}  // namespace

void mapTracesEnable(uint32_t now_ms, bool show_all) {
    g_trace_engine.drop();
    for (int i = 0; i < kTraceSeenMax; ++i) g_seen_fp[i] = 0;
    g_seen_next = 0;
    {
        om::mc::StoreLock l;
        const mc::RxLog&  log = mc::rxLog();
        size_t            count = mc::rxLogViewCount(log, show_all);
        const int         seed = count > (size_t)kTraceSeedMax ? kTraceSeedMax : (int)count;
        // Newest first in the ring; replay OLDEST FIRST, 260 ms apart (OM).
        for (int k = seed - 1; k >= 0; --k) {
            const mc::RxRow* r = mc::rxLogAt(log, (size_t)mc::rxLogViewIndex(log, show_all, (size_t)k));
            if (r == nullptr) continue;
            (void)traceQueueRow(*r, now_ms + (uint32_t)(seed - 1 - k) * kTraceStaggerMs);
        }
        traceMarkViewSeen(show_all);   // the replay owns these rows; a later feed must not animate them twice
    }
}

void mapTracesDisable() {
    g_trace_engine.drop();
    g_trace_frame_count = 0;
}

void mapTracesFeed(uint32_t now_ms, bool show_all) {
    om::mc::StoreLock l;
    const mc::RxLog&  log   = mc::rxLog();
    const size_t      count = mc::rxLogViewCount(log, show_all);
    for (size_t n = 0; n < count; ++n) {
        const mc::RxRow* r = mc::rxLogAt(log, (size_t)mc::rxLogViewIndex(log, show_all, n));
        if (r == nullptr || traceSeen(r->fp)) continue;
        traceMarkSeen(r->fp);
        (void)traceQueueRow(*r, now_ms);
    }
    traceMarkViewSeen(true);   // rows the filter hides are not "new" later either (see traceMarkViewSeen)
}

void mapTracesMarkSeenAndDrop(bool show_all) {
    g_trace_engine.drop();
    g_trace_frame_count = 0;
    om::mc::StoreLock l;
    traceMarkViewSeen(show_all);
}

bool mapTraceAnimating() { return g_trace_engine.busy(); }
int  mapTraceInFlight() { return g_trace_engine.inFlight(); }
long mapTraceLastComposeMs() { return g_trace_compose_ms; }

namespace {

// The animated route lines and tails, drawn AFTER the tiles and BEFORE the node markers.
// S526 rA: ONE dotted segment, integer stepping along the major axis, 3 px on / 3 px off. `phase` is carried
// across the whole route, so the pattern runs continuously through every corner. No float, no per-pixel length,
// no blending: a lit step is one framebuffer write.
void drawDottedSeg(Screen& s, int x0, int y0, int x1, int y1, uint16_t col, int* phase, int drawW) {
    // S528 round F (U3): `phase` is dereferenced below; refuse a null one before anything reads it.
    if (phase == nullptr) return;
    // S529 G6: the leg's FULL step count is what advances the phase, whether or not any of it is on screen,
    // so a clipped leg cannot shift the 3-on/3-off pattern of the legs after it. The loop below draws steps
    // i = 0..n_full inclusive, so ONE leg consumes n_full + 1 pattern steps:
    //   phase_next = (phase + n_full + 1) mod kTraceDashPeriod.
    const int n_full = traceDashSteps(x0, y0, x1, y1);
    if (n_full <= 0) {
        if (x0 >= kMapAreaX && x0 < kMapAreaX + drawW && y0 >= kMapAreaY &&
            y0 < kMapAreaY + kMapAreaH && traceDashLit(*phase))
            s.px(x0, y0, col);
        *phase = (*phase + n_full + 1) % kTraceDashPeriod;   // the zero-length leg is one step
        return;
    }
    // S528 round F (U4) + S529 G6: the clip is EXACT and in step space, to the map area EXPANDED by 2 px on
    // every side. The v117 exact-rect Cohen-Sutherland clip could put an endpoint one pixel past the adjacent
    // edge and then call a corner-grazing leg "both outside the same edge", dropping pixels the per-pixel DDA
    // drew (finding 7); and clipping to a new pair of endpoints re-parameterised the DDA, so its raster was
    // not the leg's. Here the loop walks the leg's OWN steps i = span.first..span.last, which the expanded
    // rect bounds (at most the rect's major axis) and which are exactly the pixels the unclipped per-pixel DDA
    // drew inside it. The per-pixel guard below keeps every WRITE inside the real rect.
    const TraceStepSpan span =
        traceDashSpanInRect(x0, y0, x1, y1, kMapAreaX - 2, kMapAreaY - 2, drawW + 4, kMapAreaH + 4);
    const int x_hi = kMapAreaX + drawW, y_hi = kMapAreaY + kMapAreaH;   // half-open
    if (span.last >= span.first) {
        const long long dx = (long long)x1 - x0, dy = (long long)y1 - y0;
        for (int i = span.first; i <= span.last; ++i) {
            // The pattern is the leg's own: step i is lit by traceDashLit(*phase + i), i.e. the clip's offset
            // span.first is simply where drawing starts in a sequence that still began at the leg's start.
            if (traceDashLit(*phase + i)) {
                const int x = (int)(x0 + dx * i / n_full);
                const int y = (int)(y0 + dy * i / n_full);
                // The expanded rect may hold a step just outside the map: this check is the write guard.
                if (x >= kMapAreaX && x < x_hi && y >= kMapAreaY && y < y_hi) s.px(x, y, col);
            }
        }
    }
    *phase = (*phase + n_full + 1) % kTraceDashPeriod;   // the leg's full count: later legs do not shift
}

// S551-E: the live guide. OM draws the whole route first as a dotted hint in the packet's own colour, weight
// 2.5, opacity 0.7, dash '3 6' (main map), then runs the falling star on it. This is the '3 6' pattern with the
// same step-space clip as drawDottedSeg, two pixels thick (offset across the line's major axis) and blended into
// the tile at f.guideAlpha. The pinned path's bridged 3/3 dotted leg is untouched.
bool inMapRect(int x, int y, int drawW) {
    return x >= kMapAreaX && x < kMapAreaX + drawW && y >= kMapAreaY && y < kMapAreaY + kMapAreaH;
}

void drawGuideSeg(Screen& s, int x0, int y0, int x1, int y1, uint16_t col, uint8_t alpha, int* phase, int drawW) {
    if (phase == nullptr || alpha == 0) return;
    const int n_full = traceDashSteps(x0, y0, x1, y1);
    int       ox = 0, oy = 1;
    traceBoldOffset(x0, y0, x1, y1, &ox, &oy);
    if (n_full <= 0) {
        if (traceGuideDashLit(*phase)) {
            for (int k = 0; k < kTraceGuideWidth; ++k) {
                const int px = x0 + ox * k, py = y0 + oy * k;
                if (inMapRect(px, py, drawW)) s.blendPx(px, py, col, alpha);
            }
        }
        *phase = (*phase + n_full + 1) % kTraceGuideDashPeriod;
        return;
    }
    const TraceStepSpan span = traceDashSpanInRect(x0, y0, x1, y1, kMapAreaX - 2, kMapAreaY - 2, drawW + 4,
                                                   kMapAreaH + 4);
    if (span.last >= span.first) {
        const long long dx = (long long)x1 - x0, dy = (long long)y1 - y0;
        for (int i = span.first; i <= span.last; ++i) {
            if (!traceGuideDashLit(*phase + i)) continue;
            const int x = (int)(x0 + dx * i / n_full);
            const int y = (int)(y0 + dy * i / n_full);
            for (int k = 0; k < kTraceGuideWidth; ++k) {
                const int px = x + ox * k, py = y + oy * k;
                if (inMapRect(px, py, drawW)) s.blendPx(px, py, col, alpha);
            }
        }
    }
    *phase = (*phase + n_full + 1) % kTraceGuideDashPeriod;
}

// One trail piece: a thick blended polyline. Width 1..5 px, drawn as parallel Bresenham lines offset across the
// line's major axis (the same rule as drawSeg's bold 2 px), each pixel mixed with the map below it.
void drawTracePiece(Screen& s, const TraceTrailPiece& p, uint16_t col, int drawW) {
    if (p.alpha == 0 || p.count < 2 || p.width == 0) return;
    const int w  = p.width;
    const int k0 = (w & 1) ? -(w / 2) : (1 - w / 2);   // odd: symmetric; even: 0..1, -1..2, ...
    const int k1 = w / 2;
    for (int i = 0; i + 1 < (int)p.count; ++i) {
        const TracePt a = p.pts[i], b = p.pts[i + 1];
        int           ox = 0, oy = 1;
        traceBoldOffset(a.x, a.y, b.x, b.y, &ox, &oy);
        for (int m = k0; m <= k1; ++m) {
            const int dx = ox * m, dy = oy * m;
            s.lineBlend(a.x + dx, a.y + dy, b.x + dx, b.y + dy, col, p.alpha, kMapAreaX, kMapAreaY,
                        kMapAreaX + drawW, kMapAreaY + kMapAreaH);
        }
    }
}

void drawTraceUnder(Screen& s, int drawW) {
    for (int i = 0; i < g_trace_frame_count; ++i) {
        const TraceAnimFrame& f = g_trace_frames[i];
        if (!f.live || f.direct || f.routeCount < 2) continue;
        const uint16_t col = typeColour(f.type);
        // The whole-route dotted hint first (fades with the burn-out), then the 10 trail pieces tail -> head.
        if (f.guideAlpha > 0) {
            int phase = 0;
            for (int k = 0; k + 1 < f.routeCount; ++k) {
                drawGuideSeg(s, f.route[k].x, f.route[k].y, f.route[k + 1].x, f.route[k + 1].y, col, f.guideAlpha,
                             &phase, drawW);
            }
        }
        for (int k = 0; k < f.pieceCount && k < kTraceTrailPieces; ++k) {
            drawTracePiece(s, f.pieces[k], col, drawW);
        }
    }
}

// The head (colour glow under a white core) and direct rings, drawn AFTER the markers and labels (L2
// screen_map.cpp two-pass order). Clipped to the MAP rect so a head at the edge never leaks over the status bar
// or the HEARD panel.
void drawTraceAbove(Screen& s, int drawW) {
    for (int i = 0; i < g_trace_frame_count; ++i) {
        const TraceAnimFrame& f = g_trace_frames[i];
        if (!f.live) continue;
        const uint16_t col = typeColour(f.type);
        if (f.direct) {
            if (f.ringR > 0 && f.ringAlpha > 0)
                s.ring(f.ring.x, f.ring.y, f.ringR, 2, col, f.ringAlpha);
        } else if (f.hasHead) {
            if (f.glowAlpha > 0)
                s.discBlend(f.head.x, f.head.y, kTraceGlowR, col, f.glowAlpha, kMapAreaX, kMapAreaY,
                            kMapAreaX + drawW, kMapAreaY + kMapAreaH);
            if (f.coreAlpha > 0)
                s.discBlend(f.head.x, f.head.y, kTraceCoreR, (uint16_t)kWhite, f.coreAlpha, kMapAreaX, kMapAreaY,
                            kMapAreaX + drawW, kMapAreaY + kMapAreaH);
        }
    }
}


// The HEARD panel: header + 26 px rows. The list is the filtered view (newest first), the selection box is the
// Nodes page's idiom (kSelBg + a 2 px kAcc ring), and the scroll is clamped here so a stale main.cpp value can
// never show an empty window with rows in the ring.
void drawPanel(Screen& s, const MapView& v, int drawW) {
    const int x0 = kMapAreaX + drawW;
    s.fillRect(x0, kMapAreaY, kMapPanelW, kMapAreaH, (uint16_t)kMapSide);
    s.vline(x0, kMapAreaY, kMapAreaY + kMapAreaH, kLine);
    s.fillRect(x0 + 1, kMapAreaY, kMapPanelW - 1, kHeardHeaderH, (uint16_t)kBar);
    s.hline(x0 + 1, x0 + kMapPanelW, kMapAreaY + kHeardHeaderH - 1, kLine);
    // S524 r8: with the LIST focused the header carries a 2 px gold underline, so the gold ring on a row and
    // the keys that work there are one visible state.
    if (v.list_focus) s.fillRect(x0 + 1, kMapAreaY + kHeardHeaderH - 2, kMapPanelW - 1, 2, kAcc);

    const size_t count = (v.rx != nullptr) ? mc::rxLogViewCount(*v.rx, v.show_all) : 0;
    const int    nodes_count = v.nodes_count;

    // S527 rA: ONE title line, both tabs. The active one is kInk (the panel's lit colour), the other kDimmer
    // (its unlit colour); NODES sits right-aligned so a longer "HEARD 12 · all" can never hide it.
    char head[28];
    char nhead[16];
    snprintf(head, sizeof(head), "HEARD %u%s", (unsigned)count, v.show_all ? " \xC2\xB7 all" : "");
    snprintf(nhead, sizeof(nhead), "NODES %d", nodes_count);
    const int   hb = textBaseline(s, Face::Hint, kMapAreaY, kHeardHeaderH);
    const Font* hf = fontFor(Face::Hint);
    const int   nw = (hf != nullptr && hf->ready()) ? hf->textWidth(nhead) : 42;
    const int   nx = x0 + kMapPanelW - 6 - nw;
    const int   hmax = nx - (x0 + 7) - 6;
    if (hmax > 4)
        drawTextClipped(s, Face::Hint, x0 + 7, hb, hmax, head, v.tab == 0 ? (uint16_t)kInk : (uint16_t)kDimmer);
    drawText(s, Face::Hint, nx, hb, nhead, v.tab == 1 ? (uint16_t)kInk : (uint16_t)kDimmer);

    // S527 rA: the NODES tab. Every contact heard from the air this boot, newest first; rows without a position
    // are listed too and carry a small "no pos" mark.
    if (v.tab == 1) {
        if (nodes_count <= 0 || v.store == nullptr || v.nodes_order == nullptr || v.store->c == nullptr) {
            drawTextClipped(s, Face::Hint, x0 + 10, textBaseline(s, Face::Hint, kMapAreaY + kHeardHeaderH, 30),
                            kMapPanelW - 20, "No nodes heard this boot", kDimmer);
            return;
        }
        const int total = nodes_count > (int)v.store->count ? (int)v.store->count : nodes_count;
        const int sel = v.nodes_sel < 0 ? 0 : (v.nodes_sel >= total ? total - 1 : v.nodes_sel);
        int       scroll = v.nodes_scroll < 0 ? 0 : v.nodes_scroll;
        const int max_scroll = total > kHeardRows ? total - kHeardRows : 0;
        if (scroll > max_scroll) scroll = max_scroll;
        if (v.nodes_sel_pub != nullptr && sel < scroll) scroll = sel;
        if (v.nodes_sel_pub != nullptr && sel >= scroll + kHeardRows) scroll = sel - kHeardRows + 1;

        for (int row = 0; row < kHeardRows; ++row) {
            const int n = scroll + row;
            if (n >= total) break;
            const int idx = v.nodes_order[n];
            if (idx < 0 || idx >= (int)v.store->count) continue;
            const mc::Contact& c = v.store->c[idx];

            const int ry = kMapAreaY + kHeardHeaderH + row * kHeardRowH;
            const bool selected = (v.nodes_sel_pub != nullptr && memcmp(c.pub, v.nodes_sel_pub, 32) == 0);
            if (selected) {
                s.fillRect(x0 + 2, ry, kMapPanelW - 4, kHeardRowH - 2, (uint16_t)kSelBg);
                if (v.list_focus) s.frame(x0 + 2, ry, kMapPanelW - 4, kHeardRowH - 2, kTmRingW, kAcc);
            }

            const int          bl    = textBaseline(s, Face::Hint, ry, kHeardRowH - 2);
            const uint16_t     tcol  = nodeTypeColour(c.type);
            const char*        tag   = mapNodeTypeTag(c.type);
            const int          tag_w = (hf != nullptr && hf->ready()) ? hf->textWidth(tag) : 8;
            const int          tag_x = x0 + 7;
            drawText(s, Face::Hint, tag_x, bl, tag, tcol);

            // Right column, right to left: the no-position mark, the hop badge, the age. The name gets what
            // is left, clipped, exactly as the HEARD rows treat their label.
            int cursor = x0 + kMapPanelW - 6;
            if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) {
                const int w = (hf != nullptr && hf->ready()) ? hf->textWidth("no pos") : 32;
                drawText(s, Face::Hint, cursor - w, bl, "no pos", kDimmer);
                cursor -= w + 4;
            }
            char hops[16];
            mapNodeHopText(c.path_len, hops, sizeof(hops));
            const int hw = (hf != nullptr && hf->ready()) ? hf->textWidth(hops) : 20;
            drawText(s, Face::Hint, cursor - hw, bl, hops, tcol);
            cursor -= hw + 4;

            char age[8];
            mapNodeAgeText(v.now_ms, c.boot_heard_ms, age, sizeof(age));
            const int aw = (hf != nullptr && hf->ready()) ? hf->textWidth(age) : 20;
            drawText(s, Face::Hint, cursor - aw, bl, age, kDim);
            cursor -= aw + 4;

            const int label_x = tag_x + tag_w + 4;
            const int label_w = cursor - label_x;
            if (label_w > 4)
                drawTextClipped(s, Face::Hint, label_x, bl, label_w,
                                c.name[0] != '\0' ? c.name : "(no name)", kInk);
        }
        return;
    }

    if (count == 0) {
        drawTextClipped(s, Face::Hint, x0 + 10, textBaseline(s, Face::Hint, kMapAreaY + kHeardHeaderH, 30),
                        kMapPanelW - 20, "No traffic heard yet", kDimmer);
        return;
    }

    const int sel = v.panel_sel < 0 ? 0 : (v.panel_sel >= (int)count ? (int)count - 1 : v.panel_sel);
    int       scroll = v.panel_scroll < 0 ? 0 : v.panel_scroll;
    const int max_scroll = (int)count > kHeardRows ? (int)count - kHeardRows : 0;
    if (scroll > max_scroll) scroll = max_scroll;
    if (sel < scroll) scroll = sel;
    if (sel >= scroll + kHeardRows) scroll = sel - kHeardRows + 1;

    for (int row = 0; row < kHeardRows; ++row) {
        const int n = scroll + row;
        if (n >= (int)count) break;
        const int live = mc::rxLogViewIndex(*v.rx, v.show_all, (size_t)n);
        const mc::RxRow* r = mc::rxLogAt(*v.rx, (size_t)live);
        if (r == nullptr) continue;

        const int ry = kMapAreaY + kHeardHeaderH + row * kHeardRowH;
        // S526 rA: NOTHING SELECTED draws NO box on any row (D opens the panel in that state).
        if (v.sel_fp != 0 && n == sel) {
            s.fillRect(x0 + 2, ry, kMapPanelW - 4, kHeardRowH - 2, (uint16_t)kSelBg);
            // S524 r8: the gold ring means "the LIST has the keys". With the MAP focused the selected row keeps
            // only the plain highlight, so nothing gold suggests Up/Down would pick a transmission.
            if (v.list_focus) s.frame(x0 + 2, ry, kMapPanelW - 4, kHeardRowH - 2, kTmRingW, kAcc);
        }

        char time[8];
        if (r->local_ts != 0) om::time_source::hhmmOf(r->local_ts, time, sizeof(time));
        else snprintf(time, sizeof(time), "--:--");
        const int    bl = textBaseline(s, Face::Hint, ry, kHeardRowH - 2);
        const Font*  hf = fontFor(Face::Hint);
        const int    time_w = (hf != nullptr && hf->ready()) ? hf->textWidth(time) : 32;
        drawText(s, Face::Hint, x0 + 7, bl, time, kDim);

        // S524 r7: the payload type's tag, in the row's own kind colour, between the time and the label. An
        // unknown type is two hex digits, so every heard row is named even when the app has no branch for it.
        char tag[8];
        mc::rxTypeTag(r->type, tag);
        const int tag_x = x0 + 7 + time_w + 4;
        const int tag_w = (hf != nullptr && hf->ready()) ? hf->textWidth(tag) : 14;
        drawText(s, Face::Hint, tag_x, bl, tag, typeColour(r->type));

        // Right column, drawn right to left: the copies mark, then the hop badge (S526 v100: no "!" any more, the
        // badge's "3/4H" already says a path is only partly on the map). This keeps the label's width honest.
        int cursor = x0 + kMapPanelW - 6;

        mc::RxPathResult p;
        const bool resolved = (r->hops > 0 && v.store != nullptr &&
                               mc::resolveRxPath(*v.store, r->path, r->hops, r->hash_size, &p, v.my_set, v.my_lat_e6, v.my_lon_e6));
        if (r->copies > 1) {
            char extra[8];
            om::ui::rxCopiesMark(r->copies, extra, sizeof(extra));
            const Font* f = fontFor(Face::Hint);
            const int   w = (f != nullptr && f->ready()) ? f->textWidth(extra) : 14;
            drawText(s, Face::Hint, cursor - w, bl, extra, kAcc);
            cursor -= w + 3;
        }

        char badge[16];
        om::ui::rxHopBadge(r->hops, resolved ? (int)p.placed : 0, badge, sizeof(badge));
        const Font* bf = fontFor(Face::Hint);
        const int   bw = (bf != nullptr && bf->ready()) ? bf->textWidth(badge) : 24;
        drawText(s, Face::Hint, cursor - bw, bl, badge, typeColour(r->type));
        cursor -= bw + 4;

        const int label_x = tag_x + tag_w + 4;
        const int label_w = cursor - label_x;
        if (r->label[0] != '\0' && label_w > 4)
            drawTextClipped(s, Face::Hint, label_x, bl, label_w, r->label, typeColour(r->type));
    }

    // S526 v100 (Filip: the marks "should be at least more clear what they represent"): one legend line in the
    // space under the last row (430 - 24 - 15 x 26 = 16 px), so no row is lost. The longest wording that fits the
    // panel is used, measured with the real font.
    const int ly = kMapAreaY + kHeardHeaderH + kHeardRows * kHeardRowH;
    const int lh = kMapAreaY + kMapAreaH - ly;
    if (lh >= 12) {
        static const char* const kLegend[] = {
            "H hops \xC2\xB7 3/4H: 3 on map \xC2\xB7 \xC3\x97" "3 heard 3 times \xC2\xB7 DIR direct",
            "H hops \xC2\xB7 3/4H: 3 on map \xC2\xB7 \xC3\x97" "3 heard 3\xC3\x97 \xC2\xB7 DIR direct",
            "H hops \xC2\xB7 \xC3\x97" "3 heard 3 times \xC2\xB7 DIR direct",
            "H hops \xC2\xB7 \xC3\x97 heard \xC2\xB7 DIR direct",
        };
        const Font* lf    = fontFor(Face::Hint);
        const int   avail = kMapPanelW - 10;
        int         pick  = (int)(sizeof(kLegend) / sizeof(kLegend[0])) - 1;
        for (int i = 0; i < (int)(sizeof(kLegend) / sizeof(kLegend[0])); ++i) {
            if (lf != nullptr && lf->ready() && lf->textWidth(kLegend[i]) <= avail) {
                pick = i;
                break;
            }
        }
        static int s_logged_pick = -1;
        if (s_logged_pick != pick) {
            s_logged_pick = pick;
            ESP_LOGI("tm/map", "HEARD legend: wording %d of %d fits (%d px available)", pick + 1,
                     (int)(sizeof(kLegend) / sizeof(kLegend[0])), avail);
        }
        s.hline(x0 + 1, x0 + kMapPanelW, ly, kLine);
        drawTextClipped(s, Face::Hint, x0 + 5, textBaseline(s, Face::Hint, ly + 1, lh - 1), avail, kLegend[pick],
                        kDimmer);
    }
}

// S524 r8: the transmission menu and its two sheets, in the app's ONE sheet look (drawChatSheet). The rows are
// copied into file-scope SheetLine buffers so the page's stack cost does not grow with the sheet.
void drawTransmissionOverlay(Screen& s, const MapView& v) {
    // A sheet sits ON the menu: while it is open the menu is still the state Esc returns to, but only the
    // sheet may be drawn (one plate at a time).
    if (v.sheet == 3 && v.sheet_pw_edit) {
        // S556 F5: the Ping sheet's Password field replaces the sheet while the user types.
        drawPingPasswordEntry(s, v.sheet_title, v.sheet_pw_text, v.sheet_pw_len, v.sheet_pw_cursor,
                              v.sheet_pw_remember);
    } else if (v.sheet != 0 && v.sheet_lines != nullptr && v.sheet_count > 0) {
        int n = v.sheet_count > om::ui::kRxSheetMaxRows ? om::ui::kRxSheetMaxRows : v.sheet_count;
        for (int i = 0; i < n; ++i) {
            g_sheet_lines[i].label   = v.sheet_lines[i].label;
            g_sheet_lines[i].value   = v.sheet_lines[i].value;
            g_sheet_lines[i].dim     = v.sheet_lines[i].dim;
            g_sheet_lines[i].focused = false;
        }
        drawChatSheet(s, v.sheet_title, v.sheet_sub, g_sheet_lines, n, 12, 56, 26);
    } else if (v.menu_open && v.menu_rows != nullptr && v.menu_count > 0) {
        int n = v.menu_count > om::ui::kMaxRxMenuRows ? om::ui::kMaxRxMenuRows : v.menu_count;
        for (int i = 0; i < n; ++i) {
            g_menu_lines[i].label   = v.menu_rows[i].label != nullptr ? v.menu_rows[i].label : "";
            g_menu_lines[i].value   = v.menu_rows[i].value != nullptr ? v.menu_rows[i].value : "";
            g_menu_lines[i].dim     = v.menu_rows[i].dim;
            g_menu_lines[i].focused = (i == v.menu_focus);
        }
        drawChatSheet(s, v.menu_title, v.menu_sub, g_menu_lines, n, 16, 64, 42);
    }
}

// T4: the attribution comes from the pack, not from a fixed string. It is clipped to the map's width in WHOLE
// UTF-8 code points with an ellipsis, so a long manifest cannot run under the panel or off the screen.
void drawAttributionRight(Screen& s, int right, int y, int max_w) {
    const char* text = om::maplink::attributionForFrame();
    if (text == nullptr || text[0] == '\0' || max_w <= 0) return;
    const Font* f = fontFor(Face::Hint);
    if (f == nullptr || !f->ready()) {
        drawTextRight(s, Face::Hint, right, y, text, kWhite);
        return;
    }
    if (f->textWidth(text) <= max_w) {
        drawTextRight(s, Face::Hint, right, y, text, kWhite);
        return;
    }
    static const char kEll[] = "\xE2\x80\xA6";
    const int        ell_w   = f->textWidth(kEll);
    const int        limit   = max_w - ell_w;
    if (limit <= 0) return;
    const size_t n   = strlen(text);
    size_t       end = 0;
    size_t       i   = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)text[i];
        size_t              step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > n) break;
        if (f->textWidthRange(text, (int)(i + step)) > limit) break;
        end = i + step;
        i += step;
    }
    if (end == 0) return;
    char buf[om::map::kPackAttributionMax + 4];
    memcpy(buf, text, end);
    memcpy(buf + end, kEll, sizeof(kEll));   // includes the NUL
    drawTextRight(s, Face::Hint, right, y, buf, kWhite);
}

}  // namespace

// S531 (Claude): the diagnostic split (map_page.h).
static MapSplit g_map_split;
const MapSplit& mapSplit() { return g_map_split; }
void            mapSplitReset() { g_map_split = MapSplit{}; }

void drawMap(Screen& s, const MapView& v) {
    int64_t ms_t = esp_timer_get_time();   // S531: the split's running mark
    auto    ms_step = [&ms_t](int64_t& acc) {
        const int64_t now = esp_timer_get_time();
        acc += now - ms_t;
        ms_t = now;
    };
    ++g_map_split.frames;
    // S531 (Claude): no full clear on the Map (v135: the map area was painted three times per frame: the clear,
    // the void fill below, then the tiles). Only the two strips outside the map area are cleared here; the
    // void fill + the panel fill below cover the whole map area, 0..kMapAreaW (drawW + kMapPanelW = 800 when
    // the panel is open), rows kMapAreaY..kMapAreaY+kMapAreaH. Every pixel of the frame is still written.
    s.fillRect(0, 0, s.width(), kMapAreaY, (uint16_t)kBg);
    s.fillRect(0, kMapAreaY + kMapAreaH, s.width(), s.height() - (kMapAreaY + kMapAreaH), (uint16_t)kBg);
    drawStatusBar(s, v.clock, v.battery_pct, v.charging);
    ms_step(g_map_split.clear_us);

    const int drawW = mapDrawW(v.panel_open);
    g_tile_x1       = kMapAreaX + drawW;
    // S531 (Claude, v138): the void colour goes only where no tile lands (a tile not decoded yet, and any strip
    // outside the tile grid at the world's edge), filled inside the tile loop below; v136 filled the whole map
    // area first and then covered it with tiles (9.4 ms per frame). The panel paints its own background
    // (drawPanel's first fillRect), so the fill that used to sit here for it was a second paint too.
    // Without a card there are no tiles at all: the whole map area is the void.
    auto voidRect = [&](int x, int y, int w, int h) {   // clipped to the MAP part of the area
        int x0 = x < kMapAreaX ? kMapAreaX : x, y0 = y < kMapAreaY ? kMapAreaY : y;
        int x1 = x + w > g_tile_x1 ? g_tile_x1 : x + w;
        int y1 = y + h > kMapAreaY + kMapAreaH ? kMapAreaY + kMapAreaH : y + h;
        if (x1 > x0 && y1 > y0) s.fillRect(x0, y0, x1 - x0, y1 - y0, kMapVoid);
    };
    // S556 D-I3: an empty map says why, in one plain line. The caller's problem (no card) wins; otherwise ask
    // the enabled packs whether any of them covers this zoom (core/map_packs's packZoomGapText, host-tested). If
    // none does, show that instead of a silent void (or a scaled placeholder that looks like this zoom's map).
    const char* problem = (v.problem != nullptr && v.problem[0] != '\0') ? v.problem : nullptr;
    char        gap_text[128] = "";
    if (problem == nullptr) {
        om::map::PackInfo packs[om::map::kMaxMapPacks];
        int               n = om::maplink::packCount();
        if (n < 0) n = 0;
        if (n > (int)om::map::kMaxMapPacks) n = (int)om::map::kMaxMapPacks;
        int have = 0;
        for (int i = 0; i < n; ++i) {
            if (om::maplink::packAt(i, &packs[have])) ++have;
        }
        if (om::map::packZoomGapText(packs, have, v.z2, gap_text, sizeof(gap_text)) > 0) problem = gap_text;
    }
    if (problem != nullptr) voidRect(kMapAreaX, kMapAreaY, drawW, kMapAreaH);
    ms_step(g_map_split.fills_us);

    int    drawn = 0, placeheld = 0, queued = 0;
    int    vt_cols = 0, vt_rows = 0, vt_count = 0;
    long   composed_us = 0;
    int    traces_drawn = 0;

    if (problem != nullptr) {
        drawText(s, Face::Body, kTmPad + 4, kMapAreaY + 28, problem, kDim);
    } else {
        const int64_t            t0 = esp_timer_get_time();
        const om::map::ViewTiles vt = om::map::viewTilesForZoom(v.z2, v.wx, v.wy, drawW, kMapAreaH);
        vt_cols  = vt.cols;
        vt_rows  = vt.rows;
        vt_count = vt.count;
        const om::map::ZoomDir dir = (g_prev_z < 0 || v.z2 == g_prev_z)
                                         ? om::map::ZoomDir::Same
                                         : (v.z2 > g_prev_z ? om::map::ZoomDir::In : om::map::ZoomDir::Out);
        g_prev_z = v.z2;

        // The SOURCE level's tiles: a whole step draws them 1:1, a half step scales them by 1/sqrt(2). The blit
        // bounds come from the SAME projection as every marker and line (zoomWorldToScreen), and a tile's width is
        // the difference between its two edges, so there is never a one-pixel seam.
        const int      src_z = om::map::zoomSourceZ(v.z2);
        const uint8_t  tile_z = (uint8_t)src_z;
        const bool     half   = om::map::zoom2Half(v.z2);
        HalfBlitCtx    half_ctx{&s, drawW};
        queued = om::maplink::showView(tile_z, vt);
        {
            // The tile grid's screen extent (the same projection as every tile edge below). Inside it every pixel
            // belongs to exactly one tile; outside it (the world's edge) there is no tile, so it is void.
            const int64_t gwx0 = (int64_t)vt.x0 * om::map::kTilePx, gwy0 = (int64_t)vt.y0 * om::map::kTilePx;
            const int     gx0  = kMapAreaX + (int)om::map::zoomWorldToScreen(v.z2, gwx0 - v.wx);
            const int     gy0  = kMapAreaY + (int)om::map::zoomWorldToScreen(v.z2, gwy0 - v.wy);
            const int gx1 = kMapAreaX + (int)om::map::zoomWorldToScreen(
                                            v.z2, gwx0 + (int64_t)vt.cols * om::map::kTilePx - v.wx);
            const int gy1 = kMapAreaY + (int)om::map::zoomWorldToScreen(
                                            v.z2, gwy0 + (int64_t)vt.rows * om::map::kTilePx - v.wy);
            voidRect(kMapAreaX, kMapAreaY, gx0 - kMapAreaX, kMapAreaH);           // left of the grid
            voidRect(gx1, kMapAreaY, kMapAreaX + drawW - gx1, kMapAreaH);          // right of it
            voidRect(gx0, kMapAreaY, gx1 - gx0, gy0 - kMapAreaY);                  // above it
            voidRect(gx0, gy1, gx1 - gx0, kMapAreaY + kMapAreaH - gy1);            // below it
        }
        for (int row = 0; row < vt.rows; row++) {
            for (int col = 0; col < vt.cols; col++) {
                const uint32_t tx = vt.x0 + (uint32_t)col;
                const uint32_t ty = vt.y0 + (uint32_t)row;
                const int64_t  twx = (int64_t)tx * om::map::kTilePx;
                const int64_t  twy = (int64_t)ty * om::map::kTilePx;
                const int      dx = kMapAreaX + (int)om::map::zoomWorldToScreen(v.z2, twx - v.wx);
                const int      dy = kMapAreaY + (int)om::map::zoomWorldToScreen(v.z2, twy - v.wy);
                const int      dw = (int)(om::map::zoomWorldToScreen(v.z2, twx + om::map::kTilePx - v.wx) -
                                          om::map::zoomWorldToScreen(v.z2, twx - v.wx));
                const int      dh = (int)(om::map::zoomWorldToScreen(v.z2, twy + om::map::kTilePx - v.wy) -
                                          om::map::zoomWorldToScreen(v.z2, twy - v.wy));
                if (half) {
                    // A half step skips the placeholder rule (the ticket allows it): an undecoded z+1 tile
                    // leaves the void colour, and the worker brings it. Placeholders would need a second scale
                    // rule on top of the parent/child geometry, which is exactly what this round does not add.
                    if (om::maplink::drawTileScaledAt(tile_z, tx, ty, 0, 0, om::map::kTilePx, om::map::kTilePx, dx,
                                                      dy, dw, dh, &blitHalfTile, &half_ctx)) {
                        ++drawn;
                    } else {
                        voidRect(dx, dy, dw, dh);   // S531 v138: not decoded yet
                    }
                } else if (om::maplink::drawTile(tile_z, tx, ty, dx, dy, &blitCallback, &s)) {
                    ++drawn;
                } else {
                    // S531 v138: not decoded yet. The void first, so a stand-in that covers only part of the tile
                    // (or none) never leaves the previous frame's pixels behind.
                    voidRect(dx, dy, dw, dh);
                    if (drawPlaceholders(s, tile_z, tx, ty, dx, dy, dir)) ++placeheld;
                }
            }
        }
        if (queued < 0)
            drawText(s, Face::Hint, kMapAreaX + kTmPad, kMapAreaY + 4, "view too large for the tile queue",
                     kWhite);
        // S556 D-I3: the pack range covers this zoom, nothing was drawn, nothing is queued and the worker is
        // idle: the blank is a hole in the pack or a card read failure (map_link logs the read error once). Say
        // so instead of leaving a silent void.
        if (drawn == 0 && queued == 0 && !om::maplink::busy()) {
            drawText(s, Face::Body, kTmPad + 4, kMapAreaY + 28,
                     "No map tiles drawn: the pack has none here or the card read failed", kDim);
        }
        ms_step(g_map_split.tiles_us);

        {
            om::mc::StoreLock l;
            ms_step(g_map_split.lock_us);
            // S525 r3: the LIVE traces. Sampled once for this frame (georeferenced, projected through THIS view),
            // route lines and tails drawn AFTER the tiles and BEFORE the node markers; the dots and rings are drawn
            // after the markers. Nothing is sampled when T is off, so the layer costs nothing.
            g_trace_view = &v;
            g_trace_drawW = drawW;
            if (v.traces && v.screen_on) {
                const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
                g_trace_frame_count = g_trace_engine.sample(now_ms, traceProjectScreen, g_trace_frames,
                                                            kTraceInFlightMax);
                drawTraceUnder(s, drawW);
            } else {
                g_trace_frame_count = 0;
            }
            traces_drawn = g_trace_frame_count;

            // S524 r8: the SELECTED row's path, drawn whenever the panel is open. With the LIST focused it
            // follows Up/Down at once; with the MAP focused it stays so the view can be panned around it.
            // Closing the panel clears sel_fp, which is what removes it.
            // S527 rA: ONE drawing rule for both a selected HEARD row and a ping answer's PATH. The caller has
            // already taken the store lock; the fingerprint finds the row in the SAME rx log the panel reads.
            auto drawRxPath = [&](uint32_t fp) {
                if (fp == 0 || v.rx == nullptr || v.store == nullptr) return;
                size_t live = 0;
                if (!mc::rxLogFind(*v.rx, fp, &live)) return;
                const mc::RxRow* r = mc::rxLogAt(*v.rx, live);
                if (r == nullptr) return;
                // S528 (Filip: "not all MSGs have drawn lines, even when sender has a known position"): a DIRECT
                // row (0 hops) has no path to resolve, and resolveRxPath refuses hops == 0, so the selection used
                // to return here and drawPath's own "sender -> me" leg (p.count == 0) was never reached. A direct
                // row now goes to drawPath with the empty result; a hop row still needs the resolver.
                mc::RxPathResult p;
                if (r->hops > 0 && !mc::resolveRxPath(*v.store, r->path, r->hops, r->hash_size, &p, v.my_set,
                                                      v.my_lat_e6, v.my_lon_e6))
                    return;
                const int sender = mc::rxPathSenderNode(*v.store, r->sender_key, r->sender_key_len, r->label);
                (void)drawPath(s, v, p, sender, drawW, true, true, v.show_names, typeColour(r->type));
            };
            // The HEARD tab's selection draws on its own tab; switching to NODES hides it (the NODES selection
            // owns the map there). Closing the panel clears sel_fp, which is what removes it.
            if (v.panel_open && v.tab == 0 && v.sel_fp != 0) drawRxPath(v.sel_fp);
            // S527 rA: a ping answered over a path. The reply's own rx row is the input; nothing is re-derived.
            if (v.panel_open && v.ping_fp != 0) drawRxPath(v.ping_fp);
            drawMapNodes(s, v, drawW, v.show_names);
            // S525 r4: ME, above the node markers and every label, below the trace dots. A distinct 2 px accent
            // ring with a small centre dot, so it is never mistaken for a node's own disc.
            if (v.my_set) {
                int mx = 0, my = 0;
                if (om::map::projectForView(v.z2, v.wx, v.wy, drawW, kMapAreaH, v.my_lat_e6, v.my_lon_e6, &mx,
                                            &my)) {
                    s.disc(kMapAreaX + mx, kMapAreaY + my, 3, (uint16_t)kBg);
                    s.ring(kMapAreaX + mx, kMapAreaY + my, 7, 2, (uint16_t)kAcc);
                    s.disc(kMapAreaX + mx, kMapAreaY + my, 1, (uint16_t)kAcc);
                    // S535 V: "every place that shows My position says which it is". The marker carries it too.
                    const char* tag = v.my_gps ? "me \xC2\xB7 GPS" : "me \xC2\xB7 picked";
                    const int ly = kMapAreaY + my - 17;
                    drawText(s, Face::Hint, kMapAreaX + mx + 10,
                             textBaseline(s, Face::Hint, ly < kMapAreaY ? kMapAreaY : ly, 14), tag,
                             (uint16_t)kAcc);
                }
            }
            // S525 r3: the dots and rings ABOVE markers and labels (L2's two-pass order).
            drawTraceAbove(s, drawW);
            ms_step(g_map_split.overlay_us);
        }

        const int cx = kMapAreaX + drawW / 2;
        const int cy = kMapAreaY + kMapAreaH / 2;
        s.fillRect(cx - 12, cy, 24, 1, kAcc);
        s.fillRect(cx, cy - 12, 1, 24, kAcc);
        s.frame(cx - 3, cy - 3, 6, 6, 1, kAcc);
        // S525 r4: after 'p' the centre that was just taken is marked for 2 s: a 1 px accent ring round the
        // permanent crosshair, so the user sees exactly which point became "me". Nothing is drawn after that.
        // S526 rB: in PICK MODE the same ring is drawn STEADY, because the crosshair is the thing being placed.
        if (v.show_my_centre || v.picking) s.ring(cx, cy, 10, 1, (uint16_t)kAcc);
        if (v.picking) {
            // The one line that says what the cross is for. A small plate keeps it readable over tiles.
            static const char* kPickLine = "Pick my position: move the cross, Enter saves";
            const Font* pf  = fontFor(Face::Hint);
            const int   ptw = (pf != nullptr && pf->ready()) ? pf->textWidth(kPickLine) : 240;
            const int   px0 = kMapAreaX + 8;
            const int   py0 = kMapAreaY + 6;
            drawRoundedRect(s, px0, py0, ptw + 20, 22, 4, kPanel2);
            s.frame(px0, py0, ptw + 20, 22, 1, kLine);
            drawText(s, Face::Hint, px0 + 10, textBaseline(s, Face::Hint, py0, 22), kPickLine, kAcc);
        }
        composed_us = (long)(esp_timer_get_time() - t0);
        g_trace_compose_ms = composed_us / 1000;
    }

    // The panel is composed in the same measured frame; the log line below is the page's existing cost line.
    // S524 r6: the row count the log prints is read UNDER THE SAME LOCK as the panel it describes, not later
    // outside it (a packet arriving in between made the two numbers disagree).
    int panel_count = 0;
    ms_step(g_map_split.rest_us);   // the crosshair / pick plate above (the no-card path lands here too)
    if (v.panel_open) {
        om::mc::StoreLock l;
        drawPanel(s, v, drawW);
        if (v.rx != nullptr) panel_count = (int)mc::rxLogViewCount(*v.rx, v.show_all);
    }
    ms_step(g_map_split.panel_us);

    {
        char ztext[8];
        om::map::zoomText(v.z2, ztext, sizeof(ztext));
        const Font* zf  = fontFor(Face::Hint);
        const int   ztw = (zf != nullptr && zf->ready()) ? zf->textWidth(ztext) : 18;
        const int   zpw = ztw + 16;
        const int   zph = 20;
        const int   zx  = kMapAreaX + drawW - 8 - zpw;
        const int   zy  = kMapAreaY + 8;
        drawRoundedRect(s, zx, zy, zpw, zph, 4, kPanel2);
        s.frame(zx, zy, zpw, zph, 1, kLine);
        drawTextCentred(s, Face::Hint, zx + zpw / 2, textBaseline(s, Face::Hint, zy, zph), ztext, kInk);
    }

    drawAttributionRight(s, kMapAreaX + drawW - 6, kMapAreaY + kMapAreaH - 6, drawW - 12);

    // S524 r8: the transmission menu / hop list / Details sheet sit above the page, under the hint bar.
    drawTransmissionOverlay(s, v);
    ms_step(g_map_split.rest_us);   // zoom chip, credits, overlay sheets

    if (composed_us > 0 && om::ui::mapViewLogAllowed(usb_serial_jtag_is_connected())) {
        char ztext[8];
        om::map::zoomText(v.z2, ztext, sizeof(ztext));
        ESP_LOGI("tm/map",
                 "view %s %dx%d tiles: %d drawn, %d of %d visible, %d queued, traces %d, panel %d, composed in "
                 "%ld ms",
                 ztext, vt_cols, vt_rows, drawn, drawn + placeheld, vt_count, queued, traces_drawn,
                 panel_count, composed_us / 1000);
    }
    ms_step(g_map_split.log_us);    // the per-frame "view z…" line itself

    // S552-Q: the 'p' Position source pop-up, using the ONE shared picker look over the page and under
    // the hint bar. Row 0 is GPS, row 1 is Pick on map; the current pos_choice row carries the '*' mark.
    // S553-A: fit = true, so the panel is only as tall as its title + two rows and as wide as the widest
    // real text, centred in the map area above the hint bar (Filip: the fixed Settings box was mostly empty).
    // S553-A2: the GPS row is MEASURED with the widest possible status text while the live value is still
    // drawn, and the Pick on map row keeps measuring its real value (it changes only on a save, panel closed).
    if (v.pos_source_open) {
        RadioPickerItem items[kPosSourceRowCount];
        const char*     gps_fit    = mapGpsFitText();
        items[0].label             = kPosSourceGpsLabel;
        items[0].hint              = v.pos_gps_value;
        items[0].measure_hint      = gps_fit[0] != '\0' ? gps_fit : nullptr;
        items[0].current           = posSourceRowIsCurrent(0, v.pos_choice_gps);
        items[1].label             = kPosSourcePickLabel;
        items[1].hint              = v.pos_picked_value;
        items[1].current           = posSourceRowIsCurrent(1, v.pos_choice_gps);
        RadioPickerView pv;
        pv.title  = kPosSourceTitle;
        pv.items  = items;
        pv.count  = kPosSourceRowCount;
        pv.focus  = v.pos_source_focus;
        pv.scroll = 0;
        pv.fit    = true;
        drawRadioPicker(s, pv);
    }

    // S526 rB: PICK MODE has its own four chips and nothing else (the panel is closed; the menu cannot open).
    if (v.pos_source_open) {
        drawHintBarSpecs(s, tm::Page::Map, kMapPosSourceHints, kMapPosSourceHintCount);
    } else if (v.picking) {
        static const HintItem hints[] = {
            {"dpad", "move"}, {"+/-", "zoom"}, {"Enter", "save"}, {"esc", "cancel"}};
        drawHintBar(s, tm::Page::Map, hints, 4);
    } else if (v.sheet != 0) {
        // S552 K3 (bug B3): the Hop list / Details / Ping sheets are modal; a long Ping sheet adds up/dn scroll.
        // S556 F5: a Ping sheet's bar names the Password key, and the entry field has its own typing bar.
        if (v.sheet == 3) {
            if (v.sheet_pw_edit)
                drawHintBarSpecs(s, tm::Page::Map, kPingPasswordHints, kPingPasswordHintCount);
            else if (v.sheet_scrollable)
                drawHintBarSpecs(s, tm::Page::Map, kPingSheetScrollHints, kPingSheetScrollHintCount);
            else
                drawHintBarSpecs(s, tm::Page::Map, kPingSheetHints, kPingSheetHintCount);
        } else if (v.sheet_scrollable)
            drawHintBarSpecs(s, tm::Page::Map, kMapSheetScrollHints, kMapSheetScrollHintCount);
        else
            drawHintBarSpecs(s, tm::Page::Map, kMapSheetHints, kMapSheetHintCount);
    } else if (v.menu_open) {
        drawHintBarSpecs(s, tm::Page::Map, kMapMenuHints, kMapMenuHintCount);
    } else if (v.panel_open && v.list_focus) {
        // S526 rA: Esc's label says which of its two jobs it will do here (clear a selection / close), and
        // t/l are ON chips. S552 K3: Left/Right switch the HEARD / NODES tab and are named here. The 8 chips
        // end at x=668 of the 774 px limit (measured on sans_hint11).
        HintSpec bar[kMapListHintCount];
        for (int i = 0; i < kMapListHintCount; ++i) bar[i] = kMapListHints[i];
        if (v.sel_fp != 0) bar[4].label = "clear";
        bar[5].on = v.traces;
        bar[6].on = v.show_all;
        bar[7].on = v.show_names;
        drawHintBarSpecs(s, tm::Page::Map, bar, kMapListHintCount);
    } else if (v.panel_open) {
        // S529 N2: 9 chips now — the 8 above plus `c centre` (which reads "follow" in gold while FOLLOW is on).
        // Measured on the shipped sans_hint11 advances with chrome.cpp's own rule (kw = max(textWidth(key)+10,
        // 30); item = kw+4+8+lw+10; start x = 18; limit 774 = 800 - 18 - 8):
        //   · the 8 without `c`            ends at x = 654 (120 px spare);
        //   · + `c centre`                 ends at x = 742 ( 32 px spare);
        //   · + `c follow` (the ON label)  ends at x = 739 ( 35 px spare).
        // So no chip is dropped and nothing else moves; the bar's loop cap was raised from 8 to 9 for this row.
        static const HintItem hints[] = {{"dpad", "pan"},  {"+/-", "zoom"},  {"tab", "list"}, {"t", "traces", false},
                                         {"a", "all", false}, {"l", "names", false}, {"d", "close"},
                                         {"esc", "close"}, {"c", "centre", false}};
        HintItem bar[9];
        for (int i = 0; i < 9; ++i) bar[i] = hints[i];
        bar[3].on = v.traces;
        bar[4].on = v.show_all;
        bar[5].on = v.show_names;
        if (v.sel_fp != 0) bar[7].label = "clear";
        bar[8].on = v.follow;
        if (v.follow) bar[8].label = "follow";   // the ON chip says FOLLOW, in gold
        drawHintBar(s, tm::Page::Map, bar, 9);
    } else {
        // S529 N2: the `c centre` chip (5 -> 6). S552 K3: `p my pos` is named too; the 7 chips end at x = 626
        // of the 774 px limit, and with the ON label `c follow` still leave 148 px spare.
        HintSpec on[kMapClosedHintCount];
        for (int i = 0; i < kMapClosedHintCount; ++i) on[i] = kMapClosedHints[i];
        on[2].on = v.traces;
        on[3].on = v.show_names;
        on[5].on = v.follow;
        if (v.follow) on[5].label = "follow";
        drawHintBarSpecs(s, tm::Page::Map, on, kMapClosedHintCount);
    }
    ms_step(g_map_split.rest_us);   // the hint bar
}

}  // namespace ui
}  // namespace om
