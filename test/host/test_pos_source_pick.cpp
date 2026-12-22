// SPDX-License-Identifier: MIT
// S552-Q / S553-A: the Map's 'p' Position source pop-up (core/pos_source_pick.h + core/radio_picker_layout.h
// + core/map_focus.h + core/gps.h).
//
// Pins the key flow: 'p' opens the source pop-up (not pick mode); row 0 GPS, row 1 Pick on map, the current
// pos_choice marked and focused; Up/Down/Enter; Esc no change; 'g'/'G' GPS at once; and S553-A: 'p'/'P'
// while the pop-up is open CLOSES it with no change (same as Esc), never choosing Pick on map. Pick mode is
// entered with Down + Enter from the 'p' door. Also pins the pick door rule: SavePick from the pop-up selects
// Picked, SavePick from the Settings door leaves pos_choice alone, CancelPick changes neither. Pins the
// RadioPicker panel geometry: the default Settings rect is unchanged, the fitted Map box is smaller,
// rounded up to a 32 px step and centred in the map area above the hint bar, and its width is identical for
// every live statusShortText output because the GPS row is measured with its widest real candidate. Two
// armed checks fail if either rule is removed: SavePick from the pop-up selects Picked, and 'p'/'P' closes
// the pop-up instead of ChoosePick.
#include <initializer_list>
#include <stdio.h>
#include <string.h>

#include "gps.h"
#include "map_focus.h"
#include "pos_source_pick.h"
#include "radio_picker_layout.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

#define CHECK_STR(got, want)                                                         \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (strcmp((got), (want)) != 0) {                                            \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                          \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

using om::ui::MapAction;
using om::ui::MapFocus;
using om::ui::PickerRect;
using om::ui::PickDoor;
using om::ui::PosSourceAction;

// The shipped Meta face's ASCII advance widths, read from main/fonts/sans_meta12.bin with the same record
// layout main/font.cpp loads, so the test measures real statusShortText strings instead of guessing.
struct MetaWidths {
    int  adv[128] = {};
    bool loaded   = false;

    MetaWidths() {
        for (int i = 0; i < 128; ++i) adv[i] = 6;   // sans_meta12 ascent 12 -> missing glyph half
    }

    bool load(const char* path) {
        FILE* f = fopen(path, "rb");
        if (f == nullptr) return false;
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        static unsigned char data[65536];
        if (size < 24 || (size_t)size > sizeof(data)) {
            fclose(f);
            return false;
        }
        const size_t got = fread(data, 1, (size_t)size, f);
        fclose(f);
        if (got != (size_t)size) return false;
        auto be32 = [](const unsigned char* p) {
            return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
                   (uint32_t)p[3];
        };
        const uint32_t count = be32(data);
        if (count > ((uint32_t)size - 24u) / 28u) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const unsigned char* r    = data + 24 + i * 28;
            const uint32_t       code = be32(r);
            if (code < 128) adv[code] = (int)be32(r + 12);
        }
        loaded = true;
        return true;
    }

    int width(const char* text) const {
        int w = 0;
        for (const unsigned char* p = (const unsigned char*)text; p != nullptr && *p != 0; ++p)
            w += (*p < 128) ? adv[*p] : 6;
        return w;
    }
};

constexpr int kRowTitleW      = 128;   // sans_row17 "Position source"
constexpr int kBodyGpsLabelW  = 26;    // sans_body13 "GPS"
constexpr int kBodyPickLabelW = 80;    // sans_body13 "Pick on map"

