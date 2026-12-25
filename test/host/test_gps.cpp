// SPDX-License-Identifier: MIT
// S535 round V: host tests for the GPS RULES (core/gps.h). Real exit code: 0 = every check passed.
//
// Every expected checksum is COMPUTED here from the sentence body (the helper `nmea`), never typed by hand: a
// hand-copied checksum would make a parser bug and a test fixture agree with each other. The fixtures are real
// NMEA-0183 shapes (GGA/RMC/GSA/GSV) plus the three failure shapes that arrive on a wire: a cold start with
// empty fields (never 0,0), a bad checksum, and a truncated line (no newline).
//
// Build/run: bash test/host/run.sh (g++ -std=c++17 -Wall -Wextra -Werror).
#include <stdio.h>
#include <string.h>

#include <string>

#include "gps.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
            return;                                                       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                                  \
    do {                                                                                     \
        ++g_checks;                                                                          \
        const long g_ = static_cast<long>(got);                                              \
        const long w_ = static_cast<long>(want);                                             \
        if (g_ != w_) {                                                                      \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, #got,   \
                   #want, g_, w_);                                                           \
            ++g_failures;                                                                    \
            return;                                                                          \
        }                                                                                    \
    } while (0)

#define CHECK_STR(got, want)                                                                 \
    do {                                                                                     \
        ++g_checks;                                                                          \
        const char* g_ = (got);                                                              \
        const char* w_ = (want);                                                             \
        if (g_ == nullptr || w_ == nullptr || strcmp(g_, w_) != 0) {                         \
            printf("FAIL %s:%d  %s == %s (got \"%s\", want \"%s\")\n", __FILE__, __LINE__,   \
                   #got, #want, g_ != nullptr ? g_ : "(null)", w_ != nullptr ? w_ : "(null)");\
            ++g_failures;                                                                    \
            return;                                                                          \
        }                                                                                    \
    } while (0)

// A real sentence, with the checksum COMPUTED from the body.
std::string nmea(const char* body) {
    const uint8_t cs = om::gps::nmeaChecksum(body, strlen(body));
    char          out[160];
    snprintf(out, sizeof(out), "$%s*%02X", body, (unsigned)cs);
    return std::string(out);
}

void test_assembler() {
    om::gps::LineAssembler a;
    char                    line[om::gps::kLineMax];
    const std::string       one = nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");

    // Junk, then a '$': the junk is dropped at the '$', never parsed.
    CHECK_EQ(om::gps::assemblerFeed(a, 'x', line, sizeof(line)), 0);
    CHECK_EQ(om::gps::assemblerFeed(a, 'y', line, sizeof(line)), 0);
    for (char c : one) CHECK_EQ(om::gps::assemblerFeed(a, (uint8_t)c, line, sizeof(line)) == 1, false);
    // (the loop above checks "not yet"; the last byte is not newline)
    CHECK_EQ(om::gps::assemblerFeed(a, '\r', line, sizeof(line)), 0);
    CHECK_EQ(om::gps::assemblerFeed(a, '\n', line, sizeof(line)), 1);
    CHECK_STR(line, one.c_str());

    // A truncated line: bytes without a newline are not a line.
    CHECK_EQ(om::gps::assemblerFeed(a, '$', line, sizeof(line)), 0);
    CHECK_EQ(om::gps::assemblerFeed(a, 'G', line, sizeof(line)), 0);
    CHECK_EQ(om::gps::assemblerFeed(a, 'P', line, sizeof(line)), 0);

    // Overflow: a 200-byte line is dropped at its newline, with the guard made visible.
    CHECK_EQ(om::gps::assemblerFeed(a, '$', line, sizeof(line)), 0);
    for (int i = 0; i < 200; ++i) CHECK_EQ(om::gps::assemblerFeed(a, 'A', line, sizeof(line)), 0);
    CHECK_EQ(om::gps::assemblerFeed(a, '\n', line, sizeof(line)), -1);
    CHECK_EQ(a.dropped, 1u);
}

void test_checksum() {
    const std::string good = nmea("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W");
    CHECK_EQ(om::gps::nmeaChecksumOk(good.c_str()), true);
    std::string bad = good;
    bad[10] = bad[10] == '9' ? '8' : '9';
    CHECK_EQ(om::gps::nmeaChecksumOk(bad.c_str()), false);
    CHECK_EQ(om::gps::nmeaChecksumOk("$GPRMC,123519,A*"), false);   // no hex digits

    om::gps::NmeaFields f{};
    CHECK_EQ(om::gps::parseNmea(good.c_str(), &f), true);
    CHECK_STR(f.talker, "GP");
    CHECK_STR(f.type, "RMC");
    CHECK_EQ(f.count >= 10, true);
}

void test_coordinates() {
    using om::gps::Field;
    auto field = [](const char* s) { return Field{s, (uint8_t)strlen(s)}; };

    int32_t e6 = 0;
    CHECK_EQ(om::gps::parseCoordinate(field("4807.038"), 'N', true, &e6), true);
    CHECK_EQ(e6, 48117300);
    CHECK_EQ(om::gps::parseCoordinate(field("01131.000"), 'E', false, &e6), true);
    CHECK_EQ(e6, 11516667);   // 11 + 31/60 = 11.516666...
    CHECK_EQ(om::gps::parseCoordinate(field("4807.038"), 'S', true, &e6), true);
    CHECK_EQ(e6, -48117300);
    CHECK_EQ(om::gps::parseCoordinate(field("01131.000"), 'W', false, &e6), true);
    CHECK_EQ(e6, -11516667);

    // Empty fields are NO DATA, never 0,0. ARMED: a parser that returns true on an empty field would set
    // My position to Null Island (0,0), which the map would draw.
    CHECK_EQ(om::gps::parseCoordinate(field(""), 'N', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("0000.0000"), 'N', true, &e6), true);
    CHECK_EQ(e6, 0);
    // Wrong hemisphere / no hemisphere / out of range.
    CHECK_EQ(om::gps::parseCoordinate(field("4807.038"), 'E', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("4807.038"), '\0', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("9100.000"), 'N', true, &e6), false);
    // A corrupted field must not reach llround(NaN): only digits and one '.' are accepted.
    CHECK_EQ(om::gps::parseCoordinate(field("48nan"), 'N', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("48+07.0"), 'N', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("4807.0.0"), 'N', true, &e6), false);
    CHECK_EQ(om::gps::parseCoordinate(field("18100.000"), 'E', false, &e6), false);
}

void test_gps_pins() {
    // The owner's new wiring: RX = EXP pin 19 (GPIO54, the GPS's TX wire), TX = EXP pin 20 (GPIO49, GPS RX).
    CHECK_EQ(om::gps::kGpsDefaultRxGpio, 54);
    CHECK_EQ(om::gps::kGpsDefaultTxGpio, 49);

    // Strapping/console/USB-PHY pins must never be offered.
    static const uint8_t kNever[] = {34, 36, 37, 38, 26, 27};
    for (uint8_t g : kNever) CHECK_EQ(om::gps::gpsGpioAllowed(g), false);

    // 7 CATT entries + 6 EXP entries (E8-E13), exactly the offered UART pins.
    CHECK_EQ(om::gps::kGpsPinCount, 13);

    // All 7 CATT and 6 EXP GPIOs are offered.
    static const uint8_t kAllowed[] = {12, 13, 15, 4, 5, 2, 3, 54, 49, 53, 52, 51, 50};
    for (uint8_t g : kAllowed) CHECK_EQ(om::gps::gpsGpioAllowed(g), true);

    // Every table entry is offered, unique, and on CATT or EXP; only CATT 3/4 are I2C.
    bool seen[55] = {};
    int  catt = 0, exp = 0;
    for (int i = 0; i < om::gps::kGpsPinCount; ++i) {
        const om::gps::GpsPin& p = om::gps::kGpsPins[i];
        CHECK_EQ(om::gps::gpsGpioAllowed(p.gpio), true);
        CHECK_EQ(seen[p.gpio], false);
        seen[p.gpio] = true;
        if (strcmp(p.connector, "CATT") == 0) {
            ++catt;
            CHECK_EQ(p.pin == 6, false);
            CHECK_EQ(p.i2c, p.pin == 3 || p.pin == 4);
        } else {
            CHECK_STR(p.connector, "EXP");
            ++exp;
            CHECK_EQ(p.i2c, false);
        }
    }
    CHECK_EQ(catt, 7);
    CHECK_EQ(exp, 6);
    // Every allowed GPIO is in the table and no other GPIO is.
    CHECK_EQ(seen[34], false);
    for (int g = 0; g < 55; ++g) CHECK_EQ(seen[g], om::gps::gpsGpioAllowed(g));

    // The six EXP facts (pin / GPIO / net).
    static const struct {
        uint8_t     pin, gpio;
        const char* net;
    } kExp[] = {
        {19, 54, "E8"}, {20, 49, "E9"},  {21, 53, "E10"},
        {23, 52, "E11"}, {25, 51, "E12"}, {27, 50, "E13"},
    };
    for (int i = 0; i < 6; ++i) {
        const om::gps::GpsPin& p = om::gps::kGpsPins[7 + i];
        CHECK_STR(p.connector, "EXP");
        CHECK_EQ(p.pin, kExp[i].pin);
        CHECK_EQ(p.gpio, kExp[i].gpio);
        CHECK_STR(p.net, kExp[i].net);
    }

    // Labels exactly as the picker shows them.
    char label[40];
    CHECK_STR(om::gps::gpsPinLabel(2, label, sizeof(label)), "CATT 5 \xC2\xB7 GPIO15");
    CHECK_STR(om::gps::gpsPinLabel(0, label, sizeof(label)), "CATT 3 \xC2\xB7 GPIO12 (CATT I2C)");
    CHECK_STR(om::gps::gpsPinLabel(7, label, sizeof(label)), "EXP 19 \xC2\xB7 GPIO54 (E8)");
}

void test_pcas06_answer() {
    // S550 review: $PCAS06,0 is answered by the firmware line whose text starts with "SW=". Every other
    // checksum-valid TXT (antenna status, the power-up banner) is unsolicited and must NOT prove the TX wire.
    // Checksums are computed by nmea(), never typed by hand.
    const std::string sw = nmea("GPTXT,01,01,02,SW=URANUS5,V5.3.0.0");
    const std::string antenna = nmea("GPTXT,01,01,01,ANTENNA OPEN");
    const std::string gn = nmea("GNTXT,01,01,02,SW=URANUS5,V5.3.0.0");
    const std::string gga = nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");

    om::gps::NmeaFields f{};
    CHECK_EQ(om::gps::parseNmea(sw.c_str(), &f), true);
    CHECK_EQ(om::gps::isPcas06Answer(f), true);
    CHECK_EQ(om::gps::isPcas06Answer(sw.c_str()), true);

    CHECK_EQ(om::gps::parseNmea(antenna.c_str(), &f), true);
    // ARMED: a helper that accepts any TXT returns true here; the antenna line is NOT the PCAS06 answer.
    CHECK_EQ(om::gps::isPcas06Answer(f), false);
    CHECK_EQ(om::gps::isPcas06Answer(antenna.c_str()), false);

    CHECK_EQ(om::gps::parseNmea(gn.c_str(), &f), true);
    CHECK_EQ(om::gps::isPcas06Answer(f), true);
    CHECK_EQ(om::gps::isPcas06Answer(gn.c_str()), true);

    CHECK_EQ(om::gps::parseNmea(gga.c_str(), &f), true);
    CHECK_EQ(om::gps::isPcas06Answer(f), false);
    CHECK_EQ(om::gps::isPcas06Answer(gga.c_str()), false);

    // A corrupted checksum on the real answer is refused.
    std::string bad = sw;
    const size_t star = bad.rfind('*');
    bad[star + 1] = bad[star + 1] == '0' ? '1' : '0';
    CHECK_EQ(om::gps::nmeaChecksumOk(bad.c_str()), false);
    CHECK_EQ(om::gps::parseNmea(bad.c_str(), &f), false);
    CHECK_EQ(om::gps::isPcas06Answer(bad.c_str()), false);
}

void test_talkers() {
    using om::gps::Field;
    // The ticket's seven talkers: GP GN GL GA BD GB QZ.
    static const char* const kTalkers[] = {"GP", "GN", "GL", "GA", "BD", "GB", "QZ"};
    for (const char* t : kTalkers) {
        char body[96];
        snprintf(body, sizeof(body), "%sGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,", t);
        const std::string s = nmea(body);
        om::gps::Fix       fix;
        CHECK_EQ(om::gps::applyNmea(fix, s.c_str(), 1000), true);
        CHECK_EQ(fix.pos_valid, true);
    }
    // A talker outside the list is refused, not guessed at.
    const std::string none = nmea("XXGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    om::gps::Fix       fix;
    CHECK_EQ(om::gps::applyNmea(fix, none.c_str(), 1000), false);
    (void)Field{};
}

void test_fix_sentences() {
    om::gps::Fix fix;
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,").c_str(),
                                1000),
             true);
    CHECK_EQ(fix.pos_valid, true);
    CHECK_EQ(fix.quality, 1);
    CHECK_EQ(fix.sats, 8);
    CHECK_EQ(fix.hdop_valid, true);
    CHECK_EQ(fix.hdop_x10, 9);
    CHECK_EQ(fix.updated_ms, 1000u);

    // GSA says 3D, GSV says 9 in view. S535 v145: in view is its OWN count; the GGA's 8 USED stays 8.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGSA,A,3,01,02,03,04,05,06,07,08,,,,,1.8,1.1,1.2").c_str(), 1100),
             true);
    CHECK_EQ(fix.fix_type, 3);
    CHECK_EQ(fix.hdop_x10, 11);
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGSV,3,1,09,01,40,083,46,02,17,308,41,03,09,267,32,04,05,120,30")
                                         .c_str(),
                                1200),
             true);
    CHECK_EQ(fix.sats, 8);        // used, from the GGA (v144 overwrote it with 9)
    CHECK_EQ(fix.sats_view, 9);   // in view, from the GSV

    // RMC with a real date and time. 1994-03-23 12:35:19 UTC.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W")
                                         .c_str(),
                                1300),
             true);
    CHECK_EQ(fix.rmc_status_a, true);
    CHECK_EQ(fix.utc_valid, true);
    CHECK_EQ(fix.utc_epoch, 764426119u);

    char text[64];
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Uart, true, true, fix, 1400),
              "3D fix, 8 used / 9 in view, HDOP 1.1");
}

