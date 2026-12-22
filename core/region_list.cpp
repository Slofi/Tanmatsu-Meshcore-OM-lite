// SPDX-License-Identifier: MIT
#include "region_list.h"

#include <stdio.h>
#include <string.h>

namespace meshcore {

void regionListSeed(RegionList& list) {
    list = RegionList{};
    list.count = 3;
    snprintf(list.name[0], sizeof(list.name[0]), "si");
    snprintf(list.name[1], sizeof(list.name[1]), "eu");
    snprintf(list.name[2], sizeof(list.name[2]), "europe");
}

bool regionListContains(const RegionList& list, const char* typed) {
    char canon[kScopeNameMax + 1];
    if (scopeNameCanonical(typed, canon, (int)sizeof(canon)) <= 0) return false;
    const int n = list.count > kRegionListMax ? kRegionListMax : (int)list.count;
    for (int i = 0; i < n; ++i) {
        if (strcmp(list.name[i], canon) == 0) return true;
    }
    return false;
}

bool regionListAdd(RegionList& list, const char* typed) {
    char canon[kScopeNameMax + 1];
    if (scopeNameCanonical(typed, canon, (int)sizeof(canon)) <= 0) return false;

    int n = list.count > kRegionListMax ? kRegionListMax : (int)list.count;
    for (int i = 0; i < n; ++i) {
        if (strcmp(list.name[i], canon) == 0) return false;   // already saved: no duplicate, no reorder
    }

    // Newest first. A full list drops its last (oldest) entry.
    const int keep = (n >= kRegionListMax) ? kRegionListMax - 1 : n;
    for (int i = keep; i > 0; --i) {
        memcpy(list.name[i], list.name[i - 1], sizeof(list.name[i]));
    }
    snprintf(list.name[0], sizeof(list.name[0]), "%s", canon);
    list.count = (uint8_t)(keep + 1);
    return true;
}

bool regionListRemove(RegionList& list, const char* typed) {
    char canon[kScopeNameMax + 1];
    if (scopeNameCanonical(typed, canon, (int)sizeof(canon)) <= 0) return false;

    int n = list.count > kRegionListMax ? kRegionListMax : (int)list.count;
    for (int i = 0; i < n; ++i) {
        if (strcmp(list.name[i], canon) != 0) continue;
        for (int j = i; j + 1 < n; ++j) {
            memcpy(list.name[j], list.name[j + 1], sizeof(list.name[j]));
        }
        memset(list.name[n - 1], 0, sizeof(list.name[n - 1]));
        list.count = (uint8_t)(n - 1);
        return true;
    }
    return false;
}

int regionListEncode(const RegionList& list, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return -1;
    out[0] = 0;
    const int n = list.count > kRegionListMax ? kRegionListMax : (int)list.count;
    size_t    at = 0;
    for (int i = 0; i < n; ++i) {
        const size_t len = strlen(list.name[i]);
        const size_t need = at + (i > 0 ? 1u : 0u) + len + 1u;
        if (need > cap) {
            out[0] = 0;
            return -1;
        }
        if (i > 0) out[at++] = ',';
        memcpy(out + at, list.name[i], len);
        at += len;
    }
    out[at] = 0;
    return (int)at;
}

int regionListDecode(const char* text, RegionList& out) {
    out = RegionList{};
    if (text == nullptr) return 0;

    int   count = 0;
    const char* p = text;
    while (*p != 0 && count < kRegionListMax) {
        const char* comma = strchr(p, ',');
        const size_t len = comma != nullptr ? (size_t)(comma - p) : strlen(p);
        char         seg[kScopeNameMax + 2];
        if (len < sizeof(seg)) {
            memcpy(seg, p, len);
            seg[len] = 0;
            char canon[kScopeNameMax + 1];
            if (scopeNameCanonical(seg, canon, (int)sizeof(canon)) > 0) {
                bool dup = false;
                for (int i = 0; i < count; ++i) {
                    if (strcmp(out.name[i], canon) == 0) dup = true;
                }
                if (!dup) {
                    snprintf(out.name[count], sizeof(out.name[count]), "%s", canon);
                    ++count;
                }
            }
        }
        if (comma == nullptr) break;
        p = comma + 1;
    }
    out.count = (uint8_t)count;
    return count;
}

}  // namespace meshcore