// Mirrors the Map caller: `live_gps` is drawn, while the fitted GPS width is measured with the widest real
// statusShortText candidate (posSourceWidestGpsStatusText). The Pick on map row measures its real value.
PickerRect mapPopupRect(const MetaWidths& meta, bool gps_current, const char* picked_value,
                        const char* live_gps) {
    (void)live_gps;   // drawn only; the measurement below is deliberately independent of it
    char fit[om::ui::kPosSourceGpsStatusBuf];
    om::ui::posSourceWidestGpsStatusText(
        fit, sizeof(fit), [&meta](const char* text) { return meta.width(text); });
    const int gps_row  = om::ui::radioPickerRowWidth(gps_current, kBodyGpsLabelW, meta.width(fit));
    const int pick_row = om::ui::radioPickerRowWidth(!gps_current, kBodyPickLabelW, meta.width(picked_value));
    const int widest   = gps_row > pick_row ? gps_row : pick_row;
    return om::ui::radioPickerFitRect(800, 26, 456, 2, kRowTitleW, widest);
}

void testRowModelAndValues() {
    printf("test  rows, current marker, values and GPS short status\n");
    using namespace om::ui;
    CHECK_EQ(kPosSourceRowCount, 2);
    CHECK_STR(posSourceRowLabel(0), "GPS");
    CHECK_STR(posSourceRowLabel(1), "Pick on map");

    // The current pos_choice row is marked current and is the one focus starts on.
    CHECK_EQ(posSourceCurrentRow(true), 0);
    CHECK_EQ(posSourceCurrentRow(false), 1);
    CHECK(posSourceRowIsCurrent(0, true));
    CHECK(!posSourceRowIsCurrent(1, true));
    CHECK(posSourceRowIsCurrent(1, false));
    CHECK(!posSourceRowIsCurrent(0, false));
    CHECK_EQ(posSourceInitialFocus(true), 0);
    CHECK_EQ(posSourceInitialFocus(false), 1);
    CHECK_EQ(posSourceFocusMove(0, -1), 0);
    CHECK_EQ(posSourceFocusMove(0, 1), 1);
    CHECK_EQ(posSourceFocusMove(1, 1), 1);
    CHECK_EQ(posSourceFocusMove(1, -1), 0);

    char buf[48];
    posSourcePickedValueText(buf, sizeof(buf), false, 0, 0);
    CHECK_STR(buf, "not set");
    posSourcePickedValueText(buf, sizeof(buf), true, 46051000, 14506000);
    CHECK_STR(buf, "46.051 N 14.506 E");
    posSourcePickedValueText(buf, sizeof(buf), true, -33868800, 15120900);
    CHECK_STR(buf, "33.869 S 15.121 E");

    // Short GPS status: true, reusing statusText's wording; no invented states.
    om::gps::Fix fix;
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Off, false, false, fix, 1000), "off");
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Uart, false, true, fix, 1000),
              "pins not set");
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Uart, true, false, fix, 1000),
              "no data");
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Uart, true, true, fix, 1000),
              "no fix");
    fix.pos_valid  = true;
    fix.updated_ms = 10000;
    fix.fix_type   = 3;
    fix.sats       = 9;
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Uart, true, true, fix, 12000),
              "3D fix, 9 sats");
    CHECK_STR(om::gps::statusShortText(buf, sizeof(buf), om::gps::Source::Uart, true, true, fix, 30000),
              "no fix");

    // The GPS notice is true only with a usable fresh fix (transport on + fixFresh).
    CHECK(!posSourceFreshFix(om::gps::Source::Off, fix, 12000));
    CHECK(posSourceFreshFix(om::gps::Source::Uart, fix, 12000));
    CHECK(!posSourceFreshFix(om::gps::Source::Uart, fix, 30000));
    CHECK_STR(posSourceGpsNotice(true), "Position: GPS");
    CHECK_STR(posSourceGpsNotice(false), "Position: GPS, waiting for a fix");
}

