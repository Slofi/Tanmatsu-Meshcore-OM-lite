// SPDX-License-Identifier: MIT
// Host tests for S552 K1..K8's pure rules: the Nodes empty-page advert wording (K1), the changed hint bars
// (K3), the radio-health marker and the Launcher's "last" RSSI label (K4/K5), the SD-history stop notice
// (K6), the Map view-log gate (K7), and the Keys & shortcuts manual + '?' ownership rule (K8).
#include <stdio.h>
#include <string.h>

#include "clock.h"
#include "diag_log.h"
#include "keys_help.h"
#include "nodes_empty.h"
#include "radio_health.h"
#include "sd_history_notice.h"
#include "ui_hints.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

#define CHECK_EQ(got, want)                                                          \
    do {                                                                             \
        ++g_checks;                                                                  \
        const long g_ = static_cast<long>(got);                                      \
        const long w_ = static_cast<long>(want);                                     \
        if (g_ != w_) {                                                              \
            printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__, \
                   #got, #want, g_, w_);                                             \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

#define CHECK_STR(got, want)                                                         \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (strcmp((got), (want)) != 0) {                                            \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                          \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

bool hasHint(const om::ui::HintSpec* hints, int n, const char* key, const char* label) {
    for (int i = 0; i < n; ++i)
        if (strcmp(hints[i].key, key) == 0 && strcmp(hints[i].label, label) == 0) return true;
    return false;
}

void testK1NodesEmptyWording() {
    printf("test  K1 Nodes empty wording follows the live advert interval\n");
    char b[64];
    om::ui::nodeEmptyAdvertLine(0, b, sizeof(b));
    CHECK_STR(b, "Automatic advert: Off");
    om::ui::nodeEmptyAdvertLine(3600, b, sizeof(b));
    CHECK_STR(b, "Automatic advert: 1 h");
    om::ui::nodeEmptyAdvertLine(10800, b, sizeof(b));
    CHECK_STR(b, "Automatic advert: 3 h");
    // The old false claim is gone; the hint names the advert sheet and both choices.
    const char* hint = om::ui::nodeEmptyAdvertHint();
    CHECK(strstr(hint, "\"a\"") != nullptr);
    CHECK(strstr(hint, "advert sheet") != nullptr);
    CHECK(strstr(hint, "Local / Flood") != nullptr);
    CHECK(strstr(hint, "3 hours") == nullptr);
}

void testK3Hints() {
    printf("test  K3 truthful hint bars\n");
    using namespace om::ui;
    CHECK(settingsHintKind(false, true, false, false, false, false, false) == SettingsHintKind::Picker);
    CHECK(settingsHintKind(false, false, true, false, false, false, false) == SettingsHintKind::TextSubPage);
    CHECK(settingsHintKind(false, false, true, true, false, false, false) == SettingsHintKind::ListSubPage);
    CHECK(settingsHintKind(false, false, true, true, true, false, false) == SettingsHintKind::InfoListSubPage);
    CHECK(settingsHintKind(false, false, false, false, false, true, false) == SettingsHintKind::VolumeRow);
    CHECK(settingsHintKind(false, false, false, false, false, false, true) == SettingsHintKind::StepperRow);
    CHECK(settingsHintKind(false, false, false, false, false, false, false) == SettingsHintKind::Root);

    CHECK_EQ(kSettingsListHintCount, 3);
    CHECK_STR(kSettingsListHints[0].label, "choose");
    // S555: the root hint bar tells the truth about the diamond (top of the current tab).
    CHECK_EQ(kSettingsRootHintCount, 5);
    CHECK(hasHint(kSettingsRootHints, kSettingsRootHintCount, "diamond", "top of tab"));
    CHECK_STR(kSettingsTextHints[1].key, "Enter");
    CHECK_STR(kSettingsTextHints[1].label, "apply");
    CHECK(hasHint(kSettingsStepperHints, kSettingsStepperHintCount, "l/r", "change"));
    CHECK(hasHint(kSettingsPickerHints, kSettingsPickerHintCount, "esc", "back"));
    CHECK(hasHint(kSettingsInfoListHints, kSettingsInfoListHintCount, "esc", "back"));
    CHECK(!hasHint(kSettingsInfoListHints, kSettingsInfoListHintCount, "Enter", "open/change"));

    CHECK_EQ(kMapListHintCount, 8);
    CHECK(hasHint(kMapListHints, kMapListHintCount, "l/r", "tab"));
    CHECK_EQ(kMapClosedHintCount, 7);
    CHECK(hasHint(kMapClosedHints, kMapClosedHintCount, "p", "position"));
    // S552-Q / S553-A: the Map Position source pop-up owns a truthful 4-chip bar. 'p' is no longer a
    // fast pick: it closes with Esc, while Up/Down + Enter chooses the focused row and g is GPS at once.
    CHECK_EQ(kMapPosSourceHintCount, 4);
    CHECK(hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "up/dn", "select"));
    CHECK(hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "Enter", "choose"));
    CHECK(hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "g", "GPS"));
    CHECK(hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "p/esc", "close"));
    CHECK(!hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "p", "pick"));
    CHECK(!hasHint(kMapPosSourceHints, kMapPosSourceHintCount, "esc", "back"));
    CHECK_EQ(kMapSheetHintCount, 1);
    CHECK_STR(kMapSheetHints[0].key, "esc");
    CHECK_STR(kMapSheetHints[0].label, "back");

    CHECK_EQ(kChatOpenHintCount, 5);
    CHECK(hasHint(kChatOpenHints, kChatOpenHintCount, "up", "select"));

    HintSpec h[4];
    int n = launcherHints(true, true, h, 4);
    CHECK_EQ(n, 4);
    CHECK(hasHint(h, n, "s", "stop"));
    CHECK(hasHint(h, n, "a", "advert"));
    n = launcherHints(false, true, h, 4);
    CHECK_EQ(n, 3);
    CHECK(!hasHint(h, n, "s", "stop"));
    CHECK(hasHint(h, n, "a", "advert"));
    n = launcherHints(true, false, h, 4);
    CHECK(!hasHint(h, n, "a", "advert"));
    CHECK(hasHint(h, n, "s", "stop"));
    n = launcherHints(false, false, h, 4);
    CHECK_EQ(n, 2);
}

