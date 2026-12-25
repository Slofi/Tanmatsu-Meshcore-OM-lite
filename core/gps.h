// SPDX-License-Identifier: MIT
// S535 round V: an EXTERNAL GPS (CATT/EXP UART or USB VCP) as My position's second source and as a clock.
//
// The Tanmatsu has no GPS inside (Nicolai: "GPS = external module"; WadaMesh shows none). This file is the PURE
// half: NMEA-0183 line assembly, checksum, GGA / RMC / GSA / GSV, coordinate conversion, the auto-baud decision,
// fix freshness, the position-source rule Filip chose, and the clock rule. The device glue (main/gps_link.cpp)
// owns UART1, the USB host, NVS and the clock path; nothing here touches IDF, NVS, FreeRTOS or a UART.
//
// Filip's rule (2026-12-04): Map > Position source = Picked (default, today) or GPS. Source GPS: a FRESH fix
// (valid, age <= 10 s) is My position; without one it FALLS BACK to the picked position, shown as "picked"; with
// neither there is no position, shown as "waiting for GPS". A GPS fix NEVER overwrites the stored picked record.
//
// Talkers accepted: GP, GN, GL, GA, BD, GB, QZ (GPS, any-GNSS, GLONASS, Galileo, BeiDou, BeiDou, QZSS).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "clock.h"   // om::clock::plausible: a GPS date is only a time if it could be one

