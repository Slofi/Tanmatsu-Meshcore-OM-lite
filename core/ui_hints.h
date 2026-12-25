// SPDX-License-Identifier: MIT
// S552 K3: the hint bars whose text changed, in one place so the panel and the host tests read the SAME rules.
// A HintSpec is the pure shape of a chip: key text, label, and the optional ON state. The device converts it
// into chrome.h's HintItem in one helper.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace om {
namespace ui {

struct HintSpec {
    const char* key      = "";
    const char* label    = "";
    bool        on       = false;
};

// Settings chooses its bar from the live frame state: an open picker wins, a list sub-page gets list keys, a
// text sub-page keeps typing keys, and a focused stepper row (Volume, Screen brightness, TX power) names its
// own Left/Right change. `info_list` is an informational list (Keys & shortcuts) whose rows have no Enter action.
enum class SettingsHintKind : uint8_t {
    Root = 0,
    VolumeRow,
    StepperRow,
    ListSubPage,
    InfoListSubPage,
    TextSubPage,
    Picker,
};

inline SettingsHintKind settingsHintKind(bool emoji_picker_open, bool radio_picker_open, bool sub_page,
                                         bool list_subpage, bool info_list, bool volume_row, bool stepper_row) {
    if (emoji_picker_open) return SettingsHintKind::TextSubPage;   // drawSettings draws the emoji bar itself
    if (radio_picker_open) return SettingsHintKind::Picker;
    if (sub_page) {
        if (!list_subpage) return SettingsHintKind::TextSubPage;
        return info_list ? SettingsHintKind::InfoListSubPage : SettingsHintKind::ListSubPage;
    }
    if (volume_row) return SettingsHintKind::VolumeRow;
    if (stepper_row) return SettingsHintKind::StepperRow;
    return SettingsHintKind::Root;
}

inline constexpr HintSpec kSettingsRootHints[] = {
    {"Enter", "open/change"}, {"esc", "back"}, {"l/r", "tab"}, {"up/dn", "row"}, {"diamond", "top of tab"}};
inline constexpr int kSettingsRootHintCount = (int)(sizeof(kSettingsRootHints) / sizeof(kSettingsRootHints[0]));

inline constexpr HintSpec kSettingsVolumeHints[] = {
    {"+/-", "volume"}, {"Enter", "change"}, {"esc", "back"}};
inline constexpr int kSettingsVolumeHintCount =
    (int)(sizeof(kSettingsVolumeHints) / sizeof(kSettingsVolumeHints[0]));

inline constexpr HintSpec kSettingsStepperHints[] = {
    {"l/r", "change"}, {"+/-", "change"}, {"Enter", "change"}, {"esc", "back"}};
inline constexpr int kSettingsStepperHintCount =
    (int)(sizeof(kSettingsStepperHints) / sizeof(kSettingsStepperHints[0]));

inline constexpr HintSpec kSettingsListHints[] = {
    {"up/dn", "choose"}, {"Enter", "open/change"}, {"esc", "back"}};
inline constexpr int kSettingsListHintCount =
    (int)(sizeof(kSettingsListHints) / sizeof(kSettingsListHints[0]));

inline constexpr HintSpec kSettingsInfoListHints[] = {{"up/dn", "row"}, {"esc", "back"}};
inline constexpr int kSettingsInfoListHintCount =
    (int)(sizeof(kSettingsInfoListHints) / sizeof(kSettingsInfoListHints[0]));

inline constexpr HintSpec kSettingsTextHints[] = {
    {"type", "write"}, {"Enter", "apply"}, {"esc", "back"}};
inline constexpr int kSettingsTextHintCount =
    (int)(sizeof(kSettingsTextHints) / sizeof(kSettingsTextHints[0]));

inline constexpr HintSpec kSettingsTextEmojiHints[] = {
    {"type", "write"}, {"Super", "emoji"}, {"Enter", "apply"}, {"esc", "back"}};
inline constexpr int kSettingsTextEmojiHintCount =
    (int)(sizeof(kSettingsTextEmojiHints) / sizeof(kSettingsTextEmojiHints[0]));

inline constexpr HintSpec kSettingsPickerHints[] = {
    {"up/dn", "move"}, {"Enter", "pick"}, {"esc", "back"}};
inline constexpr int kSettingsPickerHintCount =
    (int)(sizeof(kSettingsPickerHints) / sizeof(kSettingsPickerHints[0]));

// Map bars: LIST focus names Left/Right tab; the closed panel names 'p my pos'; a Hop list / Details / Ping
// sheet is modal (only Esc works; a long Ping sheet adds up/dn scroll).
inline constexpr HintSpec kMapListHints[] = {
    {"up/dn", "pick"}, {"Enter", "menu"}, {"l/r", "tab"}, {"tab", "map"},
    {"esc", "close"},  {"t", "traces"},    {"a", "all"},   {"l", "names"}};
inline constexpr int kMapListHintCount = (int)(sizeof(kMapListHints) / sizeof(kMapListHints[0]));

inline constexpr HintSpec kMapClosedHints[] = {
    {"dpad", "pan"}, {"+/-", "zoom"}, {"t", "traces"}, {"l", "names"},
    {"d", "heard"},  {"c", "centre"}, {"p", "position"}};
inline constexpr int kMapClosedHintCount = (int)(sizeof(kMapClosedHints) / sizeof(kMapClosedHints[0]));

// S552-Q / S553-A: the Map's 'p' Position source pop-up owns the bar while it is up: Up/Down move, Enter
// chooses the focused row, g is GPS at once, and p (pressed again) or Esc closes with no change. The four
// chips end at x = 383 of the 774 px limit (measured on sans_hint11: 97 + 102 + 75 + 91 from x = 18).
inline constexpr HintSpec kMapPosSourceHints[] = {
    {"up/dn", "select"}, {"Enter", "choose"}, {"g", "GPS"}, {"p/esc", "close"}};
inline constexpr int kMapPosSourceHintCount =
    (int)(sizeof(kMapPosSourceHints) / sizeof(kMapPosSourceHints[0]));

inline constexpr HintSpec kMapMenuHints[] = {
    {"up/dn", "move"}, {"Enter", "choose"}, {"esc", "back"}};
inline constexpr int kMapMenuHintCount = (int)(sizeof(kMapMenuHints) / sizeof(kMapMenuHints[0]));

inline constexpr HintSpec kMapSheetHints[] = {{"esc", "back"}};
inline constexpr int kMapSheetHintCount = (int)(sizeof(kMapSheetHints) / sizeof(kMapSheetHints[0]));

// S556: a Ping sheet that does not fit in kRxSheetMaxRows scrolls with Up/Down; the other sheets keep the
// one-chip "esc back" bar above.
inline constexpr HintSpec kMapSheetScrollHints[] = {{"up/dn", "scroll"}, {"esc", "back"}};
inline constexpr int kMapSheetScrollHintCount =
    (int)(sizeof(kMapSheetScrollHints) / sizeof(kMapSheetScrollHints[0]));

// S556 F5: the Ping sheet's Password action ('p' is om::rptr::kPingPasswordKey; the sheet handlers use only
// Up/Down/Esc otherwise). The password entry bar replaces the sheet bar while the field is open.
inline constexpr HintSpec kPingSheetHints[] = {{"p", "password"}, {"esc", "back"}};
inline constexpr int kPingSheetHintCount = (int)(sizeof(kPingSheetHints) / sizeof(kPingSheetHints[0]));

inline constexpr HintSpec kPingSheetScrollHints[] = {
    {"up/dn", "scroll"}, {"p", "password"}, {"esc", "back"}};
inline constexpr int kPingSheetScrollHintCount =
    (int)(sizeof(kPingSheetScrollHints) / sizeof(kPingSheetScrollHints[0]));

inline constexpr HintSpec kPingPasswordHints[] = {
    {"type", "password"}, {"Enter", "ping"}, {"esc", "back"}};
inline constexpr int kPingPasswordHintCount =
    (int)(sizeof(kPingPasswordHints) / sizeof(kPingPasswordHints[0]));

// Open chat: every message action starts with Up to raise the selection box.
inline constexpr HintSpec kChatOpenHints[] = {
    {"Enter", "send"}, {"esc", "back"}, {"type", "write"}, {"Super", "emoji"}, {"up", "select"}};
inline constexpr int kChatOpenHintCount = (int)(sizeof(kChatOpenHints) / sizeof(kChatOpenHints[0]));

// Launcher: the two added keys are named only when they do something: s stop while the focused card is
// running, a advert while OM Lite is running. The chip widths were measured on sans_hint11 against the
// Launcher's page-key cluster: these four end at x=341 of the 342 px limit, so nothing is dropped.
// Enter starts/opens the focused card and its wording lives on the card text for a stopped card.
inline int launcherHints(bool focused_running, bool advert_available, HintSpec* out, int cap) {
    if (out == nullptr || cap <= 0) return 0;
    int n = 0;
    auto add = [&](const char* key, const char* label) {
        if (n < cap) out[n++] = HintSpec{key, label, false};
    };
    add("l/r", "select");
    add("esc", "quit");
    if (focused_running) add("s", "stop");
    if (advert_available) add("a", "advert");
    return n;
}

}  // namespace ui
}  // namespace om
