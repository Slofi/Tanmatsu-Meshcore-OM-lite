// SPDX-License-Identifier: MIT
#include "rx_path.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chat_meta.h"   // pathHopLabel: the SAME "exactly one match, else hex" naming rule
#include "map_nodes.h"   // positionDrawable: never a (0,0) or out-of-range advert position

namespace om {
namespace mc {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadiusKm = 6371.0088;
constexpr double kInf = 1e18;

// One resolution runs at a time: the Map page's own task is the only caller. These are file-scope on purpose —
// a 200 px panel resolving 15 rows must not put two 8x8 double matrices on the main task's 12.6 KB of headroom.
struct Cand {
    int    node = -1;
    double lat = 0.0;
    double lon = 0.0;
};

Cand   g_cand[kRxPathMaxHops][kRxPathMaxCand];
int    g_cand_count[kRxPathMaxHops];
double g_fwd[kRxPathMaxHops][kRxPathMaxCand];
double g_bck[kRxPathMaxHops][kRxPathMaxCand];

double distKm(const Cand& a, const Cand& b) {
    const double dlat = (b.lat - a.lat) * kPi / 180.0;
    const double dlon = (b.lon - a.lon) * kPi / 180.0;
    const double la1  = a.lat * kPi / 180.0;
    const double la2  = b.lat * kPi / 180.0;
    const double s1   = sin(dlat / 2.0);
    const double s2   = sin(dlon / 2.0);
    double       h    = s1 * s1 + cos(la1) * cos(la2) * s2 * s2;
    if (h < 0.0) h = 0.0;
    if (h > 1.0) h = 1.0;
    return 2.0 * kEarthRadiusKm * atan2(sqrt(h), sqrt(1.0 - h));
}

// Candidates for one hop, then the repeater preference. Bounded by kRxPathMaxCand; a ninth candidate is not a
// silent reordering, it is simply not considered (the panel has already made the honest point when it says the
// hop is ambiguous).

void resolveRun(RxPathResult* out, int first, int last, bool anchor_me, const Cand& me) {
    const int n = last - first + 1;
    if (n <= 0) return;

    for (int i = 0; i < n; ++i) {
        const int ci = first + i;
        for (int j = 0; j < g_cand_count[ci]; ++j) {
            g_fwd[i][j] = kInf;
            g_bck[i][j] = kInf;
        }
    }

    // Forward: the cheapest chain that ends at each candidate of this hop.
    for (int j = 0; j < g_cand_count[first]; ++j) g_fwd[0][j] = 0.0;
    for (int i = 1; i < n; ++i) {
        const int prev = first + i - 1;
        const int cur  = first + i;
        for (int j = 0; j < g_cand_count[cur]; ++j) {
            for (int k = 0; k < g_cand_count[prev]; ++k) {
                if (g_fwd[i - 1][k] >= kInf) continue;
                const double c = g_fwd[i - 1][k] + rxPathLinkCostKm(distKm(g_cand[prev][k], g_cand[cur][j]));
                if (c < g_fwd[i][j]) g_fwd[i][j] = c;
            }
        }
    }

    // Backward: the cheapest chain from each candidate to the run's end. S525 r4: when the run reaches the
    // PACKET's last hop and My position is set, the end costs the leg to US — the same link cost as any hop, so
    // the nearest repeater to us wins. Every other run keeps the old 0 terminal.
    for (int j = 0; j < g_cand_count[last]; ++j)
        g_bck[n - 1][j] = (anchor_me && me.node != -1)
                              ? rxPathLinkCostKm(distKm(g_cand[last][j], me))
                              : 0.0;
    for (int i = n - 2; i >= 0; --i) {
        const int cur  = first + i;
        const int next = first + i + 1;
        for (int j = 0; j < g_cand_count[cur]; ++j) {
            for (int k = 0; k < g_cand_count[next]; ++k) {
                if (g_bck[i + 1][k] >= kInf) continue;
                const double c = rxPathLinkCostKm(distKm(g_cand[cur][j], g_cand[next][k])) + g_bck[i + 1][k];
                if (c < g_bck[i][j]) g_bck[i][j] = c;
            }
        }
    }

    // S525 r4: the end's total cost includes the backward terminal (0 without My position, the leg to us with
    // it), so the anchor really chooses the chain. strict `<` keeps the old first-minimum tie-break.
    double best = kInf;
    int    j    = -1;
    for (int k = 0; k < g_cand_count[last]; ++k) {
        if (g_fwd[n - 1][k] >= kInf) continue;
        const double c = g_fwd[n - 1][k] + g_bck[n - 1][k];
        if (c < best) {
            best = c;
            j    = k;
        }
    }
    if (best >= kInf || j < 0) return;

    // The chosen chain: backtrack from the best end, so every chosen hop really is on ONE route (not the
    // independent per-hop minimum, which can pick candidates from two different routes).
    int chosen[kRxPathMaxHops];
    chosen[n - 1] = j;
    for (int i = n - 1; i > 0; --i) {
        const int prev = first + i - 1;
        const int cur  = first + i;
        int       pick = -1;
        double    pcost = kInf;
        for (int k = 0; k < g_cand_count[prev]; ++k) {
            if (g_fwd[i - 1][k] >= kInf) continue;
            const double c = g_fwd[i - 1][k] + rxPathLinkCostKm(distKm(g_cand[prev][k], g_cand[cur][j]));
            if (c < pcost) { pcost = c; pick = k; }
        }
        chosen[i - 1] = pick;
        j             = pick;
        if (pick < 0) return;
    }

    for (int i = 0; i < n; ++i) {
        const int ci = first + i;
        out->hop[ci].node = g_cand[ci][chosen[i]].node;
        ++out->placed;
    }

    // Ambiguity: another candidate for the SAME hop whose best whole route is within the 12 km margin.
    for (int i = 0; i < n; ++i) {
        const int ci = first + i;
        for (int k = 0; k < g_cand_count[ci]; ++k) {
            if (k == chosen[i]) continue;
            if (g_fwd[i][k] >= kInf || g_bck[i][k] >= kInf) continue;
            if (g_fwd[i][k] + g_bck[i][k] <= best + kRxPathAmbiguousKm) {
                out->hop[ci].ambiguous = true;
                break;
            }
        }
    }
}

}  // namespace

double rxPathLinkCostKm(double km) {
    if (km > kRxPathMaxLinkKm) return km + kRxPathPenaltyKm + kRxPathPenaltyPerKm * (km - kRxPathMaxLinkKm);
    return km;
}

bool resolveRxPath(const ContactStore& s, const uint8_t* path, uint8_t hops, uint8_t hash_size,
                   RxPathResult* out, bool have_me, int32_t me_lat_e6, int32_t me_lon_e6) {
    if (out == nullptr) return false;
    *out = RxPathResult{};
    if (path == nullptr || hops == 0 || hash_size < 1 || hash_size > 3) return false;
    if (s.c == nullptr || s.count == 0) return false;

    const int n = (hops > kRxPathMaxHops) ? kRxPathMaxHops : (int)hops;
    out->count  = (uint8_t)n;
    out->partial = (hops > kRxPathMaxHops);

    for (int i = 0; i < n; ++i) {
        RxPathHop& h = out->hop[i];
        h.len = hash_size;
        memcpy(h.hash, path + (size_t)i * hash_size, hash_size);
        pathHopLabel(s, h.hash, h.len, h.label, sizeof(h.label));

        g_cand_count[i] = 0;
        bool any_repeater = false;
        for (size_t k = 0; k < s.count && k < kMaxContacts; ++k) {
            const Contact& c = s.c[k];
            if (contactKeyIncomplete(c.pub)) continue;
            if (memcmp(c.pub, h.hash, h.len) != 0) continue;
            if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) continue;   // no position, no candidate
            if (c.type == (uint8_t)NodeType::Repeater) any_repeater = true;
        }

        for (size_t k = 0; k < s.count && k < kMaxContacts; ++k) {
            const Contact& c = s.c[k];
            if (contactKeyIncomplete(c.pub)) continue;
            if (memcmp(c.pub, h.hash, h.len) != 0) continue;
            if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) continue;
            if (any_repeater && c.type != (uint8_t)NodeType::Repeater) continue;
            if (g_cand_count[i] >= kRxPathMaxCand) break;
            Cand& cd = g_cand[i][g_cand_count[i]++];
            cd.node  = (int)k;
            cd.lat   = (double)c.lat_e6 / 1000000.0;
            cd.lon   = (double)c.lon_e6 / 1000000.0;
        }
    }

    // S525 r4: OUR end, when the user set one. node = -1 means "not set"; it is only ever a COST, never a
    // drawn hop or a candidate.
    Cand me;
    if (have_me && om::map::positionDrawable(true, me_lat_e6, me_lon_e6)) {
        me.node = -2;
        me.lat  = (double)me_lat_e6 / 1000000.0;
        me.lon  = (double)me_lon_e6 / 1000000.0;
    }

    // Resolve each contiguous run of hops that have candidates; an empty hop is a GAP and splits the chain.
    int i = 0;
    while (i < n) {
        while (i < n && g_cand_count[i] == 0) ++i;
        if (i >= n) break;
        const int first = i;
        while (i + 1 < n && g_cand_count[i + 1] > 0) ++i;
        resolveRun(out, first, i, i == n - 1, me);
        ++i;
    }

    out->partial = out->partial || (out->placed < out->count);
    return true;
}

