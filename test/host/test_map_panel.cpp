// SPDX-License-Identifier: MIT
// S527 rA: the Map panel's NODES tab, pinned on the host.
//   * the order: heard THIS boot only, newest boot_heard_ms first (no-position rows included);
//   * the selection follows a node's KEY when a newer node inserts above it;
//   * the age words the ticket asked for: "now", "45 s", "3 min", "2 h";
//   * Enter's rows: a repeater gets Ping + Manage, another type gets Show on map only with a position.
#include <stdio.h>
#include <string.h>

#include "map_panel.h"
#include "mc_store.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
            return;                                                       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                       \
    do {                                                                          \
        ++g_checks;                                                               \
        const long g_ = (long)(got), w_ = (long)(want);                           \
        if (g_ != w_) {                                                           \
            ++g_failures;                                                         \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                          \
            return;                                                               \
        }                                                                         \
    } while (0)

#define CHECK_STR(got, want)                                                      \
    do {                                                                          \
        ++g_checks;                                                               \
        if (strcmp((got), (want)) != 0) {                                         \
            ++g_failures;                                                         \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                       \
            return;                                                               \
        }                                                                         \
    } while (0)

om::mc::Contact make(uint8_t id, uint32_t boot_ms, bool positioned) {
    om::mc::Contact c;
    c.pub[0]        = id;
    c.name[0]       = (char)('A' + (id % 26));
    c.name[1]       = '\0';
    c.type          = 1;
    c.boot_heard_ms = boot_ms;
    c.has_position  = positioned;
    if (positioned) {
        c.lat_e6 = 46000000;
        c.lon_e6 = 14000000;
    }
    return c;
}

// 1. Newest boot_heard_ms first; a never-heard row is absent; a row with no position is still listed.
void testOrder() {
    om::mc::ContactStore s;
    s.count = 4;
    s.c[0]  = make(1, 5000, true);    // A, older
    s.c[1]  = make(2, 0, true);       // B, never heard this boot
    s.c[2]  = make(3, 9000, false);   // C, newest, NO POSITION
    s.c[3]  = make(4, 5000, true);    // D, same millis as A: store order breaks the tie

    int    order[om::mc::kMaxNodes];
    size_t n = om::mc::contactsBootHeardOrder(s, order, om::mc::kMaxNodes);
    CHECK_EQ(n, 3);
    CHECK_EQ(order[0], 2);
    CHECK_EQ(order[1], 0);
    CHECK_EQ(order[2], 3);
    CHECK_EQ(om::mc::contactsBootHeardCount(s), 3);

    // A never-heard row stays out even when max_out is larger than the heard count.
    CHECK_EQ(om::mc::contactsBootHeardCount(s), 3);
}

// 2. The box follows the node's KEY: a newer node arriving above it moves the index, never the selection.
void testSelectionFollowsKey() {
    om::mc::ContactStore s;
    s.count = 3;
    s.c[0]  = make(1, 5000, true);    // A
    s.c[1]  = make(2, 7000, true);    // B
    s.c[2]  = make(3, 9000, false);   // C
    int order[om::mc::kMaxNodes];
    int n = (int)om::mc::contactsBootHeardOrder(s, order, om::mc::kMaxNodes);
    CHECK_EQ(n, 3);
    CHECK_EQ(om::ui::mapNodeSelIndexForKey(s, order, n, s.c[0].pub), 2);

    // A newer node arrives. The old index would still say 2; the key now says 3.
    s.c[3] = make(4, 12000, false);
    s.count = 4;
    n = (int)om::mc::contactsBootHeardOrder(s, order, om::mc::kMaxNodes);
    CHECK_EQ(n, 4);
    CHECK_EQ(order[0], 3);
    CHECK_EQ(om::ui::mapNodeSelIndexForKey(s, order, n, s.c[0].pub), 3);

    // The node leaving the table falls to "nothing selected", never to the row that took its slot.
    s.c[0] = s.c[3];
    s.count = 3;
    n = (int)om::mc::contactsBootHeardOrder(s, order, om::mc::kMaxNodes);
    uint8_t gone[32] = {0};
    gone[0] = 1;
    CHECK_EQ(om::ui::mapNodeSelIndexForKey(s, order, n, gone), -1);
}