void test_cold_start() {
    om::gps::Fix fix;
    // A real cold-start GGA: empty time, position and altitude, quality 0, no satellites.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGGA,,,,,,0,00,99.9,,,,,,").c_str(), 500), true);
    CHECK_EQ(fix.pos_valid, false);   // ARMED: an empty GGA must not become (0,0)
    CHECK_EQ(fix.lat_e6, 0);
    CHECK_EQ(fix.lon_e6, 0);
    CHECK_EQ(fix.quality, 0);
    CHECK_EQ(fix.sats, 0);

    // RMC status V: no position, and the clock rule must not use it even when the date parses.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPRMC,123519,V,,,,,,,230394,,,N").c_str(), 600), true);
    CHECK_EQ(fix.rmc_status_a, false);
    CHECK_EQ(fix.pos_valid, false);
    const om::gps::ClockPlan p = om::gps::clockPlan(fix, false, 0, 0, false, 0);
    CHECK_EQ(p.set, false);

    // A bad checksum is refused whole.
    std::string bad = nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    bad[12]          = bad[12] == '9' ? '8' : '9';
    om::gps::Fix f2;
    CHECK_EQ(om::gps::applyNmea(f2, bad.c_str(), 700), false);
    CHECK_EQ(f2.pos_valid, false);

    // A truncated line never reaches applyNmea through the assembler.
    om::gps::LineAssembler a;
    char                    line[om::gps::kLineMax];
    const std::string       full = nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    for (size_t i = 0; i + 1 < full.size(); ++i) CHECK_EQ(om::gps::assemblerFeed(a, (uint8_t)full[i], line,
                                                                                sizeof(line)),
                                                          0);
}

