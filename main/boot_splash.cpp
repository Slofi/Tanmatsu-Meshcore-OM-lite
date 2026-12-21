// SPDX-License-Identifier: MIT
// S551-D: the boot splash's pixels. The picture is the L2's DEEP SPACE MESH scaled to 800x480:
//   * deep night-blue sky (#0a1020) with a fixed 125-star field (9 node stars + 16 bright 2x2 stars +
//     100 one-pixel stars), each twinkling on its own slow sine (25-100 % white),
//   * the nine node stars with a soft cyan halo; no links are drawn,
//   * up to two shooting stars: a white-cyan head with a ~190 px tail of 8 fading segments (~300 px/s)
//     from one node to another; a landing gives the node a warm-amber ring pulse (6 -> 28 px, 600 ms),
//   * a darker navy rounded title plate in the middle with "OM Lite" (mint), "DON'T PANIC" (gold) and a
//     dim version line, plus the current boot step in the existing Hint face near the bottom.
// Stars under the plate are redrawn dimmed over the plate, like the L2; nodes are never under it.
#include "boot_splash.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

extern "C" {
#include "bsp/input.h"
}

#include "boot_splash_logic.h"
#include "audio_out.h"    // S551-G: the Tanmatsu-only welcome, queued when the splash finishes
#include "chrome.h"
#include "font.h"
#include "launcher_page.h"
#include "settings.h"
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"

using namespace om::ui;

