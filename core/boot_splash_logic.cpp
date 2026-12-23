// SPDX-License-Identifier: MIT
// S551-D: the boot splash's pure half (see core/boot_splash_logic.h).
#include "boot_splash_logic.h"

namespace om {
namespace boot {
namespace {

// A 64-step sine, 0 at 0, +255 at quarter, -255 at three quarters. No float and no allocation.
constexpr int16_t kSin64[64] = {
    0,    25,   50,   74,   98,   120,  142,  162,  180,  197,  212,  225,  236,  244,  250,  254,
    255,  254,  250,  244,  236,  225,  212,  197,  180,  162,  142,  120,  98,   74,   50,   25,
    0,    -25,  -50,  -74,  -98,  -120, -142, -162, -180, -197, -212, -225, -236, -244, -250, -254,
    -255, -254, -250, -244, -236, -225, -212, -197, -180, -162, -142, -120, -98,  -74,  -50,  -25,
};

inline uint32_t nextRand(uint32_t& s) {
  // xorshift32: cheap, deterministic, and never zero for a non-zero seed.
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}

bool starNear(const Starfield& f, int count, int16_t x, int16_t y, int16_t minDist) {
  for (int i = 0; i < count; ++i) {
    const int16_t dx = (int16_t)(f.stars[i].x - x);
    const int16_t dy = (int16_t)(f.stars[i].y - y);
    if ((int32_t)dx * dx + (int32_t)dy * dy < (int32_t)minDist * minDist) return true;
  }
  return false;
}

uint32_t isqrt32(uint32_t v) {
  uint32_t r = 0;
  uint32_t bit = 1u << 30;
  while (bit > v) bit >>= 2;
  while (bit != 0) {
    if (v >= r + bit) {
      v -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  return r;
}

uint32_t shotGapMs(uint32_t& rng) {
  return kShotGapMinMs + nextRand(rng) % (kShotGapMaxMs - kShotGapMinMs + 1);
}

bool pickShotPair(uint32_t& rng, uint8_t& from, uint8_t& to) {
  for (int attempt = 0; attempt < 64; ++attempt) {
    const int a = (int)(nextRand(rng) % (uint32_t)kNodeCount);
    const int b = (int)(nextRand(rng) % (uint32_t)kNodeCount);
    if (shotPairOk(a, b)) {
      from = (uint8_t)a;
      to = (uint8_t)b;
      return true;
    }
  }
  for (int a = 0; a < kNodeCount; ++a) {
    for (int b = 0; b < kNodeCount; ++b) {
      if (shotPairOk(a, b)) {
        from = (uint8_t)a;
        to = (uint8_t)b;
        return true;
      }
    }
  }
  return false;
}

void spawnShot(State& s, uint32_t now, int slot) {
  Shot& t = s.shots[slot];
  t = Shot{};
  uint8_t from = 0;
  uint8_t to = 0;
  if (!pickShotPair(s.rng, from, to)) return;
  t.active = true;
  t.from = from;
  t.to = to;
  t.startMs = now;
  const uint32_t dist = nodeDistance(kNodes[from], kNodes[to]);
  t.durMs = dist * 1000u / kShotSpeedPxS;
  if (t.durMs == 0) t.durMs = 1;
  ++s.inFlight;
}

uint32_t shotEndMs(const Shot& t) { return t.startMs + t.durMs; }

void startRing(State& s, uint8_t node, uint32_t atMs) {
  int slot = -1;
  for (int i = 0; i < kMaxRings; ++i) {
    if (!s.rings[i].active) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    slot = 0;
    for (int i = 1; i < kMaxRings; ++i) {
      if ((int32_t)(s.rings[i].startMs - s.rings[slot].startMs) < 0) slot = i;
    }
  }
  Ring& r = s.rings[slot];
  r.active = true;
  r.node = node;
  r.startMs = atMs;
}

}  // namespace

// --------------------------------------------------------------------------------------------- stars
void buildStarfield(Starfield& f, uint32_t seed) {
  uint32_t rng = seed == 0 ? kSkySeedFallback : seed;
  for (int i = 0; i < kStarCount; ++i) f.stars[i] = Star{};

  int i = 0;
  for (; i < kNodeCount; ++i) {
    Star& st = f.stars[i];
    st.x = kNodes[i].x;
    st.y = kNodes[i].y;
    st.bright = 2;
    st.node = (uint8_t)i;
    st.periodMs = (uint16_t)(1500 + nextRand(rng) % 2501u);
    st.phaseMs = (uint16_t)(nextRand(rng) % st.periodMs);
  }
  for (; i < kNodeCount + kBrightStarCount; ++i) {
    Star& st = f.stars[i];
    for (int attempt = 0; attempt < 8; ++attempt) {
      st.x = (int16_t)(nextRand(rng) % (uint32_t)(kScreenW - 1));
      st.y = (int16_t)(nextRand(rng) % (uint32_t)(kScreenH - 1));
      if (!starNear(f, i, st.x, st.y, kBrightMinDist)) break;
    }
    st.bright = 2;
    st.node = 0xFF;
    st.periodMs = (uint16_t)(1500 + nextRand(rng) % 2501u);
    st.phaseMs = (uint16_t)(nextRand(rng) % st.periodMs);
  }
  for (; i < kStarCount; ++i) {
    Star& st = f.stars[i];
    for (int attempt = 0; attempt < 8; ++attempt) {
      st.x = (int16_t)(nextRand(rng) % (uint32_t)kScreenW);
      st.y = (int16_t)(nextRand(rng) % (uint32_t)kScreenH);
      if (!starNear(f, i, st.x, st.y, kSmallMinDist)) break;
    }
    st.bright = 1;
    st.node = 0xFF;
    st.periodMs = (uint16_t)(1500 + nextRand(rng) % 2501u);
    st.phaseMs = (uint16_t)(nextRand(rng) % st.periodMs);
  }
}

uint8_t starBrightness(const Star& st, uint32_t nowMs) {
  const uint32_t period = st.periodMs == 0 ? 1u : st.periodMs;
  const uint32_t t = (uint32_t)(nowMs + st.phaseMs) % period;
  const uint32_t idx = (t * 64u) / period;
  const int32_t s = kSin64[idx & 63u];
  return (uint8_t)(64u + (uint32_t)((s + 255) * 191 / 510));
}

// --------------------------------------------------------------------------------------------- shots
uint32_t nodeDistance(const Node& a, const Node& b) {
  const int32_t dx = (int32_t)b.x - a.x;
  const int32_t dy = (int32_t)b.y - a.y;
  return isqrt32((uint32_t)(dx * dx + dy * dy));
}

bool shotPairOk(int a, int b) {
  if (a < 0 || b < 0 || a >= kNodeCount || b >= kNodeCount || a == b) return false;
  return !segmentHitsRect(kNodes[a], kNodes[b], kTrailGuard);
}

void reset(State& s, uint32_t seed, uint32_t nowMs) {
  s = State{};
  s.rng = seed == 0 ? kSkySeedFallback : seed;
  s.startMs = nowMs;
  buildStarfield(s.sky, kStarfieldSeed);   // fixed seed: the star layout is the same every boot
  spawnShot(s, nowMs, 0);
  s.nextSpawnMs = nowMs + shotGapMs(s.rng);
}

void advance(State& s, uint32_t now) {
  for (int i = 0; i < kMaxShots; ++i) {
    Shot& t = s.shots[i];
    if (!t.active) continue;
    if ((int32_t)(now - shotEndMs(t)) < 0) continue;
    const uint32_t land = shotEndMs(t);
    t.active = false;
    if (s.inFlight > 0) --s.inFlight;
    s.lastArrivalMs = land;
    ++s.arrivals;
    startRing(s, t.to, land);
    s.nextSpawnMs = land + shotGapMs(s.rng);
  }
  if (s.inFlight < kMaxShots && (int32_t)(now - s.nextSpawnMs) >= 0) {
    int slot = -1;
    for (int i = 0; i < kMaxShots; ++i) {
      if (!s.shots[i].active) {
        slot = i;
        break;
      }
    }
    if (slot >= 0) {
      spawnShot(s, now, slot);
      s.nextSpawnMs = now + shotGapMs(s.rng);
    }
  }
}

Node shotPoint(const Shot& t, uint32_t atMs) {
  const Node& a = kNodes[t.from];
  const Node& b = kNodes[t.to];
  if (t.durMs == 0) return a;
  if ((int32_t)(atMs - t.startMs) < 0) return a;
  uint32_t elapsed = (uint32_t)(atMs - t.startMs);
  if (elapsed > t.durMs) elapsed = t.durMs;
  Node p;
  p.x = (int16_t)((int32_t)a.x + ((int32_t)b.x - a.x) * (int32_t)elapsed / (int32_t)t.durMs);
  p.y = (int16_t)((int32_t)a.y + ((int32_t)b.y - a.y) * (int32_t)elapsed / (int32_t)t.durMs);
  return p;
}

// --------------------------------------------------------------------------------------------- rings
bool ringActive(const Ring& r, uint32_t now) {
  return r.active && (uint32_t)(now - r.startMs) < kRingMs;
}

int16_t ringRadius(const Ring& r, uint32_t now) {
  uint32_t t = (int32_t)(now - r.startMs) < 0 ? 0 : (uint32_t)(now - r.startMs);
  if (t > kRingMs) t = kRingMs;
  return (int16_t)(kRingStartR + (int32_t)(kRingEndR - kRingStartR) * (int32_t)t /
                                      (int32_t)kRingMs);
}

uint8_t ringOpacity(const Ring& r, uint32_t now) {
  uint32_t t = (int32_t)(now - r.startMs) < 0 ? 0 : (uint32_t)(now - r.startMs);
  if (t >= kRingMs) return 0;
  return (uint8_t)(255u - 255u * t / kRingMs);
}

// --------------------------------------------------------------------------------------------- trail
uint8_t trailAlpha(int i) {
  static constexpr uint8_t kAlpha[kTrailSegs] = {24, 48, 74, 102, 134, 170, 210, 248};
  return kAlpha[i < 0 ? 0 : (i >= kTrailSegs ? kTrailSegs - 1 : i)];
}

uint16_t trailWidthQ8(int i) {
  static constexpr uint16_t kWidth[kTrailSegs] = {128, 224, 320, 416, 512, 608, 704, 800};
  return kWidth[i < 0 ? 0 : (i >= kTrailSegs ? kTrailSegs - 1 : i)];
}

uint8_t trailExtraLines(int i) {
  const int idx = i < 0 ? 0 : (i >= kTrailSegs ? kTrailSegs - 1 : i);
  return (uint8_t)(idx / 3);
}

// --------------------------------------------------------------------------------------------- timing
uint32_t holdAfterBootMs(uint32_t nowMs, uint32_t bootDoneMs) {
  const uint32_t held = (uint32_t)(nowMs - bootDoneMs);
  return held > kHardCapAfterBootMs ? kHardCapAfterBootMs : held;
}

bool splashMayEnd(uint32_t nowMs, uint32_t bootDoneMs, bool keyPressed) {
  if (keyPressed) return true;
  const uint32_t held = (uint32_t)(nowMs - bootDoneMs);
  return held >= kHoldAfterBootMs || held >= kHardCapAfterBootMs;
}

bool frameDue(uint32_t nowMs, uint32_t& lastMs) {
  if (lastMs == 0 && nowMs == 0) {
    lastMs = nowMs;
    return true;
  }
  if ((uint32_t)(nowMs - lastMs) < kFrameMs) return false;
  lastMs = nowMs;
  return true;
}

// S555-A: fixed-step position clock. The wall clock is recorded ONLY for the gap diagnostic; a late or
// stalled frame still advances the picture by exactly one kFrameMs step, so stars and shots never jump.
void frameClockBegin(FrameClock& c, uint32_t wallStartMs) {
  c = FrameClock{};
  c.positionMs = wallStartMs;
  c.lastWallMs = wallStartMs;
  c.frames = 1;   // the first frame is drawn at wallStartMs
}

uint32_t frameClockPositionMs(const FrameClock& c) { return c.positionMs; }

uint32_t frameClockNext(FrameClock& c, uint32_t wallNowMs) {
  c.wallGapMs = (uint32_t)(wallNowMs - c.lastWallMs);
  c.lastWallMs = wallNowMs;
  c.positionMs += kFrameMs;   // fixed step: wallNowMs is never used for motion
  ++c.frames;
  return c.positionMs;
}

void frameStatsReset(FrameStats& s) { s = FrameStats{}; }

void frameStatsAdd(FrameStats& s, uint32_t frameUs, uint32_t gapUs) {
  ++s.frames;
  s.frameUsSum += frameUs;
  if (frameUs > s.frameUsMax) s.frameUsMax = frameUs;
  if (gapUs > s.gapUsMax) s.gapUsMax = gapUs;
}

uint32_t frameStatsAvgUs(const FrameStats& s) {
  return s.frames == 0 ? 0u : (uint32_t)(s.frameUsSum / s.frames);
}

}  // namespace boot
}  // namespace om
