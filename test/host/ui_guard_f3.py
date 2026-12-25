#!/usr/bin/env python3
"""S556 round F3 (interface): source guards for the UI wiring fixes.

The pure rules (UTF-8 mention insertion, unread badge text, the Keys & shortcuts group lookup) are pinned by
test_s556_f3.cpp. The defects in C-B2..C-B9, C-I1 and D-B3/D-B4/D-B9 live in main.cpp's dispatch and state
blocks, which no pure unit test can see, so this script checks every invariant against the same source the
panel compiles. Modelled on the other source guards in run.sh (fatfs-init, row_id_guard.py).
"""
import re
import sys

SRC = open("../../main/main.cpp", encoding="utf-8").read()
KEYS_HELP = open("../../core/keys_help.h", encoding="utf-8").read()
CHAT_PAGE = open("../../main/chat_page.cpp", encoding="utf-8").read()
NODES_PAGE = open("../../main/nodes_page.cpp", encoding="utf-8").read()
SETTINGS_PAGE = open("../../main/settings_page.cpp", encoding="utf-8").read()

fails = []


def block(start_marker, end_marker, include_start=True):
    i = SRC.find(start_marker)
    if i < 0:
        fails.append("marker not found: " + start_marker)
        return ""
    j = SRC.find(end_marker, i + len(start_marker))
    if j < 0:
        fails.append("end marker not found: " + end_marker)
        return SRC[i if include_start else i + len(start_marker) :]
    return SRC[i if include_start else i + len(start_marker) : j]


def require_all(where, text, names):
    for name in names:
        if name not in text:
            fails.append(f"{where} omits {name}")


# ---- C-B1 / C-B2: UTF-8 keyboard input and the mention pop-up gate -------------------------------------
field_allows = block("auto fieldAllows = [](ChatField f, char c) -> bool {", "};")
if re.search(r"\bu\s*>\s*0x7E\b", field_allows):
    fails.append("C-B1: fieldAllows() refuses every byte > 0x7E -> UTF-8 letters dropped in Settings fields")

mention_block = block("} else if (chat_mention) {", "} else if (k == tm::Key::Esc) {")
if "args_keyboard.utf8" not in mention_block:
    fails.append("C-B1: mention-mode char handler reads only ascii, not args_keyboard.utf8")
if mention_block.count("chat_mention_pick && chat_mention_count > 0") < 2:
    fails.append("C-B2: mention Up/Down and Enter are not gated on chat_mention_pick (hidden list can be picked)")

region_edit = block("} else if (g_region_edit_open) {", "} else if (g_region_pick_open) {")
if "args_keyboard.utf8" not in region_edit:
    fails.append("C-B1: Chat-list New region field reads only ascii, not args_keyboard.utf8")

rptr_region = block("} else if (g_rptr_region_name_edit) {", "} else if (g_rptr_set_edit) {")
if "args_keyboard.utf8" not in rptr_region:
    fails.append("C-B1: RPTR Add-region name field reads only ascii, not args_keyboard.utf8")

rptr_edit = block("} else if (g_rptr_set_edit) {",
                  "} else if (k == tm::Key::Esc) {\n                                // S529 round K: Esc cancels")
if "args_keyboard.utf8" not in rptr_edit:
    fails.append("C-B1: RPTR shared text editor reads only ascii, not args_keyboard.utf8")

chat_field = block("} else if (settings_frame.subPage() && g_chat_field != ChatField::None) {",
                   "} else if (settings_frame.subPage() && g_sound_sub) {")
if "args_keyboard.utf8" not in chat_field:
    fails.append("C-B1: Settings text sub-page reads only ascii, not args_keyboard.utf8")
if "mentionTypeUtf8" not in mention_block:
    fails.append("C-B1: mention mode does not insert the whole UTF-8 sequence (mentionTypeUtf8)")
if "fieldAllowsText" not in chat_field or "insertTyped" not in chat_field:
    fails.append("C-B1: Settings text sub-page does not validate/insert the whole UTF-8 sequence")
if "fieldAllowsText" not in region_edit or "insertTyped" not in region_edit:
    fails.append("C-B1: Chat-list New region field does not validate/insert the whole UTF-8 sequence")
if "insertTyped" not in rptr_region:
    fails.append("C-B1: RPTR Add-region name field does not insert the whole UTF-8 sequence")
if "rptrAllowsKey" not in rptr_edit or "insertTyped" not in rptr_edit:
    fails.append("C-B1: RPTR shared editor does not apply its per-row rule/whole-sequence insert")

if "v.mention_active && v.mention_pick" not in CHAT_PAGE:
    fails.append("C-B2: chat_page.cpp shows the mention hint bar while the suggestion pop-up is closed")