void testMapPKey() {
    printf("test  Map 'p' still maps to SetMyPosition (closed and panel-open, never while picking)\n");
    CHECK_EQ(om::ui::mapKeyAction(false, MapFocus::Map, false, tm::Key::Char, 'p'),
             MapAction::SetMyPosition);
    CHECK_EQ(om::ui::mapKeyAction(false, MapFocus::Map, false, tm::Key::Char, 'P'),
             MapAction::SetMyPosition);
    CHECK_EQ(om::ui::mapKeyAction(true, MapFocus::Map, false, tm::Key::Char, 'p'),
             MapAction::SetMyPosition);
    CHECK_EQ(om::ui::mapKeyAction(true, MapFocus::Map, false, tm::Key::Char, 'P'),
             MapAction::SetMyPosition);
    // The LIST owns Up/Down/Enter, and pick mode ignores every other map letter.
    CHECK_EQ(om::ui::mapKeyAction(true, MapFocus::List, false, tm::Key::Char, 'p'), MapAction::None);
    CHECK_EQ(om::ui::mapKeyAction(false, MapFocus::Map, false, tm::Key::Char, 'p', /*picking=*/true),
             MapAction::None);
}

void testPanelGeometry() {
    printf("test  RadioPicker geometry: Settings default unchanged, fitted Map box smaller and centred\n");
    using namespace om::ui;

    // Settings and the shell's own picker pass fit = false and keep the exact old box (x 96..704, y 92..388).
    const PickerRect def = radioPickerDefaultRect(800);
    CHECK_EQ(def.x, 96);
    CHECK_EQ(def.y, 92);
    CHECK_EQ(def.w, 608);
    CHECK_EQ(def.h, 296);
    CHECK_EQ(def.x + def.w, 704);
    CHECK_EQ(def.y + def.h, 388);

    // Row width = '*' current marker (12) + label (Body) + gap (14) + value text (Meta). The example strings
    // were measured on the shipped faces: title 128, "Pick on map" 80, "46.051 N 14.506 E" 117,
    // "GPS" 26, "3D fix, 12 sats" 87, "3D fix, 255 sats" 95, "not set" 42.
    CHECK_EQ(radioPickerRowWidth(true, 80, 117), 223);
    CHECK_EQ(radioPickerRowWidth(false, 80, 117), 211);
    CHECK_EQ(radioPickerRowWidth(true, 26, 87), 139);
    CHECK_EQ(radioPickerRowWidth(false, 26, 0), 26);

    // Map pop-up with a picked point set and Picked (row 1) current: the widest row is 12 + 80 + 14 + 117 =
    // 223 px. Width = 18 + 223 + 18 = 259, rounded UP to the next 32 px step = 288; height = title/body top
    // 44 + 2 * 28 + bottom pad 6 = 106; centred in the map area y 26..456:
    // x = (800 - 288) / 2 = 256, y = 26 + (430 - 106) / 2 = 188.
    const PickerRect map = radioPickerFitRect(800, 26, 456, 2, 128, 223);
    CHECK_EQ(map.x, 256);
    CHECK_EQ(map.y, 188);
    CHECK_EQ(map.w, 288);
    CHECK_EQ(map.h, 106);
    CHECK_EQ(map.x + map.w, 544);
    CHECK_EQ(map.y + map.h, 294);
    CHECK_EQ(map.w % kPickerWidthStep, 0);
    CHECK(map.w < def.w);
    CHECK(map.h < def.h);
    // All rows visible: body height equals the rows' total, so drawScrollThumb draws no thumb.
    CHECK_EQ(radioPickerFitHeight(2) - kPickerBodyTop - kPickerBottomPad, 2 * kPickerRowH);

    // Title minimum: a narrow row never shrinks below the title plus its 16 px insets, then rounds UP.
    CHECK_EQ(radioPickerFitWidth(800, 128, 20), 160);
    CHECK_EQ(radioPickerFitWidth(800, 300, 20), 352);
    // Old width is the maximum, even for a very long row (608 is 19 * 32).
    CHECK_EQ(radioPickerFitWidth(800, 128, 5000), 608);
    // Height is clamped to the map area when a list is too long (the existing scroll then applies).
    const PickerRect tall = radioPickerFitRect(800, 26, 456, 30, 128, 223);
    CHECK_EQ(tall.y, 26);
    CHECK_EQ(tall.h, 430);
    // GPS current with a picked point set: row 0 = 12 + 26 + 14 + 95 (widest GPS candidate) = 147, while the
    // Pick on map row (no '*') is 80 + 14 + 117 = 211, so want 247 rounds up to 256; x = (800 - 256) / 2 = 272.
    const PickerRect gps_cur = radioPickerFitRect(800, 26, 456, 2, 128, 211);
    CHECK_EQ(gps_cur.w, 256);
    CHECK_EQ(gps_cur.x, 272);
    CHECK_EQ(gps_cur.h, 106);
    // "not set": Picked current row 1 = 12 + 80 + 14 + 42 = 148, row 0 = 26 + 14 + 95 = 135; want 184 ->
    // 192, x = 304. GPS current: row 0 = 147, row 1 = 80 + 14 + 42 = 136; want 183 -> 192, the same x.
    const PickerRect unset_picked = radioPickerFitRect(800, 26, 456, 2, 128, 148);
    CHECK_EQ(unset_picked.w, 192);
    CHECK_EQ(unset_picked.x, 304);
    CHECK_EQ(unset_picked.h, 106);
    const PickerRect unset_gps = radioPickerFitRect(800, 26, 456, 2, 128, 147);
    CHECK_EQ(unset_gps.w, 192);
    CHECK_EQ(unset_gps.x, 304);
    CHECK_EQ(unset_gps.h, 106);
}

