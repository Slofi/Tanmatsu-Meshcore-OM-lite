// SPDX-License-Identifier: MIT
// S526 rG (2b/2e): the ONE cursor-aware text model every field uses. These checks are armed: the old fields
// appended at the tail only, so every "middle" case below fails on v105.
#include <stdio.h>
#include <string.h>

#include "text_edit.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
      ++g_failures;                                                     \
      return;                                                           \
    }                                                                   \
  } while (0)

#define CHECK_STR(got, want)                                                              \
  do {                                                                                    \
    ++g_checks;                                                                           \
    if (strcmp((got), (want)) != 0) {                                                     \
      printf("FAIL %s:%d  \"%s\" == \"%s\"\n", __FILE__, __LINE__, (got), (want));       \
      ++g_failures;                                                                       \
      return;                                                                             \
    }                                                                                     \
  } while (0)

void testInsertMiddle() {
  char buf[16] = "abcd";
  om::text::Edit e{buf, sizeof(buf), 4, 2};
  CHECK(om::text::insert(e, "XY", 2, 15));
  CHECK_STR(buf, "abXYcd");
  CHECK(e.len == 6);
  CHECK(e.cursor == 4);
}

void testBackspaceMiddle() {
  char buf[16] = "abcd";
  om::text::Edit e{buf, sizeof(buf), 4, 2};
  CHECK(om::text::backspace(e));
  CHECK_STR(buf, "acd");
  CHECK(e.len == 3);
  CHECK(e.cursor == 1);
}

void testEdges() {
  char buf[16] = "abcd";
  om::text::Edit e{buf, sizeof(buf), 4, 0};
  om::text::left(e);
  CHECK(e.cursor == 0);          // Left at 0 stays put
  e.cursor = 4;
  om::text::right(e);
  CHECK(e.cursor == 4);          // Right at the end stays put
  om::text::home(e);
  CHECK(e.cursor == 0);
  om::text::end(e);
  CHECK(e.cursor == 4);
}

void testUtf8() {
  // "a\xC4\x8D" is 'a' + U+010D (č) = 3 bytes; then 'b' = 4.
  char buf[16] = "a\xC4\x8D" "b";
  om::text::Edit e{buf, sizeof(buf), 4, 4};
  om::text::left(e);
  CHECK(e.cursor == 3);          // over 'b'
  om::text::left(e);
  CHECK(e.cursor == 1);          // over the WHOLE 2-byte č
  om::text::right(e);
  CHECK(e.cursor == 3);
  CHECK(om::text::backspace(e)); // deletes the whole č
  CHECK_STR(buf, "ab");
  CHECK(e.len == 2);
  CHECK(e.cursor == 1);

  char buf2[16] = "a\xC4\x8D" "b";
  om::text::Edit d{buf2, sizeof(buf2), 4, 1};
  CHECK(om::text::deleteRight(d));   // deletes the whole č to the right
  CHECK_STR(buf2, "ab");
  CHECK(d.len == 2);
  CHECK(d.cursor == 1);
}

void testLengthLimitAtMiddle() {
  char buf[16] = "abcd";
  om::text::Edit e{buf, sizeof(buf), 4, 2};
  CHECK(!om::text::insert(e, "X", 1, 4));   // 5 bytes would cross the field's limit
  CHECK_STR(buf, "abcd");
  CHECK(e.len == 4);
  CHECK(e.cursor == 2);
  CHECK(om::text::backspace(e));
  CHECK(om::text::insert(e, "X", 1, 4));    // now there is room: aXcd
  CHECK_STR(buf, "aXcd");
  CHECK(e.len == 4);
  CHECK(e.cursor == 2);
}

}  // namespace

int main() {
  testInsertMiddle();
  testBackspaceMiddle();
  testEdges();
  testUtf8();
  testLengthLimitAtMiddle();
  if (g_failures != 0) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("text_edit: %d checks passed\n", g_checks);
  return 0;
}
