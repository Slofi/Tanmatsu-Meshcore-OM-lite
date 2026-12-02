// SPDX-License-Identifier: MIT
// S524 round 8: the Map page's two focus places + key routing (core/map_focus.h) and the transmission
// menu / hop list / Details wording (core/rx_menu.h).
#include <stdio.h>
#include <string.h>

#include "map_focus.h"
#include "rx_log.h"   // S526 rA: rxLogIndexForFp, the resync's "nothing selected" rule
#include "rx_menu.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,        \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

bool has(const char* s, const char* part) { return s != nullptr && strstr(s, part) != nullptr; }

using om::ui::MapAction;
using om::ui::MapFocus;

MapAction act(bool open, MapFocus focus, tm::Key key, char ch = '\0') {
    return om::ui::mapKeyAction(open, focus, /*has_selection=*/false, key, ch);
}
MapAction actsel(bool open, MapFocus focus, tm::Key key, char ch = '\0') {
    return om::ui::mapKeyAction(open, focus, /*has_selection=*/true, key, ch);
}
MapAction actpick(tm::Key key, char ch = '\0') {
    return om::ui::mapKeyAction(/*panel_open=*/false, MapFocus::Map, /*has_selection=*/false, key, ch,
                                /*picking=*/true);
}

void testPanelClosed() {
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Up), MapAction::PanUp);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Down), MapAction::PanDown);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Left), MapAction::PanLeft);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Right), MapAction::PanRight);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Esc), MapAction::LeavePage);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'd'), MapAction::OpenPanel);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 't'), MapAction::ToggleTraces);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'p'), MapAction::SetMyPosition);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'l'), MapAction::ToggleNames);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, '+'), MapAction::ZoomIn);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, '-'), MapAction::ZoomOut);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Enter), MapAction::None);
}

void testMapFocus() {
    // D opened the panel on the MAP: all four arrows still pan, and Tab hands the keys to the LIST.
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Up), MapAction::PanUp);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Down), MapAction::PanDown);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Left), MapAction::PanLeft);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Right), MapAction::PanRight);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Tab), MapAction::FocusList);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Esc), MapAction::ClosePanel);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'd'), MapAction::ClosePanel);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 't'), MapAction::ToggleTraces);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'a'), MapAction::ToggleAll);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'l'), MapAction::ToggleNames);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'p'), MapAction::SetMyPosition);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, '+'), MapAction::ZoomIn);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, '-'), MapAction::ZoomOut);
    // Enter does NOT pin a path: the path follows the selection from the first moment.
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Enter), MapAction::None);
}

// S526 rA item 2: the panel opens with NOTHING selected, and Esc is one level per press.
void testNothingSelected() {
    // D opens on the MAP with fp 0; Enter does nothing anywhere without a selection.
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Enter), MapAction::None);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Enter), MapAction::None);
    // S526 review (Claude), ARMED: the LIST bar's t / l chips are live keys (v96 rA drew them but returned None).
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 't'), MapAction::ToggleTraces);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'l'), MapAction::ToggleNames);
    // S531 (Filip): 'a' (all packets) works from the LIST too (v131 returned None there).
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'a'), MapAction::ToggleAll);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'A'), MapAction::ToggleAll);
    // ARMED: Esc with NO selection closes the panel (it does not silently do nothing).
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Esc), MapAction::ClosePanel);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Esc), MapAction::ClosePanel);
    // ARMED: Esc WITH a selection clears it and keeps the panel open (ClearSelection, never ClosePanel).
    CHECK_EQ(actsel(true, MapFocus::Map, tm::Key::Esc), MapAction::ClearSelection);
    CHECK_EQ(actsel(true, MapFocus::List, tm::Key::Esc), MapAction::ClearSelection);
    // Up/Down are still SelUp/SelDown with nothing selected; main.cpp turns those into "select the newest".
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Up), MapAction::SelUp);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Down), MapAction::SelDown);
    // Enter WITH a selection still opens the menu.
    CHECK_EQ(actsel(true, MapFocus::List, tm::Key::Enter), MapAction::OpenMenu);

    // ARMED, the resync's own rule: fp 0 stays "nothing selected" whatever rows exist (the v95 bug was the
    // resync adopting row 0 on every draw), and a selection that left the ring falls to nothing selected
    // instead of to the row that slid into its slot.
    const uint32_t fps[3] = {0xAAA, 0xBBB, 0xCCC};
    CHECK_EQ(om::mc::rxLogIndexForFp(fps, 3, 0), -1);       // fp 0 is NOT row 0
    CHECK_EQ(om::mc::rxLogIndexForFp(fps, 3, 0xBBB), 1);   // follows its packet
    CHECK_EQ(om::mc::rxLogIndexForFp(fps, 3, 0xDDD), -1);  // left the ring: nothing selected
}

