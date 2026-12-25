// SPDX-License-Identifier: MIT
// S535 round V: the pure GPS rules — see core/gps.h. No IDF, no NVS, no drawing.
#include "gps.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace om {
namespace gps {
namespace {

const char* const kTalkers[] = {"GP", "GN", "GL", "GA", "BD", "GB", "QZ"};

// The talker's slot in Fix::view_by_talker (same order as kTalkers), -1 for an unknown one.
int talkerSlot(const char* t) {
    for (size_t i = 0; i < sizeof(kTalkers) / sizeof(kTalkers[0]); ++i)
        if (t[0] == kTalkers[i][0] && t[1] == kTalkers[i][1]) return (int)i;
    return -1;
}

bool isTalker(const char* t) { return talkerSlot(t) >= 0; }

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

uint8_t fieldU8(const Field& f, bool* ok) {
    *ok = false;
    if (f.p == nullptr || f.n == 0 || f.n > 3) return 0;
    unsigned v = 0;
    for (uint8_t i = 0; i < f.n; ++i) {
        if (f.p[i] < '0' || f.p[i] > '9') return 0;
        v = v * 10 + (unsigned)(f.p[i] - '0');
    }
    *ok = true;
    return (uint8_t)(v > 255 ? 255 : v);
}

bool fieldHdop(const Field& f, uint16_t* out) {
    if (f.p == nullptr || f.n == 0 || f.n >= 10) return false;
    char tmp[12];
    memcpy(tmp, f.p, f.n);
    tmp[f.n] = '\0';
    bool  dot = false;
    for (uint8_t i = 0; i < f.n; ++i) {
        const char c = tmp[i];
        if (c == '.') {
            if (dot) return false;
            dot = true;
        } else if (c < '0' || c > '9') {
            return false;   // no sign, exponent, NaN or hex floats from a corrupted sentence
        }
    }
    char* end = nullptr;
    const double v = strtod(tmp, &end);
    if (end == tmp || *end != '\0' || !(v >= 0.0 && v <= 99.9)) return false;
    *out = (uint16_t)lround(v * 10.0);
    return true;
}

char hemiChar(const Field& f) { return (f.n == 1 && f.p != nullptr) ? f.p[0] : '\0'; }

bool parseUtcTime(const Field& f, int* h, int* m, int* s) {
    if (f.p == nullptr || f.n < 6) return false;
    // hhmmss[.sss]
    for (int i = 0; i < 6; ++i)
        if (f.p[i] < '0' || f.p[i] > '9') return false;
    *h = (f.p[0] - '0') * 10 + (f.p[1] - '0');
    *m = (f.p[2] - '0') * 10 + (f.p[3] - '0');
    *s = (f.p[4] - '0') * 10 + (f.p[5] - '0');
    if (*h > 23 || *m > 59 || *s > 60) return false;
    if (*s == 60) *s = 59;   // leap second: a valid timestamp, clamped to the second before
    return true;
}

bool parseUtcDate(const Field& f, int* y, int* mo, int* d) {
    if (f.p == nullptr || f.n != 6) return false;
    for (int i = 0; i < 6; ++i)
        if (f.p[i] < '0' || f.p[i] > '9') return false;
    *d  = (f.p[0] - '0') * 10 + (f.p[1] - '0');
    *mo = (f.p[2] - '0') * 10 + (f.p[3] - '0');
    const int yy = (f.p[4] - '0') * 10 + (f.p[5] - '0');
    // NMEA's 2-digit year: 80..99 is the 20th century, 00..79 the 21st (the receiver's own RMC rule).
    *y = yy >= 80 ? 1900 + yy : 2000 + yy;
    return true;
}

bool leapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int daysInMonth(int y, int m) {
    static const uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && leapYear(y)) return 29;
    return kDays[m - 1];
}

// Days since 1970-01-01 (Howard Hinnant's civil algorithm, integer only).
int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2 ? -3u : 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

}  // namespace