namespace om {
namespace gps {

// -------------------------------------------------------------------------------------------------- NMEA lines
// A UART at the wrong baud delivers arbitrary bytes, so the assembler resynchronises at '$', strips CR/LF, and
// drops a line longer than `cap` instead of writing past it (the overflow guard). A truncated line (no newline)
// is never returned: it is still in the buffer.
constexpr size_t kLineMax = 128;

struct LineAssembler {
    char     buf[kLineMax] = {};
    size_t   len           = 0;
    bool     overflow      = false;
    uint32_t dropped       = 0;   // complete lines dropped by the overflow guard
};

// Returns 1 when `out` holds a complete line (NUL-terminated, no CR/LF), 0 for "no line yet", -1 for a complete
// but over-long line that was DROPPED. `out` must have room for kLineMax bytes.
int assemblerFeed(LineAssembler& a, uint8_t byte, char* out, size_t cap);
void assemblerReset(LineAssembler& a);

// XOR of every byte between '$' and '*' (exclusive), as NMEA defines it.
uint8_t nmeaChecksum(const char* body, size_t len);

// True when the line is "$...*HH" (with optional CR/LF) and HH equals the XOR. Hex is case-insensitive.
bool nmeaChecksumOk(const char* line);

// --------------------------------------------------------------------------------------------------- sentences
struct Field {
    const char* p = nullptr;
    uint8_t     n = 0;
};

struct NmeaFields {
    char    talker[3] = {};   // "GP", "GN", ...
    char    type[4]   = {};   // "GGA", "RMC", ...
    uint8_t count     = 0;
    Field   field[32] = {};
};

// Validates the checksum and splits the body on ','. False for a bad checksum, an unknown talker, or a body with
// more than 32 fields. A leading '$' is required; CR/LF is optional.
bool parseNmea(const char* line, NmeaFields* out);

// The AT6558R/ATGM336H family answers $PCAS06,0 with a firmware line whose text field (field[4]) starts with
// "SW=", e.g. "$GPTXT,01,01,02,SW=URANUS5,V5.3.0.0". Other checksum-valid TXT lines are UNSOLICITED: antenna
// status ("$GPTXT,01,01,01,ANTENNA OPEN"), the power-up banner (MA=/HW=/IC=/SW=/MO=). Taking any TXT as the
// answer would report "TX wire OK" from an antenna line with the TX wire cut, and would hide the real answer.
// True ONLY for a checksum-valid $GPTXT or $GNTXT whose field[4] starts with "SW=". The const char* overload
// parses and validates the checksum itself, so a bad checksum is false.
bool isPcas06Answer(const NmeaFields& f);
bool isPcas06Answer(const char* line);

// "4807.038" + 'N' -> 48117300 (48.1173 deg). Empty/blank, a wrong hemisphere, a missing decimal part, out of
// range, or a coordinate that would be exactly 0,0 returns false: empty fields are NO DATA, never 0,0.
bool parseCoordinate(const Field& value, char hemi, bool is_lat, int32_t* out_e6);

// UTC date + time -> a Unix epoch. Validates the calendar (a bad date is not a time). Leap seconds (ss == 60)
// are accepted and clamped to 59.
bool utcEpoch(int year, int month, int day, int hour, int minute, int second, uint32_t* out);

// ------------------------------------------------------------------------------------------------------- fixes
struct Fix {
    bool     pos_valid = false;   // a position from a GGA quality > 0 or an RMC status 'A'
    int32_t  lat_e6    = 0;
    int32_t  lon_e6    = 0;
    uint8_t  quality   = 0;       // GGA field 6: 0 none, 1 GPS, 2 DGPS, ...
    uint8_t  fix_type  = 0;       // GSA field 2: 1 none, 2 2D, 3 3D
    uint8_t  sats      = 0;       // GGA field 7: satellites USED in the fix (0 without one)
    // S535 v145 (Claude): satellites IN VIEW come from GSV, one count per talker (GP GN GL GA BD GB QZ), summed.
    // v144 wrote both into `sats`, so the GGA "00" sent every second without a fix wiped the in-view count.
    uint8_t  view_by_talker[7] = {};
    uint8_t  sats_view = 0;
    bool     hdop_valid = false;
    uint16_t hdop_x10   = 0;      // 1.1 -> 11
    bool     rmc_status_a = false;
    bool     utc_valid    = false;
    uint32_t utc_epoch    = 0;    // UTC date + time, as an epoch
    uint32_t updated_ms   = 0;    // monotonic ms of the last VALID position
    // S556 D-B8: a no-fix sentence clears pos_valid but does not undo the last real fix. ever_fixed stays true
    // until the source is reset (Fix{} on transport change), so "Last fix age" keeps telling the truth.
    bool     ever_fixed   = false;
};

// Applies one complete line. Returns true only for a checksum-valid, known sentence of an accepted talker.
// A GGA quality 0 or an RMC status 'V' clears pos_valid; it never leaves an old position looking fresh.
bool applyNmea(Fix& fix, const char* line, uint32_t now_ms);

constexpr uint32_t kFixMaxAgeMs = 10u * 1000u;

// Unsigned subtraction: a 32-bit millisecond clock wrapping is normal on a device left running for weeks.
inline bool fixFresh(const Fix& f, uint32_t now_ms) {
    return f.pos_valid && (uint32_t)(now_ms - f.updated_ms) <= kFixMaxAgeMs;
}

inline uint32_t fixAgeS(const Fix& f, uint32_t now_ms) {
    if (!f.pos_valid) return 0;
    return (uint32_t)(now_ms - f.updated_ms) / 1000u;
}

// S556 D-B8: did a real fix ever arrive since the source was reset? True even after a no-fix sentence cleared
// pos_valid, so the Settings "Last fix age" row does not fall back to "never" under a bridge.
inline bool fixEverHad(const Fix& f) { return f.ever_fixed || f.pos_valid; }

// S556 D-B8: age of the last REAL fix, from updated_ms, whether or not the receiver still reports a fix.
inline uint32_t lastFixAgeS(const Fix& f, uint32_t now_ms) {
    if (!fixEverHad(f)) return 0;
    return (uint32_t)(now_ms - f.updated_ms) / 1000u;
}

// S556 D-B8: the Settings › OM Lite › GPS "Last fix age" value: "No data" before any sentence, "never" until
// the first real fix, then the age of the last real fix even while Status says "No fix".
const char* lastFixText(char* out, size_t cap, bool have_data, const Fix& fix, uint32_t now_ms);

// ------------------------------------------------------------------------------------------- GPS UART pins
// Two connectors may carry the GPS UART:
//
// CATT (external add-on port: official external-add-on-port pinout + catt.pdf; matches badge-bsp
// tanmatsu_hardware.h): a 2x7 2.54 mm socket on the LEFT side. Pin 6 (GPIO34) is NEVER offered: it is both a P4
// strapping pin (esp-idf-v6.0.2 gpio/esp32p4.inc:302, GPIO34-38) and the JTAG DETECT pin. Pins 3/4 (GPIO12/13)
// are the I2C pair and carry launcher add-on detection at startup, so they are offered but marked "CATT I2C".
// Pins 7..10 are normal GPIOs for us (JTAG only while DETECT is low, and they are not used by this app today).
// CATT pin 1/14 is +3.3 V, 2/11/12 is GND; there is no 5 V and the 3.3 V budget is <= 1 A.
//
// EXP (internal add-on port, vendor PCB part J7, a 2x18 socket): pin table from
// docs.tanmatsu.cloud/hardware/connectors/internal-add-on-port, nets confirmed in
// Nicolai-Electronics/tanmatsu-hardware tanmatsu.kicad_pcb:
//     EXP pin 19 = E8  = GPIO54    EXP pin 20 = E9  = GPIO49    EXP pin 21 = E10 = GPIO53
//     EXP pin 23 = E11 = GPIO52    EXP pin 25 = E12 = GPIO51    EXP pin 27 = E13 = GPIO50
// The docs list E8-E13 as "no restrictions"; ONLY these six are offered on EXP. Never offered: E0 (GPIO36, in the
// P4 strapping range GPIO34-38), EXP pins 26/28 (GPIO37/38, boot console + strapping), pins 22/24 (GPIO26/27,
// USB PHY), E3-E6 (need the SD LDO), E2 / I2S / I3C (shared with camera, audio, QWIIC), E1 and E7.
// The badge-bsp tanmatsu target was checked: it does not use GPIO49-54.
//
// The owner's new wiring (Filip, S550): GPS TX wire -> EXP pin 19 (GPIO54) = our UART RX; GPS RX wire ->
// EXP pin 20 (GPIO49) = our UART TX; baud Auto. A stored mcgps urx/utx still wins if it is a valid entry; an
// invalid stored value falls back to these defaults. GPIO34 is not in the table, so it can never be selected.
struct GpsPin {
    const char* connector;   // "CATT" or "EXP"
    uint8_t     pin;         // the number printed on the connector
    uint8_t     gpio;        // the P4 GPIO
    bool        i2c;         // CATT pins 3/4 only: the CATT I2C pair
    const char* net;         // EXP net label ("E8".."E13"); "" for CATT
};

inline constexpr GpsPin kGpsPins[] = {
    // The seven existing CATT entries, unchanged.
    {"CATT", 3, 12, true, ""},  {"CATT", 4, 13, true, ""}, {"CATT", 5, 15, false, ""},
    {"CATT", 7, 4, false, ""},  {"CATT", 8, 5, false, ""}, {"CATT", 9, 2, false, ""},
    {"CATT", 10, 3, false, ""},
    // The six EXP entries (E8-E13, "no restrictions").
    {"EXP", 19, 54, false, "E8"},  {"EXP", 20, 49, false, "E9"},  {"EXP", 21, 53, false, "E10"},
    {"EXP", 23, 52, false, "E11"}, {"EXP", 25, 51, false, "E12"}, {"EXP", 27, 50, false, "E13"},
};
inline constexpr int kGpsPinCount = (int)(sizeof(kGpsPins) / sizeof(kGpsPins[0]));

inline constexpr uint8_t kGpsDefaultRxGpio = 54;   // EXP pin 19 (E8), the GPS's TX wire
inline constexpr uint8_t kGpsDefaultTxGpio = 49;   // EXP pin 20 (E9), the GPS's RX wire

constexpr bool gpsGpioAllowed(uint32_t gpio) {
    for (int i = 0; i < kGpsPinCount; ++i)
        if (kGpsPins[i].gpio == gpio) return true;
    return false;
}

// Every choice row's label: "CATT 5 · GPIO15", "CATT 3 · GPIO12 (CATT I2C)", "EXP 19 · GPIO54 (E8)".
inline const char* gpsPinLabel(int index, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return "";
    if (index < 0 || index >= kGpsPinCount) {
        snprintf(out, cap, "not set");
        return out;
    }
    const GpsPin& p = kGpsPins[index];
    if (p.i2c)
        snprintf(out, cap, "%s %u \xC2\xB7 GPIO%u (%s I2C)", p.connector, (unsigned)p.pin, (unsigned)p.gpio,
                 p.connector);
    else if (p.net != nullptr && p.net[0] != '\0')
        snprintf(out, cap, "%s %u \xC2\xB7 GPIO%u (%s)", p.connector, (unsigned)p.pin, (unsigned)p.gpio, p.net);
    else
        snprintf(out, cap, "%s %u \xC2\xB7 GPIO%u", p.connector, (unsigned)p.pin, (unsigned)p.gpio);
    return out;
}

// ------------------------------------------------------------------------------------------ position source
enum class Source : uint8_t { Off = 0, Uart = 1, Usb = 2 };   // the GPS transport's Source row
enum class Origin : uint8_t { None = 0, Picked = 1, Gps = 2 };

struct Position {
    bool    set    = false;
    int32_t lat_e6 = 0;
    int32_t lon_e6 = 0;
};

struct Effective {
    Position pos;
    Origin   origin           = Origin::None;
    bool     waiting_for_gps  = false;
    uint32_t fix_age_s        = 0;   // GPS only: whole seconds since the fresh fix landed
};

// Filip's rule, exactly: GPS chosen + a fresh fix = GPS; otherwise the picked record if one is set; otherwise no
// position. `waiting_for_gps` is the third state's wording ("waiting for GPS"), not a guessed place.
Effective choosePosition(bool gps_choice, Source transport, const Position& picked, const Fix& fix,
                         uint32_t now_ms);

// "46.051 N" / "14.506 E": three decimals, the ticket's Settings form.
void formatCoordinate3(char* out, size_t cap, int32_t e6, bool is_lat);

// The Settings value: "46.051 N 14.506 E · GPS 3 s", "… · picked", "waiting for GPS", or "Not set".
const char* positionValueText(char* out, size_t cap, const Effective& eff, uint32_t now_ms);

// The GPS section's Status row: "Off", "UART pins not set", "No data", "No fix, 5 sats in view",
// "3D fix, 9 sats, HDOP 1.1". `have_data` means any checksum-valid sentence has ever arrived.
const char* statusText(char* out, size_t cap, Source transport, bool pins_set, bool have_data, const Fix& fix,
                       uint32_t now_ms);

// S552-Q: the short, truthful form of statusText for the Map's Position source pop-up:
// "off", "pins not set", "no data", "no fix", "3D fix, 9 sats" (same wording, no new states).
const char* statusShortText(char* out, size_t cap, Source transport, bool pins_set, bool have_data, const Fix& fix,
                            uint32_t now_ms);

// S550-C v148: the status bar's number next to the GPS satellite: "<used>/<in view>" (Fix::sats, GGA field 7,
// and Fix::sats_view, the GSV sum). No data yet (have_data == false) -> empty string, so the bar shows the icon
// only. `*lit` is true only for a FRESH fix (<= kFixMaxAgeMs): the caller colours both the icon and the number
// from it. A stale fix still formats its numbers but is not lit. `out` is always NUL-terminated; returns `out`,
// or "" for a null/zero buffer.
const char* headerSatsText(const Fix& fix, bool have_data, uint32_t now_ms, char* out, size_t cap, bool* lit);

// ----------------------------------------------------------------------------------------------- auto baud
// Auto tries 9600, 38400, 115200, 4800, 57600 and keeps the first that gives 2 checksum-valid sentences within
// 2 s. After 10 s of silence a locked port re-detects. Manual baud bypasses this entirely.
constexpr uint8_t  kAutoBaudCount       = 5;
constexpr uint32_t kAutoBaudCandidates[kAutoBaudCount] = {9600, 38400, 115200, 4800, 57600};
constexpr uint32_t kAutoBaudWindowMs    = 2000;
constexpr uint32_t kAutoBaudSilenceMs   = 10000;

enum class AutoBaudResult : uint8_t { None = 0, Retune = 1 };

struct AutoBaud {
    bool     enabled       = false;
    bool     locked        = false;
    uint8_t  index         = 0;
    uint8_t  good          = 0;
    uint32_t window_start  = 0;
    uint32_t last_good_ms  = 0;
    uint32_t baud          = kAutoBaudCandidates[0];
};

void autoBaudBegin(AutoBaud& a, uint32_t now_ms);
inline uint32_t autoBaudCandidate(const AutoBaud& a) { return kAutoBaudCandidates[a.index % kAutoBaudCount]; }

// One complete line's checksum result. Retune means the caller must set autoBaudCandidate() on the wire.
AutoBaudResult autoBaudSentence(AutoBaud& a, bool checksum_ok, uint32_t now_ms);

// Called when no line arrives (the silence re-detect) and to advance the 2 s window.
AutoBaudResult autoBaudTick(AutoBaud& a, uint32_t now_ms);

// -------------------------------------------------------------------------------------------------- clock
// From a valid RMC (status A, date + time) when the clock is unset or off by more than 2 s, at most once per 60 s.
constexpr uint32_t kClockGapS        = 2;
constexpr uint32_t kClockMinPeriodS  = 60;

struct ClockPlan {
    bool     set   = false;
    uint32_t epoch = 0;
};

ClockPlan clockPlan(const Fix& fix, bool clock_plausible, uint32_t clock_now, uint32_t now_mono_s,
                    bool last_set_valid, uint32_t last_set_mono_s);

}  // namespace gps
}  // namespace om