namespace om {
namespace bootsplash {
namespace {

const char* TAG = "tm/splash";

// The L2 splash palette (hex values so the preview tool can parse them too).
constexpr uint16_t kSplashSky = rgb565(0x0a1020);
constexpr uint16_t kSplashPlate = rgb565(0x070c18);
constexpr uint16_t kSplashStar = rgb565(0xffffff);
constexpr uint16_t kSplashTrail = rgb565(0x22d3ee);
constexpr uint16_t kSplashRing = rgb565(0xf59e0b);
constexpr uint16_t kSplashMint = rgb565(0x6ee7b7);

constexpr uint8_t kPlateStarDim = 90;   // 35 % of 255: stars read as dimmed under the plate

boot::State s_state;
Screen* s_screen = nullptr;
QueueHandle_t s_input_queue = nullptr;
bool s_live = false;
bool s_finished = false;
bool s_key = false;
bool s_status_dirty = false;
uint32_t s_lastFrameMs = 0;
uint32_t s_worstUs = 0;
char s_status[64] = {0};
// ACTION events (e.g. the power button) are kept and put back at finish; every key event is swallowed.
constexpr int kDeferMax = 8;
bsp_input_event_t s_deferred[kDeferMax];
int s_deferred_n = 0;

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

void setStatus(const char* status) {
    if (status == nullptr) return;
    if (strncmp(s_status, status, sizeof(s_status) - 1) == 0) return;
    snprintf(s_status, sizeof(s_status), "%s", status);
    s_status_dirty = true;
}

// Drain queued key events during the splash; they are swallowed, never sent to the first page. ACTION
// events (the power button, etc.) are deferred and re-queued at finish so the app still sees them.
void pollKeys() {
    if (s_input_queue == nullptr) return;
    bsp_input_event_t ev;
    for (int guard = 0; guard < 64; ++guard) {
        if (xQueueReceive(s_input_queue, &ev, 0) != pdTRUE) return;
        if (ev.type == INPUT_EVENT_TYPE_ACTION) {
            if (s_deferred_n < kDeferMax) s_deferred[s_deferred_n++] = ev;
            continue;
        }
        if (ev.type == INPUT_EVENT_TYPE_NAVIGATION || ev.type == INPUT_EVENT_TYPE_KEYBOARD ||
            ev.type == INPUT_EVENT_TYPE_SCANCODE) {
            s_key = true;
        }
    }
}

// Midpoint circle outline, 1 px: much cheaper than Screen::ring's 2x2 coverage sampling for the rings.
void circleOutline(Screen& s, int cx, int cy, int r, uint16_t c) {
    if (r <= 0) {
        s.px(cx, cy, c);
        return;
    }
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        s.px(cx + x, cy + y, c);
        s.px(cx + y, cy + x, c);
        s.px(cx - x, cy + y, c);
        s.px(cx - y, cy + x, c);
        s.px(cx + x, cy - y, c);
        s.px(cx + y, cy - x, c);
        s.px(cx - x, cy - y, c);
        s.px(cx - y, cy - x, c);
        ++y;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            --x;
            err += 2 * (y - x) + 1;
        }
    }
}

void drawStars(Screen& s, uint32_t now) {
    // Halos first, so a later node's halo never dims an earlier star.
    for (int i = 0; i < boot::kStarCount; ++i) {
        const boot::Star& st = s_state.sky.stars[i];
        if (st.node >= boot::kNodeCount) continue;
        s.disc(st.x, st.y, 8, boot::blend565(kSplashSky, kSplashTrail, 18));
        s.disc(st.x, st.y, 4, boot::blend565(kSplashSky, kSplashTrail, 44));
    }
    for (int i = 0; i < boot::kStarCount; ++i) {
        const boot::Star& st = s_state.sky.stars[i];
        const bool under = boot::pointInRect(st.x, st.y, boot::kPlateRect);
        const uint8_t b = boot::starBrightness(st, now);
        const uint8_t a = under ? (uint8_t)((uint16_t)b * kPlateStarDim / 255u) : b;
        const uint16_t bg = under ? kSplashPlate : kSplashSky;
        const uint16_t ink = boot::blend565(bg, kSplashStar, a);
        if (st.node < boot::kNodeCount) {
            s.fillRect(st.x - 1, st.y - 1, 3, 3, ink);
        } else if (st.bright >= 2) {
            s.fillRect(st.x - 1, st.y - 1, 2, 2, ink);
        } else {
            s.px(st.x, st.y, ink);
        }
    }
}

void drawShot(Screen& s, const boot::Shot& t, uint32_t now) {
    if (!t.active) return;
    if ((int32_t)(now - t.startMs) < 0) return;

    boot::Node p[boot::kTrailSegs + 1];
    for (int k = 0; k <= boot::kTrailSegs; ++k) {
        const uint32_t behind =
            (uint32_t)boot::kTrailLenPx * (uint32_t)(boot::kTrailSegs - k) / (uint32_t)boot::kTrailSegs;
        const uint32_t at = now - behind * 1000u / boot::kShotSpeedPxS;
        p[k] = boot::shotPoint(t, at);
    }
    for (int seg = 0; seg < boot::kTrailSegs; ++seg) {
        if (p[seg].x == p[seg + 1].x && p[seg].y == p[seg + 1].y) continue;
        const uint16_t col = boot::blend565(kSplashSky, kSplashTrail, boot::trailAlpha(seg));
        const int16_t dx = (int16_t)(p[seg + 1].x - p[seg].x);
        const int16_t dy = (int16_t)(p[seg + 1].y - p[seg].y);
        s.line(p[seg].x, p[seg].y, p[seg + 1].x, p[seg + 1].y, col);
        const int ex = (dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy) ? 0 : 1;
        const int ey = ex == 0 ? 1 : 0;
        const uint8_t extra = boot::trailExtraLines(seg);
        for (uint8_t e = 1; e <= extra; ++e) {
            s.line((int)(p[seg].x + ex * (int)e), (int)(p[seg].y + ey * (int)e),
                   (int)(p[seg + 1].x + ex * (int)e), (int)(p[seg + 1].y + ey * (int)e), col);
        }
    }
    const boot::Node head = boot::shotPoint(t, now);
    s.disc(head.x, head.y, boot::kHeadGlowR, kSplashTrail);
    s.disc(head.x, head.y, boot::kHeadCoreR, kSplashStar);
}

void drawRings(Screen& s, uint32_t now) {
    for (int i = 0; i < boot::kMaxRings; ++i) {
        const boot::Ring& r = s_state.rings[i];
        if (!boot::ringActive(r, now)) continue;
        const uint8_t a = boot::ringOpacity(r, now);
        const uint16_t ink = boot::blend565(kSplashSky, kSplashRing, a);
        const int16_t rad = boot::ringRadius(r, now);
        const boot::Node& n = boot::kNodes[r.node];
        circleOutline(s, n.x, n.y, rad, ink);
        if (rad > 8) circleOutline(s, n.x, n.y, (int)(rad - 2), ink);   // ~2 px ring
    }
}

void drawPlate(Screen& s) {
    const uint16_t edge = boot::blend565(kSplashPlate, kLine, 160);
    drawCardPlate(s, boot::kPlateRect.x, boot::kPlateRect.y, boot::kPlateRect.w, boot::kPlateRect.h, 18, 2,
                  edge, kSplashPlate);
}

void drawTextLines(Screen& s) {
    drawTextCentred(s, Face::Title, boot::kScreenW / 2,
                    textBaseline(s, Face::Title, boot::kTitleTop, boot::kTitleLineH), "OM Lite",
                    kSplashMint);
    drawTextCentred(s, Face::Body, boot::kScreenW / 2,
                    textBaseline(s, Face::Body, boot::kSubTop, boot::kSubLineH), "DON'T PANIC", kAcc);
    char ver[24];
    snprintf(ver, sizeof(ver), "v%s", tm::kAppVersion);
    drawTextCentred(s, Face::Meta, boot::kScreenW / 2,
                    textBaseline(s, Face::Meta, boot::kVersionTop, boot::kVersionLineH), ver, kDimmer);
    if (s_status[0] != '\0') {
        drawTextCentred(s, Face::Hint, boot::kScreenW / 2, boot::kStatusBaseline, s_status, kDim);
    }
}

void drawFrame(uint32_t now) {
    const int64_t t0 = esp_timer_get_time();
    Screen& s = *s_screen;
    s.clear(kSplashSky);
    drawPlate(s);
    drawStars(s, now);
    for (int i = 0; i < boot::kMaxShots; ++i) drawShot(s, s_state.shots[i], now);
    drawRings(s, now);
    drawTextLines(s);
    s.present();
    const int64_t us = esp_timer_get_time() - t0;
    if (us > (int64_t)s_worstUs) s_worstUs = (uint32_t)us;
    ++s_state.frames;
}

}  // namespace

