// SPDX-License-Identifier: MIT
// S552-Q: the Map's 'p' Position source pop-up (core/pos_source_pick.h + core/map_focus.h + core/gps.h).
//
// Pins the key flow Filip asked for: 'p' opens the source pop-up (not pick mode); row 0 GPS, row 1 Pick
// on map, the current pos_choice marked and focused; Up/Down/Enter; Esc no change; 'g' GPS at once;
// 'p' 'p' the old pick flow at once. Also pins the pick door rule: SavePick from the pop-up selects
// Picked, SavePick from the Settings door leaves pos_choice alone, CancelPick changes neither. The
// armed check fails if the SavePick-from-popup rule is removed.
#include <stdio.h>
#include <string.h>

#include "gps.h"
#include "map_focus.h"
#include "pos_source_pick.h"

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
using om::ui::PickDoor;
using om::ui::PosSourceAction;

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

// A tiny host simulation of the Map shell state; it mirrors only the decisions main.cpp performs.
struct Sim {
    bool     open       = false;
    bool     gps_choice = false;
    int      focus      = 0;
    bool     picking    = false;
    PickDoor door       = PickDoor::None;
    bool     saved      = false;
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
    printf("test  p -> popup, g, p p, Up/Down/Enter, Esc no change\n");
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
    // 'p' 'p' is yesterday's pick flow; it enters pick mode and the door is the Map's 'p' pop-up.
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        CHECK(s.open);
        CHECK_EQ(s.focus, 0);   // GPS is current
        press(s, tm::Key::Char, 'p');
        CHECK(!s.open);
        CHECK(s.picking);
        CHECK_EQ((int)s.door, (int)PickDoor::MapP);
        CHECK(s.gps_choice);    // nothing changes until Enter saves
    }
    // Up/Down/Enter choose the focused row.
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
    // SavePick from the 'p' pop-up switches pos_choice to Picked (gps_choice=false).
    {
        Sim s;
        s.gps_choice = true;
        press(s, tm::Key::Char, 'p');
        press(s, tm::Key::Char, 'p');   // pick mode from the pop-up
        CHECK(s.picking);
        press(s, tm::Key::Enter);
        CHECK(s.saved);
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
        press(s, tm::Key::Char, 'p');
        CHECK(s.picking);
        press(s, tm::Key::Esc);
        CHECK(!s.picking);
        CHECK(!s.saved);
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

}  // namespace

int main() {
    testRowModelAndValues();
    testMapPKey();
    testKeyFlow();
    testPickDoorRules();
    testArmedSavePickFromPopup();
    if (g_failures == 0) {
        printf("test_pos_source_pick: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_pos_source_pick: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