void testPanSteps() {
    CHECK_EQ(om::ui::mapPanStepPx(false, false), 64);   // kTilePx / 4, unchanged
    CHECK_EQ(om::ui::mapPanStepPx(true, false), 256);   // Shift x4
    CHECK_EQ(om::ui::mapPanStepPx(false, true), 8);     // Ctrl /8
    CHECK_EQ(om::ui::mapPanStepPx(true, true), 8);      // Ctrl wins: the finer step is never a surprise
}

void testListFocus() {
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Up), MapAction::SelUp);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Down), MapAction::SelDown);
    CHECK_EQ(actsel(true, MapFocus::List, tm::Key::Enter), MapAction::OpenMenu);   // S526: only WITH a selection
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Tab), MapAction::FocusMap);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Esc), MapAction::ClosePanel);   // S526: nothing selected = close
    // S527 rA: the LIST's Left/Right switch the panel tab; the MAP's still pan (checked in testMapFocus).
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Left), MapAction::TabPrev);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Right), MapAction::TabNext);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'd'), MapAction::ClosePanel);
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'p'), MapAction::None);   // the LIST owns Up/Down/Enter
}

// S526 rB: PICK MODE owns the keys. Arrows move the cross, +/- zoom, Enter saves, Esc cancels, and every
// other map key is None (the ARMED case: the old code would have toggled traces/panel/names/all while the
// user was placing a point).
void testPickMode() {
    CHECK_EQ(actpick(tm::Key::Up), MapAction::PanUp);
    CHECK_EQ(actpick(tm::Key::Down), MapAction::PanDown);
    CHECK_EQ(actpick(tm::Key::Left), MapAction::PanLeft);
    CHECK_EQ(actpick(tm::Key::Right), MapAction::PanRight);
    CHECK_EQ(actpick(tm::Key::Char, '+'), MapAction::ZoomIn);
    CHECK_EQ(actpick(tm::Key::Char, '='), MapAction::ZoomIn);
    CHECK_EQ(actpick(tm::Key::Char, '-'), MapAction::ZoomOut);
    CHECK_EQ(actpick(tm::Key::Enter), MapAction::SavePick);
    CHECK_EQ(actpick(tm::Key::Esc), MapAction::CancelPick);
    // Every other map key is ignored while picking.
    CHECK_EQ(actpick(tm::Key::Char, 't'), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Char, 'd'), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Char, 'a'), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Char, 'l'), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Char, 'p'), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Char, 'c'), MapAction::None);   // S529 N2: 'c' never shifts the crosshair
    CHECK_EQ(actpick(tm::Key::Tab), MapAction::None);
    CHECK_EQ(actpick(tm::Key::Backspace), MapAction::None);
}

