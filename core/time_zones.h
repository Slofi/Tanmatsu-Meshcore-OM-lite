// SPDX-License-Identifier: MIT
// Time zones as data (S534 round S): a short list of POSIX TZ strings with plain names.
//
// Why POSIX strings: the C library already knows when a zone's DST starts and ends, so the app stores ONE
// string and never computes an offset. The default is Central Europe — the string today's build hard-codes in
// main/time_source.cpp — so an existing device keeps exactly the clock it has now.
//
// Plain C++17, no IDF, no NVS: the host test sets TZ to each string and converts a known UTC instant in
// summer and in winter, comparing the local hour (and, where the zone has a half hour, the minute).
#pragma once

#include <stddef.h>

namespace tm {

struct TimeZoneChoice {
  const char* name;    // what the row and the picker show
  const char* posix;   // what setenv("TZ", ...) gets
};

// At least the zones the ticket names, in a travel-friendly order: UTC first, then Europe, the US, then the
// rest. Adding one here is the only edit the picker needs.
inline constexpr TimeZoneChoice kTimeZones[] = {
    {"UTC", "UTC0"},
    {"UK / Ireland", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Central Europe", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Eastern Europe", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"US Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"US Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"US Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    {"US Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"Brazil Sao Paulo", "<-03>3"},
    {"Australia Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Australia Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"Australia Perth", "AWST-8"},
    {"Australia Brisbane", "AEST-10"},
    {"New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
    {"Vietnam / Thailand", "<+07>-7"},
};

inline constexpr int kTimeZoneCount = (int)(sizeof(kTimeZones) / sizeof(kTimeZones[0]));

// Central Europe is the default: today's hard-coded string, so a device that has never chosen a zone keeps
// the exact clock it had before this round.
inline constexpr int kDefaultTimeZoneIndex = 2;
inline constexpr const char* kDefaultTimeZonePosix = kTimeZones[kDefaultTimeZoneIndex].posix;

inline bool timeZoneIndexValid(int index) { return index >= 0 && index < kTimeZoneCount; }

// The index of a POSIX string, or -1. Used when a stored string is read back.
inline int timeZoneIndexByPosix(const char* posix) {
  if (posix == nullptr) return -1;
  for (int i = 0; i < kTimeZoneCount; ++i) {
    const char* a = kTimeZones[i].posix;
    const char* b = posix;
    while (*a != '\0' && *a == *b) {
      ++a;
      ++b;
    }
    if (*a == '\0' && *b == '\0') return i;
  }
  return -1;
}

// The index of a plain name, or -1.
inline int timeZoneIndexByName(const char* name) {
  if (name == nullptr) return -1;
  for (int i = 0; i < kTimeZoneCount; ++i) {
    const char* a = kTimeZones[i].name;
    const char* b = name;
    while (*a != '\0' && *a == *b) {
      ++a;
      ++b;
    }
    if (*a == '\0' && *b == '\0') return i;
  }
  return -1;
}

}  // namespace tm
