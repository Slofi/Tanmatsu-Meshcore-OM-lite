// SPDX-License-Identifier: MIT
// Host tests for S534 round T's map-pack rules (core/map_packs.* + the T5 start rule in core/map_settings.h).
//
// What is pinned here is the whole "any pack on the card" decision, without a card:
//   · manifest.json (good, missing fields, broken, oversize) and the first/last-record fallback;
//   · "west,south,east,north" parsing, contains + tile overlap (including an anti-meridian box);
//   · the OWNER'S exact layout (slo z9-15, slo16 z16, slo17 z17): every zoom 9..18 must pick the same folder
//     packDirForZoom() picks today, including 18 = 17 magnified;
//   · a two-country layout: name order is the try order and a known bounds that excludes the tile is skipped,
//     including the asked zoom (z18 tile numbers are tested at z18, not at the served z17);
//   · the NVS OFF list (default all ON, exact names, round trip; '/' separates, so "hr,si" is one name);
//   · T5: start at the first ON pack with bounds, while an explicit Ljubljana and a saved view / stored My
//     position stay exactly as they were, and the ZOOM is the user's Start zoom (never the pack's min zoom);
//   · the bounded UTF-8 attribution cut, including the owner's exact 224-byte string.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "map_pack.h"
#include "map_packs.h"
#include "map_settings.h"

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

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,  \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
            return;                                                                  \
        }                                                                            \
    } while (0)