void testK4K5RadioHealthAndHead() {
    printf("test  K4/K5 radio marker and 'last' RSSI label\n");
    using namespace om::ui;
    CHECK(radioHealth(true, "RX") == RadioHealth::Ok);
    CHECK_STR(radioHealthText(RadioHealth::Ok), "");
    CHECK(radioHealth(false, "RX") == RadioHealth::Off);
    CHECK(radioHealth(false, "off") == RadioHealth::Off);
    CHECK_STR(radioHealthText(RadioHealth::Off), "radio off");
    CHECK(radioHealth(false, "FAIL (C6)") == RadioHealth::Fail);
    CHECK(radioHealth(true, "FAIL (config)") == RadioHealth::Fail);   // a fault after begin() is still FAIL
    CHECK_STR(radioHealthText(RadioHealth::Fail), "radio FAIL");

    char b[96];
    radioHeadText(b, sizeof(b), 869618000u, "RX", 3, 0, -110);
    CHECK_STR(b, "radio 869.618 \xC2\xB7 RX \xC2\xB7 3/0");
    radioHeadText(b, sizeof(b), 869618000u, "RX", 3, 5, -110);
    CHECK_STR(b, "radio 869.618 \xC2\xB7 RX \xC2\xB7 3/5 \xC2\xB7 last -110 dBm");

    using om::clock::CurrentSource;
    CHECK_STR(om::clock::currentSourceLabel(CurrentSource::None), "none");
    CHECK_STR(om::clock::currentSourceLabel(CurrentSource::Rtc), "rtc");
    CHECK_STR(om::clock::currentSourceLabel(CurrentSource::Stored), "stored");
    CHECK_STR(om::clock::currentSourceLabel(CurrentSource::Gps), "GPS");
    CHECK_STR(om::clock::currentSourceLabel(CurrentSource::Mesh), "mesh");
    CHECK(om::clock::currentSourceIsFloor(CurrentSource::Stored));
    CHECK(!om::clock::currentSourceIsFloor(CurrentSource::Rtc));
    CHECK(!om::clock::currentSourceIsFloor(CurrentSource::Gps));
    CHECK(!om::clock::currentSourceIsFloor(CurrentSource::Mesh));
    CHECK(!om::clock::currentSourceIsFloor(CurrentSource::None));
}

void testK6SdHistoryNotice() {
    printf("test  K6 SD history stop notice fires once per transition\n");
    CHECK_STR(om::ui::kSdHistoryStoppedNotice,
              "SD history stopped: messages are kept in RAM only");
    CHECK(om::ui::sdHistoryStopNeedsNotice(true));
    CHECK(!om::ui::sdHistoryStopNeedsNotice(false));
}

