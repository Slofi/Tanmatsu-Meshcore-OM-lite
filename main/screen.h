// SPDX-License-Identifier: MIT
// The landscape framebuffer and the panel blit.
//
// The panel is natively 480x800 PORTRAIT and takes `bsp_display_blit(x0, y0, x1, y1, pixels)` in PANEL
// coordinates. The app draws 800x480 landscape (all layout math in tm_theme.h is landscape), so the last
// step of every frame rotates:
//
//     panel_y = landscape_x            panel_x = (kPanelW - 1) - landscape_y
//
// S530 round O (O2): the panel is MIPI-DSI VIDEO mode and scans ONE frame buffer continuously. Writing the
// rotated frame into the buffer it is scanning is what showed half an old frame and half a new one. We now
// ask the BSP for TWO frame buffers and rotate into the one that is NOT on the panel; one full-frame blit
// with a pointer inside the driver's own frame buffer makes that buffer current at the next frame end (the
// DSI driver only write-backs the cache and flips cur_fb_index; the DMA picks it up only when it restarts),
// so the swap is tear-free. Before writing a buffer that was on the panel, present() waits out one refresh
// period (derived from the st7701 timing below), so the DMA has certainly left it.
//
// S530 round O (O3): the P4's PPA (SRM) can rotate RGB565 in hardware. If it registers and its probe succeeds
// (the driver's frame buffers must be cache-line aligned for an output buffer), present() uses it; otherwise
// the tiled CPU transpose below is used. The path in use is logged once at boot.
#pragma once

#include <stdint.h>

namespace om {
namespace ui {

class Screen {
  public:
    // Allocates the 800x480 RGB565 landscape framebuffer (PSRAM) and takes the panel's two frame buffers.
    bool begin();
    bool ready() const { return fb_ != nullptr; }

    int  width() const { return w_; }
    int  height() const { return h_; }

    void clear(uint16_t c);
    void px(int x, int y, uint16_t c);
    void fillRect(int x, int y, int w, int h, uint16_t c);
    void hline(int x0, int x1, int y, uint16_t c);
    void vline(int x, int y0, int y1, uint16_t c);
    void frame(int x, int y, int w, int h, int thickness, uint16_t c);
    void disc(int cx, int cy, int r, uint16_t c);
    // Anti-aliased arc-free ring: coverage sampled 2x2 per pixel. S551-E: optional alpha lets the live trace's
    // direct ring fade into the map instead of being pre-mixed toward the void colour.
    void ring(int cx, int cy, int r, int thickness, uint16_t c, uint8_t alpha = 255);
    // Polygon outline (closed), 1-2 px: used for the triangle/diamond key sigils.
    void polyline(const int* xs, const int* ys, int n, int thickness, uint16_t c);
    // S524 r5: one clipped Bresenham segment. The 8-argument form clips to the MAP rect, so a path whose hop
    // lands off-screen is cut at the edge instead of leaking into the panel or the status bar.
    void line(int x0, int y0, int x1, int y1, uint16_t c);
    void line(int x0, int y0, int x1, int y1, uint16_t c, int cx0, int cy0, int cx1, int cy1);
    // S551-E: the falling-star trace blends into the map pixel it covers (the panel has no alpha channel, so
    // each write reads the frame buffer, mixes in RGB565 and stores it back). One pixel, a clipped Bresenham
    // segment and a clipped filled disc; all three share blend565() with the ring's coverage blend.
    void blendPx(int x, int y, uint16_t c, uint8_t a);
    void lineBlend(int x0, int y0, int x1, int y1, uint16_t c, uint8_t a, int cx0, int cy0, int cx1, int cy1);
    void discBlend(int cx, int cy, int r, uint16_t c, uint8_t a, int cx0, int cy0, int cx1, int cy1);
    // Alpha-blit a solid colour with an 8-bit coverage mask (w*h), for sigils and rounded plates.
    void maskBlend(int x, int y, int w, int h, const uint8_t* coverage, uint16_t c);

    void* fb() { return fb_; }

    // Rotate into the buffer NOT on the panel, then swap at frame end. Returns false if the BSP refused it.
    bool present();

    // O3: true when the PPA rotate is the path in use (logged at boot).
    bool hardwareRotate() const { return ppa_ != nullptr; }

    // S531 (Claude): the diagnostic split of present() (wait for the panel / rotate / swap) and of clear(),
    // summed until resetSplit(). main.cpp prints it with the 5 s frame summary; nothing here changes a pixel.
    struct Split {
        int64_t  wait_us   = 0;
        int64_t  rotate_us = 0;
        int64_t  swap_us   = 0;
        int64_t  clear_us  = 0;
        uint32_t presents  = 0;
        uint32_t clears    = 0;
    };
    const Split& split() const { return split_; }
    void resetSplit() { split_ = Split{}; }

  private:
    Split split_;
    bool rotatePPA(uint16_t* dst);
    void rotateTiled(uint16_t* dst);
    bool presentSingle();   // fallback only when the BSP gave one frame buffer

    uint16_t* fb_   = nullptr;                 // landscape, stride w_
    uint16_t* fbs_[2] = {nullptr, nullptr};    // the DSI driver's own portrait buffers
    int       fb_n_ = 0;
    int       cur_  = 0;                       // the buffer the DMA is (or will be) scanning
    int64_t   last_swap_us_[2] = {0, 0};
    uint16_t* band_ = nullptr;                 // single-frame-buffer fallback staging only
    void*     ppa_  = nullptr;                 // ppa_client_handle_t, opaque here
    int       w_    = 0;
    int       h_    = 0;
    bool      cf_shown_ = false;
};

}  // namespace ui
}  // namespace om