// -------------------------------------------------------------------------------------------------- NMEA lines
void assemblerReset(LineAssembler& a) {
    a.len      = 0;
    a.overflow = false;
    a.buf[0]   = '\0';
}

int assemblerFeed(LineAssembler& a, uint8_t byte, char* out, size_t cap) {
    if (out == nullptr || cap < 2) return 0;

    // A '$' starts a sentence. Junk before it (wrong baud, a lost byte) is dropped here, not in the parser.
    if (byte == '$' && a.len > 0) {
        a.len    = 0;
        a.overflow = false;
    }
    if (byte == '\n') {
        const bool dropped = a.overflow;
        size_t     n       = a.len;
        while (n > 0 && a.buf[n - 1] == '\r') --n;
        a.len = 0;
        a.overflow = false;
        if (dropped) {
            ++a.dropped;
            return -1;
        }
        if (n == 0) return 0;
        if (n >= cap) n = cap - 1;
        memcpy(out, a.buf, n);
        out[n] = '\0';
        return 1;
    }
    if (byte == '\r') return 0;   // stripped; a lone '\r' never ends a line
    if (a.len + 1 >= kLineMax || a.len + 1 >= cap) {
        a.overflow = true;
        return 0;
    }
    a.buf[a.len++] = (char)byte;
    return 0;
}

uint8_t nmeaChecksum(const char* body, size_t len) {
    uint8_t x = 0;
    for (size_t i = 0; i < len; ++i) x ^= (uint8_t)body[i];
    return x;
}

bool nmeaChecksumOk(const char* line) {
    if (line == nullptr || line[0] != '$') return false;
    const char* star = strchr(line, '*');
    if (star == nullptr) return false;
    const int hi = hexVal(star[1]);
    const int lo = hexVal(star[2]);
    if (hi < 0 || lo < 0) return false;
    const char after = star[3];
    if (after != '\0' && after != '\r' && after != '\n') return false;
    return nmeaChecksum(line + 1, (size_t)(star - (line + 1))) == (uint8_t)((hi << 4) | lo);
}

bool parseNmea(const char* line, NmeaFields* out) {
    if (out == nullptr || !nmeaChecksumOk(line)) return false;
    *out      = NmeaFields{};
    const char* star = strchr(line, '*');
    const char* p    = line + 1;
    const char* end  = star;
    int         n    = 0;
    while (p <= end && n < (int)(sizeof(out->field) / sizeof(out->field[0]))) {
        const char* comma = p;
        while (comma < end && *comma != ',') ++comma;
        out->field[n].p = p;
        out->field[n].n = (uint8_t)(comma - p);
        ++n;
        if (comma >= end) break;
        p = comma + 1;
    }
    out->count = (uint8_t)n;
    if (n == 0 || out->field[0].n != 5) return false;
    const char* a = out->field[0].p;
    if (!isTalker(a)) return false;
    out->talker[0] = a[0];
    out->talker[1] = a[1];
    out->talker[2] = '\0';
    out->type[0]   = a[2];
    out->type[1]   = a[3];
    out->type[2]   = a[4];
    out->type[3]   = '\0';
    return true;
}

bool isPcas06Answer(const NmeaFields& f) {
    if (strcmp(f.type, "TXT") != 0) return false;
    if (strcmp(f.talker, "GP") != 0 && strcmp(f.talker, "GN") != 0) return false;
    if (f.count <= 4 || f.field[4].p == nullptr || f.field[4].n < 3) return false;
    return memcmp(f.field[4].p, "SW=", 3) == 0;
}

bool isPcas06Answer(const char* line) {
    NmeaFields f;
    if (!parseNmea(line, &f)) return false;
    return isPcas06Answer(f);
}