// S529 N2: `c` (and `C`) = centre on My position + FOLLOW on. It works where the MAP owns the keys and nowhere
// else. ARMED: v127 returned None for 'c' on every one of these (it was not a Map key at all).
void testCentreFollowKey() {
    printf("test  c/C: centre + follow where the MAP owns the keys\n");
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'c'), MapAction::CentreFollow);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'C'), MapAction::CentreFollow);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'c'), MapAction::CentreFollow);
    CHECK_EQ(act(true, MapFocus::Map, tm::Key::Char, 'C'), MapAction::CentreFollow);
    // Armed, the v127 answer: None in both places.
    {
        const long got = static_cast<long>(act(false, MapFocus::Map, tm::Key::Char, 'c'));
        const long want = static_cast<long>(MapAction::CentreFollow);
        printf("  armed  panel closed, 'c': got %ld (v127 None=%ld), want %ld\n", got,
               (long)MapAction::None, want);
    }
    // The LIST owns Up/Down/Enter, so 'c' stays out of it (its bar does not offer it either, like 'd'/'p').
    CHECK_EQ(act(true, MapFocus::List, tm::Key::Char, 'c'), MapAction::None);
    // Unchanged neighbours: 'd' still opens/closes, '-' still zooms.
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, 'd'), MapAction::OpenPanel);
    CHECK_EQ(act(false, MapFocus::Map, tm::Key::Char, '-'), MapAction::ZoomOut);
}

// S529 N2: FOLLOW's five transitions, each a pure decision (core/map_focus.h::mapFollow*).
void testFollowTransitions() {
    printf("test  follow: c centres, pan drops it, zoom keeps it about My position, unset turns it off\n");
    using om::ui::MapFollow;
    // 'c' with a position: centre now, FOLLOW on.
    {
        const MapFollow d = om::ui::mapFollowCentre(true);
        printf("  armed  'c' with a position: got follow=%d centre=%d, want follow=1 centre=1\n", (int)d.follow,
               (int)d.centre);
        CHECK(d.follow);
        CHECK(d.centre);
        CHECK(!d.notice_unset);
    }
    // 'c' with NO position: nothing moves, FOLLOW stays OFF, and the caller says why.
    {
        const MapFollow d = om::ui::mapFollowCentre(false);
        printf("  armed  'c' unset: got follow=%d centre=%d notice=%d, want 0/0/1\n", (int)d.follow, (int)d.centre,
               (int)d.notice_unset);
        CHECK(!d.follow);
        CHECK(!d.centre);
        CHECK(d.notice_unset);
    }
    // Pan: FOLLOW off, no re-centre (whatever it was).
    CHECK(!om::ui::mapFollowPan().follow);
    CHECK(!om::ui::mapFollowPan().centre);
    // Zoom keeps FOLLOW and re-centres on My position at the NEW zoom.
    {
        const MapFollow d = om::ui::mapFollowZoom(true, true);
        CHECK(d.follow);
        CHECK(d.centre);
        // A zoom with FOLLOW OFF only zooms: about the screen centre, as it always did.
        const MapFollow off = om::ui::mapFollowZoom(false, true);
        CHECK(!off.follow);
        CHECK(!off.centre);
        // A zoom with no My position cannot be about one: FOLLOW goes off rather than pretending.
        const MapFollow gone = om::ui::mapFollowZoom(true, false);
        CHECK(!gone.follow);
        CHECK(!gone.centre);
    }
    // A position change while FOLLOW is on: re-centre, keep following.
    {
        const MapFollow d = om::ui::mapFollowPosition(true, true, true);
        printf("  armed  position changed: got centre=%d, want 1\n", (int)d.centre);
        CHECK(d.follow);
        CHECK(d.centre);
        // Nothing moved: no re-centre (a redraw must not steal the view back).
        const MapFollow same = om::ui::mapFollowPosition(true, true, false);
        CHECK(same.follow);
        CHECK(!same.centre);
        // FOLLOW off: a change moves nothing (the user's own view wins until 'c').
        const MapFollow off = om::ui::mapFollowPosition(false, true, true);
        CHECK(!off.follow);
        CHECK(!off.centre);
        // Cleared while following: FOLLOW goes off, the view stays where it is.
        const MapFollow cleared = om::ui::mapFollowPosition(true, false, true);
        CHECK(!cleared.follow);
        CHECK(!cleared.centre);
        CHECK(!cleared.notice_unset);   // the notice belongs to the 'c' key, not to a background change
    }
}

