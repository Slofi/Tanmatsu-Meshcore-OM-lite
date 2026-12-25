// SPDX-License-Identifier: MIT
// S534 round T: the map is no longer three fixed folders. This file is the RULES every pack obeys, kept pure so
// the host tests can pin them without a card:
//
//   · the manifest the packer writes (manifest.json) — only the fields the map uses, parsed tolerantly;
//   · a pack that has no manifest — its zoom range is the first and last record of the (sorted) index;
//   · bounds text "west,south,east,north" and whether a tile can be in them (a known bounds that excludes a tile
//     means the card is not touched at all — adjacent countries are normal);
//   · WHICH packs may serve a tile, in NAME order, so the reader tries the first and falls through to the next;
//   · the NVS OFF list: a slash-separated set of folder names, default every pack ON (S535 T2: ',' is a legal
//     FAT folder-name character, '/' is not, so a pack called "hr,si" survives the round trip);
//   · the first ON pack with bounds, for the start view ("start where the maps are" — the centre only; the
//     user's Start zoom is kept);
//   · a bounded UTF-8 cut with an ellipsis, for the attribution line.
//
// Nothing here reads a file or draws a pixel. The device's discovery (main/map_link.cpp) fills PackInfo from the
// card; the host test fills it from literals and checks the same decisions.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "map_pack.h"   // Entry: a pack's zoom range comes from its first and last index records