void testMapWidthSteadyAcrossGpsStatuses() {
    printf("test  Map pop-up width is identical for every live statusShortText output\n");
    using namespace om::ui;
    MetaWidths meta;
    const bool loaded = meta.load("../../main/fonts/sans_meta12.bin");
    CHECK(loaded);
    if (!loaded) return;

    // The Map measures the GPS row with the widest real statusShortText candidate, whatever the live status.
    char fit[kPosSourceGpsStatusBuf];
    posSourceWidestGpsStatusText(fit, sizeof(fit),
                                 [&meta](const char* text) { return meta.width(text); });
    CHECK_STR(fit, "3D fix, 255 sats");
    CHECK_EQ(meta.width(fit), 95);

    char picked_set[40];
    char picked_unset[40];
    posSourcePickedValueText(picked_set, sizeof(picked_set), true, 46051000, 14506000);
    posSourcePickedValueText(picked_unset, sizeof(picked_unset), false, 0, 0);
    CHECK_STR(picked_set, "46.051 N 14.506 E");
    CHECK_STR(picked_unset, "not set");
    CHECK_EQ(meta.width(picked_set), 117);
    CHECK_EQ(meta.width(picked_unset), 42);

    // Every status the ticket names, produced by core/gps::statusShortText itself.
    char        statuses[6][kPosSourceGpsStatusBuf];
    om::gps::Fix none;
    om::gps::Fix f1;
    f1.pos_valid  = true;
    f1.updated_ms = 0;
    f1.fix_type   = 3;
    f1.sats       = 1;
    om::gps::Fix f99 = f1;
    f99.sats         = 99;
    om::gps::statusShortText(statuses[0], sizeof(statuses[0]), om::gps::Source::Off, false, false, none, 0);
    om::gps::statusShortText(statuses[1], sizeof(statuses[1]), om::gps::Source::Uart, false, true, none, 0);
    om::gps::statusShortText(statuses[2], sizeof(statuses[2]), om::gps::Source::Uart, true, false, none, 0);
    om::gps::statusShortText(statuses[3], sizeof(statuses[3]), om::gps::Source::Uart, true, true, none, 0);
    om::gps::statusShortText(statuses[4], sizeof(statuses[4]), om::gps::Source::Uart, true, true, f1, 0);
    om::gps::statusShortText(statuses[5], sizeof(statuses[5]), om::gps::Source::Uart, true, true, f99, 0);
    CHECK_STR(statuses[0], "off");
    CHECK_STR(statuses[1], "pins not set");
    CHECK_STR(statuses[2], "no data");
    CHECK_STR(statuses[3], "no fix");
    CHECK_STR(statuses[4], "3D fix, 1 sats");
    CHECK_STR(statuses[5], "3D fix, 99 sats");
    CHECK(meta.width(statuses[0]) != meta.width(statuses[5]));   // the live text really changes width

    for (int s = 0; s < 6; ++s) {
        CHECK(meta.width(statuses[s]) <= meta.width(fit));
        // Same picked value (set, then not set), both current-row choices: width and centre never move.
        const PickerRect set_picked = mapPopupRect(meta, false, picked_set, statuses[s]);
        CHECK_EQ(set_picked.x, 256);
        CHECK_EQ(set_picked.w, 288);
        CHECK_EQ(set_picked.y, 188);
        CHECK_EQ(set_picked.h, 106);
        CHECK_EQ(2 * set_picked.x + set_picked.w, 800);
        const PickerRect set_gps = mapPopupRect(meta, true, picked_set, statuses[s]);
        CHECK_EQ(set_gps.x, 272);
        CHECK_EQ(set_gps.w, 256);
        CHECK_EQ(2 * set_gps.x + set_gps.w, 800);
        const PickerRect unset_picked = mapPopupRect(meta, false, picked_unset, statuses[s]);
        CHECK_EQ(unset_picked.x, 304);
        CHECK_EQ(unset_picked.w, 192);
        CHECK_EQ(2 * unset_picked.x + unset_picked.w, 800);
        const PickerRect unset_gps = mapPopupRect(meta, true, picked_unset, statuses[s]);
        CHECK_EQ(unset_gps.x, 304);
        CHECK_EQ(unset_gps.w, 192);
        CHECK_EQ(2 * unset_gps.x + unset_gps.w, 800);
    }
}

