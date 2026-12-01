// SPDX-License-Identifier: MIT
// Host test S529 M3: the Super key's emoji picker.
//
// ARMED: the grid moves, the row-end / Tab category switch, the RAM-only recent strip and insert-at-caret
// are checks that FAIL on the old tree (there was no picker at all). The group order/counts come from the
// L2's own firmware/src/ui/emoji_picker.cpp, compiled into this test, so a drift in that list is a red test.
#include <stdio.h>
#include <string.h>

#include "emoji_picker.h"
#include "text_edit.h"

using namespace om;

static int g_fail = 0;

#define CHECK(cond)                                            \
    do {                                                       \
        if (!(cond)) {                                         \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                          \
        }                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const long long va = (long long)(a), vb = (long long)(b);                          \
        if (va != vb) {                                                                    \
            printf("FAIL %s:%d  %s == %s (got %lld, want %lld)\n", __FILE__, __LINE__, #a, \
                   #b, va, vb);                                                              \
            ++g_fail;                                                                      \
        }                                                                                  \
    } while (0)

static void testGroups() {
    // The L2 picker's five pages, in its order, with its own counts (emoji_picker.cpp:16-49).
    static const char* names[] = {"faces", "hands", "hearts", "objects", "symbols"};
    static const int   counts[] = {40, 24, 20, 18, 18};
    CHECK_EQ(emoji::kGroupCount, 5);
    for (int i = 0; i < emoji::kGroupCount; ++i) {
        CHECK(strcmp(emoji::groupName(i), names[i]) == 0);
        int n = 0;
        const uint32_t* cps = emoji::groupCodes(i, &n);
        CHECK(cps != nullptr);
        CHECK_EQ(n, counts[i]);
        if (cps != nullptr && n > 0) CHECK(cps[0] != 0);
    }
    int n = -1;
    CHECK(emoji::groupCodes(99, &n) == nullptr);
    CHECK_EQ(n, 0);
}

static void testGrid() {
    emoji::Picker p;
    p.setGrid(6, 3);
    p.reset();
    CHECK(p.open);
    CHECK_EQ(p.group, 0);
    CHECK_EQ(p.focus, 0);
    CHECK_EQ(p.focusedCodePoint(), 0x1F600);   // the L2 faces list starts with grinning

    p.move(1, 0);
    CHECK_EQ(p.focus, 1);
    p.move(0, 1);
    CHECK_EQ(p.focus, 7);                      // one row down = +cols
    p.move(0, -1);
    CHECK_EQ(p.focus, 1);
    p.move(0, -1);                             // top row, no recent yet: stays
    CHECK_EQ(p.focus, 1);

    // Right from the last column of a row switches category (the L2's page order).
    p.focus = 5;
    p.move(1, 0);
    CHECK_EQ(p.group, 1);
    CHECK_EQ(p.focus, 0);
    CHECK_EQ(p.focusedCodePoint(), 0x1F44B);   // hands starts with the wave
    // Left from the first column switches back.
    p.move(-1, 0);
    CHECK_EQ(p.group, 0);
    CHECK_EQ(p.focus, 0);
    // Tab wraps forward through all five and back to faces.
    for (int i = 0; i < emoji::kGroupCount; ++i) p.nextGroup(1);
    CHECK_EQ(p.group, 0);
    p.nextGroup(-1);
    CHECK_EQ(p.group, 4);
    CHECK_EQ(p.focus, 0);

    // The last, partial row: Right from the final entry also changes category.
    p.group = 0;
    p.focus = 39;   // faces has 40 entries: the final cell (row 6, col 3)
    p.move(1, 0);
    CHECK_EQ(p.group, 1);
    CHECK_EQ(p.focus, 0);

    // Scrolling: focus the last row of 40 entries with 3 visible rows -> first row is 4 (rows 4,5,6).
    p.group = 0;
    p.focus = 39;
    p.clampAndScroll();
    CHECK_EQ(p.scrollRow, 4);
    p.focus = 0;
    p.clampAndScroll();
    CHECK_EQ(p.scrollRow, 0);
}

static void testRecentAndInsert() {
    emoji::Picker p;
    p.setGrid(13, 6);
    p.reset();
    CHECK_EQ(p.focusedCodePoint(), 0x1F600);

    char buf[32];
    memset(buf, 0, sizeof(buf));
    size_t len = 2, cursor = 1;
    memcpy(buf, "hi", 2);
    text::Edit e{buf, sizeof(buf), len, cursor};
    CHECK(p.insertAtCaret(e, sizeof(buf) - 1));
    // U+1F600 is F0 9F 98 80, inserted BETWEEN h and i; the caret follows the whole code point.
    CHECK_EQ(e.len, 6);
    CHECK_EQ(e.cursor, 5);
    CHECK(memcmp(e.buf, "h\xF0\x9F\x98\x80i", 7) == 0);
    CHECK_EQ(p.recentCount, 1);
    CHECK_EQ(p.recent[0], 0x1F600u);

    // A second insert of the same code point does not duplicate it in the recent strip.
    e.cursor = e.len;
    CHECK(p.insertAtCaret(e, sizeof(buf) - 1));
    CHECK_EQ(p.recentCount, 1);
    CHECK_EQ(p.recent[0], 0x1F600u);

    // The byte cap refuses the WHOLE emoji: one ASCII byte already in a 5-byte buffer (4 content + NUL).
    char small[5] = {'a', '\0', '\0', '\0', '\0'};
    text::Edit word{small, sizeof(small), 1, 1};
    p.group = 0;
    p.focus = 1;   // U+1F603, also 4 bytes
    CHECK(!p.insertAtCaret(word, sizeof(small) - 1));
    CHECK_EQ(word.len, 1);       // nothing was cut in
    CHECK_EQ(word.cursor, 1);
    CHECK_EQ(small[0], 'a');
    CHECK_EQ(p.recentCount, 1);  // a refused insert does not enter the recent strip

    // Recent is most-recent-first, unique and capped at 16.
    p.noteRecent(0x1F602);
    CHECK_EQ(p.recent[0], 0x1F602u);
    p.noteRecent(0x1F600);
    CHECK_EQ(p.recent[0], 0x1F600u);
    CHECK_EQ(p.recent[1], 0x1F602u);
    for (uint32_t cp = 0x1F601; cp < 0x1F611; ++cp) p.noteRecent(cp);
    CHECK_EQ(p.recentCount, emoji::kRecentMax);
    CHECK_EQ(p.recent[0], 0x1F610u);

    // Up from the grid's top row enters the recent strip; Down returns to the grid.
    p.reset();
    CHECK_EQ(p.group, 0);
    p.move(0, -1);
    CHECK(p.inRecent());
    CHECK_EQ(p.recentFocus, 0);
    CHECK_EQ(p.focusedCodePoint(), p.recent[0]);
    p.move(1, 0);
    CHECK_EQ(p.recentFocus, 1);
    p.move(0, 1);
    CHECK(!p.inRecent());
    CHECK_EQ(p.focus, 0);

    // UTF-8 of the four-byte code point, and invalid code points refused.
    char u[4];
    CHECK_EQ(emoji::codePointUtf8(0x1F600, u), 4);
    CHECK((uint8_t)u[0] == 0xF0 && (uint8_t)u[1] == 0x9F && (uint8_t)u[2] == 0x98 && (uint8_t)u[3] == 0x80);
    CHECK_EQ(emoji::codePointUtf8(0, u), 0);
    CHECK_EQ(emoji::codePointUtf8(0x110000, u), 0);
}

// S529 M4: the ONE decision behind Super in every field. ARMED: the old tree had no `Field` at all, so this
// file would not compile; each row prints got/want if it ever drifts.
static void testFields() {
    using emoji::Field;
    static const struct {
        Field       f;
        bool        want;
        const char* name;
    } rows[] = {
        {Field::ChatComposer, true, "chat composer"},
        {Field::NodeName, true, "our own node name"},
        {Field::ChannelName, true, "channel name"},
        {Field::RptrName, true, "RPTR Name"},
        {Field::RptrOwner, true, "RPTR Owner info"},
        {Field::Search, true, "free-text search"},
        {Field::Password, false, "passwords"},
        {Field::Numeric, false, "numeric rows"},
        {Field::Position, false, "Position"},
        {Field::RegionName, false, "region name"},
        {Field::ChannelTag, false, "channel tag"},
        {Field::ChannelKey, false, "channel key"},
        {Field::None, false, "no active field"},
    };
    for (const auto& r : rows) {
        const bool got = emoji::fieldTakesEmoji(r.f);
        if (got != r.want)
            printf("FAIL field %s: got %d, want %d\n", r.name, (int)got, (int)r.want);
        CHECK_EQ(got, r.want);
    }
    CHECK(strcmp(emoji::kNoEmojiNotice, "This field takes no emoji") == 0);
    CHECK_EQ(emoji::kNoEmojiNoticeMs, 2500u);
}

int main() {
    testGroups();
    testGrid();
    testRecentAndInsert();
    testFields();
    if (g_fail == 0) printf("emoji picker: all checks passed\n");
    printf("%d failure(s)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
