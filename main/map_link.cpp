// SPDX-License-Identifier: MIT
#include "map_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/jpeg_decode.h"   // S506: the P4's hardware JPEG codec (SOC_JPEG_CODEC_SUPPORTED)
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ff.h"   // S513: the pack is read through FatFs, whose FSIZE_t reaches 4 GiB - 1
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jpeg_decoder.h"         // espressif/esp_jpeg: the software decoder, and the fallback
#include "map_clmt.h"             // S514/EST-452: the Fast Seek link map's numbers, retry rule and ownership
#include "map_pack.h"
#include "map_packs.h"           // S534 round T: discovery, per-tile pack choice, the OFF list
#include "map_view.h"
#include "boot_splash.h"         // S551-D: safe animation ticks between boot-time SD/decoder steps (no-op later)
#include "nvs.h"   // S514/EST-447: the MAP rows and the last position live in NVS "mcset"

namespace om {
namespace maplink {

// S534 round T: defined at the end of this file; begin() calls it once the card is mounted.
void discoverPacks();

namespace {

const char* TAG = "tm/map";

constexpr int    kTileSide  = om::map::kTilePx;
constexpr size_t kTileBytes = (size_t)kTileSide * (size_t)kTileSide * 2;

// Decoding touches the card (FATFS, reentrant in this IDF: FF_FS_REENTRANT 1) and one decoder. 12 KiB matches
// the radio task, where the measured headroom after real work was ~9 KB.
constexpr int kWorkerStack = 12288;
// Below the radio task (5) and below everything esp-hosted runs. The P4 has two cores, so this fills tiles on one
// while the panel task composes on the other; at priority 1 it would round-robin with the UI and halve it.
constexpr int kWorkerPriority = 2;

// The pack currently open. One at a time: a tile may need an older pack than the previous tile (two overlapping
// countries), so lookup closes the old pair and opens the new one. The CACHES are per discovered pack (PackCache
// below), not per fixed slot any more: switching folders does not throw away a 3.6 GB pack's block keys or link map.
struct OpenPack {
    int      index     = -1;        // into g_infos / g_pack_cache
    FILE*    idx       = nullptr;   // tiles.idx stays on stdio: at most 21.6 MB, read by record number
    FIL      pack      = {};        // tiles.pack goes through FatFs: 3.6 GB, past what a signed long can seek
    bool     pack_open = false;
    char     drive     = 0;         // the FatFs drive the pack was found on ('0'..'9'), for the log and errors
    uint32_t count     = 0;
    // S514: the block search's PSRAM storage lives in the pack's PackCache and is pointed at here while open.
    om::map::BlockCache block;
    // S514/EST-452: the Fast Seek cluster link map table FatFs is given through `pack.cltbl`. Owned here while
    // open and handed back to the pack's cache in closePack(), exactly once.
    om::map::ClmtTable  clmt;
};

// S534 round T: everything that belongs to ONE discovered pack and survives a zoom (or a folder) change.
struct PackCache {
#if FF_USE_FASTSEEK
    uint32_t* link_table = nullptr;
    uint32_t  link_items = 0;
    uint32_t  link_size  = 0;   // the pack's file size when the map was built
#endif
    om::map::Entry* block_key_storage = nullptr;
    uint8_t*        block_key_valid   = nullptr;
    om::map::Entry* block_lru_storage = nullptr;
    uint32_t*       block_lru_id      = nullptr;
    uint32_t*       block_lru_got     = nullptr;
    uint8_t*        block_lru_valid   = nullptr;
    uint32_t        block_blocks      = 0;
};

OpenPack           g_pack;
om::map::TileCache g_cache;
uint16_t*          g_pixels[om::map::kCacheSlots] = {nullptr};
// T4: which pack decoded each cache slot (-1 = none), so the attribution can follow the tiles actually drawn.
int                g_slot_pack[om::map::kCacheSlots];
// T4: the tile loop's tally for THIS frame. showView() starts a frame; the three draw calls count it.
uint32_t           g_frame_drawn[om::map::kMaxMapPacks] = {};
int                g_frame_z = -1;
// T1: what discovery found, name-sorted, and the caches that belong to each entry.
om::map::PackInfo  g_infos[om::map::kMaxMapPacks];
PackCache          g_pack_cache[om::map::kMaxMapPacks];
char               g_pack_drive[om::map::kMaxMapPacks] = {};
int                g_pack_count = 0;
bool               g_ready = false;

// S514/EST-447: defined with the other MAP-settings helpers at the end of this file; begin() calls it once.
void loadMapSettings();

// The worker's queue: replaced wholesale by showView(), drained one tile at a time.
om::map::TileRequest g_req[om::map::kMaxRequests];
int                  g_req_n = 0;
int                  g_req_i = 0;

SemaphoreHandle_t g_lock = nullptr;   // the cache, the queue, the pixel-slot array
SemaphoreHandle_t g_wake = nullptr;   // the worker's doorbell
TaskHandle_t      g_task = nullptr;

volatile bool g_busy   = false;
volatile bool g_landed = false;

// The hardware decoder, when the P4's JPEG codec comes up. The software decoder is the fallback: a codec that
// refuses to start is a slower map, never a broken one. `g_hw_rejected` remembers a codec the boot check measured
// to draw the wrong picture, so a later begin() cannot bring it back.
jpeg_decoder_handle_t g_hw          = nullptr;
bool                  g_hw_rejected = false;

// S514/EST-443: the old per-column RowHint is GONE. It was the S506 workaround for the ~18-read binary search
// (one full search per column, one 24-byte read per tile after that). The block search now answers a tile in at
// most one 4 KB block read plus the record read, and its key cache makes the tree top free; a hint would ADD a
// record read on every tile whose block is already cached. Host measurement (test_map.cpp): a 15-tile view is
// 166 reads with the plain search and 0.0/tile on the block search once warm.

// S513: a card read that failed is logged ONCE per fill, with its offset. Silence is what made the z17 holes
// invisible for a whole session: the tiles just landed in the failed ring and the map drew void.
bool g_read_fail_logged = false;

// What one drain of the queue cost, logged once, so the glass gives a number instead of a feel. S514: the line
// carries the zoom and the reads per tile, so the next glass test reads the improvement directly.
int      g_fill_tiles    = 0;
int      g_fill_z        = 0;
int64_t  g_fill_start_us = 0;
uint32_t g_card_reads    = 0;   // index records read since the fill started

// ---------------------------------------------------------------------------------------------- card + buffers

bool readRecord(void* ctx, uint32_t i, om::map::Entry* out) {
    FILE* f = static_cast<FILE*>(ctx);
    if (f == nullptr) return false;
    ++g_card_reads;
    if (fseek(f, (long)i * (long)om::map::kIdxRecordBytes, SEEK_SET) != 0) return false;
    uint8_t rec[om::map::kIdxRecordBytes];
    if (fread(rec, 1, sizeof(rec), f) != sizeof(rec)) return false;
    return om::map::decodeEntry(rec, out);
}

// S514: one card read for a whole 4 KB block (up to 170 records). This is the block search's second level, so the
// fill pays one read for the tile's block instead of one per binary-search probe.
uint32_t readBlockRecords(void* ctx, uint32_t first, om::map::Entry* out, uint32_t cap) {
    FILE* f = static_cast<FILE*>(ctx);
    if (f == nullptr || out == nullptr || cap == 0 || cap > om::map::kBlockRecords) return 0;
    if (first >= g_pack.count) return 0;
    uint32_t n = g_pack.count - first;
    if (n > cap) n = cap;
    ++g_card_reads;
    if (fseek(f, (long)first * (long)om::map::kIdxRecordBytes, SEEK_SET) != 0) return 0;
    static uint8_t buf[om::map::kBlockRecords * om::map::kIdxRecordBytes];
    const size_t   want = (size_t)n * om::map::kIdxRecordBytes;
    if (fread(buf, 1, want, f) != want) return 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!om::map::decodeEntry(buf + (size_t)i * om::map::kIdxRecordBytes, &out[i])) return 0;
    }
    return n;
}

// S534 round T: a link map belongs to ONE discovered pack now (g_pack_cache[index].link_*), kept across any
// number of folder/zoom switches. A table is owned by EXACTLY one place: the open pack (g_pack.clmt) or its
// PackCache, never both, so it is freed once at most. Eight packs x ~2 KB of PSRAM.
void freeBlockCache(PackCache& c) {
    heap_caps_free(c.block_key_storage);
    heap_caps_free(c.block_key_valid);
    heap_caps_free(c.block_lru_storage);
    heap_caps_free(c.block_lru_id);
    heap_caps_free(c.block_lru_got);
    heap_caps_free(c.block_lru_valid);
    c.block_key_storage = nullptr;
    c.block_key_valid   = nullptr;
    c.block_lru_storage = nullptr;
    c.block_lru_id      = nullptr;
    c.block_lru_got     = nullptr;
    c.block_lru_valid   = nullptr;
    c.block_blocks      = 0;
}

// Free everything a pack owns except the open handles (closePack() must run first). Called when the user switches
// a pack OFF, and when discovery rebuilds the list.
void freePackCache(int index) {
    if (index < 0 || index >= om::map::kMaxMapPacks) return;
    PackCache& c = g_pack_cache[index];
#if FF_USE_FASTSEEK
    heap_caps_free(c.link_table);
    c.link_table = nullptr;
    c.link_items = 0;
    c.link_size  = 0;
#endif
    freeBlockCache(c);
}

void closePack() {
    // S514/EST-452: the link map is OURS, not FatFs's. Detach it from the FIL before the FIL goes away and take
    // it back from the owner, so this close path (which runs on every reopen) frees it exactly once and a second
    // close frees nothing. heap_caps_free() ignores nullptr, so the slow-seek case needs no branch.
#if FF_USE_FASTSEEK
    g_pack.pack.cltbl = nullptr;   // detach before the FIL goes away (the field exists only with fast seek on)
#endif
    const uint32_t  clmt_items = g_pack.clmt.items;
    uint32_t* const clmt       = g_pack.clmt.drop();
#if FF_USE_FASTSEEK
    // Keep the finished map for the next time THIS pack opens, instead of freeing it. A pack switched off has
    // already had its PackCache freed, so it takes the free() path instead.
    const int      index = (clmt != nullptr && g_pack.pack_open) ? g_pack.index : -1;
    const uint32_t size  = g_pack.pack_open ? (uint32_t)f_size(&g_pack.pack) : 0u;
#endif
    if (g_pack.idx) fclose(g_pack.idx);
    if (g_pack.pack_open) f_close(&g_pack.pack);
#if FF_USE_FASTSEEK
    if (index >= 0 && index < g_pack_count && g_infos[index].on && g_pack_cache[index].link_table == nullptr) {
        g_pack_cache[index].link_table = clmt;
        g_pack_cache[index].link_items = clmt_items;
        g_pack_cache[index].link_size  = size;
    } else {
        heap_caps_free(clmt);
    }
#else
    heap_caps_free(clmt);
#endif
    // The block cache is per pack and stays allocated in its PackCache; only the pointers in the open pack go.
    g_pack = OpenPack{};
}

// The FatFs drive the packs are on. This is NOT guessed and it is not the mount point: the drive letter is
// '0' + the volume index FatFs handed out when the card was mounted
// (managed_components/badgeteam__badge-bsp/targets/tanmatsu/badge_bsp_storage.c:248 calls
// esp_vfs_fat_sdmmc_mount, and IDF components/fatfs/vfs/vfs_fat_sdmmc.c:116,147-152 make that drive from
// ff_diskio_get_drive() — the first free FF_VOLUMES slot). It is "0:" today, but it would be another letter the
// day anything else mounts a FAT volume first. So instead of assuming, the drive is PROBED for the pack we want
// and logged, and the boot log says which one it was.
char probeDrive(const char* dir) {
    char    path[80];
    FILINFO info;
    for (char d = '0'; d <= '9'; d++) {
        snprintf(path, sizeof(path), "%c:/maps/%s/tiles.pack", d, dir);
        if (f_stat(path, &info) == FR_OK && info.fsize > 0) {
            ESP_LOGI(TAG, "fat: the %s pack is on drive %c: (%lu B)", dir, d, (unsigned long)info.fsize);
            return d;
        }
    }
    ESP_LOGW(TAG, "fat: no mounted drive has /maps/%s/tiles.pack (probed 0:-9:)", dir);
    return 0;
}

#if FF_USE_FASTSEEK
// S514/EST-452: FatFs Fast Seek. CONFIG_FATFS_USE_FASTSEEK is 1 (build/tanmatsu/config/sdkconfig.h:913 ->
// ffconf.h FF_USE_FASTSEEK), but f_lseek() only takes its short path when the FIL carries a cluster link map
// table (`cltbl`, ff.c clmt_clust()). Without one it walks the FAT chain from the start of the file to reach any
// LOWER offset, which on slo17 is ~110k cluster entries / ~860 FAT sectors per seek: the 465 ms boot tile and
// most of the ~130 ms a tile inside a z17 fill. Building the table costs ONE such walk, here at open; afterwards
// a seek is a scan of a handful of (length, first cluster) pairs.
//
// Not fatal on any failure: without a table the pack reads exactly as it did in v48, only slower. The FIL is
// never left pointing at a table that has been freed.
void attachLinkMap(int index) {
    // S534 round T: a map this pack had before, if it still fits the file, is attached without a new FAT walk.
    // The cache is the PackCache entry, not a slot derived from the zoom.
    PackCache& c = g_pack_cache[index];
    const char* name = g_infos[index].name;
#if FF_USE_FASTSEEK
    if (c.link_table != nullptr) {
        if (om::map::clmtReusable(c.link_table, c.link_items, c.link_size, (uint32_t)g_pack.pack.obj.sclust,
                                  (uint32_t)f_size(&g_pack.pack)) &&
            g_pack.clmt.adopt(c.link_table, c.link_items)) {
            g_pack.pack.cltbl = c.link_table;
            ESP_LOGI(TAG, "%s: fast seek on, link map reused (%u fragment(s), no FAT walk)", name,
                     (unsigned)om::map::clmtFragmentsForItems(c.link_table[0]));
            c.link_table = nullptr;   // ownership moved to the open pack
            c.link_items = 0;
            c.link_size  = 0;
            return;
        }
        heap_caps_free(c.link_table);   // stale or not adoptable: build a fresh one below
        c.link_table = nullptr;
        c.link_items = 0;
        c.link_size  = 0;
    }
#endif
    uint32_t items = om::map::clmtItemsForFragments(om::map::kClmtFirstTryFragments);
    for (int attempt = 1; attempt <= 2; attempt++) {
        const size_t bytes = (size_t)items * sizeof(uint32_t);
        // PSRAM: a few KB next to the block index, and the map's budget is PSRAM. tbl[0] must be the table's
        // size in DWORDs before the call — that is the only field the driver reads before it writes.
        uint32_t* tbl = (uint32_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        if (tbl == nullptr) {
            ESP_LOGW(TAG, "%s: no PSRAM for the fast-seek link map (%u B): seeking as before", name,
                     (unsigned)bytes);
            return;
        }
        tbl[0]            = items;
        g_pack.pack.cltbl = tbl;
        const FRESULT fr  = f_lseek(&g_pack.pack, CREATE_LINKMAP);
        if (fr == FR_OK) {
            // tbl[0] now holds the DWORDs the driver USED (2 + 2 * fragments), which is the fragment count.
            if (!g_pack.clmt.adopt(tbl, items)) {   // cannot happen: closePack() dropped the previous one
                g_pack.pack.cltbl = nullptr;
                heap_caps_free(tbl);
                ESP_LOGW(TAG, "%s: fast seek off (the previous link map was still held): seeking as before", name);
                return;
            }
            ESP_LOGI(TAG, "%s: fast seek on, link map %u fragment(s), %u B", name,
                     (unsigned)om::map::clmtFragmentsForItems(tbl[0]), (unsigned)bytes);
            return;
        }
        // Too small: the driver wrote the size it needs into tbl[0]. Detach and read it before the free.
        g_pack.pack.cltbl = nullptr;
        const uint32_t           needed = tbl[0];
        heap_caps_free(tbl);
        const om::map::ClmtRetry again  = om::map::clmtRetry(needed, items);
        if (!again.retry) {
            ESP_LOGW(TAG, "%s: fast seek off (f_lseek CREATE_LINKMAP: %d, %u DWORD(s) needed): seeking as before",
                     name, (int)fr, (unsigned)needed);
            return;
        }
        ESP_LOGI(TAG, "%s: the pack needs a %u-DWORD link map (%u B); retrying once", name, (unsigned)again.items,
                 (unsigned)(again.items * sizeof(uint32_t)));
        items = again.items;
    }
    ESP_LOGW(TAG, "%s: fast seek off after two tries: seeking as before", name);
}
#endif

// Size (or reuse) a discovered pack's block-search PSRAM. Allocation only — no index reads at open; the block
// keys fill lazily. The storage lives in the PackCache so a return to this pack keeps it warm; the same numbers
// per pack as before (keys: one Entry per block; LRU: kBlockLruSlots x kBlockRecords Entries).
bool ensureBlockCache(int index, uint32_t count) {
    PackCache&     c      = g_pack_cache[index];
    const uint32_t blocks = om::map::blockCount(count);
    if (c.block_key_storage != nullptr && c.block_blocks == blocks) return true;
    freeBlockCache(c);

    c.block_key_storage = (om::map::Entry*)heap_caps_malloc((size_t)blocks * sizeof(om::map::Entry),
                                                            MALLOC_CAP_SPIRAM);
    c.block_key_valid   = (uint8_t*)heap_caps_calloc(blocks, 1, MALLOC_CAP_SPIRAM);
    c.block_lru_storage = (om::map::Entry*)heap_caps_malloc(
        (size_t)om::map::kBlockLruSlots * om::map::kBlockRecords * sizeof(om::map::Entry), MALLOC_CAP_SPIRAM);
    c.block_lru_id    = (uint32_t*)heap_caps_calloc(om::map::kBlockLruSlots, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    c.block_lru_got   = (uint32_t*)heap_caps_calloc(om::map::kBlockLruSlots, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    c.block_lru_valid = (uint8_t*)heap_caps_calloc(om::map::kBlockLruSlots, 1, MALLOC_CAP_SPIRAM);
    if (c.block_key_storage == nullptr || c.block_key_valid == nullptr || c.block_lru_storage == nullptr ||
        c.block_lru_id == nullptr || c.block_lru_got == nullptr || c.block_lru_valid == nullptr) {
        freeBlockCache(c);
        return false;
    }
    c.block_blocks = blocks;
    return true;
}

// Open discovered pack `index`, reusing it when it is already the open one. Single-owner: the worker task, or
// boot before any view exists. The FIL lives here and is closed in closePack() — the om-map worker is the only
// opener, which is what keeps the mount's open-file count at two.
bool ensurePackIndex(int index) {
    if (index < 0 || index >= g_pack_count) return false;
    if (g_pack.index == index && g_pack.idx != nullptr && g_pack.pack_open) return true;
    closePack();
    om::map::PackInfo& p = g_infos[index];
    if (!p.present || !p.on) return false;
    const char* dir  = p.name;
    char        drive = (index < om::map::kMaxMapPacks) ? g_pack_drive[index] : 0;
    if (drive == 0) drive = probeDrive(dir);
    if (drive == 0) return false;

    char idxPath[80], packPath[80];
    // S513 (Claude, review of EST-428): the index stays on STDIO, so it needs the VFS mount path. A FatFs drive
    // path ("0:/...") matches no VFS prefix (components/vfs/vfs.c:845 matches by path_prefix, here "/sdcard"),
    // so fopen() on it fails and EVERY pack would refuse to open. Only the pack goes through FatFs.
    snprintf(idxPath, sizeof(idxPath), "/sdcard/maps/%s/tiles.idx", dir);
    snprintf(packPath, sizeof(packPath), "%c:/maps/%s/tiles.pack", drive, dir);
    FILE* idx = fopen(idxPath, "rb");
    if (idx == nullptr) {
        ESP_LOGW(TAG, "%s: not on the card", idxPath);
        return false;
    }
    if (fseek(idx, 0, SEEK_END) != 0) {
        fclose(idx);
        return false;
    }
    const long size = ftell(idx);
    if (size <= 0 || (size % (long)om::map::kIdxRecordBytes) != 0) {
        ESP_LOGW(TAG, "%s: %ld bytes is not whole records", idxPath, size);
        fclose(idx);
        return false;
    }
    // Opened straight into the OpenPack, so there is no FIL copy to get wrong: one owner, closed in closePack().
    const FRESULT fr = f_open(&g_pack.pack, packPath, FA_READ);
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "%s: f_open failed (%d)", packPath, (int)fr);
        g_pack.pack = FIL{};
        fclose(idx);
        return false;
    }
    g_pack.index     = index;
    g_pack.idx       = idx;
    g_pack.pack_open = true;
    g_pack.drive     = drive;
    g_pack.count     = (uint32_t)(size / (long)om::map::kIdxRecordBytes);
    p.tiles          = g_pack.count;   // the index is the authority for the count

    g_pack.block = om::map::BlockCache{};
    if (ensureBlockCache(index, g_pack.count)) {
        PackCache& c           = g_pack_cache[index];
        g_pack.block.key       = c.block_key_storage;
        g_pack.block.key_valid = c.block_key_valid;
        g_pack.block.key_cap   = c.block_blocks;
        g_pack.block.block     = c.block_lru_storage;
        g_pack.block.block_id  = c.block_lru_id;
        g_pack.block.block_got = c.block_lru_got;
        g_pack.block.block_valid = c.block_lru_valid;
        g_pack.block.lru_slots   = om::map::kBlockLruSlots;
        g_pack.block.next        = 0;
        ESP_LOGI(TAG, "%s: block index %u block(s), %u B keys + %u B LRU", dir, (unsigned)c.block_blocks,
                 (unsigned)(c.block_blocks * sizeof(om::map::Entry)),
                 (unsigned)(om::map::kBlockLruSlots * om::map::kBlockRecords * sizeof(om::map::Entry)));
    } else {
        ESP_LOGW(TAG, "%s: no PSRAM for the block index; binary search per tile", dir);
    }
    ESP_LOGI(TAG, "%s: pack open on drive %c:, %u tiles, %lu B (z%d-%d)", dir, drive, (unsigned)g_pack.count,
             (unsigned long)f_size(&g_pack.pack), p.min_zoom, p.max_zoom);
#if FF_USE_FASTSEEK
    // S514/EST-452: last, so the open's own numbers are logged first and a slow map build cannot be mistaken for
    // a slow open. A failure here leaves the pack usable (slow seeks), which is exactly v48's behaviour.
    attachLinkMap(index);
#endif
    return true;
}

// A buffer the hardware codec may touch. Both directions go through the codec's own allocator, as its example
// does: the output must be cache-line aligned in address AND size (a plain heap_caps_malloc is not), and the
// input is what the codec's DMA reads back out of PSRAM.
void* allocDecoderMem(size_t bytes, jpeg_dec_buffer_alloc_direction_t dir) {
    jpeg_decode_memory_alloc_cfg_t mc = {};
    mc.buffer_direction               = dir;
    size_t got                        = 0;
    void*  p                          = jpeg_alloc_decoder_mem(bytes, &mc, &got);
    if (p == nullptr) {
        ESP_LOGE(TAG, "no PSRAM for %u bytes (%s buffer)", (unsigned)bytes,
                 dir == JPEG_DEC_ALLOC_OUTPUT_BUFFER ? "output" : "input");
    }
    return p;
}

uint16_t* allocTileBuffer() { return (uint16_t*)allocDecoderMem(kTileBytes, JPEG_DEC_ALLOC_OUTPUT_BUFFER); }

uint16_t* slotPixels(int slot) {
    if (slot < 0 || slot >= om::map::kCacheSlots) return nullptr;
    if (g_pixels[slot] == nullptr) g_pixels[slot] = allocTileBuffer();
    return g_pixels[slot];
}

// ---------------------------------------------------------------------------------------------- index lookup

int findRecord(uint8_t z, uint32_t x, uint32_t y) {
    // S514: the block search when its PSRAM is there, the old binary search otherwise. Same answer either way;
    // the host test pins that equality on a synthetic index.
    if (g_pack.block.key_cap > 0) {
        return om::map::findTileBlocks(g_pack.count, readRecord, readBlockRecords, g_pack.idx, g_pack.block, z, x, y);
    }
    return om::map::findTile(g_pack.count, readRecord, g_pack.idx, z, x, y);
}

bool lookupEntry(uint8_t z, uint32_t x, uint32_t y, om::map::Entry* out) {
    // S514: no column hint any more — the block search reads the block once and the key cache makes the tree top
    // free, so a hint's extra record read would only add card traffic (see the comment above findRecord).
    const int record = findRecord(z, x, y);
    if (record < 0) return false;   // a hole in the pack
    return readRecord(g_pack.idx, (uint32_t)record, out);
}

// Read the compressed bytes of one tile into a fresh PSRAM buffer. nullptr = no candidate pack has it, or the card
// refused. The caller frees it. T2: the candidates are in NAME order, so this tries the first, then the next; a
// pack whose known bounds exclude the tile never reaches ensurePackIndex() and touches no card. The pack that
// served the tile comes back in `out_pack` for the attribution.
//
// S513: the read is f_lseek/f_read on the FatFs FIL, NOT fseek/fread. picolibc's off_t is a signed 32-bit long, so
// `(long)e.offset` turned every z17 offset past 2^31-1 negative, fseek returned -1, and the tile became a silent
// hole in the failed ring (Maribor, Ptuj, Murska Sobota, Krsko). FSIZE_t here is a 32-bit UNSIGNED DWORD
// (ffconf.h:282 FF_FS_EXFAT 0 -> ff.h:82), so the whole 4 GiB - 1 is reachable; FF_FS_REENTRANT is 1
// (ffconf.h:326), so a direct call is safe next to the VFS.
uint8_t* readTileBytes(uint8_t z, uint32_t x, uint32_t y, uint32_t* out_len, int* out_pack) {
    int       candidates[om::map::kMaxMapPacks];
    const int n = om::map::packCandidates(g_infos, g_pack_count, (int)z, x, y, candidates,
                                          om::map::kMaxMapPacks);
    for (int k = 0; k < n; ++k) {
        const int index = candidates[k];
        if (!ensurePackIndex(index)) continue;
        om::map::Entry e;
        if (!lookupEntry(z, x, y, &e)) continue;   // a hole here: the next pack may still have the tile

        om::map::ReadRange rr;
        if (!om::map::readRangeFor(e, &rr)) {
            // Cannot be a FAT32 range: say so with the numbers instead of seeking somewhere else on the card.
            if (!g_read_fail_logged) {
                g_read_fail_logged = true;
                ESP_LOGE(TAG,
                         "z%d %u/%u: offset %llu + %u B is past 4 GiB - 1, not a FAT32 tile (logged once per fill)",
                         z, (unsigned)x, (unsigned)y, (unsigned long long)e.offset, (unsigned)e.length);
            }
            continue;
        }

        uint8_t* raw = (uint8_t*)allocDecoderMem(rr.length, JPEG_DEC_ALLOC_INPUT_BUFFER);
        if (raw == nullptr) return nullptr;
        UINT          br   = 0;
        const FRESULT seek = f_lseek(&g_pack.pack, (FSIZE_t)rr.offset);
        const FRESULT read = (seek == FR_OK) ? f_read(&g_pack.pack, raw, rr.length, &br) : seek;
        if (seek != FR_OK || read != FR_OK || br != rr.length) {
            // Once per fill: a hole must never be silent again, and a flood of the same line is not more information.
            if (!g_read_fail_logged) {
                g_read_fail_logged = true;
                ESP_LOGE(TAG, "z%d %u/%u: READ FAILED at offset %u (%u B, seek %d read %d got %u) on drive %c: "
                              "- logged once per fill",
                         z, (unsigned)x, (unsigned)y, (unsigned)rr.offset, (unsigned)rr.length, (int)seek,
                         (int)read, (unsigned)br, g_pack.drive);
            }
            heap_caps_free(raw);
            continue;
        }
        *out_len = rr.length;
        if (out_pack != nullptr) *out_pack = index;
        return raw;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------- decoders
// The software decoder is the REFERENCE: its pixels are what was confirmed on the glass in S503. The hardware
// codec is only allowed to draw tiles if it can reproduce them, which is decided at boot (verifyDecoders) rather
// than assumed. A fast map with wrong colours is worse than a slower correct one.
jpeg_dec_rgb_element_order_t g_hw_order = JPEG_DEC_RGB_ELEMENT_ORDER_RGB;
jpeg_yuv_rgb_conv_std_t     g_hw_conv  = JPEG_YUV_RGB_CONV_STD_BT601;

bool decodeHwWith(const uint8_t* raw, uint32_t len, uint16_t* out, jpeg_dec_rgb_element_order_t order,
                  jpeg_yuv_rgb_conv_std_t conv, bool quiet) {
    if (g_hw == nullptr) return false;
    jpeg_decode_cfg_t cfg = {};
    cfg.output_format     = JPEG_DECODE_OUT_FORMAT_RGB565;
    cfg.rgb_order         = order;
    cfg.conv_std          = conv;
    uint32_t        out_size = 0;
    const esp_err_t err =
        jpeg_decoder_process(g_hw, &cfg, raw, len, (uint8_t*)out, (uint32_t)kTileBytes, &out_size);
    if (err != ESP_OK) {
        if (!quiet) ESP_LOGW(TAG, "hardware decode failed (%d); software fallback", (int)err);
        return false;
    }
    if (out_size != kTileBytes) {
        if (!quiet) {
            ESP_LOGW(TAG, "hardware decode produced %u bytes, expected %u", (unsigned)out_size, (unsigned)kTileBytes);
        }
        return false;
    }
    return true;
}

bool decodeHw(const uint8_t* raw, uint32_t len, uint16_t* out) {
    return decodeHwWith(raw, len, out, g_hw_order, g_hw_conv, false);
}


bool decodeSw(const uint8_t* raw, uint32_t len, uint16_t* out, int* out_w, int* out_h) {
    esp_jpeg_image_cfg_t    cfg  = {};
    esp_jpeg_image_output_t info = {};
    cfg.indata                   = const_cast<uint8_t*>(raw);   // esp_jpeg takes a non-const pointer but only reads
    cfg.indata_size              = len;
    cfg.outbuf                   = (uint8_t*)out;
    cfg.outbuf_size              = (uint32_t)kTileBytes;
    cfg.out_format               = JPEG_IMAGE_FORMAT_RGB565;
    cfg.out_scale                = JPEG_IMAGE_SCALE_0;
    const esp_err_t err          = esp_jpeg_decode(&cfg, &info);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "software decode failed (%d)", (int)err);
        return false;
    }
    if (info.width != kTileSide || info.height != kTileSide) {
        ESP_LOGW(TAG, "tile is %ux%u, not %d square", (unsigned)info.width, (unsigned)info.height, kTileSide);
    }
    if (out_w) *out_w = (int)info.width;
    if (out_h) *out_h = (int)info.height;
    return true;
}

// Read and decode one tile into `out`. Single-owner (the worker, or boot before any view exists). `used_pack` is
// the candidate that served it, for the attribution tally; -1 when nothing was read or the decode failed.
bool decodeInto(uint8_t z, uint32_t x, uint32_t y, uint16_t* out, int* out_w, int* out_h, bool* used_hw,
                int* used_pack) {
    uint32_t len  = 0;
    int      pack = -1;
    uint8_t* raw  = readTileBytes(z, x, y, &len, &pack);
    if (raw == nullptr) return false;
    bool ok = decodeHw(raw, len, out);
    if (used_hw) *used_hw = ok;
    if (ok) {
        if (out_w) *out_w = kTileSide;
        if (out_h) *out_h = kTileSide;
    } else {
        ok = decodeSw(raw, len, out, out_w, out_h);
    }
    heap_caps_free(raw);
    if (used_pack) *used_pack = ok ? pack : -1;
    return ok;
}

void logFill() {
    if (g_fill_tiles == 0) return;
    const long total_ms = (long)((esp_timer_get_time() - g_fill_start_us) / 1000);
    // S514/EST-443 item 3: the zoom and the reads per tile, so the next glass test reads the improvement directly:
    // "fill z15: 12 tile(s) in 309 ms (73 card reads, 6.1/tile, hardware decode)".
    ESP_LOGI(TAG, "fill z%d: %d tile(s) in %ld ms (%u card reads, %.1f/tile, %s decode)", g_fill_z, g_fill_tiles,
             total_ms, (unsigned)g_card_reads, (double)g_card_reads / (double)g_fill_tiles,
             g_hw ? "hardware" : "software");
    g_fill_tiles = 0;
}

// ---------------------------------------------------------------------------------------------- the worker

void fillTask(void*) {
    for (;;) {
        xSemaphoreTake(g_wake, portMAX_DELAY);
        for (;;) {
            uint8_t   z    = 0;
            uint32_t  x    = 0;
            uint32_t  y    = 0;
            int       slot = -1;
            uint16_t* out  = nullptr;

            // Pick and reserve in one critical section, so a re-plan from the page can never pair a tile with the
            // wrong zoom's pack, or hand the same tile to a second decode.
            xSemaphoreTake(g_lock, portMAX_DELAY);
            while (g_req_i < g_req_n) {
                const om::map::TileRequest r = g_req[g_req_i++];
                if (g_cache.stateOf(r.z, r.x, r.y) != om::map::SlotState::Empty) continue;   // cached / in flight
                if (g_cache.isFailed(r.z, r.x, r.y)) continue;                              // a known hole
                slot = g_cache.take(r.z, r.x, r.y);
                if (slot >= 0) {
                    z   = r.z;
                    x   = r.x;
                    y   = r.y;
                    out = slotPixels(slot);
                }
                break;   // take() never fails with one worker, but if it did the list would be retried below
            }
            const bool drained = (g_req_i >= g_req_n);
            if (slot < 0 && drained) g_busy = false;
            xSemaphoreGive(g_lock);

            if (slot < 0) {
                if (drained) {
                    logFill();
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }

            const int64_t t0       = esp_timer_get_time();
            bool          used_hw  = false;
            int           used_pack = -1;
            const bool    ok =
                (out != nullptr) && decodeInto(z, x, y, out, nullptr, nullptr, &used_hw, &used_pack);
            const long    us      = (long)(esp_timer_get_time() - t0);

            xSemaphoreTake(g_lock, portMAX_DELAY);
            g_cache.commit(slot, ok);
            g_slot_pack[slot] = ok ? used_pack : -1;
            ++g_fill_tiles;
            g_landed = true;
            xSemaphoreGive(g_lock);

            if (ok) {
                ESP_LOGD(TAG, "z%d %u/%u decoded in %ld ms (%s)", z, (unsigned)x, (unsigned)y, us / 1000,
                         used_hw ? "hw" : "sw");
            }
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------- public API

void begin() {
    if (g_lock == nullptr) g_lock = xSemaphoreCreateMutex();
    if (g_wake == nullptr) g_wake = xSemaphoreCreateBinary();
    loadMapSettings();   // S514/EST-447: NVS is up by now (app_main initialises it before the card mount)
    // T1: the card is mounted before begin() (app_main's mountSd()), so this is the boot discovery; a later
    // begin() after a remount rediscovers and rebuilds the same per-pack caches.
    discoverPacks();

    // Once the boot check has refused the codec, it stays refused: begin() can be called again (card remount) and
    // must not quietly resurrect a decoder that was measured to draw the wrong picture.
    if (g_hw == nullptr && !g_hw_rejected) {
        jpeg_decode_engine_cfg_t cfg = {};
        cfg.intr_priority            = 0;
        cfg.timeout_ms               = 1000;
        const esp_err_t err          = jpeg_new_decoder_engine(&cfg, &g_hw);
        if (err != ESP_OK) {
            g_hw = nullptr;
            ESP_LOGW(TAG, "no hardware JPEG decoder (%d): software decode, about 57 ms a tile", (int)err);
        } else {
            ESP_LOGI(TAG, "jpeg: the P4's hardware decoder is up");
        }
    }

    if (g_task == nullptr && g_lock != nullptr && g_wake != nullptr) {
        if (xTaskCreate(fillTask, "om-map", kWorkerStack, nullptr, kWorkerPriority, &g_task) != pdPASS) {
            g_task = nullptr;
            ESP_LOGE(TAG, "no task for the tile worker: the map will not fill in");
        }
    }

    if (g_lock) xSemaphoreTake(g_lock, portMAX_DELAY);
    g_cache.reset();
    for (int i = 0; i < om::map::kCacheSlots; ++i) g_slot_pack[i] = -1;
    for (int i = 0; i < om::map::kMaxMapPacks; ++i) g_frame_drawn[i] = 0;
    g_frame_z = -1;
    g_req_n = g_req_i = 0;
    g_busy            = false;
    g_landed          = false;
    if (g_lock) xSemaphoreGive(g_lock);
    g_ready = true;
}

bool ready() { return g_ready; }

bool drawTile(uint8_t z, uint32_t x, uint32_t y, int dx, int dy, TileBlit blit, void* ctx) {
    if (!g_ready || g_lock == nullptr || blit == nullptr) return false;
    // A short take, not portMAX_DELAY: if the worker ever held the lock for longer than a moment, the page skips
    // this tile for one frame instead of freezing the UI on a key press.
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const int slot = g_cache.find(z, x, y);
    if (slot < 0 || g_pixels[slot] == nullptr) {
        xSemaphoreGive(g_lock);
        return false;   // not decoded yet: the page leaves the void colour, the worker brings it
    }
    // The copy happens under the lock: one tile is a fraction of a millisecond of memcpy, and the worker must not
    // evict this buffer while it is being read.
    blit(g_pixels[slot], kTileSide, kTileSide, dx, dy, ctx);
    if (g_slot_pack[slot] >= 0 && g_slot_pack[slot] < g_pack_count && g_infos[g_slot_pack[slot]].on)
        ++g_frame_drawn[g_slot_pack[slot]];
    xSemaphoreGive(g_lock);
    return true;
}

bool drawTileScaled(uint8_t z, uint32_t x, uint32_t y, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                    int dh, TileBlitScaled blit, void* ctx) {
    if (!g_ready || g_lock == nullptr || blit == nullptr) return false;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
    if (sx < 0 || sy < 0 || sx + sw > kTileSide || sy + sh > kTileSide) return false;
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    // peek(), NOT find(): a placeholder must not touch the LRU and evict a tile the fill is about to use.
    const int slot = g_cache.peek(z, x, y);
    if (slot < 0 || g_pixels[slot] == nullptr) {
        xSemaphoreGive(g_lock);
        return false;
    }
    blit(g_pixels[slot], kTileSide, kTileSide, sx, sy, sw, sh, dx, dy, dw, dh, ctx);
    if (g_slot_pack[slot] >= 0 && g_slot_pack[slot] < g_pack_count && g_infos[g_slot_pack[slot]].on)
        ++g_frame_drawn[g_slot_pack[slot]];
    xSemaphoreGive(g_lock);
    return true;
}

bool drawTileScaledAt(uint8_t z, uint32_t x, uint32_t y, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                      int dh, TileBlitScaled blit, void* ctx) {
    if (!g_ready || g_lock == nullptr || blit == nullptr) return false;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
    if (sx < 0 || sy < 0 || sx + sw > kTileSide || sy + sh > kTileSide) return false;
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    // find(), NOT peek(): this tile is being DRAWN, so the LRU must see the read (a half-step view keeps the
    // same z+1 tiles for a pan, and the ones just drawn must not become the next eviction victims).
    const int slot = g_cache.find(z, x, y);
    if (slot < 0 || g_pixels[slot] == nullptr) {
        xSemaphoreGive(g_lock);
        return false;
    }
    blit(g_pixels[slot], kTileSide, kTileSide, sx, sy, sw, sh, dx, dy, dw, dh, ctx);
    if (g_slot_pack[slot] >= 0 && g_slot_pack[slot] < g_pack_count && g_infos[g_slot_pack[slot]].on)
        ++g_frame_drawn[g_slot_pack[slot]];
    xSemaphoreGive(g_lock);
    return true;
}

int showView(uint8_t z, const om::map::ViewTiles& vt) {
    if (!g_ready || g_lock == nullptr) return 0;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    // T4: this call starts the frame's visible-tile pass; the three draw calls count what each pack put on screen.
    g_frame_z = z;
    for (int i = 0; i < om::map::kMaxMapPacks; ++i) g_frame_drawn[i] = 0;
    const int n = om::map::planTiles(vt, z, g_cache, g_req, om::map::kMaxRequests);
    if (n < 0) {
        xSemaphoreGive(g_lock);
        ESP_LOGW(TAG, "view needs %d tiles, more than the queue's %d", vt.count, (int)om::map::kMaxRequests);
        return -1;
    }
    g_req_n = n;
    g_req_i = 0;
    if (n > 0) {
        if (!g_busy || g_fill_z != z) {   // a new fill (or a zoom mid-fill): reset the accounting
            g_fill_tiles       = 0;
            g_fill_z           = z;
            g_card_reads       = 0;
            g_read_fail_logged = false;   // one read failure per fill is logged, not one per tile
            g_fill_start_us    = esp_timer_get_time();
        }
        g_busy = true;
    }
    xSemaphoreGive(g_lock);
    if (n > 0) xSemaphoreGive(g_wake);
    return n;
}

bool busy() { return g_busy; }

bool takeLanded() {
    if (!g_landed) return false;
    g_landed = false;
    return true;
}

// ---------------------------------------------------------------------------------------------- boot checks

// One probe point: read and decode a single tile at `z` and log the numbers. Shared by both probe points so the
// second one cannot drift from the first.
void probeOne(int z, double lat, double lon) {
    const uint32_t tx = om::map::tileXForLon(lon, z);
    const uint32_t ty = om::map::tileYForLat(lat, z);

    xSemaphoreTake(g_lock, portMAX_DELAY);
    const int       slot = g_cache.take((uint8_t)z, tx, ty);
    uint16_t* const out  = slotPixels(slot);
    xSemaphoreGive(g_lock);
    if (slot < 0 || out == nullptr) {
        ESP_LOGW(TAG, "z%d %u/%u: no cache slot", z, (unsigned)tx, (unsigned)ty);
        return;
    }

    const int64_t t0      = esp_timer_get_time();
    int           w = 0, h = 0;
    bool          used_hw = false;
    int           used_pack = -1;
    const bool    ok      = decodeInto((uint8_t)z, tx, ty, out, &w, &h, &used_hw, &used_pack);
    const long    us      = (long)(esp_timer_get_time() - t0);

    xSemaphoreTake(g_lock, portMAX_DELAY);
    g_cache.commit(slot, ok);
    g_slot_pack[slot] = ok ? used_pack : -1;
    xSemaphoreGive(g_lock);

    if (!ok) {
        ESP_LOGW(TAG, "z%d %u/%u: not available", z, (unsigned)tx, (unsigned)ty);
        return;
    }
    ESP_LOGI(TAG, "z%d tile %u/%u -> %dx%d in %ld ms (%s), px0 0x%04X", z, (unsigned)tx, (unsigned)ty, w, h,
             us / 1000, used_hw ? "hw" : "sw", out[0]);
}

void probe(double lat, double lon) {
    if (!g_ready || g_lock == nullptr) return;
    g_read_fail_logged = false;   // a boot probe reports its own failure, even if a fill already logged one
    ESP_LOGI(TAG, "probe: %.5f, %.5f (%s decoder)", lat, lon, g_hw ? "hardware" : "software");
    for (int z = 16; z >= 15; z--) {
        probeOne(z, lat, lon);
        // S551-D: between tiles probeOne() has closed/finished its read and decode; no lock is held.
        om::bootsplash::tick();
    }

    // S513: the SECOND probe point, and the reason it exists — this one is z17 on the far side of the 2 GiB mark of
    // slo17 (offset ~2.49 GB), which the old signed-long fseek() could not read at all. If the boot log shows this
    // line with real pixels, the FatFs path reaches the whole pack; if it does not, the line says so with an offset.
    ESP_LOGI(TAG, "probe: %.5f, %.5f (east, past 2 GiB of slo17)", 46.5547, 15.6459);
    probeOne(17, 46.5547, 15.6459);
    om::bootsplash::tick();
}

// Mean per-pixel channel distance between two RGB565 buffers, over a sample. Small (a few LSB) means "the same
// picture decoded by two implementations"; large means a different picture, or a different colour conversion.
int pixelDistance(const uint16_t* a, const uint16_t* b) {
    const size_t step = 16;   // 4096 samples: plenty for a colour decision, cheap at boot
    long         sum  = 0;
    int          n    = 0;
    for (size_t i = 0; i < (size_t)kTileSide * (size_t)kTileSide; i += step) {
        const uint16_t x = a[i];
        const uint16_t y = b[i];
        const int      dr = (int)((x >> 11) & 0x1F) - (int)((y >> 11) & 0x1F);
        const int      dg = (int)((x >> 5) & 0x3F) - (int)((y >> 5) & 0x3F);
        const int      db = (int)(x & 0x1F) - (int)(y & 0x1F);
        sum += (dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db);
        ++n;
    }
    return n ? (int)(sum / n) : 9999;
}

// Above this mean channel distance the hardware codec is not producing the reference picture (the two decoders
// legitimately differ by a couple of LSB; a wrong colour conversion is tens).
constexpr int kMaxHwDistance = 12;

void verifyDecoders(double lat, double lon) {
    if (!g_ready || g_lock == nullptr) return;
    if (g_hw == nullptr) {
        ESP_LOGW(TAG, "decoder check: no hardware decoder, software only");
        return;
    }
    const int      z  = 16;
    const uint32_t tx = om::map::tileXForLon(lon, z);
    const uint32_t ty = om::map::tileYForLat(lat, z);

    uint32_t len = 0;
    uint8_t* raw = readTileBytes((uint8_t)z, tx, ty, &len, nullptr);
    if (raw == nullptr) {
        ESP_LOGW(TAG, "decoder check: no tile to compare");
        return;
    }
    uint16_t* hw_px = allocTileBuffer();
    uint16_t* sw_px = allocTileBuffer();
    if (hw_px == nullptr || sw_px == nullptr) {
        if (hw_px) heap_caps_free(hw_px);
        if (sw_px) heap_caps_free(sw_px);
        heap_caps_free(raw);
        return;
    }

    // The tile's size from its own header. Its `sample_method` field is NOT trustworthy here: on this IDF build
    // jpeg_decoder_get_info left it unset and the first build logged 942682966, so only the size is reported.
    jpeg_decode_picture_info_t pic = {};
    if (jpeg_decoder_get_info(raw, len, &pic) == ESP_OK) {
        ESP_LOGI(TAG, "decoder check: tile %ux%u", (unsigned)pic.width, (unsigned)pic.height);
    }

    // The reference: the software decoder, the one whose pixels were confirmed on the glass.
    const int64_t t1    = esp_timer_get_time();
    const bool    sw_ok = decodeSw(raw, len, sw_px, nullptr, nullptr);
    const long    sw_us = (long)(esp_timer_get_time() - t1);
    // S551-D: the tile read is done and no lock is held; tick the splash between decoder passes.
    om::bootsplash::tick();
    if (!sw_ok) {
        ESP_LOGW(TAG, "decoder check: the software decoder failed; hardware left as configured");
        heap_caps_free(hw_px);
        heap_caps_free(sw_px);
        heap_caps_free(raw);
        return;
    }

    // Every colour option the driver offers, scored against the reference.
    struct Combo {
        jpeg_dec_rgb_element_order_t order;
        jpeg_yuv_rgb_conv_std_t      conv;
        const char*                  name;
    };
    const Combo combos[] = {
        {JPEG_DEC_RGB_ELEMENT_ORDER_RGB, JPEG_YUV_RGB_CONV_STD_BT601, "RGB/BT601"},
        {JPEG_DEC_RGB_ELEMENT_ORDER_RGB, JPEG_YUV_RGB_CONV_STD_BT709, "RGB/BT709"},
        {JPEG_DEC_RGB_ELEMENT_ORDER_BGR, JPEG_YUV_RGB_CONV_STD_BT601, "BGR/BT601"},
        {JPEG_DEC_RGB_ELEMENT_ORDER_BGR, JPEG_YUV_RGB_CONV_STD_BT709, "BGR/BT709"},
    };
    int  best_dist = 9999;
    int  best_i    = -1;
    long best_us   = 0;
    for (int i = 0; i < 4; i++) {
        // S551-D: between hardware colour passes; no SD transaction or lock is in progress.
        om::bootsplash::tick();
        const int64_t t0 = esp_timer_get_time();
        if (!decodeHwWith(raw, len, hw_px, combos[i].order, combos[i].conv, true)) {
            ESP_LOGW(TAG, "decoder check: %s -> decode refused", combos[i].name);
            continue;
        }
        const long us   = (long)(esp_timer_get_time() - t0);
        const int  dist = pixelDistance(hw_px, sw_px);
        ESP_LOGI(TAG, "decoder check: %s -> %ld ms, distance %d (px0 0x%04X vs 0x%04X)", combos[i].name, us / 1000,
                 dist, hw_px[0], sw_px[0]);
        if (dist < best_dist) {
            best_dist = dist;
            best_i    = i;
            best_us   = us;
        }
    }

    if (best_i >= 0 && best_dist <= kMaxHwDistance) {
        g_hw_order = combos[best_i].order;
        g_hw_conv  = combos[best_i].conv;
        ESP_LOGI(TAG, "decoder check: using hardware decode, %s (distance %d, %ld ms vs sw %ld ms)",
                 combos[best_i].name, best_dist, best_us / 1000, sw_us / 1000);
    } else {
        // Correct colours matter more than speed, and this is decided from a measurement, not a guess.
        jpeg_del_decoder_engine(g_hw);
        g_hw          = nullptr;
        g_hw_rejected = true;
        ESP_LOGW(TAG,
                 "decoder check: NO hardware colour option matches the reference (best %d > %d): hardware decode "
                 "DISABLED, software decode in use (about %ld ms a tile)",
                 best_dist, kMaxHwDistance, sw_us / 1000);
    }

    heap_caps_free(hw_px);
    heap_caps_free(sw_px);
    heap_caps_free(raw);
}

// ------------------------------------------------------------------------- S514/EST-447: the MAP settings
// NVS "mcset": mapstart (u8), mapzoom (u8), lastz/lastwx/lastwy. The choices and the write timing are
// core/map_settings.h; this file only persists them. The caches are filled by begin() (NVS is already up:
// app_main initialises it before the card is mounted) so a Settings getter never opens NVS on a draw.

namespace {
// S529 N1: the cache holds the RESOLVED choice (0 Ljubljana / 1 Last position / 2 My position). A device with no
// `mapstart` key resolves to the new default, My position; a stored 0 stays an explicit Ljubljana.
uint8_t            g_start_position     = om::map::kStartPositionDefault;
uint8_t            g_start_zoom         = (uint8_t)om::map::kStartZoomDefault;
bool               g_map_settings_loaded = false;
om::map::SavedView g_last_view;
bool               g_last_view_loaded   = false;
// S525 r4: the manual "My position" (local only, never in an advert).
om::map::MyPosition g_my_position;
bool                g_my_position_loaded = false;
// S526 review (Claude): since round C the RADIO task reads this cache too (an advert that shares the position,
// mc_link.cpp doAdvert) while the MAIN task saves/clears it. A short spinlock around every copy, so an advert can
// never carry half-old, half-new coordinates. The NVS read itself stays outside the lock.
portMUX_TYPE        g_my_position_mux = portMUX_INITIALIZER_UNLOCKED;
// S526 rA: the map's name labels (default ON).
bool g_names_shown = true;

void loadMapSettings() {
    if (g_map_settings_loaded) return;
    g_map_settings_loaded = true;
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v = 0;
    // S529 N1 migration, and PRESENCE is the discriminator: `nvs_get_u8` returns ESP_OK only when the key
    // exists. "Never set" and "explicitly Ljubljana" are both 0 in the BYTE, so the byte alone cannot tell them
    // apart — but a missing key can:
    //   · absent -> My position (nothing was ever chosen: the new default);
    //   · stored 0 -> Ljubljana, kept (the user stored that on purpose);  · stored 1 -> Last position, kept;
    //   · stored 2 -> My position;                                        · corrupt -> Ljubljana.
    g_start_position = om::map::startPositionFromStored(0, false);
    if (nvs_get_u8(h, "mapstart", &v) == ESP_OK)
        g_start_position = om::map::startPositionFromStored(v, true);
    else
        ESP_LOGI(TAG, "map settings: no stored start choice -> My position (the new default)");
    if (nvs_get_u8(h, "mapzoom", &v) == ESP_OK)
        g_start_zoom = (uint8_t)om::map::startZoomFromStored(v, true);
    nvs_close(h);
    ESP_LOGI(TAG, "map settings: start %s, zoom z%u", om::map::startPositionLabel(g_start_position),
             (unsigned)g_start_zoom);
}

bool writeU8(const char* key, uint8_t value) {
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, key, value);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) ESP_LOGE(TAG, "map settings: %s write failed (%s)", key, esp_err_to_name(r));
    return r == ESP_OK;
}

}  // namespace

uint8_t mapStartPosition() {
    loadMapSettings();
    return g_start_position;
}

bool setMapStartPosition(uint8_t value) {
    loadMapSettings();
    if (!om::map::startPositionValid(value)) return false;   // S529 N1: 0, 1 or 2
    if (!writeU8("mapstart", value)) return false;
    g_start_position = value;
    ESP_LOGI(TAG, "map settings: start position -> %s", om::map::startPositionLabel(value));
    return true;
}

uint8_t mapStartZoom() {
    loadMapSettings();
    return g_start_zoom;
}

bool setMapStartZoom(uint8_t zoom) {
    loadMapSettings();
    if (zoom < om::map::kStartZoomMin || zoom > om::map::kStartZoomMax) return false;
    if (!writeU8("mapzoom", zoom)) return false;
    g_start_zoom = zoom;
    ESP_LOGI(TAG, "map settings: start zoom -> z%u", (unsigned)zoom);
    return true;
}

bool loadLastView(om::map::SavedView* out) {
    if (out == nullptr) return false;
    if (!g_last_view_loaded) {
        g_last_view_loaded = true;
        nvs_handle_t h;
        if (nvs_open("mcset", NVS_READONLY, &h) == ESP_OK) {
            uint8_t z  = 0;
            int32_t wx = 0;
            int32_t wy = 0;
            if (nvs_get_u8(h, "lastz", &z) == ESP_OK && nvs_get_i32(h, "lastwx", &wx) == ESP_OK &&
                nvs_get_i32(h, "lastwy", &wy) == ESP_OK && z >= om::map::kSavedZoomMin &&
                z <= om::map::kSavedZoomMax) {
                // S525: the width the top-left belongs to. An old record has no `lastw`: 800 was the only width
                // then, exactly what SavedView{}.w defaults to.
                uint16_t w = 800;
                if (nvs_get_u16(h, "lastw", &w) != ESP_OK || w == 0) w = 800;
                g_last_view.valid = true;
                g_last_view.z     = z;
                g_last_view.wx    = wx;
                g_last_view.wy    = wy;
                g_last_view.w     = w;
            }
            nvs_close(h);
        }
    }
    *out = g_last_view;
    return g_last_view.valid;
}

bool saveLastView(const om::map::SavedView& view) {
    if (!view.valid) return false;
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, "lastz", view.z);
    if (r == ESP_OK) r = nvs_set_i32(h, "lastwx", view.wx);
    if (r == ESP_OK) r = nvs_set_i32(h, "lastwy", view.wy);
    if (r == ESP_OK) r = nvs_set_u16(h, "lastw", view.w > 0 ? view.w : 800);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "map settings: last view write failed (%s)", esp_err_to_name(r));
        return false;
    }
    g_last_view        = view;
    g_last_view_loaded = true;
    ESP_LOGI(TAG, "map settings: last view saved (z%u, w%u at %ld,%ld)", (unsigned)view.z, (unsigned)view.w,
             (long)view.wx, (long)view.wy);
    return true;
}

bool namesShown() {
    loadMapSettings();
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        nvs_handle_t h;
        if (nvs_open("mcset", NVS_READONLY, &h) == ESP_OK) {
            uint8_t v = 1;
            if (nvs_get_u8(h, "mapnames", &v) == ESP_OK) g_names_shown = (v != 0);
            nvs_close(h);
        }
    }
    return g_names_shown;
}