void test_freshness_and_source() {
    om::gps::Fix fix;
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,").c_str(),
                                10000),
             true);
    CHECK_EQ(om::gps::fixFresh(fix, 10000), true);
    CHECK_EQ(om::gps::fixFresh(fix, 20000), true);    // exactly 10 s is still fresh
    CHECK_EQ(om::gps::fixFresh(fix, 20001), false);   // one ms past it is not
    CHECK_EQ(om::gps::fixAgeS(fix, 13000), 3u);

    om::gps::Position picked{true, 46051230, 14505670};
    om::gps::Effective e = om::gps::choosePosition(true, om::gps::Source::Uart, picked, fix, 12000);
    CHECK_EQ((int)e.origin, (int)om::gps::Origin::Gps);
    CHECK_EQ(e.pos.lat_e6, 48117300);
    CHECK_EQ(e.fix_age_s, 2u);

    // No fresh fix: falls back to the PICKED record, and says so.
    e = om::gps::choosePosition(true, om::gps::Source::Uart, picked, fix, 25000);
    CHECK_EQ((int)e.origin, (int)om::gps::Origin::Picked);
    CHECK_EQ(e.pos.lat_e6, 46051230);
    CHECK_EQ(e.pos.lon_e6, 14505670);

    // Neither: no position, "waiting for GPS" (never a guessed place).
    om::gps::Position none;
    e = om::gps::choosePosition(true, om::gps::Source::Uart, none, fix, 25000);
    CHECK_EQ(e.pos.set, false);
    CHECK_EQ((int)e.origin, (int)om::gps::Origin::None);
    CHECK_EQ(e.waiting_for_gps, true);

    // Source Picked: the picked record only, even with a perfect fix.
    e = om::gps::choosePosition(false, om::gps::Source::Uart, picked, fix, 10001);
    CHECK_EQ((int)e.origin, (int)om::gps::Origin::Picked);
    CHECK_EQ(e.pos.lat_e6, 46051230);

    // GPS chosen but the transport is Off: no data -> picked fallback.
    e = om::gps::choosePosition(true, om::gps::Source::Off, picked, fix, 10001);
    CHECK_EQ((int)e.origin, (int)om::gps::Origin::Picked);

    // A stale fix with no picked record is no position.
    e = om::gps::choosePosition(true, om::gps::Source::Usb, none, fix, 99999);
    CHECK_EQ(e.pos.set, false);

    char text[64];
    e = om::gps::choosePosition(true, om::gps::Source::Uart, picked, fix, 12000);
    CHECK_STR(om::gps::positionValueText(text, sizeof(text), e, 12000), "48.117 N 11.517 E \xC2\xB7 GPS 2 s");
    e = om::gps::choosePosition(true, om::gps::Source::Uart, picked, fix, 25000);
    CHECK_STR(om::gps::positionValueText(text, sizeof(text), e, 25000), "46.051 N 14.506 E \xC2\xB7 picked");
    e = om::gps::choosePosition(true, om::gps::Source::Uart, none, fix, 25000);
    CHECK_STR(om::gps::positionValueText(text, sizeof(text), e, 25000), "waiting for GPS");
}