// A tiny host simulation of the Map shell state; it mirrors only the decisions main.cpp performs.
struct Sim {
    bool     open       = false;
    bool     gps_choice = false;
    int      focus      = 0;
    bool     picking    = false;
    PickDoor door       = PickDoor::None;
    bool     saved      = false;
    int      picked_writes = 0;   // SavePick writes the picked point; closing the pop-up must not
};

void press(Sim& s, tm::Key key, char ch = '\0') {
    if (s.open) {
        const PosSourceAction a = om::ui::posSourceKeyAction(key, ch, s.focus);
        switch (a) {
            case PosSourceAction::MoveUp:
                s.focus = om::ui::posSourceFocusMove(s.focus, -1);
                break;
            case PosSourceAction::MoveDown:
                s.focus = om::ui::posSourceFocusMove(s.focus, 1);
                break;
            case PosSourceAction::Close:
                s.open = false;
                break;
            case PosSourceAction::ChooseGps:
                s.open       = false;
                s.gps_choice = true;
                break;
            case PosSourceAction::ChoosePick:
                s.open    = false;
                s.picking = true;
                s.door    = om::ui::pickDoorFrom(/*from_settings=*/false);
                break;
            case PosSourceAction::None:
            default:
                break;
        }
        return;
    }
    if (s.picking) {
        const MapAction a = om::ui::mapKeyAction(/*panel_open=*/false, MapFocus::Map, false, key, ch,
                                                 /*picking=*/true);
        if (a == MapAction::SavePick) {
            s.saved = true;
            ++s.picked_writes;
            if (om::ui::pickSaveChoosesPicked(s.door)) s.gps_choice = false;
            s.picking = false;
            s.door    = PickDoor::None;
        } else if (a == MapAction::CancelPick) {
            if (om::ui::pickCancelChoosesPicked(s.door)) s.gps_choice = false;   // never true
            s.picking = false;
            s.door    = PickDoor::None;
        }
        return;
    }
    const MapAction a = om::ui::mapKeyAction(/*panel_open=*/false, MapFocus::Map, false, key, ch);
    if (a == MapAction::SetMyPosition) {
        s.open  = true;
        s.focus = om::ui::posSourceInitialFocus(s.gps_choice);
    }
}

