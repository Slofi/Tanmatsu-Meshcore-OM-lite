// SPDX-License-Identifier: MIT
// The map pack reader's RULES: what a tiles.idx record is, how to find a tile in it, which pack serves which
// zoom, and which tile covers a coordinate.
//
// The format is the L2's (tools/tiles_export.py --pack): `tiles.pack` is the tile bytes concatenated in z,x,y
// order and `tiles.idx` is one 24-byte record per tile: z u8, 3 pad, x u32, y u32, offset u64, length u32, all
// little-endian. Because the index is sorted, a tile is found by binary search instead of a scan.
//
// Everything here is arithmetic and I/O-free on purpose: the device reads records through a callback (from a
// file it keeps open), the host tests read them out of an array. That keeps the search testable without a card.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace map {

constexpr size_t kIdxRecordBytes = 24;

struct Entry {
    uint8_t  z = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint64_t offset = 0;
    uint32_t length = 0;
};

// Parse one 24-byte record. Returns false when the bytes are not a plausible record (a truncated read, a
// zero-length tile, or a zoom far outside anything the packer writes).
bool decodeEntry(const uint8_t* rec, Entry* out);

// Read record `i` of an index. `ctx` is the caller's (a FILE*, an array); returns false on a short read.
using RecordReader = bool (*)(void* ctx, uint32_t i, Entry* out);

// How a tile read is issued: offset and length in the width the device's read call takes them — FatFs's FSIZE_t,
// a 32-bit UNSIGNED DWORD while FF_FS_EXFAT is 0, so it reaches 4 GiB - 1.
//
// ⚠️ S513, measured on the P4: picolibc's off_t is a SIGNED 32-bit long, so fseek() cannot pass an offset above
// 2^31-1. The slo17 pack is 3,590,722,268 bytes and its index is sorted by column, so every z17 tile east of about
// 15.35 E (~38.6 % of the records) failed in fseek and landed in the failed ring as a silent hole: Maribor, Ptuj,
// Murska Sobota, Krsko drew as void. That pack is read through FatFs now, and this function is the rule that keeps
// the offset unsigned the whole way: an Entry (uint64) becomes the two uint32 values a read call takes, and a
// record that cannot exist on FAT32 (offset + length past 4 GiB - 1) is REFUSED, not wrapped into a small one.
struct ReadRange {
    uint32_t offset = 0;
    uint32_t length = 0;
};
bool readRangeFor(const Entry& e, ReadRange* out);

// The pack layout the L2 already uses (firmware/src/map.cpp): z9-15 in "slo", z16 in "slo16", z17 in "slo17".
// Returns nullptr for a zoom no pack covers.
const char* packDirForZoom(int z);

// Binary search for (z, x, y). Returns the record index, or -1 when the tile is not in the pack. The reader is
// called O(log2 count) times, which is what makes a 900,000-tile index usable straight from the card.
int findTile(uint32_t count, RecordReader read, void* ctx, uint8_t z, uint32_t x, uint32_t y);

// ----------------------------------------------------------------------------------------------- block search (S514)
// The plain binary search costs ~14-18 24-byte card reads per tile (measured S514), because every probe is a
// separate seek+read. This search does it in two levels:
//   1. a binary search over FIXED BLOCKS of the index, comparing the block's first record;
//   2. one read of the whole 4 KB block (170 records), searched in RAM.
// The first record of every block is cached in PSRAM lazily: the top of the block search tree is the same for every
// tile, so the expensive part stops touching the card after it has been visited once. A few whole blocks are kept in
// a small LRU, so neighbouring tiles (the normal case: a column, a row) cost no card read at all.
//
// Opening a pack does NOT read the index: the caller sizes the arrays from `count` and they start invalid. Budget:
// z17 has ~5,300 blocks -> ~130 KB of keys; z16 ~33 KB; the z9-15 pack ~11 KB, well under 512 KB for all three.
constexpr uint32_t kBlockRecords = 170;   // 170 * 24 B = 4080 B, one 4 KB card read
constexpr int      kBlockLruSlots = 4;

// Read up to `cap` consecutive records starting at `first` in ONE card read. Returns how many were decoded
// (0 = short read/failure). This is the whole-block read; `RecordReader` above stays the one-record read.
using BlockReader = uint32_t (*)(void* ctx, uint32_t first, Entry* out, uint32_t cap);

// Caller-owned storage. Set every field before the first call; keep the arrays alive while the cache is used.
struct BlockCache {
    Entry*    key       = nullptr;   // [key_cap] first record of each block, filled lazily
    uint8_t*  key_valid = nullptr;   // [key_cap]
    uint32_t  key_cap   = 0;
    Entry*    block     = nullptr;   // [lru_slots * kBlockRecords]
    uint32_t* block_id  = nullptr;   // [lru_slots], 0xFFFFFFFF = empty
    uint32_t* block_got = nullptr;   // [lru_slots], how many records the block read returned
    uint8_t*  block_valid = nullptr; // [lru_slots]
    int       lru_slots = 0;
    int       next      = 0;
};

// How many blocks an index of `count` records has.
uint32_t blockCount(uint32_t count);

// The block-level search. Same answer as findTile for every key, with far fewer card reads once the block-key cache
// is warm. A null/mis-sized cache still gives correct answers, just more reads. `blockRead` may be null: then the
// final block is read through `read` record by record (correct, slower).
int findTileBlocks(uint32_t count, RecordReader read, BlockReader blockRead, void* ctx, BlockCache& cache,
                   uint8_t z, uint32_t x, uint32_t y);

// Slippy-map tile coordinates for a coordinate, in degrees (lon positive east, lat positive north).
uint32_t tileXForLon(double lon, int z);
uint32_t tileYForLat(double lat, int z);
// The same, as a WORLD PIXEL (256 px tiles): where the coordinate itself falls, not the corner of its tile. Used to
// centre the map on a point (S513, Claude): centring on the tile instead put the view up to half a tile off,
// which at z9 is about 0.35 degrees.
int64_t worldPxXForLon(double lon, int z);
int64_t worldPxYForLat(double lat, int z);
// The inverse, for the centre of tile (x, y): the coordinate the tile sits on.
double lonForTileX(uint32_t x, int z);
double latForTileY(uint32_t y, int z);
// S525: the inverse of worldPxXForLon / worldPxYForLat, for an ARBITRARY world pixel (the Map centre). Same
// slippy maths, so a pixel -> coordinate -> pixel round trip is exact to the pixel (host-tested in test_map.cpp).
double lonForWorldPx(int64_t px, int z);
double latForWorldPx(int64_t py, int z);

}  // namespace map
}  // namespace om