void test_status_text() {
    char               text[64];
    om::gps::Fix       fix;
    const uint32_t     now = 5000;
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Off, false, false, fix, now), "Off");
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Uart, false, false, fix, now),
              "UART pins not set");
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Uart, true, false, fix, now), "No data");
    // S535 v145: nothing heard yet = the number 0, never a bare "No fix".
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Uart, true, true, fix, now),
              "No fix, 0 sats in view");
    // The owner's GP-02 order every second: GSV per system, then a no-fix GGA with "00" used.
    om::gps::applyNmea(fix, nmea("GPGSV,1,1,03,01,40,083,,02,17,308,,03,09,267,").c_str(), now);
    om::gps::applyNmea(fix, nmea("BDGSV,1,1,02,06,40,083,,09,17,308,").c_str(), now);
    om::gps::applyNmea(fix, nmea("GNGGA,,,,,,0,00,99.9,,,,,,").c_str(), now);
    // ARMED (v144 shared one counter): the GGA's 00 wiped the in-view count -> "No fix".
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Uart, true, true, fix, now),
              "No fix, 5 sats in view");
    // A new GPGSV cycle replaces only the GP count (3 -> 4); BeiDou's 2 stays: 6.
    om::gps::applyNmea(fix, nmea("GPGSV,1,1,04,01,40,083,,02,17,308,,03,09,267,,04,05,120,").c_str(), now);
    CHECK_EQ(fix.sats_view, 6);
    CHECK_EQ(fix.sats, 0);
    om::gps::applyNmea(fix, nmea("GPGGA,123519,4807.038,N,01131.000,E,1,09,0.9,545.4,M,46.9,M,,").c_str(), now);
    om::gps::applyNmea(fix, nmea("GPGSA,A,3,01,02,03,04,05,06,07,08,09,10,11,12,1.8,1.1,1.2").c_str(), now);
    CHECK_STR(om::gps::statusText(text, sizeof(text), om::gps::Source::Usb, true, true, fix, now),
              "3D fix, 9 used / 6 in view, HDOP 1.1");
}