# ---- C-B3: Settings sub-page / picker flags do not outlive the page ------------------------------------
clear_def = block("auto clearSettingsSubState = [&]() {", "};")
require_all("C-B3: clearSettingsSubState", clear_def,
            ["g_sound_sub", "g_radio_sub", "g_radio_freq_edit", "g_radio_pick_kind", "g_nodes_list",
             "g_chat_sub", "g_chat_field"])
open_settings = block("auto openSettings = [&](tm::Page from) {", "if (!cards[0].running) {")
if "clearSettingsSubState()" not in open_settings:
    fails.append("C-B3: openSettings does not call clearSettingsSubState()")

transition = block("if (page_now == tm::Page::Chat && core.router().current() != tm::Page::Chat) {",
                   "if (leave_confirm_open && core.router().current() != tm::Page::Launcher)")
if "clearSettingsSubState" not in transition:
    fails.append("C-B3: page-switch cleanup never clears the Settings sub-page/picker state")

# ---- C-B4 / C-B5 / C-B7: Nodes sheets are modal, wired and one level per own-key press ----------------
idle = block("auto idleBlockersNow = [&]() {", "return b;")
require_all("C-B5: idleBlockersNow popup list", idle, ["node_menu_open", "node_trace_shown", "node_ping_open"])
# S556 F7-5: the RPTR Ping sheet is a sheet too, so auto-off must pause while it is open (like Nodes/Map).
if "g_rptr_ping_open" not in idle:
    fails.append("F7-5: idleBlockersNow popup list omits g_rptr_ping_open (RPTR Ping sheet can auto-off)")

qblock = block("tm::keyshelp::HelpKeyOwners own;", "keysHelpShortcutAllowed(own)")
require_all("C-B5: '?' HelpKeyOwners", qblock, ["node_menu_open", "node_trace_shown", "node_ping_open"])

ontop = block("g_om_lite.onTop = +[](tm::Core& core, tm::Page page) -> bool {", "if (page == tm::Page::Chat)")
require_all("C-B7: onTop Nodes branch", ontop,
            ["node_ping_open", "node_trace_shown", "node_menu_open", "pingCancel()"])
if ontop.find("node_ping_open") > ontop.find("tm::ListTop top;") or \
   ontop.find("node_trace_shown") > ontop.find("tm::ListTop top;") or \
   ontop.find("node_menu_open") > ontop.find("tm::ListTop top;"):
    fails.append("C-B7: onTop closes the Nodes sheets only after falling into the list bar/row reset")

nodes_branch = block("} else if (page_now == tm::Page::Nodes) {", "if (!handled) {")
if "node_trace_shown && k == tm::Key::Esc" in nodes_branch:
    fails.append("C-B4: the Nodes trace sheet only intercepts Esc; other keys act on the list behind it")
if "else if (node_trace_shown) {" not in nodes_branch:
    fails.append("C-B4: the Nodes trace sheet has no modal branch")

nodes_cleanup = block("if (page_now == tm::Page::Nodes && core.router().current() != tm::Page::Nodes) {",
                      "if (page_now != tm::Page::Rptr && core.router().current() == tm::Page::Rptr) {")
require_all("C-B5: Nodes page-away cleanup", nodes_cleanup,
            ["pingCancel()", "node_ping_open", "node_trace_shown", "node_menu_open"])

symbol_branch = block("} else if (tm::is_symbol(k)) {", "core.handleKey(k);   // the core's route")
if "node_menu_open" in symbol_branch:
    fails.append("C-B7: the bottom symbol-key block clears node_menu_open before onTop can close it one level")

m = re.search(r"kNodesRows\[\]\s*=\s*\{(.*?)\};", KEYS_HELP, re.S)
if not m or "ping" not in m.group(1).lower():
    fails.append("C-B5: keys_help.h kNodesRows has no Ping sheet row")

if "drawHintBar(s, tm::Page::Nodes, hints_trace" not in NODES_PAGE or \
   "if (v.trace != nullptr)" not in NODES_PAGE:
    fails.append("C-B4: nodes_page.cpp does not give the trace sheet its own modal hint bar")
if NODES_PAGE.find("} else if (v.trace != nullptr)") > NODES_PAGE.find("drawNodeMenu(s, c, v.menu_focus"):
    # the trace branch must pre-empt the node menu in the draw chain
    pass
if NODES_PAGE.find("if (v.trace != nullptr)") > NODES_PAGE.find("} else if (v.menu_open &&"):
    fails.append("C-B4: nodes_page.cpp draws the node menu before the trace sheet")

# ---- C-B6: confirm sheets own every key and never outlive their page ----------------------------------
settings_entry = block("const bool own_settings_key = tm::is_settings_key(k);", "bool row_key = false;")
if "!settings_frame.confirmOpen()" not in settings_entry:
    fails.append("C-B6: Settings lets another page key leave while a confirm sheet is open")

