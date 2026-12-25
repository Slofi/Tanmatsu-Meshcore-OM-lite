// SPDX-License-Identifier: MIT
#include "map_packs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "map_view.h"   // S556 D-I3: zoomSourceZ / zoomText for the empty-map line

namespace om {
namespace map {

namespace {

constexpr double kPi = 3.14159265358979323846;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

const char* skipWs(const char* p, const char* end) {
    while (p < end && isSpace(*p)) ++p;
    return p;
}

// One JSON string. Escapes are decoded; a string longer than `cap` is still consumed whole, so the walk stays in
// sync and the caller gets a truncated value instead of a false parse. Returns false only for a malformed string.
// S535 T2 (F1): `truncated` tells the caller its value was cut, so a bounded field can end it with an ellipsis at a
// whole code point instead of silently storing a mid-word, mid-character stub.
bool parseJsonString(const char*& p, const char* end, char* out, size_t cap, bool* truncated = nullptr) {
    if (truncated != nullptr) *truncated = false;
    if (p >= end || *p != '"') return false;
    ++p;
    size_t n = 0;
    auto   put = [&](char c) {
        if (out != nullptr) {
            if (n + 1 < cap) out[n] = c;
        }
        if (n + 1 < cap) {
            ++n;
        } else if (truncated != nullptr) {
            *truncated = true;
        }
    };
    while (p < end) {
        const unsigned char c = (unsigned char)*p++;
        if (c == '"') {
            if (out != nullptr && cap > 0) out[n < cap ? n : cap - 1] = '\0';
            return true;
        }
        if (c < 0x20) return false;   // a raw control character is not JSON
        if (c != '\\') {
            put((char)c);
            continue;
        }
        if (p >= end) return false;
        const char e = *p++;
        switch (e) {
            case '"': put('"'); break;
            case '\\': put('\\'); break;
            case '/': put('/'); break;
            case 'b': put('\b'); break;
            case 'f': put('\f'); break;
            case 'n': put('\n'); break;
            case 'r': put('\r'); break;
            case 't': put('\t'); break;
            case 'u': {
                if (end - p < 4) return false;
                unsigned v = 0;
                for (int i = 0; i < 4; ++i) {
                    const char h = p[i];
                    v <<= 4;
                    if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                    else return false;
                }
                p += 4;
                // Basic UTF-8 encoding. A surrogate is not joined here (our packer writes no names in that
                // range); it becomes U+FFFD so the text stays valid UTF-8.
                if (v >= 0xD800 && v <= 0xDFFF) v = 0xFFFD;
                if (v < 0x80) {
                    put((char)v);
                } else if (v < 0x800) {
                    put((char)(0xC0 | (v >> 6)));
                    put((char)(0x80 | (v & 0x3F)));
                } else {
                    put((char)(0xE0 | (v >> 12)));
                    put((char)(0x80 | ((v >> 6) & 0x3F)));
                    put((char)(0x80 | (v & 0x3F)));
                }
                break;
            }
            default: return false;
        }
    }
    return false;   // unterminated
}

bool skipJsonString(const char*& p, const char* end) {
    if (p >= end || *p != '"') return false;
    ++p;
    while (p < end) {
        const char c = *p++;
        if (c == '"') return true;
        if ((unsigned char)c < 0x20) return false;
        if (c == '\\') {
            if (p >= end) return false;
            ++p;   // the escaped byte cannot close the string
        }
    }
    return false;
}

bool skipBalanced(const char*& p, const char* end) {
    if (p >= end) return false;
    const char open = *p;
    if (open != '{' && open != '[') return false;
    ++p;
    int depth = 1;
    while (p < end) {
        const char c = *p;
        if (c == '"') {
            if (!skipJsonString(p, end)) return false;
            continue;
        }
        ++p;
        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (--depth == 0) return true;
        }
    }
    return false;
}

bool parseJsonNumber(const char*& p, const char* end, double* out) {
    const char* start = p;
    char        buf[64];
    size_t      n = 0;
    while (p < end && n + 1 < sizeof(buf)) {
        const char c = *p;
        const bool part = (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E';
        if (!part) break;
        buf[n++] = c;
        ++p;
    }
    if (n == 0) return false;
    buf[n] = '\0';
    char* tail = nullptr;
    const double v = strtod(buf, &tail);
    if (tail == buf || tail == nullptr || *tail != '\0' || !isfinite(v)) return false;
    if (out != nullptr) *out = v;
    (void)start;
    return true;
}

bool skipValue(const char*& p, const char* end) {
    p = skipWs(p, end);
    if (p >= end) return false;
    if (*p == '"') return skipJsonString(p, end);
    if (*p == '{' || *p == '[') return skipBalanced(p, end);
    if (end - p >= 4 && strncmp(p, "true", 4) == 0) { p += 4; return true; }
    if (end - p >= 5 && strncmp(p, "false", 5) == 0) { p += 5; return true; }
    if (end - p >= 4 && strncmp(p, "null", 4) == 0) { p += 4; return true; }
    double v = 0;
    return parseJsonNumber(p, end, &v);
}

bool keyIs(const char* key, const char* want) { return strcmp(key, want) == 0; }

double latForNormY(double v) {
    if (v <= 0.0) return 85.0511287798066;
    if (v >= 1.0) return -85.0511287798066;
    return atan(sinh(kPi * (1.0 - 2.0 * v))) * 180.0 / kPi;
}

}  // namespace

bool parseBoundsText(const char* text, PackBounds* out) {
    if (text == nullptr || out == nullptr) return false;
    const char* p = text;
    while (*p == ' ' || *p == '\t') ++p;
    double v[4];
    for (int i = 0; i < 4; ++i) {
        char* tail = nullptr;
        v[i] = strtod(p, &tail);
        if (tail == p || tail == nullptr || !isfinite(v[i])) return false;
        p = tail;
        while (*p == ' ' || *p == '\t') ++p;
        if (i < 3) {
            if (*p != ',') return false;
            ++p;
            while (*p == ' ' || *p == '\t') ++p;
        }
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != '\0') return false;
    if (v[0] < -180.0 || v[0] > 180.0 || v[2] < -180.0 || v[2] > 180.0) return false;
    if (v[1] < -90.0 || v[1] > 90.0 || v[3] < -90.0 || v[3] > 90.0) return false;
    if (v[1] > v[3]) return false;
    out->west  = v[0];
    out->south = v[1];
    out->east  = v[2];
    out->north = v[3];
    out->known = true;
    return true;
}

bool boundsContain(const PackBounds& b, double lon, double lat) {
    if (!b.known) return false;
    if (lat < b.south || lat > b.north) return false;
    if (b.west <= b.east) return lon >= b.west && lon <= b.east;
    return lon >= b.west || lon <= b.east;   // anti-meridian box
}

bool boundsOverlapTile(const PackBounds& b, int z, uint32_t x, uint32_t y) {
    if (!b.known || z < 0 || z > 24) return false;
    const double n = (double)(1u << z);
    const double tw = (double)x / n * 360.0 - 180.0;
    const double te = (double)(x + 1) / n * 360.0 - 180.0;
    const double tn = latForNormY((double)y / n);
    const double ts = latForNormY((double)(y + 1) / n);

    bool lon_overlap;
    if (b.west <= b.east)
        lon_overlap = !(te < b.west || tw > b.east);
    else
        lon_overlap = (te >= b.west) || (tw <= b.east);
    const bool lat_overlap = !(ts > b.north || tn < b.south);
    return lon_overlap && lat_overlap;
}

bool parseManifest(const char* text, size_t len, PackManifest* out) {
    if (out == nullptr) return false;
    *out = PackManifest{};
    if (text == nullptr || len == 0 || len > kManifestMaxBytes) return false;

    const char* p = skipWs(text, text + len);
    const char* end = text + len;
    if (p >= end || *p != '{') return false;
    ++p;

    for (;;) {
        p = skipWs(p, end);
        if (p >= end) return false;
        if (*p == '}') {
            ++p;
            break;
        }
        if (*p != '"') return false;
        char key[24];
        if (!parseJsonString(p, end, key, sizeof(key))) return false;
        p = skipWs(p, end);
        if (p >= end || *p != ':') return false;
        ++p;
        p = skipWs(p, end);
        if (p >= end) return false;

        if (keyIs(key, "min_zoom") || keyIs(key, "max_zoom") || keyIs(key, "tiles") || keyIs(key, "bytes")) {
            double v = 0;
            if (!parseJsonNumber(p, end, &v)) return false;
            if (keyIs(key, "min_zoom") && v >= 0 && v <= 24) {
                out->has_min_zoom = true;
                out->min_zoom     = (int)v;
            } else if (keyIs(key, "max_zoom") && v >= 0 && v <= 24) {
                out->has_max_zoom = true;
                out->max_zoom     = (int)v;
            } else if (keyIs(key, "tiles") && v >= 0 && v <= 4294967295.0) {
                out->has_tiles = true;
                out->tiles     = (uint32_t)v;
            } else if (keyIs(key, "bytes") && v >= 0 && v < 18446744073709551616.0) {
                out->has_bytes = true;
                out->bytes     = (uint64_t)v;
            }
        } else if (keyIs(key, "bounds")) {
            if (end - p >= 4 && strncmp(p, "null", 4) == 0) {
                p += 4;
            } else if (*p == '"') {
                char text_bounds[96];
                if (!parseJsonString(p, end, text_bounds, sizeof(text_bounds))) return false;
                (void)parseBoundsText(text_bounds, &out->bounds);   // bad text = unknown, not a broken manifest
            } else {
                if (!skipValue(p, end)) return false;
            }
        } else if (keyIs(key, "attribution")) {
            if (*p == '"') {
                bool truncated = false;
                if (!parseJsonString(p, end, out->attribution, sizeof(out->attribution), &truncated)) return false;
                // S535 T2 (F1): the buffer holds at most 95 bytes, which is narrower than the panel row, so the page
                // cannot tell it was cut and adds no ellipsis. Mark the cut here, at a whole code point.
                if (truncated) {
                    char clipped[sizeof(out->attribution)];
                    clipTextPrefixWithEllipsis(out->attribution, clipped, sizeof(clipped));
                    memcpy(out->attribution, clipped, sizeof(out->attribution));
                }
                out->has_attribution = true;
            } else {
                if (!skipValue(p, end)) return false;
            }
        } else {
            if (!skipValue(p, end)) return false;
        }

        p = skipWs(p, end);
        if (p >= end) return false;
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == '}') {
            ++p;
            break;
        }
        return false;
    }