void test_header_sats_text() {
    using om::gps::Fix;
    char          text[8];
    bool          lit = true;
    Fix           fix;

    // No data yet: no number (icon only) and never lit.
    CHECK_STR(om::gps::headerSatsText(fix, false, 5000, text, sizeof(text), &lit), "");
    CHECK_EQ(lit, false);

    // In view but no fix: "0/11", dim.
    fix.sats      = 0;
    fix.sats_view = 11;
    CHECK_STR(om::gps::headerSatsText(fix, true, 5000, text, sizeof(text), &lit), "0/11");
    CHECK_EQ(lit, false);

    // Fresh 3D fix 7/11: "7/11", lit.
    fix.sats      = 7;
    fix.sats_view = 11;
    fix.fix_type  = 3;
    fix.pos_valid = true;
    fix.updated_ms = 4000;
    CHECK_STR(om::gps::headerSatsText(fix, true, 5000, text, sizeof(text), &lit), "7/11");
    CHECK_EQ(lit, true);
    // Exactly kFixMaxAgeMs is still fresh; one ms past it is stale (same numbers, not lit).
    CHECK_STR(om::gps::headerSatsText(fix, true, 4000 + om::gps::kFixMaxAgeMs, text, sizeof(text), &lit), "7/11");
    CHECK_EQ(lit, true);
    CHECK_STR(om::gps::headerSatsText(fix, true, 4001 + om::gps::kFixMaxAgeMs, text, sizeof(text), &lit), "7/11");
    CHECK_EQ(lit, false);

    // 99/99 fits the 8-byte buffer whole (no truncation).
    fix.sats      = 99;
    fix.sats_view = 99;
    CHECK_STR(om::gps::headerSatsText(fix, true, 5000, text, sizeof(text), &lit), "99/99");
    CHECK_EQ(lit, true);

    // A null/zero buffer is safe and still reports the lit state.
    CHECK_STR(om::gps::headerSatsText(fix, true, 5000, nullptr, 0, &lit), "");
    CHECK_EQ(lit, true);
}