void testKeyFlow() {
    printf("test  p -> popup, g GPS, p/P close unchanged, Down+Enter pick, Esc no change\n");
    // p opens the pop-up, not pick mode; the current row (Picked) starts focused.
    {
        Sim s;
        press(s, tm::Key::Char, 'p');
        CHECK(s.open);
        CHECK(!s.picking);
        CHECK(!s.gps_choice);
        CHECK_EQ(s.focus, 1);   // Picked is current -> "Pick on map"
    }
    // 'g' chooses GPS at once ('G' too).
    {
        Sim s;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Char, 'g');
        CHECK(!s.open);
        CHECK(s.gps_choice);
        CHECK(!s.picking);
        Sim u;
        press(u, tm::Key::Char, 'p');
        press(u, tm::Key::Char, 'G');
        CHECK(!u.open);
        CHECK(u.gps_choice);
    }
    // S553-A: pressing 'p' again (or 'P') while open closes it exactly like Esc: no pick mode, no source
    // change, no saved point, no door.
    for (bool gps0 : {false, true}) {
        for (char close_ch : {'p', 'P'}) {
            Sim s;
            s.gps_choice = gps0;
            press(s, tm::Key::Char, 'p');
            CHECK(s.open);
            const int focus_before = s.focus;
            press(s, tm::Key::Char, close_ch);
            CHECK(!s.open);
            CHECK(!s.picking);
            CHECK_EQ(s.gps_choice, gps0);
            CHECK_EQ(s.focus, focus_before);
            CHECK(!s.saved);
            CHECK_EQ(s.picked_writes, 0);
            CHECK_EQ((int)s.door, (int)PickDoor::None);
        }
    }
    // Up/Down/Enter choose the focused row: GPS, then Pick on map from the 'p' door.
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Down);
        CHECK_EQ(s.focus, 1);
        press(s, tm::Key::Down);   // clamp
        CHECK_EQ(s.focus, 1);
        press(s, tm::Key::Up);
        CHECK_EQ(s.focus, 0);
        press(s, tm::Key::Enter);  // GPS row
        CHECK(!s.open);
        CHECK(s.gps_choice);
        CHECK(!s.picking);
    }
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        CHECK_EQ(s.focus, 0);
        press(s, tm::Key::Down);
        press(s, tm::Key::Enter);  // Pick on map row
        CHECK(!s.open);
        CHECK(s.picking);
        CHECK_EQ((int)s.door, (int)PickDoor::MapP);
    }
    // Esc closes with no change to the source and no pick.
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Down);
        press(s, tm::Key::Esc);
        CHECK(!s.open);
        CHECK(s.gps_choice);
        CHECK(!s.picking);
        CHECK(!s.saved);
        CHECK_EQ((int)s.door, (int)PickDoor::None);

        Sim t;
        t.gps_choice = false;
        press(t, tm::Key::Char, 'p');
        press(t, tm::Key::Esc);
        CHECK(!t.open);
        CHECK(!t.gps_choice);
    }
}

