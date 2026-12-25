#!/bin/sh
# Host tests for the Tanmatsu app core. Real exit code: non-zero on any failure.
# Needs the system C++ compiler, libmbedtls-dev (the MeshCore channel crypto uses mbedTLS's PSA API, the
# same library the ESP-IDF provides on the device) and a C compiler for the vendored Ed25519 sources.
# Same spirit as the L2's firmware/test/host/run.sh (system g++, -Wall -Wextra -Werror).
set -eu
cd "$(dirname "$0")"

# S535 (Claude): the ESP-IDF FatFs uses dynamic buffers: f_open() allocates a FIL buffer ONLY when fp->buf is NULL,
# and f_close() frees it. A stack `FIL f;` carries a garbage buf, which crashed v141 at boot (heap_caps_free assert).
# Every FIL / FF_DIR object must be declared zero-initialised (`FIL f = {};`). This guard is the only test that can
# see it: FatFs does not exist on the host.
if bad=$(grep -rnE '\b(FIL|FF_DIR)[[:space:]]+[A-Za-z_][A-Za-z0-9_]*[[:space:]]*;' ../../main ../../core); then
    echo "FAIL fatfs-init guard: uninitialised FIL/FF_DIR (write = {}):"
    echo "$bad"
    exit 1
fi
echo "fatfs-init guard: ok"
# S535 (Claude): Settings row ids unique across sections (see the script's header).
# S555: the OM Lite tab's kNodesRow* ids share the root dispatcher too; chat channels are a range.
python3 row_id_guard.py ../../main/main.cpp ../../core/sound_events.h ../../core/map_packs.h ../../core/mc_channels.h
# S556 round F3: interface wiring invariants (UTF-8 fields, mention pop-up gate, Settings sub-page/picker
# cleanup, Nodes sheets modal/wired, confirm sheets, Chat numbers, screen-off work).
python3 ui_guard_f3.py

CXX="${CXX:-g++}"
CC="${CC:-gcc}"
CORE="$(mktemp /tmp/tm-core.XXXXXX)"
MC="$(mktemp /tmp/tm-mc.XXXXXX)"
CLK="$(mktemp /tmp/tm-clock.XXXXXX)"
STORE="$(mktemp /tmp/tm-store.XXXXXX)"
HIST="$(mktemp /tmp/tm-history.XXXXXX)"
LAYOUT="$(mktemp /tmp/tm-layout.XXXXXX)"
MAP="$(mktemp /tmp/tm-map.XXXXXX)"
MAPPACKS="$(mktemp /tmp/tm-map-packs.XXXXXX)"
MAPZOOM="$(mktemp /tmp/tm-map-zoom.XXXXXX)"
TXQ="$(mktemp /tmp/tm-txq.XXXXXX)"
STATUSBAR="$(mktemp /tmp/tm-status-bar.XXXXXX)"
CARDS="$(mktemp /tmp/tm-cards.XXXXXX)"
META="$(mktemp /tmp/tm-chat-meta.XXXXXX)"
SELECT="$(mktemp /tmp/tm-chat-select.XXXXXX)"
CHATSIZE="$(mktemp /tmp/tm-chat-size.XXXXXX)"
MENTIONS="$(mktemp /tmp/tm-chat-mentions.XXXXXX)"
MENTIONSASAN="$(mktemp /tmp/tm-chat-mentions-asan.XXXXXX)"
MENU="$(mktemp /tmp/tm-menu.XXXXXX)"
DM="$(mktemp /tmp/tm-dm.XXXXXX)"
ADV="$(mktemp /tmp/tm-advert.XXXXXX)"
MCASAN="$(mktemp /tmp/tm-mc-asan.XXXXXX)"
DMASAN="$(mktemp /tmp/tm-dm-asan.XXXXXX)"
DMSEND="$(mktemp /tmp/tm-dm-send.XXXXXX)"
DMSENDASAN="$(mktemp /tmp/tm-dm-send-asan.XXXXXX)"
CONTACT="$(mktemp /tmp/tm-contact-blob.XXXXXX)"
SCOPE="$(mktemp /tmp/tm-channel-scope.XXXXXX)"
GUARD="$(mktemp /tmp/tm-dm-guard.XXXXXX)"
SET="$(mktemp /tmp/tm-settings.XXXXXX)"
RADIO="$(mktemp /tmp/tm-radio.XXXXXX)"
CHANADMIN="$(mktemp /tmp/tm-channel-admin.XXXXXX)"
NODESMAP="$(mktemp /tmp/tm-nodes-map.XXXXXX)"
NODESSEARCH="$(mktemp /tmp/tm-nodes-search.XXXXXX)"
NODEMENU="$(mktemp /tmp/tm-node-menu.XXXXXX)"
SOUND="$(mktemp /tmp/tm-sound-events.XXXXXX)"
SOUNDGAIN="$(mktemp /tmp/tm-sound-gain.XXXXXX)"
VOLUME="$(mktemp /tmp/tm-volume-popup.XXXXXX)"
BRIGHT="$(mktemp /tmp/tm-brightness.XXXXXX)"
RPTR="$(mktemp /tmp/tm-rptr.XXXXXX)"
RPTRASAN="$(mktemp /tmp/tm-rptr-asan.XXXXXX)"
NODEOPS="$(mktemp /tmp/tm-node-ops.XXXXXX)"
NODEOPSASAN="$(mktemp /tmp/tm-node-ops-asan.XXXXXX)"
PING="$(mktemp /tmp/tm-ping.XXXXXX)"
PINGASAN="$(mktemp /tmp/tm-ping-asan.XXXXXX)"
F2="$(mktemp /tmp/tm-f2.XXXXXX)"
F2ASAN="$(mktemp /tmp/tm-f2-asan.XXXXXX)"
EMOJI="$(mktemp /tmp/tm-emoji.XXXXXX)"
EMOJIPICK="$(mktemp /tmp/tm-emoji-pick.XXXXXX)"
NODESFRESH="$(mktemp /tmp/tm-nodes-fresh.XXXXXX)"
NODESFRESHASAN="$(mktemp /tmp/tm-nodes-fresh-asan.XXXXXX)"
NODETABLE="$(mktemp /tmp/tm-node-table.XXXXXX)"
NODESTORE="$(mktemp /tmp/tm-node-store.XXXXXX)"
NODESTOREASAN="$(mktemp /tmp/tm-node-store-asan.XXXXXX)"
NODEVIEW="$(mktemp /tmp/tm-node-view.XXXXXX)"
NODESMAPN="$(mktemp /tmp/tm-nodes-map-nodes.XXXXXX)"
MSGPOPUP="$(mktemp /tmp/tm-msg-popup.XXXXXX)"
MSGLED="$(mktemp /tmp/tm-message-led.XXXXXX)"
WIFIBOOT="$(mktemp /tmp/tm-wifi-boot.XXXXXX)"
RXLOG="$(mktemp /tmp/tm-rx-log.XXXXXX)"
MAPFOCUS="$(mktemp /tmp/tm-map-focus.XXXXXX)"
POSS="$(mktemp /tmp/tm-pos-source-pick.XXXXXX)"
FRAMESTATS="$(mktemp /tmp/tm-frame-stats.XXXXXX)"
SCANP="$(mktemp /tmp/tm-scan-p.XXXXXX)"
MAPPANEL="$(mktemp /tmp/tm-map-panel.XXXXXX)"
RXPATH="$(mktemp /tmp/tm-rx-path.XXXXXX)"
SCREENPOWER="$(mktemp /tmp/tm-screen-power.XXXXXX)"
TRACEANIM="$(mktemp /tmp/tm-trace-anim.XXXXXX)"
TEXTED="$(mktemp /tmp/tm-text-edit.XXXXXX)"
SPLIT="$(mktemp /tmp/tm-msg-split.XXXXXX)"
LIMITS="$(mktemp /tmp/tm-msg-limits.XXXXXX)"
COUNTER="$(mktemp /tmp/tm-msg-counter.XXXXXX)"
OUTBOX="$(mktemp /tmp/tm-msg-outbox.XXXXXX)"
F1="$(mktemp /tmp/tm-f1.XXXXXX)"
REGIONS="$(mktemp /tmp/tm-region-list.XXXXXX)"
GPS="$(mktemp /tmp/tm-gps.XXXXXX)"
SPLASH="$(mktemp /tmp/tm-boot-splash.XXXXXX)"
WELCOME="$(mktemp /tmp/tm-welcome.XXXXXX)"
S552K="$(mktemp /tmp/tm-s552k.XXXXXX)"
REPAINT="$(mktemp /tmp/tm-repaint.XXXXXX)"
SCREENIDLE="$(mktemp /tmp/tm-screen-idle.XXXXXX)"
TASKSTOP="$(mktemp /tmp/tm-task-stop.XXXXXX)"
F3TEST="$(mktemp /tmp/tm-s556-f3.XXXXXX)"
SWEEPRESTART="$(mktemp /tmp/tm-sweep-restart.XXXXXX)"
SWEEPOUTBOX="$(mktemp /tmp/tm-sweep-outbox.XXXXXX)"
RPTRED="$(mktemp -d /tmp/tm-rptr-ed.XXXXXX)"
CHANORACLE="$(mktemp -d /tmp/tm-chan-oracle.XXXXXX)"
ED="$(mktemp -d /tmp/tm-ed25519.XXXXXX)"
EDASAN="$(mktemp -d /tmp/tm-ed25519-asan.XXXXXX)"
trap 'rm -f "$REGIONS" "$GPS" "$SPLASH" "$WELCOME" "$S552K" "$REPAINT" "$SCREENIDLE" "$TASKSTOP" "$F3TEST" "$SWEEPRESTART" "$SWEEPOUTBOX" "$CORE" "$MC" "$CLK" "$STORE" "$HIST" "$LAYOUT" "$MAP" "$MAPPACKS" "$MAPZOOM" "$TXQ" "$STATUSBAR" "$CARDS" "$META" "$MENU" "$DM" "$ADV" "$MCASAN" "$DMASAN" "$DMSEND" "$DMSENDASAN" "$CONTACT" "$SCOPE" "$GUARD" "$SET" "$RADIO" "$CHANADMIN" "$NODESMAP" "$NODESSEARCH" "$NODEMENU" "$SOUND" "$SOUNDGAIN" "$VOLUME" "$BRIGHT" "$RPTR" "$RPTRASAN" "$NODEOPS" "$NODEOPSASAN" "$PING" "$PINGASAN" "$F1" "$F2" "$F2ASAN" "$EMOJI" "$EMOJIPICK" "$NODESFRESH" "$NODESFRESHASAN" "$NODETABLE" "$NODESTORE" "$NODESTOREASAN" "$NODEVIEW" "$NODESMAPN" "$MSGPOPUP" "$MSGLED" "$WIFIBOOT" "$RXLOG" "$MAPFOCUS" "$POSS" "$MAPPANEL" "$FRAMESTATS" "$SCANP" "$RXPATH" "$SCREENPOWER" "$TRACEANIM" "$SELECT" "$CHATSIZE" "$MENTIONS" "$MENTIONSASAN" "$TEXTED" "$SPLIT" "$LIMITS" "$COUNTER" "$OUTBOX"; rm -rf "$ED" "$EDASAN" "$RPTRED" "$CHANORACLE"' EXIT