void test_auto_baud() {
    using om::gps::AutoBaudResult;
    om::gps::AutoBaud a;
    om::gps::autoBaudBegin(a, 0);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 9600u);
    CHECK_EQ((int)om::gps::autoBaudSentence(a, true, 100), (int)AutoBaudResult::None);
    CHECK_EQ((int)om::gps::autoBaudSentence(a, true, 900), (int)AutoBaudResult::None);
    CHECK_EQ(a.locked, true);
    CHECK_EQ(a.baud, 9600u);

    // No candidate gives two sentences in 2 s: the order is exactly the ticket's.
    om::gps::autoBaudBegin(a, 0);
    CHECK_EQ((int)om::gps::autoBaudSentence(a, true, 100), (int)AutoBaudResult::None);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 2000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 38400u);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 4000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 115200u);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 6000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 4800u);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 8000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 57600u);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 10000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 9600u);   // wraps

    // Locked at 38400, then 10 s of silence re-detects from the first candidate.
    om::gps::autoBaudBegin(a, 0);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 2000), (int)AutoBaudResult::Retune);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 38400u);
    CHECK_EQ((int)om::gps::autoBaudSentence(a, true, 2100), (int)AutoBaudResult::None);
    CHECK_EQ((int)om::gps::autoBaudSentence(a, true, 2200), (int)AutoBaudResult::None);
    CHECK_EQ(a.locked, true);
    CHECK_EQ((int)om::gps::autoBaudTick(a, 12199), (int)AutoBaudResult::None);   // 9.999 s silence
    CHECK_EQ((int)om::gps::autoBaudTick(a, 12200), (int)AutoBaudResult::Retune); // 10 s
    CHECK_EQ(a.locked, false);
    CHECK_EQ(om::gps::autoBaudCandidate(a), 9600u);
}