bool setNamesShown(bool on) {
    if (!writeU8("mapnames", on ? 1 : 0)) return false;
    g_names_shown = on;
    ESP_LOGI(TAG, "map settings: name labels %s", on ? "on" : "off");
    return true;
}

bool loadMyPosition(om::map::MyPosition* out) {
    if (out == nullptr) return false;
    portENTER_CRITICAL(&g_my_position_mux);
    const bool loaded = g_my_position_loaded;
    portEXIT_CRITICAL(&g_my_position_mux);
    if (!loaded) {
        om::map::MyPosition fresh;
        nvs_handle_t h;
        if (nvs_open("mcset", NVS_READONLY, &h) == ESP_OK) {
            uint8_t set = 0;
            int32_t lat = 0;
            int32_t lon = 0;
            const bool present = nvs_get_u8(h, "myset", &set) == ESP_OK && set == 1 &&
                                 nvs_get_i32(h, "mylat", &lat) == ESP_OK &&
                                 nvs_get_i32(h, "mylon", &lon) == ESP_OK;
            om::map::myPositionFromStored(present, lat, lon, &fresh);
            nvs_close(h);
        }
        portENTER_CRITICAL(&g_my_position_mux);
        if (!g_my_position_loaded) {   // a save that landed meanwhile wins over this older read
            g_my_position        = fresh;
            g_my_position_loaded = true;
        }
        portEXIT_CRITICAL(&g_my_position_mux);
    }
    portENTER_CRITICAL(&g_my_position_mux);
    *out = g_my_position;
    portEXIT_CRITICAL(&g_my_position_mux);
    return out->set;
}