bool parseCoordinate(const Field& value, char hemi, bool is_lat, int32_t* out_e6) {
    if (out_e6 == nullptr || value.p == nullptr || value.n == 0) return false;
    if (is_lat) {
        if (hemi != 'N' && hemi != 'S') return false;
    } else {
        if (hemi != 'E' && hemi != 'W') return false;
    }
    const int deg_digits = is_lat ? 2 : 3;
    if (value.n <= (uint8_t)deg_digits) return false;

    char tmp[24];
    if (value.n >= sizeof(tmp)) return false;
    memcpy(tmp, value.p, value.n);
    tmp[value.n] = '\0';

    int deg = 0;
    for (int i = 0; i < deg_digits; ++i) {
        if (tmp[i] < '0' || tmp[i] > '9') return false;
        deg = deg * 10 + (tmp[i] - '0');
    }
    // ddmm.mmmm / dddmm.mmmm: the rest after the degree digits is the MINUTES value. Only digits and at most
    // one '.' are allowed: strtod alone would accept "nan", "inf", a sign or a hex float, and llround(NaN) is UB.
    const char* minstr = tmp + deg_digits;
    if (*minstr == '\0') return false;
    bool dot = false;
    for (const char* q = minstr; *q != '\0'; ++q) {
        if (*q == '.') {
            if (dot) return false;
            dot = true;
        } else if (*q < '0' || *q > '9') {
            return false;
        }
    }
    char*        end     = nullptr;
    const double minutes = strtod(minstr, &end);
    if (end == minstr || *end != '\0') return false;
    if (!(minutes >= 0.0 && minutes < 60.0)) return false;

    const int    max_deg = is_lat ? 90 : 180;
    const double total   = (double)deg + minutes / 60.0;
    if (total > (double)max_deg) return false;
    double signed_deg = total;
    if (hemi == 'S' || hemi == 'W') signed_deg = -total;
    const int32_t e6 = (int32_t)llround(signed_deg * 1000000.0);
    if (e6 < (is_lat ? -90000000 : -180000000) || e6 > (is_lat ? 90000000 : 180000000)) return false;
    *out_e6 = e6;
    return true;
}

bool utcEpoch(int year, int month, int day, int hour, int minute, int second, uint32_t* out) {
    if (out == nullptr) return false;
    if (year < 1980 || year > 2099) return false;
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > daysInMonth(year, month)) return false;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) return false;
    if (second == 60) second = 59;
    const int64_t days = daysFromCivil(year, (unsigned)month, (unsigned)day);
    const int64_t secs = days * 86400 + hour * 3600 + minute * 60 + second;
    if (secs < 0 || secs > 0xFFFFFFFFll) return false;
    *out = (uint32_t)secs;
    return true;
}

