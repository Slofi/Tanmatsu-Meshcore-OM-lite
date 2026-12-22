// SPDX-License-Identifier: MIT
// S552-L (improvement 2): when the ONLY change since the last frame is a status-bar value (the 1 Hz clock,
// the icons, the GPS cell, the battery), the loop redraws just the status bar into the framebuffer and
// pushes only that strip to the panel. Everything else stays on the full path.
//
// The DECISION is here, away from the BSP, so the host test drives the same rules the device runs:
//   * a page change or any page-content change -> full compose + full present;
//   * a status-only change -> the strip, BUT only when the last thing pushed to the panel was a full
//     present of the SAME page and the Screen can do a strip present;
//   * no previous full present (first frame, just woke, page changed, or the strip path failed) -> full;
//   * the panel is dark -> nothing is pushed, and the remembered full present is forgotten.
//
// The panel geometry helpers are the ONE mapping the full present uses (screen.cpp's rotateTiled/rotatePPA):
//     panel_y = landscape_x            panel_x = (panel_w - 1) - landscape_y
// A landscape strip y in [y0, y0 + h) is therefore a PORTRAIT strip h px wide and panel_h px tall at
// panel_x = panel_w - y0 - h. screen.cpp's presentStrip() packs that strip through these helpers, and the
// host test pins the four corners of the mapping.
#pragma once

#include <stdint.h>

namespace om {
namespace ui {

enum class RepaintMode : uint8_t { None = 0, Full, Strip };

// The panel column where a landscape strip [y0, y0 + h) begins in portrait coordinates.
constexpr int stripPanelX0(int panel_w, int landscape_y0, int strip_h) {
  return panel_w - landscape_y0 - strip_h;
}

// Index into the tightly packed portrait strip (strip_h columns, panel_h rows) of the pixel that comes from
// landscape (landscape_x, landscape_y). panel_y = landscape_x, panel_x = panel_w - 1 - landscape_y.
constexpr int stripPackedIndex(int panel_w, int strip_h, int landscape_y0, int landscape_x, int landscape_y) {
  const int panel_x = panel_w - 1 - landscape_y;
  const int col = panel_x - stripPanelX0(panel_w, landscape_y0, strip_h);   // 0 .. strip_h-1
  return landscape_x * strip_h + col;
}

struct RepaintTracker {
  bool have_full = false;
  int  full_page = -1;

  // A full frame really reached the panel for `page`.
  void fullPresented(int page) {
    have_full = true;
    full_page = page;
  }

  // Forget the last full present: the next status-only change must fall back to the full path.
  void invalidate() {
    have_full = false;
    full_page = -1;
  }

  // What this pass must do. `page_dirty` covers everything that is not the status bar; `status_dirty`
  // covers the clock, the notification icons, the GPS cell and the battery/charging values.
  // Non-const: a dark pass forgets the previous full present.
  RepaintMode decide(bool page_dirty, bool status_dirty, bool screen_on, bool strip_available,
                     int current_page) {
    if (!screen_on) {
      invalidate();
      return RepaintMode::None;
    }
    if (page_dirty) return RepaintMode::Full;
    if (!status_dirty) return RepaintMode::None;
    if (!strip_available || !have_full || current_page != full_page) return RepaintMode::Full;
    return RepaintMode::Strip;
  }
};

}  // namespace ui
}  // namespace om