void testMenuRows() {
    om::ui::RxMenuRow rows[om::ui::kMaxRxMenuRows];
    CHECK_EQ(om::ui::rxMenuRows(true, rows, om::ui::kMaxRxMenuRows), 3);
    CHECK_EQ((int)rows[0].action, (int)om::ui::RxMenuAction::CentreSender);
    CHECK(!rows[0].dim);
    CHECK_EQ(strcmp(rows[0].label, "Centre on sender"), 0);
    CHECK_EQ(strcmp(rows[1].label, "Hop list"), 0);
    CHECK_EQ(strcmp(rows[2].label, "Details"), 0);

    CHECK_EQ(om::ui::rxMenuRows(false, rows, om::ui::kMaxRxMenuRows), 3);
    CHECK(rows[0].dim);
    CHECK_EQ(strcmp(rows[0].value, "position unknown"), 0);
}

void testDirectHopList() {
    om::ui::RxHopPath p;
    om::ui::RxSheetLine out[om::ui::kRxSheetMaxRows];
    CHECK_EQ(om::ui::rxHopSheetLines(p, out, om::ui::kRxSheetMaxRows), 1);
    CHECK_EQ(strcmp(out[0].label, "Direct, no repeaters"), 0);
    CHECK_EQ(out[0].value[0], '\0');
}

void testHopListOrderAndDistances() {
    om::ui::RxHopPath p;
    p.count = 2;
    // RECEIVED order: hop[0] is nearest us, hop[1] is nearest the sender.
    p.hop[0].len     = 2;
    p.hop[0].hash[0] = 0xAA;
    p.hop[0].hash[1] = 0xBB;
    p.hop[0].matches = 1;
    snprintf(p.hop[0].name, sizeof(p.hop[0].name), "NearUs");
    p.hop[0].positioned = true;
    p.hop[0].lat_e6     = 46050000;
    p.hop[0].lon_e6     = 14500000;

    p.hop[1].len     = 1;
    p.hop[1].hash[0] = 0xCC;
    p.hop[1].matches = 1;
    snprintf(p.hop[1].name, sizeof(p.hop[1].name), "NearSender");
    p.hop[1].positioned = true;
    p.hop[1].lat_e6     = 46150000;
    p.hop[1].lon_e6     = 14600000;

    p.sender_positioned = true;
    p.sender_lat_e6     = 46250000;
    p.sender_lon_e6     = 14700000;

    om::ui::RxSheetLine out[om::ui::kRxSheetMaxRows];
    const int n = om::ui::rxHopSheetLines(p, out, om::ui::kRxSheetMaxRows);
    CHECK_EQ(n, 2);
    // Nearest sender FIRST: hop[1] (CC, NearSender), then hop[0] (AABB, NearUs).
    CHECK(has(out[0].label, "1 cc NearSender"));
    CHECK(has(out[0].value, "km"));            // sender and this hop are both placed
    CHECK(has(out[1].label, "2 aabb NearUs"));
    CHECK(has(out[1].value, "km"));            // both hops are placed
}

void testHopHonesty() {
    om::ui::RxHopPath p;
    p.count = 2;
    // Two matching keys: a name would be a guess.
    p.hop[0].len     = 1;
    p.hop[0].hash[0] = 0x11;
    p.hop[0].matches = 2;
    // No matching key and no position.
    p.hop[1].len     = 1;
    p.hop[1].hash[0] = 0x22;
    p.hop[1].matches = 0;
    om::ui::RxSheetLine out[om::ui::kRxSheetMaxRows];
    CHECK_EQ(om::ui::rxHopSheetLines(p, out, om::ui::kRxSheetMaxRows), 2);
    CHECK(has(out[0].label, "1 22 unknown"));
    CHECK_EQ(strcmp(out[0].value, "no position"), 0);
    CHECK(has(out[1].label, "2 11 2 matches"));
    CHECK_EQ(strcmp(out[1].value, "no position"), 0);
    CHECK(!has(out[1].value, "km"));          // nothing is invented between two unknown ends
}

