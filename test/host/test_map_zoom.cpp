// SPDX-License-Identifier: MIT
// S531: the Map's HALF-STEP zoom. Three rules are pinned here, because each one is invisible on the glass until
// it is wrong:
//   1. the KEY steps — Ctrl +/- moves one half step (9..17 plus 9.5..16.5, never 17.5), plain +/- moves to the
//      next WHOLE level and lands on the adjacent whole level when it starts from a half step;
//   2. the ONE projection — a lat/lon drawn at z14.5 is the same place as z15 scaled by 1/sqrt(2) within 1 px,
//      the screen centre survives a half-step zoom within 1 px, and a pan of 8/64/256 SCREEN pixels stays that;
//   3. the SOURCE TILE RANGE — a half-step view asks for z+1 tiles, and 800 x 430 can be 6 x 4 = 24 of them.
#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "map_nodes.h"
#include "map_pack.h"
#include "map_view.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long long g_ = static_cast<long long>(got);                                \
    const long long w_ = static_cast<long long>(want);                               \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %lld, want %lld)\n", __FILE__, __LINE__,     \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_NEAR(got, want, tol)                                                   \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long long g_ = static_cast<long long>(got);                                \
    const long long w_ = static_cast<long long>(want);                               \
    if (llabs(g_ - w_) > (tol)) {                                                    \
      printf("FAIL %s:%d  %s ~ %s (got %lld, want %lld +-%d)\n", __FILE__, __LINE__, \
             #got, #want, g_, w_, (int)(tol));                                       \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

void testStepRules() {
  printf("test  Ctrl +/- half steps and plain +/- whole steps, both ends\n");
  // Whole 14 (z2 28) up a half step is 14.5 (29); another is 15 (30).
  CHECK_EQ(om::map::zoomHalfStep(28, +1), 29);
  CHECK_EQ(om::map::zoomHalfStep(29, +1), 30);
  CHECK_EQ(om::map::zoomHalfStep(29, -1), 28);
  // From a half step, plain + goes to the NEXT whole level UP (14.5 -> 15) and plain - to the one below (-> 14).
  CHECK_EQ(om::map::zoomPlainStep(29, +1), 30);
  CHECK_EQ(om::map::zoomPlainStep(29, -1), 28);
  // From a whole level, plain +/- moves a full level.
  CHECK_EQ(om::map::zoomPlainStep(28, +1), 30);
  CHECK_EQ(om::map::zoomPlainStep(28, -1), 26);
  // Both ends: no z8.5 and no z17.5.
  CHECK_EQ(om::map::zoomHalfStep(18, -1), 18);
  CHECK_EQ(om::map::zoomHalfStep(19, -1), 18);
  CHECK_EQ(om::map::zoomHalfStep(34, +1), 34);   // 17.5 does NOT exist
  CHECK_EQ(om::map::zoomHalfStep(33, +1), 34);
  CHECK_EQ(om::map::zoomPlainStep(18, -1), 18);
  CHECK_EQ(om::map::zoomPlainStep(34, +1), 34);
  CHECK_EQ(om::map::zoomPlainStep(19, -1), 18);

  // The source level and the saved-whole-level rule.
  CHECK_EQ(om::map::zoomSourceZ(28), 14);
  CHECK_EQ(om::map::zoomSourceZ(29), 15);
  CHECK_EQ(om::map::zoomSourceZ(34), 17);
  CHECK_EQ(om::map::zoomWholeFloor(29), 14);   // Last position saves 14.5 as z14
  CHECK_EQ(om::map::zoomWholeFloor(30), 15);

  // The chip text is drawn from the text width, so it must fit its 8-byte buffer and say ".5".
  char ztext[8];
  CHECK(strcmp(om::map::zoomText(29, ztext, sizeof(ztext)), "z14.5") == 0);
  CHECK(strcmp(om::map::zoomText(28, ztext, sizeof(ztext)), "z14") == 0);
  CHECK_EQ(strlen("z16.5") + 1 <= sizeof(ztext), 1);
}

