// SPDX-License-Identifier: MIT
// S535 round V: the EXTERNAL GPS as a device: NVS settings, UART1 on the chosen CATT/EXP pins, the USB host/VCP
// port, one parser feeding one mutex-protected snapshot, and the clock path. The RULES live in core/gps.h
// (host-tested).
//
// Source Off = NOTHING initialised: no UART driver, no USB host, no port power. Source UART = UART1 on the chosen
// pins (7 CATT + 6 EXP, see core/gps.h) with an RX ring buffer and one small GPS task. Source USB = the ESP-IDF
// USB host + CDC-ACM + the CP210x/CH34x/FTDI VCP drivers, with the port's boost supply ON only while USB is the
// source (battery).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "gps.h"
#include "my_position.h"

namespace om {
namespace gpslink {

// NVS namespace "mcgps". Every key, with its type and default:
//   src  u8  default 0        Off / UART / USB
//   pos  u8  default 0        Picked / GPS (Map > Position source)
//   urx  u8  default 54       GPS UART RX GPIO (the GPS's TX wire); owner default = EXP pin 19 (E8, GPIO54)
//   utx  u8  default 49       GPS UART TX GPIO (the GPS's RX wire); owner default = EXP pin 20 (E9, GPIO49)
//   baud u32 default 0        Auto; otherwise 4800/9600/38400/57600/115200
//   clk  u32 default 0        epoch of the last clock set from GPS (0 = never)
inline constexpr const char* kNvsNamespace = "mcgps";

struct Settings {
    uint8_t  pos_choice = 0;   // 0 Picked, 1 GPS
    uint8_t  source     = 0;   // gps::Source
    uint8_t  rx_gpio    = gps::kGpsDefaultRxGpio;
    uint8_t  tx_gpio    = gps::kGpsDefaultTxGpio;
    uint32_t baud       = 0;   // 0 = Auto
};

// Load NVS and, when Source != Off, start that transport. Call once after NVS is mounted.
void begin();

// Main task, every loop pass: freshness first-fix / fix-lost logs, the once-a-minute summary, and the clock rule.
// Returns true when the visible GPS state changed (status bar / Settings value), so the page repaints.
bool service();

// Main task: a Settings row changed. Writes NVS, then restarts the transport cleanly (a UART driver is deleted
// before it is installed again; the USB device is closed before the host is used again).
const Settings& settings();
bool setPositionChoice(bool gps);
bool setSource(uint8_t source);
bool setRxPin(uint8_t gpio);
bool setTxPin(uint8_t gpio);
bool setBaud(uint32_t baud);
void restart();

inline bool sourceOn() { return settings().source != (uint8_t)gps::Source::Off; }

// A copy of the latest fix. `have_data` = any checksum-valid sentence has ever arrived this transport start.
void snapshot(gps::Fix* fix, bool* have_data);

bool pinsSet();

// The Settings › GPS › Status value: "Off", "UART pins not set", "No data", "No fix, 5 sats in view",
// "3D fix, 9 sats, HDOP 1.1".
const char* statusText(char* out, size_t cap);

// The effective My position under Filip's rule (core/gps.h::choosePosition). False = no position at all.
bool effective(om::map::MyPosition* out, gps::Origin* origin);

// That position as the Settings value: "46.051 N 14.506 E · GPS 3 s", "… · picked", "waiting for GPS".
const char* positionText(char* out, size_t cap);

// The last clock set from GPS as local HH:MM:SS, or "never".
const char* lastClockSetText(char* out, size_t cap);

// One pin's row label ("CATT 5 · GPIO15", "EXP 19 · GPIO54 (E8)"), for Settings. Index 0..kGpsPinCount-1.
const char* pinLabelForGpio(uint8_t gpio, char* out, size_t cap);

}  // namespace gpslink
}  // namespace om
