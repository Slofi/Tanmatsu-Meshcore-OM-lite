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
//
// S555-A: everything static is prepared BEFORE the first visible frame (the star draw table, the fixed
// text layout, and a pre-rendered sky + plate + node-halo background in PSRAM), and the animation then
// runs on its own task with a fixed-step position clock. Boot work (SD, audio render, JPEG checks, radio)
// stays on the main task and can no longer freeze or jump the animation.
#include "boot_splash.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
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

constexpr UBaseType_t kSplashTaskPriority = 2;
constexpr uint32_t kSplashTaskStack = 4096;

boot::State s_state;
boot::FrameClock s_clock;
boot::FrameStats s_stats;
Screen* s_screen = nullptr;
QueueHandle_t s_input_queue = nullptr;
TaskHandle_t s_task = nullptr;
SemaphoreHandle_t s_done_sem = nullptr;
volatile bool s_stop_requested = false;
bool s_own_task = false;
bool s_live = false;
bool s_finished = false;
bool s_key = false;

// Pre-rendered static background (sky + plate + node halos), PSRAM; null = draw those layers again.
uint16_t* s_bg = nullptr;
size_t s_bg_bytes = 0;
int64_t s_next_frame_us = 0;
int64_t s_last_frame_start_us = 0;
uint32_t s_last_fallback_ms = 0;

// Per-star draw metadata, built once in begin() (the twinkle still changes every frame).
struct StarDraw {
    int16_t x = 0;
    int16_t y = 0;
    uint8_t size = 1;   // 1 = px, 2 = 2x2, 3 = node 3x3
    uint16_t bg = kSplashSky;
};
StarDraw s_star_draw[boot::kStarCount];

// Fixed text positions ("OM Lite", "DON'T PANIC", the version), measured once in begin().
struct TextLayout {
    int16_t title_x = 0;
    int16_t title_y = 0;
    int16_t sub_x = 0;
    int16_t sub_y = 0;
    int16_t ver_x = 0;
    int16_t ver_y = 0;
    char ver[24] = {0};
};
TextLayout s_text;

char s_status[64] = {0};
portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;

// ACTION events (e.g. the power button) are kept and put back at finish; every key event is swallowed.
constexpr int kDeferMax = 8;
bsp_input_event_t s_deferred[kDeferMax];
int s_deferred_n = 0;

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

void setStatus(const char* status) {
    if (status == nullptr) return;
    char tmp[64] = {0};
    snprintf(tmp, sizeof(tmp), "%s", status);
    portENTER_CRITICAL(&s_status_mux);
    if (strncmp(s_status, tmp, sizeof(s_status) - 1) != 0) {
        memcpy(s_status, tmp, sizeof(s_status));
        s_status[sizeof(s_status) - 1] = '\0';
    }
    portEXIT_CRITICAL(&s_status_mux);
}