#define CHECK_STR(got, want)                                                                    \
    do {                                                                                        \
        ++g_checks;                                                                             \
        const char* g_ = (got);                                                                 \
        const char* w_ = (want);                                                                \
        if (g_ == nullptr || w_ == nullptr || strcmp(g_, w_) != 0) {                            \
            printf("FAIL %s:%d  %s == %s (got \"%s\", want \"%s\")\n", __FILE__, __LINE__, #got, \
                   #want, g_ != nullptr ? g_ : "(null)", w_ != nullptr ? w_ : "(null)");        \
            ++g_failures;                                                                       \
            return;                                                                             \
        }                                                                                       \
    } while (0)

void pack(om::map::PackInfo* p, const char* name, bool on, int min_z, int max_z, double w, double s, double e,
          double n) {
    *p            = om::map::PackInfo{};
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->present    = true;
    p->on         = on;
    p->zoom_known = true;
    p->min_zoom   = min_z;
    p->max_zoom   = max_z;
    p->bounds.known = true;
    p->bounds.west  = w;
    p->bounds.south = s;
    p->bounds.east  = e;
    p->bounds.north = n;
}

void test_manifest_good() {
    const char* json =
        "{\n"
        "  \"source\": \"slo.mbtiles\",\n"
        "  \"format\": \"jpg\",\n"
        "  \"min_zoom\": 9,\n"
        "  \"max_zoom\": 15,\n"
        "  \"tiles\": 12345,\n"
        "  \"bytes\": 990000000,\n"
        "  \"per_zoom\": {\"9\": {\"tiles\": 1, \"bytes\": 2}},\n"
        "  \"bounds\": \"13.4,45.4,16.6,46.9\",\n"
        "  \"attribution\": \"Esri, HERE, Garmin, OSM\",\n"
        "  \"partial\": false\n"
        "}";
    om::map::PackManifest m;
    CHECK(om::map::parseManifest(json, strlen(json), &m));
    CHECK(m.has_min_zoom);
    CHECK_EQ(m.min_zoom, 9);
    CHECK(m.has_max_zoom);
    CHECK_EQ(m.max_zoom, 15);
    CHECK(m.has_tiles);
    CHECK_EQ(m.tiles, 12345);
    CHECK(m.has_bytes);
    CHECK_EQ(m.bytes, 990000000);
    CHECK(m.bounds.known);
    CHECK(m.bounds.west > 13.39 && m.bounds.west < 13.41);
    CHECK(m.bounds.north > 46.89 && m.bounds.north < 46.91);
    CHECK(m.has_attribution);
    CHECK_STR(m.attribution, "Esri, HERE, Garmin, OSM");
}

void test_manifest_missing_and_null() {
    const char* json = "{\"max_zoom\": 17, \"bounds\": null}";
    om::map::PackManifest m;
    CHECK(om::map::parseManifest(json, strlen(json), &m));
    CHECK(!m.has_min_zoom);
    CHECK_EQ(m.min_zoom, 0);
    CHECK(m.has_max_zoom);
    CHECK_EQ(m.max_zoom, 17);
    CHECK(!m.has_tiles);
    CHECK(!m.has_bytes);
    CHECK(!m.bounds.known);
    CHECK(!m.has_attribution);
    CHECK_STR(m.attribution, "");
}

void test_manifest_broken() {
    om::map::PackManifest m;
    const char* truncated = "{\"min_zoom\": 9, \"bounds\": \"13.4,45.4,16.6";
    CHECK(!om::map::parseManifest(truncated, strlen(truncated), &m));
    const char* no_colon = "{\"min_zoom\" 9}";
    CHECK(!om::map::parseManifest(no_colon, strlen(no_colon), &m));
    const char* not_object = "[1,2,3]";
    CHECK(!om::map::parseManifest(not_object, strlen(not_object), &m));
    const char* bad_escape = "{\"attribution\": \"a\\q\"}";
    CHECK(!om::map::parseManifest(bad_escape, strlen(bad_escape), &m));
}

void test_manifest_oversize() {
    const size_t n = om::map::kManifestMaxBytes + 1;
    char*        big = (char*)malloc(n);
    CHECK(big != nullptr);
    memset(big, ' ', n);
    big[0]      = '{';
    big[n - 1]  = '}';
    om::map::PackManifest m;
    CHECK(!om::map::parseManifest(big, n, &m));
    free(big);
}

void test_zoom_range_from_records() {
    om::map::Entry first;
    om::map::Entry last;
    first.z = 9;
    last.z  = 15;
    int lo = 0, hi = 0;
    CHECK(om::map::zoomRangeFromRecords(first, last, &lo, &hi));
    CHECK_EQ(lo, 9);
    CHECK_EQ(hi, 15);

    first.z = 16;
    last.z  = 16;
    CHECK(om::map::zoomRangeFromRecords(first, last, &lo, &hi));
    CHECK_EQ(lo, 16);
    CHECK_EQ(hi, 16);

    first.z = 15;
    last.z  = 9;
    CHECK(!om::map::zoomRangeFromRecords(first, last, &lo, &hi));
    first.z = 25;
    last.z  = 25;
    CHECK(!om::map::zoomRangeFromRecords(first, last, &lo, &hi));
}

void test_bounds() {
    om::map::PackBounds b;
    CHECK(om::map::parseBoundsText(" 13.4, 45.4 ,16.6,46.9 ", &b));
    CHECK(b.known);
    CHECK(om::map::boundsContain(b, 14.5060, 46.0514));   // Ljubljana
    CHECK(!om::map::boundsContain(b, 16.37, 48.20));      // Vienna
    CHECK(!om::map::parseBoundsText("13.4,45.4,16.6", &b));
    CHECK(!om::map::parseBoundsText("13.4,99,16.6,46.9", &b));
    CHECK(!om::map::parseBoundsText("13.4,46.9,16.6,45.4", &b));

    om::map::PackBounds wrap;
    CHECK(om::map::parseBoundsText("170,-10,-170,10", &wrap));
    CHECK(om::map::boundsContain(wrap, 175.0, 0.0));
    CHECK(om::map::boundsContain(wrap, -175.0, 0.0));
    CHECK(!om::map::boundsContain(wrap, 0.0, 0.0));

    const uint32_t lj_x = om::map::tileXForLon(14.5060, 14);
    const uint32_t lj_y = om::map::tileYForLat(46.0514, 14);
    CHECK(om::map::boundsOverlapTile(b, 14, lj_x, lj_y));
    const uint32_t vi_x = om::map::tileXForLon(16.37, 14);
    const uint32_t vi_y = om::map::tileYForLat(48.20, 14);
    CHECK(!om::map::boundsOverlapTile(b, 14, vi_x, vi_y));
}

// T2, the owner's card: /maps/slo z9-15, /maps/slo16 z16, /maps/slo17 z17. For EVERY zoom, including 18 =
// 17 magnified, the first candidate must be exactly the folder today's packDirForZoom() returns. The tile
// numbers are AT z (S535 T2/F3: packCandidates hands z to the bounds check).
void test_owner_layout() {
    om::map::PackInfo packs[3];
    pack(&packs[0], "slo", true, 9, 15, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[1], "slo16", true, 16, 16, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[2], "slo17", true, 17, 17, 13.3, 45.4, 16.7, 46.9);
    // Discovery sorts by name; the rule must work even if it did not.
    om::map::PackInfo shuffled[3] = {packs[2], packs[0], packs[1]};

    for (int z = 9; z <= 18; ++z) {
        const uint32_t x = om::map::tileXForLon(14.5060, z);
        const uint32_t y = om::map::tileYForLat(46.0514, z);
        int            out[om::map::kMaxMapPacks];
        const int      n = om::map::packCandidates(shuffled, 3, z, x, y, out, om::map::kMaxMapPacks);
        if (n != 1) {
            printf("FAIL owner layout z%d: got %d candidate(s), want 1\n", z, n);
            ++g_failures;
            return;
        }
        const char* got  = shuffled[out[0]].name;
        const char* want = om::map::packDirForZoom(z);
        if (want == nullptr || strcmp(got, want) != 0) {
            printf("FAIL owner layout z%d: got folder \"%s\", want \"%s\"\n", z, got,
                   want != nullptr ? want : "(none)");
            ++g_failures;
            return;
        }
        ++g_checks;
    }
}

// T2, two countries: "at" and "si" both cover z9-16. Name order is the try order; a tile outside a known bounds
// is skipped without a card read. And a third, manifest-less pack has unknown bounds, so it is always tried.
void test_two_country_and_bounds_skip() {
    om::map::PackInfo packs[3];
    pack(&packs[0], "si", true, 9, 16, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[1], "at", true, 9, 16, 9.5, 46.3, 17.2, 49.0);
    pack(&packs[2], "zz", true, 9, 16, 0, 0, 0, 0);
    packs[2].bounds = om::map::PackBounds{};   // no manifest: area unknown

    int out[om::map::kMaxMapPacks];
    // Vienna: only Austria's bounds contain it; "zz" has no bounds so it comes after by name.
    uint32_t x = om::map::tileXForLon(16.37, 14);
    uint32_t y = om::map::tileYForLat(48.20, 14);
    int      n = om::map::packCandidates(packs, 3, 14, x, y, out, om::map::kMaxMapPacks);
    CHECK_EQ(n, 2);
    CHECK_STR(packs[out[0]].name, "at");
    CHECK_STR(packs[out[1]].name, "zz");

    // Ljubljana: Austria is skipped, Slovenia is first, unknown-bounds zz still tried last.
    x = om::map::tileXForLon(14.5060, 14);
    y = om::map::tileYForLat(46.0514, 14);
    n = om::map::packCandidates(packs, 3, 14, x, y, out, om::map::kMaxMapPacks);
    CHECK_EQ(n, 2);
    CHECK_STR(packs[out[0]].name, "si");
    CHECK_STR(packs[out[1]].name, "zz");

    // Two packs with unknown bounds on the same tile: the try order is the NAME order, not the array order.
    om::map::PackInfo both[2];
    pack(&both[0], "b", true, 9, 17, 0, 0, 0, 0);
    pack(&both[1], "a", true, 9, 17, 0, 0, 0, 0);
    both[0].bounds = om::map::PackBounds{};
    both[1].bounds = om::map::PackBounds{};
    n = om::map::packCandidates(both, 2, 16, x, y, out, om::map::kMaxMapPacks);
    CHECK_EQ(n, 2);
    CHECK_STR(both[out[0]].name, "a");
    CHECK_STR(both[out[1]].name, "b");

    // An OFF pack is not a candidate even when it would match.
    both[1].on = false;
    n = om::map::packCandidates(both, 2, 16, x, y, out, om::map::kMaxMapPacks);
    CHECK_EQ(n, 1);
    CHECK_STR(both[out[0]].name, "b");
}

void test_off_list() {
    om::map::PackInfo packs[3];
    pack(&packs[0], "slo", true, 9, 15, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[1], "slo16", true, 16, 16, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[2], "slo17", true, 17, 17, 13.3, 45.4, 16.7, 46.9);

    // No key / empty value: every pack ON. This is the owner's migration (nothing to write).
    om::map::applyOffList(packs, 3, nullptr);
    CHECK(packs[0].on && packs[1].on && packs[2].on);
    om::map::applyOffList(packs, 3, "");
    CHECK(packs[0].on && packs[1].on && packs[2].on);

    // Exact names, spaces tolerated, unknown names ignored.
    om::map::applyOffList(packs, 3, " slo16 / nope ");
    CHECK(packs[0].on);
    CHECK(!packs[1].on);
    CHECK(packs[2].on);

    char names[om::map::kMaxMapPacks][om::map::kPackNameMax];
    CHECK_EQ(om::map::parseOffList("slo16/slo17", names, om::map::kMaxMapPacks), 2);
    CHECK_STR(names[0], "slo16");
    CHECK_STR(names[1], "slo17");
    CHECK_EQ(om::map::parseOffList("", names, om::map::kMaxMapPacks), 0);

    char text[96];
    CHECK_EQ(om::map::buildOffList(packs, 3, text, sizeof(text)), 5);
    CHECK_STR(text, "slo16");
    om::map::applyOffList(packs, 3, text);
    CHECK(packs[0].on && !packs[1].on && packs[2].on);
}

// S535 T2 (F2): ',' is a legal FAT folder-name character, so it cannot be the OFF-list separator. A folder named
// "hr,si" switched off must round trip as ONE name; a folder named "hr" must stay ON.
void test_off_list_comma_name() {
    om::map::PackInfo packs[2];
    pack(&packs[0], "hr,si", true, 9, 15, 13.0, 42.0, 20.0, 46.6);
    pack(&packs[1], "hr", true, 9, 15, 13.0, 42.0, 20.0, 46.6);
    packs[0].on = false;   // the user switched the "hr,si" folder OFF

    char names[om::map::kMaxMapPacks][om::map::kPackNameMax];
    CHECK_EQ(om::map::parseOffList("hr,si", names, om::map::kMaxMapPacks), 1);
    CHECK_STR(names[0], "hr,si");
    CHECK_EQ(om::map::parseOffList("hr/si", names, om::map::kMaxMapPacks), 2);
    CHECK_STR(names[0], "hr");
    CHECK_STR(names[1], "si");
}

// The round trip on its own, so an armed comma build reports this too: "hr,si" stays OFF and "hr" stays ON.
void test_off_list_comma_roundtrip() {
    om::map::PackInfo packs[2];
    pack(&packs[0], "hr,si", true, 9, 15, 13.0, 42.0, 20.0, 46.6);
    pack(&packs[1], "hr", true, 9, 15, 13.0, 42.0, 20.0, 46.6);
    packs[0].on = false;   // the user switched the "hr,si" folder OFF

    char text[96];
    CHECK_EQ(om::map::buildOffList(packs, 2, text, sizeof(text)), 5);
    CHECK_STR(text, "hr,si");   // round T would have stored the same bytes but READ them as two names
    om::map::applyOffList(packs, 2, text);
    CHECK_EQ(packs[0].on ? 1 : 0, 0);   // stays OFF
    CHECK_EQ(packs[1].on ? 1 : 0, 1);   // "hr" is untouched
}

// S535 T2 (F3): x/y are tile numbers AT z, so the bounds check must use z, not servedZoom(z). The map asks at
// most z17 today (zoomSourceZ(34) = 17), so this was latent; at z18 the owner's bounds still contain the tile.
void test_bounds_use_asked_zoom() {
    om::map::PackInfo packs[1];
    // The owner's exact index bounds.
    pack(&packs[0], "slo17", true, 17, 17, 13.3754696, 45.4214681, 16.5967003, 46.8766816);

    int out[om::map::kMaxMapPacks];
    uint32_t x = om::map::tileXForLon(14.5060, 18);   // Ljubljana at z18
    uint32_t y = om::map::tileYForLat(46.0514, 18);
    const int n = om::map::packCandidates(packs, 1, 18, x, y, out, om::map::kMaxMapPacks);
    if (n != 1) {
        printf("FAIL z18 bounds: got %d candidate(s), want 1\n", n);
        ++g_failures;
        return;
    }
    ++g_checks;

    // The same pack at its own zoom, and a z18 tile outside the bounds (Vienna) is still skipped.
    x = om::map::tileXForLon(14.5060, 17);
    y = om::map::tileYForLat(46.0514, 17);
    CHECK_EQ(om::map::packCandidates(packs, 1, 17, x, y, out, om::map::kMaxMapPacks), 1);
    x = om::map::tileXForLon(16.37, 18);
    y = om::map::tileYForLat(48.20, 18);
    CHECK_EQ(om::map::packCandidates(packs, 1, 18, x, y, out, om::map::kMaxMapPacks), 0);
}

void test_start_pack() {
    om::map::PackInfo packs[4];
    pack(&packs[0], "zz", true, 9, 15, 0, 0, 0, 0);
    packs[0].bounds = om::map::PackBounds{};   // no bounds: skipped
    pack(&packs[1], "at", false, 9, 16, 9.5, 46.3, 17.2, 49.0);   // OFF: skipped
    pack(&packs[2], "si", true, 16, 17, 13.3, 45.4, 16.7, 46.9);
    pack(&packs[3], "hr", false, 6, 18, 13.0, 42.0, 20.0, 46.6);  // OFF too: "si" is the first ON with bounds

    om::map::PackStart st;
    CHECK(om::map::firstPackStart(packs, 4, &st));
    CHECK(st.lat > 46.14 && st.lat < 46.16);
    CHECK(st.lon > 14.99 && st.lon < 15.01);

    // S535 T2 (F5): a pack's min zoom is not part of the start any more (the owner's slo is z9-15, which round T
    // turned into a z9 start). Only the centre comes out of here.
    packs[2].min_zoom = 9;
    packs[2].max_zoom = 15;
    CHECK(om::map::firstPackStart(packs, 4, &st));
    CHECK(st.lat > 46.14 && st.lat < 46.16);
    CHECK(st.lon > 14.99 && st.lon < 15.01);

    // No bounds at all: the caller keeps Ljubljana.
    packs[2].bounds = om::map::PackBounds{};
    CHECK(!om::map::firstPackStart(packs, 4, &st));
}

void test_start_rule() {
    using om::map::StartCentre;
    // T5: the fallback moves to the pack, only when bounds are known.
    CHECK(om::map::startCentreForMaps(om::map::kStartMyPosition, false, false, true) == StartCentre::PackBounds);
    CHECK(om::map::startCentreForMaps(om::map::kStartLast, false, false, true) == StartCentre::PackBounds);
    CHECK(om::map::startCentreForMaps(om::map::kStartMyPosition, false, false, false) == StartCentre::Ljubljana);
    CHECK(om::map::startCentreForMaps(om::map::kStartLast, false, false, false) == StartCentre::Ljubljana);

    // A saved view / a stored My position / the explicit Ljubljana choice are NEVER overridden.
    CHECK(om::map::startCentreForMaps(om::map::kStartLast, false, true, true) == StartCentre::SavedView);
    CHECK(om::map::startCentreForMaps(om::map::kStartMyPosition, true, false, true) ==
          StartCentre::MyPosition);
    CHECK(om::map::startCentreForMaps(om::map::kStartLjubljana, false, false, true) == StartCentre::Ljubljana);

    // The old three-choice rule is unchanged.
    CHECK(om::map::startCentreFor(om::map::kStartLast, false, false) == StartCentre::Ljubljana);
    CHECK(om::map::startCentreFor(om::map::kStartMyPosition, false, false) == StartCentre::Ljubljana);

    // S535 T2 (F5): the pack fallback start keeps the user's Start zoom. ARMED: round T used the pack's min
    // zoom instead (the owner's pack is z9-15), so this read got 9, want 16.
    CHECK_EQ(om::map::startZoomForPackFallback(16), 16);
    CHECK_EQ(om::map::startZoomForPackFallback(12), 12);
    CHECK_EQ(om::map::startZoomForPackFallback(17), 17);
}

// S535 T2 (F4): a failed switch must name the REAL cause. The tile worker timing out means the map is still
// loading; only an NVS refusal is a storage error.
void test_switch_notices() {
    CHECK_STR(om::map::packSwitchNotice(om::map::PackSwitch::Busy), "Map still loading, try again");
    CHECK_STR(om::map::packSwitchNotice(om::map::PackSwitch::Storage), "Map pack not switched: storage error");
    CHECK_STR(om::map::packSwitchNotice(om::map::PackSwitch::Ok), "");
}

// Is `s` valid UTF-8? A cut inside a code point leaves an orphan continuation byte.
bool utf8Valid(const char* s) {
    const unsigned char* p = (const unsigned char*)s;
    while (*p != 0) {
        size_t n;
        if (*p < 0x80) n = 1;
        else if ((*p & 0xE0) == 0xC0) n = 2;
        else if ((*p & 0xF0) == 0xE0) n = 3;
        else if ((*p & 0xF8) == 0xF0) n = 4;
        else return false;
        for (size_t i = 1; i < n; ++i) {
            if ((p[i] & 0xC0) != 0x80) return false;
        }
        p += n;
    }
    return true;
}

// The owner's manifest attribution. The review calls it 224 bytes: the visible text is 223 and attribution.txt
// carries a trailing newline (223 + 1 = 224). Its first 95 bytes are exactly the reviewed stub
// "Esri, ... GeoBase, IGN, Ka".
const char* kOwnerAttribution =
    "Esri, HERE, Garmin, Intermap, increment P Corp., GEBCO, USGS, FAO, NPS, NRCAN, GeoBase, IGN, Kadaster NL, "
    "Ordnance Survey, Esri Japan, METI, Esri China (Hong Kong), (c) OpenStreetMap contributors, and the GIS User "
    "Community";

// Parse one manifest whose attribution is `attr` and hand the parsed manifest back.
bool parseAttribution(const char* attr, om::map::PackManifest* m) {
    char json[om::map::kManifestMaxBytes + 1];
    const int n = snprintf(json, sizeof(json), "{\"min_zoom\": 9, \"max_zoom\": 15, \"attribution\": \"%s\"}", attr);
    if (n <= 0 || (size_t)n >= sizeof(json)) return false;
    return om::map::parseManifest(json, (size_t)n, m);
}

void test_attribution_cut() {
    // S535 T2 (F1): the owner's text. It used to be stored as 95 bytes ("... GeoBase, IGN, Ka"), which FIT the
    // row, so the page added no ellipsis and the owner saw a word cut in half.
    CHECK_EQ(strlen(kOwnerAttribution), 223);
    CHECK_EQ(strlen(kOwnerAttribution) + 1, 224);   // the attribution.txt form: the text + its newline
    om::map::PackManifest m;
    CHECK(parseAttribution(kOwnerAttribution, &m));
    CHECK(m.has_attribution);
    const size_t len = strlen(m.attribution);
    if (!(len <= om::map::kPackAttributionMax - 1)) {
        printf("FAIL owner attribution: got %zu bytes, want <= %zu\n", len, om::map::kPackAttributionMax - 1);
        ++g_failures;
        return;
    }
    ++g_checks;
    if (strcmp(m.attribution + len - 3, "\xE2\x80\xA6") != 0) {
        printf("FAIL owner attribution: got \"%s\", want it to end with the ellipsis\n", m.attribution);
        ++g_failures;
        return;
    }
    ++g_checks;
    CHECK(utf8Valid(m.attribution));
    CHECK(memcmp(m.attribution, kOwnerAttribution, len - 3) == 0);

    // The cut lands INSIDE a 2-byte "č" (94 ASCII bytes, so byte 95 is the lead byte C4). Whole code point only.
    {
        char long_attr[200];
        memset(long_attr, 'x', 94);
        size_t at = 94;
        long_attr[at++] = (char)0xC4;   // "č"
        long_attr[at++] = (char)0x8C;
        memset(long_attr + at, 'y', 100);
        at += 100;
        long_attr[at] = '\0';
        CHECK(parseAttribution(long_attr, &m));
        CHECK(utf8Valid(m.attribution));
        CHECK(strcmp(m.attribution + strlen(m.attribution) - 3, "\xE2\x80\xA6") == 0);
        CHECK_EQ(strlen(m.attribution), 95);   // 92 'x' + the ellipsis: the half "č" is dropped
    }

    // The cut lands INSIDE a 4-byte emoji (93 ASCII bytes, so byte 95 is the emoji's second byte).
    {
        char long_attr[220];
        memset(long_attr, 'z', 93);
        size_t at = 93;
        long_attr[at++] = (char)0xF0;   // U+1F600
        long_attr[at++] = (char)0x9F;
        long_attr[at++] = (char)0x98;
        long_attr[at++] = (char)0x80;
        memset(long_attr + at, 'w', 120);
        at += 120;
        long_attr[at] = '\0';
        CHECK(parseAttribution(long_attr, &m));
        CHECK(utf8Valid(m.attribution));
        CHECK(strcmp(m.attribution + strlen(m.attribution) - 3, "\xE2\x80\xA6") == 0);
        CHECK_EQ(strlen(m.attribution), 95);   // 92 'z' + the ellipsis: the split emoji is dropped
    }

    // A short attribution is stored exactly, with no ellipsis.
    CHECK(parseAttribution("Esri, HERE, Garmin, OSM", &m));
    CHECK_STR(m.attribution, "Esri, HERE, Garmin, OSM");

    // The pure cut, used by the attribution.txt path as well: a text already known not to fit.
    char out[om::map::kPackAttributionMax];
    CHECK_EQ(om::map::clipTextPrefixWithEllipsis(kOwnerAttribution, out, sizeof(out)), 95);
    CHECK(utf8Valid(out));
    CHECK(strcmp(out + 92, "\xE2\x80\xA6") == 0);
    CHECK_EQ(om::map::clipTextPrefixWithEllipsis("AB\xC4\x8C" "DEF", out, 6), 5);   // "AB" + ellipsis
    CHECK_STR(out, "AB\xE2\x80\xA6");
}

void test_clip() {
    char out[64];
    CHECK_EQ(om::map::clipTextWithEllipsis("Esri, HERE, Garmin, OSM", 64, out, sizeof(out)), 23);
    CHECK_STR(out, "Esri, HERE, Garmin, OSM");

    CHECK_EQ(om::map::clipTextWithEllipsis("Esri, HERE, Garmin, OSM", 16, out, sizeof(out)), 16);
    CHECK(strlen(out) == 16);
    CHECK(strcmp(out + 13, "\xE2\x80\xA6") == 0);

    // A multi-byte code point is never cut in half: the cut backs up to a whole boundary.
    CHECK_EQ(om::map::clipTextWithEllipsis("AB\xC4\x8C" "\xC4\x8C" "DEFGH", 9, out, sizeof(out)), 9);
    CHECK(strcmp(out + 6, "\xE2\x80\xA6") == 0);   // "AB" + two 2-byte letters = 6, then ...
    CHECK_STR(out, "AB\xC4\x8C" "\xC4\x8C" "\xE2\x80\xA6");
}

// S556 D-I3: the Map's honest empty-state line. A pack covering z9-z15 and the default z16 view says so in one
// plain line instead of a silent void; a covered zoom says nothing; a half step names the level on screen.
void test_zoom_gap_text() {
    char out[160];
    CHECK_EQ(om::map::packZoomGapText(nullptr, 0, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "No map packs on the card");

    om::map::PackInfo packs[2] = {};
    snprintf(packs[0].name, sizeof(packs[0].name), "slo");
    packs[0].present    = true;
    packs[0].on         = true;
    packs[0].zoom_known = true;
    packs[0].min_zoom   = 9;
    packs[0].max_zoom   = 15;

    // z16: not covered -> the line names the zoom and what the packs actually cover.
    CHECK_EQ(om::map::packZoomGapText(packs, 1, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "No map pack at z16: enabled packs cover z9-z15");
    // z14 is inside the range: no gap line (a blank there is a hole/read problem, not the pack range).
    CHECK_EQ(om::map::packZoomGapText(packs, 1, 28, out, sizeof(out)), 0);
    CHECK_STR(out, "");
    // z16.5 is drawn from z17 tiles: the line names the display zoom.
    CHECK_EQ(om::map::packZoomGapText(packs, 1, 33, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "No map pack at z16.5: enabled packs cover z9-z15");

    // A pack present but switched off is named as such, not as "no packs".
    packs[0].on = false;
    CHECK_EQ(om::map::packZoomGapText(packs, 1, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "All map packs are off: turn one on in Settings > MAP");

    // ON but the index did not give a zoom range (a card read/pack problem).
    packs[0].on         = true;
    packs[0].zoom_known = false;
    CHECK_EQ(om::map::packZoomGapText(packs, 1, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "Map pack index unreadable: check the SD card");

    // Two disjoint enabled packs list both ranges; adjacent ones merge (never a gap the packs do not have).
    snprintf(packs[1].name, sizeof(packs[1].name), "hr");
    packs[1].present    = true;
    packs[1].on         = true;
    packs[1].zoom_known = true;
    packs[1].min_zoom   = 14;
    packs[1].max_zoom   = 15;
    packs[0].zoom_known = true;
    packs[0].min_zoom   = 9;
    packs[0].max_zoom   = 12;
    CHECK_EQ(om::map::packZoomGapText(packs, 2, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "No map pack at z16: enabled packs cover z9-z12, z14-z15");
    packs[1].min_zoom = 13;
    CHECK_EQ(om::map::packZoomGapText(packs, 2, 32, out, sizeof(out)) > 0, true);
    CHECK_STR(out, "No map pack at z16: enabled packs cover z9-z15");

    // One pack covering the zoom is enough, even when the other does not.
    packs[1].zoom_known = true;
    packs[1].min_zoom   = 16;
    packs[1].max_zoom   = 17;
    CHECK_EQ(om::map::packZoomGapText(packs, 2, 32, out, sizeof(out)), 0);
}

}  // namespace

int main() {
    test_manifest_good();
    test_manifest_missing_and_null();
    test_manifest_broken();
    test_manifest_oversize();
    test_zoom_range_from_records();
    test_bounds();
    test_owner_layout();
    test_two_country_and_bounds_skip();
    test_off_list();
    test_off_list_comma_name();
    test_off_list_comma_roundtrip();
    test_bounds_use_asked_zoom();
    test_start_pack();
    test_start_rule();
    test_switch_notices();
    test_attribution_cut();
    test_clip();
    test_zoom_gap_text();   // S556 D-I3
    printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
