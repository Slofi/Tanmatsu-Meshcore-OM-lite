// SPDX-License-Identifier: MIT
// S553-A: the pure geometry of the shared RadioPicker pop-up (main/settings_page.cpp::drawRadioPicker).
//
// The default is today's fixed Settings box: x 96..W-96, y 92..388 (608 x 296 on the 800 x 480 panel), so
// every Settings picker and the shell's own picker keep exactly the same rectangle. `fit` sizes the panel
// to its content instead: title bar + rows + the panel's usual inner padding, centred vertically in the
// area above the hint bar, and as wide as the widest row needs with the same text margins, rounded UP to a
// 32 px step so a live value's small width change cannot make the open box twitch (clamped to the default
// width as the maximum and to the title's own width as the minimum).
//
// This header has no font dependency: the caller measures the real strings with Font::textWidth and passes
// the widths in, so the host tests can pin the rectangle without loading the embedded faces.
#pragma once

namespace om {
namespace ui {

struct PickerRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

// The default Settings box and the parts its rows already use.
constexpr int kPickerDefMarginX   = 96;
constexpr int kPickerDefX0        = 96;
constexpr int kPickerDefY0        = 92;
constexpr int kPickerDefY1        = 388;
constexpr int kPickerTitleH       = 42;   // title text band; separator at y0 + 42
constexpr int kPickerBodyTop      = 44;   // row 0 starts at y0 + 44
constexpr int kPickerRowH         = 28;
constexpr int kPickerBottomPad    = 6;    // same bottom inner padding as the default box
constexpr int kPickerTitlePadX    = 16;   // title text inset (drawRadioPicker's x0 + 16)
constexpr int kPickerTextLeft     = 18;   // row text inset (drawRadioPicker's x0 + 18)
constexpr int kPickerTextRight    = 18;   // the same margin on the right for a fitted panel
constexpr int kPickerCurrentW     = 12;   // the '*' current marker before the label
constexpr int kPickerHintGap      = 14;   // gap between the label and its value text
constexpr int kPickerWidthStep    = 32;   // fitted width is rounded up to this step

inline PickerRect radioPickerDefaultRect(int screen_w) {
    return PickerRect{kPickerDefX0, kPickerDefY0, screen_w - 2 * kPickerDefMarginX,
                      kPickerDefY1 - kPickerDefY0};
}

// The width one row needs from its first glyph (the '*' marker if it is the current row) to the end of its
// value text. `label_w` is in Face::Body and `hint_w` in Face::Meta, exactly as drawRadioPicker draws them.
inline int radioPickerRowWidth(bool current, int label_w, int hint_w) {
    int w = current ? kPickerCurrentW : 0;
    if (label_w > 0) w += label_w;
    if (hint_w > 0) w += kPickerHintGap + hint_w;
    return w;
}

inline int radioPickerFitWidth(int screen_w, int title_w, int widest_row_w) {
    const int max_w = screen_w - 2 * kPickerDefMarginX;
    if (max_w <= 0) return screen_w > 0 ? screen_w : 0;
    int min_w = title_w + 2 * kPickerTitlePadX;   // the title must fit
    if (min_w < 0) min_w = 0;
    if (min_w > max_w) min_w = max_w;
    int want = widest_row_w + kPickerTextLeft + kPickerTextRight;
    if (want < min_w) want = min_w;
    if (want < 0) want = 0;
    // Round UP before the max clamp: 608 is itself a multiple of 32, so the cap stays exact.
    want = ((want + kPickerWidthStep - 1) / kPickerWidthStep) * kPickerWidthStep;
    if (want > max_w) want = max_w;
    return want;
}

inline int radioPickerFitHeight(int row_count) {
    if (row_count < 0) row_count = 0;
    return kPickerBodyTop + row_count * kPickerRowH + kPickerBottomPad;
}

// The content-fitted panel rect: horizontally centred on the screen and vertically centred between
// `area_top` and `area_bottom` (the Map area above the hint bar). If the rows cannot all fit in the area,
// the height is clamped and drawRadioPicker's existing scrolling keeps the rest reachable.
inline PickerRect radioPickerFitRect(int screen_w, int area_top, int area_bottom, int row_count, int title_w,
                                     int widest_row_w) {
    const int w = radioPickerFitWidth(screen_w, title_w, widest_row_w);
    int       h = radioPickerFitHeight(row_count);
    int       area_h = area_bottom - area_top;
    if (area_h < 0) area_h = 0;
    if (h > area_h) h = area_h;
    const int x = (screen_w - w) / 2;
    const int y = area_top + (area_h - h) / 2;
    return PickerRect{x, y, w, h};
}

}  // namespace ui
}  // namespace om