void testProjection() {
  printf("test  one projection: z14.5 == z15 * 1/sqrt2, the centre survives, pan is screen pixels\n");
  const double lat = 46.0514, lon = 14.5060;
  const int32_t lat_e6 = 46051400, lon_e6 = 14506000;
  // A node 500 source px right/down of the view's top-left, at z15's source level.
  const int64_t node_px = om::map::worldPxXForLon(lon, 15);
  const int64_t node_py = om::map::worldPxYForLat(lat, 15);
  const int64_t wx = node_px - 500, wy = node_py - 500;

  const int64_t whole_x = om::map::zoomWorldToScreen(30, node_px - wx);
  const int64_t half_x  = om::map::zoomWorldToScreen(29, node_px - wx);
  CHECK_EQ(whole_x, 500);
  // 500 * 0.70710678 = 353.553; the integer projection floors to 353. Within 1 px of the round value.
  CHECK_NEAR(half_x, (int64_t)llround(500.0 * 0.70710678), 1);

  int hx = 0, hy = 0;
  CHECK(om::map::projectForView(29, wx, wy, 800, 430, lat_e6, lon_e6, &hx, &hy));
  CHECK_NEAR(hx, half_x, 0);
  CHECK_NEAR(hy, half_x, 0);   // same 500 px offset on both axes

  // Centre survival: a whole z15 view centred on the coordinate, then a half-step zoom to z14.5.
  int64_t cx = node_px - 400, cy = node_py - 215;
  const int64_t c0x = cx, c0y = cy;
  CHECK_EQ(om::map::zoomToZoom(30, 29, &cx, &cy, 800, 430), 29);
  int px = 0, py = 0;
  CHECK(om::map::projectForView(29, cx, cy, 800, 430, lat_e6, lon_e6, &px, &py));
  CHECK_NEAR(px, 400, 1);
  CHECK_NEAR(py, 215, 1);
  // And back to z15 must land on the same top-left within a pixel.
  CHECK_EQ(om::map::zoomToZoom(29, 30, &cx, &cy, 800, 430), 30);
  CHECK_NEAR(cx, c0x, 1);
  CHECK_NEAR(cy, c0y, 1);

  // Panning: the key handler still produces 8 / 64 / 256 SCREEN px, so the source-world delta is larger at a half
  // step but the projection back is the same number of screen pixels.
  for (int d : {8, 64, 256}) {
    int64_t wx2 = 1000000, wy2 = 1000000;
    om::map::panByZoom(29, &wx2, &wy2, d, -d, 800, 430);
    CHECK_EQ(om::map::zoomWorldToScreen(29, wx2 - 1000000), d);
    CHECK_EQ(om::map::zoomWorldToScreen(29, wy2 - 1000000), -d);
  }
  // A negative half-step pan uses ceil(-x), so -8 is still -8 screen pixels (not -7 or -9).
  CHECK_EQ(om::map::zoomWorldToScreen(29, om::map::zoomScreenToWorld(29, -8)), -8);

  // The panel's width re-anchor: whole still 100 source px, half is 142 (100 * sqrt2).
  int64_t rw = 1000;
  om::map::reanchorViewForZoomWidth(30, &rw, 800, 600);
  CHECK_EQ(rw, 1100);
  rw = 1000;
  om::map::reanchorViewForZoomWidth(29, &rw, 800, 600);
  CHECK_EQ(rw, 1142);
}

void testHalfViewTiles() {
  printf("test  the half-step source tile range: 6 x 4 = 24 worst case, first/last tile\n");
  // 800 x 430 screen at 1/sqrt2 covers 1132 x 609 source pixels. Starting 255 px into a tile needs 6 x 4.
  const om::map::ViewTiles worst = om::map::viewTilesForZoom(29, 255, 255, 800, 430);
  CHECK_EQ(worst.x0, 0);
  CHECK_EQ(worst.y0, 0);
  CHECK_EQ(worst.shift_x, 255);
  CHECK_EQ(worst.shift_y, 255);
  CHECK_EQ(worst.cols, 6);
  CHECK_EQ(worst.rows, 4);
  CHECK_EQ(worst.count, 24);
  CHECK_EQ(worst.x0 + worst.cols - 1, 5);   // first tile column 0, last 5
  CHECK_EQ(worst.y0 + worst.rows - 1, 3);   // first tile row 0, last 3

  // On a tile boundary the same half-step view needs only 5 x 3 (1132/256 -> 5, 609/256 -> 3).
  const om::map::ViewTiles aligned = om::map::viewTilesForZoom(29, 0, 0, 800, 430);
  CHECK_EQ(aligned.cols, 5);
  CHECK_EQ(aligned.rows, 3);
  CHECK_EQ(aligned.count, 15);
  CHECK_EQ(om::map::zoomSourceZ(29), 15);

  // A whole-level view is unchanged: 800x480 at z16 is still 4 x 2 on a tile boundary.
  const om::map::ViewTiles whole = om::map::viewTilesForZoom(32, 0, 0, 800, 480);
  CHECK_EQ(whole.cols, 4);
  CHECK_EQ(whole.rows, 2);
  CHECK_EQ(whole.count, 8);

  // The cache has to hold the worst case, or every half-step redraw evicts a visible tile.
  CHECK(om::map::kCacheSlots >= worst.count);
  // And the decode queue must be able to name every one.
  CHECK(om::map::kMaxRequests >= worst.count);
}

}  // namespace

int main() {
  testStepRules();
  testProjection();
  testHalfViewTiles();
  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