// 3. The exact age words.
void testAgeText() {
    char out[16];
    om::ui::mapNodeAgeText(1000, 1000, out, sizeof(out));
    CHECK_STR(out, "now");
    om::ui::mapNodeAgeText(46000, 1000, out, sizeof(out));
    CHECK_STR(out, "45 s");
    om::ui::mapNodeAgeText(181000, 1000, out, sizeof(out));
    CHECK_STR(out, "3 min");
    om::ui::mapNodeAgeText(7201000, 1000, out, sizeof(out));
    CHECK_STR(out, "2 h");
    // A 0 boot value reads "now" rather than a 49-day age.
    om::ui::mapNodeAgeText(7201000, 0, out, sizeof(out));
    CHECK_STR(out, "now");
}

// 4. The NODES row's Enter menu.
void testMenuRows() {
    om::ui::RxMenuRow rows[om::ui::kMaxRxMenuRows];
    CHECK_EQ(om::ui::nodeMapMenuRows(2, true, rows, om::ui::kMaxRxMenuRows), 2);
    CHECK_EQ((int)rows[0].action, (int)om::ui::RxMenuAction::Ping);
    CHECK_STR(rows[0].label, "Ping");
    CHECK_EQ((int)rows[1].action, (int)om::ui::RxMenuAction::Manage);
    CHECK_STR(rows[1].label, "Manage");

    CHECK_EQ(om::ui::nodeMapMenuRows(1, true, rows, om::ui::kMaxRxMenuRows), 1);
    CHECK_EQ((int)rows[0].action, (int)om::ui::RxMenuAction::ShowOnMap);
    CHECK_STR(rows[0].label, "Show on map");
    CHECK_EQ(om::ui::nodeMapMenuRows(1, false, rows, om::ui::kMaxRxMenuRows), 0);
}

}  // namespace

// 5. S527 v108 (Claude): the two extra "heard this boot" sources mark ONLY a unique match.
void testHeardByNameAndHash() {
    om::mc::ContactStore s;
    s.count = 4;
    s.c[0] = make(0x11, 0, true);  snprintf(s.c[0].name, sizeof(s.c[0].name), "ERA-3");
    s.c[1] = make(0x22, 0, true);  snprintf(s.c[1].name, sizeof(s.c[1].name), "Twin");
    s.c[2] = make(0x33, 0, true);  snprintf(s.c[2].name, sizeof(s.c[2].name), "Twin");
    s.c[3] = make(0x44, 0, true);  snprintf(s.c[3].name, sizeof(s.c[3].name), "RPT");
    // Channel sender by name: one exact match is marked; a shared name marks neither; an unknown name nothing.
    CHECK(om::mc::contactsNoteBootHeardByName(s, "ERA-3", 7000));
    CHECK_EQ(s.c[0].boot_heard_ms, 7000);
    CHECK(!om::mc::contactsNoteBootHeardByName(s, "Twin", 7000));
    CHECK_EQ(s.c[1].boot_heard_ms, 0);
    CHECK_EQ(s.c[2].boot_heard_ms, 0);
    CHECK(!om::mc::contactsNoteBootHeardByName(s, "ERA", 7000));   // a prefix is not the name
    CHECK(!om::mc::contactsNoteBootHeardByName(s, "", 7000));

    // Path hop by hash: repeaters (type 2) only, unique only.
    s.c[3].type = 2;                       // RPT, key 0x44..
    s.c[1].type = 2; s.c[1].pub[1] = 0xAA; // Twin #1, key 0x22 AA
    s.c[2].type = 2; s.c[2].pub[0] = 0x22; s.c[2].pub[1] = 0xBB;   // key 0x22 BB: shares the first byte
    const uint8_t h44[1] = {0x44};
    CHECK(om::mc::contactsNoteBootHeardRepeaterHash(s, h44, 1, 8000));
    CHECK_EQ(s.c[3].boot_heard_ms, 8000);
    const uint8_t h22[1] = {0x22};
    CHECK(!om::mc::contactsNoteBootHeardRepeaterHash(s, h22, 1, 8000));   // two repeaters start 0x22
    CHECK_EQ(s.c[1].boot_heard_ms, 0);
    CHECK_EQ(s.c[2].boot_heard_ms, 0);
    const uint8_t h22bb[2] = {0x22, 0xBB};
    CHECK(om::mc::contactsNoteBootHeardRepeaterHash(s, h22bb, 2, 8100));  // two bytes tell them apart
    CHECK_EQ(s.c[2].boot_heard_ms, 8100);
    CHECK_EQ(s.c[1].boot_heard_ms, 0);
    const uint8_t h11[1] = {0x11};
    CHECK(!om::mc::contactsNoteBootHeardRepeaterHash(s, h11, 1, 8000));   // ERA-3 is a client, never a hop
    CHECK_EQ(s.c[0].boot_heard_ms, 7000);
    // A just-heard node at millis 0 must not look unheard.
    s.c[3].boot_heard_ms = 0;
    CHECK(om::mc::contactsNoteBootHeardRepeaterHash(s, h44, 1, 0));
    CHECK_EQ(s.c[3].boot_heard_ms, 1);
}

