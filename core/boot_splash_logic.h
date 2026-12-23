// SPDX-License-Identifier: MIT
// S551-D: the boot splash's pure half. The picture is the L2's DEEP SPACE MESH, scaled to 800x480.
//
// A fixed night sky (#0a1020) with a deterministic starfield (9 node stars + 16 other bright stars + 100
// one-pixel stars). Every star twinkles on its own slow sine (period 1.5-4 s, brightness 25-100 %). A
// shooting star crosses from one node to ANOTHER: a bright white-cyan head with a ~190 px tail, ~300 px/s,
// at most two in the air. When it lands, that node gives a warm-amber ring pulse (6 -> 28 px, 600 ms).
//
// Everything a host test can prove lives here, without Arduino, LovyanGFX or IDF:
//   * the node table (9 nodes, none under the text plate) and the starfield builder (same seed -> same sky),
//   * twinkle brightness (a sine, always inside [25 %, 100 %]),
//   * the deterministic shooting-star scheduler (max 2 in the air, node to node, a new one 250-600 ms after
//     a landing) and the 8-step fading trail,
//   * the arrival ring (radius/opacity monotonic, 600 ms),
//   * the 33 ms frame limiter and the post-boot hold caps (min 1500 ms, hold 2000 ms, hard cap 2500 ms),
//   * S555-A: the fixed-step frame-position clock (a wall stall never moves the picture ahead) and the
//     per-frame timing stats logged once at the splash's end.
//
// The drawing half is main/boot_splash.cpp.
#pragma once

#include <stdint.h>

