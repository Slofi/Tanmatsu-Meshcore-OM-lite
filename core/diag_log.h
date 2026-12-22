// SPDX-License-Identifier: MIT
// S552 K7: the Map's per-frame diagnostic line. Like the input logger, it is only written while a USB host is
// attached to the console; in the field the line is pure cost and console noise.
#pragma once

namespace om {
namespace ui {

inline bool mapViewLogAllowed(bool usb_serial_connected) { return usb_serial_connected; }

}  // namespace ui
}  // namespace om