void testDetails() {
    om::ui::RxDetailInfo d;
    d.type       = meshcore::kTypeAdvert;
    snprintf(d.heard, sizeof(d.heard), "12:34:56");
    d.hops       = 0;
    d.hash_size  = 0;
    d.signal_dbm = -98;
    d.copies     = 3;
    d.route      = 3;   // direct
    om::ui::RxSheetLine out[om::ui::kRxSheetMaxRows];
    const int n = om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows);
    CHECK_EQ(n, 8);
    CHECK_EQ(strcmp(out[0].label, "Type"), 0);
    CHECK_EQ(strcmp(out[0].value, "ADV advert"), 0);
    CHECK_EQ(strcmp(out[1].label, "Heard at"), 0);
    CHECK_EQ(strcmp(out[1].value, "12:34:56"), 0);
    CHECK_EQ(strcmp(out[2].label, "From"), 0);
    CHECK_EQ(strcmp(out[2].value, "unknown"), 0);
    CHECK_EQ(strcmp(out[3].value, "Direct"), 0);
    CHECK_EQ(strcmp(out[4].value, "unknown"), 0);
    CHECK_EQ(strcmp(out[5].value, "-98 dBm"), 0);
    CHECK_EQ(strcmp(out[6].value, "3"), 0);
    CHECK_EQ(strcmp(out[7].value, "direct"), 0);

    d.hops  = 0;
    d.route = 2;   // scoped flood
    d.hash_size = 2;
    CHECK_EQ(om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows), 8);
    // S526 v100: 0 hops is "Direct" whatever the route (armed: v99 said "Flood" here); the Route row keeps it.
    CHECK_EQ(strcmp(out[3].value, "Direct"), 0);
    CHECK_EQ(strcmp(out[4].value, "2B"), 0);
    CHECK_EQ(strcmp(out[7].value, "scoped flood"), 0);

    d.hops  = 3;
    d.route = 1;
    CHECK_EQ(om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows), 8);
    CHECK_EQ(strcmp(out[3].value, "3 hops"), 0);
    // S526 v100: a path only partly on the map says how much of it is.
    d.hops = 4; d.placed = 3;
    CHECK_EQ(om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows), 8);
    CHECK_EQ(strcmp(out[3].value, "4, 3 on the map"), 0);
    d.placed = 4;
    CHECK_EQ(om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows), 8);
    CHECK_EQ(strcmp(out[3].value, "4 hops"), 0);
    // S528 (Filip: "just leave it empty"): a 0 signal is no reading, so the sheet has no Signal row at all.
    d.signal_dbm = 0;
    {
        const int n0 = om::ui::rxDetailSheetLines(d, out, om::ui::kRxSheetMaxRows);
        CHECK_EQ(n0, 7);
        for (int i = 0; i < n0; ++i) CHECK(strcmp(out[i].label, "Signal") != 0);
        CHECK_EQ(strcmp(out[5].label, "Copies heard"), 0);
    }
    d.signal_dbm = -98;

    // S526 v100: the HEARD row's marks (Filip: capital H, "DIR" for 0 hops, clear copies).
    char b[16];
    om::ui::rxHopBadge(0, 0, b, sizeof(b));  CHECK_EQ(strcmp(b, "DIR"), 0);
    om::ui::rxHopBadge(3, 3, b, sizeof(b));  CHECK_EQ(strcmp(b, "3H"), 0);    // armed: v99 drew "3h"
    om::ui::rxHopBadge(4, 3, b, sizeof(b));  CHECK_EQ(strcmp(b, "3/4H"), 0);
    om::ui::rxHopBadge(4, -1, b, sizeof(b)); CHECK_EQ(strcmp(b, "0/4H"), 0);
    om::ui::rxCopiesMark(1, b, sizeof(b));   CHECK_EQ(strcmp(b, ""), 0);
    om::ui::rxCopiesMark(3, b, sizeof(b));   CHECK_EQ(strcmp(b, "\xC3\x97" "3"), 0);   // armed: v99 drew "+2"
}

}  // namespace

int main() {
    testPanelClosed();
    testNothingSelected();
    testPanSteps();
    testMapFocus();
    testListFocus();
    testPickMode();
    testCentreFollowKey();
    testFollowTransitions();
    testMenuRows();
    testDirectHopList();
    testHopListOrderAndDistances();
    testHopHonesty();
    testDetails();
    if (g_failures == 0) printf("map_focus: %d checks OK\n", g_checks);
    return g_failures == 0 ? 0 : 1;
}
