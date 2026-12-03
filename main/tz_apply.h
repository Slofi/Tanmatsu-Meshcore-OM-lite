// SPDX-License-Identifier: MIT
// The one place that calls setenv("TZ") + tzset(), in a TU that includes <time.h> and therefore NO header
// that opens `namespace tm` (core/radio_plan.h): `struct tm` and `namespace tm` cannot share a translation
// unit, the rule main/mc_link.cpp documents. S534.
#pragma once

namespace om {
namespace tzapply {

// Apply a POSIX TZ string to the C library right now.
void apply(const char* posix);

}  // namespace tzapply
}  // namespace om

namespace om {
namespace radiosettings {

// Apply the STORED zone to the C library right now (radio_settings.cpp owns the stored value). Declared here
// so main/time_source.cpp can call it without including radio_settings.h's `tm` types.
void applyTimeZoneNow();

}  // namespace radiosettings
}  // namespace om