// ------------------------------------------------------------------------------------------------------- fixes
bool applyNmea(Fix& fix, const char* line, uint32_t now_ms) {
    NmeaFields f;
    if (!parseNmea(line, &f)) return false;

    const char* type = f.type;
    if (strcmp(type, "GGA") == 0) {
        if (f.count < 9) return false;
        bool ok = false;
        const uint8_t quality = fieldU8(f.field[6], &ok);
        if (!ok) return false;
        fix.quality = quality;
        const uint8_t sats = fieldU8(f.field[7], &ok);
        if (ok) fix.sats = sats;
        uint16_t hd = 0;
        if (fieldHdop(f.field[8], &hd)) {
            fix.hdop_valid = true;
            fix.hdop_x10   = hd;
        }
        if (quality == 0) {
            fix.pos_valid = false;
            return true;
        }
        int32_t lat = 0, lon = 0;
        if (!parseCoordinate(f.field[2], hemiChar(f.field[3]), true, &lat)) {
            fix.pos_valid = false;
            return true;
        }
        if (!parseCoordinate(f.field[4], hemiChar(f.field[5]), false, &lon)) {
            fix.pos_valid = false;
            return true;
        }
        if (lat == 0 && lon == 0) {   // empty fields are no data, never Null Island
            fix.pos_valid = false;
            return true;
        }
        fix.lat_e6     = lat;
        fix.lon_e6     = lon;
        fix.pos_valid  = true;
        fix.updated_ms = now_ms;
        fix.ever_fixed = true;   // S556 D-B8: a later no-fix sentence must not erase the last real fix time
        return true;
    }

    if (strcmp(type, "RMC") == 0) {
        if (f.count < 10) return false;
        const char status = f.field[2].n ? f.field[2].p[0] : '\0';
        fix.rmc_status_a  = status == 'A';

        int h = 0, m = 0, s = 0, d = 0, mo = 0, y = 0;
        if (parseUtcTime(f.field[1], &h, &m, &s) && parseUtcDate(f.field[9], &y, &mo, &d)) {
            uint32_t epoch = 0;
            if (utcEpoch(y, mo, d, h, m, s, &epoch)) {
                fix.utc_valid = true;
                fix.utc_epoch = epoch;
            } else {
                fix.utc_valid = false;
                fix.utc_epoch = 0;
            }
        } else {
            fix.utc_valid = false;
            fix.utc_epoch = 0;
        }

        if (!fix.rmc_status_a) {
            fix.pos_valid = false;
            return true;
        }
        int32_t lat = 0, lon = 0;
        if (!parseCoordinate(f.field[3], hemiChar(f.field[4]), true, &lat) ||
            !parseCoordinate(f.field[5], hemiChar(f.field[6]), false, &lon)) {
            fix.pos_valid = false;
            return true;
        }
        if (lat == 0 && lon == 0) {
            fix.pos_valid = false;
            return true;
        }
        fix.lat_e6     = lat;
        fix.lon_e6     = lon;
        fix.pos_valid  = true;
        fix.updated_ms = now_ms;
        fix.ever_fixed = true;   // S556 D-B8: same as the GGA path
        return true;
    }

    if (strcmp(type, "GSA") == 0) {
        if (f.count < 17) return false;
        bool ok = false;
        const uint8_t ft = fieldU8(f.field[2], &ok);
        if (!ok || ft > 3) return false;
        fix.fix_type = ft;
        uint16_t hd = 0;
        if (fieldHdop(f.field[16], &hd)) {
            fix.hdop_valid = true;
            fix.hdop_x10   = hd;
        }
        return true;
    }

    if (strcmp(type, "GSV") == 0) {
        if (f.count < 4) return false;
        bool ok = false;
        const uint8_t sats = fieldU8(f.field[3], &ok);
        const int     slot = talkerSlot(f.talker);
        if (ok && slot >= 0) {
            fix.view_by_talker[slot] = sats;
            unsigned sum = 0;
            for (size_t i = 0; i < sizeof(fix.view_by_talker); ++i) sum += fix.view_by_talker[i];
            fix.sats_view = (uint8_t)(sum > 255u ? 255u : sum);
        }
        return true;
    }
    return false;
}

// ------------------------------------------------------------------------------------------ position source
Effective choosePosition(bool gps_choice, Source transport, const Position& picked, const Fix& fix,
                         uint32_t now_ms) {
    Effective e;
    e.waiting_for_gps = gps_choice;
    if (gps_choice && transport != Source::Off && fixFresh(fix, now_ms)) {
        e.pos.set    = true;
        e.pos.lat_e6 = fix.lat_e6;
        e.pos.lon_e6 = fix.lon_e6;
        e.origin     = Origin::Gps;
        e.fix_age_s  = fixAgeS(fix, now_ms);
        e.waiting_for_gps = false;
        return e;
    }
    if (picked.set) {
        e.pos    = picked;
        e.origin = Origin::Picked;
        e.waiting_for_gps = false;
    }
    return e;
}