void begin(Screen& screen, void* input_queue, const char* status) {
    s_screen = &screen;
    s_input_queue = (QueueHandle_t)input_queue;
    setStatus(status);
    const uint32_t now = nowMs();
    const uint32_t seed = (uint32_t)esp_timer_get_time() ^ (now * 2654435761u) ^ 0xA5C31E27u;
    boot::reset(s_state, seed, now);
    s_live = true;
    s_finished = false;
    s_key = false;
    s_deferred_n = 0;
    s_worstUs = 0;
    s_lastFrameMs = now;
    drawFrame(now);
    s_status_dirty = false;
}

void tick(const char* status, bool force) {
    if (!s_live || s_finished) return;
    setStatus(status);
    pollKeys();
    const uint32_t now = nowMs();
    boot::advance(s_state, now);
    if (!force && !s_status_dirty && !boot::frameDue(now, s_lastFrameMs)) return;
    s_lastFrameMs = now;
    drawFrame(now);
    s_status_dirty = false;
}

bool active() { return s_live && !s_finished; }

bool keyPressed() { return s_key; }

bool mayEnd(uint32_t now, uint32_t bootDoneMs) {
    return boot::splashMayEnd(now, bootDoneMs, s_key);
}

uint32_t startMs() { return s_state.startMs; }

void finish() {
    if (!s_live || s_finished) return;
    const uint32_t now = nowMs();
    const uint32_t shown = (uint32_t)(now - s_state.startMs);
    pollKeys();   // swallow key releases/repeats still queued from the splash
    for (int i = 0; i < s_deferred_n && s_input_queue != nullptr; ++i) {
        (void)xQueueSend(s_input_queue, &s_deferred[i], 0);   // hand ACTION events back to the app
    }
    s_deferred_n = 0;
    // Rule 9: numbers only, no names and no positions.
    ESP_LOGI(TAG, "[boot] splash %lu frames, worst %lu us, shown %lu ms", (unsigned long)s_state.frames,
             (unsigned long)s_worstUs, (unsigned long)shown);
    s_finished = true;
    s_live = false;
    // S551-G: the splash is over — the first real page (or the first-start preset picker) is about to be
    // drawn. Queue the Tanmatsu-only "Space Dawn" welcome here; playWelcome() is queue-only and checks
    // audioout::ready() itself, so a missing audio path logs one skip line and never delays the page.
    audioout::playWelcome();
}

}  // namespace bootsplash
}  // namespace om
