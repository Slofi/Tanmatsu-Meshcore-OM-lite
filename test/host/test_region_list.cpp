// SPDX-License-Identifier: MIT
// S552-H: the saved-region list rules (core/region_list.*) that both the Chat list picker and
// Settings > Chat > Region / scope run.
//
// Pinned here:
//   * first-start seed is si, eu, europe in that order;
//   * adding goes to the FRONT, dedupes after canonicalisation and drops the oldest at 12;
//   * case matters ("si" and "SI" are distinct), invalid names are refused;
//   * remove edits the list only, accepts "#name" and preserves the remaining order;
//   * comma-separated serialize/decode round-trips, skips junk and stays within the cap.
//
// Build/run: sh test/host/run.sh (g++ -std=c++17 -Wall -Wextra -Werror).
#include <stdio.h>
#include <string.h>

#include "region_list.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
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
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,    \
             #got, #want, g_, w_);                                                   \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                                        \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (strcmp((got), (want)) != 0) {                                               \
      printf("FAIL %s:%d  \"%s\" != \"%s\"\n", __FILE__, __LINE__, (got), (want)); \
      ++g_failures;                                                                 \
      return;                                                                       \
    }                                                                               \
  } while (0)

void test_seed() {
  printf("test  first-start seed is si, eu, europe in that order\n");
  meshcore::RegionList l;
  meshcore::regionListSeed(l);
  CHECK_EQ(l.count, 3);
  CHECK_STR(l.name[0], "si");
  CHECK_STR(l.name[1], "eu");
  CHECK_STR(l.name[2], "europe");
}

void test_add_front_dedupe_case() {
  printf("test  add to front, dedupe after canonicalisation, case matters\n");
  meshcore::RegionList l;
  meshcore::regionListSeed(l);

  CHECK(meshcore::regionListAdd(l, "slovenija"));
  CHECK_EQ(l.count, 4);
  CHECK_STR(l.name[0], "slovenija");
  CHECK_STR(l.name[1], "si");
  CHECK_STR(l.name[2], "eu");
  CHECK_STR(l.name[3], "europe");

  // "#si" canonicalises to the existing "si": no duplicate and no reorder.
  CHECK(!meshcore::regionListAdd(l, "#si"));
  CHECK_EQ(l.count, 4);
  CHECK_STR(l.name[0], "slovenija");
  CHECK_STR(l.name[1], "si");

  // Case matters in MeshCore regions, so "SI" is a different saved name.
  CHECK(meshcore::regionListAdd(l, "SI"));
  CHECK_EQ(l.count, 5);
  CHECK_STR(l.name[0], "SI");
  CHECK_STR(l.name[1], "slovenija");
  CHECK_STR(l.name[2], "si");

  // ARMED: the pre-fix list appended instead of prepending; "SI" must be first, not last.
  CHECK(strcmp(l.name[0], "SI") == 0);

  // Refusals do not touch the list.
  CHECK(!meshcore::regionListAdd(l, ""));
  CHECK(!meshcore::regionListAdd(l, "#"));
  CHECK(!meshcore::regionListAdd(l, "$private"));
  CHECK(!meshcore::regionListAdd(l, "bad,name"));
  CHECK(!meshcore::regionListAdd(l, "this-name-is-way-too-long-for-the-cap"));
  CHECK_EQ(l.count, 5);
}

void test_cap_drops_oldest() {
  printf("test  a full list drops the oldest name\n");
  meshcore::RegionList l;
  for (int i = 0; i < 20; ++i) {
    char name[16];
    snprintf(name, sizeof(name), "r%d", i);
    CHECK(meshcore::regionListAdd(l, name));
    CHECK(l.count <= (uint8_t)meshcore::kRegionListMax);
  }
  CHECK_EQ(l.count, meshcore::kRegionListMax);
  CHECK_STR(l.name[0], "r19");   // newest at the front
  CHECK_STR(l.name[11], "r8");   // oldest kept; r0..r7 were dropped
}

