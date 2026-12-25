// SPDX-License-Identifier: MIT
// S552 K8: the Keys & shortcuts manual, as data, plus the one decision for the '?' shortcut. Every line here
// was checked against the page handlers in main.cpp; a wrong line is a bug in the manual.
#pragma once

#include <stddef.h>

#include "pages.h"

namespace tm {
namespace keyshelp {

struct KeyHelpRow {
    const char* label;
    const char* keys;
};

struct KeyHelpGroup {
    const char*          header;
    const KeyHelpRow*    rows;
    int                  count;
};

inline constexpr KeyHelpRow kPageRows[] = {
    {"Launcher", "X"},
    {"Nodes", "triangle"},
    {"Chat", "square"},
    {"Map", "circle"},
    {"RPTR", "cloud"},
    {"Settings", "diamond"},
    {"Own page key", "one level back; at top, first row"},
};

inline constexpr KeyHelpRow kGlobalRows[] = {
    {"Volume up / down", "Vol +/-"},
    {"Screen brightness", "Ctrl+Vol +/-"},
    {"Open / confirm", "Enter"},
    {"Back / cancel", "Esc"},
    {"Emoji picker (text fields)", "Super"},
    {"Keys & shortcuts (no field or sheet)", "?"},
};

inline constexpr KeyHelpRow kNodesRows[] = {
    {"Move in the list", "Up / Down"},
    {"Change view", "Left / Right"},
    {"Open the search bar", "s"},
    {"Search: emoji", "Super"},
    {"Search: move to the list", "Down"},
    {"Search: clear or leave", "Esc"},
    {"Search: move cursor", "Left / Right / Home / End"},
    {"Open the node menu", "Enter"},
    {"Favourite the focused node", "f"},
    {"Advert sheet (Local / Flood)", "a"},
    {"Ping sheet: scroll / back", "Up / Down / Esc"},
    {"Ping sheet: enter password", "p"},
    {"Close menu, trace or page", "Esc"},
};

inline constexpr KeyHelpRow kChatListRows[] = {
    {"Move in a column", "Up / Down"},
    {"Switch column", "Left / Right"},
    {"Open the focused card", "Enter"},
    {"Open channel 1 to 8", "1-8"},
    {"Region picker (channel card)", "R"},
    {"Delete a DM conversation", "Backspace"},
    {"Back", "Esc"},
};

inline constexpr KeyHelpRow kOpenChatRows[] = {
    {"Select the newest message", "Up"},
    {"Move the selection", "Up / Down"},
    {"Open the message menu", "Enter"},
    {"Reply to the selected message", "r"},
    {"Copy the selected text", "c"},
    {"Leave the selection", "Esc"},
    {"Type in the composer", "letters"},
    {"Send", "Enter"},
    {"Emoji picker", "Super"},
    {"Start a mention", "@"},
    {"Mention: choose / pick", "Up / Down / Enter"},
    {"Mention: close / leave", "Esc / Right"},
    {"Move the cursor", "Left / Right / Home / End"},
    {"Delete one character", "Backspace"},
    {"Message menu: move / choose", "Up / Down / Enter"},
    {"Menu or Info sheet: close", "Esc"},
};

inline constexpr KeyHelpRow kMapRows[] = {
    {"Pan", "arrows (Shift x4, Ctrl /8)"},
    {"Zoom", "+/- (Ctrl half step)"},
    {"Open or close the HEARD panel", "d"},
    {"Focus map or list", "Tab"},
    {"Switch HEARD / NODES (list)", "Left / Right"},
    {"Pick a row", "Up / Down"},
    {"Open the row menu", "Enter"},
    {"Traces", "t"},
    {"All packets", "a"},
    {"Node names", "l"},
    {"Centre on My position / follow", "c"},
    {"Position source (GPS / pick)", "p"},
    {"Pick mode: move", "arrows"},
    {"Pick mode: zoom / save / cancel", "+/- / Enter / Esc"},
    {"Menu: move / choose / back", "Up / Down / Enter / Esc"},
    {"Clear selection / close panel", "Esc"},
    {"Back to Launcher (panel closed)", "Esc"},
    {"Hop list, Details: back", "Esc"},
    {"Ping sheet: scroll / back", "Up / Down / Esc"},
    {"Ping sheet: enter password", "p"},
};

inline constexpr KeyHelpRow kRptrRows[] = {
    {"List: move", "Up / Down"},
    {"List: log in", "Enter"},
    {"List: scan for repeaters", "s"},
    {"List: show saved login", "r"},
    {"Ping sheet: scroll / back", "Up / Down / Esc"},
    {"Ping sheet: enter password", "p"},
    {"Login: send / back", "Enter / Esc"},
    {"Login: move cursor", "Left / Right / Home / End"},
    {"Status: move between rows", "Up / Down"},
    {"Status: change / read row", "Enter / r"},
    {"Status: status and read all", "a"},
    {"Status: TX power step", "Left / Right / + / -"},
    {"Region picker: choose / back", "Up / Down / Enter / Esc"},
    {"Region menu: choose / back", "Up / Down / Enter / Esc"},
    {"Parent picker: choose / back", "Up / Down / Enter / Esc"},
    {"Add region: next / delete / cancel", "Enter / Backspace / Esc"},
    {"Confirm sheet: cancel / send", "Left / Right / Enter / Esc"},
    {"Log out / back", "Esc"},
};

inline constexpr KeyHelpRow kSettingsRows[] = {
    {"Switch tab", "Left / Right"},
    {"Move between rows", "Up / Down"},
    {"Open or change", "Enter"},
    {"Back", "Esc"},
    {"Sub-page: back to the Settings root", "diamond"},
    {"Root: top of the current tab", "diamond"},
    {"List sub-page: choose", "Up / Down"},
    {"List sub-page: open / back", "Enter / Esc"},
    {"Text page: write / emoji / apply", "type / Super / Enter"},
    {"Text page: back", "Esc"},
    {"Text page: cursor / delete", "Left / Right / Home / End / Backspace"},
    {"Volume row", "+ / -"},
    {"Brightness and TX power rows", "Left / Right / + / -"},
    {"Picker: move / pick / back", "Up / Down / Enter / Esc"},
    {"Confirm sheet: cancel / apply", "Left / Right / Enter / Esc"},
    {"Keys & shortcuts page: scroll / back", "Up / Down / Esc"},
};

inline constexpr KeyHelpRow kEmojiRows[] = {
    {"Open the picker (fields that take emoji)", "Super"},
    {"Move in the grid", "arrows"},
    {"Change category", "Tab"},
    {"Insert the emoji", "Enter"},
    {"Close the picker", "Super or Esc"},
};

inline constexpr KeyHelpGroup kGroups[] = {
    {"PAGE KEYS", kPageRows, (int)(sizeof(kPageRows) / sizeof(kPageRows[0]))},
    {"GLOBAL", kGlobalRows, (int)(sizeof(kGlobalRows) / sizeof(kGlobalRows[0]))},
    {"NODES", kNodesRows, (int)(sizeof(kNodesRows) / sizeof(kNodesRows[0]))},
    {"CHAT LIST", kChatListRows, (int)(sizeof(kChatListRows) / sizeof(kChatListRows[0]))},
    {"OPEN CHAT", kOpenChatRows, (int)(sizeof(kOpenChatRows) / sizeof(kOpenChatRows[0]))},
    {"MAP", kMapRows, (int)(sizeof(kMapRows) / sizeof(kMapRows[0]))},
    {"RPTR", kRptrRows, (int)(sizeof(kRptrRows) / sizeof(kRptrRows[0]))},
    {"SETTINGS", kSettingsRows, (int)(sizeof(kSettingsRows) / sizeof(kSettingsRows[0]))},
    {"EMOJI", kEmojiRows, (int)(sizeof(kEmojiRows) / sizeof(kEmojiRows[0]))},
};

inline constexpr int kGroupCount = (int)(sizeof(kGroups) / sizeof(kGroups[0]));

// S556 C-I1: which group the '?' shortcut lands on, by the page it was pressed from. The manual's first
// group is PAGE KEYS (0), then GLOBAL, NODES, CHAT LIST, OPEN CHAT, MAP, RPTR, SETTINGS, EMOJI. Chat opens
// on CHAT LIST because an open chat is a composer and keeps '?' for typing; the Launcher (no group of its
// own) opens on PAGE KEYS.
constexpr int keysHelpGroupForPage(Page page) {
    switch (page) {
        case Page::Nodes:    return 2;   // NODES
        case Page::Chat:     return 3;   // CHAT LIST
        case Page::Map:      return 5;   // MAP
        case Page::Rptr:     return 6;   // RPTR
        case Page::Settings: return 7;   // SETTINGS
        case Page::Launcher:
        default:             return 0;   // PAGE KEYS
    }
}

// '?' opens the manual only when nothing that owns typed keys or a modal owns the current keys. A text field
// (chat composer, Nodes search, Settings/RPTR editors, mention picker) must keep typing '?'; a sheet, confirm
// or picker keeps its own keys.
struct HelpKeyOwners {
    bool text_field     = false;
    bool composer       = false;
    bool search         = false;
    bool mention_picker = false;
    bool sheet          = false;
    bool confirm        = false;
    bool picker         = false;
    bool pick_mode      = false;
};

constexpr bool keysHelpShortcutAllowed(const HelpKeyOwners& o) {
    return !(o.text_field || o.composer || o.search || o.mention_picker || o.sheet || o.confirm || o.picker ||
             o.pick_mode);
}

}  // namespace keyshelp
}  // namespace tm