int rxPathSenderNode(const ContactStore& s, const uint8_t* key_prefix, uint8_t key_len, const char* name) {
    if (s.c == nullptr) return -1;
    // S556 B-I4: a keyed row is resolved by key ONLY; it must not fall back to a name another contact may
    // have taken after a rename or delete.
    if (key_prefix != nullptr && key_len > 0) {
        if (key_len > 8) key_len = 8;
        int match = -1;
        for (size_t i = 0; i < s.count && i < kMaxContacts; ++i) {
            const Contact& c = s.c[i];
            if (contactKeyIncomplete(c.pub)) continue;
            if (memcmp(c.pub, key_prefix, key_len) != 0) continue;
            if (match >= 0) return -1;   // two full-key contacts share the prefix: names nobody
            match = (int)i;
        }
        return match;
    }
    if (name == nullptr || name[0] == '\0') return -1;
    int match = -1;
    for (size_t i = 0; i < s.count && i < kMaxContacts; ++i) {
        const Contact& c = s.c[i];
        if (contactKeyIncomplete(c.pub)) continue;
        if (strcmp(c.name, name) != 0) continue;
        if (match >= 0) return -1;   // two contacts share the name: names nobody
        match = (int)i;
    }
    return match;
}

int rxPathSenderNode(const ContactStore& s, const char* name) {
    return rxPathSenderNode(s, nullptr, 0, name);
}

}  // namespace mc
}  // namespace om