    p = skipWs(p, end);
    return p == end;
}

bool zoomRangeFromRecords(const Entry& first, const Entry& last, int* min_z, int* max_z) {
    if (min_z == nullptr || max_z == nullptr) return false;
    if (first.z > 24 || last.z > 24) return false;
    if (first.z > last.z) return false;
    *min_z = (int)first.z;
    *max_z = (int)last.z;
    return true;
}

int servedZoom(int z) {
    // 18 is 17 magnified, exactly as the L2 and the three fixed folders did. A deeper request is treated the same
    // way: the map itself never asks past 17, but a pack rule should not invent a zoom no pack has.
    if (z >= 18) return 17;
    return z;
}

bool zoomRangeCovers(const PackInfo& p, int z) {
    if (!p.zoom_known) return false;
    const int served = servedZoom(z);
    return served >= p.min_zoom && served <= p.max_zoom;
}

int packCandidates(const PackInfo* packs, int count, int z, uint32_t x, uint32_t y, int* out, int cap) {
    if (packs == nullptr || count <= 0 || out == nullptr || cap <= 0) return 0;
    if (count > kMaxMapPacks) count = kMaxMapPacks;

    // Name order regardless of the order discovery happened to return. Insertion sort: eight at most.
    int order[kMaxMapPacks];
    for (int i = 0; i < count; ++i) order[i] = i;
    for (int i = 1; i < count; ++i) {
        const int key = order[i];
        int       j   = i - 1;
        while (j >= 0 && strcmp(packs[order[j]].name, packs[key].name) > 0) {
            order[j + 1] = order[j];
            --j;
        }
        order[j + 1] = key;
    }

    int n = 0;
    for (int k = 0; k < count && n < cap; ++k) {
        const int i = order[k];
        const PackInfo& p = packs[i];
        if (!p.present || !p.on) continue;
        if (!zoomRangeCovers(p, z)) continue;
        if (p.bounds.known && !boundsOverlapTile(p.bounds, z, x, y)) continue;
        out[n++] = i;
    }
    return n;
}

// S556 D-I3: the map's honest empty-state line, driven by the pack list the device discovered. Plain text, no
// em dash; "" means the pack range DOES cover this zoom, so the caller must not blame the packs for a hole.
size_t packZoomGapText(const PackInfo* packs, int count, int z2, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return 0;
    out[0] = '\0';
    if (packs == nullptr || count <= 0) {
        snprintf(out, cap, "No map packs on the card");
        return strlen(out);
    }
    if (count > kMaxMapPacks) count = kMaxMapPacks;

    const int served = servedZoom(zoomSourceZ(z2));
    bool      any_present = false;
    int       on_count    = 0;
    int       known_count = 0;
    struct Range {
        int lo;
        int hi;
    } ranges[kMaxMapPacks];
    int nr = 0;
    for (int i = 0; i < count; ++i) {
        const PackInfo& p = packs[i];
        if (!p.present) continue;
        any_present = true;
        if (!p.on) continue;
        ++on_count;
        if (!p.zoom_known) continue;
        ++known_count;
        if (served >= p.min_zoom && served <= p.max_zoom) return 0;   // the range covers the view: not a gap
        ranges[nr].lo = p.min_zoom;
        ranges[nr].hi = p.max_zoom;
        ++nr;
    }
    if (on_count == 0) {
        if (any_present)
            snprintf(out, cap, "All map packs are off: turn one on in Settings > MAP");
        else
            snprintf(out, cap, "No map packs on the card");
        return strlen(out);
    }
    if (known_count == 0) {
        snprintf(out, cap, "Map pack index unreadable: check the SD card");
        return strlen(out);
    }

    // Sort the ranges by their lower zoom, then merge overlapping or adjacent ones ("z9-z13" + "z14-z15" =
    // "z9-z15") so the line names what the enabled packs really cover, never a gap between two packs.
    for (int i = 1; i < nr; ++i) {
        const Range key = ranges[i];
        int         j   = i - 1;
        while (j >= 0 && ranges[j].lo > key.lo) {
            ranges[j + 1] = ranges[j];
            --j;
        }
        ranges[j + 1] = key;
    }
    int lo[kMaxMapPacks];
    int hi[kMaxMapPacks];
    int nm = 0;
    for (int i = 0; i < nr; ++i) {
        if (nm > 0 && ranges[i].lo <= hi[nm - 1] + 1) {
            if (ranges[i].hi > hi[nm - 1]) hi[nm - 1] = ranges[i].hi;
        } else {
            lo[nm] = ranges[i].lo;
            hi[nm] = ranges[i].hi;
            ++nm;
        }
    }
    char   list[96];
    size_t used = 0;
    list[0]     = '\0';
    for (int i = 0; i < nm; ++i) {
        char part[24];
        if (lo[i] == hi[i])
            snprintf(part, sizeof(part), "%sz%d", i == 0 ? "" : ", ", lo[i]);
        else
            snprintf(part, sizeof(part), "%sz%d-z%d", i == 0 ? "" : ", ", lo[i], hi[i]);
        const size_t plen = strlen(part);
        if (used + plen >= sizeof(list)) break;
        memcpy(list + used, part, plen + 1);
        used += plen;
    }
    char zt[8];
    zoomText(z2, zt, sizeof(zt));
    snprintf(out, cap, "No map pack at %s: enabled packs cover %s", zt, list);
    return strlen(out);
}

bool firstPackStart(const PackInfo* packs, int count, PackStart* out) {
    if (packs == nullptr || count <= 0 || out == nullptr) return false;
    if (count > kMaxMapPacks) count = kMaxMapPacks;

    int order[kMaxMapPacks];
    for (int i = 0; i < count; ++i) order[i] = i;
    for (int i = 1; i < count; ++i) {
        const int key = order[i];
        int       j   = i - 1;
        while (j >= 0 && strcmp(packs[order[j]].name, packs[key].name) > 0) {
            order[j + 1] = order[j];
            --j;
        }
        order[j + 1] = key;
    }

    for (int k = 0; k < count; ++k) {
        const PackInfo& p = packs[order[k]];
        if (!p.present || !p.on || !p.bounds.known) continue;
        out->lat = (p.bounds.south + p.bounds.north) / 2.0;
        out->lon = (p.bounds.west + p.bounds.east) / 2.0;
        return true;
    }
    return false;
}

int parseOffList(const char* text, char out[][kPackNameMax], int cap) {
    if (text == nullptr || out == nullptr || cap <= 0) return 0;
    int         n = 0;
    const char* p = text;
    while (*p != '\0' && n < cap) {
        while (*p == '/' || *p == ' ' || *p == '\t') ++p;
        if (*p == '\0') break;
        const char* start = p;
        while (*p != '\0' && *p != '/') ++p;
        const char* stop = p;
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t')) --stop;
        const size_t len = (size_t)(stop - start);
        if (len > 0 && len < kPackNameMax) {
            memcpy(out[n], start, len);
            out[n][len] = '\0';
            ++n;
        }
        if (*p == '/') ++p;
    }
    return n;
}

int buildOffList(const PackInfo* packs, int count, char* text, size_t cap) {
    if (text == nullptr || cap == 0) return 0;
    text[0] = '\0';
    if (packs == nullptr || count <= 0) return 0;
    size_t used = 0;
    for (int i = 0; i < count && i < kMaxMapPacks; ++i) {
        if (packs[i].on) continue;
        const size_t len  = strlen(packs[i].name);
        const size_t need = used + (used > 0 ? 1u : 0u) + len;
        if (need + 1 > cap) break;
        if (used > 0) text[used++] = '/';
        memcpy(text + used, packs[i].name, len);
        used += len;
        text[used] = '\0';
    }
    return (int)used;
}

void applyOffList(PackInfo* packs, int count, const char* text) {
    if (packs == nullptr || count <= 0) return;
    for (int i = 0; i < count; ++i) packs[i].on = true;
    if (text == nullptr || text[0] == '\0') return;
    char names[kMaxMapPacks][kPackNameMax];
    const int n = parseOffList(text, names, kMaxMapPacks);
    for (int i = 0; i < count; ++i) {
        for (int k = 0; k < n; ++k) {
            if (strcmp(packs[i].name, names[k]) == 0) {
                packs[i].on = false;
                break;
            }
        }
    }
}

namespace {

// The longest prefix of `src` that is at most `limit` bytes and ends on a whole UTF-8 code point (or at the NUL).
size_t utf8PrefixLen(const char* src, size_t limit) {
    size_t end = 0;
    while (end < limit && src[end] != '\0') {
        const unsigned char c = (unsigned char)src[end];
        size_t              step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (end + step > limit) break;
        end += step;
    }
    return end;
}

// Cut `src` to at most `max_out` bytes, ending on a whole code point and (room permitting) with "…".
size_t clipTextAt(const char* src, size_t max_out, char* out, size_t cap) {
    static const char kEllipsis[] = "\xE2\x80\xA6";   // U+2026, three bytes
    if (max_out < sizeof(kEllipsis) - 1) {
        // No room for the ellipsis: the longest whole-code-point prefix that fits, without one.
        const size_t end = utf8PrefixLen(src, max_out);
        memcpy(out, src, end);
        out[end] = '\0';
        return end;
    }
    const size_t limit = max_out - (sizeof(kEllipsis) - 1);
    const size_t end   = utf8PrefixLen(src, limit);
    memcpy(out, src, end);
    memcpy(out + end, kEllipsis, sizeof(kEllipsis));   // includes the NUL
    (void)cap;
    return end + sizeof(kEllipsis) - 1;
}

}  // namespace

size_t clipTextWithEllipsis(const char* src, size_t max_bytes, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return 0;
    out[0] = '\0';
    if (src == nullptr) return 0;
    const size_t n = strlen(src);
    const size_t effective = max_bytes < cap - 1 ? max_bytes : cap - 1;
    if (n <= effective) {
        memcpy(out, src, n);
        out[n] = '\0';
        return n;
    }
    return clipTextAt(src, effective, out, cap);
}

size_t clipTextPrefixWithEllipsis(const char* src, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return 0;
    out[0] = '\0';
    if (src == nullptr) return 0;
    // The caller knows this is the bounded prefix of a longer text, so it is cut even when its stored length is
    // exactly the limit (which is the owner's 95-byte case).
    return clipTextAt(src, cap - 1, out, cap);
}

const char* packSwitchNotice(PackSwitch result) {
    switch (result) {
        case PackSwitch::Ok: return "";
        case PackSwitch::Busy: return "Map still loading, try again";
        case PackSwitch::Storage: return "Map pack not switched: storage error";
    }
    return "";
}

}  // namespace map
}  // namespace om