void test_remove() {
  printf("test  remove edits only the list and keeps the remaining order\n");
  meshcore::RegionList l;
  meshcore::regionListSeed(l);
  CHECK(meshcore::regionListRemove(l, "#eu"));   // accepts the shown form
  CHECK_EQ(l.count, 2);
  CHECK_STR(l.name[0], "si");
  CHECK_STR(l.name[1], "europe");
  CHECK(!meshcore::regionListRemove(l, "eu"));
  CHECK(!meshcore::regionListRemove(l, "no-such-region"));
  CHECK_EQ(l.count, 2);
}

void test_serialize_roundtrip() {
  printf("test  comma-separated encode/decode, empty list, junk and duplicates\n");
  meshcore::RegionList l;
  meshcore::regionListSeed(l);
  CHECK(meshcore::regionListAdd(l, "slo-1"));
  CHECK(meshcore::regionListAdd(l, "SI"));

  char buf[meshcore::kRegionListEncodedMax + 4];
  const int n = meshcore::regionListEncode(l, buf, sizeof(buf));
  CHECK(n > 0);
  CHECK_STR(buf, "SI,slo-1,si,eu,europe");

  meshcore::RegionList d;
  CHECK_EQ(meshcore::regionListDecode(buf, d), 5);
  CHECK_EQ(d.count, 5);
  for (int i = 0; i < d.count; ++i) CHECK_STR(d.name[i], l.name[i]);

  // Empty list encodes to the empty string and decodes back to zero entries.
  meshcore::RegionList empty;
  CHECK_EQ(meshcore::regionListEncode(empty, buf, sizeof(buf)), 0);
  CHECK_STR(buf, "");
  CHECK_EQ(meshcore::regionListDecode("", d), 0);
  CHECK_EQ(d.count, 0);

  // Junk segments are skipped, canonical '#' is stripped, duplicates kept once, cap enforced.
  CHECK_EQ(meshcore::regionListDecode("#si,,bad name!,$x,#si,eu,europe,a,b,c,d,e,f,g,h,i,j,k", d),
           meshcore::kRegionListMax);
  CHECK_EQ(d.count, meshcore::kRegionListMax);
  CHECK_STR(d.name[0], "si");
  CHECK_STR(d.name[1], "eu");
  CHECK_STR(d.name[2], "europe");

  // Too small an output buffer refuses without claiming success.
  CHECK_EQ(meshcore::regionListEncode(l, buf, 5), -1);
}

void test_max_names_roundtrip() {
  printf("test  twelve 30-character names serialize and decode at the full size\n");
  meshcore::RegionList l;
  for (int i = 0; i < meshcore::kRegionListMax; ++i) {
    char name[40];
    snprintf(name, sizeof(name), "R%02d-%s", i, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    CHECK_EQ(strlen(name), (size_t)30);
    CHECK(meshcore::regionListAdd(l, name));
  }
  char buf[meshcore::kRegionListEncodedMax + 1];
  CHECK_EQ(meshcore::regionListEncode(l, buf, sizeof(buf)), (long)meshcore::kRegionListEncodedMax - 1);
  CHECK_EQ(strlen(buf), meshcore::kRegionListEncodedMax - 1);

  meshcore::RegionList d;
  CHECK_EQ(meshcore::regionListDecode(buf, d), meshcore::kRegionListMax);
  CHECK_EQ(d.count, meshcore::kRegionListMax);
  CHECK_STR(d.name[0], l.name[0]);
  CHECK_STR(d.name[meshcore::kRegionListMax - 1], l.name[meshcore::kRegionListMax - 1]);
}

}  // namespace

int main() {
  test_seed();
  test_add_front_dedupe_case();
  test_cap_drops_oldest();
  test_remove();
  test_serialize_roundtrip();
  test_max_names_roundtrip();
  if (g_failures == 0) {
    printf("region-list: %d checks, 0 failures\n", g_checks);
    return 0;
  }
  printf("region-list: %d/%d checks FAILED\n", g_failures, g_checks);
  return 1;
}