void testPickDoorRules() {
    printf("test  SavePick / CancelPick and the pick door rule\n");
    // SavePick from the 'p' pop-up (Down + Enter into Pick on map) switches pos_choice to Picked.
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Down);
        press(s, tm::Key::Enter);   // pick mode from the pop-up
        CHECK(s.picking);
        press(s, tm::Key::Enter);
        CHECK(s.saved);
        CHECK_EQ(s.picked_writes, 1);
        CHECK(!s.gps_choice);
        CHECK(!s.picking);
        CHECK_EQ((int)s.door, (int)PickDoor::None);
    }
    // SavePick from the Settings door keeps pos_choice exactly as it was (GPS stays GPS).
    {
        Sim s;
        s.gps_choice = true;
        s.picking    = true;
        s.door       = om::ui::pickDoorFrom(/*from_settings=*/true);
        CHECK_EQ((int)s.door, (int)PickDoor::Settings);
        press(s, tm::Key::Enter);
        CHECK(s.saved);
        CHECK(s.gps_choice);
        CHECK(!s.picking);
        CHECK_EQ((int)s.door, (int)PickDoor::None);
    }
    // CancelPick changes neither the point nor the source, from either door.
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Down);
        press(s, tm::Key::Enter);
        CHECK(s.picking);
        press(s, tm::Key::Esc);
        CHECK(!s.picking);
        CHECK(!s.saved);
        CHECK_EQ(s.picked_writes, 0);
        CHECK(s.gps_choice);
        CHECK_EQ((int)s.door, (int)PickDoor::None);

        Sim t;
        t.gps_choice = true;
        t.picking    = true;
        t.door       = PickDoor::Settings;
        press(t, tm::Key::Esc);
        CHECK(!t.picking);
        CHECK(!t.saved);
        CHECK(t.gps_choice);
        CHECK_EQ((int)t.door, (int)PickDoor::None);
    }
    CHECK(om::ui::pickSaveChoosesPicked(PickDoor::MapP));
    CHECK(!om::ui::pickSaveChoosesPicked(PickDoor::Settings));
    CHECK(!om::ui::pickSaveChoosesPicked(PickDoor::None));
    CHECK(!om::ui::pickCancelChoosesPicked(PickDoor::MapP));
    CHECK(!om::ui::pickCancelChoosesPicked(PickDoor::Settings));
}

void testArmedSavePickFromPopup() {
    printf("test  ARMED: SavePick from the 'p' pop-up selects Picked\n");
    const bool got = om::ui::pickSaveChoosesPicked(PickDoor::MapP);
    printf("  armed  SavePick from popup: got %d (old rule removed: 0), want 1\n", (int)got);
    CHECK(got);
    // Armed simulation: without the rule the just-picked point would be overridden by a fresh GPS fix.
    Sim s;
    s.gps_choice = true;
    s.picking    = true;
    s.door       = PickDoor::MapP;
    press(s, tm::Key::Enter);
    printf("  armed  after SavePick from popup: gps_choice=%d, want 0 (Picked)\n", (int)s.gps_choice);
    CHECK(!s.gps_choice);
}

void testArmedPClosesPopup() {
    printf("test  ARMED: 'p'/'P' in the open pop-up closes and never enters pick mode\n");
    const PosSourceAction ap = om::ui::posSourceKeyAction(tm::Key::Char, 'p', 1);
    const PosSourceAction aP = om::ui::posSourceKeyAction(tm::Key::Char, 'P', 0);
    printf("  armed  'p' action: got %d, want Close %d (old ChoosePick is %d)\n", (int)ap,
           (int)PosSourceAction::Close, (int)PosSourceAction::ChoosePick);
    CHECK(ap == PosSourceAction::Close);
    CHECK(aP == PosSourceAction::Close);
    // Armed simulation: p opens the pop-up on Pick on map (current/focused), then p again must close it
    // without starting a pick or touching the source/saved point.
    Sim s;
    s.gps_choice = true;
    press(s, tm::Key::Char, 'p');
    press(s, tm::Key::Down);
    press(s, tm::Key::Char, 'p');
    printf("  armed  after second 'p': open=%d picking=%d door=%d saved=%d gps_choice=%d, want 0 0 0 0 1\n",
           (int)s.open, (int)s.picking, (int)s.door, (int)s.saved, (int)s.gps_choice);
    CHECK(!s.open);
    CHECK(!s.picking);
    CHECK_EQ((int)s.door, (int)PickDoor::None);
    CHECK(!s.saved);
    CHECK_EQ(s.picked_writes, 0);
    CHECK(s.gps_choice);
}

}  // namespace

int main() {
    testRowModelAndValues();
    testMapPKey();
    testPanelGeometry();
    testMapWidthSteadyAcrossGpsStatuses();
    testKeyFlow();
    testPickDoorRules();
    testArmedSavePickFromPopup();
    testArmedPClosesPopup();
    if (g_failures == 0) {
        printf("test_pos_source_pick: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_pos_source_pick: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