void copyStatus(char out[64]) {
    portENTER_CRITICAL(&s_status_mux);
    memcpy(out, s_status, sizeof(s_status));
    portEXIT_CRITICAL(&s_status_mux);
    out[sizeof(s_status) - 1] = '\0';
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

// The nine node halos never change: draw them into the static background once.
void drawHalos(Screen& s) {
    for (int i = 0; i < boot::kNodeCount; ++i) {
        const boot::Node& n = boot::kNodes[i];
        s.disc(n.x, n.y, 8, boot::blend565(kSplashSky, kSplashTrail, 18));
        s.disc(n.x, n.y, 4, boot::blend565(kSplashSky, kSplashTrail, 44));
    }
}

void prepStarDraw() {
    for (int i = 0; i < boot::kStarCount; ++i) {
        const boot::Star& st = s_state.sky.stars[i];
        StarDraw& d = s_star_draw[i];
        d.x = st.x;
        d.y = st.y;
        d.size = st.node < boot::kNodeCount ? 3 : (st.bright >= 2 ? 2 : 1);
        d.bg = boot::pointInRect(st.x, st.y, boot::kPlateRect) ? kSplashPlate : kSplashSky;
    }
}

void drawStars(Screen& s, uint32_t now) {
    for (int i = 0; i < boot::kStarCount; ++i) {
        const boot::Star& st = s_state.sky.stars[i];
        const StarDraw& d = s_star_draw[i];
        const uint8_t b = boot::starBrightness(st, now);
        const uint8_t a = d.bg == kSplashPlate ? (uint8_t)((uint16_t)b * kPlateStarDim / 255u) : b;
        const uint16_t ink = boot::blend565(d.bg, kSplashStar, a);
        if (d.size == 3) {
            s.fillRect(d.x - 1, d.y - 1, 3, 3, ink);
        } else if (d.size == 2) {
            s.fillRect(d.x - 1, d.y - 1, 2, 2, ink);
        } else {
            s.px(d.x, d.y, ink);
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

void prepTextLayout() {
    snprintf(s_text.ver, sizeof(s_text.ver), "v%s", tm::kAppVersion);
    const int cx = boot::kScreenW / 2;
    const Font* title = fontFor(Face::Title);
    const Font* body = fontFor(Face::Body);
    const Font* meta = fontFor(Face::Meta);
    s_text.title_x = (int16_t)(cx - (title != nullptr && title->ready() ? title->textWidth("OM Lite") : 0) / 2);
    s_text.sub_x = (int16_t)(cx - (body != nullptr && body->ready() ? body->textWidth("DON'T PANIC") : 0) / 2);
    s_text.ver_x = (int16_t)(cx - (meta != nullptr && meta->ready() ? meta->textWidth(s_text.ver) : 0) / 2);
    s_text.title_y = (int16_t)textBaseline(*s_screen, Face::Title, boot::kTitleTop, boot::kTitleLineH);
    s_text.sub_y = (int16_t)textBaseline(*s_screen, Face::Body, boot::kSubTop, boot::kSubLineH);
    s_text.ver_y = (int16_t)textBaseline(*s_screen, Face::Meta, boot::kVersionTop, boot::kVersionLineH);
}

void drawTextLines(Screen& s, const char* status) {
    drawText(s, Face::Title, s_text.title_x, s_text.title_y, "OM Lite", kSplashMint);
    drawText(s, Face::Body, s_text.sub_x, s_text.sub_y, "DON'T PANIC", kAcc);
    drawText(s, Face::Meta, s_text.ver_x, s_text.ver_y, s_text.ver, kDimmer);
    if (status != nullptr && status[0] != '\0') {
        drawTextCentred(s, Face::Hint, boot::kScreenW / 2, boot::kStatusBaseline, status, kDim);
    }
}

// Compose one frame into the landscape framebuffer (no present). With restore_bg the static sky +
// plate + halos are restored from the pre-rendered buffer; the first frame already has them on screen.
void composeFrame(uint32_t now, const char* status, bool restore_bg) {
    Screen& s = *s_screen;
    if (restore_bg) {
        if (s_bg != nullptr) {
            memcpy(s.fb(), s_bg, s_bg_bytes);
        } else {
            s.clear(kSplashSky);
            drawPlate(s);
            drawHalos(s);
        }
    }
    drawStars(s, now);
    for (int i = 0; i < boot::kMaxShots; ++i) drawShot(s, s_state.shots[i], now);
    drawRings(s, now);
    drawTextLines(s, status);
}

// Draw + present one frame and fold it into the diagnostics. `gapUs` is the wall gap since the previous
// frame's start (0 for the first frame).
void drawFrame(uint32_t now, const char* status, bool restore_bg, uint32_t gapUs, int64_t frameStartUs) {
    composeFrame(now, status, restore_bg);
    s_screen->present();
    const int64_t frameEndUs = esp_timer_get_time();
    const uint32_t frameUs = (uint32_t)(frameEndUs - frameStartUs);
    boot::frameStatsAdd(s_stats, frameUs, gapUs);
    ++s_state.frames;
    s_last_frame_start_us = frameStartUs;
}

// Sleep until the next frame slot while staying responsive to finish(). The FreeRTOS tick is 100 Hz, so
// the last (< 1 tick) part of the wait is a short spin; the boot task does not run on this task.
bool waitUntilUs(int64_t deadlineUs) {
    const int64_t tickUs = 1000000 / configTICK_RATE_HZ;
    for (;;) {
        if (s_stop_requested) return false;
        const int64_t now = esp_timer_get_time();
        if (now >= deadlineUs) return true;
        const int64_t left = deadlineUs - now;
        if (left > tickUs) {
            // One tick; xTaskNotifyGive() from finish() wakes this at once on stop.
            (void)ulTaskNotifyTake(pdTRUE, 1);
        } else {
            const int64_t chunk = left > 1000 ? 1000 : left;
            esp_rom_delay_us((uint32_t)chunk);
        }
    }
}

void splashTask(void* arg) {
    (void)arg;
    for (;;) {
        if (!waitUntilUs(s_next_frame_us)) break;
        if (s_stop_requested) break;
        const int64_t frameStartUs = esp_timer_get_time();
        const uint32_t gapUs = (uint32_t)(frameStartUs - s_last_frame_start_us);
        const uint32_t wallNow = (uint32_t)(frameStartUs / 1000);
        // Fixed-step position clock: a late frame still advances by exactly kFrameMs, never by wall time.
        const uint32_t animNow = boot::frameClockNext(s_clock, wallNow);
        boot::advance(s_state, animNow);
        char status[64];
        copyStatus(status);
        drawFrame(animNow, status, true, gapUs, frameStartUs);
        s_next_frame_us = frameStartUs + (int64_t)boot::kFrameMs * 1000;
    }
    if (s_done_sem != nullptr) xSemaphoreGive(s_done_sem);
    vTaskDelete(nullptr);
}

void tenths(unsigned long us, char* out, size_t cap) {
    // Tenths of a millisecond, rounded: 12345 us -> "12.3".
    const unsigned long t = (us + 50u) / 100u;
    snprintf(out, cap, "%lu.%lu", t / 10u, t % 10u);
}

}  // namespace

void begin(Screen& screen, void* input_queue, const char* status) {
    s_screen = &screen;
    s_input_queue = (QueueHandle_t)input_queue;
    s_task = nullptr;
    s_own_task = false;
    s_stop_requested = false;
    s_live = false;
    s_finished = false;
    s_key = false;
    s_deferred_n = 0;
    s_bg = nullptr;
    s_bg_bytes = 0;
    boot::frameStatsReset(s_stats);
    if (s_done_sem == nullptr) s_done_sem = xSemaphoreCreateBinary();

    const int64_t prepStartUs = esp_timer_get_time();
    // Prepare everything the animation needs before the first visible frame:
    //  1. the pre-rendered static background (sky + plate + the nine fixed node halos) in PSRAM,
    //  2. the state/starfield and the per-star draw table (shape, dimmed-under-plate background),
    //  3. the fixed text layout and version string.
    // The fonts and the panel rotate path were already warmed by loadFonts() and g_screen.begin().
    s_bg_bytes = (size_t)screen.width() * (size_t)screen.height() * sizeof(uint16_t);
    s_bg = (uint16_t*)heap_caps_aligned_alloc(64, s_bg_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    setStatus(status);
    screen.clear(kSplashSky);
    drawPlate(screen);
    drawHalos(screen);
    if (s_bg != nullptr) {
        memcpy(s_bg, screen.fb(), s_bg_bytes);
    } else {
        ESP_LOGW(TAG, "[splash] background buffer allocation failed; drawing the plate every frame");
    }

    const uint32_t now = nowMs();
    const uint32_t seed = (uint32_t)esp_timer_get_time() ^ (now * 2654435761u) ^ 0xA5C31E27u;
    boot::reset(s_state, seed, now);
    boot::frameClockBegin(s_clock, now);
    prepStarDraw();
    prepTextLayout();
    const int64_t prepUs = esp_timer_get_time() - prepStartUs;
    ESP_LOGI(TAG, "[splash] prep %lu ms", (unsigned long)((prepUs + 500) / 1000));

    // First visible frame: the static background is already on screen, so only the dynamic layers and
    // text are composed before the one present().
    char status_copy[64];
    copyStatus(status_copy);
    const int64_t frameStartUs = esp_timer_get_time();
    drawFrame(boot::frameClockPositionMs(s_clock), status_copy, false, 0, frameStartUs);
    s_next_frame_us = frameStartUs + (int64_t)boot::kFrameMs * 1000;
    s_live = true;

    if (s_done_sem == nullptr) {
        s_task = nullptr;
        s_own_task = false;
        s_last_fallback_ms = nowMs();
        ESP_LOGW(TAG, "[splash] no join semaphore; ticking from the boot task");
    } else {
#if defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
        // The boot task is pinned to core 0 (CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0), so the animation gets
        // its own core 1 and never shares a time slice with SD/audio/JPEG/radio boot work.
        const BaseType_t created = xTaskCreatePinnedToCore(splashTask, "om-splash", kSplashTaskStack, nullptr,
                                                           kSplashTaskPriority, &s_task, 1);
#else
        const BaseType_t created = xTaskCreate(splashTask, "om-splash", kSplashTaskStack, nullptr,
                                               kSplashTaskPriority, &s_task);
#endif
        if (created != pdPASS) {
            s_task = nullptr;
            s_own_task = false;
            s_last_fallback_ms = nowMs();
            ESP_LOGW(TAG, "[splash] animation task creation failed; ticking from the boot task");
        } else {
            s_own_task = true;
        }
    }
}

void tick(const char* status, bool force) {
    if (!s_live || s_finished) return;
    setStatus(status);
    pollKeys();
    if (s_own_task) return;   // the splash task owns every frame; status changes appear on the next one

    // Fallback only when the splash task could not be created: still fixed-step motion, at most one
    // frame per kFrameMs, never a second frame just for a status change.
    const uint32_t now = nowMs();
    if (!force && !boot::frameDue(now, s_last_fallback_ms)) return;
    const int64_t frameStartUs = esp_timer_get_time();
    const uint32_t gapUs = (uint32_t)(frameStartUs - s_last_frame_start_us);
    const uint32_t animNow = boot::frameClockNext(s_clock, now);
    boot::advance(s_state, animNow);
    char status_copy[64];
    copyStatus(status_copy);
    drawFrame(animNow, status_copy, true, gapUs, frameStartUs);
}

bool active() { return s_live && !s_finished; }

bool keyPressed() { return s_key; }

bool mayEnd(uint32_t now, uint32_t bootDoneMs) {
    return boot::splashMayEnd(now, bootDoneMs, s_key);
}

uint32_t startMs() { return s_state.startMs; }

void finish() {
    if (!s_live || s_finished) return;
    if (s_task != nullptr) {
        s_stop_requested = true;
        xTaskNotifyGive(s_task);
        if (s_done_sem != nullptr) (void)xSemaphoreTake(s_done_sem, portMAX_DELAY);
        s_task = nullptr;
    }
    s_own_task = false;
    const uint32_t now = nowMs();
    const uint32_t shown = (uint32_t)(now - s_state.startMs);
    pollKeys();   // swallow key releases/repeats still queued from the splash
    for (int i = 0; i < s_deferred_n && s_input_queue != nullptr; ++i) {
        (void)xQueueSend(s_input_queue, &s_deferred[i], 0);   // hand ACTION events back to the app
    }
    s_deferred_n = 0;
    char avg[16], mx[16], gap[16];
    tenths((unsigned long)boot::frameStatsAvgUs(s_stats), avg, sizeof(avg));
    tenths((unsigned long)s_stats.frameUsMax, mx, sizeof(mx));
    tenths((unsigned long)s_stats.gapUsMax, gap, sizeof(gap));
    // Rule 9: numbers only, no names and no positions.
    ESP_LOGI(TAG, "[boot] splash %lu frames, avg %s ms, max %s ms, longest gap %s ms, shown %lu ms",
             (unsigned long)s_stats.frames, avg, mx, gap, (unsigned long)shown);
    if (s_bg != nullptr) {
        heap_caps_free(s_bg);
        s_bg = nullptr;
        s_bg_bytes = 0;
    }
    s_finished = true;
    s_live = false;
    // S551-G: the splash is over — the first real page (or the first-start preset picker) is about to be
    // drawn. Queue the Tanmatsu-only "Power up" welcome here; playWelcome() is queue-only and checks
    // audioout::ready() itself, so a missing audio path logs one skip line and never delays the page.
    audioout::playWelcome();
}

}  // namespace bootsplash
}  // namespace om