# -O2 and -Werror matter: the device build is stricter, so a host build must not be looser.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_core.cpp \
    ../../core/alloc.cpp ../../core/registry.cpp ../../core/router.cpp ../../core/core.cpp \
    ../../core/radio_plan.cpp \
    -o "$CORE"
"$CORE"

# S526 rG (2b/2e): the ONE cursor-aware text model every field uses — insert/Backspace in the middle, the two
# ends staying put, a 2-byte UTF-8 letter stepped over/deleted whole, and the length limit with the caret mid-text.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_text_edit.cpp \
    -o "$TEXTED"
"$TEXTED"

# S533 round R (R1/R6/R4): full OverMesh's multi-part messages, three pure decisions.
#  · the splitter against every golden vector OM's own Python produced (parts and refusals, byte for byte);
#  · the composer counter's sentence and colour class, including the exact 6/too-long boundary;
#  · the split-send outbox with fake time: all-or-none start, 1800 ms spacing, a refused part retried, 30 s give-up.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_msg_split.cpp \
    ../../core/msg_split.cpp \
    -o "$SPLIT"
"$SPLIT" msg_split_vectors.jsonl

"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_msg_counter.cpp \
    ../../core/msg_counter.cpp ../../core/msg_split.cpp \
    -o "$COUNTER"
"$COUNTER"

"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_msg_outbox.cpp \
    ../../core/msg_outbox.cpp \
    -o "$OUTBOX"
"$OUTBOX"

# S556 F7-4: one split channel message (1 part in the TX queue, parts 2-3 in the outbox) is ONE message
# not sent yet; a split DM's remaining parts are not channel messages and are reported with the DM.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_sweep_outbox_count.cpp \
    ../../core/msg_outbox.cpp ../../core/tx_queue.cpp \
    -o "$SWEEPOUTBOX"
"$SWEEPOUTBOX"

# The clock's rules (S502): boundaries only, because a wrong decision there fails silently on the mesh.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_clock.cpp \
    ../../core/clock.cpp \
    -o "$CLK"
"$CLK"

# The store the screens read (S502, step 4): contacts, the message ring, unread, ages.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_store.cpp \
    ../../core/mc_store.cpp \
    -o "$STORE"
"$STORE"

# The card history (S502, step 5): our mapping onto the L2's record format, and the torn-tail rule.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core     test_history.cpp     ../../core/mc_history.cpp ../../core/mc_store.cpp     -o "$HIST"
"$HIST"

# The chat layout (S503): wrapping into lines, the visible window, and the seen-point read prefix. A fake 10 px
# font goes through the same measure callback the device's real font uses.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_layout.cpp \
    ../../core/chat_layout.cpp ../../../firmware/src/ui/text_wrap.cpp \
    -o "$LAYOUT"
"$LAYOUT"