rptr_symbol = block("} else if (page_now == tm::Page::Rptr) {", "} else {\n                        handled = true;")
if "if (settings_frame.confirmOpen()) {" not in rptr_symbol:
    fails.append("C-B6: RPTR lets a page key leave while a confirm sheet is open")

not_handled = block("if (!handled) {", "core.handleKey(k);   // the core's route")
if "leave_confirm_open" not in not_handled or \
   not_handled.find("leave_confirm_open") > not_handled.find("tm::is_settings_key(k)"):
    fails.append("C-B6: a page key reaches the router before the Launcher leave-confirm sheet sees it")

if "settings_frame.cancelConfirm()" not in transition:
    fails.append("C-B6: page-switch cleanup never cancels a leftover confirm sheet")

# ---- C-B8 / C-B9 / C-B10 / C-B11: Chat list numbers and DM card titles ---------------------------------
chat_list = block("if (!chat_open) {", "cv.unread_total = total;")
if "dsums" not in chat_list or not re.search(r"total\s*\+=\s*\(int\)dsums", chat_list):
    fails.append("C-B8: Chat list unread_total does not add the DM unread counts")

if "1-31 chars" in SETTINGS_PAGE or "v.sub_max" not in SETTINGS_PAGE:
    fails.append("C-B9: settings_page.cpp still prints the hard-coded '1-31 chars' instead of v.sub_max")

if "dm_titles[om::ui::kChatRows][20]" in SRC or \
   "dm_titles[om::ui::kChatRows][om::mc::kNameBytes]" not in SRC:
    fails.append("C-B10: DM card title buffer is not the full contact-name width (kNameBytes)")

if "unread > 9 ? 9" in SRC or "dsums[i].unread > 9 ? 9" in SRC:
    fails.append("C-B11: unread badge still caps every count at 9")
if "unreadBadgeText" not in SRC:
    fails.append("C-B11: unread badge does not use the 1..99 / 99+ badge text rule")

# ---- D-B4 / D-B3 / D-B9: screen-off work and the map's last position -----------------------------------
if not re.search(r"if \(!powering_off && !g_screen_power\.off && chat_open &&\s*core\.router\(\)\.current\(\) == tm::Page::Chat\) \{", SRC):
    fails.append("D-B4: an open chat still marks messages read while the screen is off")
if "if (!powering_off && !g_screen_power.off) om::mc::flushSeenPoints(false);" not in SRC:
    fails.append("D-B4: seen points are still flushed while the screen is off")

if "!drain_more && !g_screen_power.off && (dirty || repaint_mode == om::ui::RepaintMode::Full)" not in SRC:
    fails.append("D-B3: the loop still composes a page while the screen is off")
if "if (!g_screen_power.off && om::maplink::takeLanded()" not in SRC:
    fails.append("D-B3: landed map tiles still request a repaint while the screen is off")
follow_block = block("// S556 D-B3: FOLLOW does not recentre", "dirty = true;")
if "mapFollowSync()" not in follow_block or "!g_screen_power.off" not in follow_block:
    fails.append("D-B3: map FOLLOW still re-centres while the screen is off")
live_dirty = block("const tm::Page live_pg = core.router().current();", "dirty = true;")
if "g_screen_power.off" not in live_dirty:
    fails.append("D-B3: the 2 s poll still marks live pages dirty while the screen is off")
wait_block = block("TickType_t wait = g_screen_power.heldDown()", "(om::mc::outboxDraining()")
if "om::maplink::busy()" in wait_block and "g_screen_power.off" not in wait_block:
    fails.append("D-B3: the loop still polls maplink::busy() every 30 ms while the screen is off")

save_view = block("auto saveMapLastView = [&](bool leaving) {", "const uint32_t now_ms")
if "kStartLast" in save_view or "startPositionFromStored" in save_view:
    fails.append("D-B9: saveMapLastView still refuses to save unless Start position is already Last position")

# ---- C-I1: '?' opens the manual at the current page's group -------------------------------------------
open_help = block("auto openKeysHelp = [&](tm::Page from, bool shortcut) {", "dirty              = true;")
if "keysHelpGroupForPage(from)" not in open_help:
    fails.append("C-I1: openKeysHelp does not land on the current page's group")
if "keysHelpGroupForPage" not in KEYS_HELP:
    fails.append("C-I1: core/keys_help.h has no page -> group mapping")

if fails:
    for f in fails:
        print("FAIL", f)
    print(f"ui_guard_f3: {len(fails)} invariant(s) failed")
    sys.exit(1)
print("ui_guard_f3: all invariants passed")