namespace om {
namespace boot {

// --------------------------------------------------------------------------------------------- timing
constexpr uint32_t kFrameMs = 33;              // one splash frame at ~30 fps
// The hold after boot owns its own clock, measured from the moment boot finishes (core.start returned).
// It shows at least kMinAfterBootMs (1500 ms) and is capped by kHardCapAfterBootMs (2500 ms), so the
// splash can never add more than 2500 ms to boot. The chosen hold is 2000 ms, like the L2's.
constexpr uint32_t kMinAfterBootMs = 1500;
constexpr uint32_t kHoldAfterBootMs = 2000;
constexpr uint32_t kHardCapAfterBootMs = 2500;
static_assert(kHoldAfterBootMs >= kMinAfterBootMs, "the hold must show at least the minimum animation");
static_assert(kHoldAfterBootMs <= kHardCapAfterBootMs, "the hold must stay under the hard cap");
static_assert(kHardCapAfterBootMs <= 2500, "the splash may never add more than 2500 ms to boot");

// --------------------------------------------------------------------------------------------- layout
constexpr int16_t kScreenW = 800;
constexpr int16_t kScreenH = 480;

// Conservative advance widths of the EXISTING faces (main/fonts/*.bin): sans_title22 max 24,
// sans_body13 max 14, sans_meta12 max 13. The plate is sized from the widest glyph, so a font or string
// change cannot silently move a node under the real plate later.
constexpr int16_t kTitleChars = 7;            // "OM Lite"
constexpr int16_t kSubChars = 11;             // "DON'T PANIC"
constexpr int16_t kVersionChars = 6;          // "v" + up to 5 version digits
constexpr int16_t kTitleMaxAdvance = 24;
constexpr int16_t kSubMaxAdvance = 14;
constexpr int16_t kVersionMaxAdvance = 13;
constexpr int16_t kTitleLineH = 27;           // sans_title22: ascent 21 + descent 6
constexpr int16_t kSubLineH = 17;             // sans_body13: ascent 13 + descent 4
constexpr int16_t kVersionLineH = 15;         // sans_meta12: ascent 12 + descent 3
constexpr int16_t kPlatePadX = 40;
constexpr int16_t kPlatePadY = 18;
constexpr int16_t kTitleGap = 8;
constexpr int16_t kSubGap = 8;
constexpr int16_t kPlateCenterY = 232;
constexpr int16_t kStatusBaseline = kScreenH - 26;

constexpr int16_t conservativeWidth(int16_t chars, int16_t advance) {
  return (int16_t)(chars * advance);
}

constexpr int16_t max3(int16_t a, int16_t b, int16_t c) {
  const int16_t m = a > b ? a : b;
  return m > c ? m : c;
}

constexpr int16_t kPlateW =
    (int16_t)(max3(conservativeWidth(kTitleChars, kTitleMaxAdvance),
                   conservativeWidth(kSubChars, kSubMaxAdvance),
                   conservativeWidth(kVersionChars, kVersionMaxAdvance)) +
              2 * kPlatePadX);
constexpr int16_t kPlateH =
    (int16_t)(kTitleLineH + kTitleGap + kSubLineH + kSubGap + kVersionLineH + 2 * kPlatePadY);

struct Rect {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
};

constexpr Rect kPlateRect{(int16_t)((kScreenW - kPlateW) / 2), (int16_t)(kPlateCenterY - kPlateH / 2),
                          kPlateW, kPlateH};
constexpr int16_t kTrailMargin = 16;
constexpr Rect kTrailGuard{(int16_t)(kPlateRect.x - kTrailMargin),
                           (int16_t)(kPlateRect.y - kTrailMargin),
                           (int16_t)(kPlateRect.w + 2 * kTrailMargin),
                           (int16_t)(kPlateRect.h + 2 * kTrailMargin)};

constexpr int16_t kTitleTop = (int16_t)(kPlateRect.y + kPlatePadY);
constexpr int16_t kSubTop = (int16_t)(kTitleTop + kTitleLineH + kTitleGap);
constexpr int16_t kVersionTop = (int16_t)(kSubTop + kSubLineH + kSubGap);

static_assert(kPlateRect.x >= 0 && kPlateRect.y >= 0, "the text plate must be on screen");
static_assert((int16_t)(kPlateRect.y + kPlateRect.h) < kStatusBaseline,
              "the plate must sit above the status line");

// --------------------------------------------------------------------------------------------- geometry
struct Node {
  int16_t x;
  int16_t y;
};

inline bool pointInRect(int16_t x, int16_t y, const Rect& r) {
  return x >= r.x && x < (int16_t)(r.x + r.w) && y >= r.y && y < (int16_t)(r.y + r.h);
}

inline int32_t orient(const Node& a, const Node& b, const Node& c) {
  return (int32_t)(b.x - a.x) * (int32_t)(c.y - a.y) -
         (int32_t)(b.y - a.y) * (int32_t)(c.x - a.x);
}

inline bool segmentsCross(const Node& a, const Node& b, const Node& c, const Node& d) {
  const int32_t d1 = orient(a, b, c);
  const int32_t d2 = orient(a, b, d);
  const int32_t d3 = orient(c, d, a);
  const int32_t d4 = orient(c, d, b);
  return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) &&
         ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}

inline bool segmentHitsRect(const Node& a, const Node& b, const Rect& r) {
  if (pointInRect(a.x, a.y, r) || pointInRect(b.x, b.y, r)) return true;
  const Node tl{r.x, r.y};
  const Node tr{(int16_t)(r.x + r.w), r.y};
  const Node bl{r.x, (int16_t)(r.y + r.h)};
  const Node br{(int16_t)(r.x + r.w), (int16_t)(r.y + r.h)};
  return segmentsCross(a, b, tl, tr) || segmentsCross(a, b, tr, br) ||
         segmentsCross(a, b, br, bl) || segmentsCross(a, b, bl, tl);
}

// 9 nodes, hand-placed: the L2's table scaled by 2.5 x / 2.0 y, clear of kPlateRect and kTrailGuard.
inline constexpr Node kNodes[] = {
    {65, 68},  {230, 44}, {420, 60}, {595, 52}, {745, 88},
    {60, 240}, {740, 240}, {145, 392}, {655, 400},
};
inline constexpr int kNodeCount = (int)(sizeof(kNodes) / sizeof(kNodes[0]));

// --------------------------------------------------------------------------------------------- stars
constexpr int kSmallStarCount = 100;    // 1 px dots
constexpr int kBrightStarCount = 16;    // 2x2 stars (plus the 9 nodes)
constexpr int kStarCount = kNodeCount + kBrightStarCount + kSmallStarCount;
constexpr uint32_t kStarfieldSeed = 0x541B7E11u;   // FIXED: the same sky every boot
constexpr uint32_t kSkySeedFallback = 0x9E3779B9u;
constexpr int16_t kBrightMinDist = 22;
constexpr int16_t kSmallMinDist = 12;

struct Star {
  int16_t x = 0;
  int16_t y = 0;
  uint8_t bright = 1;        // 1 = 1 px dot, 2 = 2x2
  uint8_t node = 0xFF;       // node index 0..8, or 0xFF
  uint16_t periodMs = 1500;  // twinkle period, 1500..4000
  uint16_t phaseMs = 0;      // own phase, < periodMs
};

struct Starfield {
  Star stars[kStarCount];
};

// --------------------------------------------------------------------------------------------- shots
constexpr int kMaxShots = 2;                 // at most two in the air
constexpr uint32_t kShotSpeedPxS = 300;      // ~300 px/s on the 800 px panel
constexpr uint32_t kShotGapMinMs = 250;      // a new one 250-600 ms after a landing
constexpr uint32_t kShotGapMaxMs = 600;
constexpr int16_t kTrailLenPx = 190;         // ~190 px long
constexpr int kTrailSegs = 8;                // drawn as 8 fading segments
constexpr int16_t kHeadCoreR = 4;            // white-cyan head
constexpr int16_t kHeadGlowR = 7;

constexpr int kMaxRings = 4;
constexpr uint32_t kRingMs = 600;            // ring life
constexpr int16_t kRingStartR = 6;
constexpr int16_t kRingEndR = 28;

struct Shot {
  bool active = false;
  uint8_t from = 0;
  uint8_t to = 0;
  uint32_t startMs = 0;
  uint32_t durMs = 0;
};

struct Ring {
  bool active = false;
  uint8_t node = 0;
  uint32_t startMs = 0;
};

struct State {
  uint32_t rng = 0;
  uint32_t startMs = 0;               // when the first frame was drawn
  uint32_t lastArrivalMs = 0;
  uint32_t arrivals = 0;
  uint32_t frames = 0;
  uint32_t nextSpawnMs = 0;
  uint8_t inFlight = 0;
  Starfield sky;
  Shot shots[kMaxShots];
  Ring rings[kMaxRings];
};

// --------------------------------------------------------------------------------------------- API
void buildStarfield(Starfield& f, uint32_t seed);   // same seed -> the same stars
uint8_t starBrightness(const Star& st, uint32_t nowMs);

uint32_t nodeDistance(const Node& a, const Node& b);
bool shotPairOk(int a, int b);
void reset(State& s, uint32_t seed, uint32_t nowMs);
void advance(State& s, uint32_t nowMs);
Node shotPoint(const Shot& t, uint32_t atMs);

bool ringActive(const Ring& r, uint32_t now);
int16_t ringRadius(const Ring& r, uint32_t now);
uint8_t ringOpacity(const Ring& r, uint32_t now);

uint8_t trailAlpha(int i);
uint16_t trailWidthQ8(int i);
uint8_t trailExtraLines(int i);

// The post-boot hold: 0 at bootDoneMs, clamped to kHardCapAfterBootMs.
uint32_t holdAfterBootMs(uint32_t nowMs, uint32_t bootDoneMs);
// True when a key ended the splash, or the hold has reached kHoldAfterBootMs (or the hard cap).
bool splashMayEnd(uint32_t nowMs, uint32_t bootDoneMs, bool keyPressed);

// The one frame-rate limiter. `lastMs` is updated only when a frame is due.
bool frameDue(uint32_t nowMs, uint32_t& lastMs);

// --------------------------------------------------------------------------------------------- motion clock
// S555-A: the clock every star, trail and ring position is evaluated at. One rendered frame advances it by
// exactly kFrameMs; wall time (`wallNowMs`) is kept only for the gap diagnostic and NEVER moves positionMs.
// That is the whole point: if boot work (SD, audio render, JPEG, radio) stalls a frame by 300 ms, the next
// frame continues one 33 ms step later instead of jumping the stars and shooting stars 300 ms ahead.
struct FrameClock {
  uint32_t positionMs = 0;   // time handed to starBrightness / shotPoint / advance / ring helpers
  uint32_t lastWallMs = 0;   // wall clock of the last rendered frame (diagnostics only)
  uint32_t wallGapMs = 0;    // wall gap since that frame (diagnostics only)
  uint32_t frames = 0;       // rendered frames, including the first
};

void frameClockBegin(FrameClock& c, uint32_t wallStartMs);
uint32_t frameClockPositionMs(const FrameClock& c);
uint32_t frameClockNext(FrameClock& c, uint32_t wallNowMs);

// Per-frame timing summary, accumulated by the drawing half and logged once at finish.
struct FrameStats {
  uint32_t frames = 0;
  uint64_t frameUsSum = 0;
  uint32_t frameUsMax = 0;
  uint32_t gapUsMax = 0;
};

void frameStatsReset(FrameStats& s);
void frameStatsAdd(FrameStats& s, uint32_t frameUs, uint32_t gapUs);
uint32_t frameStatsAvgUs(const FrameStats& s);

// Cheap RGB565 blend: `a` is the coverage of `fg` over `bg`, 0..255.
inline uint16_t blend565(uint16_t bg, uint16_t fg, uint8_t a) {
  const uint32_t br = (bg >> 11) & 0x1F, bgc = (bg >> 5) & 0x3F, bb = bg & 0x1F;
  const uint32_t fr = (fg >> 11) & 0x1F, fgc = (fg >> 5) & 0x3F, fb = fg & 0x1F;
  const uint32_t r = (br * (255u - a) + fr * a + 127u) / 255u;
  const uint32_t g = (bgc * (255u - a) + fgc * a + 127u) / 255u;
  const uint32_t b = (bb * (255u - a) + fb * a + 127u) / 255u;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

}  // namespace boot
}  // namespace om