void formatCoordinate3(char* out, size_t cap, int32_t e6, bool is_lat) {
    if (out == nullptr || cap == 0) return;
    const bool    neg = e6 < 0;
    int64_t       v   = neg ? -(int64_t)e6 : e6;
    v = (v + 500) / 1000;   // 3 decimals: round at 0.001 deg
    const int64_t whole = v / 1000;
    const int64_t milli = v % 1000;
    const char    hemi  = is_lat ? (neg ? 'S' : 'N') : (neg ? 'W' : 'E');
    snprintf(out, cap, "%lld.%03lld %c", (long long)whole, (long long)milli, hemi);
}

const char* positionValueText(char* out, size_t cap, const Effective& eff, uint32_t now_ms) {
    (void)now_ms;
    if (out == nullptr || cap == 0) return "";
    if (!eff.pos.set) {
        snprintf(out, cap, "%s", eff.waiting_for_gps ? "waiting for GPS" : "Not set");
        return out;
    }
    char lat[16], lon[16];
    formatCoordinate3(lat, sizeof(lat), eff.pos.lat_e6, true);
    formatCoordinate3(lon, sizeof(lon), eff.pos.lon_e6, false);
    if (eff.origin == Origin::Gps) {
        snprintf(out, cap, "%s %s \xC2\xB7 GPS %u s", lat, lon, (unsigned)eff.fix_age_s);
    } else {
        snprintf(out, cap, "%s %s \xC2\xB7 picked", lat, lon);
    }
    return out;
}

// S556 D-B8: "Last fix age" keeps the last REAL fix. A GGA quality 0 / RMC V clears pos_valid (Status says
// "No fix") but ever_fixed stays true, so the age is still shown ("5 s ago") instead of a false "never".
const char* lastFixText(char* out, size_t cap, bool have_data, const Fix& fix, uint32_t now_ms) {
    if (out == nullptr || cap == 0) return "";
    if (!have_data) {
        snprintf(out, cap, "No data");
        return out;
    }
    if (!fixEverHad(fix)) {
        snprintf(out, cap, "never");
        return out;
    }
    const unsigned age = (unsigned)lastFixAgeS(fix, now_ms);
    if (fix.pos_valid)
        snprintf(out, cap, "%u s", age);
    else
        snprintf(out, cap, "%u s ago", age);
    return out;
}

const char* statusText(char* out, size_t cap, Source transport, bool pins_set, bool have_data, const Fix& fix,
                       uint32_t now_ms) {
    if (out == nullptr || cap == 0) return "";
    if (transport == Source::Off) {
        snprintf(out, cap, "Off");
        return out;
    }
    if (transport == Source::Uart && !pins_set) {
        snprintf(out, cap, "UART pins not set");
        return out;
    }
    if (!have_data) {
        snprintf(out, cap, "No data");
        return out;
    }
    if (!fixFresh(fix, now_ms)) {
        // Always the number, 0 included: "No fix" alone could not tell "nothing heard" from "not counted".
        snprintf(out, cap, "No fix, %u sats in view", (unsigned)fix.sats_view);
        return out;
    }
    const char* kind = fix.fix_type == 3 ? "3D fix" : (fix.fix_type == 2 ? "2D fix" : "Fix");
    if (fix.hdop_valid)
        snprintf(out, cap, "%s, %u used / %u in view, HDOP %u.%u", kind, (unsigned)fix.sats,
                 (unsigned)fix.sats_view, (unsigned)(fix.hdop_x10 / 10), (unsigned)(fix.hdop_x10 % 10));
    else
        snprintf(out, cap, "%s, %u used / %u in view", kind, (unsigned)fix.sats, (unsigned)fix.sats_view);
    return out;
}

const char* statusShortText(char* out, size_t cap, Source transport, bool pins_set, bool have_data, const Fix& fix,
                            uint32_t now_ms) {
    if (out == nullptr || cap == 0) return "";
    if (transport == Source::Off) {
        snprintf(out, cap, "off");
        return out;
    }
    if (transport == Source::Uart && !pins_set) {
        snprintf(out, cap, "pins not set");
        return out;
    }
    if (!have_data) {
        snprintf(out, cap, "no data");
        return out;
    }
    if (!fixFresh(fix, now_ms)) {
        snprintf(out, cap, "no fix");
        return out;
    }
    const char* kind = fix.fix_type == 3 ? "3D fix" : (fix.fix_type == 2 ? "2D fix" : "Fix");
    snprintf(out, cap, "%s, %u sats", kind, (unsigned)fix.sats);
    return out;
}