# Ed25519 (vendored from firmware/lib/meshcore_ed25519, third-party C): compiled as C, WITHOUT -Werror —
# it is not our code and we do not patch it, so its warnings must not gate our suite.
for f in ../../core/ed25519/*.c; do
    "$CC" -O2 -c "$f" -o "$ED/$(basename "$f" .c).o"
done

# S533 round R (R2): the channel (160 - name - 2 - 10) and DM (158) part limits, checked against the REAL
# builders — buildPlain, buildScopedChannelText and dmCompose — with a 31-byte node name and the longest valid
# direct path. ARMED: a 160-byte DM text keeps attempt 3 but loses attempt 4 (the kMaxText-2 rule).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_msg_limits.cpp \
    ../../core/dm_send.cpp ../../core/mc_wire.cpp ../../core/channel_scope.cpp \
    ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$LIMITS"
"$LIMITS"
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_mc.cpp \
    ../../core/mc_wire.cpp ../../core/mc_channels.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$MC"
"$MC"

# Direct messages (S513/EST-433): open a TXT_MSG against a contact list and build the ACK / path return. Every
# expected frame comes from the independent Python oracle quoted in test_dm.cpp, so this compares two
# implementations, not one with itself.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_dm.cpp \
    ../../core/mc_dm.cpp ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$DM"
"$DM"

# The SAME MeshCore suite under AddressSanitizer + UBSan (S513/EST-427). The advert parser copies lengths taken
# straight off the air, so a bounds mistake there is a stack overflow reachable by any transmitter — this stage
# turns that class into a red test instead of a field report. -O1 -g keeps the report's line numbers useful; the
# vendored Ed25519 C is built with the same flags so the two objects agree on the instrumented ABI.
for f in ../../core/ed25519/*.c; do
    "$CC" -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -c "$f" -o "$EDASAN/$(basename "$f" .c).o"
done
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_mc.cpp \
    ../../core/mc_wire.cpp ../../core/mc_channels.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/mc_identity.cpp \
    "$EDASAN"/*.o \
    -lmbedcrypto \
    -o "$MCASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$MCASAN"

# The DM parser under the same sanitizers. Its lengths come straight off the air too: the 186-byte junk TXT_MSG
# case here is the S513 advert-overflow lesson applied to the DM path.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_dm.cpp \
    ../../core/mc_dm.cpp ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/mc_identity.cpp \
    "$EDASAN"/*.o \
    -lmbedcrypto \
    -o "$DMASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$DMASAN"

# DM SEND (S513/EST-436): compose an attempt (against the SAME Python oracle vectors test_dm.cpp pins), open a
# PATH packet and its ACK extras, match the ACK against the pending table, and the retry rule at exact instants.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_dm_send.cpp \
    ../../core/dm_send.cpp ../../core/mc_dm.cpp ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/radio_presets.cpp ../../core/radio_plan.cpp \
    ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$DMSEND"
"$DMSEND"

# The PATH/ACK parser under the sanitizers: every length in a PATH packet came off the air.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_dm_send.cpp \
    ../../core/dm_send.cpp ../../core/mc_dm.cpp ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp \
    ../../core/radio_presets.cpp ../../core/radio_plan.cpp \
    ../../core/mc_identity.cpp \
    "$EDASAN"/*.o \
    -lmbedcrypto \
    -o "$DMSENDASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$DMSENDASAN"

# The map pack rules (S503, step 6): record parse, binary search over the index, zoom -> pack, slippy maths.
g++ -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_map.cpp \
    ../../core/map_pack.cpp ../../core/map_view.cpp \
    -lm \
    -o "$MAP"
"$MAP"

# S534 round T: any map pack on the card. Manifest parse (good / missing / broken / oversize), the first/last
# record fallback, bounds parse/contains/overlap, the OWNER'S layout at every zoom 9..18 (slo, slo16, slo17 must
# match packDirForZoom), a two-country try order with a bounds skip, the NVS OFF list (default all ON), the first
# ON pack's start centre/min-zoom clamp and the T5 start rule, and the UTF-8 attribution cut.
# S556 D-I3: the map's empty-state line (core/map_packs.cpp packZoomGapText) calls map_view's zoomText, so
# map_view.cpp is linked here too.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_map_packs.cpp \
    ../../core/map_packs.cpp ../../core/map_pack.cpp ../../core/map_view.cpp \
    -lm \
    -o "$MAPPACKS"
"$MAPPACKS"

# S531: HALF-STEP zoom on the Map. Ctrl +/- steps 0.5 (9..17 plus 9.5..16.5, never 17.5), plain +/- moves to the
# next WHOLE level (14.5 + -> 15, 14.5 - -> 14); z14.5 is z15's projection times 1/sqrt2 within 1 px; the screen
# centre survives a half-step zoom within 1 px; a pan of 8/64/256 SCREEN px stays exactly that; and a half-step
# 800x430 view needs z+1 tiles, worst case 6 x 4 = 24 (which the cache and the decode queue must hold).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_map_zoom.cpp \
    ../../core/map_view.cpp ../../core/map_pack.cpp ../../core/map_nodes.cpp \
    -lm \
    -o "$MAPZOOM"
"$MAPZOOM"

# The send queue's rules (S513): four accepted, the fifth refused, FIFO, a copy not a pointer, and an advert that
# never displaces a text. The device wraps this same ring in a mutex, so this is the code that runs there.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_txqueue.cpp \
    ../../core/tx_queue.cpp \
    -o "$TXQ"
"$TXQ"

# The status bar's pure rules (S526 rC): battery "%" text (empty when unknown, clamped at 100), the ticket's
# RSSI thresholds (-60 / -72), and the honest Wi-Fi visibility rule (NotStarted/Unknown draws nothing;
# disconnected is three dim arcs; connected is lit with RSSI bars).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_status_bar.cpp \
    -o "$STATUSBAR"
"$STATUSBAR"

# The Chat list's two-column card grid (S513/EST-430): the rects, the focus moves (including the empty DM column
# refusing focus) and the scroll that keeps the focused card visible. Pure arithmetic, so the panel's own numbers
# (374 px columns, 16 px gutter, 68 px cards, four per column) are pinned here instead of on the glass.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_chat_cards.cpp \
    ../../core/chat_cards.cpp \
    -o "$CARDS"
"$CARDS"

# The chat time row (S515/EST-462): the last-repeater resolver (a name only for an EXACTLY ONE match, else the
# hash), the dim head-line formatter for every honest case, and the pixel box that keeps the text off the age
# column and off "you". Pure, so "never guess between two contacts" is a test, not a hope.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_chat_meta.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp \
    -o "$META"
"$META"
# Selecting a chat message (S515/EST-469): the box's index rules (enter at the newest, move, Down past the newest
# leaves, the frame stays on the SAME message by seq when one arrives), the S524 r6 scroll that keeps the box
# visible and moves the view only at its edge, the menu rows per message kind, the name-to-node rule (a unique
# full-key match only), the MeshCore reply prefix, and the Info sheet's lines — with "not kept after a restart"
# for what a restored record does not carry.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_chat_select.cpp \
    ../../core/chat_select.cpp ../../core/chat_layout.cpp ../../core/chat_meta.cpp ../../core/chat_mentions.cpp ../../core/mc_store.cpp ../../../firmware/src/ui/text_wrap.cpp \
    -o "$SELECT"
"$SELECT"

# S555: the open chat's message text size (core/chat_size.h). The ONE size table (Small = today, Medium, Large),
# the real embedded faces fitting their line boxes, the incoming stamp clearing body X0 = 76, the composer and
# message area never overlapping (the old 2 px drift rejected), chatWindow/chatSelScrollKeep at every size, the
# NVS default (absent = Small), the cycle, the coalesced save, the scroll/selection/cache reset, and the ARMED
# check that wrap and draw use the same body face and line height.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_chat_size.cpp \
    ../../core/chat_select.cpp ../../core/chat_layout.cpp ../../core/chat_meta.cpp ../../core/chat_mentions.cpp ../../core/mc_store.cpp ../../../firmware/src/ui/text_wrap.cpp \
    -o "$CHATSIZE"
"$CHATSIZE"

# S516/EST-481: the MeshCore "@[Name]" mentions — the reply prefix and its OverMesh cleaning, the token finder
# under Filip's position rule (start of text or after a space, never "a@b"), the "mentions you" match in both
# forms (exact name, ASCII case-insensitive, a name with spaces/parentheses), the drawn form (brackets hidden, the
# spans the drawer colours, the stored text untouched), and the composer's keystroke rules + the picker's ranking.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_chat_mentions.cpp \
    ../../core/chat_mentions.cpp \
    -o "$MENTIONS"
"$MENTIONS"

# …and the same SUITE under AddressSanitizer + UBSan: these are the parsers that walk a message's bytes (unclosed
# brackets, a UTF-8 name cut by a small buffer, the draft's tail arithmetic), so an off-by-one must be a red test.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core \
    test_chat_mentions.cpp \
    ../../core/chat_mentions.cpp \
    -o "$MENTIONSASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$MENTIONSASAN"

# The start menu's rules (S513/EST-432): three app cards, focus clamped at both ends, Enter on an available
# card vs a LATER one, and s only on a running card. The panel has no second area any more (the S499 two-area
# rule is retired), so these three decisions are the whole key behaviour worth pinning.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_menu_cards.cpp \
    ../../core/menu_cards.cpp \
    -o "$MENU"
"$MENU"

# Settings (EST-445, per-app tabs S514/EST-448): the node-name rule (1..31 bytes, MeshCore's allowed characters,
# trimming), the automatic-advert mapping (Off/1/3/6/12 h; Off means NO scheduled advert while the manual 'a' path
# still works), the tab order DERIVED from the registry (General first, then the menu's order; a LATER module's tab
# present), the module hook (a stopped module still answers; nullptr = the one honest line), the Settings-key
# target (right tab + section), the frame's key arithmetic (tabs clamped, focus skipping section headers, the scroll keeping focus
# visible, Esc's two levels), NeedsRunning, and the shared confirm sheet's Cancel/Apply rule. registry.cpp is linked
# for the tab list; alloc.cpp is what registry.cpp counts through.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_settings.cpp \
    ../../core/advert_rule.cpp ../../core/menu_cards.cpp ../../core/registry.cpp ../../core/alloc.cpp \
    -o "$SET"
"$SET"

# S534 round S: the radio presets (all 27 rows, plan builder, first-match, Custom), the boot migration rule
# (existing identity + no radio keys -> today's exact plan / 2 B / CET), the path-hash apply rule, validation
# for 62.5 / 125 / 250 kHz, and every POSIX time zone converted at two known UTC instants. A mutated row and a
# wrong TZ string both print got/want and fail.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_radio.cpp time_zone_probe.cpp \
    ../../core/radio_edit.cpp ../../core/radio_presets.cpp ../../core/radio_plan.cpp \
    -o "$RADIO"
"$RADIO"

# Channel administration (S514/EST-446): the L2's hashtag normalisation, the key sha256(tag)[0..15] checked
# against Python's hashlib (the oracle is GENERATED here, so the expected keys are an independent
# implementation and no real channel key is ever in the tree), the base64 decoder's good/short/bad-character
# cases, duplicate refusal, the NVS rewrite order cut after EVERY step, and remove + compaction + scope cleanup
# by the LIVE hash. The oracle file lands in a temp dir and is removed with the binaries.
python3 - "$CHANORACLE/channel_vectors.h" <<'PYORACLE'
import base64, hashlib, sys
vecs = [("Slovenija", "#slovenija"), ("si", "#si"), ("#EUROPE", "#europe"),
        ("SLO venija", "#slovenija"), ("test-a", "#test-a")]
with open(sys.argv[1], "w") as f:
    f.write("// generated by test/host/run.sh from Python's hashlib/base64 - do not commit\n")
    f.write("#pragma once\n#include <stddef.h>\n")
    f.write("struct ChannelVector { const char* typed; const char* tag; const char* key16_hex; };\n")
    f.write("static constexpr int kVectorsCount = %d;\n" % len(vecs))
    f.write("static const ChannelVector kVectors[] = {\n")
    for typed, tag in vecs:
        f.write('  {"%s", "%s", "%s"},\n' % (typed, tag, hashlib.sha256(tag.encode()).digest()[:16].hex()))
    f.write("};\n")
    f.write('static const char kKey16B64[] = "%s";\n' % base64.b64encode(bytes(range(1, 17))).decode())
PYORACLE
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I "$CHANORACLE" \
    test_channel_admin.cpp \
    ../../core/channel_admin.cpp ../../core/mc_channels.cpp ../../core/mc_wire.cpp \
    ../../core/mc_crypto_psa.cpp ../../core/channel_scope.cpp \
    -lmbedcrypto \
    -o "$CHANADMIN"
"$CHANADMIN"

# The advert rate rule (S513/EST-435): ONE advert per 5 s. What is pinned is the case that flooded the mesh — five
# presses in two seconds must produce one transmission and four refusals with the whole seconds left — plus the
# queued-advert refusal, the failed-send case and the 32-bit clock wrap.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_advert.cpp \
    ../../core/advert_rule.cpp \
    -o "$ADV"
"$ADV"

# The contact table's NVS blob (S513/EST-437): round trip of every field, the wrong version, the wrong record
# width, EVERY truncation of a two-row blob, extra bytes, an over-large count, and the full 32-row table. The
# device writes and reads this exact codec, so a lost field here is a contact that comes back subtly wrong.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_contact_blob.cpp \
    ../../core/contact_blob.cpp ../../core/mc_store.cpp \
    -o "$CONTACT"
"$CONTACT"

# The per-channel flood scope (S513/EST-440): the modes and the region name rules, the resolution
# channel -> node default -> unscoped, the sha256 region key and MeshCore's HMAC transport code against
# vectors from an independent Python oracle, and the TRANSPORT_FLOOD frame byte for byte (the decoder
# already skips those 4 bytes on RX, so the same test opens the frame it built).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_channel_scope.cpp \
    ../../core/channel_scope.cpp ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp \
    -lmbedcrypto \
    -o "$SCOPE"
"$SCOPE"

# The two DM defects found ON THE AIR (S513/EST-441). A restored thread is a THREAD, not a contact (a contact is
# born from a verified advert); a prefix-only record in the NVS blob is dropped on load; queueDm's peer must have a
# full key; and a frame WE transmitted is dropped when it comes back — also when a repeater added a path hash to it,
# and also when our pub_key[0] equals the peer's. The last three cases are the v41 log line for line, on real
# Ed25519 keys and the real DM codec.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_dm_guard.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_store.cpp \
    ../../core/mc_history.cpp ../../core/contact_blob.cpp ../../core/mc_identity.cpp \
    ../../core/mc_dm.cpp ../../core/dm_send.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$GUARD"
"$GUARD"

# NODES + MAP settings (S514/EST-447): remove one contact (compaction, the vacated row, an out-of-range row),
# the mcct blob rewritten WITHOUT the removed contact and decoded back, the clear-all's empty loadable blob, the
# new-node notice's default (only a stored 0 is Off), the map start-position choice, the 12..17 start zoom, the
# last-position write rule at exact instants (including the 32-bit wrap), and a saved view's centre at a new
# start zoom. The rules are headers; contact_blob/mc_store are linked so the round trip is the real codec.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_nodes_map.cpp \
    ../../core/contact_blob.cpp ../../core/mc_store.cpp \
    -o "$NODESMAP"
"$NODESMAP"

# NODES SEARCH (S514/EST-449): the matcher (case, substring, UTF-8 name, empty query = all), the "N of M"
# text, the filtered order over the page's own order, the UTF-8-safe typing, the focus moves (Up from the first
# row -> bar, Down from the bar -> first match, Esc twice) and 'a' being the advert key only on the LIST. The
# rule is a header; mc_store is linked so the filter walks the real contact table the page walks.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_nodes_search.cpp \
    ../../core/mc_store.cpp \
    -o "$NODESSEARCH"
"$NODESSEARCH"

# NODE MENU + FAVOURITES (S514/EST-455): the rows each node type gets (client DM only; Ping/Trace/Map/Reset never
# offered), the favourite value/accent, the focus clamp and the action Enter runs, the notice's exact words, the
# favourites-first order with STABLE ties, the EST-449 filter keeping that order, the focus-follows-the-node rule,
# and the flag through the REAL `mcct` blob codec. The rules are headers; mc_store/contact_blob are the device's.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_node_menu.cpp \
    ../../core/mc_store.cpp ../../core/contact_blob.cpp \
    -o "$NODEMENU"
"$NODEMENU"

# RPTR part 1 (S514/EST-453): the four packets ported from upstream (scan, ANON_REQ login, REQ status and its
# RESPONSE), the found list, the login state machine + deadline, the 56-byte RepeaterStats decode and every unit
# on the page. Expected frames come from an independent Python oracle quoted in test_rptr.cpp; the parsers then
# run under AddressSanitizer with a 4000-round junk pass (every length there came off the air).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_rptr.cpp \
    ../../core/rptr_model.cpp ../../core/rptr_wire.cpp ../../core/chat_meta.cpp ../../core/mc_store.cpp \
    ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$RPTR"
"$RPTR"

# The vendored Ed25519 C is built with ASan ONLY here: its own UBSan reports (left shifts of negative
# values, present since S501) are not our code and would bury this parser stage in noise. Our files still get
# both sanitizers, which is what the junk pass is for.
for f in ../../core/ed25519/*.c; do
    "$CC" -O1 -g -fsanitize=address -fno-omit-frame-pointer -c "$f" -o "$RPTRED/$(basename "$f" .c).o"
done
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_rptr.cpp \
    ../../core/rptr_model.cpp ../../core/rptr_wire.cpp ../../core/chat_meta.cpp ../../core/mc_store.cpp \
    ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    "$RPTRED"/*.o \
    -lmbedcrypto \
    -o "$RPTRASAN"
ASAN_OPTIONS=detect_leaks=1 "$RPTRASAN"

# PING + TRACE (S514/EST-456): the L2's two node actions. The TRACE frame's expected bytes are upstream's
# createTrace()/sendDirect() (Mesh.cpp:605-620, 692-714), the ping's frame is checked to BE the EST-453 status
# request; the trace answer parser then runs under ASan/UBSan with a junk pass, because every length it reads
# came off the air.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_node_ops.cpp \
    ../../core/node_ops.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp \
    ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$NODEOPS"
"$NODEOPS"

"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_node_ops.cpp \
    ../../core/node_ops.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp \
    ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp \
    "$RPTRED"/*.o \
    -lmbedcrypto \
    -o "$NODEOPSASAN"
ASAN_OPTIONS=detect_leaks=1 "$NODEOPSASAN"

# S556: the new repeater Ping — every new answer parser (telemetry/neighbours/owner info/anon owner/regions/
# login-with-clock) with short and garbage frames, the extended reply routing, the step machine for every
# branch, the three honest wordings, the out-and-back trace builder + WHO-HEARD-WHOM labels, the battery
# mapping, the clock-offset flag and the scrollable sheet rows. ASan/UBSan runs the same binary and the junk
# loops.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_ping.cpp \
    ../../core/rptr_ping.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$PING"
"$PING"

"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_ping.cpp \
    ../../core/rptr_ping.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    "$RPTRED"/*.o \
    -lmbedcrypto \
    -o "$PINGASAN"
ASAN_OPTIONS=detect_leaks=1 "$PINGASAN"

# S556 F7-1: a restarted Ping (Password action) must not accept the cancelled Ping's late LOGIN_OK; its
# Login step stays in Send (sheet says so) until the earlier login's wait window passes, then its own
# answer is accepted. Also pins the "saved password cleared; Ping not sent" notice.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_sweep_restart.cpp \
    ../../core/rptr_ping.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$SWEEPRESTART"
"$SWEEPRESTART"

# S556 round F2: the repeater Ping / Trace / HEARD fixes. Sealed 13-byte LOGIN_OK in its 16-byte block and
# the status answer that must NOT pass as login (B-1/B-10); complete-only out-and-back TRACE with partial
# relay copies keeping the step waiting (B-3); empty owner read (B-4); clock offset at reply arrival (B-8);
# overlapping-login serialisation (B-9); 21-byte HEARD labels + key-prefix sender resolution (B-5/B-I4);
# Path-hash flood setting 1/2/3 B on every flooded RPTR frame (B-11); anonymous 4-per-180-s budget and its
# honest wording (B-I3); full-key gate for Ping from the scan list (B-I2). ASan/UBSan runs the same binary.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_f2.cpp \
    ../../core/rptr_ping.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp ../../core/node_ops.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    ../../core/rx_log.cpp ../../core/rx_path.cpp ../../core/map_nodes.cpp ../../core/map_pack.cpp \
    ../../core/map_view.cpp \
    "$ED"/*.o \
    -lmbedcrypto -lm \
    -o "$F2"
"$F2"

"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core -I ../../core/ed25519 \
    test_f2.cpp \
    ../../core/rptr_ping.cpp ../../core/rptr_model.cpp ../../core/rptr_wire.cpp ../../core/node_ops.cpp \
    ../../core/chat_meta.cpp ../../core/mc_store.cpp ../../core/clock.cpp \
    ../../core/mc_wire.cpp ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp ../../core/mc_dm.cpp \
    ../../core/rx_log.cpp ../../core/rx_path.cpp ../../core/map_nodes.cpp ../../core/map_pack.cpp \
    ../../core/map_view.cpp \
    "$RPTRED"/*.o \
    -lmbedcrypto -lm \
    -o "$F2ASAN"
ASAN_OPTIONS=detect_leaks=1 "$F2ASAN"

# SOUNDS (S514/EST-450 + S528 rD): the event -> L2 default mapping (including Boot Off here vs the
# L2's Bell TK-TK and the new Mention = Chime Bright), the 400 ms rate gate at exact instants and across
# the 32-bit wrap, the echo/duplicate/restored refusal, the v1 9-byte -> v2 11-byte settings migration,
# the v2 round trip, bad-blob refusal, the L2's kRedirect for a retired/unknown id, and the real
# mentionsUs() deciding Message/DM vs Mention (own line -> no event). It links the L2's OWN
# ../../../firmware/src/sound_synth.cpp — the same file the device component compiles — so the default
# ids and the redirect table are the real ones. The waveforms are already covered by the L2's
# firmware/test/host/test_est369.cpp and are not duplicated here.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_sound_events.cpp ../../core/chat_mentions.cpp \
    ../../../firmware/src/sound_synth.cpp \
    -o "$SOUND"
"$SOUND"

# EVEN OUT VOLUMES (S528 rD): the runtime gain over the REAL renderSound() output of every current
# library sound — only lift, max +8 dB, peak <= kPeakTarget, Battery Low/Soft Tick and "Off" byte-identical.
# Synthetic buffers force the +8 dB clamp and the peak cap so those branches cannot go untested.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_sound_gain.cpp \
    ../../../firmware/src/sound_synth.cpp \
    -o "$SOUNDGAIN"
"$SOUNDGAIN"

# VOLUME KEYS (S516/EST-478): the step/clamp on the Settings row's own volume, the pop-up text for
# 0/50/100 % and Sound off, the coalesced NVS write (N presses -> one write 2 s after the last), the 1.5 s
# pop-up clock across the 32-bit wrap, the ~6/s gate, and the screen key-lock that ignores the keys.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_volume_popup.cpp \
    -o "$VOLUME"
"$VOLUME"

# SAVED REGIONS (S552-H): the quick-set list behind the Chat page picker and Settings > Chat > Region /
# scope. Seed si/eu/europe, add newest-first, dedupe after canonicalisation, case matters, cap 12 drops the
# oldest, remove keeps the rest, comma serialize/decode round-trip.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_region_list.cpp \
    ../../core/region_list.cpp ../../core/channel_scope.cpp ../../core/mc_wire.cpp \
    ../../core/mc_crypto_psa.cpp \
    -lmbedcrypto \
    -o "$REGIONS"
"$REGIONS"

# SCREEN BRIGHTNESS (S525 r6): the Settings › General row's pure rule — 10 % steps clamped 10..100 (never 0,
# which would look like screen-off), Enter's wrap 100 -> 10, an ABSENT key giving today's 100 %, a stored 0/250
# clamped to 10/100 (documented choice), and N steps coalescing into ONE NVS write after 2 s.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_brightness.cpp \
    -o "$BRIGHT"
"$BRIGHT"

# EMOJI (S514/EST-457): the SUBSET blob read by the L2's OWN parser (firmware/src/ui/emoji_table.h) and the L2's
# OWN UTF-8/emoji walker (firmware/src/ui/text_wrap.cpp, compiled here and into the core component). Pins: the blob
# under the 120 KiB cap, sorted/4-aligned/in-range/with-ink entries, lookups in and out of the subset, the walker on
# ZWJ / variation selector / skin tone / keycap, and the chat wrap with emoji at their DRAWN 26 px — no line wider
# than its width, and a code point the subset lacks keeping today's half-em advance.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_emoji.cpp \
    ../../core/emoji.cpp ../../core/chat_layout.cpp \
    ../../../firmware/src/ui/text_wrap.cpp \
    -o "$EMOJI"
"$EMOJI"

# S529 M3: the Super key's emoji picker — the L2's own five groups (compiled from firmware/src/ui/emoji_picker.cpp),
# the grid moves, the row-end / Tab category switch, the RAM-only recent strip and insert-at-caret through
# core/text_edit.h (including a byte cap that refuses the WHOLE emoji). ARMED: no picker existed before this round.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_emoji_picker.cpp \
    ../../core/emoji_picker.cpp ../../../firmware/src/ui/emoji_picker.cpp \
    -o "$EMOJIPICK"
"$EMOJIPICK"

# NEW CONTACTS + STATUS ICONS + SCREEN OFF (S515/EST-461, S516/EST-482): the top-bar icon mask from the SAME counters the chat
# list's badges use, the favourites -> fresh -> rest order, the ack rules (a key landing, a 1.5 s rest, page
# entry alone), the FROZEN order while Nodes is open (appended on arrival, re-sorted on entry, still filtered
# by the search) and the power button's screen state machine (press toggles, release ignored, a key while off
# is swallowed and the screen stays off, only the power button wakes it (Filip, S515), a message does not wake). The rules are headers; mc_store is the device's own.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_nodes_fresh.cpp \
    ../../core/mc_store.cpp \
    -o "$NODESFRESH"
"$NODESFRESH"

# …and the same suite under ASan/UBSan: the frozen order copies indices out of a 32-row table, and the blob's
# version-3 tail is read at an offset derived from the header.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core \
    test_nodes_fresh.cpp \
    ../../core/mc_store.cpp \
    -o "$NODESFRESHASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$NODESFRESHASAN"

# The subset blob must be exactly what tools/mkemoji_subset.py builds from the L2's table: a stale .bin (edited by
# hand, or left behind after the L2's blob changed) fails here, not on the glass.
python3 ../../tools/mkemoji_subset.py --check

# S515/EST-463: ONE node table at 2,000 rows, the in_radio mark and Filip's two rules (nothing enters the radio
# automatically; a full radio refuses). Also the order at 2,000 rows, with its time printed.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_node_table.cpp \
    ../../core/mc_store.cpp ../../core/node_table.cpp \
    -o "$NODETABLE"
"$NODETABLE"

# S515/EST-464 (EST-463 items 3 and 5): the /int radio.bin and SD nodes.bin codec (magic, version, record size,
# u16 count, CRC-32), every refusal (bad magic/version/record size/count/size/CRC/truncated), the boot merge rules
# (radio wins in_radio + route, newer heard_at wins last-heard, fresh from the archive), the one-time migration
# from v2/v3/v4 NVS blobs, and the step-0 rule: the NVS fallback encoder writes ONLY in_radio rows, never more than
# 32, and an all-archive table writes an EMPTY blob.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_node_store.cpp \
    ../../core/mc_store.cpp ../../core/contact_blob.cpp ../../core/node_store.cpp ../../core/node_table.cpp \
    -o "$NODESTORE"
"$NODESTORE"

# …and the codecs + merge + migration under ASan/UBSan: every length and offset in these files comes from flash
# or the card, so a bad header must be a red test, not a device fault.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I ../../core \
    test_node_store.cpp \
    ../../core/mc_store.cpp ../../core/contact_blob.cpp ../../core/node_store.cpp ../../core/node_table.cpp \
    -o "$NODESTOREASAN"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 "$NODESTOREASAN"

# S515/EST-465: the Nodes page's ALL / RADIO / ARCHIVE view, the node menu's store rows ("Add to radio" vs
# "Move to archive", never both), the RadioFull refusal's exact words with nothing changed, the Delete
# everywhere sentence, the focus re-find BY KEY after a delete (rows shift), and Settings › OM Lite › NODES'
# row values (Off/Clients/All, the counts + card line). node_menu/node_view are headers; mc_store + node_table
# are the device's own rules.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_node_view.cpp \
    ../../core/mc_store.cpp ../../core/node_table.cpp \
    -o "$NODEVIEW"
"$NODEVIEW"

# S515/EST-466: the nodes ON the map. The projection is checked AGAINST the pack's own tile maths (a node at a tile
# corner is that tile's pixel corner at z9..z17), then the culling at all four edges, the refused positions (no
# flag, out of range, 0,0), the label greedy (two colliding plates -> the favourite only), the node menu's Map row
# with and without a position (dim + "no position"), the centre-on-node view and its zoom clamp — and the whole
# marker+label pass is TIMED on 300 and on 2,000 rows, because the ticket's budget is 2 ms for 300.
# S516/EST-482: -I ../../main so the test reads the REAL kMapAreaY/H from main/map_page.h and pins the canvas
# against the status bar and hint bar (tm_theme.h), instead of copying those numbers.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../main \
    test_map_nodes.cpp \
    ../../core/map_nodes.cpp ../../core/map_pack.cpp ../../core/map_view.cpp ../../core/mc_store.cpp \
    -lm \
    -o "$NODESMAPN"
"$NODESMAPN"

# S515/EST-467: the new-message pop-up's rules (core/msg_popup.h). Show, replace + "+N more", any key
# dismissed and swallowed, the exact 10 s timeout and the 32-bit wrap, the same-chat rule, our own echo,
# and screen-off (no pop-up queued for later).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_msg_popup.cpp \
    -o "$MSGPOPUP"
"$MSGPOPUP"

# S515/EST-468: the message LED's rule (core/message_led_rule.h). Only with the screen off AND something
# unread AND a chosen LED; three short blinks at once then every 20 s; the Settings preview; the frame says
# CHANGED only when I2C work is needed; a 32-bit time wrap does not stall the schedule.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_message_led.cpp \
    -o "$MSGLED"
"$MSGLED"

# S516/EST-480: "Wi-Fi at boot" (core/wifi_boot.h). OUR key mcset/wifiboot is not derived from the
# launcher's system/ntp; Off at start writes 0 ONLY on a real difference, On never touches the key at
# start, and the switch itself writes 1 (On) / 0 (Off) exactly once.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_wifi_boot.cpp \
    -o "$WIFIBOOT"
"$WIFIBOOT"


# S524 round 5: the HEARD ring (newest-first filtered view, duplicates bump copies, the 24 h rule, the 200 cap,
# annotation and our own echo's removal) and the path resolver (OM's whole-route DP: repeaters preferred, only
# positioned contacts, the 80 km penalty, the 12 km ambiguity margin, gaps never bridged, 2- and 3-byte hashes,
# and the sender end's exactly-one-name rule).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_rx_log.cpp \
    ../../core/rx_log.cpp \
    -o "$RXLOG"
"$RXLOG"

"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_rx_path.cpp \
    ../../core/rx_path.cpp ../../core/chat_meta.cpp ../../core/map_nodes.cpp \
    ../../core/map_pack.cpp ../../core/map_view.cpp ../../core/mc_store.cpp \
    -lm \
    -o "$RXPATH"
"$RXPATH"

# S524 round 8: the Map page's MAP/LIST focus routing (incl. the Tab double-event rule) and the transmission
# menu / hop list / Details sheet wording. Pure header logic; rx_log.cpp provides the ONE type tag.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_map_focus.cpp \
    ../../core/rx_log.cpp ../../core/chat_meta.cpp ../../core/mc_store.cpp \
    -o "$MAPFOCUS"
"$MAPFOCUS"

# S527 rA: the Map panel's NODES tab. Newest boot_heard_ms first (never-heard rows out, no-position rows in),
# the selection following a node's KEY when a newer advert inserts above it, the four age words, and the
# repeater/other Enter menus. mc_store.cpp is the real store; map_panel/rx_menu are pure headers.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_map_panel.cpp \
    ../../core/mc_store.cpp \
    -o "$MAPPANEL"
"$MAPPANEL"

# S530 round O (O0): the 5 s frame-cost window (core/frame_stats.h). Pure header; pins the rounded averages,
# the real maxima, the per-window reset and "no frames = no line".
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_frame_stats.cpp \
    -o "$FRAMESTATS"
"$FRAMESTATS"

# S530 round P: the scan fixes. Font offset prefix sums against the old walk on the six real blobs;
# the O(L) wrap against the v129 body (long words, emoji, mentions, 160-byte texts); the one-pass clip;
# focus by full key when the drawn order differs; the frozen order; the 30 s seen floor; and the
# one-pass unread/summaries against the old functions on random stores, plus the unread cache key.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../../firmware/src \
    test_scan_p.cpp \
    ../../core/chat_layout.cpp ../../core/mc_store.cpp ../../core/rptr_model.cpp ../../core/clock.cpp \
    ../../../firmware/src/ui/text_wrap.cpp \
    -o "$SCANP"
"$SCANP"

# S525: the power button's tap/hold rules (core/screen_power.h) and the goodbye phrase's id. A short tap toggles
# on the RELEASE, a release with no press seen is ignored, a 250 ms hold gives PowerOff exactly ONCE (also while
# the screen is off), nothing toggles after it, the 32-bit ms wrap is measured by unsigned subtraction, the
# key-lock is unchanged, and kShutdownSound is the L2's own "Soft Lo" (250 ms) BY NAME. The first check is ARMED
# against the old press-edge rule: old code returned Off (1) where this wants None (0).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_screen_power.cpp \
    ../../../firmware/src/sound_synth.cpp \
    -o "$SCREENPOWER"
"$SCREENPOWER"

# S525 round 3: the live trace model + the two viewport fixes. Pins: the screen-point invariant (a segment's end
# equals its hop dot's centre; v90's raw view-local y was 0 where this wants 26), the panel re-anchor (+100 open,
# -100 close, at the real widths), the saved view's width (an old 800 record unchanged; a 600 wide record restored
# at 800 keeps the CENTRE: got 1100 before, want 1000), the sender -> hop order with an unpositioned hop SKIPPED,
# S551-E's falling-star timings (180 px/s clamped 900..16000 ms, 320 px trail cap, 10 pieces, 200 ms lead, 1600 ms
# burn-out), the direct 3 -> 26 px ring over 1400 ms, re-projection after a pan, and the 8-route cap.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_trace_anim.cpp \
    ../../core/trace_anim.cpp ../../core/rx_path.cpp ../../core/chat_meta.cpp \
    ../../core/map_nodes.cpp ../../core/map_pack.cpp ../../core/map_view.cpp ../../core/mc_store.cpp \
    -lm \
    -o "$TRACEANIM"
"$TRACEANIM"

# S535 round V: the external GPS's pure rules (core/gps.h/.cpp). Real NMEA shapes with COMPUTED checksums (GGA,
# RMC, GSA, GSV, every accepted talker), ddmm.mmmm -> degrees, empty fields = no data (never 0,0), a cold start,
# a bad checksum, a truncated line, the overflow guard, auto-baud's exact try order + 2 s window + 10 s
# re-detect, fix freshness, Filip's position-source fallback, and the clock rule (unset / 2 s / 3 s / 60 s /
# RMC V / bad date). S550: the PCAS06 answer helper accepts ONLY a checksum-valid $GPTXT/$GNTXT whose text
# starts with "SW=" — an antenna TXT, a $GPGGA and a bad checksum are all false. ARMED: an empty GGA must stay
# NO POSITION (got pos_valid=0, want 0).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_gps.cpp \
    ../../core/gps.cpp ../../core/clock.cpp \
    -o "$GPS"
"$GPS"

# S551-D: the boot splash's pure half (core/boot_splash_logic.cpp). Pins the deterministic sky (same seed ->
# same stars), that no node sits under the title plate, that at most two shooting stars are ever in the air
# (node to node, paths clear of the plate), the twinkle range, the 33 ms frame limiter and the hold caps
# (at least 1500 ms of animation after boot, 2000 ms hold, hard cap 2500 ms).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_boot_splash.cpp \
    ../../core/boot_splash_logic.cpp \
    -o "$SPLASH"
"$SPLASH"

# S553-B: the Tanmatsu-only beep phrases "Power up" (welcome) and "Power down" (goodbye) in
# core/welcome_sound.cpp. Pins the 3 notes each (660/990/1320 Hz rising, the falling mirror with a longer
# last beep), 360/400 ms lengths and 5760/6400 samples, determinism, peak <= kPeakTarget, the ~7.4k RMS
# target (0.8x the shared Even out target), silent gaps between the beeps, the 3 ms tail-fade contract on a
# short buffer, the beep-like 3rd harmonic (Goertzel), and an ARMED mirror check that fails if the
# shut-down phrase is not the mirror.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_welcome_sound.cpp \
    ../../core/welcome_sound.cpp \
    -lm \
    -o "$WELCOME"
"$WELCOME"

# S552 K: the small fixes — Nodes empty wording, changed hint bars, radio-health marker + "last" RSSI label,
# SD-history stop notice, Map view-log gate, Keys & shortcuts manual and the '?' ownership rule.
# Header-only pure rules from core/ (the device uses the same headers).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_s552k.cpp \
    -o "$S552K"
"$S552K"

# S552-L (improvement 2): header-only repaint. core/repaint_rule.h decides between the full page path and
# the 26 px status-bar strip (only after a full present of the SAME page; page change/first frame/missing
# strip buffer/dark screen fall back), and pins the strip's portrait geometry against the full rotate.
# ARMED: a status-only change after a full present must be Strip (2), not the old full repaint (1). The test
# also prints the host-measured pixel/byte work and pack timings (strip vs full frame).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_repaint.cpp \
    -o "$REPAINT"
"$REPAINT"

# S552-L (improvement 7): the screen auto-off timer (core/screen_idle.h, adapted from the L2's EST-405
# rules). DEFAULT OFF (missing NVS key = Off), six choices Off/30 s/1 min/2 min/5 min/10 min, exact
# countdown, 32-bit wrap, activity resets, every blocker pauses (full time after it closes), a dark screen
# is never woken by a message, and the store writes only on a real change. ARMED: default index 0 and a
# missing key load as Off; break kIdleDefaultIndex and both fail.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_screen_idle.cpp \
    -o "$SCREENIDLE"
"$SCREENIDLE"

# S552 M3b: cooperative task stop (core/task_stop.h). Pins the stop-flag lifecycle, a worker exiting before
# the bound, the exact 100 ms deadline, timeout 0, the 32-bit millisecond wrap, and a simulated persist task
# that only exits after the stop request.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_task_stop.cpp \
    -o "$TASKSTOP"
"$TASKSTOP"

# S552-Q / S553-A / S553-A2: the Map's 'p' Position source pop-up. Pins p -> popup, g GPS, p/P closes
# unchanged (never ChoosePick), Down + Enter -> pick, Esc no change, SavePick from the pop-up -> Picked,
# SavePick from the Settings door -> pos_choice unchanged, CancelPick -> unchanged, the fitted vs default
# panel rectangles (32 px width step), a width identical for every live statusShortText output (GPS row
# measured with the widest real candidate), plus two armed rules: SavePick-from-popup -> Picked, and
# p/P -> Close rather than ChoosePick.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_pos_source_pick.cpp \
    ../../core/gps.cpp ../../core/clock.cpp \
    -o "$POSS"
"$POSS"

# S556 round F3 (interface): the pure rules behind the UTF-8 input, unread badge and Keys & shortcuts
# fixes. The mention proof's whole UTF-8 sequence ("č") must land before the auto ']' and match "Kovač";
# unreadBadgeText is the L2's 1..99 / 99+ rule; keysHelpGroupForPage maps each page to its manual group.
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core \
    test_s556_f3.cpp \
    ../../core/chat_mentions.cpp \
    -o "$F3TEST"
"$F3TEST"

# S556 round F1 (mesh core): the fixes of this round as permanent tests.
#   A-B9 + B-2 (fingerprint = type [|| path_len for TRACE] || payload; a returned TRACE is not our own echo),
#   A-B1 (stale advert changes nothing, new key still inserts), B-6 (Nodes Trace deadline per entry, cap 30 s),
#   A-B3 (TRANSPORT_FLOOD is a flood), A-B4 (reciprocal DIRECT path return frame + flood-only trigger),
#   A-B7 (advertCancel clears in_flight, keeps the 5 s gap), A-B8 (failed channel line/notice),
#   A-B6 (unsent count/wording, TxQueue::textCount), A-I2 (DM flood/ACK/path-return hash size).
"$CXX" -std=c++17 -Wall -Wextra -Werror -O2 -I ../../core -I ../../core/ed25519 \
    test_f1.cpp \
    ../../core/advert_rule.cpp ../../core/dm_send.cpp ../../core/mc_dm.cpp ../../core/mc_wire.cpp \
    ../../core/mc_store.cpp ../../core/node_table.cpp ../../core/node_ops.cpp ../../core/rptr_model.cpp \
    ../../core/rptr_wire.cpp ../../core/msg_outbox.cpp ../../core/tx_queue.cpp ../../core/clock.cpp \
    ../../core/mc_crypto_psa.cpp ../../core/mc_identity.cpp \
    "$ED"/*.o \
    -lmbedcrypto \
    -o "$F1"
"$F1"