void test_clock_rule() {
    using om::gps::ClockPlan;
    om::gps::Fix fix;
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,131126,003.1,W")
                                         .c_str(),
                                0),
             true);
    const uint32_t gps = fix.utc_epoch;
    CHECK_EQ(gps, 1794573319u);   // 2026-11-13 12:35:19 UTC: plausible, so the clock rule can use it

    // Unset clock: set it.
    ClockPlan p = om::gps::clockPlan(fix, false, 0, 100, false, 0);
    CHECK_EQ(p.set, true);
    CHECK_EQ(p.epoch, gps);

    // Exactly 2 s off: no move. 3 s: move.
    p = om::gps::clockPlan(fix, true, gps - 2, 200, false, 0);
    CHECK_EQ(p.set, false);
    p = om::gps::clockPlan(fix, true, gps + 2, 200, false, 0);
    CHECK_EQ(p.set, false);
    p = om::gps::clockPlan(fix, true, gps - 3, 200, false, 0);
    CHECK_EQ(p.set, true);
    p = om::gps::clockPlan(fix, true, gps + 3, 200, false, 0);
    CHECK_EQ(p.set, true);

    // At most once per 60 s: 59 s after the last set is refused, 60 s is allowed.
    p = om::gps::clockPlan(fix, true, gps - 100, 159, true, 100);
    CHECK_EQ(p.set, false);
    p = om::gps::clockPlan(fix, true, gps - 100, 160, true, 100);
    CHECK_EQ(p.set, true);

    // RMC status V never sets the clock, even with a valid-looking date.
    om::gps::Fix v;
    CHECK_EQ(om::gps::applyNmea(v, nmea("GPRMC,123519,V,4807.038,N,01131.000,E,022.4,084.4,131126,003.1,W")
                                       .c_str(),
                                0),
             true);
    CHECK_EQ(om::gps::clockPlan(v, false, 0, 100, false, 0).set, false);

    // A bad date (31 February) is not a time.
    om::gps::Fix bad;
    CHECK_EQ(om::gps::applyNmea(bad, nmea("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,310226,003.1,W")
                                        .c_str(),
                                0),
             true);
    CHECK_EQ(bad.utc_valid, false);
    CHECK_EQ(om::gps::clockPlan(bad, false, 0, 100, false, 0).set, false);
}

// S556 D-B8: "Last fix age" keeps the last REAL fix after a no-fix sentence clears pos_valid. Before, a single
// GGA quality 0 / RMC V under a bridge turned the row to "never" although a fix existed a second ago.
void test_last_fix_text() {
    char         text[32];
    om::gps::Fix fix;
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), false, fix, 1000), "No data");
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 1000), "never");

    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,").c_str(),
                                1000),
             true);
    CHECK_EQ(fix.pos_valid, true);
    CHECK_EQ(fix.ever_fixed, true);
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 4000), "3 s");

    // A no-fix GGA clears pos_valid but not the last real fix time.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPGGA,,,,,,0,00,99.9,,,,,,").c_str(), 5000), true);
    CHECK_EQ(fix.pos_valid, false);
    CHECK_EQ(fix.ever_fixed, true);
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 7000), "6 s ago");   // NOT "never"

    // A real RMC refreshes it; RMC status V clears pos_valid again and the age still tracks the last REAL fix.
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W").c_str(),
                                8000),
             true);
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 9000), "1 s");
    CHECK_EQ(om::gps::applyNmea(fix, nmea("GPRMC,123519,V,,,,,,,230394,,,N").c_str(), 9000), true);
    CHECK_EQ(fix.pos_valid, false);
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 12000), "4 s ago");

    // Only a source reset forgets it: Fix{} is what resetSnapshot() assigns on a transport change.
    fix = om::gps::Fix{};
    CHECK_STR(om::gps::lastFixText(text, sizeof(text), true, fix, 12000), "never");
}

}  // namespace

int main() {
    test_assembler();
    test_checksum();
    test_coordinates();
    test_gps_pins();
    test_pcas06_answer();
    test_talkers();
    test_fix_sentences();
    test_cold_start();
    test_freshness_and_source();
    test_status_text();
    test_header_sats_text();
    test_auto_baud();
    test_clock_rule();
    test_last_fix_text();   // S556 D-B8

    if (g_failures != 0) {
        printf("test_gps: %d checks, %d FAILURES\n", g_checks, g_failures);
        return 1;
    }
    printf("test_gps: %d checks, 0 failures (armed: empty GGA stays NO POSITION; got pos_valid=0, want 0)\n",
           g_checks);
    return 0;
}
