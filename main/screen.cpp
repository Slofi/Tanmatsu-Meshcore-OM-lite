// SPDX-License-Identifier: MIT
#include "screen.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tm_theme.h"
#include "repaint_rule.h"   // S552-L: the strip's panel geometry, shared with the host test

extern "C" {
#include "bsp/display.h"
#include "driver/ppa.h"
#include "esp_lcd_mipi_dsi.h"
}

namespace om {
namespace ui {
namespace {

const char* TAG = "tm/screen";

// S530 round O (O2): the st7701 timing, from
// managed_components/nicolaielectronics__mipi_dsi_abstraction/dsi_panel_nicolaielectronics_st7701.c: 30 MHz
// DPI clock, 480x800 visible, hsync 40 / hbp 40 / hfp 30, vsync 16 / vbp 16 / vfp 16. One whole refresh is
// therefore 590 * 848 / 30e6 = 16.68 ms. The guard waits that plus 2 ms, so when a buffer is written again
// the DMA has certainly moved off it (it leaves a buffer at the frame end after the other was made current,
// i.e. within one refresh of that swap).
constexpr int     kPanelHTtl  = kPanelW + 40 + 40 + 30;   // 590
constexpr int     kPanelVTtl  = kPanelH + 16 + 16 + 16;   // 848
constexpr int64_t kDpiHz      = 30000000;
constexpr int64_t kRefreshUs  = (int64_t)kPanelHTtl * kPanelVTtl * 1000000 / kDpiHz;   // 16677 us
constexpr int64_t kSwapGuardUs = kRefreshUs + 2000;

// S530 round O (O3): the PPA probe. It proves both the engine and, crucially, that the DSI driver's own
// frame buffer is a legal PPA output (cache-line aligned address, cache-line-sized buffer). It rotates a
// 64x64 block of the landscape buffer into the start of the back buffer, which the first real frame
// overwrites anyway. Nothing is touched on the panel: buffer 1 is not current at boot. (The source is not
// cleared yet at probe time; PPA only reads it, so its contents do not matter.)
bool ppaProbe(ppa_client_handle_t client, const uint16_t* src, uint16_t* dst) {
    if (client == nullptr || src == nullptr || dst == nullptr) return false;
    ppa_srm_oper_config_t c = {};
    c.in.buffer            = src;
    c.in.pic_w             = kTmW;
    c.in.pic_h             = kTmH;
    c.in.block_w           = 64;
    c.in.block_h           = 64;
    c.in.block_offset_x    = 0;
    c.in.block_offset_y    = 0;
    c.in.srm_cm            = PPA_SRM_COLOR_MODE_RGB565;
    c.out.buffer           = dst;
    c.out.buffer_size      = (uint32_t)(kPanelW * kPanelH * sizeof(uint16_t));
    c.out.pic_w            = 64;
    c.out.pic_h            = 64;
    c.out.block_offset_x   = 0;
    c.out.block_offset_y   = 0;
    c.out.srm_cm           = PPA_SRM_COLOR_MODE_RGB565;
    c.rotation_angle       = PPA_SRM_ROTATION_ANGLE_270;   // 270 CCW == 90 CW, the panel's mapping
    c.scale_x              = 1.0f;
    c.scale_y              = 1.0f;
    c.mode                 = PPA_TRANS_MODE_BLOCKING;
    return ppa_do_scale_rotate_mirror(client, &c) == ESP_OK;
}

inline uint16_t blend565(uint16_t dst, uint16_t fg, uint8_t a) {
    if (a == 0) return dst;
    if (a == 255) return fg;
    const uint32_t ia = 255u - a;
    uint32_t r = (uint32_t)((fg >> 11) & 0x1F) * a + (uint32_t)((dst >> 11) & 0x1F) * ia;
    uint32_t g = (uint32_t)((fg >> 5) & 0x3F) * a + (uint32_t)((dst >> 5) & 0x3F) * ia;
    uint32_t b = (uint32_t)(fg & 0x1F) * a + (uint32_t)(dst & 0x1F) * ia;
    // S551-E: exact /255 without a division: the 5/6-bit channel * 255 stays <= 16065, where
    // (x + 1 + (x >> 8)) >> 8 is exactly floor(x / 255). Three multiplies + three shifts per blended pixel.
    r = (r + 1u + (r >> 8)) >> 8;
    g = (g + 1u + (g >> 8)) >> 8;
    b = (b + 1u + (b >> 8)) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

}  // namespace

bool Screen::begin() {
    w_ = kTmW;
    h_ = kTmH;
    if (fb_ == nullptr) {
        // 64-byte aligned: the PPA input path wants a cache-line-aligned picture (the output is checked by
        // ppaProbe below, because that buffer belongs to the DSI driver).
        fb_ = (uint16_t*)heap_caps_aligned_alloc(64, (size_t)w_ * h_ * sizeof(uint16_t),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (fb_ == nullptr) {   // PSRAM absent: fall back to internal (tight but honest)
            ESP_LOGW(TAG, "no PSRAM for the framebuffer, trying internal RAM");
            fb_ = (uint16_t*)heap_caps_aligned_alloc(64, (size_t)w_ * h_ * sizeof(uint16_t),
                                                     MALLOC_CAP_8BIT);
        }
    }
    if (fb_ == nullptr) {
        ESP_LOGE(TAG, "framebuffer allocation failed (fb=%p)", fb_);
        return false;
    }
    // S530 round O (O2): the TWO frame buffers the DSI driver allocated because main asks num_fbs = 2.
    // fb[0] is the one the DMA starts on; fb[1] is the back buffer. Neither is band-copied into.
    //
    // NOTE (checked, S530): the BSP's `bsp_display_get_framebuffer_n(buffer, out)` passes `buffer` to
    // esp_lcd_dpi_panel_get_frame_buffer() as `fb_num`, i.e. a COUNT, not an index — `_n(1)` returns fb[0]
    // and there is no index-1 wrapper. So ask the IDF panel API for BOTH pointers in one call.
    esp_lcd_panel_handle_t panel = nullptr;
    void*                  p0    = nullptr;
    void*                  p1    = nullptr;
    if (bsp_display_get_panel(&panel) == ESP_OK && panel != nullptr &&
        esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &p0, &p1) == ESP_OK) {
        fbs_[0] = (uint16_t*)p0;
        fbs_[1] = (uint16_t*)p1;
    } else if (panel != nullptr && esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &p0) == ESP_OK) {
        fbs_[0] = (uint16_t*)p0;
    }
    fb_n_ = (fbs_[0] != nullptr && fbs_[1] != nullptr) ? 2 : (fbs_[0] != nullptr ? 1 : 0);
    if (fb_n_ == 0) {
        ESP_LOGE(TAG, "the BSP gave no frame buffer");
        return false;
    }
    // S552-L: the header-only repaint's staging buffer: one packed portrait strip (26 x 800 RGB565 = 41.6 KB).
    // PSRAM is preferred so internal RAM is not spent on a copy buffer; a refusal only disables the strip
    // path (the full present keeps working). Allocation failure is not fatal.
    if (strip_ == nullptr) {
        strip_h_ = kTmStatusH;
        const size_t strip_bytes = (size_t)strip_h_ * kPanelH * sizeof(uint16_t);
        strip_ = (uint16_t*)heap_caps_malloc(strip_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (strip_ == nullptr)
            strip_ = (uint16_t*)heap_caps_malloc(strip_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (strip_ == nullptr) {
            strip_h_ = 0;
            ESP_LOGW(TAG, "no strip staging buffer: status bar stays on the full present path");
        }
    }
    if (fb_n_ == 1) {
        // No second buffer: keep the old proven band path as the ONLY fallback. This is the one case the
        // staging buffer still exists for, so the +768 KB PSRAM is not paid unless the BSP refuses num_fbs=2.
        band_ = (uint16_t*)heap_caps_malloc((size_t)kPanelW * kBlitBandH * sizeof(uint16_t),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (band_ == nullptr)
            band_ = (uint16_t*)heap_caps_malloc((size_t)kPanelW * kBlitBandH * sizeof(uint16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (band_ == nullptr) {
            ESP_LOGE(TAG, "single-frame-buffer fallback: no staging buffer");
            return false;
        }
        ESP_LOGW(TAG, "BSP gave ONE frame buffer: tearing cannot be fixed, using the old band path");
    } else {
        cur_ = 0;
        // S530 round O (O3): try the hardware rotate once, against the REAL output buffer. A failed register
        // or probe is not fatal: rotateTiled() is the CPU path and stays available for ever.
        ppa_client_config_t cfg    = {};
        cfg.oper_type              = PPA_OPERATION_SRM;
        cfg.max_pending_trans_num  = 1;
        cfg.data_burst_length      = PPA_DATA_BURST_LENGTH_128;
        ppa_client_handle_t client = nullptr;
        const esp_err_t     prc    = ppa_register_client(&cfg, &client);
        if (prc != ESP_OK) {
            ESP_LOGW(TAG, "PPA rotate unavailable (register rc=%d): CPU tiled transpose", (int)prc);
        } else if (!ppaProbe(client, fb_, fbs_[1])) {
            ESP_LOGW(TAG, "PPA rotate probe failed: CPU tiled transpose (the DSI frame buffer is not a legal "
                          "PPA output, or the engine refused)");
            ppa_unregister_client(client);
        } else {
            ppa_ = client;
            // The probe wrote 64x64 pixels into the back buffer; the first real frame overwrites it, but make
            // the boot state clean anyway.
            memset(fbs_[1], 0, (size_t)64 * 64 * sizeof(uint16_t));
        }
    }
    if (!cf_shown_) {
        // One-shot: what the panel actually wants, so a wrong assumption is visible in the first log.
        size_t                   hh = 0, vv = 0;
        bsp_display_color_format_t cf = (bsp_display_color_format_t)0;
        bsp_display_endianness_t   en = (bsp_display_endianness_t)0;
        esp_err_t rc = bsp_display_get_parameters(&hh, &vv, &cf, &en);
        ESP_LOGI(TAG, "display parameters: rc=%d %ux%u format=%d endianness=%d", (int)rc, (unsigned)hh,
                 (unsigned)vv, (int)cf, (int)en);
        cf_shown_ = true;
    }
    clear(0x0000);
    ESP_LOGI(TAG, "landscape framebuffer %dx%d in %s", w_, h_,
             esp_ptr_external_ram(fb_) ? "PSRAM" : "internal RAM");
    ESP_LOGI(TAG, "panel buffers: %d (%p, %p), refresh %lld us, rotate path %s, free PSRAM %u B", fb_n_,
             (void*)fbs_[0], (void*)fbs_[1], (long long)kRefreshUs,
             ppa_ != nullptr ? "PPA (SRM 270)" : "CPU tiled transpose",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return true;
}

void Screen::px(int x, int y, uint16_t c) {
    if ((unsigned)x >= (unsigned)w_ || (unsigned)y >= (unsigned)h_) return;
    fb_[(size_t)y * w_ + x] = c;
}

void Screen::clear(uint16_t c) {
    if (!fb_) return;
    const int64_t t0 = esp_timer_get_time();   // S531: the split
    // S531 (Claude): v133 measured this loop at 18.3 ms (384,000 16-bit stores into PSRAM, every frame, every
    // page). fb_ is 64-byte aligned (heap_caps_aligned_alloc above) and 800*480 is even, so the frame is filled
    // as 32-bit words; a colour whose two bytes are equal (black, white) goes through memset.
    const size_t n = (size_t)w_ * h_;
    if ((uint8_t)(c >> 8) == (uint8_t)(c & 0xFF)) {
        memset(fb_, (int)(c & 0xFF), n * sizeof(uint16_t));
    } else {
        const uint32_t two = ((uint32_t)c << 16) | c;
        uint32_t*      p   = (uint32_t*)fb_;
        for (size_t i = 0; i < n / 2; i++) p[i] = two;
        if (n & 1u) fb_[n - 1] = c;
    }
    split_.clear_us += esp_timer_get_time() - t0;
    ++split_.clears;
}

void Screen::fillRect(int x, int y, int w, int h, uint16_t c) {
    if (!fb_ || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > w_ ? w_ : x + w, y1 = y + h > h_ ? h_ : y + h;
    if (x1 <= x0 || y1 <= y0) return;
    // S531 (Claude): 32-bit words, as in clear() (v135 measured the Map's two area fills at 11.5 ms per frame
    // through the 16-bit loop). Every row starts 4-byte aligned (fb_ is 64-byte aligned, w_ = 800 is even), so an
    // even x is aligned: one leading pixel for an odd x0, words, one trailing pixel for an odd end.
    const uint32_t two = ((uint32_t)c << 16) | c;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t* row = fb_ + (size_t)yy * w_;
        int       xx  = x0;
        if (xx & 1) row[xx++] = c;
        uint32_t* p = (uint32_t*)(row + xx);
        const int words = (x1 - xx) / 2;
        for (int i = 0; i < words; i++) p[i] = two;
        xx += words * 2;
        if (xx < x1) row[xx] = c;
    }
}

void Screen::hline(int x0, int x1, int y, uint16_t c) { fillRect(x0, y, x1 - x0, 1, c); }

void Screen::vline(int x, int y0, int y1, uint16_t c) { fillRect(x, y0, 1, y1 - y0, c); }

void Screen::frame(int x, int y, int w, int h, int t, uint16_t c) {
    if (t <= 0) return;
    fillRect(x, y, w, t, c);                  // top
    fillRect(x, y + h - t, w, t, c);          // bottom
    fillRect(x, y + t, t, h - 2 * t, c);      // left
    fillRect(x + w - t, y + t, t, h - 2 * t, c);  // right
}

void Screen::disc(int cx, int cy, int r, uint16_t c) {
    for (int dy = -r; dy <= r; dy++) {
        const int dx = (int)(sqrtf((float)(r * r - dy * dy)) + 0.5f);
        hline(cx - dx, cx + dx + 1, cy + dy, c);
    }
}

void Screen::ring(int cx, int cy, int r, int t, uint16_t c, uint8_t alpha) {
    const int r_out = r, r_in = r - t;
    for (int dy = -r_out; dy <= r_out; dy++) {
        for (int dx = -r_out; dx <= r_out; dx++) {
            // Coverage of an ANNULUS: 1 between r_in and r_out, 0 outside AND 0 inside the hole.
            // S499: the first version multiplied by (d - r_in) and treated a negative value as "inside",
            // which filled the hole -> the circle key rendered as a solid disc ("looks like a sun").
            const float d   = sqrtf((float)(dx * dx + dy * dy));
            float       out = (float)r_out - d + 0.5f;   // 1 well inside the outer edge, 0 outside
            float       in  = d - (float)r_in + 0.5f;    // 1 well outside the hole, 0 inside it
            if (out > 1.0f) out = 1.0f;
            if (out < 0.0f) out = 0.0f;
            if (in > 1.0f) in = 1.0f;
            if (in < 0.0f) in = 0.0f;
            const float cov = out * in;
            if (cov <= 0.0f) continue;
            const int x = cx + dx, y = cy + dy;
            if ((unsigned)x >= (unsigned)w_ || (unsigned)y >= (unsigned)h_) continue;
            uint16_t& p = fb_[(size_t)y * w_ + x];
            p           = blend565(p, c, (uint8_t)(cov * (float)alpha));
        }
    }
}

void Screen::polyline(const int* xs, const int* ys, int n, int t, uint16_t c) {
    for (int i = 0; i < n; i++) {
        const int j  = (i + 1) % n;
        const int x0 = xs[i], y0 = ys[i], x1 = xs[j], y1 = ys[j];
        const int steps = (abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0)) * 2 + 1;
        for (int s = 0; s <= steps; s++) {
            const int x = x0 + (x1 - x0) * s / steps;
            const int y = y0 + (y1 - y0) * s / steps;
            fillRect(x - t / 2, y - t / 2, t, t, c);
        }
    }
}

void Screen::line(int x0, int y0, int x1, int y1, uint16_t c) {
    line(x0, y0, x1, y1, c, 0, 0, w_, h_);
}

// Cohen-Sutherland, then a plain integer Bresenham. Each step moves the outside endpoint onto the crossed edge
// only, so no coordinate overflows an int on a path whose hop is half a world away.
void Screen::line(int x0, int y0, int x1, int y1, uint16_t c, int cx0, int cy0, int cx1, int cy1) {
    if (!fb_ || cx1 <= cx0 || cy1 <= cy0) return;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > w_) cx1 = w_;
    if (cy1 > h_) cy1 = h_;
    if (cx1 <= cx0 || cy1 <= cy0) return;

    enum : int { kLeft = 1, kRight = 2, kTop = 4, kBottom = 8 };
    auto outcode = [&](int x, int y) {
        int code = 0;
        if (x < cx0) code |= kLeft;
        else if (x >= cx1) code |= kRight;
        if (y < cy0) code |= kTop;
        else if (y >= cy1) code |= kBottom;
        return code;
    };

    int             o0 = outcode(x0, y0);
    int             o1 = outcode(x1, y1);
    const long long dx = (long long)x1 - x0;
    const long long dy = (long long)y1 - y0;
    for (int guard = 0; guard < 32; ++guard) {
        if ((o0 | o1) == 0) break;
        if ((o0 & o1) != 0) return;   // both outside the same edge
        const int out = o0 != 0 ? o0 : o1;
        long long x = 0, y = 0;
        if (out & kTop) {
            y = cy0;
            x = dx == 0 ? x0 : (long long)x0 + (long long)(cy0 - y0) * dx / dy;
        } else if (out & kBottom) {
            y = cy1 - 1;
            x = dx == 0 ? x0 : (long long)x0 + (long long)(cy1 - 1 - y0) * dx / dy;
        } else if (out & kLeft) {
            x = cx0;
            y = dy == 0 ? y0 : (long long)y0 + (long long)(cx0 - x0) * dy / dx;
        } else {
            x = cx1 - 1;
            y = dy == 0 ? y0 : (long long)y0 + (long long)(cx1 - 1 - x0) * dy / dx;
        }
        if (out == o0) {
            x0 = (int)x;
            y0 = (int)y;
            o0 = outcode(x0, y0);
        } else {
            x1 = (int)x;
            y1 = (int)y;
            o1 = outcode(x1, y1);
        }
    }
    if ((o0 | o1) != 0) return;

    int       ddx = x1 > x0 ? x1 - x0 : x0 - x1;
    int       ddy = y1 > y0 ? y1 - y0 : y0 - y1;
    const int sx  = x0 < x1 ? 1 : -1;
    const int sy  = y0 < y1 ? 1 : -1;
    int       err = ddx - ddy;
    for (;;) {
        if ((unsigned)x0 < (unsigned)w_ && (unsigned)y0 < (unsigned)h_) fb_[(size_t)y0 * w_ + x0] = c;
        if (x0 == x1 && y0 == y1) break;
        const int e2 = err * 2;
        if (e2 > -ddy) { err -= ddy; x0 += sx; }
        if (e2 < ddx) { err += ddx; y0 += sy; }
    }
}

// S551-E: the falling-star trace's own blended writes. They resolve against the pixel already in the frame
// buffer (the decoded map tile), so the trail fades into the MAP, not toward a fixed colour like fade565().
void Screen::blendPx(int x, int y, uint16_t c, uint8_t a) {
    if (!fb_ || a == 0 || (unsigned)x >= (unsigned)w_ || (unsigned)y >= (unsigned)h_) return;
    uint16_t& p = fb_[(size_t)y * w_ + x];
    p           = blend565(p, c, a);
}

void Screen::lineBlend(int x0, int y0, int x1, int y1, uint16_t c, uint8_t a, int cx0, int cy0, int cx1, int cy1) {
    if (!fb_ || a == 0 || cx1 <= cx0 || cy1 <= cy0) return;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > w_) cx1 = w_;
    if (cy1 > h_) cy1 = h_;
    if (cx1 <= cx0 || cy1 <= cy0) return;

    enum : int { kLeft = 1, kRight = 2, kTop = 4, kBottom = 8 };
    auto outcode = [&](int x, int y) {
        int code = 0;
        if (x < cx0) code |= kLeft;
        else if (x >= cx1) code |= kRight;
        if (y < cy0) code |= kTop;
        else if (y >= cy1) code |= kBottom;
        return code;
    };
    int             o0 = outcode(x0, y0);
    int             o1 = outcode(x1, y1);
    const long long dx = (long long)x1 - x0;
    const long long dy = (long long)y1 - y0;
    for (int guard = 0; guard < 32; ++guard) {
        if ((o0 | o1) == 0) break;
        if ((o0 & o1) != 0) return;
        const int out = o0 != 0 ? o0 : o1;
        long long x = 0, y = 0;
        if (out & kTop) {
            y = cy0;
            x = dx == 0 ? x0 : (long long)x0 + (long long)(cy0 - y0) * dx / dy;
        } else if (out & kBottom) {
            y = cy1 - 1;
            x = dx == 0 ? x0 : (long long)x0 + (long long)(cy1 - 1 - y0) * dx / dy;
        } else if (out & kLeft) {
            x = cx0;
            y = dy == 0 ? y0 : (long long)y0 + (long long)(cx0 - x0) * dy / dx;
        } else {
            x = cx1 - 1;
            y = dy == 0 ? y0 : (long long)y0 + (long long)(cx1 - 1 - x0) * dy / dx;
        }
        if (out == o0) {
            x0 = (int)x;
            y0 = (int)y;
            o0 = outcode(x0, y0);
        } else {
            x1 = (int)x;
            y1 = (int)y;
            o1 = outcode(x1, y1);
        }
    }
    if ((o0 | o1) != 0) return;

    int       ddx = x1 > x0 ? x1 - x0 : x0 - x1;
    int       ddy = y1 > y0 ? y1 - y0 : y0 - y1;
    const int sx  = x0 < x1 ? 1 : -1;
    const int sy  = y0 < y1 ? 1 : -1;
    int       err = ddx - ddy;
    for (;;) {
        if ((unsigned)x0 < (unsigned)w_ && (unsigned)y0 < (unsigned)h_) {
            uint16_t& p = fb_[(size_t)y0 * w_ + x0];
            p           = blend565(p, c, a);
        }
        if (x0 == x1 && y0 == y1) break;
        const int e2 = err * 2;
        if (e2 > -ddy) { err -= ddy; x0 += sx; }
        if (e2 < ddx) { err += ddx; y0 += sy; }
    }
}

void Screen::discBlend(int cx, int cy, int r, uint16_t c, uint8_t a, int cx0, int cy0, int cx1, int cy1) {
    if (!fb_ || a == 0 || r <= 0) return;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > w_) cx1 = w_;
    if (cy1 > h_) cy1 = h_;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    for (int dy = -r; dy <= r; dy++) {
        const int y = cy + dy;
        if (y < cy0 || y >= cy1) continue;
        const int dx = (int)(sqrtf((float)(r * r - dy * dy)) + 0.5f);
        int       x0 = cx - dx;
        int       x1 = cx + dx + 1;
        if (x0 < cx0) x0 = cx0;
        if (x1 > cx1) x1 = cx1;
        if (x1 <= x0) continue;
        uint16_t* row = fb_ + (size_t)y * w_;
        for (int x = x0; x < x1; ++x) row[x] = blend565(row[x], c, a);
    }
}

void Screen::maskBlend(int x, int y, int w, int h, const uint8_t* cov, uint16_t c) {
    for (int yy = 0; yy < h; yy++) {
        const int py = y + yy;
        if ((unsigned)py >= (unsigned)h_) continue;
        uint16_t* row = fb_ + (size_t)py * w_;
        const uint8_t* line = cov + (size_t)yy * w;
        for (int xx = 0; xx < w; xx++) {
            const int px_ = x + xx;
            if ((unsigned)px_ >= (unsigned)w_ || !line[xx]) continue;
            row[px_] = blend565(row[px_], c, line[xx]);
        }
    }
}

// S530 round O (O3): the CPU transpose, tiled 16x16 so both sides of the rotation are cache-friendly.
// The old loop walked one landscape column per destination column and read 40-row bands; that is a 1600-byte
// stride per source read. Here a 16x16 tile is loaded row-contiguous into a tiny internal-RAM scratch, then
// written column-contiguous into the portrait buffer: 32-byte bursts on the read side, 32-byte bursts on the
// write side. Same mapping as before: panel(lx, 479-ly) = landscape(lx, ly).
void Screen::rotateTiled(uint16_t* dst) {
    if (dst == nullptr) return;
    constexpr int T = 16;
    uint16_t      tile[T][T];
    for (int ly0 = 0; ly0 < h_; ly0 += T) {
        const int th = (ly0 + T > h_) ? (h_ - ly0) : T;
        for (int lx0 = 0; lx0 < w_; lx0 += T) {
            const int tw = (lx0 + T > w_) ? (w_ - lx0) : T;
            for (int r = 0; r < th; r++)
                memcpy(tile[r], fb_ + (size_t)(ly0 + r) * w_ + lx0, (size_t)tw * sizeof(uint16_t));
            for (int c = 0; c < tw; c++) {
                uint16_t* d = dst + (size_t)(lx0 + c) * kPanelW + (size_t)(kPanelW - 1 - ly0);
                for (int r = 0; r < th; r++) *d-- = tile[r][c];
            }
        }
    }
}

bool Screen::rotatePPA(uint16_t* dst) {
    if (ppa_ == nullptr || dst == nullptr) return false;
    ppa_srm_oper_config_t c = {};
    c.in.buffer            = fb_;
    c.in.pic_w             = (uint32_t)w_;
    c.in.pic_h             = (uint32_t)h_;
    c.in.block_w           = (uint32_t)w_;
    c.in.block_h           = (uint32_t)h_;
    c.in.block_offset_x    = 0;
    c.in.block_offset_y    = 0;
    c.in.srm_cm            = PPA_SRM_COLOR_MODE_RGB565;
    c.out.buffer           = dst;
    c.out.buffer_size      = (uint32_t)(kPanelW * kPanelH * sizeof(uint16_t));
    c.out.pic_w            = kPanelW;
    c.out.pic_h            = kPanelH;
    c.out.block_offset_x   = 0;
    c.out.block_offset_y   = 0;
    c.out.srm_cm           = PPA_SRM_COLOR_MODE_RGB565;
    // 270 degrees CCW == 90 CW. That is the one mapping the panel proved: panel(px, py) =
    // landscape(py, 479 - px).
    c.rotation_angle       = PPA_SRM_ROTATION_ANGLE_270;
    c.scale_x              = 1.0f;
    c.scale_y              = 1.0f;
    c.mode                 = PPA_TRANS_MODE_BLOCKING;
    const esp_err_t rc     = ppa_do_scale_rotate_mirror((ppa_client_handle_t)ppa_, &c);
    if (rc != ESP_OK) {
        // A run-time refusal (engine busy after a JPEG burst, a rejected buffer) must never lose the CPU
        // path: drop to it for this frame AND every later one, with one honest line.
        ESP_LOGW(TAG, "PPA rotate failed at run time (rc=%d): falling back to the CPU tiled transpose", (int)rc);
        ppa_unregister_client((ppa_client_handle_t)ppa_);
        ppa_ = nullptr;
        return false;
    }
    return true;
}

// The old proven band path, now ONLY for a BSP that gave one frame buffer.
bool Screen::presentSingle() {
    if (!fb_ || !band_ || fbs_[0] == nullptr) return false;
    bool ok = true;
    for (int py = 0; py < kPanelH; py += kBlitBandH) {
        const int rows = (py + kBlitBandH > kPanelH) ? (kPanelH - py) : kBlitBandH;
        // landscape (lx, ly) -> panel row py = lx, panel col px = (kPanelW-1) - ly
        for (int pxx = 0; pxx < kPanelW; pxx++) {
            const int       ly  = (kPanelW - 1) - pxx;
            const uint16_t* src = fb_ + (size_t)ly * w_ + py;
            uint16_t*       dst = band_ + pxx;
            for (int i = 0; i < rows; i++) dst[(size_t)i * kPanelW] = src[i];
        }
        if (bsp_display_blit(0, py, kPanelW, py + rows, band_) != ESP_OK) ok = false;
    }
    return ok;
}

// S552-L: the status-bar-only path. bsp_display_blit(x0, y0, x1, y1, buffer) is a PORTRAIT sub-rectangle
// blit; esp_lcd_panel_dpi.c's dpi_panel_draw_bitmap_2d() takes the external-buffer path (do_copy = true) and
// copies the tightly packed rows into the CURRENT frame buffer at (y_start, x_start), then write-backs the
// cache. That makes a partial update possible, with one caveat the full path does not have: it writes the
// buffer the panel is scanning in place, so the strip itself can tear for at most one refresh. The rest of
// the glass is untouched. The landscape -> portrait mapping is the SAME one rotateTiled()/rotatePPA() use,
// via core/repaint_rule.h's helpers, so the strip cannot land anywhere else.
bool Screen::presentStrip(int y, int h) {
    if (fb_ == nullptr || strip_ == nullptr || h <= 0) return false;
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (y + h > h_ || h > strip_h_) return false;

    const int64_t t0 = esp_timer_get_time();
    const int     px0 = stripPanelX0(kPanelW, y, h);   // 454 for the 26 px status bar at y = 0
    // Pack the strip, row by row of the landscape source: 800 contiguous reads per landscape row and a
    // strided write of h pixels (26) apart. Only h * 800 pixels are touched, not the whole 800 x 480 frame.
    for (int ly = y; ly < y + h; ++ly) {
        const uint16_t* src = fb_ + (size_t)ly * w_;
        for (int lx = 0; lx < kPanelH; ++lx) {
            strip_[stripPackedIndex(kPanelW, h, y, lx, ly)] = src[lx];
        }
    }
    const esp_err_t rc = bsp_display_blit((size_t)px0, 0, (size_t)(px0 + h), (size_t)kPanelH, strip_);
    split_.strip_us += esp_timer_get_time() - t0;
    ++split_.strips;
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "strip blit refused (rc=%d)", (int)rc);
        return false;
    }
    return true;
}

bool Screen::present() {
    if (fb_ == nullptr) return false;
    if (fb_n_ < 2) return presentSingle();

    const int target = 1 - cur_;
    // S530 round O (O2): the buffer we are about to write was on the panel. The DMA leaves it at the frame
    // end after the CURRENT buffer was made current, so one whole refresh from that swap is enough. With a
    // normal compose time this wait is already over; a very fast compose waits for the panel, not the other
    // way round.
    const int64_t now_us = esp_timer_get_time();
    const int64_t cur_swap_us = last_swap_us_[cur_];
    if (cur_swap_us != 0) {
        const int64_t elapsed = now_us - cur_swap_us;
        // S530 (Claude's review): the tick is 100 Hz here (CONFIG_FREERTOS_HZ 100), so a vTaskDelay of
        // pdMS_TO_TICKS(19) = 1 tick can return after ~0-10 ms: too early. Sleep whole ticks while more than
        // one tick is left (vTaskDelay(1) returns at the NEXT tick, i.e. within one tick period, so it can
        // never overshoot the guard), then spin the last < 1 tick exactly. The guard is a bound, never a hope.
        const int64_t tick_us = 1000000 / configTICK_RATE_HZ;
        for (;;) {
            const int64_t left_us = kSwapGuardUs - (esp_timer_get_time() - cur_swap_us);
            if (left_us <= 0) break;
            if (left_us > tick_us) {
                vTaskDelay(1);
            } else {
                esp_rom_delay_us((uint32_t)left_us);
                break;
            }
        }
        (void)elapsed;
    }
    const int64_t t_waited = esp_timer_get_time();   // S531: the split (wait = now_us .. here)

    bool ok = true;
    if (ppa_ != nullptr && !rotatePPA(fbs_[target])) {
        rotateTiled(fbs_[target]);   // the run-time fallback; rotatePPA logged why
    } else if (ppa_ == nullptr) {
        rotateTiled(fbs_[target]);
    }
    const int64_t t_rotated = esp_timer_get_time();
    split_.wait_us   += t_waited - now_us;
    split_.rotate_us += t_rotated - t_waited;
    ++split_.presents;

    // The swap. The pointer is INSIDE one of the DSI driver's own frame buffers, so draw_bitmap copies
    // nothing: it write-backs the cache and points cur_fb_index at it. The DMA takes that index only when it
    // restarts at the end of the whole frame, so the panel never shows a half-written buffer.
    const esp_err_t rc = bsp_display_blit(0, 0, kPanelW, kPanelH, fbs_[target]);
    split_.swap_us += esp_timer_get_time() - t_rotated;
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "frame swap refused (rc=%d)", (int)rc);
        return false;
    }
    cur_                = target;
    last_swap_us_[target] = esp_timer_get_time();
    return ok;
}

}  // namespace ui
}  // namespace om
