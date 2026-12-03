// SPDX-License-Identifier: MIT
// The C library half of test_radio.cpp's time-zone checks, in its OWN translation unit:
// core/time_zones.h opens `namespace tm`, and <time.h> declares `struct tm` at global scope, so the two cannot
// share a TU (main/mc_link.cpp documents the same rule). Nothing here knows the table; the test passes each
// POSIX string and epoch in.
#include <stdlib.h>
#include <time.h>

extern "C" long tzProbeUtcEpoch(int year, int month, int day, int hour) {
  setenv("TZ", "UTC0", 1);
  tzset();
  struct tm t = {};
  t.tm_year  = year - 1900;
  t.tm_mon   = month - 1;
  t.tm_mday  = day;
  t.tm_hour  = hour;
  t.tm_min   = 0;
  t.tm_sec   = 0;
  t.tm_isdst = 0;
  return (long)mktime(&t);
}

extern "C" int tzProbe(const char* posix, long epoch, int* hour, int* minute) {
  if (posix == nullptr || hour == nullptr || minute == nullptr) return 0;
  setenv("TZ", posix, 1);
  tzset();
  const time_t t = (time_t)epoch;
  struct tm out = {};
  if (localtime_r(&t, &out) == nullptr) return 0;
  *hour   = out.tm_hour;
  *minute = out.tm_min;
  return 1;
}
