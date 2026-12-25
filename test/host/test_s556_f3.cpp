// SPDX-License-Identifier: MIT
// S556 round F3 (interface): the pure rules behind the UI fixes. The wiring in main.cpp's dispatch/state
// blocks is pinned by ui_guard_f3.py; here we drive the pure core helpers the device also compiles:
//   · C-B1: mention mode inserts a WHOLE UTF-8 sequence before the auto ']' (Alt_R+c -> "č");
//   · C-B1: node/region names accept UTF-8, while a byte-capped field refuses a sequence that does not fit whole;
//   · C-B11: unread badge text 1..99 exact, 99+ above (L2 badgeText);
//   · C-I1: the '?' shortcut's page -> Keys & shortcuts group mapping.
#include <stdio.h>
#include <string.h>

#include "channel_scope.h"
#include "chat_cards.h"
#include "chat_mention_edit.h"
#include "chat_mentions.h"
#include "keys_help.h"
#include "settings.h"
#include "text_edit.h"

static int g_checks = 0, g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

// C-B1: a Slovenian letter handed as one UTF-8 sequence lands whole before the auto ']' and the query
// matches "Kovač". The old main.cpp fed only ascii ('c'), so the draft and query carried the wrong byte.
static void testMentionUtf8() {
    using namespace om::ui;
    char   buf[64];
    size_t len = 0;
    bool   active = false;
    CHECK(mentionTypeAt(buf, &len, sizeof(buf), &active) == MentionAt::Opened);
    CHECK(strcmp(buf, "@[]") == 0);
    CHECK(active);

    const char* c_caron = "Kova\xC4\x8D";   // "Kovač" in UTF-8
    const char* caron   = "\xC4\x8D";       // "č"
    CHECK(mentionTypeUtf8(buf, &len, sizeof(buf), &active, caron) == MentionType::Inserted);
    CHECK(active);
    CHECK(strcmp(buf, "@[\xC4\x8D]") == 0);
    CHECK(len == 5);

    char query[32];
    mentionQuery(buf, len, query, sizeof(query));
    CHECK(strcmp(query, caron) == 0);
    CHECK(mentionMatches(c_caron, query));

    // A 4-byte emoji is one unit too, and ']' still steps over the auto bracket.
    CHECK(mentionTypeUtf8(buf, &len, sizeof(buf), &active, "\xF0\x9F\x98\x80") == MentionType::Inserted);
    CHECK(strcmp(buf, "@[\xC4\x8D\xF0\x9F\x98\x80]") == 0);
    CHECK(mentionTypeUtf8(buf, &len, sizeof(buf), &active, "]") == MentionType::SteppedOver);
    CHECK(!active);

    // The whole sequence is refused when the buffer cannot hold it; no partial UTF-8 byte is left behind.
    char   small[5] = "@[]";   // len 3 + NUL
    size_t slen = 3;
    bool   sact = true;
    CHECK(mentionTypeUtf8(small, &slen, sizeof(small), &sact, caron) == MentionType::Ignored);
    CHECK(strcmp(small, "@[]") == 0);
    CHECK(slen == 3);
    CHECK(sact);
    // One ASCII byte DOES fit in the same buffer (proof the refusal above is about the whole sequence).
    CHECK(mentionTypeUtf8(small, &slen, sizeof(small), &sact, "a") == MentionType::Inserted);
    CHECK(strcmp(small, "@[a]") == 0);

    // The old single-char door and the plain-ASCII path keep their exact behaviour.
    char   b2[32] = "@[]";
    size_t l2 = 3;
    bool   a2 = true;
    CHECK(mentionTypeChar(b2, &l2, sizeof(b2), &a2, 'c') == MentionType::Inserted);
    CHECK(strcmp(b2, "@[c]") == 0);
    CHECK(mentionTypeChar(b2, &l2, sizeof(b2), &a2, '[') == MentionType::Ignored);
    CHECK(strcmp(b2, "@[c]") == 0);
    CHECK(mentionTypeUtf8(b2, &l2, sizeof(b2), &a2, nullptr) == MentionType::Ignored);
    CHECK(mentionTypeUtf8(b2, &l2, sizeof(b2), &a2, "") == MentionType::Ignored);
    CHECK(strcmp(b2, "@[c]") == 0);
}