void testK7MapLogGate() {
    printf("test  K7 Map view log only while a USB host is attached\n");
    CHECK(!om::ui::mapViewLogAllowed(false));
    CHECK(om::ui::mapViewLogAllowed(true));
}

bool hasKeyHelp(const char* group, const char* label, const char* keys) {
    for (int g = 0; g < tm::keyshelp::kGroupCount; ++g) {
        const tm::keyshelp::KeyHelpGroup& grp = tm::keyshelp::kGroups[g];
        if (strcmp(grp.header, group) != 0) continue;
        for (int i = 0; i < grp.count; ++i)
            if (strcmp(grp.rows[i].label, label) == 0 && strcmp(grp.rows[i].keys, keys) == 0) return true;
    }
    return false;
}

void testK8KeysHelp() {
    printf("test  K8 Keys & shortcuts manual + '?' ownership\n");
    using namespace tm::keyshelp;
    CHECK_EQ(kGroupCount, 9);
    for (int g = 0; g < kGroupCount; ++g) {
        CHECK(kGroups[g].header != nullptr && kGroups[g].header[0] != '\0');
        CHECK(kGroups[g].count > 0);
        CHECK(kGroups[g].rows != nullptr);
        for (int i = 0; i < kGroups[g].count; ++i) {
            CHECK(kGroups[g].rows[i].label != nullptr && kGroups[g].rows[i].label[0] != '\0');
            CHECK(kGroups[g].rows[i].keys != nullptr && kGroups[g].rows[i].keys[0] != '\0');
            // No em dash in any manual line (plain English text only).
            CHECK(strstr(kGroups[g].rows[i].label, "\xE2\x80\x94") == nullptr);
            CHECK(strstr(kGroups[g].rows[i].keys, "\xE2\x80\x94") == nullptr);
        }
    }
    CHECK(hasKeyHelp("GLOBAL", "Volume up / down", "Vol +/-"));
    CHECK(hasKeyHelp("GLOBAL", "Screen brightness", "Ctrl+Vol +/-"));
    CHECK(hasKeyHelp("GLOBAL", "Keys & shortcuts (no field or sheet)", "?"));
    CHECK(hasKeyHelp("CHAT LIST", "Open channel 1 to 8", "1-8"));
    CHECK(hasKeyHelp("CHAT LIST", "Region picker (channel card)", "R"));
    CHECK(hasKeyHelp("OPEN CHAT", "Select the newest message", "Up"));
    CHECK(hasKeyHelp("MAP", "Hop list, Details: back", "Esc"));
    CHECK(hasKeyHelp("MAP", "Ping sheet: scroll / back", "Up / Down / Esc"));
    CHECK(hasKeyHelp("MAP", "Position source (GPS / pick)", "p"));
    CHECK(hasKeyHelp("SETTINGS", "Brightness and TX power rows", "Left / Right / + / -"));
    // S555: the manual tells the truth about the own page key and the diamond in Settings.
    CHECK(hasKeyHelp("PAGE KEYS", "Own page key", "one level back; at top, first row"));
    CHECK(hasKeyHelp("SETTINGS", "Sub-page: back to the Settings root", "diamond"));
    CHECK(hasKeyHelp("SETTINGS", "Root: top of the current tab", "diamond"));
    CHECK(hasKeyHelp("EMOJI", "Open the picker (fields that take emoji)", "Super"));

    HelpKeyOwners none;
    CHECK(keysHelpShortcutAllowed(none));
    HelpKeyOwners o = none; o.text_field = true;     CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.composer = true;                     CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.search = true;                       CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.mention_picker = true;               CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.sheet = true;                        CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.confirm = true;                      CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.picker = true;                       CHECK(!keysHelpShortcutAllowed(o));
    o = none; o.pick_mode = true;                    CHECK(!keysHelpShortcutAllowed(o));
}

}  // namespace

int main() {
    testK1NodesEmptyWording();
    testK3Hints();
    testK4K5RadioHealthAndHead();
    testK6SdHistoryNotice();
    testK7MapLogGate();
    testK8KeysHelp();
    if (g_failures == 0) {
        printf("test_s552k: %d checks, 0 failures\n", g_checks);
        return 0;
    }
    printf("test_s552k: %d checks, %d FAILURES\n", g_checks, g_failures);
    return 1;
}