namespace om {
namespace map {

// T1: up to eight packs. A ninth folder is logged and ignored rather than silently replacing one.
constexpr int    kMaxMapPacks       = 8;
constexpr size_t kPackNameMax       = 32;   // a FAT folder name that fits a row; longer names are ignored
constexpr size_t kPackAttributionMax = 96;  // bounded: it is drawn on one line
constexpr size_t kManifestMaxBytes  = 4096; // read in one bounded card read; bigger is not our manifest

// The area a pack covers, in degrees. Unknown when a pack has no manifest or its bounds text is unusable.
struct PackBounds {
    bool   known = false;
    double west  = 0.0;
    double south = 0.0;
    double east  = 0.0;
    double north = 0.0;
};

// Parse "west,south,east,north" (the MBTiles metadata form). Tolerates surrounding spaces; refuses a short or
// non-numeric string, an out-of-range latitude/longitude, and south > north. A west > east box is kept (it is a
// legal anti-meridian box) and contains()/overlapsTile() handle the wrap.
bool parseBoundsText(const char* text, PackBounds* out);

// Is the coordinate inside the box? A wrapped box (west > east) is the union of both sides.
bool boundsContain(const PackBounds& b, double lon, double lat);

// Can tile (x, y) at zoom z touch the box? The tile's own geographic box is intersected with the pack's, so a
// tile that straddles the edge is still tried (dropping it would leave a hole on the border).
bool boundsOverlapTile(const PackBounds& b, int z, uint32_t x, uint32_t y);

// What manifest.json says, field by field. A missing field stays has_* = false, which is exactly what the
// caller needs: a pack with no manifest and one whose manifest omitted a field fall back the same way.
struct PackManifest {
    bool   has_min_zoom = false;
    bool   has_max_zoom = false;
    int    min_zoom     = 0;
    int    max_zoom     = 0;
    bool   has_tiles    = false;
    uint32_t tiles      = 0;
    bool   has_bytes    = false;
    uint64_t bytes      = 0;
    PackBounds bounds;                  // known=false for null/missing/bad text
    bool   has_attribution = false;
    char   attribution[kPackAttributionMax] = {};
};

// Parse the few fields above out of a manifest. `text` need not be NUL-terminated. Returns FALSE on anything
// that is not a JSON object we could walk (broken JSON, an oversize file, a truncated read) — the caller then
// treats the pack as manifest-less, which is a valid pack. Unknown fields and nested objects are skipped.
bool parseManifest(const char* text, size_t len, PackManifest* out);

// T1: with no manifest, the sorted index's first and last records give the zoom range. False when the records
// are not a plausible sorted range (decoded, z <= 24, first.z <= last.z).
bool zoomRangeFromRecords(const Entry& first, const Entry& last, int* min_z, int* max_z);

// One discovered pack. The device fills this from the card; the pure rules below only read it. `present` means a
// folder with both tiles.pack and tiles.idx; `on` is the user's switch (default true).
struct PackInfo {
    char       name[kPackNameMax] = {};
    bool       present            = false;
    bool       on                 = true;
    bool       zoom_known         = false;
    int        min_zoom           = 0;
    int        max_zoom           = 0;
    uint32_t   tiles              = 0;
    uint64_t   bytes              = 0;
    PackBounds bounds;
    char       attribution[kPackAttributionMax] = {};
};

// 18 is 17 magnified, exactly as the three fixed folders did it. Below 9 nothing is served (the packer's own
// minimum); above 18 is not a map zoom and is treated like 18 for the same "magnify the deepest pack" reason.
int servedZoom(int z);

// Is this pack's zoom range covering z? (Ranges are inclusive and already use servedZoom at the caller.)
bool zoomRangeCovers(const PackInfo& p, int z);

// T2: the packs that MAY serve tile (z, x, y), in NAME order. Only present + ON packs whose range covers the
// zoom (18 -> 17) and whose known bounds touch the tile. `out` holds indices into `packs`; returns how many
// were written (0 = the tile is outside every pack, which must not touch the card). `cap` bounds the write.
int packCandidates(const PackInfo* packs, int count, int z, uint32_t x, uint32_t y, int* out, int cap);

// S556 D-I3: why the map at this zoom has no pack tiles, as ONE plain line (empty string when an enabled pack
// covers the zoom, so the missing tiles are a hole or a card read, not the pack range). `z2` is the display zoom
// (2 * zoom): a half step names what the user sees ("z16.5") while the range is checked at the source level it
// draws from (17). No pack at all -> "No map packs on the card"; packs all off -> "All map packs are off...";
// an ON pack with an unreadable index -> "Map pack index unreadable..."; otherwise the enabled ranges are listed,
// e.g. "No map pack at z16: enabled packs cover z9-z15". Bounded, always NUL-terminated.
size_t packZoomGapText(const PackInfo* packs, int count, int z2, char* out, size_t cap);

// T5: the first (name order) present + ON pack with known bounds: its centre. The zoom is NOT the pack's:
// Start zoom is the user's saved choice, so the caller keeps it exactly (only the centre moves). False when no
// pack has bounds (the caller keeps Ljubljana).
struct PackStart {
    double lat = 0.0;
    double lon = 0.0;
};
bool firstPackStart(const PackInfo* packs, int count, PackStart* out);

// T3: the NVS OFF list. The stored form is slash-separated folder names ("slo16/slo17"); an absent or empty
// value means every pack is ON (the owner's device needs no migration). Names are trimmed of spaces. '/' is the
// separator because FAT forbids it in a folder name; ',' is legal there, so "hr,si" must stay one name.
int  parseOffList(const char* text, char out[][kPackNameMax], int cap);
// Fill `text` with the OFF names of `packs`, in their current order. Returns strlen written.
int  buildOffList(const PackInfo* packs, int count, char* text, size_t cap);
// Apply the stored text to a pack list: on = !(name appears in the list). Matching is exact and case-sensitive
// (FAT is usually case-insensitive, but a pack's folder name is what NVS stored, so it is compared as stored).
void applyOffList(PackInfo* packs, int count, const char* text);

// T4: a bounded UTF-8 cut. If `src` fits in `max_bytes` it is copied; otherwise the longest whole-code-point
// prefix that fits together with a UTF-8 ellipsis ("…") is written. Always NUL-terminates. Returns the length.
size_t clipTextWithEllipsis(const char* src, size_t max_bytes, char* out, size_t cap);
// S535 T2 (F1): the same cut for a text ALREADY known not to fit (e.g. the bounded prefix of a longer manifest
// string): always ends with the ellipsis, whole code points only, at most cap-1 bytes. This is what keeps a
// 224-byte attribution from being stored as a mid-word, mid-character 95-byte stub.
size_t clipTextPrefixWithEllipsis(const char* src, char* out, size_t cap);

// S535 T2 (F4): why a pack switch did or did not happen. The device waits for the tile worker to drain its queue
// (that wait can time out while the map is still loading) and NVS can refuse the write. The screen must say which.
enum class PackSwitch {
    Ok,
    Busy,      // the tile worker did not drain in time: the map is still loading
    Storage,   // NVS refused the OFF list write; the old switch is kept
};
// The notice text for a failed switch ("" for Ok). Shared by the Settings toggle and the confirm sheet.
const char* packSwitchNotice(PackSwitch result);

}  // namespace map
}  // namespace om