// C-B1: the protocol validators really allow UTF-8 (so the UI's blanket >0x7E refusal was the bug), and a
// byte-capped text edit refuses a multi-byte sequence who does not fit WHOLE.
static void testUtf8NameAndEditRules() {
    CHECK(tm::nodeNameCharAllowed((char)0xC4));
    CHECK(tm::nodeNameCharAllowed((char)0x8D));
    CHECK(meshcore::scopeNameChar((char)0xC4));
    CHECK(meshcore::scopeNameChar((char)0x8D));
    char out[32] = "";
    CHECK(tm::nodeNameApply("Kova\xC4\x8D", out, sizeof(out)));
    CHECK(strcmp(out, "Kova\xC4\x8D") == 0);

    char buf[4] = "ab";   // cap 4, max_len 3: one byte of room
    om::text::Edit e{buf, sizeof(buf), 2, 2};
    CHECK(!om::text::insertTyped(e, "\xC4\x8D", 'c', 3));   // refused whole, nothing changed
    CHECK(strcmp(buf, "ab") == 0 && e.len == 2 && e.cursor == 2);
    CHECK(om::text::insertTyped(e, "c", 'c', 3));           // ascii still fits
    CHECK(strcmp(buf, "abc") == 0 && e.len == 3 && e.cursor == 3);

    char   buf2[16] = "x";
    om::text::Edit e2{buf2, sizeof(buf2), 1, 1};
    CHECK(om::text::insertTyped(e2, "\xC4\x8D", 'c', 12));
    CHECK(strcmp(buf2, "x\xC4\x8D") == 0 && e2.len == 3 && e2.cursor == 3);

    // The empty utf8[] falls back to the base ASCII key, the same rule the composer uses.
    char   buf3[8] = "";
    om::text::Edit e3{buf3, sizeof(buf3), 0, 0};
    CHECK(om::text::insertTyped(e3, "", 'Z', 7));
    CHECK(strcmp(buf3, "Z") == 0);
}

// C-B11: 1..9 one digit, 10..99 two digits, 100+ "99+", 0 empty (the L2's badgeText rule).
static void testUnreadBadgeText() {
    using namespace om::mc;
    char b[8];
    CHECK(unreadBadgeText(0, b, sizeof(b)) == 0 && b[0] == '\0');
    CHECK(unreadBadgeText(1, b, sizeof(b)) == 1 && strcmp(b, "1") == 0);
    CHECK(unreadBadgeText(9, b, sizeof(b)) == 1 && strcmp(b, "9") == 0);
    CHECK(unreadBadgeText(10, b, sizeof(b)) == 2 && strcmp(b, "10") == 0);
    CHECK(unreadBadgeText(15, b, sizeof(b)) == 2 && strcmp(b, "15") == 0);
    CHECK(unreadBadgeText(99, b, sizeof(b)) == 2 && strcmp(b, "99") == 0);
    CHECK(unreadBadgeText(100, b, sizeof(b)) == 3 && strcmp(b, "99+") == 0);
    CHECK(unreadBadgeText(123456u, b, sizeof(b)) == 3 && strcmp(b, "99+") == 0);
    // Too small a destination refuses instead of cutting the text.
    char tiny[2] = "x";
    CHECK(unreadBadgeText(12, tiny, sizeof(tiny)) == 0 && tiny[0] == '\0');
    CHECK(unreadBadgeText(1, tiny, sizeof(tiny)) == 1 && strcmp(tiny, "1") == 0);
}

// C-I1: '?' lands on the current page's group header.
static void testKeysHelpGroupForPage() {
    using namespace tm;
    using namespace tm::keyshelp;
    CHECK(keysHelpGroupForPage(Page::Launcher) == 0);
    CHECK(keysHelpGroupForPage(Page::Nodes) == 2);
    CHECK(keysHelpGroupForPage(Page::Chat) == 3);
    CHECK(keysHelpGroupForPage(Page::Map) == 5);
    CHECK(keysHelpGroupForPage(Page::Rptr) == 6);
    CHECK(keysHelpGroupForPage(Page::Settings) == 7);
    for (int p = 0; p < (int)Page::Count; ++p) {
        const int g = keysHelpGroupForPage((Page)p);
        CHECK(g >= 0 && g < kGroupCount);
    }
    CHECK(strcmp(kGroups[keysHelpGroupForPage(Page::Nodes)].header, "NODES") == 0);
    CHECK(strcmp(kGroups[keysHelpGroupForPage(Page::Chat)].header, "CHAT LIST") == 0);
    CHECK(strcmp(kGroups[keysHelpGroupForPage(Page::Map)].header, "MAP") == 0);
    CHECK(strcmp(kGroups[keysHelpGroupForPage(Page::Rptr)].header, "RPTR") == 0);
    CHECK(strcmp(kGroups[keysHelpGroupForPage(Page::Settings)].header, "SETTINGS") == 0);
}

int main() {
    testMentionUtf8();
    testUtf8NameAndEditRules();
    testUnreadBadgeText();
    testKeysHelpGroupForPage();
    printf("test_s556_f3: %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