const char* headerSatsText(const Fix& fix, bool have_data, uint32_t now_ms, char* out, size_t cap, bool* lit) {
    const bool fresh = have_data && fixFresh(fix, now_ms);
    if (lit != nullptr) *lit = fresh;
    if (out == nullptr || cap == 0) return "";
    if (!have_data) {
        out[0] = '\0';
        return out;
    }
    snprintf(out, cap, "%u/%u", (unsigned)fix.sats, (unsigned)fix.sats_view);
    return out;
}

// ----------------------------------------------------------------------------------------------- auto baud
void autoBaudBegin(AutoBaud& a, uint32_t now_ms) {
    a.enabled      = true;
    a.locked       = false;
    a.index        = 0;
    a.good         = 0;
    a.window_start = now_ms;
    a.last_good_ms = now_ms;
    a.baud         = kAutoBaudCandidates[0];
}

AutoBaudResult autoBaudSentence(AutoBaud& a, bool checksum_ok, uint32_t now_ms) {
    if (!a.enabled) return AutoBaudResult::None;
    if (a.locked) {
        if (checksum_ok) {
            a.last_good_ms = now_ms;
            return AutoBaudResult::None;
        }
        return autoBaudTick(a, now_ms);
    }
    if (checksum_ok) {
        if (a.good < 255) ++a.good;
        a.last_good_ms = now_ms;
        if (a.good >= 2) {
            a.locked = true;
            a.baud   = autoBaudCandidate(a);
        }
        return AutoBaudResult::None;
    }
    // A bad checksum at the wrong baud is expected: it does not extend the window.
    return autoBaudTick(a, now_ms);
}

AutoBaudResult autoBaudTick(AutoBaud& a, uint32_t now_ms) {
    if (!a.enabled) return AutoBaudResult::None;
    if (a.locked) {
        if ((uint32_t)(now_ms - a.last_good_ms) >= kAutoBaudSilenceMs) {
            a.locked       = false;
            a.index        = 0;
            a.good         = 0;
            a.window_start = now_ms;
            a.last_good_ms = now_ms;
            a.baud         = autoBaudCandidate(a);
            return AutoBaudResult::Retune;
        }
        return AutoBaudResult::None;
    }
    if ((uint32_t)(now_ms - a.window_start) >= kAutoBaudWindowMs) {
        a.index        = (uint8_t)((a.index + 1) % kAutoBaudCount);
        a.good         = 0;
        a.window_start = now_ms;
        a.baud         = autoBaudCandidate(a);
        return AutoBaudResult::Retune;
    }
    return AutoBaudResult::None;
}

// -------------------------------------------------------------------------------------------------- clock
ClockPlan clockPlan(const Fix& fix, bool clock_plausible, uint32_t clock_now, uint32_t now_mono_s,
                    bool last_set_valid, uint32_t last_set_mono_s) {
    ClockPlan p;
    if (!fix.rmc_status_a || !fix.utc_valid) return p;
    if (!om::clock::plausible(fix.utc_epoch)) return p;
    if (last_set_valid && (uint32_t)(now_mono_s - last_set_mono_s) < kClockMinPeriodS) return p;
    if (clock_plausible) {
        const int64_t diff = (int64_t)fix.utc_epoch - (int64_t)clock_now;
        const int64_t absd = diff < 0 ? -diff : diff;
        if (absd <= (int64_t)kClockGapS) return p;
    }
    p.set   = true;
    p.epoch = fix.utc_epoch;
    return p;
}

}  // namespace gps
}  // namespace om