// 6. S530 round O (O4): the HEARD tab's real "nothing selected" state. The FIRST and SECOND checks are
// ARMED: on v128 Up on the top row only clamped (sel stayed 0 and a path stayed drawn), so a rule that
// expects valid == false there fails on the old code.
void testHeardSelectionStep() {
    using om::ui::MapHeardSel;
    const int rows = 8;
    const int n    = 13;

    // Nothing selected: Down picks the NEWEST row, and so does Up (the S526 rA rule kept).
    MapHeardSel r = om::ui::mapHeardSelStep(false, 0, 0, n, rows, 1);
    CHECK(r.valid);
    CHECK_EQ(r.sel, 0);
    r = om::ui::mapHeardSelStep(false, 0, 0, n, rows, -1);
    CHECK(r.valid);
    CHECK_EQ(r.sel, 0);

    // A real selection moves one row per press.
    r = om::ui::mapHeardSelStep(true, 0, 0, n, rows, 1);
    CHECK(r.valid);
    CHECK_EQ(r.sel, 1);
    r = om::ui::mapHeardSelStep(true, 1, 0, n, rows, -1);
    CHECK(r.valid);
    CHECK_EQ(r.sel, 0);

    // ARMED: Up on the TOP row = nothing selected again, and the list is at the top.
    r = om::ui::mapHeardSelStep(true, 0, 5, n, rows, -1);
    CHECK(!r.valid);
    CHECK_EQ(r.sel, 0);
    CHECK_EQ(r.scroll, 0);

    // Down on the last row clamps (no wrap), and the list scrolls to keep it visible.
    r = om::ui::mapHeardSelStep(true, n - 1, 0, n, rows, 1);
    CHECK(r.valid);
    CHECK_EQ(r.sel, n - 1);
    r = om::ui::mapHeardSelStep(true, rows - 1, 0, n, rows, 1);
    CHECK_EQ(r.sel, rows);
    CHECK_EQ(r.scroll, 1);
    // Moving up inside the window keeps the scroll until the selection leaves it.
    r = om::ui::mapHeardSelStep(true, rows, 1, n, rows, -1);
    CHECK_EQ(r.sel, rows - 1);
    CHECK_EQ(r.scroll, 1);
    r = om::ui::mapHeardSelStep(true, 1, 1, n, rows, -1);
    CHECK_EQ(r.sel, 0);
    CHECK_EQ(r.scroll, 0);

    // An empty list can never select anything.
    r = om::ui::mapHeardSelStep(false, 0, 0, 0, rows, 1);
    CHECK(!r.valid);
    r = om::ui::mapHeardSelStep(true, 3, 3, 0, rows, -1);
    CHECK(!r.valid);
}

int main() {
    testOrder();
    testSelectionFollowsKey();
    testAgeText();
    testMenuRows();
    testHeardByNameAndHash();
    testHeardSelectionStep();
    if (g_failures == 0) {
        printf("test_map_panel: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_map_panel: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