bool saveMyPosition(const om::map::MyPosition& p) {
    om::map::MyPosition checked;
    if (!om::map::myPositionFromStored(p.set, p.lat_e6, p.lon_e6, &checked)) return false;
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_i32(h, "mylat", checked.lat_e6);
    if (r == ESP_OK) r = nvs_set_i32(h, "mylon", checked.lon_e6);
    if (r == ESP_OK) r = nvs_set_u8(h, "myset", 1);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "map settings: my position write failed (%s)", esp_err_to_name(r));
        return false;
    }
    portENTER_CRITICAL(&g_my_position_mux);
    g_my_position        = checked;
    g_my_position_loaded = true;
    portEXIT_CRITICAL(&g_my_position_mux);
    ESP_LOGI(TAG, "map settings: my position saved (%ld,%ld e6; local only, never sent)", (long)checked.lat_e6,
             (long)checked.lon_e6);
    return true;
}

bool clearMyPosition() {
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_erase_key(h, "myset");
    if (r == ESP_ERR_NVS_NOT_FOUND) r = ESP_OK;   // already absent: the wanted end state
    if (r == ESP_OK) r = nvs_erase_key(h, "mylat");
    if (r == ESP_ERR_NVS_NOT_FOUND) r = ESP_OK;
    if (r == ESP_OK) r = nvs_erase_key(h, "mylon");
    if (r == ESP_ERR_NVS_NOT_FOUND) r = ESP_OK;
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "map settings: my position clear failed (%s)", esp_err_to_name(r));
        return false;
    }
    portENTER_CRITICAL(&g_my_position_mux);
    g_my_position        = om::map::MyPosition{};
    g_my_position_loaded = true;
    portEXIT_CRITICAL(&g_my_position_mux);
    ESP_LOGI(TAG, "map settings: my position cleared");
    return true;
}

// ------------------------------------------------------------------------------ S534 round T: discovery + switches
namespace {

constexpr const char* kOffListKey = "mapoffpacks";

// One bounded read through FatFs. `fsize` is the WHOLE file's size, which the manifest caller uses to refuse an
// oversize file rather than parse a prefix of it.
bool readSmallFile(const char* path, char* out, size_t cap, size_t* got, uint64_t* fsize) {
    if (out == nullptr || cap == 0) return false;
    out[0] = '\0';
    FIL f = {};   // S535: dyn-buffer FatFs allocates only when buf is NULL; f_close frees it
    if (f_open(&f, path, FA_READ) != FR_OK) return false;
    const uint64_t size = (uint64_t)f_size(&f);
    if (fsize != nullptr) *fsize = size;
    const size_t want = size < (uint64_t)(cap - 1) ? (size_t)size : cap - 1;
    UINT         br   = 0;
    const FRESULT fr  = f_read(&f, out, (UINT)want, &br);
    f_close(&f);
    if (fr != FR_OK) return false;
    out[br] = '\0';
    if (got != nullptr) *got = (size_t)br;
    return true;
}

char findMapsDrive() {
    FILINFO info;
    char    path[16];
    for (char d = '0'; d <= '9'; ++d) {
        snprintf(path, sizeof(path), "%c:/maps", d);
        if (f_stat(path, &info) == FR_OK && (info.fattrib & AM_DIR)) return d;
    }
    return 0;
}

// The zoom range of a pack with no manifest: the sorted index's first and last records.
bool zoomRangeFromIndex(const char* path, int* min_z, int* max_z) {
    FIL f = {};   // S535: see readSmallFile
    if (f_open(&f, path, FA_READ) != FR_OK) return false;
    const FSIZE_t size = f_size(&f);
    if (size < (FSIZE_t)om::map::kIdxRecordBytes) {
        f_close(&f);
        return false;
    }
    uint8_t buf[om::map::kIdxRecordBytes];
    UINT    br = 0;
    if (f_lseek(&f, 0) != FR_OK || f_read(&f, buf, sizeof(buf), &br) != FR_OK || br != sizeof(buf)) {
        f_close(&f);
        return false;
    }
    om::map::Entry first;
    if (!om::map::decodeEntry(buf, &first)) {
        f_close(&f);
        return false;
    }
    if (f_lseek(&f, size - (FSIZE_t)om::map::kIdxRecordBytes) != FR_OK ||
        f_read(&f, buf, sizeof(buf), &br) != FR_OK || br != sizeof(buf)) {
        f_close(&f);
        return false;
    }
    om::map::Entry last;
    if (!om::map::decodeEntry(buf, &last)) {
        f_close(&f);
        return false;
    }
    f_close(&f);
    return om::map::zoomRangeFromRecords(first, last, min_z, max_z);
}

void trimText(char* s) {
    if (s == nullptr) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n') ++start;
    if (start > 0) memmove(s, s + start, n - start + 1);
}

void loadOffListText(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = cap;
    if (nvs_get_str(h, kOffListKey, out, &len) != ESP_OK) out[0] = '\0';
    nvs_close(h);
}

bool writeOffListText(const char* text) {
    if (text == nullptr) return false;
    nvs_handle_t h;
    if (nvs_open("mcset", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r;
    if (text[0] == '\0') {
        r = nvs_erase_key(h, kOffListKey);
        if (r == ESP_ERR_NVS_NOT_FOUND) r = ESP_OK;
    } else {
        r = nvs_set_str(h, kOffListKey, text);
    }
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) ESP_LOGE(TAG, "map settings: OFF list write failed (%s)", esp_err_to_name(r));
    return r == ESP_OK;
}

// The worker may be inside f_read on the pack we are about to free. Wait until it has DRAINED the queue it was
// given (this does not stop or cancel the queue; g_busy stays true while any queued tile is unfinished). False
// means the wait timed out and the map is still loading.
bool waitIdle(uint32_t timeout_ms) {
    const int64_t start = esp_timer_get_time();
    while (g_busy) {
        if ((uint64_t)(esp_timer_get_time() - start) >= (uint64_t)timeout_ms * 1000ULL) break;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return !g_busy;
}

}  // namespace

// T1: list /maps/* once per begin() (the card is mounted by then), keep up to kMaxMapPacks folders that hold both
// tiles.pack and tiles.idx, name-sort them, and apply the NVS OFF list. A manifest is optional; its absence only
// costs the zoom range (read from the records) and the attribution/bounds.
void discoverPacks() {
    if (!waitIdle(3000)) {
        ESP_LOGW(TAG, "map packs: the tile worker did not stop; keeping the old pack list");
        return;
    }
    closePack();
    for (int i = 0; i < om::map::kMaxMapPacks; ++i) freePackCache(i);
    g_pack_count = 0;

    const char drive = findMapsDrive();
    if (drive == 0) {
        ESP_LOGW(TAG, "map packs: no mounted drive has /maps (probed 0:-9:)");
        return;
    }
    char root[16];
    snprintf(root, sizeof(root), "%c:/maps", drive);
    FF_DIR  dir = {};
    FILINFO info;
    if (f_opendir(&dir, root) != FR_OK) {
        ESP_LOGW(TAG, "map packs: cannot list %s", root);
        return;
    }

    int found   = 0;
    int ignored = 0;
    while (f_readdir(&dir, &info) == FR_OK && info.fname[0] != '\0') {
        // S551-D: between directory entries (no lock held and no FatFs call in progress).
        om::bootsplash::tick();
        if (!(info.fattrib & AM_DIR)) continue;
        if (strcmp(info.fname, ".") == 0 || strcmp(info.fname, "..") == 0) continue;
        if (strlen(info.fname) >= om::map::kPackNameMax) {
            ++ignored;
            ESP_LOGW(TAG, "map packs: folder name too long, ignored");
            continue;
        }
        // The length was checked above; copying into a fixed array also tells the compiler the bound, so the
        // path snprintf()s below cannot be flagged as truncating.
        char folder[om::map::kPackNameMax];
        const size_t folder_len = strlen(info.fname);
        memcpy(folder, info.fname, folder_len + 1);
        char packPath[96], idxPath[96], manifestPath[96], attrPath[96];
        snprintf(packPath, sizeof(packPath), "%c:/maps/%s/tiles.pack", drive, folder);
        snprintf(idxPath, sizeof(idxPath), "%c:/maps/%s/tiles.idx", drive, folder);
        snprintf(manifestPath, sizeof(manifestPath), "%c:/maps/%s/manifest.json", drive, folder);
        snprintf(attrPath, sizeof(attrPath), "%c:/maps/%s/attribution.txt", drive, folder);
        FILINFO pi, ii;
        if (f_stat(packPath, &pi) != FR_OK || (pi.fattrib & AM_DIR) || pi.fsize == 0) continue;
        if (f_stat(idxPath, &ii) != FR_OK || (ii.fattrib & AM_DIR) || ii.fsize == 0) continue;
        if ((ii.fsize % (FSIZE_t)om::map::kIdxRecordBytes) != 0) {
            ++ignored;
            ESP_LOGW(TAG, "map packs: %s/tiles.idx is not whole records, ignored", folder);
            continue;
        }
        if (found >= om::map::kMaxMapPacks) {
            ++ignored;
            ESP_LOGW(TAG, "map packs: more than %d folders, ignoring the rest", om::map::kMaxMapPacks);
            continue;
        }

        om::map::PackInfo& p = g_infos[found];
        p                    = om::map::PackInfo{};
        memcpy(p.name, folder, folder_len + 1);
        p.present = true;
        p.tiles   = (uint32_t)((uint64_t)ii.fsize / om::map::kIdxRecordBytes);
        p.bytes   = (uint64_t)pi.fsize;

        const size_t manifest_cap = om::map::kManifestMaxBytes + 1;
        char*        manifest     = (char*)malloc(manifest_cap);
        if (manifest != nullptr) {
            size_t   got  = 0;
            uint64_t size = 0;
            if (readSmallFile(manifestPath, manifest, manifest_cap, &got, &size) && got > 0 &&
                size <= om::map::kManifestMaxBytes) {
                om::map::PackManifest m;
                if (om::map::parseManifest(manifest, got, &m)) {
                    if (m.has_min_zoom && m.has_max_zoom && m.min_zoom <= m.max_zoom) {
                        p.zoom_known = true;
                        p.min_zoom   = m.min_zoom;
                        p.max_zoom   = m.max_zoom;
                    }
                    if (m.has_tiles) p.tiles = m.tiles;
                    if (m.has_bytes) p.bytes = m.bytes;
                    p.bounds = m.bounds;
                    if (m.has_attribution) snprintf(p.attribution, sizeof(p.attribution), "%s", m.attribution);
                } else {
                    ESP_LOGW(TAG, "map packs: %s/manifest.json is not readable JSON; using the index", p.name);
                }
            }
            free(manifest);
        }
        if (!p.zoom_known && !zoomRangeFromIndex(idxPath, &p.min_zoom, &p.max_zoom)) {
            ++ignored;
            ESP_LOGW(TAG, "map packs: %s has no usable zoom range, ignored", p.name);
            continue;
        }
        p.zoom_known = true;
        if (p.attribution[0] == '\0') {
            char     attr[om::map::kPackAttributionMax];
            size_t   got  = 0;
            uint64_t size = 0;
            if (readSmallFile(attrPath, attr, sizeof(attr), &got, &size) && got > 0) {
                trimText(attr);
                if (size > sizeof(attr) - 1) {
                    // S535 T2 (F1): the file is longer than the bound, so `attr` is only its prefix. End it at a
                    // whole code point with an ellipsis, exactly as the manifest path does.
                    om::map::clipTextPrefixWithEllipsis(attr, p.attribution, sizeof(p.attribution));
                } else {
                    snprintf(p.attribution, sizeof(p.attribution), "%s", attr);
                }
            }
        }
        g_pack_drive[found] = drive;
        ++found;
    }
    f_closedir(&dir);
    g_pack_count = found;

    // Name order is the try order (T2), so sort once here instead of in every tile lookup.
    for (int i = 1; i < found; ++i) {
        const om::map::PackInfo key = g_infos[i];
        const char              kd  = g_pack_drive[i];
        int                     j   = i - 1;
        while (j >= 0 && strcmp(g_infos[j].name, key.name) > 0) {
            g_infos[j + 1]      = g_infos[j];
            g_pack_drive[j + 1] = g_pack_drive[j];
            --j;
        }
        g_infos[j + 1]      = key;
        g_pack_drive[j + 1] = kd;
    }

    char off[320];
    loadOffListText(off, sizeof(off));
    om::map::applyOffList(g_infos, g_pack_count, off);
    char off_names[om::map::kMaxMapPacks][om::map::kPackNameMax];
    const int off_n = om::map::parseOffList(off, off_names, om::map::kMaxMapPacks);

    ESP_LOGI(TAG, "map packs: %d found on drive %c:, %d ignored, %d OFF", g_pack_count, drive, ignored, off_n);
    for (int i = 0; i < g_pack_count; ++i) {
        const om::map::PackInfo& p = g_infos[i];
        ESP_LOGI(TAG, "map packs: %s z%d-%d %s, %u tiles, %llu B, bounds %s, attribution \"%s\"", p.name, p.min_zoom,
                 p.max_zoom, p.on ? "on" : "OFF", (unsigned)p.tiles, (unsigned long long)p.bytes,
                 p.bounds.known ? "known" : "unknown", p.attribution);
    }

    if (g_lock) xSemaphoreTake(g_lock, portMAX_DELAY);
    g_cache.reset();
    for (int i = 0; i < om::map::kCacheSlots; ++i) g_slot_pack[i] = -1;
    for (int i = 0; i < om::map::kMaxMapPacks; ++i) g_frame_drawn[i] = 0;
    g_frame_z = -1;
    g_req_n = g_req_i = 0;
    g_busy   = false;
    g_landed = true;
    if (g_lock) xSemaphoreGive(g_lock);
}

int packCount() { return g_pack_count; }

bool packAt(int index, om::map::PackInfo* out) {
    if (out == nullptr || index < 0 || index >= g_pack_count) return false;
    *out = g_infos[index];
    return true;
}

// T5: the first ON pack with known bounds, for the start view. The decision is core/map_packs firstPackStart.
bool firstOnPackStart(om::map::PackStart* out) {
    return om::map::firstPackStart(g_infos, g_pack_count, out);
}

// T3: switch one pack on/off. Stored as the NVS OFF list only (default all ON). Switching OFF frees that pack's
// per-pack caches (block index, LRU, link map) and drops every decoded tile, so none of its pixels can be drawn
// afterwards. The worker is WAITED OUT first (drained, not stopped): it may be inside f_read on the pack we are
// about to free. S535 T2 (F4): the result names the real failure, Busy (still loading) vs Storage (NVS refused).
om::map::PackSwitch setPackEnabled(int index, bool on) {
    if (index < 0 || index >= g_pack_count) return om::map::PackSwitch::Storage;
    if (g_infos[index].on == on) return om::map::PackSwitch::Ok;
    if (!waitIdle(3000)) {
        ESP_LOGW(TAG, "map packs: %s not switched: the tile worker is still busy", g_infos[index].name);
        return om::map::PackSwitch::Busy;
    }
    const bool old    = g_infos[index].on;
    g_infos[index].on = on;
    char text[320];
    om::map::buildOffList(g_infos, g_pack_count, text, sizeof(text));
    if (!writeOffListText(text)) {
        g_infos[index].on = old;
        return om::map::PackSwitch::Storage;
    }
    if (!on) {
        if (g_pack.index == index) closePack();
        freePackCache(index);
    }
    if (g_lock) xSemaphoreTake(g_lock, portMAX_DELAY);
    g_cache.reset();
    for (int i = 0; i < om::map::kCacheSlots; ++i) g_slot_pack[i] = -1;
    for (int i = 0; i < om::map::kMaxMapPacks; ++i) g_frame_drawn[i] = 0;
    g_req_n = g_req_i = 0;
    g_busy   = false;
    g_landed = true;
    if (g_lock) xSemaphoreGive(g_lock);
    ESP_LOGI(TAG, "map packs: %s %s (OFF list \"%s\")", g_infos[index].name, on ? "ON" : "OFF", text);
    return om::map::PackSwitch::Ok;
}

// T4: the attribution of the pack that drew most of this frame's visible tiles, else the first ON pack covering
// the zoom, else empty. Bounded at discovery (kPackAttributionMax) and clipped for the row by the page.
const char* attributionForFrame() {
    if (!g_ready || g_frame_z < 0) return "";
    int      best   = -1;
    uint32_t best_n = 0;
    for (int i = 0; i < g_pack_count; ++i) {
        if (!g_infos[i].present || !g_infos[i].on) continue;
        if (g_frame_drawn[i] > best_n) {
            best_n = g_frame_drawn[i];
            best   = i;
        }
    }
    if (best >= 0) return g_infos[best].attribution;
    for (int i = 0; i < g_pack_count; ++i) {
        if (!g_infos[i].present || !g_infos[i].on) continue;
        if (om::map::zoomRangeCovers(g_infos[i], g_frame_z)) return g_infos[i].attribution;
    }
    return "";
}

bool packStatus(const char* dir, PackStatus* out) {
    if (dir == nullptr || out == nullptr) return false;
    for (int i = 0; i < g_pack_count; ++i) {
        if (strcmp(g_infos[i].name, dir) != 0) continue;
        out->present = g_infos[i].present;
        out->tiles   = g_infos[i].tiles;
        out->bytes   = g_infos[i].bytes;
        return true;
    }
    return false;
}

}  // namespace maplink
}  // namespace om
