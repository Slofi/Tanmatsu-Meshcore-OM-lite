// SPDX-License-Identifier: MIT
// The Tanmatsu app: ONE AppFS app under the stock badge.team launcher, with our own Launcher inside.
//
// Step 2 (BRIEF § 9 / NEXT-FOR-DS.md): the shell only. It brings badge-bsp up, draws the approved status
// bar + Launcher home at 800x480, logs EVERY key it sees (including the six page keys and the volume keys —
// their codes are the BSP enum's, S516/EST-478), mounts the SD card, shows the battery,
// and wires the host-tested core (tanmatsu/core/) so Start/Stop is the real registry.
//
// It does NOT install anything and does NOT flash: the AppFS sideload (docs/RECOVERY.md) is a separate,
// Filip-present step.
#include <new>   // placement new: the static ChatView (S516)
#include <type_traits>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"   // EST-445: the DEVICE rows read free internal heap and PSRAM
#include "driver/usb_serial_jtag.h"   // S530 P9: is a host attached to the USB console?
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

extern "C" {
#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/power.h"
#include "bsp/storage.h"
#include "bsp/tanmatsu.h"
#include "esp_hosted.h"   // esp_hosted_connect_to_slave() after the C6 cycle (S500)
#include "tanmatsu_coprocessor.h"
}

#include "bootloader_common.h"   // bootloader_common_get_rtc_retain_mem() (AppFS boot select lives there)
#include "core.h"
#include "task_stop.h"           // S552 M3b: cooperative task stop (pure, host-tested)
#include "own_top.h"             // S514/EST-454: the own key at the top -> first row (pure, host-tested)
#include "menu_cards.h"          // S513/EST-432: the start menu's pure key decisions
#include "font.h"
#include "emoji_blob.h"
#include "launcher_page.h"
#include "chat_page.h"           // step 4: the Chat page
#include "emoji_sheet.h"         // S529 M3: the picker's grid size is the sheet's own arithmetic
#include "chat_mentions.h"       // S516/EST-481: the drawn "@Name" form (the page, the composer)
#include "msg_counter.h"          // S533 rR: the composer byte counter
#include "msg_limits.h"           // S533 rR: channel/DM part limits
#include "msg_split.h"            // S533 rR: OverMesh's splitter, host-tested against its golden vectors
#include "chat_wrap_cache.h"     // S530 P2: wrap a message once, not on every frame
#include "unread_cache.h"        // S530 P5: recompute the two unread totals only when the store moved
#include "chrome.h"               // status bar, page head, hint bar: one home
#include "nodes_page.h"          // step 4: the Nodes page
#include "nodes_search.h"        // S514/EST-449: the Nodes search (matcher, count, focus rules)
#include "text_edit.h"           // S526 rG: ONE cursor/UTF-8 model for every text field
#include "emoji_picker.h"        // S529 M3: the Super key's emoji picker (pure state, host-tested)
#include "node_menu.h"           // S514/EST-455: the per-node actions + the favourite notice/focus rule
#include "nodes_fresh.h"         // S515/EST-461: the NEW contact's frozen order + ack (pure, host-tested)
#include "node_view.h"           // S515/EST-465: the Nodes page's All / Radio / Archive filter
#include "screen_power.h"        // S515/EST-461: the power button's screen-off state machine (pure, host-tested)
#include "rptr_page.h"           // S514/EST-453: RPTR part 1 (list, login, status)
#include "rptr_link.h"           // S514/EST-453: the RPTR radio requests + remembered passwords
#include "sd_history.h"          // step 5: chat history on the card
#include <unistd.h>
#include "map_link.h"            // step 6: the map pack on the card
#include "gps_link.h"            // S535 round V: external GPS (UART on CATT/EXP, or USB), effective My position
#include "map_page.h"            // step 6: the Map page
#include "map_focus.h"           // S524 r8: the Map focus/key routing (pure, host-tested)
#include "pos_source_pick.h"     // S552-Q: the Map 'p' Position source pop-up + pick door rule (pure)
#include "rx_menu.h"             // S524 r8: the transmission menu / hop list / Details sheet text
#include "map_pack.h"            // step 6: tile coordinates for the default view
#include "map_nodes.h"           // S515/EST-466: centreOnNode (the node menu's Map item)
#include "map_panel.h"           // S527 rA: the NODES tab (order by boot_heard_ms, age words)
#include "frame_stats.h"          // S530 O0: the 5 s frame-cost window (compose/present/input)
#include "map_view.h"            // step 6: view tiles, pan, zoom
#include "time_source.h"         // S502: the app's own clock (CH32 RTC -> NVS floor -> a peer's time)
#include "mc_wire.h"             // step 3b: the MeshCore packet + channel codec (portable, host-tested)
#include "mc_link.h"             // step 3b slice 2: channels out of NVS + the receive path
#include "rx_path.h"            // S524 r5: sender resolution for the HEARD panel Enter
#include "radio_link.h"          // step 3a: the only path to the SX1262
#include "radio_plan.h"          // step 3a: the numbers, host-tested in core/
#include "radio_presets.h"       // S534: MeshCore's 27 presets + the migration rule (pure)
#include "radio_edit.h"          // S535 U: staged plan, typed frequency and the five picker lists (pure)
#include "radio_settings.h"      // S534: the live plan / TX power / path hash / time zone (NVS)
#include "time_zones.h"          // S534: the POSIX time-zone list (pure)
#include "screen.h"
#include "boot_splash.h"     // S551-D: the animated boot splash (rules in core/boot_splash_logic.*)
#include "settings.h"        // EST-445: the Settings frame + General rules (host-tested)
#include "keys_help.h"       // S552 K8: the Keys & shortcuts manual (host-tested) and the '?' decision
#include "settings_page.h"   // EST-445: the Settings drawing
#include "channel_admin.h"   // S514/EST-446: hashtag/base64 rules + the safe NVS rewrite order
#include "channel_scope.h"   // S513/EST-440: the scope modes and the region-name rule the CHAT rows use
#include "region_list.h"     // S552-H: the saved region list's pure rules (added to front, dedupe, cap, seed)
#include "region_store.h"    // S552-H: the saved region list's NVS key (mcch/regions)
#include "contact_admin.h"   // S514/EST-447: remove/clear a contact, type words, the notice default
#include "map_settings.h"    // S514/EST-447: the MAP rows' choices and the last-position write rule
#include "sound_events.h"    // S514/EST-450: the events, their L2 defaults and every sound rule
#include "volume_popup.h"    // S516/EST-478: the volume keys' step, pop-up text and coalesced NVS write
#include "sound_store.h"     // S514/EST-450: the sound settings' NVS blob (mcsnd)
#include "audio_out.h"       // S514/EST-450: the one owner of I2S (queue-only, never blocks the UI)
#include "message_led.h"     // S516/EST-477: the LED task + the two switches and the message colour (NVS)
#include "message_led_rule.h"   // S516/EST-477: the pure LED rules (modes, colours, register 146, blink)
#include "wifi_boot.h"          // S516/EST-480: the "Wi-Fi at boot" rule (mcset/wifiboot vs system/ntp)
#include "wifi_status.h"        // S526 rC: the REAL Wi-Fi state probe (background task, cached for the bar)
#include "brightness.h"         // S525 r6: the screen brightness rule (10..100, default 100, coalesced save)
#include "bright_store.h"       // S525 r6: its one NVS byte (mcset/bright)
#include "msg_size_store.h"     // S555: the message text size's one NVS byte (mcset/msgsize)
#include "screen_idle.h"        // S552-L: the screen auto-off timer (adapted from the L2's EST-405 rules)
#include "repaint_rule.h"       // S552-L: header-only repaint decision + strip geometry (host-tested)
#include "tm_theme.h"
#include "../../firmware/src/ui/theme.h"   // the L2 palette (kBg/kInk/kDim): one source of truth, never copied

using namespace om::ui;

namespace {

const char* TAG = "tm/app";

Screen          g_screen;

// S531 (Claude): the diagnostic frame split. Summed over the same 5 s window as g_frame_stats (main task only,
// no lock needed) and printed as a second line after it: where present() spends its time (wait for the
// panel / rotate / swap), what the full clears cost, and compose per page. Nothing here draws.
int64_t  g_split_compose_us[(int)tm::Page::Count] = {};
uint32_t g_split_frames[(int)tm::Page::Count]     = {};

// Tenths of a millisecond, rounded: "12.3".
void splitTenths(int64_t sum_us, uint32_t n, char* out, size_t cap) {
    if (n == 0) {
        snprintf(out, cap, "-");
        return;
    }
    const long t = (long)((sum_us + (int64_t)n * 50) / ((int64_t)n * 100));
    snprintf(out, cap, "%ld.%ld", t / 10, t % 10);
}

void logFrameSplit() {
    const Screen::Split& s = g_screen.split();
    char w[16], r[16], sw[16], cl[16];
    splitTenths(s.wait_us, s.presents, w, sizeof(w));
    splitTenths(s.rotate_us, s.presents, r, sizeof(r));
    splitTenths(s.swap_us, s.presents, sw, sizeof(sw));
    splitTenths(s.clear_us, s.clears, cl, sizeof(cl));
    char pages[160];
    size_t at = 0;
    pages[0] = '\0';
    for (int i = 0; i < (int)tm::Page::Count && at < sizeof(pages); ++i) {
        if (g_split_frames[i] == 0) continue;
        char c[16];
        splitTenths(g_split_compose_us[i], g_split_frames[i], c, sizeof(c));
        const int n = snprintf(pages + at, sizeof(pages) - at, "%s%s %ux %s", at ? ", " : "",
                               tm::page_name((tm::Page)i), (unsigned)g_split_frames[i], c);
        if (n < 0 || (size_t)n >= sizeof(pages) - at) break;   // cut: keep what fitted, never step past the end
        at += (size_t)n;
    }
    char st[16];
    splitTenths(s.strip_us, s.strips, st, sizeof(st));
    ESP_LOGI(TAG, "frame split: present = wait %s + rotate %s (%s) + swap %s ms over %u full; strips %u (%s ms); "
                  "clear %s ms x%u; compose by page: %s",
             w, r, g_screen.hardwareRotate() ? "PPA" : "CPU", sw, (unsigned)s.presents,
             (unsigned)s.strips, st, cl, (unsigned)s.clears, pages);
    // S531: the Map page's own steps, only in a window that drew the Map.
    const MapSplit& m = mapSplit();
    if (m.frames > 0) {
        char a[16], b[16], c[16], d[16], e[16], f[16], g[16], h[16];
        splitTenths(m.clear_us, m.frames, a, sizeof(a));
        splitTenths(m.fills_us, m.frames, b, sizeof(b));
        splitTenths(m.tiles_us, m.frames, c, sizeof(c));
        splitTenths(m.lock_us, m.frames, d, sizeof(d));
        splitTenths(m.overlay_us, m.frames, e, sizeof(e));
        splitTenths(m.panel_us, m.frames, f, sizeof(f));
        splitTenths(m.log_us, m.frames, g, sizeof(g));
        splitTenths(m.rest_us, m.frames, h, sizeof(h));
        ESP_LOGI(TAG, "map split over %u: clear+bar %s, fills %s, tiles %s, lock %s, overlay %s, panel %s, "
                      "log %s, rest %s ms",
                 (unsigned)m.frames, a, b, c, d, e, f, g, h);
    }
}

void resetFrameSplit() {
    g_screen.resetSplit();
    mapSplitReset();
    for (int i = 0; i < (int)tm::Page::Count; ++i) {
        g_split_compose_us[i] = 0;
        g_split_frames[i]     = 0;
    }
}

QueueHandle_t   g_input_queue = nullptr;
bsp_power_battery_information_t g_batt = {};
bool            g_sd_mounted = false;

// Leaving the app (Filip, S499: "after the last ESC it reboots, it doesn't go to the launcher").
//
// WHY A REBOOT IS THE ONLY WAY BACK (sources read in S501, not assumed): the launcher and this app are two
// images. The launcher starts an app with `appfsBootSelect(fd, path)` + `esp_restart()` (launcher
// main/menu/apps.c:170-177), so going the other way is the same reset with nothing selected. There is no
// "return to the caller" path; a resume would need the launcher to keep running behind us.
//
// What decides the next boot, each line read where it lives:
//   1. the AppFS boot-select block in RTC-retained memory (`appfs_bootsel_t`: magic + fd + valid, at
//      rtc_retain_mem_t.custom). The BOOTLOADER tests `magic` ONLY (appfs bootloader_start.c:173-177) and
//      never reads `valid`, so clearing the magic is the whole mechanism; `valid=false` means "the app was
//      loaded but did not confirm it came up" and is written by the bootloader itself after the load.
//      The BSP's `bsp_device_restart_to_launcher()` already does the essential part (zeroes the first 8
//      bytes = the magic) and then restarts — S500 wrote that no Tanmatsu implementation exists; it does,
//      in badge-bsp/stub/badge_bsp_device.c:50. We zero the whole CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE
//      block anyway because the block is ours to hand back clean, but that is belt and braces.
//   2. the launcher's autostart entry: NVS `app_fav` / key `autostart`. It fires ONLY on a power-on or
//      JTAG reset (launcher main/main.c:587: `ESP_RST_POWERON || ESP_RST_JTAG`), so it cannot bring us back
//      after our own `esp_restart()` (SW_CPU_RESET). It matters for the OTHER case: the device is power
//      cycled while our app was the last thing running.
// Measured in S501, because S500 claimed the app comes back: it does not. 75 s of launcher console after a
// reset with zero app starts, and a second Esc inside the S500 capture behaved the same way (the one app
// boot in that capture lost its ROM header, i.e. the port was re-opened, so it was not the launcher).
static constexpr const char* kOurSlug = "om-lite";

static void clearLauncherAutostart() {
    static bool done = false;
    if (done) return;   // the launcher cannot change the value while we run: once per boot is enough
    nvs_handle_t h;
    if (nvs_open("app_fav", NVS_READWRITE, &h) != ESP_OK) {
        // NOT marked done: if this was the startup call, the exit path tries again rather than staying silent.
        ESP_LOGW(TAG, "launcher autostart: app_fav unreadable, left alone");
        return;
    }
    char      slug[32] = {0};
    size_t    len      = sizeof(slug);
    esp_err_t r        = nvs_get_str(h, "autostart", slug, &len);
    if (r == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "launcher autostart: not set");
    } else if (r != ESP_OK) {
        // INVALID_LENGTH (a slug longer than 31 chars) or something else: say so, touch nothing.
        ESP_LOGW(TAG, "launcher autostart: unreadable (%s), left alone", esp_err_to_name(r));
    } else if (strcmp(slug, kOurSlug) == 0) {
        // "Always boot to the menu" (Filip, S499) is about OUR app not autostarting itself.
        if (nvs_erase_key(h, "autostart") == ESP_OK && nvs_commit(h) == ESP_OK)
            ESP_LOGI(TAG, "launcher autostart pointed at us (%s): cleared", kOurSlug);
        else
            ESP_LOGW(TAG, "launcher autostart pointed at us but could not be cleared");
    } else {
        // It is the user's own choice, made in the stock launcher (F3 + FUNCTION toggles it, apps.c:573-577);
        // erasing it here would silently undo a setting that belongs to him.
        ESP_LOGI(TAG, "launcher autostart: \"%s\" is not us, left alone", slug);
    }
    nvs_close(h);
    done = true;
}

// ---- S516/EST-480: "Wi-Fi at boot" (General) ------------------------------------------------------------
// The stock launcher connects Wi-Fi at boot ONLY when NVS "system"/"ntp" (u8) is 1; a missing key reads as
// off (tanmatsu-launcher @ 3ceac92, main/main.c:187 and main/ntp.c:22-49 — the ticket's citation; the source
// is not mounted in this sandbox). That key is the LAUNCHER'S: we open that one namespace and touch that one
// key, and only to make it say 0 or 1. OUR choice is "mcset"/"wifiboot" (u8), next to the other General
// settings, and the Settings row reads THAT, never system/ntp. The decisions are core/wifi_boot.h
// (host-tested); everything here is only the NVS plumbing and the one log line per start.

bool wifiBootReadStored(tm::wifiboot::Mode* out) {
    if (out != nullptr) *out = tm::wifiboot::kDefaultMode;
    nvs_handle_t    h;
    const esp_err_t o = nvs_open(tm::wifiboot::kNamespace, NVS_READONLY, &h);
    if (o == ESP_ERR_NVS_NOT_FOUND) return true;   // no namespace = no choice stored = the default, Off
    if (o != ESP_OK) return false;
    uint8_t         v = 0;
    const esp_err_t r = nvs_get_u8(h, tm::wifiboot::kKey, &v);
    nvs_close(h);
    if (r == ESP_ERR_NVS_NOT_FOUND) return true;   // no choice stored = the default, Off
    if (r != ESP_OK) return false;
    if (out != nullptr) *out = tm::wifiboot::modeFromStored(v);
    return true;
}

bool wifiBootWriteStored(tm::wifiboot::Mode m) {
    nvs_handle_t h;
    if (nvs_open(tm::wifiboot::kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, tm::wifiboot::kKey, tm::wifiboot::storedFromMode(m));
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK;
}

// ---- S552-L: screen auto-off's one NVS byte (mcset/autooff) ---------------------------------------------
// The rules (choices, default Off, write only on a real change) are core/screen_idle.h; this is only the
// NVS plumbing next to the other General device settings. A missing key is Off, so an existing device
// changes no NVS byte until the user picks a time.
bool screenIdlePrefRead(void* ctx, const char* key, uint8_t fallback, uint8_t& out) {
    (void)ctx;
    nvs_handle_t    h;
    const esp_err_t o = nvs_open(om::kIdlePrefNamespace, NVS_READONLY, &h);
    if (o != ESP_OK) {
        out = fallback;
        return false;
    }
    uint8_t v = fallback;
    const esp_err_t r = nvs_get_u8(h, key, &v);
    nvs_close(h);
    if (r != ESP_OK) return false;
    out = v;
    return true;
}

bool screenIdlePrefWrite(void* ctx, const char* key, uint8_t value) {
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(om::kIdlePrefNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, key, value);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK;
}

// The launcher's key. present=false covers NOT_FOUND: the launcher already reads a missing key as off, so
// that is a SUCCESSFUL read. A failed OPEN/read is false — "not visible", never silently "off".
bool launcherNtpRead(bool* present, uint8_t* value) {
    if (present != nullptr) *present = false;
    if (value != nullptr) *value = 0;
    nvs_handle_t    h;
    const esp_err_t o = nvs_open(tm::wifiboot::kLauncherNamespace, NVS_READONLY, &h);
    if (o == ESP_ERR_NVS_NOT_FOUND) return true;   // no namespace = no key = off for the launcher
    if (o != ESP_OK) return false;
    uint8_t         v = 0;
    const esp_err_t r = nvs_get_u8(h, tm::wifiboot::kLauncherKey, &v);
    nvs_close(h);
    if (r == ESP_ERR_NVS_NOT_FOUND) return true;
    if (r != ESP_OK) return false;
    if (present != nullptr) *present = true;
    if (value != nullptr) *value = v;
    return true;
}

bool launcherNtpWrite(uint8_t v) {
    nvs_handle_t h;
    if (nvs_open(tm::wifiboot::kLauncherNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, tm::wifiboot::kLauncherKey, v);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK;
}

// Nothing = no write handle at all (the ticket's "write only on a difference").
bool wifiBootApply(tm::wifiboot::NtpWrite w) {
    if (w == tm::wifiboot::NtpWrite::Nothing) return true;
    return launcherNtpWrite(tm::wifiboot::ntpValue(w));
}

// Called once at EVERY start of OM Lite, right after nvs_flash_init. ONE line either way; a read failure says
// so instead of pretending the key was off.
void wifiBootAtStart() {
    tm::wifiboot::Mode mode = tm::wifiboot::kDefaultMode;
    if (!wifiBootReadStored(&mode)) ESP_LOGW(TAG, "wifi-at-boot: our setting unreadable, using Off");
    bool    present = false;
    uint8_t ntp     = 0;
    if (!launcherNtpRead(&present, &ntp)) {
        ESP_LOGW(TAG, "wifi-at-boot: system/ntp unreadable, left alone");
        return;
    }
    const tm::wifiboot::NtpWrite w = tm::wifiboot::startAction(mode, present, ntp);
    if (w == tm::wifiboot::NtpWrite::Nothing) {
        if (mode == tm::wifiboot::Mode::On)
            ESP_LOGI(TAG, "wifi-at-boot: on; system/ntp %s", present ? "left as it is" : "absent, left absent");
        else
            ESP_LOGI(TAG, "wifi-at-boot: off; system/ntp %s — no write",
                     present ? "already 0" : "absent (reads as off)");
        return;
    }
    if (launcherNtpWrite(tm::wifiboot::ntpValue(w)))
        ESP_LOGI(TAG, "wifi-at-boot: off; system/ntp was %u, wrote 0", (unsigned)ntp);
    else
        ESP_LOGW(TAG, "wifi-at-boot: off; writing system/ntp=0 FAILED");
}

// A fresh C6 for whoever boots next (WadaMesh variants/tanmatsu main.cpp:326-338): without this,
// attaching to a C6 still in the previous owner's state wedges esp-hosted and ends in a crash or a P4
// reboot loop — which is exactly what the launcher did after our first exit (assert in xQueueGenericSend
// right after its own display init, black screen). Called at startup AND before leaving.
static void powerCycleC6() {
    tanmatsu_coprocessor_handle_t cph = nullptr;
    if (bsp_tanmatsu_coprocessor_get_handle(&cph) == ESP_OK && cph != nullptr) {
        tanmatsu_coprocessor_radio_disable(cph);
        vTaskDelay(pdMS_TO_TICKS(150));
        tanmatsu_coprocessor_radio_enable_application(cph);   // boot the C6 into its esp-hosted slave fw
        vTaskDelay(pdMS_TO_TICKS(600));                       // let it come up before anyone attaches
        ESP_LOGI(TAG, "C6 power-cycled through the CH32");
    } else {
        ESP_LOGW(TAG, "no coprocessor handle: C6 not power-cycled");
    }
}

// ⚠️ A power cycle alone is NOT enough — it was the S500 bug (found on glass, v10): the radio's custom
// RPCs timed out twice for 5 s each (`rpc_core: Timeout waiting for Resp for [0x184](Req_CustomRpc)`) and
// `set_config failed: ESP_FAIL`, right after this cycle, with `Tanmatsu coprocessor: Communication fault`
// logged in the same millisecond.
//
// Why: esp-hosted is brought up by a CONSTRUCTOR before app_main, so the host<->C6 link is already
// established when we power the C6 off. Cycling it invalidates that link; the transport has to be
// re-attached. The reference does exactly this and says so (WadaMesh tanmatsu/main/main.cpp:295-300 +
// 326-340: after the cycle, `hostedConnectC6()` — 4 tries, 250 ms apart — "must precede radio_init").
//
// Returns true only if the C6 answered, so the caller can say so instead of failing later in the radio.
static bool hostedConnectC6() {
    int rc = -1;
    for (int i = 0; i < 4 && rc != 0; i++) {
        rc = esp_hosted_connect_to_slave();
        if (rc != 0) {
            ESP_LOGW(TAG, "C6 hosted attach try %d -> %d", i + 1, rc);
            vTaskDelay(pdMS_TO_TICKS(250));
        }
    }
    ESP_LOGI(TAG, "C6 hosted link: %s", rc == 0 ? "UP" : "FAILED");
    return rc == 0;
}

// ---- S515/EST-461: the power button = screen off (the DECISION is core/screen_power.h) ---------------------
// This trio is the only BSP work: remember both brightnesses, set both to 0, restore them. The loop decides
// WHEN (press edge, key wake) and skips the panel blit while the state says OFF.
om::ui::ScreenPower g_screen_power;
uint8_t             g_disp_bright = 100;   // the USER step (10..100); mapped to PWM on every panel call
uint8_t             g_kbd_bright  = 100;   // …and the keyboard backlight
// S552-L: the screen auto-off timer and its saved choice (core/screen_idle.h). Default Off; the loop calls
// step() and routes "sleep now" through the SAME screenLightsOff()/ScreenPower dark state as the power key.
om::ScreenIdle      g_screen_idle;
om::ScreenIdlePrefs g_screen_idle_prefs;

// S516/EST-478: the volume keys' ~6/s ceiling. One press is one step; the BSP currently sends one edge per
// press (its key-repeat thread is commented out), so this only guards a future repeat.
tm::volume::StepGate g_vol_gate;
// S552-H: Ctrl + volume steps screen brightness with the same ~6/s ceiling; a separate gate so a volume
// press and a brightness press never swallow each other.
tm::volume::StepGate g_bright_gate;
// S552-H: Ctrl is tracked from the scancode stream because the Tanmatsu BSP's Volume Down event (a GPIO
// interrupt) hardcodes modifiers = 0 (badge_bsp_input.c:61); see trackCtrlModifier() in the loop.
bool g_ctrl_held = false;

// S516/EST-478: the Settings frame lives in app_main, but the module's own-key hook is a captureless
// function pointer (Module::onTop). This pointer is set once, right after the frame is constructed, so the
// diamond can return to the Settings root through the core's route as well as through the shell's branch.
tm::SettingsFrame* g_settings_frame = nullptr;

void screenLightsOff() {
    uint8_t k = 100;
    if (bsp_input_get_backlight_brightness(&k) != ESP_OK) k = 100;
    // A second press before the first restore must not remember 0 as "the" brightness.
    if (k > 0) g_kbd_bright = k;
    // S526 rB: the display is NOT read back. Its curve is coarse at the low end (2 % -> raw 5 -> read back
    // 1 %), so g_disp_bright stays the USER step and screenLightsOn() maps it through the table again.
    bsp_display_set_backlight_brightness(0);
    bsp_input_set_backlight_brightness(0);
}

void screenLightsOn() {
    // S526 rB: the wake restore goes through the SAME PWM table as every other display call.
    bsp_display_set_backlight_brightness(tm::bright::pwmPercent(g_disp_bright));
    bsp_input_set_backlight_brightness(g_kbd_bright);
}

static void leaveToLauncher() {
    // S552-P: the long goodbye "Power down" is queued AFTER the save/unmount and the frame blit, not first.
    // The ESC power-off "weird bloob" investigation found two ways the old order hurt the phrase: the
    // amplifier was cut before the DMA ring had played the phrase's tail (fixed in audio_out.cpp), and the
    // storage flush/unmount ran while the phrase played (flash cache stalls can starve the audio task).
    // With the sound queued here, the 2.5 s frame hold below covers the whole 0.4 s phrase, and it still
    // plays on the P4's I2S, unaffected by the C6 cycle that follows.
    // S515/EST-468: hand the LEDs back BEFORE the handover, like the backlight: all dark, then automatic mode,
    // so the launcher's Wi-Fi/power indicators are not left dim or off.
    om::led::restoreAutomatic();
    // S525 r6: the chosen brightness is already on the panel; persist a step that is still inside its 2 s
    // coalescing window. Nothing here forces 100 — the launcher inherits what the user chose.
    om::brightstore::flush();
    om::msgsizestore::flush();
    om::soundstore::flush();   // S556 D-B5: a volume change still inside its 2 s window is saved before the restart
    // S515/EST-461: the launcher must never start DARK. Esc with the screen off is a wake as well as an exit.
    if (g_screen_power.off) {
        g_screen_power.off = false;
        screenLightsOn();
        ESP_LOGI(TAG, "[screen] on (launcher)");
    }
    // S515/EST-464: flush radio.bin and the SD archive past their floors, then unmount /int — the launcher mounts
    // locfd again on the other side of the restart, and it must not find a second writer or a busy mount.
    om::mc::flushSeenPoints(true);   // S530 P8: the last seen point before the handover
    om::mc::nodeStorageShutdown();
#if CONFIG_BOOTLOADER_RESERVE_RTC_MEM
    if (rtc_retain_mem_t* mem = bootloader_common_get_rtc_retain_mem()) {
        memset(mem->custom, 0, sizeof(mem->custom));
        ESP_LOGI(TAG, "cleared the AppFS boot-select (%u bytes of RTC-retained custom)",
                 (unsigned)sizeof(mem->custom));
    }
#endif
    clearLauncherAutostart();
    // NOTE (S503 step 6 slice 1): there is no `sync()` on this target, and a clean unmount needs the sdmmc card
    // handle that bsp_storage_mount_advanced() keeps to itself, so the FAT is still left with its dirty bit set.
    // No written DATA is at risk: every path on the card (history) opens, writes, fflushes and closes per record.
    // Closing this properly is the next slice: an unmount wrapper in the BSP, or mounting through the IDF ourselves.
    // Say it FIRST, then do the slow work underneath the words. Measured on glass (S501): with the C6
    // cycle in front, Esc left ~950 ms of frozen app page and the message flashed past unread, which is
    // exactly the "it just restarts / it died" reading this frame exists to kill.
    // The black frame at the end is NOT decoration: it is the settled state that cured the launcher's black
    // screen after our first exit (S499), so it stays the last thing on the glass.
    g_screen.clear(kBg);
    drawTextCentred(g_screen, Face::Row, kTmW / 2, 236, "Back to the menu", kInk);
    drawTextCentred(g_screen, Face::Body, kTmW / 2, 268, "The device restarts to switch apps.", kDim);
    // S526 (Filip: "no 'fish' on the restart screen?"): the same farewell as the power-off frame, same place.
    drawTextCentred(g_screen, Face::Body, kTmW / 2, 300, "So long, and thanks for all the fish.", kAcc);
    // S556 A-B6 / F1b: Esc-to-launcher drops whatever the outbox / TX queue still holds and abandons any
    // unconfirmed DM; say both plainly on this same goodbye screen. Never claim anything was sent.
    const int unsent      = om::mc::unsentMessageCount();
    const int unconfirmed = om::mc::unconfirmedDmCount();
    if (unsent > 0 || unconfirmed > 0) {
        char line[64];
        om::mc::unsentMessageText(line, sizeof(line), unsent, unconfirmed);
        drawTextCentred(g_screen, Face::Body, kTmW / 2, 332, line, kWarn);
        ESP_LOGW(TAG, "back-to-the-menu: %s", line);
    }
    const bool    shown       = g_screen.present();
    const int64_t t_blit_us   = esp_timer_get_time();
    // S552-P: the long goodbye is queued now that every storage write is done and the words are on the glass.
    const uint32_t goodbye_ms = om::audioout::playShutdownDusk();
    const int64_t  t_sound_us = esp_timer_get_time();
    ESP_LOGI(TAG, "back-to-the-menu frame drawn (panel blit %s), goodbye sound %lu ms", shown ? "ok" : "REFUSED",
             (unsigned long)goodbye_ms);
    powerCycleC6();          // hand the launcher a C6 it can attach to; the message stays on screen
    // S501: long enough to read (600 ms was missed on glass); S526: 2.5 s from the blit, the C6 cycle included.
    // S552-P: and never hand over before the phrase length + amplifier settle + margin, even if the frame
    // hold was consumed by a slow C6 cycle or a slow earlier save.
    constexpr uint32_t kRebootFrameMs = 2500;
    const uint32_t     spent_ms       = (uint32_t)((esp_timer_get_time() - t_blit_us) / 1000);
    if (spent_ms < kRebootFrameMs) vTaskDelay(pdMS_TO_TICKS(kRebootFrameMs - spent_ms));
    if (goodbye_ms > 0) {
        const uint32_t want_sound_ms = goodbye_ms + om::audioout::kAmpSettleMs + om::audioout::kPhraseMarginMs;
        const uint32_t since_sound_ms = (uint32_t)((esp_timer_get_time() - t_sound_us) / 1000);
        if (since_sound_ms < want_sound_ms) vTaskDelay(pdMS_TO_TICKS(want_sound_ms - since_sound_ms));
    }
    ESP_LOGI(TAG, "back-to-the-menu frame held %lu ms (want %lu)",
             (unsigned long)((esp_timer_get_time() - t_blit_us) / 1000), (unsigned long)kRebootFrameMs);
    g_screen.clear(0x0000);
    g_screen.present();
    vTaskDelay(pdMS_TO_TICKS(150));
    esp_restart();
}

// --------------------------------------------------------------------------------------------- modules
// OM Lite is a real module in the core, so Start/Stop is not a fake. Step 3a gives it the radio for real:
// start() takes the Radio lease and brings the SX1262 up through the C6, stop() puts it back to standby
// and frees what start() took.
//
// ⚠️ Honesty about "Stop frees everything": the core's allocator only sees what WE ask it for. The FreeRTOS
// task stack below is allocated by the kernel and is not in that count — so a flat allocator is not the
// same as a flat heap. Step 4 should put the stack under the allocator or measure the heap directly.
void*        g_om_block  = nullptr;   // what start() asked for; stop() must return exactly this
TaskHandle_t g_radio_task = nullptr;
// S552 M3b: cooperative stop for the radio task. The task checks this at loop boundaries (never inside
// onPacket/StoreLock) and exits itself; omStop waits a bounded time instead of calling vTaskDelete.
tm::CoopStop g_radio_stop;

// S529: the name the page SHOWS for a repeater row: its advertised name, or the 3-byte hex prefix when it has
// none. DISPLAY ONLY -- it is never a lookup key (that is the P fix: one string namespace let an advert named
// like another repeater's hex reach that repeater's login).
void rptrRememberName(const om::rptr::Found& f, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    if (f.name[0] != '\0')
        snprintf(out, cap, "%s", f.name);
    else
        snprintf(out, cap, "%02x%02x%02x", f.prefix[0], f.prefix[1], f.prefix[2]);
}

// S529 P: the ONE remembered-login reader for RPTR Enter, RPTR 'r' and Map › Manage. A row finds a record ONLY
// by an exact 32-byte key match; a row without the full key finds nothing (it cannot log in either). No name
// lookup, no hex fallback. Never logs. `pw` may be null for the "is there one?" readers.
bool rptrRememberedLogin(const om::rptr::Found& f, char* pw, size_t pwCap) {
    if (pw != nullptr && pwCap > 0) pw[0] = '\0';
    if (f.keyLen < om::rptr::kPubKeyBytes) return false;
    if (!om::rptrlink::hasRememberedKey(f.key)) return false;
    if (pw == nullptr || pwCap == 0) return true;
    return om::rptrlink::passwordForKey(f.key, pw, pwCap);
}

// Listen for packets and put a beacon on the air every 10 s. Step 3a's whole purpose is to prove this path:
// RX is proven by real mesh traffic appearing with a plausible RSSI/SNR, TX by the C6 ACKing the send.
// S552 M3b: the loop is cooperative — g_radio_stop is checked at loop boundaries only, never inside
// onPacket()/StoreLock, so Stop can wait for the task to finish and exit itself.
void radioTask(void*) {
    uint8_t buf[256];
    while (!g_radio_stop.shouldExit()) {
        int rssi   = -127;
        int snr    = 0;
        int signal = 0;   // S524: the packet's SIGNAL RSSI in dBm, 0 = unknown
        // The radio is the mesh's now: nothing is transmitted on a timer any more. Step 3a's 11-byte beacon
        // was proof that the chip could send, but no peer can decode it (it is not a MeshCore packet), so a
        // periodic beacon would just be noise on the channel. Sending happens on request (sendText).
        // S534: a Settings change asks the radio task for a reconfigure; this is the one owner of the SX1262
        // RPCs, so pushConfig + RX happen here, never on the main task.
        om::radiosettings::serviceApply();
        if (g_radio_stop.shouldExit()) break;
        om::mc::serviceRequests();   // the radio task is the only writer: build, sign, transmit here
        if (g_radio_stop.shouldExit()) break;
        const int n = om::radio::poll(buf, sizeof(buf), &rssi, &snr, 250, &signal);
        if (g_radio_stop.shouldExit()) break;
        if (n > 0) om::mc::onPacket(buf, (size_t)n, rssi, snr, signal);
        // S556 D-B7: the radio task no longer polls the battery. g_batt has ONE writer (the main task's 2 s
        // poll below), so the struct is never seen zeroed mid-read and bsp_power_get_battery_information() is
        // never re-entered from two tasks at once.
    }
    g_radio_stop.exited();   // S552 M3b: omStop may now finish the stop
    vTaskDelete(nullptr);
}

bool omStart(tm::Core& core) {
    if (g_radio_stop.running) {
        ESP_LOGE(TAG, "OM Lite: previous radio task is still running; refusing to start a second one");
        return false;
    }
    g_om_block = core.alloc().alloc("om-lite", 4096);
    if (g_om_block == nullptr) return false;
    // A radio fault is reported, not fatal: the module's screens must still come up (step 4) and the
    // status bar shows "radio FAIL" instead of pretending.
    // S534: the plan is the user's current setting (migrated values on an old install: exactly kSloPlan).
    const bool radio_ok = om::radio::begin(om::radiosettings::plan());
    // S552 K4: even a failed radio start loads the channels/identity and reports the fault; the old
    // failure branch skipped mc::begin/rptrlink::begin and only logged a warning.
    om::mc::begin();   // step 3b slice 2: load the channel table (NVS) before any packet arrives
    om::rptrlink::begin();   // S514/EST-453: remembered repeater passwords (NVS "mcrp")
    if (radio_ok) {
        // 12 KiB, not 4: this task now verifies Ed25519 signatures (an incoming advert), and 4 KB panicked
        // with a stack protection fault the first time our own advert came back (S501). The task logs its
        // own low-water mark after the work, so the number is measured rather than assumed.
        g_radio_stop.begin();
        g_radio_task = nullptr;
        if (xTaskCreate(radioTask, "om-radio", 12288, nullptr, 5, &g_radio_task) != pdPASS) {
            g_radio_task = nullptr;
            g_radio_stop.exited();
            ESP_LOGE(TAG, "OM Lite: radio task could not be created");
        }
    } else {
        ESP_LOGE(TAG, "OM Lite started WITHOUT the LoRa radio: %s", om::radio::statusText());
        om::ui::noticeSet("LoRa radio failed to start", 5000);
    }
    return true;
}
void omStop(tm::Core& core) {
    // S552 M3b: cooperative stop. The radio task may be inside onPacket() holding the recursive store mutex;
    // vTaskDelete there would leave the mutex owned by a dead task and deadlock the next StoreLock. Raise the
    // flag, let the task finish its bounded step and exit itself, and wait at most 5 s.
    if (g_radio_stop.running) {
        g_radio_stop.request();
        const bool stopped = tm::coopStopWait(
            5000, []() { return g_radio_stop.stopped(); },
            [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); },
            []() { return (uint32_t)(esp_timer_get_time() / 1000); });
        if (!stopped) {
            ESP_LOGE(TAG, "OM Lite: radio task did not stop within 5 s; leaving the radio and its lock alone");
            return;   // omStart refuses while it still runs; never vTaskDelete it here
        }
        g_radio_task = nullptr;
    }
    // S556 A-B6 / F1b: Stop drops the queue and outbox (quiesce) and abandons unconfirmed DMs, so count both
    // what is about to be lost and show it in the same notice slot the rest of the app uses. Nothing here
    // claims a message was sent.
    const int unsent      = om::mc::unsentMessageCount();
    const int unconfirmed = om::mc::unconfirmedDmCount();
    om::mc::quiesce();   // S552 M3b: stop/quiesce the persist task and drop unsent session work
    if (unsent > 0 || unconfirmed > 0) {
        char msg[64];
        om::mc::unsentMessageText(msg, sizeof(msg), unsent, unconfirmed);
        om::ui::noticeSet(msg, 4000);
        ESP_LOGW(TAG, "OM Lite stopped: %s", msg);
    }
    om::radio::end();
    if (g_om_block != nullptr) {
        core.alloc().release("om-lite", g_om_block);
        g_om_block = nullptr;
    }
}

// ---- Settings as data (S514/EST-448) -----------------------------------------------------------
// General is the CORE's tab: these rows are the shell's own, and every value getter reads its real source
// on each draw (NVS node name, mcid/advint, core/radio_plan, time_source, sdhistory, mc_store, the heap).
// Nothing here is a stored-for-display copy.
enum : uint16_t {
    kSetRowName = 1,
    kSetRowAdvertNow,
    kSetRowAdvertInterval,
    kSetRowAdvertShare,   // S526 rC: ADVERT › "Share my position" (NVS mcid/advpos, same namespace as advint)
    // S514/EST-450: the SOUND section. Event rows carry kSetRowSoundEventBase + the Event value, so
    // the row id can never be mistaken for one of the three rows above.
    kSetRowSoundMaster = 10,
    kSetRowSoundVolume,
    kSetRowSoundEvenOut,   // S528 rD: stored in the v2 sound blob, default On
    kSetRowSoundWelcome,   // S551-G: stored in the v3 sound blob, default On
    kSetRowSoundEventBase = 20,
    // S516/EST-477: the LED section. Power/Radio are switches; the message LED is the system's LED 3, so
    // its row is the COLOUR (the old "Message LED 1-6" picker is gone).
    kSetRowPowerLed = 30,
    kSetRowRadioLed,
    kSetRowMessageColour,
    // S516/EST-480: the WI-FI section. One row: our own stored choice, never the launcher's system/ntp.
    kSetRowWifiBoot = 40,
    // S525 r6: the SCREEN BRIGHTNESS row, directly under Volume (its own id, so no row can be mistaken).
    kSetRowScreenBright = 50,
    // S552-L: Settings › General › DEVICE › Screen auto-off (Off / 30 s / 1 min / 2 min / 5 min / 10 min).
    kSetRowScreenAutoOff,
    // S534 round S: General › RADIO and the Time zone row. Their own range, clear of the sound event ids.
    kSetRowRadioPreset = 60,
    kSetRowTxPower,
    kSetRowPathHash,
    kSetRowTimeZone,
    // S535 round U: the editable RADIO rows and the two staged-change actions.
    kSetRowRadioFreq,
    kSetRowRadioBandwidth,
    kSetRowRadioSpreading,
    kSetRowRadioCoding,
    kSetRowRadioApply,
    kSetRowRadioDiscard,
    // S552 K8: the Keys & shortcuts list in General › DEVICE.
    kSetRowKeysHelp = 70,
};

// S535 round U: everything staged here is RAM only. Nothing touches NVS or the radio until Apply.
tm::RadioStaged g_radio_staged;
bool            g_radio_freq_edit = false;   // the shared text page is open on Frequency
enum class RadioPickKind : uint8_t { None = 0, Bandwidth, Spreading, Coding, TxPower, PathHash,
                                     GpsPosition, GpsSource, GpsRx, GpsTx, GpsBaud };

// S535 round V: the GPS row ids. Two ranges so no id can collide with a radio row, a sound event or a MAP pack.
enum : uint16_t {
    kMapRowPosSource = 83,   // MAP › Position source (Picked / GPS). S535 v146: was 23 = a SOUND event id (20..26)
    kGpsRowSource    = 400,  // GPS › Source (Off / UART / USB)
    kGpsRowRx,
    kGpsRowTx,
    kGpsRowBaud,
    kGpsRowStatus,
    kGpsRowPosition,
    kGpsRowLastFix,
    kGpsRowClock,
};

inline bool isGpsPick(RadioPickKind k) {
    return k == RadioPickKind::GpsPosition || k == RadioPickKind::GpsSource ||
           k == RadioPickKind::GpsRx || k == RadioPickKind::GpsTx || k == RadioPickKind::GpsBaud;
}
RadioPickKind g_radio_pick_kind   = RadioPickKind::None;
int           g_radio_pick_focus  = 0;
int           g_radio_pick_scroll = 0;
constexpr uint16_t kRadioPickCustomId = 0xFFFF;
tm::SettingRow g_radio_pick_rows[33];
int            g_radio_pick_count = 0;

static char gset_name[32], gset_pub[32], gset_adv[8], gset_freq[24], gset_bw[16];
static char gset_sf[12], gset_cr[12], gset_tx[12], gset_hash[8];
static char gset_time[48], gset_sd[48], gset_contacts[24], gset_ver[12], gset_heap[24], gset_psram[24];

const char* gsetName(tm::Core&) {
    snprintf(gset_name, sizeof(gset_name), "%s", om::mc::nodeName());
    return gset_name;
}
const char* gsetPublicKey(tm::Core&) {
    snprintf(gset_pub, sizeof(gset_pub), "%s", om::mc::publicKeyHex());
    return gset_pub;
}
const char* gsetAdvert(tm::Core&) {
    snprintf(gset_adv, sizeof(gset_adv), "%s",
             tm::advertIntervalLabel(tm::advertIntervalFromSeconds(om::mc::advertIntervalSeconds())));
    return gset_adv;
}
// S535 U: the live plan with the RAM-only staged fields applied. Every RADIO getter reads THIS, so a
// staged value is visible while the radio still has the old one; Apply is the only path to NVS.
const tm::RadioPlan radioShownPlan() {
    return tm::radioPlanApplyStaged(om::radiosettings::plan(), g_radio_staged);
}
bool gsetFrequencyGold(tm::Core&) {
    const tm::RadioPlan live = om::radiosettings::plan();
    return g_radio_staged.freq_set && g_radio_staged.freq_hz != live.freq_hz;
}
bool gsetBandwidthGold(tm::Core&) {
    const tm::RadioPlan live = om::radiosettings::plan();
    return g_radio_staged.bw_set && g_radio_staged.bw_khz != live.bw_khz;
}
bool gsetSpreadingGold(tm::Core&) {
    const tm::RadioPlan live = om::radiosettings::plan();
    return g_radio_staged.sf_set && g_radio_staged.sf != live.sf;
}
bool gsetCodingGold(tm::Core&) {
    const tm::RadioPlan live = om::radiosettings::plan();
    return g_radio_staged.cr_set && g_radio_staged.cr != live.cr;
}
const char* gsetFrequency(tm::Core&) {
    snprintf(gset_freq, sizeof(gset_freq), "%.3f MHz", (double)radioShownPlan().freq_hz / 1000000.0);
    return gset_freq;
}
const char* gsetBandwidth(tm::Core&) {
    // bw_khz is the chip's integer step: 62 means 62.5 kHz (see core/radio_plan.h).
    tm::radioBwValueLabel(radioShownPlan().bw_khz, gset_bw, sizeof(gset_bw));
    return gset_bw;
}
const char* gsetSpreading(tm::Core&) {
    snprintf(gset_sf, sizeof(gset_sf), "SF %u", (unsigned)radioShownPlan().sf);
    return gset_sf;
}
const char* gsetCoding(tm::Core&) {
    snprintf(gset_cr, sizeof(gset_cr), "4/%u", (unsigned)radioShownPlan().cr);
    return gset_cr;
}
const char* gsetTxPower(tm::Core&) {
    snprintf(gset_tx, sizeof(gset_tx), "%d dBm", (int)om::radiosettings::txPower());
    return gset_tx;
}
const char* gsetPathHash(tm::Core&) {
    snprintf(gset_hash, sizeof(gset_hash), "%u B", (unsigned)om::radiosettings::pathHash());
    return gset_hash;
}
// S534/S535: the stored title while the values still match; with anything staged, an EXACT match of
// the resulting plan, else "Custom". The owner's own plan is EU/UK (Narrow).
const char* gsetRegion(tm::Core&) {
    static char buf[40];
    tm::radioStagedPresetName(om::radiosettings::plan(), om::radiosettings::presetIndex(),
                              g_radio_staged, buf, sizeof(buf));
    return buf;
}
const char* gsetTimeZoneValue(tm::Core&) {
    return tm::kTimeZones[om::radiosettings::timeZoneIndex()].name;
}
const char* gsetTime(tm::Core&) {
    // S552 K5: the CURRENT source, not the boot label; updated when GPS or mesh adoption sets the clock.
    snprintf(gset_time, sizeof(gset_time), "%s · %s", om::time_source::hhmmss(),
             om::time_source::currentSource());
    return gset_time;
}
const char* gsetSd(tm::Core&) {
    if (g_sd_mounted)
        snprintf(gset_sd, sizeof(gset_sd), "mounted · history %s", om::sdhistory::ready() ? "on" : "off");
    else
        snprintf(gset_sd, sizeof(gset_sd), "not mounted · history off");
    return gset_sd;
}
const char* gsetContacts(tm::Core&) {
    size_t contact_count = 0;
    {
        om::mc::StoreLock l;
        contact_count = om::mc::contacts().count;
    }
    // S515/EST-463: "nodes / table", and the radio's own cap beside it (the Settings row is EST-464).
    snprintf(gset_contacts, sizeof(gset_contacts), "%u / %u", (unsigned)contact_count,
             (unsigned)om::mc::kMaxNodes);
    return gset_contacts;
}
const char* gsetVersion(tm::Core&) {
    snprintf(gset_ver, sizeof(gset_ver), "%s", tm::kAppVersion);
    return gset_ver;
}
const char* gsetHeap(tm::Core&) {
    const size_t bytes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (bytes >= 1024u * 1024u)
        snprintf(gset_heap, sizeof(gset_heap), "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else
        snprintf(gset_heap, sizeof(gset_heap), "%u KB", (unsigned)(bytes / 1024u));
    return gset_heap;
}
const char* gsetPsram(tm::Core&) {
    const size_t bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (bytes >= 1024u * 1024u)
        snprintf(gset_psram, sizeof(gset_psram), "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else
        snprintf(gset_psram, sizeof(gset_psram), "%u KB", (unsigned)(bytes / 1024u));
    return gset_psram;
}

// ---- S534 round S: the preset and time-zone pickers, as the same LIST rows every sub-page uses ---------
// The preset row's id IS the table index, so the picker cannot act on a title that moved. The description is
// the ticket's line; the CURRENT row is marked with a leading "* " (there is no second line per row in the
// shared renderer, and the mark must not hide the description). The current row is the user's CHOSEN index
// when its values still match, not merely the first row with those values (Australia: QLD vs SA, WA).
tm::SettingRow g_radio_preset_rows[tm::kRadioPresetCount];
bool            g_radio_preset_rows_built = false;

const char* radioPresetRowValue(tm::Core&, const tm::SettingRow& row) {
    static char buf[64];
    const int idx = (int)row.id;
    if (!tm::radioPresetIndexValid(idx)) return "";
    char desc[48];
    tm::radioPresetDescription(idx, desc, sizeof(desc));
    const int current =
        tm::radioPresetCurrent(om::radiosettings::presetIndex(), om::radiosettings::plan());
    snprintf(buf, sizeof(buf), "%s%s", current == idx ? "* " : "", desc);
    return buf;
}

const tm::SettingsSection* radioPresetSections(int* count) {
    if (!g_radio_preset_rows_built) {
        g_radio_preset_rows_built = true;
        for (int i = 0; i < tm::kRadioPresetCount; ++i) {
            g_radio_preset_rows[i] = tm::SettingRow(tm::SettingKind::Action, (uint16_t)i,
                                                    tm::kRadioPresets[i].title, "",
                                                    tm::RowValueFn(radioPresetRowValue));
        }
    }
    static tm::SettingsSection sec;
    sec = tm::SettingsSection("", g_radio_preset_rows, tm::kRadioPresetCount);
    if (count != nullptr) *count = 1;
    return &sec;
}

tm::SettingRow g_radio_tz_rows[tm::kTimeZoneCount];
bool            g_radio_tz_rows_built = false;

const char* radioTimeZoneRowValue(tm::Core&, const tm::SettingRow& row) {
    return ((int)row.id == om::radiosettings::timeZoneIndex()) ? "current" : "";
}

const tm::SettingsSection* radioTimeZoneSections(int* count) {
    if (!g_radio_tz_rows_built) {
        g_radio_tz_rows_built = true;
        for (int i = 0; i < tm::kTimeZoneCount; ++i) {
            g_radio_tz_rows[i] = tm::SettingRow(tm::SettingKind::Action, (uint16_t)i,
                                                tm::kTimeZones[i].name, "",
                                                tm::RowValueFn(radioTimeZoneRowValue));
        }
    }
    static tm::SettingsSection sec;
    sec = tm::SettingsSection("", g_radio_tz_rows, tm::kTimeZoneCount);
    if (count != nullptr) *count = 1;
    return &sec;
}

// ---- S535 U: ONE shared picker pop-up for bandwidth / spreading / coding / TX power / path hash --------
tm::RadioPick radioPickFromKind(RadioPickKind k) {
    switch (k) {
        case RadioPickKind::Bandwidth: return tm::RadioPick::Bandwidth;
        case RadioPickKind::Spreading: return tm::RadioPick::Spreading;
        case RadioPickKind::Coding:    return tm::RadioPick::Coding;
        case RadioPickKind::TxPower:   return tm::RadioPick::TxPower;
        case RadioPickKind::PathHash:  return tm::RadioPick::PathHash;
        default:                       return tm::RadioPick::Bandwidth;
    }
}

RadioPickKind radioPickKindForRow(uint16_t id) {
    switch (id) {
        case kSetRowRadioBandwidth: return RadioPickKind::Bandwidth;
        case kSetRowRadioSpreading: return RadioPickKind::Spreading;
        case kSetRowRadioCoding:    return RadioPickKind::Coding;
        case kSetRowTxPower:        return RadioPickKind::TxPower;
        case kSetRowPathHash:       return RadioPickKind::PathHash;
        case kMapRowPosSource:      return RadioPickKind::GpsPosition;
        case kGpsRowSource:         return RadioPickKind::GpsSource;
        case kGpsRowRx:             return RadioPickKind::GpsRx;
        case kGpsRowTx:             return RadioPickKind::GpsTx;
        case kGpsRowBaud:           return RadioPickKind::GpsBaud;
        default:                    return RadioPickKind::None;
    }
}

const char* radioPickRowHint(tm::Core&, const tm::SettingRow& row) {
    if (row.id == kRadioPickCustomId) return "stored value not in this list";
    int n = 0;
    const tm::RadioPickItem* items = tm::radioPickItems(radioPickFromKind(g_radio_pick_kind), &n);
    return row.id < (uint16_t)n ? items[row.id].hint : "";
}

// S535 round V: the SAME shared pop-up, for the four GPS choice rows and MAP › Position source. The values are
// Source Off / UART / USB; Picked / GPS; the 13 offered pins (7 CATT + 6 EXP; CATT pin 6/GPIO34 and the
// strapping/USB/SD/shared EXP pins are never in the table); and Auto / the five fixed rates. Auto is FIRST here;
// the detector's own try order is core/gps.h.
constexpr uint32_t kGpsBaudChoices[] = {0, 4800, 9600, 38400, 57600, 115200};
constexpr int      kGpsBaudChoiceCount = (int)(sizeof(kGpsBaudChoices) / sizeof(kGpsBaudChoices[0]));

int gpsPickCount(RadioPickKind k) {
    switch (k) {
        case RadioPickKind::GpsPosition: return 2;
        case RadioPickKind::GpsSource:   return 3;
        case RadioPickKind::GpsRx:
        case RadioPickKind::GpsTx:       return om::gps::kGpsPinCount;
        case RadioPickKind::GpsBaud:     return kGpsBaudChoiceCount;
        default:                         return 0;
    }
}

int gpsPickCurrent(RadioPickKind k) {
    const om::gpslink::Settings& g = om::gpslink::settings();
    switch (k) {
        case RadioPickKind::GpsPosition: return g.pos_choice ? 1 : 0;
        case RadioPickKind::GpsSource:   return (int)g.source;
        case RadioPickKind::GpsRx:
            for (int i = 0; i < om::gps::kGpsPinCount; ++i)
                if (om::gps::kGpsPins[i].gpio == g.rx_gpio) return i;
            return -1;
        case RadioPickKind::GpsTx:
            for (int i = 0; i < om::gps::kGpsPinCount; ++i)
                if (om::gps::kGpsPins[i].gpio == g.tx_gpio) return i;
            return -1;
        case RadioPickKind::GpsBaud:
            for (int i = 0; i < kGpsBaudChoiceCount; ++i)
                if (kGpsBaudChoices[i] == g.baud) return i;
            return -1;
        default: return -1;
    }
}

const char* gpsPickTitle(RadioPickKind k) {
    switch (k) {
        case RadioPickKind::GpsPosition: return "Position source";
        case RadioPickKind::GpsSource:   return "GPS source";
        case RadioPickKind::GpsRx:       return "GPS RX pin";
        case RadioPickKind::GpsTx:       return "GPS TX pin";
        case RadioPickKind::GpsBaud:     return "GPS baud";
        default:                         return "";
    }
}

const char* gpsPickLabel(RadioPickKind k, int i, char* out, size_t cap) {
    switch (k) {
        case RadioPickKind::GpsPosition: return i == 1 ? "GPS" : "Picked";
        case RadioPickKind::GpsSource:
            return i == 0 ? "Off" : (i == 1 ? "UART" : "USB");
        case RadioPickKind::GpsRx:
        case RadioPickKind::GpsTx: return om::gps::gpsPinLabel(i, out, cap);
        case RadioPickKind::GpsBaud:
            if (i == 0) return "Auto";
            snprintf(out, cap, "%u", (unsigned)kGpsBaudChoices[i]);
            return out;
        default: return "";
    }
}

const char* gpsPickHint(RadioPickKind k, int i) {
    switch (k) {
        case RadioPickKind::GpsPosition:
            return i == 1 ? "fresh fix; falls back to picked" : "stored on this device (default)";
        case RadioPickKind::GpsSource:
            return i == 0 ? "nothing initialised" : (i == 1 ? "UART1 on the chosen pins" : "host + VCP; power only here");
        case RadioPickKind::GpsRx:
        case RadioPickKind::GpsTx:
            if (i >= 0 && i < om::gps::kGpsPinCount) {
                const om::gps::GpsPin& p = om::gps::kGpsPins[i];
                if (p.i2c) return "CATT I2C";
                if (strcmp(p.connector, "EXP") == 0) return "EXP pin, no restrictions";
            }
            return "normal GPIO; pin 6 never offered";
        case RadioPickKind::GpsBaud:
            return i == 0 ? "tries 9600, 38400, 115200, 4800, 57600" : "fixed rate";
        default: return "";
    }
}

const char* gpsPickRowHint(tm::Core&, const tm::SettingRow& row) {
    return gpsPickHint(g_radio_pick_kind, (int)row.id);
}

void buildGpsPickRows() {
    g_radio_pick_count = 0;
    const int n      = gpsPickCount(g_radio_pick_kind);
    const int cur    = gpsPickCurrent(g_radio_pick_kind);
    static char labels[om::gps::kGpsPinCount][40];
    for (int i = 0; i < n && i < om::gps::kGpsPinCount; ++i) {
        tm::SettingRow r;
        r.kind           = tm::SettingKind::Action;
        r.id             = (uint16_t)i;
        r.label          = gpsPickLabel(g_radio_pick_kind, i, labels[i], sizeof(labels[i]));
        r.value          = (i == cur) ? "current" : "";
        r.read_row_hint  = gpsPickRowHint;
        g_radio_pick_rows[g_radio_pick_count++] = r;
    }
}

bool gpsPickApply(RadioPickKind k, int i) {
    switch (k) {
        case RadioPickKind::GpsPosition: return om::gpslink::setPositionChoice(i == 1);
        case RadioPickKind::GpsSource:   return om::gpslink::setSource((uint8_t)i);
        case RadioPickKind::GpsRx:
            if (i < 0 || i >= om::gps::kGpsPinCount) return false;
            return om::gpslink::setRxPin(om::gps::kGpsPins[i].gpio);
        case RadioPickKind::GpsTx:
            if (i < 0 || i >= om::gps::kGpsPinCount) return false;
            return om::gpslink::setTxPin(om::gps::kGpsPins[i].gpio);
        case RadioPickKind::GpsBaud:
            if (i < 0 || i >= kGpsBaudChoiceCount) return false;
            return om::gpslink::setBaud(kGpsBaudChoices[i]);
        default: return false;
    }
}

void buildRadioPickRows() {
    g_radio_pick_count = 0;
    if (isGpsPick(g_radio_pick_kind)) {
        buildGpsPickRows();
        return;
    }
    int n = 0;
    const tm::RadioPickItem* items = tm::radioPickItems(radioPickFromKind(g_radio_pick_kind), &n);
    const tm::RadioPlan plan = radioShownPlan();
    const int current = tm::radioPickCurrentIndex(radioPickFromKind(g_radio_pick_kind), plan,
                                                  om::radiosettings::txPower(),
                                                  om::radiosettings::pathHash());
    static char custom_label[24];
    if (g_radio_pick_kind == RadioPickKind::Bandwidth && current < 0) {
        tm::radioBwValueLabel(plan.bw_khz, custom_label, sizeof(custom_label));
        tm::SettingRow r;
        r.kind = tm::SettingKind::Action;
        r.id = kRadioPickCustomId;
        r.label = custom_label;
        r.value = "(current)";
        r.read_row_hint = radioPickRowHint;
        g_radio_pick_rows[g_radio_pick_count++] = r;
    }
    for (int i = 0; i < n; ++i) {
        tm::SettingRow r;
        r.kind = tm::SettingKind::Action;
        r.id = (uint16_t)i;
        r.label = items[i].label;
        r.value = (i == current) ? "current" : "";
        r.read_row_hint = radioPickRowHint;
        g_radio_pick_rows[g_radio_pick_count++] = r;
    }
}

void openRadioPicker(RadioPickKind kind) {
    g_radio_pick_kind = kind;
    g_radio_pick_scroll = 0;
    buildRadioPickRows();
    if (isGpsPick(kind)) {
        int focus = gpsPickCurrent(kind);
        if (focus < 0) focus = 0;
        if (focus >= g_radio_pick_count) focus = g_radio_pick_count > 0 ? g_radio_pick_count - 1 : 0;
        g_radio_pick_focus = focus;
        constexpr int kPickerRowH = 28;
        constexpr int kPickerBodyH = 286;
        if ((focus + 1) * kPickerRowH > kPickerBodyH)
            g_radio_pick_scroll = (focus + 1) * kPickerRowH - kPickerBodyH;
        return;
    }
    const tm::RadioPlan plan = radioShownPlan();
    const int current = tm::radioPickCurrentIndex(radioPickFromKind(kind), plan,
                                                  om::radiosettings::txPower(),
                                                  om::radiosettings::pathHash());
    int focus = 0;
    if (current < 0) {
        focus = (kind == RadioPickKind::Bandwidth) ? 0 : 0;   // the extra "(current)" row is first
    } else {
        focus = current + ((kind == RadioPickKind::Bandwidth && current >= 0 && g_radio_pick_rows[0].id == kRadioPickCustomId) ? 1 : 0);
    }
    if (focus < 0) focus = 0;
    if (focus >= g_radio_pick_count) focus = g_radio_pick_count > 0 ? g_radio_pick_count - 1 : 0;
    g_radio_pick_focus = focus;
    constexpr int kPickerRowH = 28;
    constexpr int kPickerBodyH = 286;
    g_radio_pick_scroll = 0;
    if ((focus + 1) * kPickerRowH > kPickerBodyH)
        g_radio_pick_scroll = (focus + 1) * kPickerRowH - kPickerBodyH;
}

// TX power is still a stepper too: '+'/'=' and Right step up; '-' and Left step down. It stays in
// -9..22 and is its own setting, so no preset ever moves it. Enter opens the shared picker.

void adjustTxPower(int delta) {
    int v = (int)om::radiosettings::txPower() + delta;
    if (v < -9) v = -9;
    if (v > 22) v = 22;
    if (!om::radiosettings::setTxPower(v)) om::ui::noticeSet("TX power not saved", 3000);
}

// The General rows that change something. The frame only REPORTS the row; these handlers are what
// actually touch the store, so a wrong row id can never silently write the wrong value.
void generalAdvertNow(tm::Core&, const tm::SettingRow&) {
    // S526 rC: "Advert now" stays a FLOOD (it is the schedule's kind, not the 'a' sheet); it still carries
    // the position when "Share my position" is On, because that is handled inside the send request.
    const om::mc::AdvertDecision d = om::mc::queueAdvert(om::mc::AdvertKind::Now);
    char text[48];
    if (om::mc::advertRefusalText(d, text, sizeof(text)))
        om::ui::noticeSet(text, 3000);
    else
        om::ui::noticeClear();
}
void generalCycleAdvert(tm::Core&, const tm::SettingRow&) {
    const tm::AdvertInterval next =
        tm::advertIntervalCycle(tm::advertIntervalFromSeconds(om::mc::advertIntervalSeconds()));
    if (om::mc::setAdvertIntervalSeconds(tm::advertIntervalSeconds(next))) {
        ESP_LOGI(TAG, "settings: advert interval -> %s", tm::advertIntervalLabel(next));
    }
}

// S526 rC: ADVERT › "Share my position". The value is read from the radio link's cached NVS byte, so this
// getter opens no flash on a redraw; the toggle writes mcid/advpos and moves the cache only on success.
const char* gsetAdvertShare(tm::Core&) { return om::mc::advertSharePosition() ? "On" : "Off"; }

void generalToggleAdvertShare(tm::Core&, const tm::SettingRow&) {
    const bool next = !om::mc::advertSharePosition();
    if (!om::mc::setAdvertSharePosition(next)) {
        om::ui::noticeSet("Share my position not saved", 3000);
        return;
    }
    ESP_LOGI(TAG, "settings: share my position -> %s", next ? "on" : "off");
}

// ---- S516/EST-480: the WI-FI section ----------------------------------------------------------------
// The value is OUR stored choice (mcset/wifiboot), never the launcher's key: system/ntp can still be 1
// until a start with Off, and that must not make the row lie about what OM Lite will do.
const char* gsetWifiAtBoot(tm::Core&) {
    tm::wifiboot::Mode m = tm::wifiboot::kDefaultMode;
    wifiBootReadStored(&m);
    return tm::wifiboot::modeLabel(m);
}

// Shown only while Off: the sentence starts with "Off:" and uses the stock launcher's own wording (Filip).
// Measured on the real Meta face (sans_meta12.bin): 619 px from x=119; the right-aligned "Off" starts at
// x=759, so the hint ends 21 px clear of it (640 px available).
const char* gsetWifiAtBootHint(tm::Core&) {
    tm::wifiboot::Mode m = tm::wifiboot::kDefaultMode;
    wifiBootReadStored(&m);
    return m == tm::wifiboot::Mode::Off
               ? "Off: the stock launcher does not connect at start; Repository and Update firmware / radio override this"
               : "";
}

void generalToggleWifiAtBoot(tm::Core&, const tm::SettingRow&) {
    tm::wifiboot::Mode cur = tm::wifiboot::kDefaultMode;
    wifiBootReadStored(&cur);
    const tm::wifiboot::Mode next = tm::wifiboot::modeToggle(cur);
    // The launcher's key FIRST: if that write fails, our UI must not claim a mode the key did not get.
    if (!wifiBootApply(tm::wifiboot::switchAction(next))) {
        om::ui::noticeSet("Launcher Wi-Fi key not written", 3000);
        ESP_LOGW(TAG, "settings: wifi-at-boot -> %s: system/ntp write FAILED", tm::wifiboot::modeLabel(next));
        return;
    }
    if (!wifiBootWriteStored(next)) {
        om::ui::noticeSet("Wi-Fi setting not saved", 3000);
        return;
    }
    ESP_LOGI(TAG, "settings: wifi-at-boot -> %s; system/ntp = %u", tm::wifiboot::modeLabel(next),
             (unsigned)tm::wifiboot::ntpValue(tm::wifiboot::switchAction(next)));
}

// S514/EST-450: the SOUND section. Every value is read from the live store (sound_store), never from a
// copy kept for the panel. The event rows are SubPages; the picker itself is built further down from the
// L2's own library, grouped by its shapes.
bool     g_sound_sub          = false;
int      g_sound_event        = -1;
int      g_sound_sub_focus    = -1;
int      g_sound_sub_scroll   = 0;
uint8_t  g_sound_preview_id   = 0xFE;   // no preview yet (real ids are < 0x100 and Off is 0xFF)
int      g_sound_preview_row  = -1;

constexpr uint8_t kNoSoundPreview = 0xFE;

const char* gsetSoundMaster(tm::Core&) {
    return om::soundstore::settings().master ? "On" : "Off";
}
const char* gsetSoundVolume(tm::Core&) {
    static char buf[16];
    // S514/EST-451: the row shows the keys themselves so '+' / '-' are discoverable on the glass.
    snprintf(buf, sizeof(buf), "- %u %% +", (unsigned)om::soundstore::settings().volume);
    return buf;
}
// S528 rD: the A/B switch for the new per-sound lift. Off is byte-identical renderSound() output.
const char* gsetSoundEvenOut(tm::Core&) {
    return om::soundstore::settings().even_out ? "On" : "Off";
}
// S551-G: "Welcome sound" (the L2's own row wording), stored in the v3 blob, default On.
const char* gsetSoundWelcome(tm::Core&) {
    return om::soundstore::settings().welcome ? "On" : "Off";
}
const char* gsetSoundChoiceValue(tm::Core&, const tm::SettingRow& row) {
    const int ev = (int)row.id - (int)kSetRowSoundEventBase;
    if (ev < 0 || ev >= tm::soundcfg::kEventCount) return "";
    return tm::soundcfg::choiceName(om::soundstore::settings().ids[ev]);
}

void generalToggleSound(tm::Core&, const tm::SettingRow&) {
    const bool on = !om::soundstore::settings().master;
    if (!om::soundstore::setMaster(on)) {
        om::ui::noticeSet("Sound setting not saved", 3000);
    } else {
        // A phrase already in the queue must not keep playing after "Off"; "On" restores the stored
        // volume for the next phrase (the audio task applies it again before every play).
        om::audioout::setVolume(on ? om::soundstore::settings().volume : 0);
        ESP_LOGI(TAG, "settings: sound master -> %s", on ? "on" : "off");
    }
}
// S528 rD: flip the flag and save the whole blob (v3 now). This is also an older-blob migration write if
// the save came from an older build; the next play reads the new value from the live store.
void generalToggleSoundEvenOut(tm::Core&, const tm::SettingRow&) {
    const bool next = !om::soundstore::settings().even_out;
    if (!om::soundstore::setEvenOut(next))
        om::ui::noticeSet("Sound setting not saved", 3000);
    else
        ESP_LOGI(TAG, "settings: even out volumes -> %s", next ? "on" : "off");
}
// S551-G: same immediate-toggle style as the other Sound rows (no confirm sheet on toggles here).
void generalToggleSoundWelcome(tm::Core&, const tm::SettingRow&) {
    const bool next = !om::soundstore::settings().welcome;
    if (!om::soundstore::setWelcome(next))
        om::ui::noticeSet("Sound setting not saved", 3000);
    else
        ESP_LOGI(TAG, "settings: welcome sound -> %s", next ? "on" : "off");
}
void generalCycleSoundVolume(tm::Core&, const tm::SettingRow&) {
    const uint8_t next = tm::soundcfg::nextVolume(om::soundstore::settings().volume);
    if (!om::soundstore::setVolume(next))
        om::ui::noticeSet("Volume not saved", 3000);
    else {
        om::audioout::setVolume(next);
        ESP_LOGI(TAG, "settings: volume -> %u%%", (unsigned)next);
    }
}

// S514/EST-451: '+' / '=' / '-' on the Volume row. Ten at a time, clamped 0..100: the store is written
// first, then the new level is applied and the "Sent" sound previewed THROUGH the 400 ms gate (playEvent
// reads the store, so the audio task uses the new level). At a clamp there is no change, so nothing is
// written and no preview plays. Returns true when the value moved.
bool adjustSoundVolume(int delta) {
    const uint8_t cur  = om::soundstore::settings().volume;
    const uint8_t next = tm::soundcfg::stepVolume(cur, delta);
    if (next == cur) return false;
    if (!om::soundstore::setVolume(next)) {
        om::ui::noticeSet("Volume not saved", 3000);
        return false;
    }
    om::audioout::setVolume(next);
    om::audioout::playEvent(tm::soundcfg::Event::Sent);
    ESP_LOGI(TAG, "settings: volume -> %u%% (+/-)", (unsigned)next);
    return true;
}

// ---- S525 r6: Settings › General › Screen brightness ----------------------------------------------------
// The row sits directly under Volume. One step changes the panel IN THE SAME CALL (the user must see it) and
// g_disp_bright follows, so screenLightsOn() after a screen-off restores the CHOSEN value. The NVS byte is
// coalesced like the volume: every step moves the live value, one write ~2 s after the last step.
const char* gsetScreenBright(tm::Core&) {
    // S526 rB: the row shows the USER step AND the real PWM this test round sends. The stored value stays the
    // step; only the panel call is curved.
    static char buf[40];
    const uint8_t step = om::brightstore::value();
    snprintf(buf, sizeof(buf), "- %u %% +   PWM %u %%", (unsigned)step,
             (unsigned)tm::bright::pwmPercent(step));
    return buf;
}

// S526 rB: `v` is the USER step (10..100). g_disp_bright keeps that step (not the PWM), so the wake restore
// in screenLightsOn() can map it through the SAME table.
static void applyScreenBrightness(uint8_t v) {
    g_disp_bright = v;
    bsp_display_set_backlight_brightness(tm::bright::pwmPercent(v));
}

void generalCycleScreenBright(tm::Core&, const tm::SettingRow&) {
    const uint8_t next = tm::bright::next(om::brightstore::value());
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    om::brightstore::setLive(next, now_ms);
    applyScreenBrightness(next);
    ESP_LOGI(TAG, "settings: brightness -> %u%% (Enter)", (unsigned)next);
}

// Left/Right and '+'/'-' on the row: a clamped 10 % step. At a clamp the panel does not move, but the key is
// still swallowed and the coalesced write window is re-armed, exactly like the Volume row's keys.
static bool adjustScreenBright(int delta) {
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const uint8_t  cur    = om::brightstore::value();
    const uint8_t  next   = tm::bright::step(cur, delta);
    om::brightstore::touch(now_ms);
    if (next == cur) return false;
    om::brightstore::setLive(next, now_ms);
    applyScreenBrightness(next);
    ESP_LOGI(TAG, "settings: brightness -> %u%% (step)", (unsigned)next);
    return true;
}

// ---- S552-L: Settings › General › DEVICE › Screen auto-off ----------------------------------------------
// One Cycle row: Off / 30 s / 1 min / 2 min / 5 min / 10 min, DEFAULT OFF. The value is read from the live
// prefs copy (never opened from NVS on a redraw); Enter cycles and saves only when the choice really moved.
const char* gsetScreenAutoOff(tm::Core&) { return g_screen_idle_prefs.choiceLabel(); }

void generalCycleScreenAutoOff(tm::Core&, const tm::SettingRow&) {
    const int      next   = om::screenIdleCycle(g_screen_idle_prefs.choiceIndex());
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const bool     saved  = g_screen_idle_prefs.setChoiceIndex(next);
    g_screen_idle.setChoiceIndex(next, now_ms);
    if (!saved) {
        om::ui::noticeSet("Screen auto-off not saved", 3000);
        return;
    }
    ESP_LOGI(TAG, "settings: screen auto-off -> %s", om::kIdleChoices[next].label);
}

// ---- S516/EST-477: the LED section (General › LED) -------------------------------------------------------
// Power LED and Radio LED keep the coprocessor's own meanings (LED 1 = power/PMIC, LED 2 = the C6 radio); the
// switches only say whether OM Lite may turn them dark while it runs. The message LED is the SYSTEM's LED 3,
// so its row is a COLOUR, not an index. NVS "omled"/"pwled", "rdled", "msgcol" (the old "msgled" index is
// migrated away in main/message_led.cpp). The decision itself is core/message_led_rule.h.
const char* gsetPowerLed(tm::Core&) { return om::led::powerOn() ? "On" : "Off"; }

void generalTogglePowerLed(tm::Core&, const tm::SettingRow&) {
    const bool on = !om::led::powerOn();
    if (!om::led::setPowerOn(on)) {
        om::ui::noticeSet("Power LED not saved", 3000);
        return;
    }
    ESP_LOGI(TAG, "settings: power LED -> %s", on ? "on" : "off");
}

const char* gsetRadioLed(tm::Core&) { return om::led::radioOn() ? "On" : "Off"; }

// The hint says WHICH radio the LED is, so "Radio LED" cannot be read as the LoRa link's traffic light.
const char* gsetRadioLedHint(tm::Core&) { return "Wi-Fi + LoRa chip"; }

void generalToggleRadioLed(tm::Core&, const tm::SettingRow&) {
    const bool on = !om::led::radioOn();
    if (!om::led::setRadioOn(on)) {
        om::ui::noticeSet("Radio LED not saved", 3000);
        return;
    }
    ESP_LOGI(TAG, "settings: radio LED -> %s", on ? "on" : "off");
}

const char* gsetMessageColour(tm::Core&) { return om::ui::ledColourLabel(om::led::colour()); }

void generalCycleMessageColour(tm::Core&, const tm::SettingRow&) {
    const om::ui::LedColour next = om::ui::ledColourCycle(om::led::colour());
    if (!om::led::setColour(next)) {
        om::ui::noticeSet("Message LED colour not saved", 3000);
        return;
    }
    // S516/EST-479: show the NEW colour at once — LED 3 steady for 3 s, restarted by each further step.
    om::led::previewColour();
    ESP_LOGI(TAG, "settings: message LED colour -> %s", om::ui::ledColourLabel(next));
}

static const tm::SettingRow kGeneralNodeRows[] = {
    {tm::SettingKind::SubPage, kSetRowName, "Name", "", gsetName, nullptr},
    {tm::SettingKind::Info, 0, "Public key", "", gsetPublicKey, nullptr},
    {tm::SettingKind::Action, kSetRowAdvertNow, "Advert now", "Enter", nullptr, generalAdvertNow},
};
static const tm::SettingRow kGeneralAdvertRows[] = {
    {tm::SettingKind::Cycle, kSetRowAdvertInterval, "Automatic advert", "", gsetAdvert, generalCycleAdvert},
    // S526 rC: DEFAULT OFF. When On, every advert (manual and automatic) carries ADV_LATLON with My position;
    // with no position set the advert goes out without one and the notice says so.
    {tm::SettingKind::Toggle, kSetRowAdvertShare, "Share my position", "", gsetAdvertShare,
     generalToggleAdvertShare},
};
static const tm::SettingRow kGeneralSoundRows[] = {
    {tm::SettingKind::Toggle, kSetRowSoundMaster, "Sound", "", gsetSoundMaster, generalToggleSound},
    {tm::SettingKind::Cycle, kSetRowSoundVolume, "Volume", "", gsetSoundVolume, generalCycleSoundVolume},
    // S525 r6: the user's ask — brightness adjustment in Settings, DIRECTLY under Volume (same section, so
    // the two adjacent rows are what the eye finds). Values 10..100 % in 10 % steps; never 0.
    {tm::SettingKind::Cycle, kSetRowScreenBright, "Screen brightness", "", gsetScreenBright,
     generalCycleScreenBright},
    // S528 rD: default On. Off is the exact renderSound() bytes, so the device can A/B the new lift.
    {tm::SettingKind::Toggle, kSetRowSoundEvenOut, "Even out volumes", "", gsetSoundEvenOut,
     generalToggleSoundEvenOut},
    // S551-G: the L2's own "Welcome sound" wording, default On; the Boot event row below stays as it is.
    {tm::SettingKind::Toggle, kSetRowSoundWelcome, "Welcome sound", "", gsetSoundWelcome,
     generalToggleSoundWelcome},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Message),
     "Message", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Dm),
     "Direct message", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
    // The label is the shared synth's eventLabel (and eventTag exists beside it), so the row cannot
    // disagree with the L2 about what event this is.
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Mention),
     tm::soundcfg::eventLabel(tm::soundcfg::Event::Mention), "", tm::RowValueFn(gsetSoundChoiceValue),
     nullptr},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Sent),
     "Sent", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::NewNode),
     "New node", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Error),
     "Error", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
    {tm::SettingKind::SubPage, (uint16_t)(kSetRowSoundEventBase + (int)tm::soundcfg::Event::Boot),
     "Boot", "", tm::RowValueFn(gsetSoundChoiceValue), nullptr},
};
static const tm::SettingRow kGeneralLedRows[] = {
    {tm::SettingKind::Toggle, kSetRowPowerLed, "Power LED", "", gsetPowerLed, generalTogglePowerLed},
    // The hint names the chip the LED belongs to; it is the C6's state, not Wi-Fi association.
    {tm::SettingKind::Toggle, kSetRowRadioLed, "Radio LED", "", gsetRadioLed, generalToggleRadioLed, false,
     gsetRadioLedHint},
    {tm::SettingKind::Cycle, kSetRowMessageColour, "Message LED colour", "", gsetMessageColour,
     generalCycleMessageColour},
};
static const tm::SettingRow kGeneralWifiRows[] = {
    // S516/EST-480: one row, DEFAULT Off. The hint is the ticket's sentence, shown only while Off (it starts
    // with "Off:"); On shows none. 594 px on the real Meta face, clear of the right-aligned value.
    {tm::SettingKind::Toggle, kSetRowWifiBoot, "Wi-Fi at boot", "", gsetWifiAtBoot, generalToggleWifiAtBoot,
     false, gsetWifiAtBootHint},
};
static tm::SettingRow kGeneralRadioRows[9];

// S535 U: the RADIO rows are rebuilt on every draw. The four editable plan values are ACTION rows
// (Frequency opens the shared text page, the other three one shared picker); a staged value is drawn
// gold; and while ANYTHING is staged the two action rows appear at the end of the section.
int buildGeneralRadioRows() {
    kGeneralRadioRows[0] = tm::SettingRow(tm::SettingKind::SubPage, kSetRowRadioPreset,
                                          "Region / preset", "", gsetRegion, nullptr);
    kGeneralRadioRows[1] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioFreq, "Frequency", "",
                                          gsetFrequency, nullptr);
    kGeneralRadioRows[1].read_accent = gsetFrequencyGold;
    kGeneralRadioRows[2] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioBandwidth, "Bandwidth", "",
                                          gsetBandwidth, nullptr);
    kGeneralRadioRows[2].read_accent = gsetBandwidthGold;
    kGeneralRadioRows[3] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioSpreading, "Spreading", "",
                                          gsetSpreading, nullptr);
    kGeneralRadioRows[3].read_accent = gsetSpreadingGold;
    kGeneralRadioRows[4] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioCoding, "Coding", "",
                                          gsetCoding, nullptr);
    kGeneralRadioRows[4].read_accent = gsetCodingGold;
    // TX power and path hash are applied at pick (they never make the node deaf); the picker replaces
    // the path hash's old confirm sheet.
    kGeneralRadioRows[5] = tm::SettingRow(tm::SettingKind::Action, kSetRowTxPower, "TX power", "",
                                          gsetTxPower, nullptr);
    kGeneralRadioRows[6] = tm::SettingRow(tm::SettingKind::Action, kSetRowPathHash, "Path hash", "",
                                          gsetPathHash, nullptr);
    int n = 7;
    if (g_radio_staged.any()) {
        kGeneralRadioRows[n++] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioApply,
                                                "Apply radio", "", nullptr, nullptr);
        kGeneralRadioRows[n++] = tm::SettingRow(tm::SettingKind::Action, kSetRowRadioDiscard,
                                                "Discard changes", "", nullptr, nullptr);
    }
    return n;
}

static const tm::SettingRow kGeneralDeviceRows[] = {
    // S552 K5: the row shows the CURRENT source (GPS / mesh / stored / rtc / none).
    {tm::SettingKind::Info, 0, "Time source", "", gsetTime, nullptr},
    // S534: the POSIX-zone picker; the default is today's CET string.
    {tm::SettingKind::SubPage, kSetRowTimeZone, "Time zone", "", gsetTimeZoneValue, nullptr},
    // S552-L: DEFAULT Off; the row shows the choice itself (Off / 30 s / 1 min / 2 min / 5 min / 10 min).
    {tm::SettingKind::Cycle, kSetRowScreenAutoOff, "Screen auto-off", "", gsetScreenAutoOff,
     generalCycleScreenAutoOff},
    // S552 K8: the static Keys & shortcuts manual.
    {tm::SettingKind::SubPage, kSetRowKeysHelp, "Keys & shortcuts", "", nullptr, nullptr},
    {tm::SettingKind::Info, 0, "SD card", "", gsetSd, nullptr},
    {tm::SettingKind::Info, 0, "Contacts", "", gsetContacts, nullptr},
    {tm::SettingKind::Info, 0, "App version", "", gsetVersion, nullptr},
    {tm::SettingKind::Info, 0, "Free internal heap", "", gsetHeap, nullptr},
    {tm::SettingKind::Info, 0, "Free PSRAM", "", gsetPsram, nullptr},
};
static tm::SettingsSection g_general_sections[] = {
    {"NODE", kGeneralNodeRows, 3},
    {"ADVERT", kGeneralAdvertRows, 2},
    // S516/EST-480: its own small section — Wi-Fi is not part of the mesh radio, so it must not sit under
    // RADIO or among the sound/LED rows.
    {"WI-FI", kGeneralWifiRows, 1},
    {"SOUND", kGeneralSoundRows,
     (int)(sizeof(kGeneralSoundRows) / sizeof(kGeneralSoundRows[0]))},
    {"LED", kGeneralLedRows, (int)(sizeof(kGeneralLedRows) / sizeof(kGeneralLedRows[0]))},
    // S534/S535: every RADIO value is editable now; the row count grows while changes are staged.
    {"RADIO", kGeneralRadioRows, 7},
    // S534: Time zone is editable here now, so this section can no longer call itself read-only (the other
    // rows still are).
    {"DEVICE", kGeneralDeviceRows, (int)(sizeof(kGeneralDeviceRows) / sizeof(kGeneralDeviceRows[0]))},
};
constexpr int kGeneralSectionCount = 7;

// The CORE's General tab. Not a module: the shell owns it, exactly as the L2's General does.
const tm::SettingsSection* generalSettings(int* count) {
    g_general_sections[5].rows = kGeneralRadioRows;
    g_general_sections[5].row_count = buildGeneralRadioRows();
    if (count != nullptr) *count = kGeneralSectionCount;
    return g_general_sections;
}

// OM Lite's tab: ONE scrolling list with the same sections General has. S514/EST-446 fills CHAT with the
// device's LIVE channels and the two add pages; S514/EST-447 fills NODES and MAP. RPTR stays the one honest
// line the ticket asks for.
//
// Everything below is read on EVERY draw (the scope getter through om::mc::channelScopeStored, the names
// from the live table, the pack rows from maplink::packStatus's cache), so a channel added, a contact
// removed or a pack pulled out shows up on the next frame without a restart.

// ---- S514/EST-447: the NODES section ------------------------------------------------------------------
// "Remove from radio" is a LIST sub-page (a SubPage row, built from the live table) and "Clear all contacts"
// raises the same confirm sheet; both destructive paths are performed in the Settings key branch, where the
// frame that owns the sheet lives. The notice row is a plain toggle through its handler.
enum : uint16_t {
    // S555 (Filip on v154: Enter on General > Name opened the Nodes "REMOVE A CONTACT" list): these ids were
    // 1, 2, 3 and 10..13, sharing the root dispatcher with General's kSetRowName=1, kSetRowAdvertNow=2,
    // kSetRowSoundEvenOut=12 and the rest. They now have their own range below kChatRowChannelBase (200).
    kNodesRowRemove = 110,
    kNodesRowClear,
    kNodesRowNotice,
    // S515/EST-465: the two stores. The heard-to-radio rule (NVS), the live counts + card, and one way to
    // empty the radio without touching the archive.
    kNodesRowHeard = 120,
    kNodesRowStores,
    kNodesRowClearRadio,
    // S516/EST-476: "Save heard nodes to SD" — On / Off, DEFAULT On. First in the section, because it decides
    // whether the row under it (and everything else that saves a node automatically) may do anything at all.
    kNodesRowSave,
};

// S516/EST-476: "Save heard nodes to SD". The value and the toggle are pure (core/node_view.h); the write is
// mc_link's NVS setter (mcset/saveheard).
const char* nodesSaveHeardValue(tm::Core&) {
    return om::ui::nodeSaveHeardValue(om::mc::saveHeardToSdSetting());
}

void nodesToggleSaveHeard(tm::Core&, const tm::SettingRow&) {
    if (!om::mc::setSaveHeardToSdSetting(om::ui::nodeSaveHeardToggle(om::mc::saveHeardToSdSetting())))
        om::ui::noticeSet("Save-heard setting not saved", 3000);
}

// While saving is Off the heard-to-radio row stays visible and readable, but dim, with its reason. It can still
// be changed (the choice is stored); it simply has no effect until saving is On.
const char* nodesHeardHint(tm::Core&) {
    return om::ui::nodeHeardToRadioHint(om::mc::saveHeardToSdSetting());
}

bool nodesHeardDim(tm::Core&) { return !om::mc::saveHeardToSdSetting(); }

const char* nodesNoticeValue(tm::Core&) { return om::mc::newNodeNoticeEnabled() ? "On" : "Off"; }

void nodesToggleNotice(tm::Core&, const tm::SettingRow&) {
    if (!om::mc::setNewNodeNoticeEnabled(!om::mc::newNodeNoticeEnabled()))
        om::ui::noticeSet("New-node notice not saved", 3000);
}

// S515/EST-465: "Add heard nodes to the radio" — Off / Clients / All. The value and the cycle are pure
// (core/node_view.h), the write is mc_link's NVS setter. A refused write keeps the old value and says so.
const char* nodesHeardValue(tm::Core&) {
    return om::ui::nodeHeardToRadioValue(om::mc::heardToRadioSetting());
}

void nodesCycleHeard(tm::Core&, const tm::SettingRow&) {
    const om::mc::HeardToRadio next = om::ui::nodeHeardToRadioCycle(om::mc::heardToRadioSetting());
    if (!om::mc::setHeardToRadioSetting(next)) om::ui::noticeSet("Add-to-radio setting not saved", 3000);
}

// The info row: the same live counts the Nodes head shows, plus the card's state. S515/EST-468: `sd` is EVERY
// SAVED node (the radio's rows are in the same file), and a missing card reads "SD -". S516/EST-476: session-only
// rows are reported separately ("+N unsaved"), never folded into SD.
const char* nodesStoresValue(tm::Core&) {
    static char buf[96];
    size_t radio = 0, sd = 0, unsaved = 0;
    om::mc::nodeStoreCounts(&radio, &sd, &unsaved);
    // S516/EST-472 item 6: the cap is the store in use (300 over /int, 32 on NVS).
    om::ui::nodeStoreInfoText(buf, sizeof(buf), radio, sd, g_sd_mounted, om::mc::radioCapacity(), unsaved);
    return buf;
}

static const tm::SettingRow kOmNodesRows[] = {
    // S516/EST-476: first, because it decides whether anything below it saves automatically.
    {tm::SettingKind::Toggle, kNodesRowSave, "Save heard nodes to SD", "", nodesSaveHeardValue,
     nodesToggleSaveHeard},
    // The two extra function arguments are the dim hint and the live dim flag (S516/EST-476); while saving is On
    // the hint is empty and this row looks exactly as it did before.
    {tm::SettingKind::Cycle, kNodesRowHeard, "Add heard nodes to the radio", "", nodesHeardValue,
     nodesCycleHeard, false, nodesHeardHint, nodesHeardDim},
    {tm::SettingKind::Info, kNodesRowStores, "Stored nodes", "", nodesStoresValue, nullptr},
    {tm::SettingKind::Action, kNodesRowClearRadio, "Clear radio (SD keeps them)"},
    {tm::SettingKind::SubPage, kNodesRowRemove, "Remove from radio"},
    {tm::SettingKind::Action, kNodesRowClear, "Clear all contacts"},
    {tm::SettingKind::Toggle, kNodesRowNotice, "New-node notice", "", nodesNoticeValue, nodesToggleNotice},
};

// ---- S514/EST-447: the MAP section --------------------------------------------------------------------
enum : uint16_t {
    kMapRowStartPos = 80,   // S535 v146: was 20, inside the SOUND event range 20..26 (guard: test/host/row_id_guard.py)
    kMapRowStartZoom,
    kMapRowMyPosition,   // S525 r4: the manual position (local only, never sent)
    // S534 round T: the discovered pack rows; id = kMapRowPackBase + index in maplink's name-sorted list.
    kMapRowPackBase = 90,   // S535 v146: was 40 = kSetRowWifiBoot; packs now 90..97
};

const char* mapStartPositionValue(tm::Core&) {
    return om::map::startPositionLabel(om::maplink::mapStartPosition());
}

void mapCycleStartPosition(tm::Core&, const tm::SettingRow&) {
    const uint8_t next = om::map::startPositionCycle(om::maplink::mapStartPosition());
    if (!om::maplink::setMapStartPosition(next)) om::ui::noticeSet("Start position not saved", 3000);
}

const char* mapStartZoomValue(tm::Core&) {
    static char buf[8];
    snprintf(buf, sizeof(buf), "z%u", (unsigned)om::maplink::mapStartZoom());
    return buf;
}

void mapCycleStartZoom(tm::Core&, const tm::SettingRow&) {
    const int next = om::map::startZoomCycle((int)om::maplink::mapStartZoom());
    if (!om::maplink::setMapStartZoom((uint8_t)next)) om::ui::noticeSet("Start zoom not saved", 3000);
}

// S535 round V: the EFFECTIVE My position, with which source it is ("· GPS 3 s" / "· picked" /
// "waiting for GPS"). Enter still edits the PICKED record; a GPS fix never overwrites it.
const char* mapMyPositionValue(tm::Core&) {
    static char buf[56];
    return om::gpslink::positionText(buf, sizeof(buf));
}

const char* mapPositionSourceValue(tm::Core&) {
    return om::gpslink::settings().pos_choice ? "GPS" : "Picked";
}

// S534 round T: one row per discovered pack. The size text is the same form the old fixed rows used (MB / GB);
// the value adds the switch, so the row reads "945 MB · on".
void packSizeText(uint64_t bytes, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    const double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0)
        snprintf(out, cap, "%.1f GB", gb);
    else
        snprintf(out, cap, "%.0f MB", (double)bytes / (1024.0 * 1024.0));
}

const char* mapPackRowValue(tm::Core&, const tm::SettingRow& row) {
    static char buf[64];
    const int   i = (int)row.id - (int)kMapRowPackBase;
    om::map::PackInfo p;
    if (!om::maplink::packAt(i, &p)) return "";
    char size[24];
    packSizeText(p.bytes, size, sizeof(size));
    snprintf(buf, sizeof(buf), "%s · %s", size, p.on ? "on" : "off");
    return buf;
}

const char* mapPackRowHint(tm::Core&, const tm::SettingRow& row) {
    static char buf[48];
    const int   i = (int)row.id - (int)kMapRowPackBase;
    om::map::PackInfo p;
    if (!om::maplink::packAt(i, &p) || !p.bounds.known) return "";
    snprintf(buf, sizeof(buf), "%.1f-%.1f E, %.1f-%.1f N", p.bounds.west, p.bounds.east, p.bounds.south,
             p.bounds.north);
    return buf;
}

// A pack row's Enter: OFF asks through the shared sheet (raised by the Settings key branch); ON is immediate.
// S535 T2 (F4): a failed switch says WHY (the map is still loading, or NVS refused) instead of always "storage".
void mapTogglePack(tm::Core&, const tm::SettingRow& row) {
    const int i = (int)row.id - (int)kMapRowPackBase;
    om::map::PackInfo p;
    if (!om::maplink::packAt(i, &p)) return;
    const om::map::PackSwitch result = om::maplink::setPackEnabled(i, !p.on);
    if (result != om::map::PackSwitch::Ok)
        om::ui::noticeSet(om::map::packSwitchNotice(result), 3000);
    else
        om::ui::noticeSet(p.on ? "Map pack switched off" : "Map pack switched on", 3000);
}

constexpr int kMapPackValueRows = 4 + om::map::kMaxMapPacks + 1;   // S535 V: + Position source
tm::SettingRow g_map_rows[kMapPackValueRows];
char           g_map_pack_label[om::map::kMaxMapPacks][48];

// Rebuilt on every Settings call: discovery only changes at begin(), but the on/off state changes under it and
// the values are live getters anyway.
int buildMapRows() {
    int n = 0;
    g_map_rows[n++] = tm::SettingRow(tm::SettingKind::Cycle, kMapRowStartPos, "Start position", "",
                                     mapStartPositionValue, mapCycleStartPosition);
    g_map_rows[n++] = tm::SettingRow(tm::SettingKind::Cycle, kMapRowStartZoom, "Start zoom", "",
                                     mapStartZoomValue, mapCycleStartZoom);
    // S525 r4: Action, because Enter raises the sheet (Set to the map centre / Clear when set / Cancel).
    g_map_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kMapRowMyPosition, "My position", "",
                                     mapMyPositionValue, nullptr);
    // S535 round V, Filip: "My position should be able to choose picked position or GPS position."
    // Enter opens the shared picker; the choice is NVS mcgps/pos (0 Picked, the default, 1 GPS).
    g_map_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kMapRowPosSource, "Position source", "",
                                     mapPositionSourceValue, nullptr);

    const int packs = om::maplink::packCount();
    for (int i = 0; i < packs && n < kMapPackValueRows - 1; ++i) {
        om::map::PackInfo p;
        if (!om::maplink::packAt(i, &p)) continue;
        snprintf(g_map_pack_label[i], sizeof(g_map_pack_label[i]), "%s (z%d-%d)", p.name, p.min_zoom, p.max_zoom);
        g_map_rows[n] = tm::SettingRow(tm::SettingKind::Toggle, (uint16_t)(kMapRowPackBase + i),
                                       g_map_pack_label[i], "", tm::RowValueFn(mapPackRowValue), mapTogglePack);
        g_map_rows[n].read_row_hint = mapPackRowHint;
        ++n;
    }
    if (packs == 0) {
        // The ticket's exact line: a user with no pack must know where one goes.
        g_map_rows[n++] = tm::SettingRow(tm::SettingKind::Info, 0,
                                         "Copy a pack to /maps/<name>/ on the card.", "", nullptr, nullptr);
    }
    return n;
}
// ---- S535 round V: the GPS section -----------------------------------------------------------------------
// Source Off is the default and initialises nothing. The four choice rows use the SAME shared pop-up as the
// RADIO rows (radioPickKindForRow above); the four info rows read the live snapshot, never a stored copy.
const char* gpsSourceValue(tm::Core&) {
    const uint8_t src = om::gpslink::settings().source;
    return src == 0 ? "Off" : (src == 1 ? "UART" : "USB");
}

const char* gpsRxValue(tm::Core&) {
    static char buf[40];
    return om::gpslink::pinLabelForGpio(om::gpslink::settings().rx_gpio, buf, sizeof(buf));
}

const char* gpsTxValue(tm::Core&) {
    static char buf[40];
    return om::gpslink::pinLabelForGpio(om::gpslink::settings().tx_gpio, buf, sizeof(buf));
}

const char* gpsBaudValue(tm::Core&) {
    static char buf[12];
    const uint32_t b = om::gpslink::settings().baud;
    if (b == 0) return "Auto";
    snprintf(buf, sizeof(buf), "%u", (unsigned)b);
    return buf;
}

const char* gpsStatusValue(tm::Core&) {
    static char buf[64];
    return om::gpslink::statusText(buf, sizeof(buf));
}

const char* gpsPositionValue(tm::Core&) {
    static char buf[56];
    return om::gpslink::positionText(buf, sizeof(buf));
}

const char* gpsLastFixValue(tm::Core&) {
    static char buf[24];
    om::gps::Fix fix;
    bool        have = false;
    om::gpslink::snapshot(&fix, &have);
    // S556 D-B8: the rule is core/gps's lastFixText — a no-fix sentence keeps the last real fix's age, not "never".
    return om::gps::lastFixText(buf, sizeof(buf), have, fix, (uint32_t)(esp_timer_get_time() / 1000));
}

const char* gpsClockValue(tm::Core&) {
    static char buf[16];
    return om::gpslink::lastClockSetText(buf, sizeof(buf));
}

static const tm::SettingRow kOmGpsRows[] = {
    {tm::SettingKind::Action, kGpsRowSource, "Source", "", gpsSourceValue, nullptr},
    {tm::SettingKind::Action, kGpsRowRx, "UART RX pin", "", gpsRxValue, nullptr},
    {tm::SettingKind::Action, kGpsRowTx, "UART TX pin", "", gpsTxValue, nullptr},
    {tm::SettingKind::Action, kGpsRowBaud, "Baud", "", gpsBaudValue, nullptr},
    {tm::SettingKind::Info, kGpsRowStatus, "Status", "", gpsStatusValue, nullptr},
    {tm::SettingKind::Info, kGpsRowPosition, "Position", "", gpsPositionValue, nullptr},
    {tm::SettingKind::Info, kGpsRowLastFix, "Last fix age", "", gpsLastFixValue, nullptr},
    {tm::SettingKind::Info, kGpsRowClock, "Clock (last GPS set)", "", gpsClockValue, nullptr},
};

// ---- S514/EST-453: the RPTR section ----------------------------------------------------------------------
// Part 1 changes nothing on a repeater, so the section carries only the two local rules: whether a password may
// be remembered (the L2's On, its default) and one way to forget them all. "Forget all" raises the shared sheet.
enum : uint16_t {
    kRptrRowRemember = 300,
    kRptrRowForget,
};

const char* rptrRememberValue(tm::Core&) { return om::rptrlink::rememberEnabled() ? "On" : "Off"; }

void rptrToggleRemember(tm::Core&, const tm::SettingRow&) {
    if (!om::rptrlink::setRememberEnabled(!om::rptrlink::rememberEnabled()))
        om::ui::noticeSet("Remember passwords not saved", 3000);
}

static const tm::SettingRow kOmRptrRows[] = {
    {tm::SettingKind::Toggle, kRptrRowRemember, "Remember passwords", "", rptrRememberValue,
     rptrToggleRemember},
    {tm::SettingKind::Action, kRptrRowForget, "Forget all passwords"},
};

// ---- S514/EST-446: the CHAT section's channels, and the pages behind them ------------------------------
enum : uint16_t {
    kChatRowAddTag      = 100,
    kChatRowAddKey      = 101,
    kChatRowMsgSize     = 102,   // S555: Settings > OM Lite > CHAT > Message size (Small / Medium / Large)
    kChatRowChannelBase = 200,   // + slot, like the L2's A_ChanBase
};
// The channel page's own rows, and the scope page's three choices.
enum : uint16_t {
    kChatSubName = 1,
    kChatSubScope,
    kChatSubKeyShare,
    kChatSubRemove,
    kChatSubScopeDefault,
    kChatSubScopeNone,
    kChatSubScopeRegion,
    kChatSubAddName,
    kChatSubAddKey,
    kChatSubAddCommit,
    kChatSubKeyValue,
    kChatSubScopeSavedBase = 1000,   // + saved-list index (after the fixed rows, clear of kChatRowAddTag)
};
enum class ChatSub : uint8_t { None = 0, Channel, Scope, AddKey, KeyShown };
enum class ChatField : uint8_t { None = 0, Tag, KeyName, KeyB64, ScopeRegion, Rename, NodeName };

// S529 M4: the two maps from the app's own field selectors to core/emoji_picker.h's Field. The DECISION
// ("does this field take an emoji?") stays emoji::fieldTakesEmoji(); these only say WHICH field the live
// caret is in, so the key handler, the drawer and the hint bar cannot drift apart.
static om::emoji::Field emojiFieldForChatField(ChatField f) {
    switch (f) {
        case ChatField::NodeName:    return om::emoji::Field::NodeName;
        case ChatField::Rename:
        case ChatField::KeyName:     return om::emoji::Field::ChannelName;
        case ChatField::Tag:         return om::emoji::Field::ChannelTag;
        case ChatField::KeyB64:      return om::emoji::Field::ChannelKey;
        case ChatField::ScopeRegion: return om::emoji::Field::RegionName;
        default:                     return om::emoji::Field::None;
    }
}
static om::emoji::Field emojiFieldForRptrRow(int row) {
    if (row == (int)om::rptr::SetRow::Name) return om::emoji::Field::RptrName;
    if (row == (int)om::rptr::SetRow::Owner) return om::emoji::Field::RptrOwner;
    if (row == (int)om::rptr::SetRow::Position) return om::emoji::Field::Position;
    if (row == (int)om::rptr::SetRow::AdminPassword) return om::emoji::Field::Password;
    if (om::rptr::setRowRangeText(row) != nullptr) return om::emoji::Field::Numeric;
    return om::emoji::Field::None;
}
enum class ConfirmTarget : uint8_t { Name = 0, RemoveChannel, ShowKey, RemoveContact, ClearContacts, ForgetRptr,
                                     DeleteEverywhere, ClearRadio, RemoveFromRadio,
                                     RptrSetting,    // EST-470: one sheet for every safe setting
                                     RptrSavedLogin, // S529 I2: 'r' on the RPTR list, the saved login in clear
                                     DeleteDmConversation,   // S524: the Chat list's Backspace
                                     RemoveSavedRegion,      // S552-H: Backspace on a saved region row
                                     MyPosition,             // S525 r4: Set / Clear the manual position
                                     Advert,                 // S526 rC: the 'a' key's Local / Flood sheet
                                     RadioPreset,            // S534: the preset picker's confirm sheet
                                     RadioApply,             // S535 U: apply every staged RADIO value at once
                                     MapPackOff,             // S534 round T: switching a map pack OFF
                                     ResetPath };            // S552 M1: the node menu's Reset path

// S534 round S: the two list sub-pages under General › RADIO / DEVICE. One enum, so only one can be open and
// the picker's own focus/scroll cannot be confused with the event pickers'.
enum class RadioSub : uint8_t { None = 0, Preset, TimeZone };
RadioSub g_radio_sub        = RadioSub::None;
int      g_radio_sub_focus  = 0;
int      g_radio_sub_scroll = 0;
int      g_radio_pending_preset = -1;   // confirmed through ConfirmTarget::RadioPreset

// S514/EST-453: the RPTR page's UI state. The link owns the found list, the login machine and the status;
// these are only where the cursor and the typed password are.
int          g_rptr_mode      = 0;    // 0 list, 1 login, 2 status (matches om::ui::RptrMode)
int          g_rptr_focus     = 0;
// S529 M1: a page ENTRY starts the list at row 0. Map › Manage is the one deliberate landing on a NAMED row,
// so it raises this flag before goPage(); the entry handler consumes it. A logged-in session is not thrown
// away (g_rptr_mode stays), but its list position resets like any other entry.
bool         g_rptr_keep_focus_on_entry = false;
// S526 rE: the list re-sorts as answers arrive (newest heard first, S529 M2), so the cursor is held by
// the row's key prefix. g_rptr_focus is only the index into the CURRENT order; it is re-resolved from the
// prefix on every key and every draw, and loginStartByKey() resolves the same prefix, so the row shown is the
// repeater logged in to.
uint8_t      g_rptr_focus_key[6] = {};
bool         g_rptr_focus_key_valid = false;
char         g_rptr_pw[om::rptr::kPasswordMax + 1] = "";
size_t       g_rptr_pw_len    = 0;
size_t       g_rptr_pw_cursor = 0;   // S526 rG: byte index into g_rptr_pw (ASCII, one byte per character)
uint32_t     g_rptr_status_ms = 0;
char         g_rptr_note[64]  = "";

// EST-470: the status view's SETTINGS section. Only where the cursor, the draft and the CLI line that the open
// confirm will send are; every VALUE comes from the link (the repeater's own answers), never from here.
int          g_rptr_set_focus = -1;                  // -1 = not focused yet: the pane opens on the stats
bool         g_rptr_set_edit = false;                // the shared text field is open on a text row
char         g_rptr_set_text[128] = "";
size_t       g_rptr_set_text_len = 0;
size_t       g_rptr_set_cursor = 0;   // S526 rG: byte index into g_rptr_set_text (UTF-8 safe)
int          g_rptr_set_tx = 0;                      // the +/- draft on the TX power row
char         g_rptr_set_line[128] = "";              // the exact line the open confirm will send
char         g_rptr_set_line2[128] = "";             // its second half ("set lon ..."); empty for most rows
uint32_t     g_rptr_answer_seen = 0;                 // the last answer already shown as a notice
// S528 v113: the Default region picker. Its choices are the parsed region rows (read under the lock) plus
// one "<null> (no default)"; there is no text field, so a default can never be typed.
bool         g_rptr_region_pick = false;
int          g_rptr_region_pick_focus = 0;
// S528 v116: round E. The region action sheet keeps its own selected name/flood (the tree can be re-read
// behind it); the parent picker is one state for both Add and Move; the Add NAME field is a draft.
bool         g_rptr_region_menu = false;
int          g_rptr_region_menu_focus = 0;
char         g_rptr_region_sel[om::rptr::kRegionNameMax + 1] = "";
bool         g_rptr_region_sel_flood = false;
bool         g_rptr_region_parent_pick = false;
int          g_rptr_region_parent_focus = 0;
bool         g_rptr_region_parent_move = false;
char         g_rptr_region_exclude[om::rptr::kRegionNameMax + 1] = "";
bool         g_rptr_region_name_edit = false;
char         g_rptr_region_name[32] = "";
size_t       g_rptr_region_name_len = 0;
size_t       g_rptr_region_name_cursor = 0;
char         g_rptr_region_add_name[40] = "";
om::rptr::Settings g_rptr_set_copy;                  // main task only: one copy for the key decisions
// S529 round K: Enter on an UNREAD row first reads that row, then replays the SAME Enter action when its value
// arrives. The pending belongs to one row and to the logged-in view; moving the focus, Esc, a sheet/edit or
// leaving the view drops it. It is never persisted and never holds a password.
bool         g_rptr_enter_pending = false;
int          g_rptr_enter_row = -1;
// S556 B-I2: the shared repeater Ping sheet opened from the RPTR scan list (`p` on a row with a full key).
bool         g_rptr_ping_open = false;
int          g_rptr_ping_scroll = 0;
om::rptr::PingResult g_rptr_ping_view;   // main task only; filled under the link lock, same as the other copies

// S556 F5: the Ping sheet's Password action. ONE entry state device-wide: the Ping sheet is one at a time
// across its three doors (Map, Nodes, RPTR). S529 I1: the text is drawn in clear on this device; the key
// logger is told it is a password field, and every close/Esc/Enter path memset()s it.
bool   g_ping_pw_edit   = false;
char   g_ping_pw[om::rptr::kPasswordMax + 1] = "";
size_t g_ping_pw_len    = 0;
size_t g_ping_pw_cursor = 0;
void clearPingPasswordEntry() {
    memset(g_ping_pw, 0, sizeof(g_ping_pw));
    g_ping_pw_len    = 0;
    g_ping_pw_cursor = 0;
    g_ping_pw_edit   = false;
}

// S529 M3/M4: the Super key's emoji picker. One RAM-only state for the whole app; its recent list is
// deliberately never written to NVS. S529 M4: `g_emoji_target` is the ACTIVE field the picker was opened on
// (core/emoji_picker.h's Field), so Enter can insert into that field's own buffer and the one field decision
// is made in one place.
om::emoji::Picker g_emoji_picker;
om::emoji::Field  g_emoji_target = om::emoji::Field::None;

ChatSub     g_chat_sub         = ChatSub::None;
ChatField   g_chat_field       = ChatField::None;
int         g_chat_channel     = -1;
int         g_chat_sub_focus   = -1;
int         g_chat_sub_scroll  = 0;
const char* g_chat_sub_header  = "";
char        g_chat_scope_text[meshcore::kMaxChannels][24];
char        g_region_row_labels[meshcore::kRegionListMax][meshcore::kScopeNameMax + 2];
char        g_chat_names[meshcore::kMaxChannels][32];
char        g_chat_show_key[25];
char        g_chat_add_name[meshcore::kChannelLabelMax + 1];
char        g_chat_add_key[64];
char        g_chat_title[48];
tm::SettingRow       g_chat_tab_rows[meshcore::kMaxChannels + 3];   // S555: + Message size row
tm::SettingRow       g_chat_sub_rows[meshcore::kRegionListMax + 4];   // Default + No scope + 12 saved + Region
tm::SettingsSection  g_om_sections[5];
tm::SettingsSection  g_chat_sub_sections[1];
// S555: the chat wrap cache lives at file scope so the Message size cycle (Settings, main loop) can clear
// it at once; the wrap key ALSO carries the size and body face, so a stale entry could never hit anyway.
om::mc::WrapCache    g_chat_wrap_cache;

// S552-H: the Chat list's region quick-set sheet and its "New region..." text field. File scope so the
// captureless onTop hook and the Settings code can both clear them on any page change.
bool        g_region_pick_open    = false;
int         g_region_pick_channel = -1;
int         g_region_pick_focus   = 0;
int         g_region_pick_scroll  = 0;
bool        g_region_edit_open    = false;
int         g_region_edit_channel = -1;

// S514/EST-447: the NODES list sub-page. Like the CHAT rows, it is rebuilt on every draw from the live table,
// in the Nodes page's own order (favourites first, then most recently heard), so the list and the page agree.
bool                g_nodes_list        = false;
int                 g_nodes_sub_focus   = -1;
int                 g_nodes_sub_scroll  = 0;
// S515/EST-463: the table is 2,000 rows now, and these three are the Settings › NODES sub-list — a page-sized
// list, not the node table. Keeping them at kMaxContacts would have put ~250 KB of .bss in internal RAM for rows
// nobody can reach; the real list is the Nodes page (EST-464 gives it the filter).
constexpr size_t    kNodesSettingsRows = 64;
char                g_nodes_names[kNodesSettingsRows][om::mc::kNameBytes];
char                g_nodes_meta[kNodesSettingsRows][32];
tm::SettingRow      g_nodes_sub_rows[kNodesSettingsRows];

// S552 K8: the Keys & shortcuts manual sub-page. A static list built once from core/keys_help.h, its own
// focus/scroll (the same arithmetic every list sub-page uses), and whether '?' opened it (so Esc returns to
// the page it was opened from instead of the Settings root).
bool    g_keys_help_sub           = false;
bool    g_keys_help_from_shortcut = false;
int     g_keys_help_focus         = -1;
int     g_keys_help_scroll        = 0;
tm::Page g_keys_help_return       = tm::Page::Launcher;

const tm::SettingsSection* keysHelpSections(int* count) {
    static tm::SettingRow      rows[128];
    static tm::SettingsSection secs[tm::keyshelp::kGroupCount];
    static bool                built = false;
    if (!built) {
        built = true;
        int r = 0;
        for (int g = 0; g < tm::keyshelp::kGroupCount; ++g) {
            const tm::keyshelp::KeyHelpGroup& grp = tm::keyshelp::kGroups[g];
            const int start = r;
            for (int j = 0; j < grp.count && r < 128; ++j, ++r) {
                rows[r] = tm::SettingRow(tm::SettingKind::Info, 0, grp.rows[j].label, grp.rows[j].keys);
            }
            secs[g] = tm::SettingsSection(grp.header, &rows[start], r - start);
        }
    }
    if (count != nullptr) *count = tm::keyshelp::kGroupCount;
    return secs;
}

// S515/EST-463: the order buffers the Nodes page sorts into. File scope, never a task stack frame: 2,000 ints is
// 8 KB, and the loop task has 16 KB. The store lock is held across each use.
int                 g_nodes_order[om::mc::kMaxNodes];
int                 g_nodes_shown[om::mc::kMaxNodes];
// S515/EST-465: the rows the VIEW keeps, between the frozen order and the search filter (one more 8 KB
// array, file scope like the other two; the search then reads this and writes g_nodes_order).
int                 g_nodes_view_order[om::mc::kMaxNodes];
tm::SettingsSection g_nodes_sub_sections[1];
int                 g_confirm_contact = -1;
// S515/EST-465: Delete everywhere names a KEY, not a row: an advert or a delete can shift the index while
// the question is up, and Apply must still act on the node the question names.
uint8_t             g_confirm_pub[32] = {0};

ConfirmTarget g_confirm_target  = ConfirmTarget::Name;
int           g_confirm_channel = -1;
// S534 round T: the pack row the OFF question names. A row's id is an INDEX into the discovered list, which is
// stable while Settings is open (discovery only runs at begin()), but the name is what the user reads.
int           g_confirm_pack = -1;
// S552-H: the saved region the Remove sheet names, copied so it still names the right one if the list moves.
char          g_confirm_region[meshcore::kScopeNameMax + 1] = "";
char          g_confirm_title[48] = "Change the node name?";
char          g_confirm_text[224] = "Other nodes will see the new name after the next advert";
char          g_confirm_apply[16] = "Apply";
char          g_confirm_alt[16]  = "";   // S525 r4: the optional third button ("Clear"); empty = none
bool          g_confirm_danger  = false;
// S529 G7 + P + I2: the Saved login sheet, its result notice and the erase all name/use the SAME repeater.
// `shown` is what the user sees (the advertised name, or the 3-byte hex when nameless); `key` is what finds the
// record; `pw` is the saved password shown in clear and cleared (memset) as soon as the sheet closes.
char          g_confirm_rptr_shown[40] = "";
uint8_t       g_confirm_rptr_key[om::rptr::kPubKeyBytes] = {};
bool          g_confirm_rptr_key_ok = false;
char          g_confirm_rptr_pw[om::rptr::kPasswordMax + 1] = "";

// S529 I2: the password exists only while the sheet is up. Every close path (Close/Esc, Forget, a page switch)
// calls this, so the buffer and the drawn sentence do not outlive the glass.
void clearRptrSavedLoginPassword() {
    memset(g_confirm_rptr_pw, 0, sizeof(g_confirm_rptr_pw));
    memset(g_confirm_text, 0, sizeof(g_confirm_text));
}

// One getter per row, with the ROW's id naming the slot (core/settings_model.h's row-aware getter). It
// reads the live table + stored scope on every draw; the ticket's words are "default"/"no scope"/"scope #x".
const char* chatScopeValue(tm::Core&, const tm::SettingRow& row) {
    const size_t i = (size_t)(row.id - kChatRowChannelBase);
    if (i >= meshcore::kMaxChannels) return "";
    char stored[meshcore::kScopeNameMax + 1] = "";
    om::mc::channelScopeStored(i, stored, sizeof(stored));
    meshcore::channelScopeRowText(stored, g_chat_scope_text[i], sizeof(g_chat_scope_text[i]));
    return g_chat_scope_text[i];
}

// S555: Settings > OM Lite > CHAT > Message size. The row reads the LIVE value every draw; Enter cycles
// Small -> Medium -> Large and applies at once (no restart). The coalesced NVS byte is msgsizestore's.
const char* chatMsgSizeValue(tm::Core&) {
    return om::mc::msgSizeLabel(om::msgsizestore::value());
}

void chatCycleMsgSize(tm::Core&, const tm::SettingRow&) {
    const uint32_t      now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const om::mc::MsgSize next = om::mc::msgSizeNext(om::msgsizestore::value());
    om::msgsizestore::setLive(next, now_ms);
    ESP_LOGI(TAG, "settings: message size -> %s", om::mc::msgSizeLabel(next));
}

int buildChatTabRows() {
    int n = 0;
    // S555: the chat-wide Message size row first, so it is visible above the channel list.
    g_chat_tab_rows[n++] = tm::SettingRow(tm::SettingKind::Cycle, kChatRowMsgSize, "Message size", "",
                                          chatMsgSizeValue, chatCycleMsgSize);
    const size_t count = om::mc::channelCount();
    for (size_t i = 0; i < count && i < meshcore::kMaxChannels; ++i) {
        snprintf(g_chat_names[i], sizeof(g_chat_names[i]), "%s", om::mc::channelName(i));
        g_chat_tab_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, (uint16_t)(kChatRowChannelBase + i),
                                              g_chat_names[i], "", tm::RowValueFn(chatScopeValue), nullptr);
    }
    g_chat_tab_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatRowAddTag, "Add hashtag channel");
    g_chat_tab_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatRowAddKey, "Add channel by key");
    return n;
}

void fillStoredScope(int slot) {
    char stored[meshcore::kScopeNameMax + 1] = "";
    if (slot >= 0) om::mc::channelScopeStored((size_t)slot, stored, sizeof(stored));
    meshcore::channelScopeRowText(stored, g_chat_scope_text[slot >= 0 ? slot : 0],
                                  sizeof(g_chat_scope_text[0]));
}

// S552-H: the quiet scope label a Chat list card shows when the channel is not Default: "#si" for a
// region, "no scope" for the explicit None mode, empty for Default (inherit).
void chatScopeShortText(const char* stored, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = 0;
    const meshcore::ScopeMode mode = meshcore::scopeModeFor(stored);
    if (mode == meshcore::ScopeMode::None) {
        snprintf(out, cap, "no scope");
    } else if (mode == meshcore::ScopeMode::Region) {
        char canon[meshcore::kScopeNameMax + 1];
        if (meshcore::scopeNameCanonical(stored, canon, (int)sizeof(canon)) > 0)
            snprintf(out, cap, "#%s", canon);
    }
}

// S552-H: the notice after a scope choice: "#general: scope #si" / "#general: no scope" /
// "#general: scope default". The channel's own label is used as it is stored (hashtag names include '#').
void chatScopeAppliedNotice(char* out, size_t cap, const char* channel, const char* setting) {
    if (out == nullptr || cap == 0) return;
    const char* name = (channel != nullptr && channel[0] != 0) ? channel : "Channel";
    const meshcore::ScopeMode mode = meshcore::scopeModeFor(setting);
    if (mode == meshcore::ScopeMode::Default) {
        snprintf(out, cap, "%s: scope default", name);
    } else if (mode == meshcore::ScopeMode::None) {
        snprintf(out, cap, "%s: no scope", name);
    } else {
        char canon[meshcore::kScopeNameMax + 1];
        if (meshcore::scopeNameCanonical(setting, canon, (int)sizeof(canon)) > 0)
            snprintf(out, cap, "%s: scope #%s", name, canon);
        else
            snprintf(out, cap, "%s: scope default", name);
    }
}

// S552-H: the ONE typed-region apply path (Settings > Chat > Region / scope and the Chat picker's
// "New region..."). Validates with scopeNameCanonical, writes through the channel scope store (live
// channel hash) and adds the canonical name to the saved list's front when it is not already there.
bool chatApplyTypedRegion(int ch, const char* typed, char* canon_out, size_t canon_cap) {
    char canon[meshcore::kScopeNameMax + 1];
    if (ch < 0 || meshcore::scopeNameCanonical(typed, canon, (int)sizeof(canon)) <= 0) return false;
    if (!om::mc::channelScopeSet((size_t)ch, canon)) return false;
    (void)om::regions::add(canon);
    if (canon_out != nullptr && canon_cap > 0) snprintf(canon_out, canon_cap, "%s", canon);
    return true;
}

int buildChatSubRows() {
    int n = 0;
    switch (g_chat_sub) {
        case ChatSub::Channel: {
            g_chat_sub_header = "CHANNEL";
            // The LIVE name, so a rename is visible on the very next frame (the table reloads on the radio
            // task a moment later; this pointer is only used while drawing).
            const char* chname = g_chat_channel >= 0 ? om::mc::channelName((size_t)g_chat_channel) : "Channel";
            const bool hashtag = chname[0] == '#';
            snprintf(g_chat_title, sizeof(g_chat_title), "%s", chname);
            if (hashtag) {
                // A hashtag's name IS its key: nothing to rename.
                g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Info, kChatSubName, "Name", chname);
            } else {
                g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatSubName, "Name", chname);
            }
            fillStoredScope(g_chat_channel);
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatSubScope, "Region / scope",
                                                  g_chat_scope_text[g_chat_channel >= 0 ? g_chat_channel : 0]);
            if (!hashtag) {
                // Only a private channel has a key worth sharing (a hashtag's is derivable by anyone).
                g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kChatSubKeyShare, "Key", "share");
            }
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kChatSubRemove, "Remove channel");
            break;
        }
        case ChatSub::Scope: {
            g_chat_sub_header = "SEND SCOPE";
            snprintf(g_chat_title, sizeof(g_chat_title), "Region / scope");
            fillStoredScope(g_chat_channel);
            // S552-H: read the RAW stored value for the current marker (the row text is "scope #si").
            char stored[meshcore::kScopeNameMax + 1] = "";
            if (g_chat_channel >= 0)
                om::mc::channelScopeStored((size_t)g_chat_channel, stored, sizeof(stored));
            const meshcore::ScopeMode mode = meshcore::scopeModeFor(stored);
            char stored_canon[meshcore::kScopeNameMax + 1] = "";
            bool stored_is_region = false;
            if (mode == meshcore::ScopeMode::Region &&
                meshcore::scopeNameCanonical(stored, stored_canon, (int)sizeof(stored_canon)) > 0)
                stored_is_region = true;
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kChatSubScopeDefault, "Default",
                                                  mode == meshcore::ScopeMode::Default ? "now" : "");
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kChatSubScopeNone, "No scope",
                                                  mode == meshcore::ScopeMode::None ? "now" : "");

            const meshcore::RegionList& saved = om::regions::list();
            bool matched_saved = false;
            const int saved_n = saved.count > meshcore::kRegionListMax ? meshcore::kRegionListMax : saved.count;
            for (int i = 0; i < saved_n; ++i) {
                if (stored_is_region && strcmp(saved.name[i], stored_canon) == 0) matched_saved = true;
                snprintf(g_region_row_labels[i], sizeof(g_region_row_labels[i]), "#%s", saved.name[i]);
                g_chat_sub_rows[n++] = tm::SettingRow(
                    tm::SettingKind::Action, (uint16_t)(kChatSubScopeSavedBase + i), g_region_row_labels[i],
                    (stored_is_region && strcmp(saved.name[i], stored_canon) == 0) ? "now" : "");
            }

            g_chat_sub_rows[n++] = tm::SettingRow(
                tm::SettingKind::Action, kChatSubScopeRegion, "Region",
                (stored_is_region && !matched_saved) ? "now" : "type a name");
            break;
        }
        case ChatSub::AddKey: {
            g_chat_sub_header = "ADD CHANNEL BY KEY";
            snprintf(g_chat_title, sizeof(g_chat_title), "Add channel by key");
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatSubAddName, "Name",
                                                  g_chat_add_name[0] ? g_chat_add_name : "not set");
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::SubPage, kChatSubAddKey, "Key",
                                                  g_chat_add_key[0] ? "set" : "not set");
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Action, kChatSubAddCommit, "Add channel");
            break;
        }
        case ChatSub::KeyShown: {
            g_chat_sub_header = "CHANNEL KEY";
            snprintf(g_chat_title, sizeof(g_chat_title), "Channel key");
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Info, kChatSubKeyValue, "Key", g_chat_show_key);
            g_chat_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Info, 0, "Shown on screen only.", "");
            break;
        }
        default:
            g_chat_sub_header = "";
            break;
    }
    return n;
}

const tm::SettingsSection* chatSubSections(int* count) {
    const int n = buildChatSubRows();
    g_chat_sub_sections[0] = tm::SettingsSection(g_chat_sub_header, g_chat_sub_rows, n);
    if (count != nullptr) *count = n > 0 ? 1 : 0;
    return n > 0 ? g_chat_sub_sections : nullptr;
}

// S514/EST-447: the Remove-a-contact list. Built on every draw from the LIVE table, in the Nodes page's own
// order, so a removal (or an advert that added somebody) is visible on the next frame. The row's id is the
// STORE index, which is what contactRemoveAt() takes; the name and the type/last-heard pair are copied into
// this file's buffers because the rows must outlive the store lock.
int buildNodesSubRows() {
    int n = 0;
    om::mc::StoreLock l;
    om::mc::ContactStore& cs = om::mc::contacts();
    int* order = g_nodes_order;
    const int count = (int)om::mc::contactsOrder(cs, order, om::mc::kMaxNodes);
    if (count == 0 || om::mc::radioCount(cs) == 0) {
        g_nodes_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Info, 0, "No radio nodes yet");
        return n;
    }
    const uint32_t now = om::time_source::epochNow();
    for (int i = 0; i < count && n < (int)kNodesSettingsRows; ++i) {
        const int idx = order[i];
        const om::mc::Contact& c = cs.c[idx];
        // S515/EST-465: this list is the RADIO list (what "Remove from radio" can act on), not the whole table.
        // Before the two-store split the table WAS the radio, so it listed the same nodes; since EST-463 the
        // table also holds the archive, and listing those here would have made this page a second Nodes page.
        if (!c.in_radio) continue;
        snprintf(g_nodes_names[n], sizeof(g_nodes_names[n]), "%s", c.name);
        char age[12];
        om::mc::formatAge(now, c.heard_at, age, sizeof(age));
        // "now ago" would read wrong; the type then the age, in the L2's words.
        if (strcmp(age, "now") == 0)
            snprintf(g_nodes_meta[n], sizeof(g_nodes_meta[n]), "%s · now", om::mc::contactTypeLabel(c.type));
        else
            snprintf(g_nodes_meta[n], sizeof(g_nodes_meta[n]), "%s · %s ago", om::mc::contactTypeLabel(c.type),
                     age);
        g_nodes_sub_rows[n] = tm::SettingRow(tm::SettingKind::Action, (uint16_t)idx, g_nodes_names[n],
                                             g_nodes_meta[n], nullptr, nullptr);
        ++n;
    }
    // The first 64 rows of the order happened to be archive-only: say so instead of an empty page.
    if (n == 0) g_nodes_sub_rows[n++] = tm::SettingRow(tm::SettingKind::Info, 0, "No radio nodes yet");
    return n;
}

const tm::SettingsSection* nodesSubSections(int* count) {
    const int n = buildNodesSubRows();
    g_nodes_sub_sections[0] = tm::SettingsSection("REMOVE A CONTACT", g_nodes_sub_rows, n);
    if (count != nullptr) *count = n > 0 ? 1 : 0;
    return n > 0 ? g_nodes_sub_sections : nullptr;
}

const tm::SettingsSection* omLiteSettings(tm::Core&, int* count) {
    const int chat_n = buildChatTabRows();
    g_om_sections[0] = tm::SettingsSection("NODES", kOmNodesRows,
                                           (int)(sizeof(kOmNodesRows) / sizeof(kOmNodesRows[0])));
    g_om_sections[1] = tm::SettingsSection("CHAT", g_chat_tab_rows, chat_n);
    const int map_n = buildMapRows();
    g_om_sections[2] = tm::SettingsSection("MAP", g_map_rows, map_n);
    g_om_sections[3] = tm::SettingsSection("RPTR", kOmRptrRows, 2);
    g_om_sections[4] = tm::SettingsSection("GPS", kOmGpsRows,
                                           (int)(sizeof(kOmGpsRows) / sizeof(kOmGpsRows[0])));
    if (count != nullptr) *count = 5;
    return g_om_sections;
}

// S555: the current tab's sections for the captureless own-key hook below (which cannot capture
// app_main's local lambda). It reads the SAME registry-derived tabs and providers as the shell.
static const tm::SettingsSection* shellSettingsSections(tm::Core& core, int tab, int* count) {
    if (count != nullptr) *count = 0;
    if (tab <= tm::kSettingsGeneralTab) return generalSettings(count);
    tm::SettingsTabDef tabs[tm::kSettingsMaxTabs];
    const int n = tm::settingsTabDefs(core.registry(), tabs, tm::kSettingsMaxTabs);
    if (tab < 0 || tab >= n) return nullptr;
    return tm::settingsTabContent(tabs[tab], core, count);
}

// ---- S514/EST-450: the per-event sound picker ---------------------------------------------------------
// The L2's OWN picker order (EST-369): the whole shared library grouped by SHAPE (Solo, Duo, Trio, Multi,
// Alert), then Off. The ids are the L2's library ids, which is exactly what NVS holds, so nothing here
// invents a second numbering. `row.id` is the library id; kSoundPickOffId is the Off row.
constexpr uint16_t kSoundPickOffId = 0xFFFF;
constexpr int      kSoundPickMaxRows = 64;

tm::SettingRow      g_sound_pick_rows[kSoundPickMaxRows];
tm::SettingsSection g_sound_pick_sections[(int)om::sound::kShapeCount + 1];

int buildSoundPickSections() {
    if (g_sound_event < 0 || g_sound_event >= tm::soundcfg::kEventCount) return 0;
    const uint8_t current = om::soundstore::settings().ids[g_sound_event];
    int n = 0;
    int sections = 0;
    const int many = om::sound::libraryCount();
    for (int sh = 0; sh < (int)om::sound::kShapeCount; ++sh) {
        const om::sound::Shape shape = (om::sound::Shape)sh;
        const int first = n;
        for (int i = 0; i < many && n < kSoundPickMaxRows - 1; ++i) {
            const uint8_t id = om::sound::libraryId(i);
            if (om::sound::soundShape(id) != shape) continue;
            const char* name = om::sound::soundName(id);
            const char* value = id == g_sound_preview_id ? "preview" : (id == current ? "now" : "");
            g_sound_pick_rows[n++] = tm::SettingRow(tm::SettingKind::Action, (uint16_t)id,
                                                    name != nullptr ? name : "?", value, nullptr, nullptr);
        }
        if (n > first) {
            g_sound_pick_sections[sections++] =
                tm::SettingsSection(om::sound::shapeName(shape), &g_sound_pick_rows[first], n - first);
        }
    }
    // Off is its own short section at the end, so a shape can never change meaning when the library grows.
    const int off_first = n;
    g_sound_pick_rows[n++] =
        tm::SettingRow(tm::SettingKind::Action, kSoundPickOffId, "Off",
                       current == om::sound::kSoundOff ? "now" : "", nullptr, nullptr);
    g_sound_pick_sections[sections++] = tm::SettingsSection("OFF", &g_sound_pick_rows[off_first], 1);
    return sections;
}

const tm::SettingsSection* soundSubSections(int* count) {
    const int sections = buildSoundPickSections();
    if (count != nullptr) *count = sections;
    return sections > 0 ? g_sound_pick_sections : nullptr;
}

// Field order is core/module.h: id, name, meta, pages, available, owns, start, stop, tick, draw, onKey, onTop,
// settings.
tm::Module g_om_lite = {
    "om-lite",
    "OM Lite",
    "mesh companion · 5 pages",
    0x3F,                 // all six pages (Launcher, Nodes, Chat, Map, Rptr, Settings)
    true,                 // available
    tm::Resource::Radio | tm::Resource::SdCard,
    omStart,
    omStop,
    nullptr,              // tick
    nullptr,              // draw
    nullptr,              // onKey
    nullptr,              // onTop — installed in app_main, where the Chat open state lives (S514/EST-444)
    omLiteSettings,       // S514/EST-448: this app's own tab, as data
};

// S513/EST-432: the two LATER modules are real registry rows with available = false, so the menu's LATER
// chip comes from the registry and not from a string in the shell. They own nothing, have no pages and no
// hooks: listed, never startable, and neither app is built.
// Both are LATER and have no settings data yet, so Module::settings is nullptr and their tabs show the one
// honest line. That is the state EST-446/447 will replace from inside each app, not from this shell.
tm::Module g_ops_toc = {"ops-toc", "OPS-TOC", "field ops map & checklists", 0, false, tm::Resource::None,
                        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
tm::Module g_mesh_torry = {"mesh-torry", "Mesh-Torry", "the territory game", 0, false, tm::Resource::None,
                           nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

// --------------------------------------------------------------------------------------------- helpers
// S556 D-B7: called from the MAIN task only (boot and the 2 s poll) so g_batt is written by one task and the
// BSP battery read is never re-entered.
void batteryPoll() {
    g_batt = {};
    if (bsp_power_get_battery_information(&g_batt) != ESP_OK) g_batt.battery_available = false;
}

// The SD card goes through the BSP, NOT through a hand-rolled esp_vfs_fat_sdmmc_mount (S500).
//
// Why the hand-rolled version could never work: esp-hosted-tanmatsu installs a CONSTRUCTOR
// (host/port/esp/freertos/src/port_esp_hosted_host_init.c:17 -> esp_hosted_init() ->
// sdmmc_host_init()), so the ONE ESP32-P4 SDMMC host controller is claimed before app_main runs.
// Our own mount then failed in sd_host_claim_controller -> "no available sd host controller"
// (esp_driver_sdmmc/src/sd_host_sdmmc.c:84). The BSP's Tanmatsu storage driver already solves
// exactly that combination (targets/tanmatsu/badge_bsp_storage.c): slot 0 + the native IOMUX pins
// CLK 43 / CMD 44 / D0-D3 39-42, 4-bit, the on-chip LDO channel 4 as the card's power control, a
// power cycle before every mount, and host.init = noop so esp-hosted keeps the controller.
// bsp_device_initialize() has already called bsp_storage_initialize() (common/badge_bsp_device.c:98).
//
// It also gives us the card-detect answer for free: a missing card is NOT_PRESENT, not an error.
void mountSd() {
    bsp_storage_status_t st = bsp_storage_get_status(BSP_STORAGE_TYPE_SDCARD);
    if (st == BSP_STORAGE_STATUS_NOT_PRESENT) {
        g_sd_mounted = false;
        ESP_LOGW(TAG, "SD: no card inserted (status NOT_PRESENT)");
        return;
    }
    esp_err_t err = bsp_storage_mount_advanced(BSP_STORAGE_TYPE_SDCARD, "/sdcard", 10, false);
    g_sd_mounted  = (err == ESP_OK);
    if (g_sd_mounted) {
        ESP_LOGI(TAG, "SD mounted at /sdcard");
    } else {
        ESP_LOGW(TAG, "SD not mounted: %s (status was %d)", esp_err_to_name(err), (int)st);
    }
}

// S529 I1: the key logger must never print a password. While a password field has the keyboard focus, a
// KEYBOARD event is logged with no ASCII value at all; every non-password field keeps the old verbatim line.
bool passwordFieldHasKeyboardFocus() {
    if (g_ping_pw_edit) return true;     // S556 F5: Ping sheet Password action
    if (g_rptr_mode == 1) return true;   // RPTR login
    return g_rptr_set_edit && g_rptr_set_focus >= 0 && om::rptr::setRowIsPassword(g_rptr_set_focus);
}

// The key logger: EVERY event, verbatim, once — that is the deliverable for core/keys.h.
// S530 P9: it stays available, but only while a HOST is attached to the USB-Serial-JTAG console. With no
// host draining the endpoint these were synchronous writes that could block in the field; the log gets
// nothing back from writing into a void.
void logInputEvent(const bsp_input_event_t& ev) {
    if (!usb_serial_jtag_is_connected()) return;
    switch (ev.type) {
        case INPUT_EVENT_TYPE_NAVIGATION:
            printf("[key] nav key=%u state=%u\n", (unsigned)ev.args_navigation.key,
                   (unsigned)ev.args_navigation.state);
            break;
        case INPUT_EVENT_TYPE_KEYBOARD:
            // S529 Claude review: a PRINTABLE character is never logged, in ANY field. Per-field hiding needs a
            // list of every secret field (RPTR login and Admin password today, channel keys or Wi-Fi tomorrow)
            // and one missed field leaks; the S513-S514 console logs held a repeater admin password this way.
            // Control keys (Enter, Backspace, Tab, Esc ...) keep their code: that is what key debugging needs.
            {
                const uint8_t a = (uint8_t)ev.args_keyboard.ascii;
                if (a < 32 || a == 127) {   // control codes only; every other byte (ASCII or not) is a character
                    printf("[key] kbd ascii=%u\n", (unsigned)a);
                } else {
                    printf("[key] kbd printable%s\n", passwordFieldHasKeyboardFocus() ? " (password field)" : "");
                }
            }
            break;
        default:
            printf("[key] type=%d\n", (int)ev.type);
            break;
    }
}

// Map the keys we KNOW (names taken from the launcher's own use of the BSP enum) into the core's Keys.
// The page keys and the two volume keys come from the ONE table in core/keys.h, whose codes are the BSP
// enum values (S516/EST-478: X/F1 = 20, triangle..diamond = 21..25, VOLUME_UP/DOWN = 37/38).
tm::Key mapKey(const bsp_input_event_t& ev) {
    // S499 on glass: Esc never reached the app because it arrives as a KEYBOARD event (ASCII 0x1B), not as
    // a navigation key — the first mapping only looked at navigation and swallowed everything else.
    if (ev.type == INPUT_EVENT_TYPE_KEYBOARD) {
        switch ((uint8_t)ev.args_keyboard.ascii) {
            case 0x1B: return tm::Key::Esc;
            case 0x0D:   // CR
            case 0x0A:   // LF
                return tm::Key::Enter;
            case 0x08:
            case 0x7F: return tm::Key::Backspace;
            // S524 r8: Tab comes as BOTH a navigation event (key 17) and keyboard ASCII 9, in one press. Keep
            // the keyboard copy only (the Backspace rule above), so one press toggles the Map focus once.
            case 0x09: return tm::Key::Tab;
            default: return (ev.args_keyboard.ascii >= 32) ? tm::Key::Char : tm::Key::None;
        }
    }
    if (ev.type != INPUT_EVENT_TYPE_NAVIGATION || !ev.args_navigation.state) return tm::Key::None;
    switch (ev.args_navigation.key) {
        case BSP_INPUT_NAVIGATION_KEY_UP: return tm::Key::Up;
        case BSP_INPUT_NAVIGATION_KEY_DOWN: return tm::Key::Down;
        case BSP_INPUT_NAVIGATION_KEY_LEFT: return tm::Key::Left;
        case BSP_INPUT_NAVIGATION_KEY_RIGHT: return tm::Key::Right;
        case BSP_INPUT_NAVIGATION_KEY_RETURN: return tm::Key::Enter;
        case BSP_INPUT_NAVIGATION_KEY_ESC: return tm::Key::Esc;
        // S526 rG (2b): the BSP DOES have Home/End (bsp/input.h:162-163). They now reach the text fields'
        // cursor model; outside a field they are inert (the old Home -> Esc convenience is retired).
        case BSP_INPUT_NAVIGATION_KEY_HOME: return tm::Key::Home;
        case BSP_INPUT_NAVIGATION_KEY_END: return tm::Key::End;
        // S529 M3: the Tanmatsu-logo key. It is a provisional table entry (14 by the BSP enum's order); the
        // default path below would resolve it through the same table, but naming it here documents the key.
        case BSP_INPUT_NAVIGATION_KEY_SUPER: return tm::Key::Super;
        // S516 (Claude; Filip: "when I press backspace, it deletes two characters, not just one"): ONE press of
        // Backspace sends BOTH a navigation event (key 16) and a keyboard event (ASCII 8) — every press in the
        // v74/v80/v82 console logs came as that exact pair — and both were mapped to Backspace. The keyboard
        // event (the typing path, like every letter) is the one we keep; the navigation copy is ignored.
        case BSP_INPUT_NAVIGATION_KEY_BACKSPACE: return tm::Key::None;
        // S524 r8: the navigation copy of Tab; the keyboard event (ASCII 9) is the one that acts.
        case BSP_INPUT_NAVIGATION_KEY_TAB: return tm::Key::None;
        default:
            // Everything else goes through the ONE key table, which now holds the codes read off this
            // board's glass (S499): the five symbol keys are nav keys 21..25. An unlogged code resolves
            // to Key::None, so this can never turn an unknown key into an action (core/keys.h).
            return tm::key_from_code((uint16_t)ev.args_navigation.key);
    }
}

// S552-H: the Tanmatsu BSP carries modifiers on NAVIGATION (bsp/input.h:229-233) and KEYBOARD
// (bsp/input.h:235-239) events, but its Volume Down key is a GPIO interrupt whose event hardcodes
// modifiers = 0 (badge_bsp_input.c:61). Ctrl itself arrives as scancode LEFTCTRL (badge_bsp_input.c:347-349;
// release bit 0x80 from send_scancode_event at :114-119), so track Ctrl from that stream and keep it in
// sync on keyboard events. Volume Down navigation events are deliberately NOT allowed to clear it.
void trackCtrlModifier(const bsp_input_event_t& ev) {
    if (ev.type == INPUT_EVENT_TYPE_SCANCODE) {
        const uint16_t sc   = (uint16_t)ev.args_scancode.scancode;
        const uint16_t base = (uint16_t)(sc & (uint16_t)~BSP_INPUT_SCANCODE_RELEASE_MODIFIER);
        if (base == (uint16_t)BSP_INPUT_SCANCODE_LEFTCTRL)
            g_ctrl_held = (sc & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) == 0;
    } else if (ev.type == INPUT_EVENT_TYPE_KEYBOARD) {
        g_ctrl_held = (ev.args_keyboard.modifiers & BSP_INPUT_MODIFIER_CTRL) != 0;
    } else if (ev.type == INPUT_EVENT_TYPE_NAVIGATION) {
        if (ev.args_navigation.key != BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN)
            g_ctrl_held = (ev.args_navigation.modifiers & BSP_INPUT_MODIFIER_CTRL) != 0;
    }
}

void batteryStrings(char* out, size_t n, bool* charging) {
    *charging = g_batt.battery_available && g_batt.battery_charging;
    if (!g_batt.battery_available) {
        snprintf(out, n, "--");
        return;
    }
    snprintf(out, n, "%d%%", (int)(g_batt.remaining_percentage + 0.5f));
}

// S515/EST-462: one message's time-row facts, from whichever ring it lives in. The last path hash is the hop
// nearest us (a repeater appends itself on the way here), and core/chat_meta resolves it to a name only when
// exactly one contact matches — otherwise the hash itself. A message restored from the L2 record has no signal,
// route or copy count, and core/mc_history already left `hops_known` false for a pre-v58 fake record.
template <typename M>
om::mc::MsgMeta chatMetaFor(const M& m) {
    om::mc::MsgMeta mm;
    mm.outgoing   = m.outgoing;
    mm.hops_known = m.hops_known;
    mm.hops       = m.hops;
    mm.signal_dbm = m.signal_dbm;   // S524: replaces the frame size on the time row
    mm.copies     = m.copies;
    if (!m.outgoing && m.hops_known && m.hops > 0 && m.hash_size >= 1 && m.hash_size <= 3 &&
        m.path_bytes >= m.hash_size) {
        const uint8_t* last = m.path + (m.path_bytes - m.hash_size);
        om::mc::pathHopLabel(om::mc::contacts(), last, m.hash_size, mm.via, sizeof(mm.via));
    }
    return mm;
}

// S515/EST-469: ONE selected message's facts, copied out under the store's lock so the menu and the Info sheet
// work from a snapshot. A channel Message and a DmMessage carry the same fields under the same names, hence the
// template; the two rings differ only in what a thread is keyed by.
struct ChatSelMsg {
    bool     found      = false;
    uint32_t seq        = 0;
    bool     outgoing   = false;
    bool     restored   = false;
    char     sender[om::mc::kNameBytes] = {0};
    uint32_t ts         = 0;
    uint32_t local_ts   = 0;
    om::mc::RouteType route = om::mc::RouteType::Unknown;
    bool     hops_known = false;
    uint8_t  hops       = 0;
    uint8_t  hash_size  = 0;
    uint8_t  path_bytes = 0;
    uint8_t  path[meshcore::kMaxPath] = {0};
    uint16_t frame_len  = 0;
    int8_t   signal_dbm = 0;   // S524: the packet's SIGNAL RSSI in dBm, 0 = unknown
    uint16_t copies     = 0;
    char     text[om::mc::kTextBytes] = {0};   // S524 r3: the STORED text, for Copy text
};

template <typename M>
void chatSelCopy(const M& m, ChatSelMsg* out) {
    out->found      = true;
    out->seq        = m.seq;
    out->outgoing   = m.outgoing;
    out->restored   = m.restored;
    out->ts         = m.ts;
    out->local_ts   = m.local_ts;
    out->route      = m.route;
    out->hops_known = m.hops_known;
    out->hops       = m.hops;
    out->hash_size  = m.hash_size;
    out->path_bytes = m.path_bytes;
    out->frame_len  = m.frame_len;
    out->signal_dbm = m.signal_dbm;
    out->copies     = m.copies;
    snprintf(out->text, sizeof(out->text), "%s", m.text);
    if (m.path_bytes > 0 && m.path_bytes <= sizeof(out->path)) memcpy(out->path, m.path, m.path_bytes);
}

}  // namespace

// --- step 3b slice 1: prove the MeshCore codec ON THE CHIP ------------------------------------------
// The host test proves the codec against an independent Python implementation. This proves the other half:
// that the SAME file, built against the IDF's own mbedTLS and PSA backend, produces the SAME bytes on the
// ESP32-P4. It uses the host test's public vector key (00,01,..,0f) — never a real channel key, which has no
// business being in a firmware image.
//
// Expected in the log (the vector the Python oracle and the host test both agree on):
//   hash 0xBE, frame 53 B starting 1540be2b1d0b22ff38... and ending ...2f4cb6bacb8f52, and the decode back
//   says EDCT / "hello from the tanmatsu".
static void toHex(char* out, const uint8_t* in, size_t n) {
    static const char* d = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i]     = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 0x0F];
    }
    out[2 * n] = '\0';
}

static void meshcoreSelfTest() {
    uint8_t key[meshcore::kKeyBytes];
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)i;

    meshcore::Channel ch;
    if (!meshcore::channelSetKey(ch, key, "selftest")) {
        ESP_LOGE(TAG, "mc codec: channelSetKey failed, no usable crypto backend");
        return;
    }

    uint8_t      frame[128];
    const size_t n = meshcore::buildGroupText(ch, 1750000000u, "EDCT", "hello from the tanmatsu", 2, frame,
                                              sizeof(frame));
    if (n == 0) {
        ESP_LOGE(TAG, "mc codec: buildGroupText failed (hash 0x%02X)", ch.hash);
        return;
    }
    char hex[2 * sizeof(frame) + 1];
    toHex(hex, frame, n);
    ESP_LOGI(TAG, "mc codec: hash 0x%02X frame %u B %s", ch.hash, (unsigned)n, hex);

    meshcore::View v;
    char           sender[32] = {0};
    char           text[64]   = {0};
    uint32_t       ts         = 0;
    if (!meshcore::decode(frame, n, &v) ||
        !meshcore::openGroupText(ch, v, sender, sizeof(sender), text, sizeof(text), &ts)) {
        ESP_LOGE(TAG, "mc codec: decode/open of our own frame FAILED");
        return;
    }
    ESP_LOGI(TAG, "mc codec: open ok, hash_size %u, from \"%s\", ts %u, text \"%s\"",
             (unsigned)v.hash_size, sender, (unsigned)ts, text);
}

extern "C" void app_main(void) {
    const int64_t app_boot_us = esp_timer_get_time();   // S551-F: the mem log's "10 s after boot"
    ESP_LOGI(TAG, "OM Lite (Tanmatsu) step-2 shell starting");
    // NVS is needed for the exit path (clearing the launcher's autostart) — init it ourselves: an AppFS
    // app boots fresh and does not inherit the launcher's initialisation.
    {
        esp_err_t r = nvs_flash_init();
        if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            nvs_flash_erase();
            r = nvs_flash_init();
        }
        if (r != ESP_OK) ESP_LOGW(TAG, "nvs_flash_init: %s", esp_err_to_name(r));
    }
    // S534: read the radio settings BEFORE time_source::begin() — the time zone is one of them. This is also
    // where the migration rule runs: an existing identity with no mcrad keys gets exactly today's plan, 2-byte
    // path hash and CET, with no prompt.
    om::radiosettings::begin();
    // S552-H: the saved region list (NVS mcch/regions); first start seeds si, eu, europe.
    om::regions::begin();
    clearLauncherAutostart();   // Filip S499: no autostart, ever — every boot shows the menu
    // S516/EST-480: our "Wi-Fi at boot" choice. Off writes system/ntp=0 ONLY on a real difference (the
    // launcher already reads a missing key as off); On leaves the launcher's key alone. One log line either way.
    wifiBootAtStart();
    meshcoreSelfTest();         // step 3b: the wire codec must produce the same bytes as the host/Python

    // ---- badge-bsp: display, input, power. This is what an AppFS app inherits; the launcher's own VFS
    // mounts are NOT inherited, so the SD is mounted here.
    // The proven shape on this board (WadaMesh variants/tanmatsu app main.cpp:315): badge-bsp brings up
    // the panel + input + power, and the ONE field we ask for is RGB565 (what screen.cpp writes).
    const bsp_configuration_t bspcfg = {
        .display = {.requested_color_format = BSP_DISPLAY_COLOR_FORMAT_16_565RGB, .num_fbs = 2},
    };
    esp_err_t init = bsp_device_initialize(&bspcfg);
    if (init != ESP_OK) ESP_LOGE(TAG, "bsp_device_initialize failed: %s", esp_err_to_name(init));
    if (bsp_input_get_queue(&g_input_queue) != ESP_OK) {
        ESP_LOGE(TAG, "no input queue");
        g_input_queue = nullptr;
    }
    // S525 r6: the user's chosen brightness, not a fixed 100. begin() reads mcset/bright (an absent key is
    // 100, an out-of-range stored byte is clamped into 10..100) and the SAME value is what screenLightsOn()
    // will restore after a screen-off.
    // S526 rB: begin() returns the USER step; the panel takes the curved PWM (core/brightness.h's ONE table).
    // g_disp_bright keeps the STEP, so the wake restore maps it again.
    g_disp_bright = om::brightstore::begin();
    bsp_display_set_backlight_brightness(tm::bright::pwmPercent(g_disp_bright));
    ESP_LOGI(TAG, "[screen] brightness %u %% (PWM %u %%) at start", (unsigned)g_disp_bright,
             (unsigned)tm::bright::pwmPercent(g_disp_bright));

    // S555: the open chat's message text size (NVS mcset/msgsize, absent = Small = today's chat). The live
    // value is read by the wrap/scroll and the drawing every frame, so a change needs no restart.
    om::msgsizestore::begin();
    ESP_LOGI(TAG, "[chat] message size %s at start", om::mc::msgSizeLabel(om::msgsizestore::value()));

    // S552-L: the saved screen auto-off choice (mcset/autooff). Absent = Off, so existing devices keep
    // their NVS untouched; the live timer starts when the loop is about to start, below.
    g_screen_idle_prefs.begin(screenIdlePrefRead, screenIdlePrefWrite, nullptr);
    g_screen_idle_prefs.load();
    ESP_LOGI(TAG, "[idle] screen auto-off %s", g_screen_idle_prefs.choiceLabel());

    // S515/EST-468: the LEDs belong to the system in automatic mode; a previous run (or the launcher's own
    // state) must never leave them dark, so automatic mode is re-asserted here and owned only while blinking.
    om::led::begin();
    om::led::startTask();

    // S502: the clock, before anything that stamps a time. It must come AFTER bsp_device_initialize (the RTC
    // lives in the CH32 coprocessor, which the BSP brings up) and after nvs_flash_init (the stored floor).
    // Nothing after this point may call time() and get 1970 without the log having said so first.
    om::time_source::begin();

    powerCycleC6();          // never inherit the launcher's C6 session
    // …and re-attach: the cycle breaks the link esp-hosted built in its constructor before app_main.
    // Without this every custom RPC (the radio's) times out — the S500 bug, v10.
    hostedConnectC6();
    // S526 rC: the Wi-Fi status probe (main/wifi_status.cpp) reads esp_wifi_sta_get_ap_info() on its own task.
    // S526 review (Claude): NOT started. This app never calls esp_wifi_init/esp_wifi_start (the C6 is power-
    // cycled at every start), so the only possible answer is "not started" = no icon, and the probe would put
    // one esp-hosted call every 30 s on the SAME C6 link the LoRa radio's RPCs use, unmeasured, for nothing.
    // Start it (om::wifi::begin()) in the same change that makes OM Lite start Wi-Fi itself. Until then
    // status() returns its default (Unknown), which the bar draws as no Wi-Fi icon (core/status_bar.h).

    loadFonts();
    // S514/EST-457: the emoji subset, parsed once with the L2's own table reader. A rejected blob logs
    // FAILED and leaves every emoji at today's behaviour; it must never take the app down.
    loadEmoji();
    const int64_t screen_begin_us = esp_timer_get_time();
    if (!g_screen.begin()) {
        ESP_LOGE(TAG, "screen allocation failed — stopping here rather than drawing garbage");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();   // back to the stock launcher
    }
#ifdef TM_CALIBRATION
    // One-shot panel calibration (S499): four landscape quadrants in pure R/G/B/W, a black border, a
    // black square at the landscape TOP-LEFT and a "BR" label at the bottom-right. Filip's description of
    // where those land tells us the real rotation/colour mapping in one round instead of guessing.
    {
        const int W = kTmW, H = kTmH;
        g_screen.fillRect(0, 0, W / 2, H / 2, 0xF800);        // landscape TL = RED
        g_screen.fillRect(W / 2, 0, W / 2, H / 2, 0x07E0);    // TR = GREEN
        g_screen.fillRect(0, H / 2, W / 2, H / 2, 0x001F);    // BL = BLUE
        g_screen.fillRect(W / 2, H / 2, W / 2, H / 2, 0xFFFF);   // BR = WHITE
        g_screen.frame(0, 0, W, H, 4, 0x0000);                 // black border all round
        g_screen.fillRect(0, 0, 96, 96, 0x0000);               // black square, landscape top-left
        drawTextCentred(g_screen, Face::Title, 48, 60, "TL", 0xFFFF);
        drawTextCentred(g_screen, Face::Title, W - 60, H - 24, "BR", 0x0000);
        g_screen.present();
        ESP_LOGI(TAG, "calibration pattern drawn (TL red / TR green / BL blue / BR white, black corner TL)");
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));   // stay up; keys are ignored in this build
    }
#endif

    // ---- S551-D: the OM Lite BOOT SPLASH (deep space mesh, scaled to 800x480) -----------------------
    // The first frame is drawn as soon as the framebuffer exists, before any boot step can block. Every
    // drawStartScreen() call below ticks the animation and updates the boot step text. Once the splash has
    // ended (the first-start preset picker ends it before the picker), the old plain start screen remains
    // as the fallback for "Starting the radio..." exactly as before.
    int64_t start_screen_us = 0;
    auto drawStartScreen = [&](const char* status) {
        if (om::bootsplash::active()) {
            om::bootsplash::tick(status);
            return;
        }
        g_screen.clear((uint16_t)kBg);
        drawTextCentred(g_screen, Face::Title, kTmW / 2, 216, "DON'T PANIC", kAcc);
        char ver[32];
        snprintf(ver, sizeof(ver), "OM Lite v%s", tm::kAppVersion);
        drawTextCentred(g_screen, Face::Body, kTmW / 2, 250, ver, kDim);
        if (status != nullptr && status[0] != '\0')
            drawTextCentred(g_screen, Face::Hint, kTmW / 2, kTmH - 26, status, kDim);
        g_screen.present();
    };
    om::bootsplash::begin(g_screen, g_input_queue, "Starting...");
    start_screen_us = esp_timer_get_time();
    ESP_LOGI(TAG, "splash first frame drawn (%lld ms after screen begin)",
             (long long)((start_screen_us - screen_begin_us) / 1000));
    drawStartScreen("Starting...");

    drawStartScreen("Mounting the SD card...");
    batteryPoll();
    mountSd();
    // Step 5: the chat history lives on the card, so it starts only once the card is mounted. A missing card is
    // not fatal: the app runs with RAM-only history and the log says so.
    drawStartScreen("Reading history...");
    om::sdhistory::begin();
    // S514/EST-450: the sound path starts HERE, after the card is mounted and after hostedConnectC6()
    // above has brought the C6 link up. The BSP already initialised the codec/I2S inside
    // bsp_device_initialize (common/badge_bsp_device.c:84); audioout::begin() takes that handle rather than
    // initialising a second channel. A failure is one log line and the app runs silent: no crash, no
    // boot block.
    drawStartScreen("Loading nodes and sound...");
    om::soundstore::begin();
    om::audioout::begin();
    // Boot is a normal event row but its stored default is Off (the L2's own default is Bell TK-TK).
    // This is the ONLY place the Boot event is raised: with the default it does nothing, and a sound
    // Filip chooses in Settings is what he hears on the next start.
    om::audioout::playEvent(tm::soundcfg::Event::Boot);
    // S513/EST-437: the contacts come back BEFORE the DM logs and before the radio task. That ordering matters:
    // the DM restore then finds its peer already in the table by its full key (instead of adding a prefix-only
    // row), and a DM from a node heard before the restart can be opened without waiting for its next advert.
    // S515/EST-464: the table now comes from the two node stores — radio.bin on /int (or the NVS fallback, with a
    // one-time migration) first, then the SD archive merged in by key.
    om::mc::nodeStorageBegin(g_sd_mounted);
    // S513/EST-434 item 4: restore the per-contact DM logs before the radio task exists, so nothing races it.
    om::mc::restoreDmHistory();
    // Step 6 slice 1: prove the pack path (index search, tile read, JPEG decode) with real tiles. central Slovenia,
    // because it is where this device actually is. No UI yet: the numbers in the log are the result.
    drawStartScreen("Opening the map...");
    om::maplink::begin();
    if (g_sd_mounted) om::maplink::probe(46.15, 14.99);
    // S506: the map is only fast because the P4's hardware JPEG codec does the tiles. Prove at boot that it agrees
    // with the software decoder, which is the one whose pixels were checked on the glass in S503.
    if (g_sd_mounted) om::maplink::verifyDecoders(46.15, 14.99);
    // S535 round V: the external GPS. Source Off (the default) initialises nothing: no UART driver, no USB host,
    // no port power. UART starts UART1 on the stored GPS pins (CATT or EXP); USB starts the host and the port's
    // boost supply.
    drawStartScreen("Starting the GPS...");
    om::gpslink::begin();

    // ---- the core: one owner, the registry, the router
    static tm::Core core;
    core.registry().add(g_om_lite);
    core.registry().add(g_ops_toc);       // LATER: listed, never startable
    core.registry().add(g_mesh_torry);    // LATER: listed, never startable
    // ---- S534: FIRST START on a FRESH device -------------------------------------------------------
    // The exact test is in om::radiosettings::begin(): no mcid/seed AND no mcrad key. Only then is the radio
    // NOT started yet and this full-screen picker shown. An existing device never reaches it (identity present).
    // Choosing a preset stays the ONLY way INTO the app; Esc opens the shared "Exit to launcher?" sheet (F5), so
    // a user who opened the app by mistake can leave instead of being trapped.
    if (om::radiosettings::firstStartPicker()) {
        drawStartScreen("Choose your radio preset");
        // S551-D: the splash ends BEFORE the full-screen preset picker, so the picker appears and works
        // exactly as before (the post-boot hold is not applied on a fresh device).
        om::bootsplash::finish();
        int psn = 0;
        const tm::SettingsSection* ps = radioPresetSections(&psn);
        tm::SettingsFrame pick_frame;
        pick_frame.reset(tm::kSettingsGeneralTab, 1);
        pick_frame.setBodyHeight(334);   // drawSettings' full-picker list height (480 - 24 - 122)
        pick_frame.focusFirst(ps, psn);
        char pick_title[64] = "Change radio?";
        int  pick_pending = -1;
        bool pick_dirty   = true;
        bool pick_exit_sheet = false;   // F5: the Esc sheet ("Exit to launcher?") is open, not the preset one
        char pick_clock[12] = "--:--:--";   // S551-F: seconds tick on this status bar too
        for (;;) {
            if (pick_dirty) {
                om::ui::SettingsView sv;
                snprintf(pick_clock, sizeof(pick_clock), "%s", om::time_source::hhmmss());
                snprintf(sv.clock, sizeof(sv.clock), "%s", pick_clock);
                sv.battery_pct   = -1;   // the picker needs no battery; the bar draws its clock only
                sv.full_picker   = true;
                sv.picker_title  = "Choose your radio preset";
                sv.picker_line   = "Pick the one your local MeshCore mesh uses. You can change it later in Settings.";
                sv.sections      = ps;
                sv.section_count = psn;
                sv.core          = &core;
                sv.focus         = pick_frame.focus;
                sv.scroll        = pick_frame.scroll;
                sv.confirm       = pick_frame.confirmOpen();
                if (pick_exit_sheet) {
                    // F5: the SAME shared sheet every leave uses; Apply runs leaveToLauncher().
                    sv.confirm_title  = tm::kFirstStartExitTitle;
                    sv.confirm_text   = tm::kFirstStartExitText;
                    sv.confirm_apply  = tm::kFirstStartExitApply;
                } else {
                    sv.confirm_title  = pick_title;
                    sv.confirm_text   = "A node on a different preset than the mesh hears nothing. Use only the preset "
                                        "for your region and your radio's band.";
                    sv.confirm_apply  = "Use preset";
                }
                sv.confirm_danger = false;
                sv.confirm_cancel = pick_frame.confirm_cancel;
                om::ui::drawSettings(g_screen, sv);
                g_screen.present();
                pick_dirty = false;
            }
            bsp_input_event_t ev = {};
            if (g_input_queue == nullptr) {
                vTaskDelay(pdMS_TO_TICKS(250));
                if (strcmp(pick_clock, om::time_source::hhmmss()) != 0) pick_dirty = true;
                continue;
            }
            if (xQueueReceive(g_input_queue, &ev, pdMS_TO_TICKS(250)) != pdTRUE) {
                if (strcmp(pick_clock, om::time_source::hhmmss()) != 0) pick_dirty = true;
                continue;
            }
            const tm::Key k = mapKey(ev);
            if (pick_frame.confirmOpen()) {
                const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                       : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                       : (k == tm::Key::Left) ? tm::SetKey::Left
                                       : (k == tm::Key::Right) ? tm::SetKey::Right
                                                               : tm::SetKey::None;
                const tm::SettingsKeyResult r = tm::settingsKey(pick_frame, sk, nullptr, 0);
                if (r.event == tm::SettingsEvent::ConfirmApplied) {
                    if (tm::firstStartConfirmLeaves(pick_exit_sheet ? tm::FirstStartConfirm::Exit
                                                                    : tm::FirstStartConfirm::Preset)) {
                        pick_exit_sheet = false;
                        ESP_LOGI(TAG, "first start: exiting to the launcher (confirmed)");
                        leaveToLauncher();   // the app's ONE existing "Reboot to launcher" path
                        continue;            // unreachable: leaveToLauncher() restarts
                    }
                    if (pick_pending >= 0 && om::radiosettings::setPreset(pick_pending)) {
                        ESP_LOGI(TAG, "first start: preset chosen; the radio may start");
                        break;
                    }
                    om::ui::noticeSet("Preset not saved: storage error", 3000);
                    pick_pending = -1;
                    pick_dirty   = true;
                } else if (r.event == tm::SettingsEvent::ConfirmCancelled) {
                    pick_pending    = -1;
                    pick_exit_sheet = false;
                    pick_dirty      = true;
                }
            } else if (k == tm::Key::Up || k == tm::Key::Down) {
                pick_frame.focus = tm::settingsFocusMove(ps, psn, pick_frame.focus,
                                                         k == tm::Key::Down ? 1 : -1);
                pick_frame.scroll = tm::settingsScrollFor(ps, psn, pick_frame.focus, pick_frame.scroll, 334);
                pick_dirty = true;
            } else if (k == tm::Key::Enter) {
                const tm::SettingRow* row = tm::settingsRowAt(ps, psn, pick_frame.focus);
                if (row != nullptr && tm::radioPresetIndexValid((int)row->id)) {
                    pick_pending    = (int)row->id;
                    pick_exit_sheet = false;
                    snprintf(pick_title, sizeof(pick_title), "Change radio to %.40s?",
                             tm::kRadioPresets[pick_pending].title);
                    pick_frame.beginConfirm(0);   // opens on Cancel
                    pick_dirty = true;
                }
            } else if (k == tm::Key::Esc && tm::firstStartEscAsksExit(pick_frame.confirmOpen())) {
                // F5: a user who opened the app by mistake can leave; choosing a preset stays the ONLY way in.
                pick_pending    = -1;
                pick_exit_sheet = true;
                pick_frame.beginConfirm(0);   // opens on Cancel
                pick_dirty = true;
                ESP_LOGI(TAG, "first start: Esc asks before exiting to the launcher");
            }
        }
    }
    drawStartScreen("Starting the radio...");
    core.start("om-lite");   // the menu shows it running, like the approved preview
    // S551-D: boot is done. Hold the splash for its real animation (2000 ms, min 1500, hard cap 2500, in
    // core/boot_splash_logic.h) unless a key already ended it. Every key pressed during the splash is
    // swallowed, never sent to the first page.
    const uint32_t splash_boot_done_ms = (uint32_t)(esp_timer_get_time() / 1000);
    while (om::bootsplash::active() &&
           !om::bootsplash::mayEnd((uint32_t)(esp_timer_get_time() / 1000), splash_boot_done_ms)) {
        om::bootsplash::tick();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    om::bootsplash::finish();
    int64_t om_started_us = esp_timer_get_time();

    // ---- the start menu's three app cards (S513/EST-432), Filip's names and order. `running` is kept in
    // step with the registry by the key branch below; `memory`/`uptime` are the two numbers the old detail
    // pane carried.
    char om_mem[48]    = "";
    char om_uptime[32] = "";
    MenuCard cards[3] = {
        {"OM Lite", "mesh companion", true, true, om_mem, om_uptime, "radio 868 · MeshCore session · SD history"},
        {"OPS-TOC", "field ops map & checklists", false, false, nullptr, nullptr,
         "not built yet"},
        {"Mesh-Torry", "the territory game", false, false, nullptr, nullptr,
         "not built yet"},
    };
    const char* const kCardIds[3]  = {"om-lite", "ops-toc", "mesh-torry"};
    const tm::Page    kCardHome[3] = {tm::Page::Nodes, tm::Page::Launcher, tm::Page::Launcher};
    int               menu_focus   = 0;   // OM Lite, as Filip wants the focus to start
    // S516 (Claude; Filip: "ESC on our launcher restarts Tanmatsu.. So pls add confirmation pop-up", and "this
    // time 'OK' can be default"): Esc on the Launcher asks first. S526 rB: the sheet is "Reboot to launcher?"
    // and its main button is "Reboot" (the action was always a reboot into the stock launcher). It opens on
    // Reboot (the one sheet that does not start on Cancel); Left/Right move, Enter answers, a second Esc cancels.
    bool              leave_confirm_open = false;
    // S525: three choices now — 0 Cancel, 1 Power off, 2 Reboot (om::ui::ConfirmPick). It opens on REBOOT, the
    // one sheet that does not start on Cancel (Filip's rule for this sheet).
    uint8_t           leave_confirm_pick = om::ui::kConfirmPickApply;
    // S525: a hold's PowerOff is a one-way door. Once the goodbye has started, NOTHING on the main task may
    // START a new SD/NVS write (the CH32 may cut mid-write; the files are cut-safe, but a new record is not
    // wanted). Read by contactsPersistTick/saveMapLastView/volumeTick below.
    bool              powering_off = false;

    auto refreshOmNumbers = [&]() {
        const size_t bytes = core.alloc().stats("om-lite").bytes;
        snprintf(om_mem, sizeof(om_mem), "%.1f KB requested", (double)bytes / 1024.0);
        if (!cards[0].running || om_started_us < 0) {
            snprintf(om_uptime, sizeof(om_uptime), "up < 1 m");
            return;
        }
        const int64_t secs = (esp_timer_get_time() - om_started_us) / 1000000;
        if (secs < 60) snprintf(om_uptime, sizeof(om_uptime), "up < 1 m");
        else if (secs < 3600) snprintf(om_uptime, sizeof(om_uptime), "up %d m", (int)(secs / 60));
        else snprintf(om_uptime, sizeof(om_uptime), "up %d h %d m", (int)(secs / 3600), (int)((secs / 60) % 60));
    };
    refreshOmNumbers();

    // S513/EST-432: the head's right slot can be taken by a short notice (the EST-428 pattern) — Enter on a
    // LATER card says why nothing happened, for three seconds, and then the core line returns.
    char    launcher_notice[64]      = {0};
    int64_t launcher_notice_until_us = 0;

    char battery[8];
    bool charging = false;
    batteryStrings(battery, sizeof(battery), &charging);

    LauncherView view;
    view.cards      = cards;
    view.card_count = 3;
    view.focused    = menu_focus;
    view.right_head = om::radio::statusText();   // step 3a: live, rebuilt every 2 s in the loop
    snprintf(view.clock, sizeof(view.clock), "%s", om::time_source::hhmmss());   // S502/S551-F: HH:MM:SS or "--:--:--"
    view.battery_pct = g_batt.battery_available ? (int)(g_batt.remaining_percentage + 0.5f) : -1;
    view.charging    = charging;
    snprintf(view.battery, sizeof(view.battery), "%s", battery);

    // S552-L: remember when a full frame of a page really reached the panel. The status-bar-only path is
    // only allowed after that (the same page); anything else falls back to the full present.
    om::ui::RepaintTracker repaint;
    drawLauncher(g_screen, view);
    if (g_screen.present()) repaint.fullPresented((int)tm::Page::Launcher);
    // S551-D: how long the splash (first blit to the launcher's first frame) was really on the glass.
    ESP_LOGI(TAG, "first frame drawn (%dx%d); splash visible %lld ms", kTmW, kTmH,
             (long long)((esp_timer_get_time() - start_screen_us) / 1000));

    // ---- the pages beyond the Launcher (S502, step 4) -----------------------------------------------
    // WHO is on screen is the core router's business (symbol keys, Esc and the history). What each page keeps
    // for itself lives here: its cursor, whether a channel is open, and the composer's text.
    constexpr size_t kChatPreview = 96;   // one "sender: text" line for the channel list
    static int nodes_focus = 0;
    // S514/EST-449: the Nodes search. SESSION-ONLY on purpose (never NVS): the query, its byte length and
    // which half of the page owns the keys live as long as the app does, so leaving the page and coming
    // back keeps the search. `nodes_focus` above is an index into the FILTERED list.
    char   nodes_query[om::ui::kNodeQueryBytes] = {0};
    size_t nodes_query_len = 0;
    size_t nodes_query_cursor = 0;   // S526 rG: caret byte index (UTF-8 safe)
    static bool nodes_bar = false;   // true = the search bar has the focus; false = the list does
    // S515/EST-465: the store view (Left/Right), session-only like the search. A view change re-seats the ack
    // dwell on the new first row WITHOUT acking it (entry alone acks nothing).
    static om::ui::NodeView nodes_view         = om::ui::kNodeViewDefault;
    static bool             nodes_view_changed = false;
    // S514/EST-455: the node menu. `node_menu_index` is the STORE row the menu belongs to — not the focused
    // position — so an advert or a re-sort cannot make the sheet act on somebody else. The focus follows that
    // row after a favourite toggle (core/node_menu.h::nodeMenuFocusFollow).
    static bool node_menu_open  = false;
    static int  node_menu_focus = 0;
    // S514/EST-456: the last trace's hop list stays up until Esc or another node is traced.
    static bool node_trace_shown = false;
    // S556: the shared repeater Ping sheet, opened from this page's node menu (same engine/sheet as the Map).
    static bool node_ping_open   = false;
    static int  node_ping_scroll = 0;
    static int  node_menu_index = -1;
    // S515/EST-461: the NEW contact's frozen order + the ack dwell. `nodes_frozen` is a snapshot of STORE rows
    // taken when the page OPENS (so an acked row keeps its place until the user leaves), and `nodes_ack` is the
    // 1.5 s rest timer. `nodes_key_moved` is raised by the key handlers below and by the own-key hook, and the
    // loop resolves it into one ack — so a move acks without every handler knowing about the rule.
    static om::ui::NodesFrozen nodes_frozen;
    static om::ui::NodesAck      nodes_ack;
    static bool                  nodes_key_moved = false;
    static tm::Page              nodes_page_prev = tm::Page::Launcher;
    // S513/EST-430: the Chat list is two columns of cards, so the selection is a (column, row) pair like the model
    // in core/chat_cards.h. `chat_focus` is the row in the Channels column (and therefore the channel index);
    // `chat_dm_focus` is the row in the Direct messages column, which cannot be focused while it has no cards.
    static int chat_col = om::mc::kColChannels;
    // S514/EST-444: these variables are `static` so the module's onTop hook (installed below, next to the
    // page state it acts on) can be a captureless lambda. S514/EST-454 added the focus/scroll fields to
    // that list because "already at the top" now also resets the selection.
    static int chat_focus  = 0;
    int    chat_dm_focus   = 0;
    // The Direct messages column's model. There is no TXT_MSG receive or send in this app yet, so the count is 0
    // and the page draws the L2's "No direct messages yet" line; a DM slice fills this and the view's dms[] and
    // nothing in the layout moves.
    int    chat_dm_count   = 0;
    // Each column scrolls by itself to keep its focused card visible (core/chat_cards::cardScroll).
    static int chat_card_scroll[om::mc::kCardCols] = {0, 0};
    static bool chat_open  = false;
    // S513/EST-434: when the open chat is a DM thread, who it is. `chat_dm_pub` is the thread key; a restored thread
    // may still be prefix-only until an advert fills the rest in (mc_link's rebind).
    static bool    chat_dm_open     = false;
    static uint8_t chat_dm_pub[32]  = {0};
    char   chat_dm_name[32] = "";
    // How many messages the open chat is scrolled BACK from the newest (0 = pinned to the bottom). S515/EST-469:
    // this is no longer a free scroll — it follows the selection box only, and with no box it is 0. The two
    // counters the free scroll needed (its furthest-back limit and the seen count that kept arrivals from dragging
    // the view) went with it: nothing clamps this any more, and a message arriving above the box does not move it.
    static int chat_scroll = 0;
    // Step 6: the Map page's view. wx/wy are the world pixel at the top-left of the map area; -1 means
    // "not placed yet", which the first draw places from the MAP settings at the chosen Start zoom
    // (S514/EST-447; S529 N1: the choices are My position — the new default — Last position or Ljubljana).
    int64_t map_wx = -1, map_wy = -1;   // SOURCE-level at zoomSourceZ(map_z2)
    // S531: zoom in HALF STEPS (z2 = 2 * zoom). The stored Start zoom is a whole level, so this starts even.
    int     map_z2  = 2 * om::map::startZoomFromStored((uint32_t)om::maplink::mapStartZoom(), true);
    // S529 N2: FOLLOW ('c'). RAM only — never an NVS byte — and the transitions are core/map_focus.h
    // (mapFollowCentre/Pan/Zoom/Position, host-tested). `seen_*` is the My position the follow logic last saw,
    // so a change from ANY source (the manual pick today, GPS later) is one comparison, not a callback.
    bool     map_follow         = false;
    bool     map_follow_seen_set = false;
    int32_t  map_follow_lat_e6  = 0;
    int32_t  map_follow_lon_e6  = 0;
    // S535 V: a GPS fix moves continuously; FOLLOW re-centres at most once a second AND only when the marker
    // moved >= 2 SCREEN px, so a stationary GPS does not repaint the map for noise.
    uint32_t map_follow_last_centre_ms = 0;
    // The one wording for "there is nothing to follow" (2.5 s). Local only: it names a Settings row, not a place.
    static const char* const kMapNoMyPos = "My position is not set: Settings \xE2\x80\xBA MAP \xE2\x80\xBA My position";
    // The last-position write's state: the monotonic ms of the last successful write (0 = none this boot) and
    // whether the view has moved since. The RULE is core/map_settings.h::lastPositionWriteDue (time passed in).
    uint32_t map_last_write_ms = 0;
    bool     map_view_changed  = false;
    // S525 r4: 'p' marks the centre it took for 2 s (0 = no mark); then one repaint clears it.
    uint32_t map_my_centre_until_ms = 0;
    // S515/EST-466: the node the node menu's Map item centred on. Its marker carries a gold ring until the user
    // pans or zooms (then the map is no longer "about" that node). The key is copied, never a row index: a store
    // write can move a row but never a key.
    uint8_t  map_highlight_pub[32] = {0};
    bool     map_highlight         = false;
    // S524 r5/r8: the HEARD panel. `d` opens it ON THE MAP, Tab moves the focus to the LIST, Up/Down pick,
    // Enter opens the transmission menu, `a` switches all/messages+adverts, Esc steps back, `t` is the trace
    // overlay. The selected row's path is drawn whenever the panel is open (there is no separate pin state).
    bool     map_panel_open   = false;
    // S527 rA: the panel's two tabs and the NODES selection. The tab is NOT reset when D opens the panel: the
    // ticket asks for "the tab used last in this boot" (start HEARD). The NODES selection is a KEY, and
    // `map_nodes_sel_valid` is the "nothing selected" state the panel opens in.
    int      map_panel_tab    = om::ui::kMapTabHeard;
    int      map_nodes_count  = 0;
    int      map_nodes_sel    = 0;
    int      map_nodes_scroll = 0;
    bool     map_nodes_sel_valid = false;
    uint8_t  map_nodes_sel_pub[32] = {0};
    bool     map_traces       = true;    // S527 v108 (Filip): traces ON at every start; T still toggles
    bool     map_show_all     = false;
    // S526 rB: PICK MODE. A fixed crosshair at the centre; arrows pan, +/- zoom, Enter saves, Esc cancels.
    // `map_pick_return_settings` remembers door (a) (Settings > MAP > My position): after Enter/Esc the app
    // goes back to Settings on the SAME row. Door (b) (Map's 'p') stays on the Map.
    bool     map_pick                 = false;
    bool     map_pick_return_settings = false;
    // S552-Q: 'p' opens the Position source pop-up (GPS / Pick on map) before any pick mode. The door flag
    // says which door started pick mode: SavePick from the 'p' pop-up also selects Picked; Settings never does.
    bool     map_pos_popup       = false;
    int      map_pos_popup_focus = 0;
    om::ui::PickDoor map_pick_door = om::ui::PickDoor::None;
    int      map_panel_sel    = 0;
    int      map_panel_scroll = 0;
    // S524 r6: the box follows the selected TRANSMISSION by fingerprint, not this newest-first index (which moves
    // whenever a packet arrives). map_panel_sel is re-found from this on every draw and key. The fingerprint is
    // also what the map draws the selected path from.
    uint32_t map_panel_fp     = 0;
    // S524 r8: the two focus places and the transmission menu / sheets. All line buffers are `static` so the
    // main task's 16 KB stack only ever holds the small view struct.
    bool     map_panel_list   = false;   // false = MAP has the keys, true = LIST
    bool     map_menu_open    = false;
    int      map_menu_focus   = 0;
    int      map_menu_count   = 0;
    int      map_sheet        = 0;       // 0 = none, 1 = hop list, 2 = Details, 3 = Ping
    int      map_sheet_count  = 0;
    int      map_sheet_scroll = 0;       // S556: first visible Ping-sheet row (Up/Down)
    uint32_t map_menu_fp      = 0;
    int      map_menu_sender  = -1;      // the unique positioned sender, -1 = none
    // S527 rA: the NODES row's menu names its node by KEY (the row can move under it). These are only read
    // when map_menu_nodes is true; the transmission menu leaves them alone.
    bool     map_menu_nodes   = false;
    uint8_t  map_menu_node_pub[32] = {0};
    static om::ui::RxMenuRow  map_menu_rows[om::ui::kMaxRxMenuRows];
    static om::ui::RxSheetLine map_sheet_lines[om::ui::kRxSheetMaxRows];
    char     map_menu_title[40] = "";
    char     map_menu_sub[48]   = "";
    char     map_sheet_title[40] = "";
    char     map_sheet_sub[48]   = "";
    // S515/EST-469: the message selection, its menu, and the Info sheet. The shell keeps only the SELECTED
    // message's identity (its seq) and the sheets' focus: everything else is read from the store on demand under
    // its lock, so a message evicted while a sheet is open cannot leave a stale copy on the screen.
    // `static` for the same reason the chat state above is: the module's onTop hook (installed below) closes an
    // inner level from a captureless lambda, and leaving the chat must also drop the box.
    static bool     chat_sel        = false;
    static uint32_t chat_sel_seq    = 0;
    static int      chat_sel_index  = -1;   // where that seq is in the current list, recomputed on every draw
    static bool     chat_menu_open  = false;
    static int      chat_menu_focus = 0;
    static bool     chat_info_open  = false;
    // S533 rR: a whole 6-part message must fit (6 x 158 body + prefixes), so 1024 bytes, not 120. Static keeps
    // that kilobyte off the main task's 8 KB stack (the same reason ChatView is a static storage slot).
    static char composer[1024] = {0};
    size_t composer_len  = 0;
    size_t composer_cursor = 0;   // S526 rG: byte index into composer (UTF-8 safe)
    // S516/EST-481: the composer's mention mode and its name picker. `static` for the same reason as the rest of
    // the chat state: the module's own-key hook (a captureless lambda) resets it when it closes the chat.
    // `chat_mention` = the draft ends in an OPEN "@[typed]"; `chat_mention_pick` = the suggestion pop-up is up
    // (Esc closes the pop-up only). The rows are COPIES: the node table is read under StoreLock for at most the
    // duration of the copy, and nothing here ever points into it after that lock is released.
    static bool             chat_mention      = false;
    static bool             chat_mention_pick = false;
    static int              chat_mention_focus = 0;
    static int              chat_mention_count = 0;
    static om::ui::MentionRow chat_mention_rows[om::ui::kMentionPickRows];
    // S513: a short-lived line for the one thing the composer cannot say by itself — that a send was REFUSED
    // because the radio's queue is full, or because a DM's peer has no key yet. The text stays in the composer;
    // this says why nothing left. `chat_notice_buf` holds the one message that has to name the peer (EST-441).
    const char* chat_notice          = nullptr;
    int64_t     chat_notice_until_us = 0;
    char        chat_notice_buf[80]  = {0};

    auto clockText = []() { return om::time_source::hhmmss(); };

    // The measure the wrap needs (S503): the real body font, over a byte range rather than a C string. A null
    // font measures 0, so every character would "fit" — the screen then clips the line, which is the old
    // behaviour and never worse than dropping the text.
    auto measureBody = [](void* ctx, const char* ptr, int len) -> int {
        const om::ui::Font* f = (const om::ui::Font*)ctx;
        return (f != nullptr && f->ready()) ? f->textWidthRange(ptr, len) : 0;
    };

    // ---- Settings (EST-445, per-app tabs S514/EST-448) ---------------------------------
    // The frame's decisions are core/settings.h (host-tested); every tab's CONTENT is data: General from
    // this shell, each app from Module::settings. The value getters read the real sources on every draw:
    //   NODE .... mcid/name (om::mc::nodeName), mcid seed's public key (om::mc::publicKeyHex)
    //   ADVERT .. mcid/advint (om::mc::advertIntervalSeconds) mapped by core/settings.h
    //   RADIO ... om::radiosettings::plan/txPower/pathHash, the exact values radio_link.cpp pushes and the
    //             advert/channel frames are built with (NVS mcrad; migrated to kSloPlan / 2 B on an old install)
    //   DEVICE .. time_source::hhmmss/currentSource (S552 K5), g_sd_mounted + sdhistory::ready, mc_store's
    //             contact count,
    //             tm::kAppVersion, om::radiosettings::timeZoneIndex, heap_caps_get_free_size (internal / PSRAM)
    tm::SettingsFrame settings_frame;
    g_settings_frame = &settings_frame;   // S516/EST-478: the own-key hook's handle (see its comment)
    tm::Page           settings_return_page = tm::Page::Launcher;   // Esc returns HERE, not always the menu
    // S514/EST-446: one shared field, so it must hold a pasted base64 key (24 chars) as well as a name.
    char               settings_draft[64] = {0};
    size_t             settings_draft_len = 0;
    size_t             settings_draft_cursor = 0;   // S526 rG: caret byte index (UTF-8 safe)
    char               settings_pending_name[tm::kNodeNameMaxBytes + 1] = {0};

    static tm::SettingsTabDef settings_tabs[tm::kSettingsMaxTabs];
    int                       settings_tab_count = 0;

    auto refreshSettingsTabs = [&]() {
        settings_tab_count = tm::settingsTabDefs(core.registry(), settings_tabs, tm::kSettingsMaxTabs);
    };
    refreshSettingsTabs();

    // The current tab's sections. General is the core's; every other tab asks its module through the hook.
    // A nullptr/0 answer is valid and is what the one honest line draws.
    auto settingsSectionsForTab = [&](int tab, int* count) -> const tm::SettingsSection* {
        if (tab <= tm::kSettingsGeneralTab) return generalSettings(count);
        if (tab < settings_tab_count) return tm::settingsTabContent(settings_tabs[tab], core, count);
        if (count != nullptr) *count = 0;
        return nullptr;
    };

    // A stopped module still SHOWS its stored settings; only an action that needs it running is refused.
    auto settingsTabRunning = [&](int tab) -> bool {
        if (tab <= tm::kSettingsGeneralTab) return true;   // the core
        if (tab < settings_tab_count && settings_tabs[tab].module != nullptr)
            return core.registry().isRunning(settings_tabs[tab].module->id);
        return false;   // a LATER module
    };

    auto drawSettingsPage = [&]() {
        refreshSettingsTabs();
        // A registry that shrank must not leave the frame on a tab that no longer exists.
        settings_frame.tab = tm::settingsTabIndex(settings_frame.tab, settings_tab_count);
        int n = 0;
        const tm::SettingsSection* sections = settingsSectionsForTab(settings_frame.tab, &n);
        if (settings_frame.focus < 0 || settings_frame.focus >= tm::settingsElementCount(sections, n))
            settings_frame.focusFirst(sections, n);
        om::ui::SettingsView sv;
        snprintf(sv.clock, sizeof(sv.clock), "%s", clockText());
        sv.battery_pct   = view.battery_pct;
        sv.charging      = view.charging;
        sv.tabs          = settings_tabs;
        sv.tab_count     = settings_tab_count;
        sv.tab           = settings_frame.tab;
        sv.sections      = sections;
        sv.section_count = n;
        sv.core          = &core;
        sv.tab_running   = settingsTabRunning(settings_frame.tab);
        sv.focus         = settings_frame.focus;
        sv.scroll        = settings_frame.scroll;
        sv.sub_page      = settings_frame.subPage();
        // S514/EST-451: the Volume row's hint bar carries '+' / '-'. Only a ROOT row can be the Volume row:
        // a sub-page has its own focus index into a different list. S552 K3: Screen brightness and TX power
        // are stepper rows too (Left/Right changes them, so the bar says so instead of "l/r tab").
        sv.volume_row  = false;
        sv.stepper_row = false;
        if (!settings_frame.subPage() && settings_frame.tab == tm::kSettingsGeneralTab) {
            const tm::SettingRow* frow = tm::settingsRowAt(sections, n, settings_frame.focus);
            sv.volume_row  = (frow != nullptr && frow->id == kSetRowSoundVolume);
            sv.stepper_row = (frow != nullptr &&
                              (frow->id == kSetRowScreenBright || frow->id == kSetRowTxPower));
        }
        sv.radio_picker_open = (g_radio_pick_kind != RadioPickKind::None);
        sv.info_list         = false;
        sv.sub_title     = "Node name";
        sv.draft         = settings_draft;
        sv.draft_len     = settings_draft_len;
        sv.draft_cursor  = settings_draft_cursor;
        // S529 M4: the picker is drawn by drawSettings; the hint bar's chip comes from the one field decision.
        sv.picker        = &g_emoji_picker;
        // S514/EST-446: a chat LIST sub-page draws its own sections with the frame's own row renderer;
        // a chat TEXT page draws the shared field with that page's rules. The General Name editor keeps
        // the defaults above.
        if (settings_frame.subPage() && g_chat_field != ChatField::None) {
            sv.sections      = nullptr;
            sv.section_count = 0;
            sv.sub_title     = g_chat_title;
            sv.sub_emoji     = om::emoji::fieldTakesEmoji(emojiFieldForChatField(g_chat_field));
            switch (g_chat_field) {
                case ChatField::Tag:
                    sv.sub_hint = "One #, no spaces; A-Z becomes a-z. 30 characters maximum";
                    // S556 C-B9: 30 typed bytes; the canonicaliser adds the leading '#' inside the 31-byte cap.
                    sv.sub_max  = meshcore::kChannelTagMax - 1;
                    break;
                case ChatField::KeyB64:
                    sv.sub_hint = "Base64 of 16 bytes; spaces are ignored, = ends the text";
                    sv.sub_max  = 64;
                    break;
                case ChatField::ScopeRegion:
                    sv.sub_hint = "Region, #tag characters, 30 maximum; case matters";
                    sv.sub_max  = meshcore::kScopeNameMax;
                    break;
                default:
                    sv.sub_hint = "Allowed: letters, digits, space; no [ ] \\ : , ? *";
                    sv.sub_max  = tm::kNodeNameMaxBytes;
                    break;
            }
        } else if (settings_frame.subPage() && g_radio_freq_edit) {
            // S535 U: the shared text page on Frequency. Digits and one '.', 3 decimals; the 915 MHz
            // warning appears while the draft is inside 902-928.
            sv.sections      = nullptr;
            sv.section_count = 0;
            sv.sub_title     = "Frequency (MHz)";
            sv.sub_hint      = "863-870 or 902-928 MHz; digits and one '.', up to 3 decimals";
            sv.sub_max       = 10;
            uint32_t hz = 0;
            bool w915 = false;
            if (tm::radioFrequencyFromText(settings_draft, &hz, &w915) == tm::RadioFreqParse::Ok && w915)
                sv.sub_warning = "915 MHz band: only for 915 MHz hardware; not allowed in the EU.";
        } else if (settings_frame.subPage() && g_sound_sub) {
            // S514/EST-450: the per-event picker. Same row renderer as every tab, grouped by the L2's
            // shapes. The sub-title names the event; the row's value says "now" (stored) or "preview".
            int sn = 0;
            sv.sections      = soundSubSections(&sn);
            sv.section_count = sn;
            sv.sub_title     = tm::soundcfg::eventLabel((tm::soundcfg::Event)g_sound_event);
            sv.focus         = g_sound_sub_focus;
            sv.scroll        = g_sound_sub_scroll;
        } else if (settings_frame.subPage() && g_nodes_list) {
            // S514/EST-447: the NODES list sub-page. Same row renderer as a tab; the focus/scroll are its own.
            int sn = 0;
            sv.sections      = nodesSubSections(&sn);
            sv.section_count = sn;
            sv.sub_title     = "Remove from radio";
            sv.focus         = g_nodes_sub_focus;
            sv.scroll        = g_nodes_sub_scroll;
        } else if (settings_frame.subPage() && g_radio_sub != RadioSub::None) {
            // S534: the preset (27 titles + description) or time-zone (15 names) list. Same row renderer and
            // the same sub-page key arithmetic as every other list; only the rows differ.
            int sn = 0;
            sv.sections      = (g_radio_sub == RadioSub::Preset) ? radioPresetSections(&sn)
                                                                 : radioTimeZoneSections(&sn);
            sv.section_count = sn;
            sv.sub_title     = (g_radio_sub == RadioSub::Preset) ? "Region / preset" : "Time zone";
            sv.focus         = g_radio_sub_focus;
            sv.scroll        = g_radio_sub_scroll;
        } else if (settings_frame.subPage() && g_chat_sub != ChatSub::None) {
            int sn = 0;
            sv.sections      = chatSubSections(&sn);
            sv.section_count = sn;
            sv.sub_title     = g_chat_title;
            sv.focus         = g_chat_sub_focus;
            sv.scroll        = g_chat_sub_scroll;
        } else if (settings_frame.subPage() && g_keys_help_sub) {
            // S552 K8: the static Keys & shortcuts manual. Informational list: no Enter action.
            int sn = 0;
            sv.sections      = keysHelpSections(&sn);
            sv.section_count = sn;
            sv.sub_title     = "Keys & shortcuts";
            sv.focus         = g_keys_help_focus;
            sv.scroll        = g_keys_help_scroll;
            sv.info_list     = true;
        }
        sv.confirm       = settings_frame.confirmOpen();
        sv.confirm_title = g_confirm_title;
        sv.confirm_text  = g_confirm_text;
        sv.confirm_apply = g_confirm_apply;
        sv.confirm_danger = g_confirm_danger;
        sv.confirm_cancel = settings_frame.confirm_cancel;
        if (settings_frame.confirm_has_alt) {
            sv.confirm_alt  = g_confirm_alt;
            sv.confirm_pick = settings_frame.confirm_pick;
        }
        om::ui::drawSettings(g_screen, sv);
        // S535 U: the ONE shared picker pop-up, over the page and under the confirm sheet.
        if (g_radio_pick_kind != RadioPickKind::None) {
            static om::ui::RadioPickerItem pick_items[33];
            for (int i = 0; i < g_radio_pick_count; ++i) {
                pick_items[i].label   = g_radio_pick_rows[i].label;
                pick_items[i].hint    = g_radio_pick_rows[i].read_row_hint != nullptr
                                            ? g_radio_pick_rows[i].read_row_hint(core, g_radio_pick_rows[i])
                                            : "";
                pick_items[i].current = g_radio_pick_rows[i].value != nullptr &&
                                        (strcmp(g_radio_pick_rows[i].value, "current") == 0 ||
                                         strcmp(g_radio_pick_rows[i].value, "(current)") == 0);
            }
            om::ui::RadioPickerView pv;
            pv.title  = isGpsPick(g_radio_pick_kind)
                            ? gpsPickTitle(g_radio_pick_kind)
                            : tm::radioPickTitle(radioPickFromKind(g_radio_pick_kind));
            pv.items  = pick_items;
            pv.count  = g_radio_pick_count;
            pv.focus  = g_radio_pick_focus;
            pv.scroll = g_radio_pick_scroll;
            om::ui::drawRadioPicker(g_screen, pv);
        }
        if (sv.confirm) om::ui::drawConfirmSheet(g_screen, sv);
    };

    // ---- S514/EST-446: the chat pages' actions, in ONE place so a tab row and a sub-page row run the same
    // code. The key itself is only ever copied into g_chat_show_key for the on-screen page; it is never
    // logged, and the tab rows read names/scopes from the live table on every draw.
    auto closeChatPage = [&]() {
        settings_frame.closeSubPage();
        g_keys_help_sub = false;   // S552 K8: only one sub-page state is live
        g_sound_sub    = false;   // S514/EST-450
        g_chat_sub     = ChatSub::None;
        g_chat_field   = ChatField::None;
        g_chat_channel = -1;
        settings_draft[0] = '\0';
        settings_draft_len = 0;
        settings_draft_cursor = 0;
        g_chat_sub     = ChatSub::None;
        g_chat_field   = ChatField::None;
        g_chat_channel = -1;
    };
    auto openChatList = [&](ChatSub sub) {
        g_chat_sub   = sub;
        g_chat_field = ChatField::None;
        g_keys_help_sub = false;   // S552 K8
        g_sound_sub  = false;   // S514/EST-450: only one sub-page's state may be live
        g_radio_sub  = RadioSub::None;   // S534
        if (!settings_frame.subPage()) settings_frame.openSubPage();
        int n = 0;
        const tm::SettingsSection* ss = chatSubSections(&n);
        g_chat_sub_focus  = tm::settingsFirstFocusable(ss, n);
        g_chat_sub_scroll = 0;
    };
    // S552-H: after a scope choice or a saved-region removal the list keeps its row position (clamped to
    // what still exists) instead of jumping back to Default.
    auto refreshChatScopeFocus = [&]() {
        int n = 0;
        const tm::SettingsSection* ss = chatSubSections(&n);
        const int total = tm::settingsElementCount(ss, n);
        if (g_chat_sub_focus < 0 || g_chat_sub_focus >= total)
            g_chat_sub_focus = tm::settingsLastFocusable(ss, n);
        g_chat_sub_scroll =
            tm::settingsScrollFor(ss, n, g_chat_sub_focus, g_chat_sub_scroll, om::ui::kSetSubBodyH);
    };

    // S514/EST-447: the NODES list sub-page. Its own two state variables, so closing it cannot disturb the
    // chat pages' focus/scroll (and vice versa); the frame's sub-page depth is shared, as it is for every page.
    auto closeNodesPage = [&]() {
        settings_frame.closeSubPage();
        g_keys_help_sub    = false;   // S552 K8
        g_sound_sub        = false;   // S514/EST-450
        g_nodes_list       = false;
        g_nodes_sub_focus  = -1;
        g_nodes_sub_scroll = 0;
        // S514/EST-455: leaving the Nodes page (or finishing a removal) closes its menu too.
        node_menu_open  = false;
        node_menu_focus = 0;
        node_menu_index = -1;
        // S556: leaving the page also closes the Ping sheet and stops it waiting (same rule as the Map panel).
        if (node_ping_open) om::rptrlink::pingCancel();
        clearPingPasswordEntry();   // S556 F5: never leave a typed Ping password in RAM
        node_ping_open   = false;
        node_ping_scroll = 0;
    };
    auto openNodesPage = [&]() {
        g_nodes_list = true;
        g_keys_help_sub = false;   // S552 K8
        g_chat_sub   = ChatSub::None;
        g_chat_field = ChatField::None;
        g_chat_channel = -1;
        g_sound_sub  = false;   // S514/EST-450
        g_radio_sub  = RadioSub::None;   // S534
        if (!settings_frame.subPage()) settings_frame.openSubPage();
        int n = 0;
        const tm::SettingsSection* ss = nodesSubSections(&n);
        g_nodes_sub_focus  = tm::settingsFirstFocusable(ss, n);
        g_nodes_sub_scroll = 0;
    };
    auto openChatFieldPage = [&](ChatField f, const char* initial, const char* title) {
        g_chat_field = f;
        g_sound_sub  = false;   // S514/EST-450
        snprintf(g_chat_title, sizeof(g_chat_title), "%s", title);
        snprintf(settings_draft, sizeof(settings_draft), "%s", initial != nullptr ? initial : "");
        settings_draft_len = strlen(settings_draft);
        settings_draft_cursor = settings_draft_len;   // S526 rG: the caret starts at the end
        if (!settings_frame.subPage()) settings_frame.openSubPage();
    };
    auto fieldMax = [](ChatField f) -> size_t {
        switch (f) {
            case ChatField::Tag:         return meshcore::kChannelTagMax - 1;   // S556 C-B9: '#' is added
            case ChatField::KeyB64:      return 64;
            case ChatField::ScopeRegion: return meshcore::kScopeNameMax;
            default:                     return tm::kNodeNameMaxBytes;
        }
    };
    // S556 C-B1: the blanket `u > 0x7E` refusal is gone. A MeshCore node/channel name, a hashtag and a
    // region name are UTF-8 (core/settings.h:604-618; channel_admin.h; channel_scope.h); Base64 stays
    // ASCII through its own rule. Each byte of the typed sequence is checked by the field's own rule.
    auto fieldAllows = [](ChatField f, char c) -> bool {
        const unsigned char u = (unsigned char)c;
        if (u < 0x20 || u == 0x7F) return false;
        switch (f) {
            case ChatField::Tag:         return true;   // the normaliser removes '#' and spaces, lowercases A-Z
            case ChatField::KeyB64:      return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                                                (u >= '0' && u <= '9') || u == '+' || u == '/' || u == '=' ||
                                                u == ' ';
            case ChatField::ScopeRegion: return u == '#' || u == ' ' || meshcore::scopeNameChar(c);
            default:                     return tm::nodeNameCharAllowed(c);
        }
    };
    // The whole UTF-8 sequence must pass the field's own rule before any byte is inserted.
    auto fieldAllowsText = [&](ChatField f, const char* utf8, char ascii) -> bool {
        if (utf8 != nullptr && utf8[0] != '\0') {
            for (const char* p = utf8; *p != '\0'; ++p)
                if (!fieldAllows(f, *p)) return false;
            return true;
        }
        return fieldAllows(f, ascii);
    };
    // S556 C-B1: the RPTR shared editor's per-row rule. Name is MeshCore UTF-8 (cliName); Owner info is
    // free UTF-8 text (cliOwner); Position, every numeric row and the Admin password stay printable ASCII.
    auto rptrSetAllows = [](int row, char c) -> bool {
        const unsigned char u = (unsigned char)c;
        if (row == (int)om::rptr::SetRow::Name) return tm::nodeNameCharAllowed(c);
        if (row == (int)om::rptr::SetRow::Owner) return u >= 0x20 && u != 0x7F;
        return u >= 0x20 && u <= 0x7E;
    };
    auto rptrAllowsKey = [&](int row, const char* utf8, char ascii) -> bool {
        if (utf8 != nullptr && utf8[0] != '\0') {
            for (const char* p = utf8; *p != '\0'; ++p)
                if (!rptrSetAllows(row, *p)) return false;
            return true;
        }
        return rptrSetAllows(row, ascii);
    };
    // The same per-row byte cap the protocol enforces (Name 23 while sharing the position else 31, Owner
    // 119, Admin password 15; the numeric rows keep the buffer and refuse on Enter's range check).
    auto rptrRowMax = [](int row) -> size_t {
        if (row == (int)om::rptr::SetRow::AdminPassword) return (size_t)om::rptr::kPasswordMax;
        if (row == (int)om::rptr::SetRow::Name) {
            om::rptrlink::lock();
            const bool shared = om::rptrlink::settings().positionOk();
            om::rptrlink::unlock();
            return shared ? (size_t)om::rptr::kNameSharedMax : (size_t)om::rptr::kNameMax;
        }
        if (row == (int)om::rptr::SetRow::Owner) return (size_t)om::rptr::kOwnerMax;
        return sizeof(g_rptr_set_text) - 1;
    };
    // A keyboard may send a non-ASCII code point whose base key is ASCII; a field whose protocol is ASCII
    // (frequency, numeric rows, passwords) must refuse that whole key, not insert its base letter.
    auto typedAsciiKey = [](const char* utf8, char ascii) -> char {
        if (utf8 != nullptr && utf8[0] != '\0') {
            if (utf8[1] != '\0') return '\0';
            const unsigned char u = (unsigned char)utf8[0];
            return (u >= 0x20 && u <= 0x7E) ? (char)u : '\0';
        }
        const unsigned char u = (unsigned char)ascii;
        return (u >= 0x20 && u <= 0x7E) ? ascii : '\0';
    };
    // S556 F5: the Ping sheet's Password action. Opening prefills the saved RPT2 password for the current
    // Ping key (in clear, S529 I1; RPTR Manage login does the same), and the field uses the ONE cursor model
    // and kPasswordMax. Enter restarts the Ping at once with the entry, Esc returns to the sheet unchanged.
    auto pingPasswordEntryOpen = [&]() {
        clearPingPasswordEntry();
        om::rptr::PingResult pr;
        om::rptrlink::pingSnapshot(&pr);
        char saved[om::rptr::kPasswordMax + 1] = "";
        om::rptrlink::lock();
        if (om::rptrlink::passwordForKey(pr.key, saved, sizeof(saved))) {
            g_ping_pw_len = (size_t)om::rptr::passwordFilter(saved, g_ping_pw, sizeof(g_ping_pw));
            g_ping_pw_cursor = g_ping_pw_len;
        }
        om::rptrlink::unlock();
        memset(saved, 0, sizeof(saved));
        g_ping_pw_edit = true;
    };
    auto pingPasswordEntryHandle = [&](tm::Key k, const bsp_input_event_t& ev) {
        if (!g_ping_pw_edit) return;
        om::text::Edit pw{g_ping_pw, sizeof(g_ping_pw), g_ping_pw_len, g_ping_pw_cursor};
        if (k == tm::Key::Esc) {
            clearPingPasswordEntry();
        } else if (k == tm::Key::Enter) {
            char typed[om::rptr::kPasswordMax + 1] = "";
            snprintf(typed, sizeof(typed), "%s", g_ping_pw);
            const bool empty = typed[0] == '\0';
            clearPingPasswordEntry();
            bool cleared = false;
            if (om::rptrlink::pingRestartWithPassword(typed, &cleared)) {
                if (empty) {
                    om::rptr::PingResult after;
                    om::rptrlink::pingSnapshot(&after);
                    om::ui::noticeSet(after.passwordCleared ? om::rptr::kPingPasswordCleared
                                                             : om::rptr::kPingPasswordNoSavedToClear,
                                      3000);
                }
            } else {
                // S556 F7-1: an empty entry may already have erased the saved record; say so plainly.
                om::ui::noticeSet(om::rptr::pingRestartFailNotice(cleared), 3000);
            }
            memset(typed, 0, sizeof(typed));
        } else if (k == tm::Key::Backspace) {
            if (om::text::backspace(pw)) {
                g_ping_pw_len    = pw.len;
                g_ping_pw_cursor = pw.cursor;
            }
        } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home || k == tm::Key::End) {
            if (k == tm::Key::Left) om::text::left(pw);
            else if (k == tm::Key::Right) om::text::right(pw);
            else if (k == tm::Key::Home) om::text::home(pw);
            else om::text::end(pw);
            g_ping_pw_cursor = pw.cursor;
        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD) {
            // S556 C-B1: printable ASCII only; a non-ASCII base-key combination is refused whole.
            const char ch = (char)ev.args_keyboard.ascii;
            const char ac = typedAsciiKey(ev.args_keyboard.utf8, ch);
            if (ac != '\0' && om::rptr::passwordChar(ac) &&
                om::text::insertChar(pw, ac, (size_t)om::rptr::kPasswordMax)) {
                g_ping_pw_len    = pw.len;
                g_ping_pw_cursor = pw.cursor;
            }
        }
    };
    auto applyChatField = [&]() {
        switch (g_chat_field) {
            case ChatField::Tag: {
                char name[meshcore::kChannelTagMax + 1];
                if (om::mc::channelsAddHashtag(settings_draft, name, sizeof(name))) {
                    char m[64];
                    snprintf(m, sizeof(m), "Added %s", name);
                    om::ui::noticeSet(m, 3000);
                    closeChatPage();
                } else {
                    om::ui::noticeSet("Not added: duplicate or not a hashtag", 3000);
                }
                return;
            }
            case ChatField::KeyName:
                snprintf(g_chat_add_name, sizeof(g_chat_add_name), "%s", settings_draft);
                g_chat_field = ChatField::None;
                openChatList(ChatSub::AddKey);
                return;
            case ChatField::KeyB64:
                snprintf(g_chat_add_key, sizeof(g_chat_add_key), "%s", settings_draft);
                g_chat_field = ChatField::None;
                openChatList(ChatSub::AddKey);
                return;
            case ChatField::ScopeRegion: {
                if (chatApplyTypedRegion(g_chat_channel, settings_draft, nullptr, 0)) {
                    char msg[96];
                    chatScopeAppliedNotice(msg, sizeof(msg),
                                           g_chat_channel >= 0 ? om::mc::channelName((size_t)g_chat_channel)
                                                               : "",
                                           settings_draft);
                    om::ui::noticeSet(msg, 3000);
                    g_chat_field = ChatField::None;
                    openChatList(ChatSub::Scope);
                } else {
                    om::ui::noticeSet("Region: 1-30 chars, letters/digits - $ #", 3000);
                }
                return;
            }
            case ChatField::Rename:
                if (g_chat_channel >= 0 && om::mc::channelsRename((size_t)g_chat_channel, settings_draft))
                    om::ui::noticeSet("Name saved", 3000);
                else
                    om::ui::noticeSet("Name not saved", 3000);
                g_chat_field = ChatField::None;
                openChatList(ChatSub::Channel);
                return;
            case ChatField::NodeName: {
                // S526 rG: the General › Name editor was a SubPage with a draft but no field. It now uses the
                // SAME text page (and so the ONE cursor model), then the old confirm sheet applies it.
                if (!tm::nodeNameApply(settings_draft, settings_pending_name, sizeof(settings_pending_name))) {
                    om::ui::noticeSet("Name not saved: 1-31 characters, no [ ] \\ : , ? *", 3500);
                    return;
                }
                const int row = settings_frame.focus;
                settings_frame.closeSubPage();
                g_chat_field     = ChatField::None;
                g_confirm_target = ConfirmTarget::Name;
                snprintf(g_confirm_title, sizeof(g_confirm_title), "Change the node name?");
                snprintf(g_confirm_text, sizeof(g_confirm_text),
                         "Other nodes will see the new name after the next advert");
                snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Apply");
                g_confirm_danger = false;
                settings_frame.beginConfirm(row);
                return;
            }
            default:
                return;
        }
    };

    // ---- S529 M4: Super in EVERY text field -------------------------------------------------------------
    // `emojiFieldNow` maps the live UI state to core/emoji_picker.h's Field. It does NOT decide whether the
    // picker opens: that is emoji::fieldTakesEmoji() alone, so a new field is wired in one place.
    auto emojiFieldNow = [&]() -> om::emoji::Field {
        if (core.router().current() == tm::Page::Chat) {
            // The one composer is live while there is no selection/menu/info sheet; mention mode still types
            // into the composer and is allowed.
            return (chat_open && !chat_sel && !chat_menu_open && !chat_info_open)
                       ? om::emoji::Field::ChatComposer
                       : om::emoji::Field::None;
        }
        if (core.router().current() == tm::Page::Settings) {
            if (settings_frame.subPage() && g_chat_field != ChatField::None && !settings_frame.confirmOpen())
                return emojiFieldForChatField(g_chat_field);
            return om::emoji::Field::None;
        }
        if (core.router().current() == tm::Page::Rptr) {
            if (g_rptr_mode == 1) return om::emoji::Field::Password;
            if (g_rptr_mode == 2) {
                if (g_rptr_region_name_edit) return om::emoji::Field::RegionName;
                if (g_rptr_set_edit) return emojiFieldForRptrRow(g_rptr_set_focus);
            }
            return om::emoji::Field::None;
        }
        if (core.router().current() == tm::Page::Nodes) return nodes_bar ? om::emoji::Field::Search
                                                                        : om::emoji::Field::None;
        return om::emoji::Field::None;
    };

    // The ONE door: open on an allowed field, or say the exact words on a field that cannot hold an emoji.
    // Returns false only when no text field is active (Super then does nothing).
    auto emojiTryOpen = [&]() -> bool {
        const om::emoji::Field f = emojiFieldNow();
        if (f == om::emoji::Field::None) return false;
        if (!om::emoji::fieldTakesEmoji(f)) {
            om::ui::noticeSet(om::emoji::kNoEmojiNotice, om::emoji::kNoEmojiNoticeMs);
            ESP_LOGI(TAG, "emoji: field %u takes no emoji", (unsigned)f);   // a field id, never typed text
            return true;
        }
        g_emoji_target = f;
        g_emoji_picker.reset();
        ESP_LOGI(TAG, "emoji: picker open (field %u)", (unsigned)f);
        return true;
    };

    // Enter in the picker: insert the focused code point AT THE CARET of the field it was opened on, through
    // core/text_edit.h. Every allowed field passes its REAL byte cap, so a 4-byte emoji that does not fit is
    // refused WHOLE (nothing half-inserted). A refusal keeps the sheet open for another pick.
    auto emojiInsertAtTarget = [&]() {
        bool ok = false;
        switch (g_emoji_target) {
            case om::emoji::Field::ChatComposer: {
                om::text::Edit e{composer, sizeof(composer), composer_len, composer_cursor};
                if (g_emoji_picker.insertAtCaret(e, sizeof(composer) - 1)) {
                    composer_len    = e.len;
                    composer_cursor = e.cursor;
                    ok              = true;
                }
                break;
            }
            case om::emoji::Field::NodeName:
            case om::emoji::Field::ChannelName: {
                om::text::Edit e{settings_draft, sizeof(settings_draft), settings_draft_len,
                                 settings_draft_cursor};
                if (g_emoji_picker.insertAtCaret(e, fieldMax(g_chat_field))) {
                    settings_draft_len    = e.len;
                    settings_draft_cursor = e.cursor;
                    ok                    = true;
                }
                break;
            }
            case om::emoji::Field::RptrName:
            case om::emoji::Field::RptrOwner: {
                size_t max_len = (size_t)om::rptr::kOwnerMax;
                if (g_emoji_target == om::emoji::Field::RptrName) {
                    // The repeater's own name cap: 23 bytes while it shares its position, else 31. A name
                    // that would cross it is refused by cliName() at Enter, so the picker refuses it here.
                    om::rptrlink::lock();
                    const bool shared = om::rptrlink::settings().positionOk();
                    om::rptrlink::unlock();
                    max_len = shared ? (size_t)om::rptr::kNameSharedMax : (size_t)om::rptr::kNameMax;
                }
                om::text::Edit e{g_rptr_set_text, sizeof(g_rptr_set_text), g_rptr_set_text_len,
                                 g_rptr_set_cursor};
                if (g_emoji_picker.insertAtCaret(e, max_len)) {
                    g_rptr_set_text_len = e.len;
                    g_rptr_set_cursor   = e.cursor;
                    ok                  = true;
                }
                break;
            }
            case om::emoji::Field::Search: {
                om::text::Edit e{nodes_query, sizeof(nodes_query), nodes_query_len, nodes_query_cursor};
                if (g_emoji_picker.insertAtCaret(e, sizeof(nodes_query) - 1)) {
                    nodes_query_len    = e.len;
                    nodes_query_cursor = e.cursor;
                    nodes_focus        = 0;   // a new query starts at its first match
                    ok                 = true;
                }
                break;
            }
            default:
                break;
        }
        if (!ok) {
            if (g_emoji_target == om::emoji::Field::ChatComposer) {
                chat_notice          = "no room for that emoji";
                chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
            } else {
                om::ui::noticeSet("no room for that emoji", 2500);
            }
        }
    };

    auto chatSubAction = [&](uint16_t id) {
        const size_t ch = g_chat_channel >= 0 ? (size_t)g_chat_channel : 0;
        // S552-H: a saved region row applies that region through the same channel-scope setter.
        if (id >= kChatSubScopeSavedBase && id < kChatSubScopeSavedBase + meshcore::kRegionListMax) {
            const int idx = (int)id - (int)kChatSubScopeSavedBase;
            const meshcore::RegionList& saved = om::regions::list();
            if (g_chat_channel >= 0 && idx < saved.count) {
                const char* name = saved.name[idx];
                if (om::mc::channelScopeSet(ch, name)) {
                    char msg[96];
                    chatScopeAppliedNotice(msg, sizeof(msg), om::mc::channelName(ch), name);
                    om::ui::noticeSet(msg, 3000);
                } else {
                    om::ui::noticeSet("Scope not saved", 3000);
                }
                fillStoredScope(g_chat_channel);
                refreshChatScopeFocus();
            }
            return;
        }
        switch (id) {
            case kChatSubName:
                openChatFieldPage(ChatField::Rename, om::mc::channelName(ch), "Channel name");
                break;
            case kChatSubScope:
                fillStoredScope(g_chat_channel);
                openChatList(ChatSub::Scope);
                break;
            case kChatSubKeyShare:
                g_confirm_target  = ConfirmTarget::ShowKey;
                g_confirm_channel = g_chat_channel;
                snprintf(g_confirm_title, sizeof(g_confirm_title), "Show the key?");
                snprintf(g_confirm_text, sizeof(g_confirm_text), "Show the secret key on screen?");
                snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Show");
                g_confirm_danger = false;
                settings_frame.beginConfirm(g_chat_sub_focus);
                break;
            case kChatSubRemove:
                g_confirm_target  = ConfirmTarget::RemoveChannel;
                g_confirm_channel = g_chat_channel;
                snprintf(g_confirm_title, sizeof(g_confirm_title), "Remove channel");
                snprintf(g_confirm_text, sizeof(g_confirm_text),
                         "Remove %s? Its history stays on the card.", om::mc::channelName(ch));
                snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
                g_confirm_danger = true;
                settings_frame.beginConfirm(g_chat_sub_focus);
                break;
            case kChatSubScopeDefault:
                if (om::mc::channelScopeSet(ch, "")) om::ui::noticeSet("Scope: default", 3000);
                fillStoredScope(g_chat_channel);
                refreshChatScopeFocus();
                break;
            case kChatSubScopeNone:
                if (om::mc::channelScopeSet(ch, meshcore::kScopeNone)) om::ui::noticeSet("Scope: none", 3000);
                fillStoredScope(g_chat_channel);
                refreshChatScopeFocus();
                break;
            case kChatSubScopeRegion: {
                char stored[meshcore::kScopeNameMax + 1] = "";
                om::mc::channelScopeStored(ch, stored, sizeof(stored));
                const char* initial =
                    meshcore::scopeModeFor(stored) == meshcore::ScopeMode::Region ? stored : "";
                openChatFieldPage(ChatField::ScopeRegion, initial, "Region name");
                break;
            }
            case kChatSubAddName:
                openChatFieldPage(ChatField::KeyName, g_chat_add_name, "Channel name");
                break;
            case kChatSubAddKey:
                openChatFieldPage(ChatField::KeyB64, g_chat_add_key, "Channel key");
                break;
            case kChatSubAddCommit:
                if (om::mc::channelsAddByKey(g_chat_add_name, g_chat_add_key)) {
                    om::ui::noticeSet("Channel added", 3000);
                    closeChatPage();
                } else {
                    om::ui::noticeSet("Not added: bad key, name or duplicate", 3000);
                }
                break;
            default:
                break;
        }
    };

    // ---- S552-H: the Chat list's region quick-set sheet and its New region text field ---------------------
    auto regionPickClose = [&]() {
        g_region_pick_open    = false;
        g_region_pick_channel = -1;
        g_region_pick_focus   = 0;
        g_region_pick_scroll  = 0;
    };
    auto regionPickCount = [&]() -> int {
        const meshcore::RegionList& saved = om::regions::list();
        const int n = saved.count > meshcore::kRegionListMax ? meshcore::kRegionListMax : saved.count;
        return 2 + n + 1;   // Default, No scope, saved..., New region...
    };
    auto regionPickClamp = [&]() {
        const int count = regionPickCount();
        int       max_scroll =
            (count > kChatRegionPickVisibleRows) ? count - kChatRegionPickVisibleRows : 0;
        if (g_region_pick_focus < 0) g_region_pick_focus = 0;
        if (g_region_pick_focus >= count) g_region_pick_focus = count - 1;
        if (g_region_pick_scroll < 0) g_region_pick_scroll = 0;
        if (g_region_pick_scroll > max_scroll) g_region_pick_scroll = max_scroll;
        if (g_region_pick_focus < g_region_pick_scroll) g_region_pick_scroll = g_region_pick_focus;
        if (g_region_pick_focus >= g_region_pick_scroll + kChatRegionPickVisibleRows)
            g_region_pick_scroll = g_region_pick_focus - kChatRegionPickVisibleRows + 1;
        if (g_region_pick_scroll < 0) g_region_pick_scroll = 0;
        if (g_region_pick_scroll > max_scroll) g_region_pick_scroll = max_scroll;
    };
    auto regionPickOpenFor = [&](int ch) {
        regionPickClose();
        if (ch < 0 || ch >= (int)om::mc::channelCount()) return;
        g_region_pick_open    = true;
        g_region_pick_channel = ch;
        // Start on the row matching the channel's current setting; if the current region is not saved,
        // fall back to Default.
        int focus = 0;
        char stored[meshcore::kScopeNameMax + 1] = "";
        om::mc::channelScopeStored((size_t)ch, stored, sizeof(stored));
        const meshcore::ScopeMode mode = meshcore::scopeModeFor(stored);
        if (mode == meshcore::ScopeMode::None) {
            focus = 1;
        } else if (mode == meshcore::ScopeMode::Region) {
            char canon[meshcore::kScopeNameMax + 1];
            if (meshcore::scopeNameCanonical(stored, canon, (int)sizeof(canon)) > 0) {
                const meshcore::RegionList& saved = om::regions::list();
                const int n = saved.count > meshcore::kRegionListMax ? meshcore::kRegionListMax : saved.count;
                for (int i = 0; i < n; ++i) {
                    if (strcmp(saved.name[i], canon) == 0) {
                        focus = 2 + i;
                        break;
                    }
                }
            }
        }
        g_region_pick_focus = focus;
        regionPickClamp();
    };
    auto regionScopeEditOpen = [&](int ch) {
        if (ch < 0 || ch >= (int)om::mc::channelCount()) return;
        g_region_edit_open    = true;
        g_region_edit_channel = ch;
        char stored[meshcore::kScopeNameMax + 1] = "";
        om::mc::channelScopeStored((size_t)ch, stored, sizeof(stored));
        const char* initial =
            meshcore::scopeModeFor(stored) == meshcore::ScopeMode::Region ? stored : "";
        snprintf(settings_draft, sizeof(settings_draft), "%s", initial);
        settings_draft_len    = strlen(settings_draft);
        settings_draft_cursor = settings_draft_len;
    };
    auto regionScopeEditClose = [&]() {
        g_region_edit_open    = false;
        g_region_edit_channel = -1;
        settings_draft[0]     = '\0';
        settings_draft_len    = 0;
        settings_draft_cursor = 0;
    };

    // S514/EST-447: Enter on a contact in the Remove-a-contact list. The NAME is copied now, under the lock,
    // so the sheet's question still names the right node even if an advert refreshes the table while the
    // question is up; the APPLY path removes by the store index captured here, and contactRemoveAt() refuses
    // an index that no longer exists rather than removing a different row.
    auto nodesSubAction = [&](uint16_t id) {
        char    name[om::mc::kNameBytes] = {0};
        uint8_t pub[32]                  = {0};
        {
            om::mc::StoreLock l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)id < cs.count) {
                snprintf(name, sizeof(name), "%s", cs.c[id].name);
                memcpy(pub, cs.c[id].pub, sizeof(pub));
            }
        }
        if (name[0] == '\0') snprintf(name, sizeof(name), "this contact");
        // S515/EST-467 (Filip: "'Remov a contact' should specify it is removed from the radio"):
        // this is the RADIO list, so the row takes the node OUT OF THE RADIO and leaves it on the SD card.
        // Before this it called contactsRemove(), which deleted the whole row — the node did not stay.
        g_confirm_target = ConfirmTarget::RemoveFromRadio;
        memcpy(g_confirm_pub, pub, sizeof(g_confirm_pub));
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Remove from radio");
        snprintf(g_confirm_text, sizeof(g_confirm_text),
                 "Remove %s from the radio? It stays on the SD card.", name);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
        g_confirm_danger = true;
        settings_frame.beginConfirm(g_nodes_sub_focus);
    };

    // Clear-all's question, raised from the NODES root row. The count is read at the moment the sheet opens;
    // the Apply path re-reads the live table, so the number in the question is never used as a target.
    auto raiseClearContacts = [&](int focus_row) {
        size_t n = 0;
        {
            om::mc::StoreLock l;
            n = om::mc::contacts().count;
        }
        if (n == 0) {
            om::ui::noticeSet("No contacts yet", 3000);
            return;
        }
        g_confirm_target = ConfirmTarget::ClearContacts;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Clear all contacts");
        snprintf(g_confirm_text, sizeof(g_confirm_text),
                 "Remove all %u contacts? A DM from one cannot be opened until it advertises again.",
                 (unsigned)n);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove all");
        g_confirm_danger = true;
        settings_frame.beginConfirm(focus_row);
    };

    // S515/EST-465: "Clear radio (SD keeps them)". The APPLY path moves the marks, never the rows, so the
    // archive keeps every node and every DM/route still works.
    auto raiseClearRadio = [&](int focus_row) {
        size_t radio = 0;
        om::mc::nodeStoreCounts(&radio, nullptr);
        if (radio == 0) {
            om::ui::noticeSet("The radio is already empty", 3000);
            return;
        }
        g_confirm_target = ConfirmTarget::ClearRadio;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Clear radio");
        // S515/EST-468: the same "stays on SD" wording as the node menu and the per-node action.
        snprintf(g_confirm_text, sizeof(g_confirm_text),
                 "Remove all %u nodes from the radio? They stay on the SD card.", (unsigned)radio);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Clear radio");
        g_confirm_danger = true;
        settings_frame.beginConfirm(focus_row);
    };

    // Both page views are BUILT and DRAWN under the store lock; the lock is released before the panel blit, so
    // the radio task never waits for an 800x480 push, and a draw never sees a half-refreshed node.
    // S514/EST-456: the captured menu row's public key, copied under the store lock. False for a stale index, so
    // no action and no pending read can touch a row that moved or vanished.
    auto nodeMenuPub = [&](uint8_t pub[32]) -> bool {
        om::mc::StoreLock l;
        om::mc::ContactStore& cs = om::mc::contacts();
        if (node_menu_index < 0 || (size_t)node_menu_index >= cs.count) return false;
        memcpy(pub, cs.c[node_menu_index].pub, 32);
        return true;
    };

    // S515/EST-461: the order EVERY Nodes lambda draws and filters. On the Nodes page it is the FROZEN snapshot
    // (kept true to the table: a contact that arrived is appended, a removed one dropped; never re-sorted), so
    // an acked row keeps its place until the user leaves. Anywhere else the live contactsOrder().
    auto nodesOrderForPage = [&](int* out) -> int {
        om::mc::StoreLock     l;
        om::mc::ContactStore& cs = om::mc::contacts();
        if (core.router().current() == tm::Page::Nodes) {
            om::ui::nodesFrozenSync(nodes_frozen, cs);
            const int n = nodes_frozen.count;
            for (int i = 0; i < n; ++i) out[i] = nodes_frozen.order[i];
            return n;
        }
        return (int)om::mc::contactsOrder(cs, out, om::mc::kMaxNodes);
    };

    // S530 P6: the same pass that fills the shown order also returns the VIEW's row count ("M" in
    // "N of M"), so a Nodes frame no longer builds the frozen order/filter twice.
    auto nodesApplyFilters = [&](int* shown, int* view_count) -> int {
        int*                  order = g_nodes_order;
        om::mc::ContactStore& cs    = om::mc::contacts();
        const int total   = nodesOrderForPage(order);
        const int in_view = om::ui::nodeViewFilter(cs, order, total, nodes_view, g_nodes_view_order);
        if (view_count != nullptr) *view_count = in_view;
        return om::ui::nodeSearchFilter(&cs, g_nodes_view_order, in_view, nodes_query, shown);
    };

    auto drawNodesPage = [&]() {
        om::ui::NodesView nv;
        nv.clock       = clockText();
        nv.battery_pct = view.battery_pct;
        nv.charging    = view.charging;
        int* shown = g_nodes_shown;
        {
            om::mc::StoreLock l;
            nv.store       = &om::mc::contacts();
            // S515/EST-465: the list shows the VIEW + search filtered order; "M" is the view's row count.
            nv.order       = shown;
            nv.order_count = nodesApplyFilters(shown, &nv.view_count);
            nv.view        = nodes_view;
            nv.radio_count = om::mc::radioCount(om::mc::contacts());
            // S515/EST-468: SD = EVERY saved node, radio rows included (the view filter still keeps only the
            // rows NOT in the radio for the "SD only" chip). S516/EST-476: session-only rows are in NO file, so
            // they are subtracted from SD and reported separately as "+N unsaved".
            nv.unsaved_count = om::mc::sessionOnlyCount(om::mc::contacts());
            nv.archive_count = om::mc::contacts().count - nv.unsaved_count;
            nv.sd_mounted  = g_sd_mounted;
            nv.radio_cap   = om::mc::radioCapacity();   // S516: 300 over /int, 32 on the NVS fallback
            nv.advert_interval_s = om::mc::advertIntervalSeconds();   // S552 K1: the live automatic-advert choice
            if (nodes_focus >= nv.order_count) nodes_focus = nv.order_count > 0 ? nv.order_count - 1 : 0;
            if (nodes_focus < 0) nodes_focus = 0;
            // S514/EST-455: the menu belongs to a STORE row; after a toggle (or an advert) the focus follows it,
            // so the row the sheet names and the row the list rings are always the same node.
            bool menu_shown = false;
            if (node_menu_open && node_menu_index >= 0) {
                const int pos = om::ui::nodeMenuFocusFollow(shown, nv.order_count, node_menu_index);
                if (pos >= 0) {
                    nodes_focus = pos;
                    menu_shown  = true;
                }
            }
            nv.query          = nodes_query;
            nv.query_cursor   = nodes_query_cursor;
            nv.search_focused = nodes_bar;
            nv.picker         = &g_emoji_picker;   // S529 M4: the picker over the free-text search
            nv.menu_open      = menu_shown;
            nv.menu_focus     = node_menu_focus;
            // S514/EST-456: a ping/trace in flight says so in the row; the trace result gets its own sheet.
            if (menu_shown) {
                uint8_t pub[32];
                if (nodeMenuPub(pub)) {
                    nv.menu_ping_pending  = om::mc::nodePingPendingFor(pub);
                    nv.menu_trace_pending = om::mc::nodeTracePendingFor(pub);
                }
            }
            static om::ops::TraceView trace_view;
            nv.trace = nullptr;
            if (node_trace_shown && om::mc::nodeTraceResult(&trace_view)) nv.trace = &trace_view;
            // S556: the ONE repeater Ping sheet. Snapshot under the link lock into static storage (the main
            // task's stack never holds the full result), clamp the scroll, and let drawNodes draw the shared rows.
            static om::rptr::PingResult node_ping_view;
            nv.ping = nullptr;
            if (node_ping_open) {
                om::rptrlink::pingSnapshot(&node_ping_view);
                const int total = om::rptr::pingSheetLineCount(node_ping_view);
                const int max_scroll = total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
                if (node_ping_scroll < 0) node_ping_scroll = 0;
                if (node_ping_scroll > max_scroll) node_ping_scroll = max_scroll;
                nv.ping            = &node_ping_view;
                nv.ping_scroll     = node_ping_scroll;
                nv.ping_total      = total;
                nv.ping_scrollable = max_scroll > 0;
                // S556 F5: the Password entry drawn over the Ping sheet while the field is open.
                nv.ping_pw_edit     = g_ping_pw_edit;
                nv.ping_pw_text     = g_ping_pw;
                nv.ping_pw_len      = g_ping_pw_len;
                nv.ping_pw_cursor   = g_ping_pw_cursor;
                nv.ping_pw_remember = om::rptrlink::rememberEnabled();
            }
            const uint32_t now = om::time_source::epochNow();
            nv.focused         = nodes_focus;
            nv.now             = now;
            nv.in_last_hour    = (int)om::mc::contactsHeardWithin(om::mc::contacts(), now, 3600);
            om::ui::drawNodes(g_screen, nv);
        }
        // S514/EST-455: Remove raises the EST-447 confirm on THIS page. The sheet is drawn over the list with
        // the same shared frame and look the Settings sub-page uses. S552 M1: Reset path uses the same sheet.
        if (settings_frame.confirmOpen() &&
            (g_confirm_target == ConfirmTarget::RemoveContact ||
             g_confirm_target == ConfirmTarget::DeleteEverywhere ||
             g_confirm_target == ConfirmTarget::ResetPath ||
             g_confirm_target == ConfirmTarget::Advert)) {
            om::ui::SettingsView sv;
            sv.confirm        = true;
            sv.confirm_title  = g_confirm_title;
            sv.confirm_text   = g_confirm_text;
            sv.confirm_apply  = g_confirm_apply;
            sv.confirm_danger = g_confirm_danger;
            sv.confirm_cancel = settings_frame.confirm_cancel;
            if (settings_frame.confirm_has_alt) {
                sv.confirm_alt  = g_confirm_alt;
                sv.confirm_pick = settings_frame.confirm_pick;
            }
            om::ui::drawConfirmSheet(g_screen, sv);
        }
    };

    // S514/EST-449: how many rows the current query keeps. The key handler needs the count for Down from
    // the bar (the first MATCH) and the list's clamp; it is the SAME filter the draw uses, not a second one.
    auto nodesShownCount = [&]() -> int {
        om::mc::StoreLock l;
        return nodesApplyFilters(g_nodes_shown, nullptr);
    };

    // ---- S514/EST-455: the NODE MENU's side effects ---------------------------------------------------------
    // The rows and their order are core/node_menu.h (host-tested); these lambdas only perform what a chosen row
    // does, and every read of the contact table is under the store lock.
    auto nodesShownOrder = [&](int* shown) -> int {
        om::mc::StoreLock l;
        return nodesApplyFilters(shown, nullptr);
    };

    auto nodesFocusedStoreIndex = [&]() -> int {
        int*      shown = g_nodes_shown;
        const int n     = nodesShownOrder(shown);
        if (nodes_focus < 0 || nodes_focus >= n) return -1;
        return shown[nodes_focus];
    };

    // Enter on Favourite (or 'f' on the list). Structural change: RAM under the lock, the EST-437 dirty flag,
    // the notice, then the list re-sorts and the focus FOLLOWS the store row.
    auto toggleFavourite = [&](int store_index) {
        if (store_index < 0) return;
        char name[om::mc::kNameBytes] = {0};
        bool on = false;
        {
            om::mc::StoreLock      l;
            om::mc::ContactStore&  cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return;
            snprintf(name, sizeof(name), "%s", cs.c[store_index].name);
            on = !cs.c[store_index].favourite;
        }
        if (!om::mc::contactsSetFavourite((size_t)store_index, on)) {
            om::ui::noticeSet("Favourite not saved", 3000);
            return;
        }
        char note[64];
        om::ui::nodeFavouriteNotice(note, sizeof(note), name, on);
        om::ui::noticeSet(note, 3000);

        int*      shown = g_nodes_shown;
        const int n     = nodesShownOrder(shown);
        const int pos = om::ui::nodeMenuFocusFollow(shown, n, store_index);
        if (pos >= 0) nodes_focus = pos;
        ESP_LOGI(TAG, "nodes: favourite %s -> %s", name, on ? "on" : "off");
    };

    // Direct message: open this contact's thread in Chat. There need not be a message yet — the thread view is
    // the contact's key + name, and the Chat page already draws its honest empty state ("No messages in this
    // thread yet."). The DM card column only lists threads that have messages, so this is also how a first DM
    // is started.
    auto openDmThread = [&](int store_index) {
        uint8_t pub[32] = {0};
        char    name[om::mc::kNameBytes] = {0};
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return;
            memcpy(pub, cs.c[store_index].pub, sizeof(pub));
            snprintf(name, sizeof(name), "%s", cs.c[store_index].name);
        }
        if (name[0] == '\0')
            snprintf(name, sizeof(name), "%02x%02x%02x%02x", pub[0], pub[1], pub[2], pub[3]);
        memcpy(chat_dm_pub, pub, sizeof(chat_dm_pub));
        snprintf(chat_dm_name, sizeof(chat_dm_name), "%s", name);
        chat_dm_open    = true;
        chat_open       = true;
        chat_scroll     = 0;
        // S515/EST-469: a different chat is on screen now, so no box or sheet may survive from the old one.
        chat_sel        = false;
        chat_sel_seq    = 0;
        chat_sel_index  = -1;
        chat_menu_open  = false;
        chat_menu_focus = 0;
        chat_info_open  = false;
        om::mc::noteDmRead(chat_dm_pub);
        core.goPage(tm::Page::Chat);
        ESP_LOGI(TAG, "nodes: DM thread with %s", name);
    };

    // Remove: the EST-447 confirm, raised HERE on the Nodes page (the shared sheet + target, so Cancel changes
    // nothing and Apply is the same contactsRemove() the Settings sub-page uses).
    auto raiseRemoveContactConfirm = [&](int store_index) {
        char name[om::mc::kNameBytes] = {0};
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return;
            snprintf(name, sizeof(name), "%s", cs.c[store_index].name);
        }
        if (name[0] == '\0') snprintf(name, sizeof(name), "this contact");
        g_confirm_target  = ConfirmTarget::RemoveContact;
        g_confirm_contact = store_index;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Remove contact");
        snprintf(g_confirm_text, sizeof(g_confirm_text),
                 "Remove %s? A DM from it cannot be opened until it advertises again.", name);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
        g_confirm_danger = true;
        settings_frame.beginConfirm(nodes_focus);
    };

    // S515/EST-465: Delete everywhere's shared sheet. The node's KEY is copied when the question opens, so
    // Apply cannot hit a row that shifted under it; the sentence is core/node_menu.h's (and true: deleting a
    // contact row never touches its DM thread or its dm-*.log).
    auto raiseDeleteConfirm = [&](int store_index) {
        uint8_t pub[32] = {0};
        char    name[om::mc::kNameBytes] = {0};
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return;
            memcpy(pub, cs.c[store_index].pub, sizeof(pub));
            snprintf(name, sizeof(name), "%s", cs.c[store_index].name);
        }
        memcpy(g_confirm_pub, pub, sizeof(g_confirm_pub));
        g_confirm_target = ConfirmTarget::DeleteEverywhere;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Delete everywhere");
        om::ui::nodeDeleteConfirmText(g_confirm_text, sizeof(g_confirm_text), name);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Delete");
        g_confirm_danger = true;
        settings_frame.beginConfirm(nodes_focus);
    };

    // S552 M1: Reset path's shared sheet. Like Delete everywhere, the node's KEY is copied when the question
    // opens; Cancel leaves the route alone and Apply clears it under the store lock (om::mc::nodeResetPath).
    auto raiseResetPathConfirm = [&](int store_index) {
        uint8_t pub[32] = {0};
        char    name[om::mc::kNameBytes] = {0};
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return;
            memcpy(pub, cs.c[store_index].pub, sizeof(pub));
            snprintf(name, sizeof(name), "%s", cs.c[store_index].name);
        }
        memcpy(g_confirm_pub, pub, sizeof(g_confirm_pub));
        g_confirm_target = ConfirmTarget::ResetPath;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Reset path");
        om::ui::nodeResetPathConfirmText(g_confirm_text, sizeof(g_confirm_text), name);
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Reset");
        g_confirm_danger = true;
        settings_frame.beginConfirm(nodes_focus);   // opens on Cancel
    };

    // Rows shift after a delete. The shown order is rebuilt, the node is looked up BY KEY (it is gone, so -1)
    // and the pure rule keeps the box on the row that slid into the deleted one, clamped to the list.
    auto refocusAfterDelete = [&](const uint8_t pub[32], int old_focus) {
        int*      shown = g_nodes_shown;
        const int n     = nodesShownOrder(shown);
        int       idx   = -1;
        {
            om::mc::StoreLock l;
            idx = om::mc::contactsFind(om::mc::contacts(), pub);
        }
        nodes_focus = om::ui::nodeMenuFocusAfterRemove(shown, n, idx, old_focus);
    };

    // The sheet's current rows, read under the lock: the count for Up/Down and the action Enter would run.
    auto nodeMenuRowCount = [&](int store_index, om::ui::NodeMenuRow* out, int max) -> int {
        om::mc::StoreLock     l;
        om::mc::ContactStore& cs = om::mc::contacts();
        if ((size_t)store_index >= cs.count) return 0;
        om::ui::NodeMenuContext ctx;
        ctx.advType      = cs.c[store_index].type;
        ctx.hasKey       = !om::mc::contactKeyIncomplete(cs.c[store_index].pub);
        ctx.favourite    = cs.c[store_index].favourite;
        ctx.in_radio     = cs.c[store_index].in_radio;
        ctx.session_only = cs.c[store_index].session_only;   // S516: "Save to SD"
        ctx.pathKnown    = om::mc::contactHasOutPath(cs.c[store_index]);
        ctx.pingPending  = om::mc::nodePingPendingFor(cs.c[store_index].pub);
        ctx.tracePending = om::mc::nodeTracePendingFor(cs.c[store_index].pub);
        return om::ui::nodeMenuRows(ctx, out, max);
    };

    // ---- S515/EST-469: the message selection, its menu, and the Info sheet --------------------------------
    // The RULES are core/chat_select.h (host-tested); these lambdas read the store under its lock and perform the
    // side effects. The selection itself lives in `chat_sel_seq` (see above), so a message arriving while the box
    // is up cannot move the frame to a different line.
    auto chatCloseSelection = [&]() {
        chat_sel        = false;
        chat_sel_seq    = 0;
        chat_sel_index  = -1;
        chat_scroll     = 0;   // S524 r6: the next box opens at the newest message, with the view at the bottom
        chat_menu_open  = false;
        chat_menu_focus = 0;
        chat_info_open  = false;
    };

    // ---- S516/EST-481: the composer's mention mode and its name picker --------------------------------------
    // The RULES are core/chat_mention_edit.h (host-tested). This lambda only reaches the node table: ONE lock,
    // names COPIED out into chat_mention_rows, and nothing that points into the table survives the release (the
    // S516 round 1 class). Called after every keystroke that changes the typed letters.
    auto mentionPickRefresh = [&]() {
        chat_mention_count = 0;
        chat_mention_focus = 0;
        if (!chat_mention) {
            chat_mention_pick = false;
            return;
        }
        char query[om::mc::kNameBytes];
        om::ui::mentionQuery(composer, composer_len, query, sizeof(query));
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            for (size_t i = 0; i < cs.count && i < om::mc::kMaxNodes; ++i) {
                const om::mc::Contact& c = cs.c[i];
                if (c.name[0] == '\0') continue;
                if (om::mc::contactKeyIncomplete(c.pub)) continue;   // a prefix-only row is not a node
                if (!om::ui::mentionMatches(c.name, query)) continue;
                om::ui::MentionRow r;
                snprintf(r.name, sizeof(r.name), "%s", c.name);   // the COPY (never `c.name`)
                r.favourite = c.favourite;
                r.in_radio  = c.in_radio;
                r.heard_at  = c.heard_at;
                om::ui::mentionInsert(chat_mention_rows, &chat_mention_count, om::ui::kMentionPickRows, r);
            }
        }
        chat_mention_pick = chat_mention_count > 0;
    };

    // Leaving the open chat: one implementation for Esc in the composer and for the module's own key, so the
    // mention mode and its pop-up cannot outlive the chat they belong to. The DRAFT is kept, as before.
    auto chatLeaveOpen = [&]() {
        if (chat_dm_open) {
            om::mc::noteDmRead(chat_dm_pub);
            chat_dm_open = false;
        } else {
            om::mc::noteChannelRead((uint8_t)chat_focus);
        }
        om::mc::flushSeenPoints(true);   // S530 P8: leaving the chat makes the seen point durable now
        chat_open         = false;
        chat_scroll       = 0;
        chat_mention      = false;
        chat_mention_pick = false;
        chat_mention_focus = 0;
        chat_mention_count = 0;
        g_emoji_picker.close();   // S529 M3: the sheet belongs to the composer it was opened from
        g_emoji_target = om::emoji::Field::None;
        chatCloseSelection();
    };

    // How many messages the open chat holds (0 for a channel with nothing on it yet).
    auto chatMsgCount = [&]() -> int {
        om::mc::StoreLock l;
        if (chat_dm_open) {
            int idx[om::mc::kMaxDms];
            return (int)om::mc::dmForPeer(om::mc::dmThreads(), chat_dm_pub, idx, om::mc::kMaxDms);
        }
        int idx[om::mc::kMaxMessages];
        return (int)om::mc::messagesForChannel(om::mc::messages(), (uint8_t)chat_focus, idx, om::mc::kMaxMessages);
    };

    // The seq of the message `from_newest` positions back from the newest (0 = the newest itself), 0 for none.
    auto chatSeqAtFromNewest = [&](int from_newest) -> uint32_t {
        om::mc::StoreLock l;
        if (chat_dm_open) {
            int          idx[om::mc::kMaxDms];
            const size_t n = om::mc::dmForPeer(om::mc::dmThreads(), chat_dm_pub, idx, om::mc::kMaxDms);
            const int    i = (int)n - 1 - from_newest;
            if (i < 0 || i >= (int)n) return 0;
            const om::mc::DmMessage* m = om::mc::dmAt(om::mc::dmThreads(), (size_t)idx[i]);
            return m != nullptr ? m->seq : 0;
        }
        int          idx[om::mc::kMaxMessages];
        const size_t n = om::mc::messagesForChannel(om::mc::messages(), (uint8_t)chat_focus, idx,
                                                    om::mc::kMaxMessages);
        const int    i = (int)n - 1 - from_newest;
        if (i < 0 || i >= (int)n) return 0;
        const om::mc::Message* m = om::mc::messagesAt(om::mc::messages(), (size_t)idx[i]);
        return m != nullptr ? m->seq : 0;
    };

    // Up/Down inside the box, in ONE pass under the store's lock: the list, where the selected seq sits in it, the
    // rule (core/chat_select::chatSelMove) and the seq the box lands on. False = the move leaves the box (Down past
    // the newest). One lock and one list, so a message arriving mid-press cannot make the box jump by two.
    auto chatSelStep = [&](int delta, uint32_t* out_seq) -> bool {
        if (out_seq == nullptr) return false;
        *out_seq = 0;
        static uint32_t   seqs[om::mc::kMaxMessages];
        int               n = 0;
        om::mc::StoreLock l;
        if (chat_dm_open) {
            int idx[om::mc::kMaxDms];
            n = (int)om::mc::dmForPeer(om::mc::dmThreads(), chat_dm_pub, idx, om::mc::kMaxDms);
            for (int i = 0; i < n; ++i) {
                const om::mc::DmMessage* m = om::mc::dmAt(om::mc::dmThreads(), (size_t)idx[i]);
                seqs[i]                    = m != nullptr ? m->seq : 0;
            }
        } else {
            int idx[om::mc::kMaxMessages];
            n = (int)om::mc::messagesForChannel(om::mc::messages(), (uint8_t)chat_focus, idx, om::mc::kMaxMessages);
            for (int i = 0; i < n; ++i) {
                const om::mc::Message* m = om::mc::messagesAt(om::mc::messages(), (size_t)idx[i]);
                seqs[i]                  = m != nullptr ? m->seq : 0;
            }
        }
        const int                 at = om::ui::chatSelIndexForSeq(seqs, n, chat_sel_seq);
        const om::ui::ChatSelMove mv = om::ui::chatSelMove(at, delta, n);
        if (!mv.active) return false;
        *out_seq = seqs[mv.index];
        return true;
    };

    // The selected message's facts, from whichever ring the open chat reads. False when it is gone (the ring
    // evicted it while a sheet was up) — the caller then closes the selection instead of acting on nothing.
    auto chatSelLoad = [&](ChatSelMsg* out) -> bool {
        if (out == nullptr) return false;
        *out = ChatSelMsg();
        if (chat_sel_seq == 0) return false;
        om::mc::StoreLock l;
        if (chat_dm_open) {
            int          idx[om::mc::kMaxDms];
            const size_t n = om::mc::dmForPeer(om::mc::dmThreads(), chat_dm_pub, idx, om::mc::kMaxDms);
            for (size_t i = 0; i < n; ++i) {
                const om::mc::DmMessage* m = om::mc::dmAt(om::mc::dmThreads(), (size_t)idx[i]);
                if (m != nullptr && m->seq == chat_sel_seq) {
                    chatSelCopy(*m, out);
                    // A DM ring names the peer; the frame's own sender word is ours when the line is outgoing.
                    snprintf(out->sender, sizeof(out->sender), "%s", m->peer_name);
                    return true;
                }
            }
        } else {
            int          idx[om::mc::kMaxMessages];
            const size_t n = om::mc::messagesForChannel(om::mc::messages(), (uint8_t)chat_focus, idx,
                                                        om::mc::kMaxMessages);
            for (size_t i = 0; i < n; ++i) {
                const om::mc::Message* m = om::mc::messagesAt(om::mc::messages(), (size_t)idx[i]);
                if (m != nullptr && m->seq == chat_sel_seq) {
                    chatSelCopy(*m, out);
                    snprintf(out->sender, sizeof(out->sender), "%s", m->sender);
                    return true;
                }
            }
        }
        return false;
    };

    // The menu's rows for one message: the sender resolved to a NODE (a DM thread knows the peer's key; a channel
    // message carries only a name, and then only an exact, unique match counts). `node_out` hands that row to the
    // action Enter runs, so DM/Map/Node cannot resolve it a second time and land somewhere else.
    auto chatMenuBuild = [&](const ChatSelMsg& m, om::ui::ChatMsgRow* rows, int* node_out) -> int {
        om::ui::ChatMsgContext ctx;
        ctx.kind   = m.outgoing ? om::ui::ChatMsgKind::Own
                                : (chat_dm_open ? om::ui::ChatMsgKind::IncomingDm
                                                : om::ui::ChatMsgKind::IncomingChannel);
        ctx.sender = m.sender;
        ctx.in_dm  = chat_dm_open;
        char        note[40] = "";
        const char* why      = "";
        int         node     = -1;
        {
            om::mc::StoreLock l;
            if (!m.outgoing) {
                if (chat_dm_open) {
                    node = om::mc::contactsFind(om::mc::contacts(), chat_dm_pub);
                    why  = node >= 0 ? "" : "unknown node";
                } else {
                    const om::ui::ChatNodeByName byname = om::ui::chatNodeByName(om::mc::contacts(), m.sender);
                    node = byname.index;
                    why  = om::ui::chatNodeNote(byname, note, sizeof(note));
                }
                if (node >= 0) {
                    const om::mc::Contact& c = om::mc::contacts().c[node];
                    ctx.node_has_position = om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6);
                }
            }
        }
        ctx.node_index = node;
        ctx.node_note  = why;   // a literal or `note`: both outlive the call, which copies them into the rows
        if (node_out != nullptr) *node_out = node;
        return om::ui::chatMsgRows(ctx, rows, om::ui::kMaxChatMenuRows);
    };

    // S524 r3: the menu's Reply and the direct `r`/`R` key are the SAME action, so it lives here once. There is
    // no Reply on our own line (the menu has no such row either), so the key then does nothing at all.
    auto chatDoReply = [&](const ChatSelMsg& m) {
        if (m.outgoing) return;
        // Back to the composer. On a CHANNEL the reply IS the MeshCore mention "@[Name] " in front of the draft
        // (S516/EST-481; OverMesh's replyToMc); a DM thread already says who it is for, so it adds no bytes.
        if (!chat_dm_open) {
            char         prefix[40];
            const size_t plen = om::ui::chatReplyPrefix(prefix, sizeof(prefix), m.sender);
            if (plen > 0 && composer_len + plen < sizeof(composer)) {
                memmove(composer + plen, composer, composer_len + 1);
                memcpy(composer, prefix, plen);
                composer_len += plen;
                composer_cursor = composer_len;   // the reply prefix moves the caret to the new end
            }
        }
        chatCloseSelection();
    };

    // S524 r3: `c`/`C` and the menu's Copy text row. The stored text is appended by core/chat_select (host-tested:
    // separator space, whole-character cut), then every selection/menu/mention state is dropped so the composer
    // takes keys again with the caret at the new end.
    auto chatDoCopy = [&](const ChatSelMsg& m) {
        const om::ui::ChatCopyResult cp =
            om::ui::chatCopyText(composer, sizeof(composer), composer_len, m.text);
        composer_len       = cp.len;
        composer_cursor    = cp.len;
        chatCloseSelection();
        chat_mention       = false;
        chat_mention_pick  = false;
        chat_mention_focus = 0;
        chat_mention_count = 0;
        if (cp.shortened) {
            chat_notice          = "Copied, shortened to fit";
            chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
        } else {
            chat_notice          = nullptr;   // a copy that fit leaves no stale refusal behind
            chat_notice_until_us = 0;
        }
    };

    // The Info sheet's lines for one message.
    auto chatInfoBuild = [&](const ChatSelMsg& m, char* title, size_t title_cap, char* sub, size_t sub_cap,
                             om::ui::InfoRow* rows) -> int {
        om::ui::ChatInfo in;
        in.kind     = m.outgoing ? om::ui::ChatMsgKind::Own
                                 : (chat_dm_open ? om::ui::ChatMsgKind::IncomingDm
                                                 : om::ui::ChatMsgKind::IncomingChannel);
        in.outgoing = m.outgoing;
        snprintf(in.sender, sizeof(in.sender), "%s", m.sender);
        if (!chat_dm_open)
            snprintf(in.chat_name, sizeof(in.chat_name), "%s", om::mc::channelName((size_t)chat_focus));
        if (m.ts != 0) om::time_source::hhmmOf(m.ts, in.sent, sizeof(in.sent));
        // The arrival time is OUR clock and a restored record does not keep it (the log stores one wall time), so
        // after a restart this stays empty and the sheet says so.
        if (!m.restored && m.local_ts != 0) om::time_source::hhmmOf(m.local_ts, in.received, sizeof(in.received));
        in.restored   = m.restored;
        in.route      = m.route;
        in.hops_known = m.hops_known;
        in.hops       = m.hops;
        in.hash_size  = m.hash_size;
        in.path_bytes = m.path_bytes;
        in.frame_len  = m.frame_len;
        in.signal_dbm = m.signal_dbm;
        in.copies     = m.copies;
        if (m.path_bytes > 0 && m.path_bytes <= sizeof(in.path)) memcpy(in.path, m.path, m.path_bytes);
        om::ui::chatInfoHead(in, title, title_cap, sub, sub_cap);
        om::mc::StoreLock l;
        return om::ui::chatInfoRows(in, om::mc::contacts(), rows, om::ui::kMaxInfoRows);
    };

    // "Node": the Nodes page with the box on that node. A name that only resolves inside the current filter or
    // search would put the box on somebody else, so the filter is cleared to All and the query dropped first —
    // the one place the chat may change another page's state, and it changes it to the state that shows the node.
    auto focusNodeInNodesList = [&](int store_index) {
        if (store_index < 0) return;
        nodes_bar = false;
        nodes_query[0] = '\0';
        nodes_query_len = 0;
        nodes_query_cursor = 0;
        int*      shown = g_nodes_shown;
        int       pos   = om::ui::nodeMenuFocusFollow(shown, nodesShownOrder(shown), store_index);
        if (pos < 0) {
            nodes_view = om::ui::kNodeViewDefault;
            pos        = om::ui::nodeMenuFocusFollow(shown, nodesShownOrder(shown), store_index);
        }
        if (pos >= 0) nodes_focus = pos;
        core.goPage(tm::Page::Nodes);
        // No repaint flag here: `dirty` is declared further down and the key handler that calls this already sets
        // it. One writer of that flag per press is the rule in this loop.
    };

    // "Map": the node menu's own path (centreOnNode at z15, the gold highlight ring, the Map page). It sets the
    // SAME highlight state the node menu sets, so the map cannot tell which page asked.
    auto centreMapOnStoreNode = [&](int store_index) -> bool {
        if (store_index < 0) return false;
        uint8_t pub[32] = {0};
        int     nz2     = 30;   // z15, a WHOLE level (the node menu's Map item)
        int64_t nwx     = 0, nwy = 0;
        {
            om::mc::StoreLock     l;
            om::mc::ContactStore& cs = om::mc::contacts();
            if ((size_t)store_index >= cs.count) return false;
            memcpy(pub, cs.c[store_index].pub, sizeof(pub));
            if (!om::map::centreOnZoomNode(cs.c[store_index].lat_e6, cs.c[store_index].lon_e6, 30,
                                           om::ui::mapDrawW(map_panel_open), om::ui::kMapAreaH, &nz2, &nwx,
                                           &nwy))
                return false;
        }
        map_z2            = nz2;
        map_wx           = nwx;
        map_wy           = nwy;
        memcpy(map_highlight_pub, pub, sizeof(map_highlight_pub));
        map_highlight    = true;
        map_view_changed = true;
        core.goPage(tm::Page::Map);
        return true;   // the caller's dirty flag repaints; see focusNodeInNodesList
    };

    auto drawChatPage = [&]() {
        // S516 (Claude): ChatView is 4,836 B (the v64 chat menu added menu[5] + info[14]); built on the 8 KB main
        // stack it overflowed on the device ("Stack protection fault" in task main, 2026-11-20, every Chat open).
        // One static view, rebuilt in place each frame (placement new = the same defaults as a fresh local); only
        // the main task draws.
        static_assert(std::is_trivially_destructible<om::ui::ChatView>::value,
                      "ChatView is rebuilt in place every frame");
        static om::ui::ChatView cv_storage;
        om::ui::ChatView&       cv = *new (&cv_storage) om::ui::ChatView();
        cv.open          = chat_open;
        cv.dm_open       = chat_dm_open;
        cv.msg_size      = om::msgsizestore::value();   // S555: the live message text size, no restart
        cv.clock         = clockText();
        cv.battery_pct   = view.battery_pct;
        cv.charging      = view.charging;
        cv.focus_col     = chat_col;
        cv.focus_row     = (chat_col == om::mc::kColChannels) ? chat_focus : chat_dm_focus;
        cv.scroll[0]     = chat_card_scroll[0];
        cv.scroll[1]     = chat_card_scroll[1];
        cv.composer      = composer;
        cv.composer_cursor = composer_cursor;
        // S533 rR (R6): the open chat's own part limit feeds the counter, so its "N msgs" and Enter's split are
        // decided from the same number. The buffer is static because the view only carries a pointer.
        static char counter_text[16];
        const om::mc::MessageCounter counter =
            om::mc::messageCounter(composer, chat_dm_open ? om::mc::dmPartLimit()
                                                          : om::mc::channelPartLimit(strlen(om::mc::nodeName())));
        snprintf(counter_text, sizeof(counter_text), "%s", counter.text);
        cv.byte_counter   = counter_text;
        cv.counter_warn   = (counter.tone == om::mc::CounterTone::Warn);
        cv.counter_danger = (counter.tone == om::mc::CounterTone::Danger);
        // S529 M3: the picker's cells are the sheet's cells; the pure state is fed the same numbers.
        g_emoji_picker.setGrid(om::ui::kPickCols, om::ui::kPickRows);
        cv.picker        = &g_emoji_picker;
        // S516/EST-481: the mention mode + the picker rows the page draws (rows are already copies).
        cv.mention_active = chat_mention;
        cv.mention_pick   = chat_mention_pick;
        cv.mention_focus  = chat_mention_focus;
        cv.mention_count  = chat_mention_count;
        for (int i = 0; i < om::ui::kMentionPickRows; ++i) cv.mention_rows[i] = chat_mention_rows[i];
        // S513: the notice is only in the view while it is live, so the page needs no clock of its own.
        cv.notice        = (chat_notice != nullptr && esp_timer_get_time() < chat_notice_until_us) ? chat_notice : nullptr;
        // S552 M2: split-send progress is read-only status; the head shows "sending i/N" while parts remain.
        cv.sending       = om::mc::outboxDraining();
        cv.send_part     = om::mc::outboxSendingPart();
        cv.send_count    = om::mc::outboxPartCount();
        const int chans  = (int)om::mc::channelCount();
        cv.channel_count = chans;
        {
            om::mc::StoreLock l;
            om::mc::MessageRing& msgs = om::mc::messages();
            om::mc::ReadState&   rs   = om::mc::readState();
            if (chat_focus >= chans) chat_focus = chans > 0 ? chans - 1 : 0;
            if (chat_focus < 0) chat_focus = 0;

            if (!chat_open) {
                int total    = 0;
                cv.row_count = 0;
                for (int i = 0; i < chans && cv.row_count < om::ui::kChatRows; i++) {
                    const int            slot = cv.row_count++;
                    om::ui::ChatRowView& row  = cv.rows[slot];
                    const uint32_t       unread = om::mc::unreadForChannel(msgs, rs, (uint8_t)i);
                    total += (int)unread;
                    // S556 C-B11: 1..99 exact, 99+ above (the L2's badgeText rule).
                    om::mc::unreadBadgeText(unread, row.left, sizeof(row.left));
                    row.title = om::mc::channelName((size_t)i);
                    const om::mc::ChannelSummary sum = om::mc::channelSummary(msgs, (uint8_t)i);
                    static char previews[om::ui::kChatRows][kChatPreview];
                    char*       preview = previews[slot];
                    if (sum.has) snprintf(preview, kChatPreview, "%s: %s", sum.sender, sum.text);
                    else snprintf(preview, kChatPreview, "no messages yet");
                    row.body   = preview;
                    row.unread = unread > 0;
                    // S552-H: the quiet number key (1..8) and the channel's scope label on the card.
                    row.number = i + 1;
                    char stored_scope[meshcore::kScopeNameMax + 1] = "";
                    om::mc::channelScopeStored((size_t)i, stored_scope, sizeof(stored_scope));
                    chatScopeShortText(stored_scope, row.scope, sizeof(row.scope));
                    if (sum.has) {
                        // S513/EST-430: a card's right-hand value is the newest message's LOCAL time (the ticket's
                        // HH:MM), not an age. The summary's ts is already our clock when it arrived (local_ts when
                        // set), so a peer with a wrong clock cannot put a nonsense hour on the card.
                        om::time_source::hhmmOf(sum.ts ? sum.ts : om::time_source::epochNow(), row.right,
                                                sizeof(row.right));
                    }
                }

                // S513/EST-434: the DM column. Threads come newest first from the store (item 3); the card is the
                // name (or the 8-hex prefix while a restored thread has no name), unread badge, the newest text
                // and its LOCAL HH:MM.
                om::mc::ContactStore& cs  = om::mc::contacts();
                om::mc::DmRing&       dmr = om::mc::dmThreads();
                // S556 C-B10: the full contact-name width (kNameBytes); drawTextClipped does the width clip
                // with an ellipsis, never through a UTF-8 sequence.
                static char dm_titles[om::ui::kChatRows][om::mc::kNameBytes];
                static char dm_previews[om::ui::kChatRows][kChatPreview];
                om::mc::DmSummary dsums[om::ui::kChatRows];
                const size_t      dn = om::mc::dmThreadSummaries(dmr, cs, dsums, om::ui::kChatRows);
                chat_dm_count        = (int)dn;
                cv.dm_count          = chat_dm_count;
                for (size_t i = 0; i < dn; i++) {
                    om::ui::ChatRowView& row = cv.dms[i];
                    if (dsums[i].name != nullptr && dsums[i].name[0] != '\0') {
                        snprintf(dm_titles[i], sizeof(dm_titles[i]), "%s", dsums[i].name);
                    } else {
                        snprintf(dm_titles[i], sizeof(dm_titles[i]), "%02x%02x%02x%02x", dsums[i].pub[0],
                                 dsums[i].pub[1], dsums[i].pub[2], dsums[i].pub[3]);
                    }
                    row.title = dm_titles[i];
                    snprintf(dm_previews[i], kChatPreview, "%s", dsums[i].text[0] ? dsums[i].text : "no messages yet");
                    row.body   = dm_previews[i];
                    row.unread = dsums[i].unread > 0;
                    om::mc::unreadBadgeText(dsums[i].unread, row.left, sizeof(row.left));
                    // S556 C-B8: the head's "N unread" counts DMs too, like the cards and the status icon.
                    total += (int)dsums[i].unread;
                    om::time_source::hhmmOf(dsums[i].ts ? dsums[i].ts : om::time_source::epochNow(), row.right,
                                            sizeof(row.right));
                }
                cv.unread_total = total;

                // The card columns: the channels the store gave us, and the DM threads above.
                // The scroll is decided HERE, with the page's own grid (chatCardGrid), so the drawer and this
                // decision cannot disagree about how many cards fit.
                const om::mc::CardGrid grid = om::ui::chatCardGrid();
                for (int col = 0; col < om::mc::kCardCols; col++) {
                    const int count = (col == om::mc::kColChannels) ? cv.row_count : cv.dm_count;
                    const int row   = (col == om::mc::kColChannels) ? chat_focus : chat_dm_focus;
                    chat_card_scroll[col] = om::mc::cardScroll(grid, count, row, chat_card_scroll[col]);
                    cv.scroll[col]        = chat_card_scroll[col];
                }

                // S552-H: the region quick-set sheet over the Chat list.
                if (g_region_pick_open) {
                    const int rch = g_region_pick_channel;
                    if (rch < 0 || rch >= chans) {
                        regionPickClose();
                    } else {
                        regionPickClamp();
                        const meshcore::RegionList& saved = om::regions::list();
                        const int saved_n =
                            saved.count > meshcore::kRegionListMax ? meshcore::kRegionListMax : saved.count;
                        char stored[meshcore::kScopeNameMax + 1] = "";
                        om::mc::channelScopeStored((size_t)rch, stored, sizeof(stored));
                        const meshcore::ScopeMode mode = meshcore::scopeModeFor(stored);
                        char stored_canon[meshcore::kScopeNameMax + 1] = "";
                        bool stored_is_region = false;
                        if (mode == meshcore::ScopeMode::Region &&
                            meshcore::scopeNameCanonical(stored, stored_canon, (int)sizeof(stored_canon)) > 0)
                            stored_is_region = true;

                        cv.region_pick_open = true;
                        snprintf(cv.region_pick_title, sizeof(cv.region_pick_title), "Region / scope");
                        int row_i = 0;
                        auto add_pick_row = [&](const char* label, bool now) {
                            if (row_i >= om::ui::kChatRegionPickRows) return;
                            om::ui::ChatRegionPickRow& pr = cv.region_pick[row_i++];
                            snprintf(pr.label, sizeof(pr.label), "%s", label);
                            snprintf(pr.value, sizeof(pr.value), "%s", now ? "now" : "");
                            pr.dim = false;
                        };
                        add_pick_row("Default", mode == meshcore::ScopeMode::Default);
                        add_pick_row("No scope", mode == meshcore::ScopeMode::None);
                        for (int i = 0; i < saved_n; ++i) {
                            char label[sizeof(cv.region_pick[0].label)] = "";
                            snprintf(label, sizeof(label), "#%s", saved.name[i]);
                            add_pick_row(label, stored_is_region && strcmp(saved.name[i], stored_canon) == 0);
                        }
                        add_pick_row("New region...", false);
                        cv.region_pick_count = row_i;
                        cv.region_pick_focus = g_region_pick_focus;
                        cv.region_pick_scroll = g_region_pick_scroll;
                        const char* chname = om::mc::channelName((size_t)rch);
                        if (cv.region_pick_count > om::ui::kChatRegionPickVisibleRows) {
                            int last = g_region_pick_scroll + om::ui::kChatRegionPickVisibleRows;
                            if (last > cv.region_pick_count) last = cv.region_pick_count;
                            snprintf(cv.region_pick_sub, sizeof(cv.region_pick_sub), "%s · %d-%d of %d", chname,
                                     g_region_pick_scroll + 1, last, cv.region_pick_count);
                        } else {
                            snprintf(cv.region_pick_sub, sizeof(cv.region_pick_sub), "%s", chname);
                        }
                    }
                }

                // S552-H: the New region text sheet over the Chat list.
                if (g_region_edit_open) {
                    const int ech = g_region_edit_channel;
                    if (ech < 0 || ech >= chans) {
                        regionScopeEditClose();
                    } else {
                        cv.scope_edit_open = true;
                        snprintf(cv.scope_edit_title, sizeof(cv.scope_edit_title), "Region name");
                        snprintf(cv.scope_edit_hint, sizeof(cv.scope_edit_hint),
                                 "Region, #tag characters, 30 maximum; case matters");
                        cv.scope_edit_text   = settings_draft;
                        cv.scope_edit_len    = settings_draft_len;
                        cv.scope_edit_cursor = settings_draft_cursor;
                        cv.scope_edit_max    = meshcore::kScopeNameMax;
                    }
                }
            } else {
                // The open view is one of two things: a channel's messages, or a DM thread's. Both go through the
                // SAME window/wrap code below, so a thread and a channel cannot drift in how they scroll.
                struct Src {
                    const char*       text;
                    const char*       sender;
                    uint32_t          local_ts;
                    uint32_t          ts;
                    bool              outgoing;
                    uint8_t           delivery;   // S513/EST-439: an outgoing DM's DmState (dm_delivery.h)
                    om::mc::MsgMeta   meta;       // S515/EST-462: hops/via, bytes, copies — built from the message
                    uint32_t          seq;        // S515/EST-469: what the selection box holds on to
                };
                static Src srcs[om::mc::kMaxDms];
                int        idx[om::mc::kMaxDms];
                size_t     n = 0;
                if (chat_dm_open) {
                    snprintf(cv.channel_name, sizeof(cv.channel_name), "%s", chat_dm_name);
                    om::mc::DmRing& dmr = om::mc::dmThreads();
                    n = om::mc::dmForPeer(dmr, chat_dm_pub, idx, om::mc::kMaxDms);
                    for (size_t i = 0; i < n; i++) {
                        const om::mc::DmMessage* m = om::mc::dmAt(dmr, (size_t)idx[i]);
                        if (m == nullptr) continue;
                        srcs[i] = {m->text, m->peer_name, m->local_ts, m->ts, m->outgoing,
                                   (uint8_t)m->delivery, chatMetaFor(*m), m->seq};
                    }
                } else {
                    snprintf(cv.channel_name, sizeof(cv.channel_name), "%s",
                             om::mc::channelName((size_t)chat_focus));
                    // S513/EST-440: the open channel's scope, in the ticket's words on the head's dim
                    // right side ("scope #si" / "no scope"; empty = unscoped). Read through the live
                    // hash and cached after the first read, so this is not a flash read per redraw.
                    om::mc::channelScopeHead((size_t)chat_focus, cv.scope, sizeof(cv.scope));
                    n = om::mc::messagesForChannel(msgs, (uint8_t)chat_focus, idx, om::mc::kMaxMessages);
                    for (size_t i = 0; i < n; i++) {
                        const om::mc::Message* m = om::mc::messagesAt(msgs, (size_t)idx[i]);
                        if (m == nullptr) continue;
                        srcs[i] = {m->text, m->sender, m->local_ts, m->ts, m->outgoing, 0, chatMetaFor(*m), m->seq};
                    }
                }

                // S515/EST-469: the selection box, kept by SEQ. A message that arrives while the box is up does not
                // move it — the frame stays on the same line. S524 r6: the scroll now KEEPS THE BOX VISIBLE
                // (chatSelScrollKeep) instead of pinning it to the bottom; with no box this chat is pinned to the
                // newest message.
                if (chat_sel) {
                    static uint32_t seqs[om::mc::kMaxDms];
                    for (size_t i = 0; i < n; i++) seqs[i] = srcs[i].seq;
                    chat_sel_index = om::ui::chatSelIndexForSeq(seqs, (int)n, chat_sel_seq);
                    if (chat_sel_index < 0) {
                        chatCloseSelection();   // the ring evicted it: there is nothing left to frame
                    }
                } else {
                    chat_scroll    = 0;
                    chat_sel_index = -1;
                }

                // How many lines every message takes. Wrapping is core logic (chat_layout) measured with the real
                // body font; chatWindow then decides which messages fit in the space above the composer.
                // S516/EST-481: it wraps the DRAWN form ("@[Name]" already reads "@Name"), and measures THAT text,
                // so the hidden brackets cannot make the measured width disagree with what drawMsgLine draws.
                // S555: the face, line box, gap and available height all come from core/chat_size.h's ONE table
                // (the same table chat_page.cpp draws with).
                const om::mc::MsgSize     msg_size   = cv.msg_size;
                const om::mc::MsgSizeSpec& wrap_style = om::mc::chatWrapStyle(msg_size);
                const om::mc::ChatGeometry cg        = om::ui::chatGeometryFor(msg_size);
                static int             line_counts[om::mc::kMaxDms];
                static om::mc::Wrapped wraps[om::mc::kMaxDms];
                // S530 P2: the ring only appends, so a message's Wrapped is wrapped once and reused until its
                // drawn text (or the face/width) changes. S555: the cache is file scope (the Settings cycle can
                // clear it) AND the key carries the size+body face, so a size change can never reuse a wrap
                // made at another size.
                static int wrap_cache_chat = -2;
                const int  wrap_chat_key   = ((chat_dm_open ? -1 : chat_focus) * 8) + (int)msg_size;
                if (wrap_chat_key != wrap_cache_chat) {
                    g_chat_wrap_cache.clear();
                    wrap_cache_chat = wrap_chat_key;
                }
                const om::ui::Font*    body     = om::ui::fontFor(om::ui::faceOf(wrap_style.body_face));
                const int              body_key = om::mc::chatWrapKey(msg_size);
                char                   drawn[om::mc::kTextBytes];
                for (size_t i = 0; i < n; i++) {
                    om::ui::mentionDrawn(srcs[i].text != nullptr ? srcs[i].text : "", drawn, sizeof(drawn), nullptr, 0);
                    const om::mc::Wrapped* cached =
                        g_chat_wrap_cache.find(srcs[i].seq, body_key, om::ui::kTmChatBodyW, drawn);
                    if (cached == nullptr) {
                        const om::mc::Wrapped fresh =
                            om::mc::wrapText(drawn, om::ui::kTmChatBodyW, measureBody, (void*)body);
                        g_chat_wrap_cache.noteMiss();
                        cached = g_chat_wrap_cache.put(srcs[i].seq, body_key, om::ui::kTmChatBodyW, drawn, fresh);
                    }
                    wraps[i] = *cached;
                    line_counts[i] = 1 + (int)(wraps[i].count ? wraps[i].count : 1);
                }
                // S524 r6: the box no longer sits at the bottom of every window. Its scroll is the previous
                // frame's, moved only as far as needed to bring the selected message into the window (see
                // chatSelScrollKeep). `chat_scroll` lives between draws; it is reset to 0 when the box closes.
                // S555: the line height and gap come from the SAME wrap style the body face above came from
                // (chatWrapStyle); chat_page.cpp draws with chatDrawStyle — the armed test pins them equal.
                if (chat_sel && chat_sel_index >= 0) {
                    chat_scroll = om::ui::chatSelScrollKeep(line_counts, (int)n, wrap_style.line_h,
                                                            wrap_style.gap_h, cg.area_height, chat_scroll,
                                                            chat_sel_index);
                }
                // chatWindow clamps the scroll to the topmost FULL window (a plain Up must never hide the newest
                // message); the box must reach every message, the oldest included, so in selection mode the
                // unclamped chatWindowAt is the one that decides which messages are on screen.
                const om::mc::Window win =
                    chat_sel ? om::mc::chatWindowAt(line_counts, (int)n, wrap_style.line_h, wrap_style.gap_h,
                                                    cg.area_height, chat_scroll)
                             : om::mc::chatWindow(line_counts, (int)n, wrap_style.line_h, wrap_style.gap_h,
                                                  cg.area_height, chat_scroll);
                // No clamp back into `chat_scroll` any more: chatWindowAt already clamps to the list, and the box
                // needs the scrolls chatWindow would refuse (see core/chat_select::chatSelScroll).
                cv.hidden_above    = win.hidden_above;
                cv.hidden_below    = win.hidden_below;
                const uint32_t now = om::time_source::epochNow();
                cv.msg_count       = 0;
                for (int i = win.first; i <= win.last && cv.msg_count < om::ui::kChatRows; i++) {
                    const Src&             s  = srcs[i];
                    om::ui::ChatView::Msg& mv = cv.msgs[cv.msg_count++];
                    om::time_source::hhmmOf(s.local_ts ? s.local_ts : s.ts, mv.hhmm, sizeof(mv.hhmm));
                    snprintf(mv.sender, sizeof(mv.sender), "%s", s.sender != nullptr ? s.sender : "");
                    // S516/EST-481: the DRAWN form goes into the view (the ring keeps the stored bytes). The spans
                    // are byte ranges in `mv.text`, which is exactly what drawMsgLine colours; the wrap above used
                    // the same transform, so the line breaks and the widths agree.
                    const om::ui::MentionDrawn md =
                        om::ui::mentionDrawn(s.text != nullptr ? s.text : "", mv.text, sizeof(mv.text), mv.mention,
                                             om::ui::kMentionMaxSpans);
                    mv.mention_count = (uint8_t)md.spans;
                    om::mc::formatAge(now, s.local_ts ? s.local_ts : s.ts, mv.age, sizeof(mv.age));
                    mv.outgoing   = s.outgoing;
                    // S513/EST-439: the state after the time, in words (the font has no check glyph). "sending"
                    // until the ACK proves it, "delivered", or "no confirmation" after the last attempt. The L2's
                    // own tokens are dmStateToken()'s; the ticket's wording "no confirmation" wins for that one.
                    mv.state[0]   = '\0';
                    if (s.outgoing && chat_dm_open) {
                        switch ((om::ui::DmState)s.delivery) {
                            case om::ui::DmState::Sending: snprintf(mv.state, sizeof(mv.state), "sending"); break;
                            case om::ui::DmState::Delivered: snprintf(mv.state, sizeof(mv.state), "delivered"); break;
                            case om::ui::DmState::NotConfirmed:
                                snprintf(mv.state, sizeof(mv.state), "no confirmation");
                                break;
                            case om::ui::DmState::Failed: snprintf(mv.state, sizeof(mv.state), "not sent"); break;
                        }
                    }
                    // S515/EST-462: the dim tail — "3 hops via X · 87 B · heard 2×" (incoming) or "87 B ·
                    // repeated 2×" (ours). Unknown fields contribute nothing, so a restored line shows only
                    // what the record really carried.
                    om::mc::chatMetaText(s.meta, mv.meta, sizeof(mv.meta));
                    mv.line_count = wraps[i].count ? wraps[i].count : 1;
                    mv.clipped    = wraps[i].clipped;
                    for (int l = 0; l < om::mc::kMaxLines; l++) mv.line[l] = wraps[i].line[l];
                }

                // ---- S515/EST-469: the box, the menu on it, and the Info sheet it can open. Everything here is
                // read from the SELECTED message by its seq, so what a sheet shows and what the box frames are the
                // same line even while messages arrive.
                cv.sel = (chat_sel && chat_sel_index >= win.first && chat_sel_index <= win.last)
                             ? chat_sel_index - win.first
                             : -1;
                if (cv.sel >= 0 && cv.sel < cv.msg_count && chat_menu_open) {
                    ChatSelMsg sm;
                    if (chatSelLoad(&sm)) {
                        cv.menu_open  = true;
                        cv.menu_focus = chat_menu_focus;
                        cv.menu_count = chatMenuBuild(sm, cv.menu, nullptr);
                        snprintf(cv.menu_title, sizeof(cv.menu_title), "%s",
                                 sm.outgoing ? "your message"
                                             : (sm.sender[0] != '\0' ? sm.sender : "this message"));
                        char when[8] = "";
                        if (sm.local_ts != 0) om::time_source::hhmmOf(sm.local_ts, when, sizeof(when));
                        snprintf(cv.menu_sub, sizeof(cv.menu_sub), "%s%s%s",
                                 chat_dm_open ? "direct message" : "channel message", when[0] ? " \xC2\xB7 " : "",
                                 when);
                    }
                }
                if (cv.sel >= 0 && cv.sel < cv.msg_count && chat_info_open) {
                    ChatSelMsg sm;
                    if (chatSelLoad(&sm)) {
                        cv.info_open  = true;
                        cv.info_count = chatInfoBuild(sm, cv.info_title, sizeof(cv.info_title), cv.info_sub,
                                                      sizeof(cv.info_sub), cv.info);
                    }
                }
            }
            om::ui::drawChat(g_screen, cv);
            // S524: the DM delete question is the app's shared confirm sheet, drawn over the Chat list.
            // S552-H: the saved-region removal question uses the same one sheet.
            if (settings_frame.confirmOpen() &&
                (g_confirm_target == ConfirmTarget::DeleteDmConversation ||
                 g_confirm_target == ConfirmTarget::RemoveSavedRegion)) {
                om::ui::SettingsView sv;
                sv.confirm        = true;
                sv.confirm_title  = g_confirm_title;
                sv.confirm_text   = g_confirm_text;
                sv.confirm_apply  = g_confirm_apply;
                sv.confirm_danger = g_confirm_danger;
                sv.confirm_cancel = settings_frame.confirm_cancel;
                om::ui::drawConfirmSheet(g_screen, sv);
            }
            // S516 (Claude): the main stack's headroom, once, after the first full Chat draw (the page that overflowed).
            static bool s_chat_stack_logged = false;
            if (!s_chat_stack_logged) {
                s_chat_stack_logged = true;
                ESP_LOGI(TAG, "stack: main task %u B free at the low-water mark (after the first Chat draw)",
                         (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
            }
        }
    };

    // S524 r6: the HEARD panel's box follows a TRANSMISSION (its fingerprint), not a newest-first index. A packet
    // arriving inserts a row at the top and shifts every index by one; this re-finds the selected row by fp on
    // every draw/key, then moves the scroll only as far as needed to keep it visible.
    static uint32_t map_panel_view_fp[om::mc::kRxLogCap];

    // S527 rA: the NODES tab's own resync. The order is every contact heard this boot, newest first; the box is
    // re-found BY KEY, so a newer advert inserting a row above it moves the index, never the selection. A key
    // that left the table falls to "nothing selected", exactly like the HEARD panel's fingerprint rule. The
    // order lives in g_nodes_order: the Nodes page's buffer is idle while this page is drawn, and reusing it
    // keeps 8 KB of .bss out of the build.
    auto mapNodesResync = [&]() -> int {
        om::mc::StoreLock l;
        om::mc::ContactStore& cs = om::mc::contacts();
        const int n = (int)om::mc::contactsBootHeardOrder(cs, g_nodes_order, om::mc::kMaxNodes);
        map_nodes_count = n;
        if (n <= 0) {
            map_nodes_sel_valid = false;
            map_nodes_sel       = 0;
            map_nodes_scroll    = 0;
            return 0;
        }
        if (map_nodes_sel_valid) {
            const int at = om::ui::mapNodeSelIndexForKey(cs, g_nodes_order, n, map_nodes_sel_pub);
            if (at < 0) {
                map_nodes_sel_valid = false;   // the node left the list
                map_nodes_sel       = 0;
                map_nodes_scroll    = 0;
            } else {
                map_nodes_sel = at;
            }
        }
        if (!map_nodes_sel_valid) {
            map_nodes_sel    = 0;
            map_nodes_scroll = 0;
        }
        if (map_nodes_sel < map_nodes_scroll) map_nodes_scroll = map_nodes_sel;
        if (map_nodes_sel >= map_nodes_scroll + om::ui::kHeardRows)
            map_nodes_scroll = map_nodes_sel - om::ui::kHeardRows + 1;
        if (map_nodes_scroll < 0) map_nodes_scroll = 0;
        return n;
    };

    auto mapPanelResync = [&]() -> int {
        om::mc::StoreLock l;
        const int count = (int)om::mc::rxLogViewCount(om::mc::rxLog(), map_show_all);
        const int n     = count < (int)om::mc::kRxLogCap ? count : (int)om::mc::kRxLogCap;
        for (int i = 0; i < n; ++i) {
            const int            live = om::mc::rxLogViewIndex(om::mc::rxLog(), map_show_all, (size_t)i);
            const om::mc::RxRow* r    = om::mc::rxLogAt(om::mc::rxLog(), (size_t)live);
            map_panel_view_fp[i]      = (r != nullptr) ? r->fp : 0;
        }
        // S526 rA: NOTHING SELECTED IS A REAL STATE (fp == 0). The old resync owned "the row at this slot" on
        // every draw, so D's reset lasted one frame and row 0's path appeared at once. Now:
        //   · fp == 0 stays 0 (the panel opens in this state, and D's close clears it);
        //   · fp != 0 is re-found by fingerprint; if that packet LEFT the ring the panel falls to nothing
        //     selected — never to the row that slid into its slot (the old nearest-index clamp).
        if (map_panel_fp != 0) {
            const int at = om::mc::rxLogIndexForFp(map_panel_view_fp, n, map_panel_fp);
            if (at < 0) {
                map_panel_fp = 0;
            } else {
                map_panel_sel = at;
            }
        }
        if (n == 0) {
            map_panel_fp     = 0;
            map_panel_sel    = 0;
            map_panel_scroll = 0;
        }
        if (map_panel_sel < map_panel_scroll) map_panel_scroll = map_panel_sel;
        if (map_panel_sel >= map_panel_scroll + om::ui::kHeardRows)
            map_panel_scroll = map_panel_sel - om::ui::kHeardRows + 1;
        if (map_panel_scroll < 0) map_panel_scroll = 0;
        // The title line shows "NODES N" on BOTH tabs. On the NODES tab mapNodesResync() owns the order and
        // this count; on HEARD this cheap pass is enough (no sort).
        if (map_panel_tab != om::ui::kMapTabNodes)
            map_nodes_count = (int)om::mc::contactsBootHeardCount(om::mc::contacts());
        return n;
    };

    // ---- S529 N1/N2: WHERE the map is, in one place ------------------------------------------------------
    // mapPlaceAt: centre the view ON a coordinate at zoom z2, clamped exactly like a pan. The pixels are
    // map_pack's own slippy maths (worldPxXForLon/YForLat) at the SOURCE level, then the ONE projection scale.
    auto mapPlaceAt = [&](double lat, double lon, int z2, int w, int h, int64_t* wx, int64_t* wy) {
        const int src = om::map::zoomSourceZ(z2);
        *wx = om::map::worldPxXForLon(lon, src) - om::map::zoomScreenToWorld(z2, w / 2);
        *wy = om::map::worldPxYForLat(lat, src) - om::map::zoomScreenToWorld(z2, h / 2);
        om::map::clampWorldPixelZoom(z2, wx, wy, w, h);
    };
    // Presernov trg, Ljubljana — Filip's S513 ask (the map used to open on the tile near Litija).
    static constexpr double kMapLjLat = 46.0514, kMapLjLon = 14.5060;
    // Centre on My position at z2 (false when there is none: the caller says so, it never guesses).
    auto mapCentreMy = [&](const om::map::MyPosition& my, int z2, int w) -> bool {
        if (!my.set) return false;
        mapPlaceAt((double)my.lat_e6 / 1000000.0, (double)my.lon_e6 / 1000000.0, z2, w, om::ui::kMapAreaH,
                   &map_wx, &map_wy);
        map_highlight    = false;
        map_view_changed = true;
        return true;
    };
    // S535 V: would centring on `my` move the view by at least `min_px` on screen? The comparison is between the
    // current top-left and the target top-left at the same zoom, so it is the marker's real pixel movement.
    auto mapCentreMoved = [&](const om::map::MyPosition& my, int z2, int w, int min_px) -> bool {
        if (!my.set) return false;
        int64_t tx = 0, ty = 0;
        mapPlaceAt((double)my.lat_e6 / 1000000.0, (double)my.lon_e6 / 1000000.0, z2, w, om::ui::kMapAreaH, &tx,
                   &ty);
        const int64_t dx = tx > map_wx ? tx - map_wx : map_wx - tx;
        const int64_t dy = ty > map_wy ? ty - map_wy : map_wy - ty;
        const int     sx = (int)om::map::zoomWorldToScreen(z2, dx);
        const int     sy = (int)om::map::zoomWorldToScreen(z2, dy);
        return sx >= min_px || sy >= min_px;
    };
    // THE START VIEW (S529 N1, T5 of S534 round T): the decision is core/map_settings.h::startCentreForMaps,
    // host-tested; this only performs it. My position / Last position keep their saved place; an explicit
    // Ljubljana stays Ljubljana; only the old FALLBACK to Ljubljana moves to the first ON pack with known bounds.
    // S535 T2 (F5): the CENTRE moves, the ZOOM does not — Start zoom is the user's saved choice, so the pack's
    // min zoom is not read here; `z2p` is no longer rewritten.
    auto mapStartView = [&](int* z2p, int w, int64_t* wx, int64_t* wy) {
        if (z2p == nullptr) return;
        om::map::SavedView   saved;
        om::map::MyPosition  my;
        int64_t              sx = 0, sy = 0;
        int                  z2 = *z2p;
        // The saved record is always a WHOLE level (a half step is stored as the level below it), so the saved
        // conversion runs at that whole level and is then zoomed to z2 if z2 is a half step.
        const int  saved_whole = om::map::zoomWholeFloor(z2);
        const bool saved_ok = om::maplink::loadLastView(&saved) &&
                              om::map::startViewFromSaved(saved, saved_whole, w, om::ui::kMapAreaH, &sx, &sy);
        (void)om::gpslink::effective(&my, nullptr);
        om::map::PackStart pack_start;
        const bool          pack_ok = om::maplink::firstOnPackStart(&pack_start);
        const om::map::StartCentre sc =
            om::map::startCentreForMaps(om::maplink::mapStartPosition(), my.set, saved_ok, pack_ok);
        if (sc == om::map::StartCentre::SavedView) {
            if (om::map::zoom2Half(z2)) om::map::zoomToZoom(2 * saved_whole, z2, &sx, &sy, w, om::ui::kMapAreaH);
            *wx = sx;
            *wy = sy;
            om::map::clampWorldPixelZoom(z2, wx, wy, w, om::ui::kMapAreaH);
            return;
        }
        if (sc == om::map::StartCentre::MyPosition) {
            mapPlaceAt((double)my.lat_e6 / 1000000.0, (double)my.lon_e6 / 1000000.0, z2, w, om::ui::kMapAreaH, wx,
                       wy);
            return;
        }
        if (sc == om::map::StartCentre::PackBounds) {
            // F5: the first ON pack supplies the CENTRE only. The Start zoom is a saved user choice; the one
            // whole-level rule below returns it unchanged (the start is always a whole level).
            z2 = 2 * om::map::startZoomForPackFallback(om::map::zoomWholeFloor(z2));
            mapPlaceAt(pack_start.lat, pack_start.lon, z2, w, om::ui::kMapAreaH, wx, wy);
            return;
        }
        mapPlaceAt(kMapLjLat, kMapLjLon, z2, w, om::ui::kMapAreaH, wx, wy);
    };
    // S529 N2: FOLLOW's once-a-pass sync. A My-position change from ANY source (the manual pick today, GPS
    // later) re-centres the view at the CURRENT zoom while FOLLOW is on; a cleared position turns it off and
    // says why. The DECISION is core/map_focus.h::mapFollowPosition (host-tested). Returns true when it moved
    // the view or raised the notice, so the caller repaints.
    auto mapFollowSync = [&]() -> bool {
        om::map::MyPosition my;
        (void)om::gpslink::effective(&my, nullptr);
        const bool moved = (my.set != map_follow_seen_set) ||
                           (my.set && (my.lat_e6 != map_follow_lat_e6 || my.lon_e6 != map_follow_lon_e6));
        const om::ui::MapFollow st = om::ui::mapFollowPosition(map_follow, my.set, moved);
        const bool was_on = map_follow;
        map_follow          = st.follow;
        bool repaint = false;
        if (was_on && !st.follow && !my.set) {
            om::ui::noticeSet(kMapNoMyPos, 2500);
            ESP_LOGI(TAG, "map: follow off, My position cleared");
            repaint = true;
        }
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (st.centre) {
            const int  w     = om::ui::mapDrawW(map_panel_open);
            const bool due   = map_follow_last_centre_ms == 0 ||
                               (uint32_t)(now_ms - map_follow_last_centre_ms) >= 1000u;
            // S535 V: at most once a second, and only when the marker moved >= 2 px. While neither holds, the
            // seen point stays OLD on purpose, so the movement is still there at the next eligible second.
            if (due && mapCentreMoved(my, map_z2, w, 2)) {
                if (mapCentreMy(my, map_z2, w)) {
                    map_follow_last_centre_ms = now_ms == 0 ? 1 : now_ms;
                    map_follow_seen_set = my.set;
                    map_follow_lat_e6   = my.lat_e6;
                    map_follow_lon_e6   = my.lon_e6;
                    char ztext[8];
                    om::map::zoomText(map_z2, ztext, sizeof(ztext));
                    ESP_LOGI(TAG, "map: follow re-centred at %s", ztext);   // no coordinates: local only
                    repaint = true;
                }
            }
            // A move under 2 px is NOT recorded: the next eligible second compares against the LAST CENTRE,
            // so 1 px/s accumulates until it is worth a repaint instead of being forgotten each second.
        } else {
            map_follow_seen_set = my.set;
            map_follow_lat_e6   = my.lat_e6;
            map_follow_lon_e6   = my.lon_e6;
        }
        return repaint;
    };

    // ---- the Map page (step 6): the offline tiles from the card, pan with the arrows, zoom with +/-.
    auto drawMapPage = [&]() {
        if (map_panel_open) mapPanelResync();
        if (map_panel_open && map_panel_tab == om::ui::kMapTabNodes) (void)mapNodesResync();
        om::ui::MapView mv;
        mv.clock       = clockText();
        mv.battery_pct = view.battery_pct;
        mv.charging    = view.charging;
        mv.z2          = map_z2;
        const int map_w = om::ui::mapDrawW(map_panel_open);
        if (!om::maplink::ready() || !g_sd_mounted) {
            mv.problem = "No card: the map packs live on the SD card.";
        } else {
            if (map_wx < 0 || map_wy < 0) {
                // First draw. S514/EST-447, extended by S529 N1 and S534 round T (T5): the START POSITION row
                // decides — My position (the new default), Last position (the saved view) and Ljubljana keep
                // their place. Only the old FALLBACK to Ljubljana (no saved view / no My position) now opens on
                // the first ON pack with known bounds, at its min zoom clamped 9..17. The rule is
                // core/map_settings.h::startCentreForMaps (host-tested); this only performs it and clamps.
                mapStartView(&map_z2, map_w, &map_wx, &map_wy);
            }
            mv.wx = map_wx;
            mv.wy = map_wy;
        }
        // S515/EST-466: both stores' positioned nodes (one table) and the menu's highlighted node. Drawn even when
        // the tiles are still decoding: a marker is where a node IS, not something that waits for a PNG.
        mv.store         = &om::mc::contacts();
        mv.highlight_pub = map_highlight ? map_highlight_pub : nullptr;
        mv.rx            = &om::mc::rxLog();
        mv.panel_open    = map_panel_open;
        // S525 r4: the manual position (cached; no flash read on a draw) and the 2 s 'p' centre mark.
        om::map::MyPosition myp;
        om::gps::Origin     my_origin = om::gps::Origin::None;
        (void)om::gpslink::effective(&myp, &my_origin);
        mv.my_set    = myp.set;
        mv.my_lat_e6 = myp.lat_e6;
        mv.my_lon_e6 = myp.lon_e6;
        mv.my_gps    = my_origin == om::gps::Origin::Gps;
        const uint32_t mynow = (uint32_t)(esp_timer_get_time() / 1000);
        mv.show_my_centre = map_my_centre_until_ms != 0 &&
                            (int32_t)(mynow - map_my_centre_until_ms) < 0;
        mv.traces        = map_traces;
        mv.picking       = map_pick;   // S526 rB: full-width fixed-crosshair pick mode
        mv.follow        = map_follow; // S529 N2: the 'c' chip's ON state
        // S552-Q: the 'p' Position source pop-up's two live value texts.
        mv.pos_source_open  = map_pos_popup;
        mv.pos_source_focus = map_pos_popup_focus;
        mv.pos_choice_gps   = om::gpslink::settings().pos_choice != 0;
        if (map_pos_popup) {
            om::gps::Fix gfix;
            bool        ghave = false;
            om::gpslink::snapshot(&gfix, &ghave);
            om::gps::statusShortText(mv.pos_gps_value, sizeof(mv.pos_gps_value),
                                     (om::gps::Source)om::gpslink::settings().source, om::gpslink::pinsSet(),
                                     ghave, gfix, (uint32_t)(esp_timer_get_time() / 1000));
            om::map::MyPosition picked;
            (void)om::maplink::loadMyPosition(&picked);
            om::ui::posSourcePickedValueText(mv.pos_picked_value, sizeof(mv.pos_picked_value), picked.set,
                                             picked.lat_e6, picked.lon_e6);
        }
        mv.show_names    = om::maplink::namesShown();   // S526 rA: cached in map_link, no flash read on a draw
        mv.screen_on     = !g_screen_power.off;   // S525: a dark panel samples no trace frames
        mv.show_all      = map_show_all;
        mv.panel_sel     = map_panel_sel;
        mv.panel_scroll  = map_panel_scroll;
        // S527 rA: the two tabs and the NODES list. `now_ms` is read once for the age column.
        mv.tab           = map_panel_tab;
        mv.now_ms        = (uint32_t)(esp_timer_get_time() / 1000);
        mv.nodes_order   = g_nodes_order;
        mv.nodes_count   = map_nodes_count;
        mv.nodes_sel     = map_nodes_sel;
        mv.nodes_scroll  = map_nodes_scroll;
        mv.nodes_sel_pub = map_nodes_sel_valid ? map_nodes_sel_pub : nullptr;
        // S524 r8: the two focus places, the selected row's path fingerprint, and the menu / sheet state.
        mv.list_focus    = map_panel_list;
        mv.sel_fp        = map_panel_fp;
        mv.menu_open     = map_menu_open;
        mv.menu_focus    = map_menu_focus;
        mv.menu_count    = map_menu_open ? map_menu_count : 0;
        mv.menu_rows     = map_menu_rows;
        snprintf(mv.menu_title, sizeof(mv.menu_title), "%s", map_menu_title);
        snprintf(mv.menu_sub, sizeof(mv.menu_sub), "%s", map_menu_sub);
        // S556: the ONE Ping sheet fills from the shared engine AS ANSWERS ARRIVE. The full result can be longer
        // than the 8 rows kRxSheetMaxRows holds, so map_sheet_scroll picks the visible window (Up/Down).
        mv.ping_fp       = 0;
        mv.sheet_scrollable = false;
        if (map_sheet == 3) {
            static om::rptr::PingResult pr;   // static: never 3 KB on the main task's 16 KB stack
            om::rptrlink::pingSnapshot(&pr);
            const int total = om::rptr::pingSheetLineCount(pr);
            const int max_scroll = total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
            if (map_sheet_scroll < 0) map_sheet_scroll = 0;
            if (map_sheet_scroll > max_scroll) map_sheet_scroll = max_scroll;
            const int visible = total - map_sheet_scroll > om::ui::kRxSheetMaxRows
                                    ? om::ui::kRxSheetMaxRows
                                    : (total - map_sheet_scroll > 0 ? total - map_sheet_scroll : 0);
            for (int i = 0; i < visible; ++i) {
                if (!om::rptr::pingSheetLineAt(pr, map_sheet_scroll + i, &map_sheet_lines[i])) {
                    map_sheet_lines[i] = om::ui::RxSheetLine();
                }
            }
            map_sheet_count = visible;
            mv.sheet_scrollable = max_scroll > 0;
            // S556 F5: the Password entry drawn over the Ping sheet while the field is open.
            mv.sheet_pw_edit     = g_ping_pw_edit;
            mv.sheet_pw_text     = g_ping_pw;
            mv.sheet_pw_len      = g_ping_pw_len;
            mv.sheet_pw_cursor   = g_ping_pw_cursor;
            mv.sheet_pw_remember = om::rptrlink::rememberEnabled();
            snprintf(map_sheet_title, sizeof(map_sheet_title), "%s", pr.name[0] != '\0' ? pr.name : "Ping");
            snprintf(map_sheet_sub, sizeof(map_sheet_sub), "%s", "ping");
        }
        mv.sheet         = map_sheet;
        mv.sheet_count   = map_sheet == 0 ? 0 : map_sheet_count;
        mv.sheet_lines   = map_sheet_lines;
        snprintf(mv.sheet_title, sizeof(mv.sheet_title), "%s", map_sheet_title);
        snprintf(mv.sheet_sub, sizeof(mv.sheet_sub), "%s", map_sheet_sub);
        om::ui::drawMap(g_screen, mv);
    };

    // S514/EST-447: the Map page's "last position". The RULE (core/map_settings.h) is: only when the view moved,
    // while on the page at most once a minute, and ALWAYS on leaving. `leaving` is why this is not called from a
    // key handler (a pan marks the view changed; the loop decides when that may reach flash).
    auto saveMapLastView = [&](bool leaving) {
        if (!om::maplink::ready() || !g_sd_mounted) return;   // nothing on screen to remember
        if (map_wx < 0 || map_wy < 0) return;
        // S556 D-B9: ALWAYS remember where the Map was left, whatever Start position is selected now, so
        // choosing "Last position" later opens where the map was left instead of having saved nothing.
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (!om::map::lastPositionWriteDue(leaving, map_view_changed, now_ms, map_last_write_ms)) return;
        // S531: a HALF step is saved as the WHOLE level below it (14.5 -> 14), with the top-left converted to that
        // level's world pixels through the same centre-preserving zoom. An older build therefore never reads a
        // zoom byte it cannot handle; it sees the same place at z14 (slightly further out).
        const int     saved_z2 = 2 * om::map::zoomWholeFloor(map_z2);
        const int     save_w   = om::ui::mapDrawW(map_panel_open);
        int64_t       saved_wx = map_wx, saved_wy = map_wy;
        if (om::map::zoom2Half(map_z2)) om::map::zoomToZoom(map_z2, saved_z2, &saved_wx, &saved_wy, save_w,
                                                             om::ui::kMapAreaH);
        om::map::SavedView saved;
        saved.valid = true;
        saved.wx    = (int32_t)saved_wx;
        saved.wy    = (int32_t)saved_wy;
        saved.z     = (uint8_t)om::map::zoomWholeFloor(saved_z2);
        saved.w     = (uint16_t)save_w;   // S525: the width this top-left belongs to
        if (om::maplink::saveLastView(saved)) {
            map_last_write_ms = now_ms;
            map_view_changed  = false;
        }
    };

    // S525 r4: the centre of the CURRENT view, or (never opened this boot) the view the Map would open at —
    // S529 N1: the SAME start rule the first draw uses (mapStartView: My position / Last position / Ljubljana),
    // so the crosshair and the map can never open in different places.
    // The inverse is map_pack's own slippy maths (core/my_position.h), never a second formula.
    auto mapCentreLatLon = [&](int32_t* out_lat, int32_t* out_lon) -> bool {
        if (out_lat == nullptr || out_lon == nullptr) return false;
        int64_t wx = map_wx, wy = map_wy;
        int     z2 = map_z2;
        int     w  = om::ui::mapDrawW(map_panel_open);
        if (wx < 0 || wy < 0) {
            z2 = 2 * (int)om::maplink::mapStartZoom();
            w  = om::ui::kMapAreaW;
            mapStartView(&z2, w, &wx, &wy);
        }
        om::map::MyPosition mp;
        if (!om::map::myPositionCentreZoom(z2, wx, wy, w, om::ui::kMapAreaH, &mp)) return false;
        *out_lat = mp.lat_e6;
        *out_lon = mp.lon_e6;
        return true;
    };

    auto drawPlaceholder = [&](tm::Page p) {
        static const struct {
            tm::Page    page;
            const char* title;
            const char* line;
        } kLater[] = {
            {tm::Page::Map, "Map", "Offline tiles from the SD pack: step 6."},
            {tm::Page::Rptr, "RPTR", "Repeater admin, the L2's pages and console: step 6."},
            {tm::Page::Settings, "Settings", "Radio, node name, time sources: step 6."},
        };
        const char* title = "Later";
        const char* line  = "This page is not built yet.";
        for (const auto& l : kLater) {
            if (l.page == p) {
                title = l.title;
                line  = l.line;
            }
        }
        g_screen.clear((uint16_t)kBg);
        om::ui::drawStatusBar(g_screen, clockText(), view.battery_pct, view.charging);
        om::ui::drawPageHead(g_screen, title, "not built yet");
        om::ui::drawText(g_screen, Face::Body, kTmPad, kTmStatusH + kTmHeadH + 40, line, om::ui::kDim);
        static const om::ui::HintItem hints[] = {{"esc", "back"}};
        om::ui::drawHintBar(g_screen, p, hints, 1);
    };

    // ---- the loop: input + a slow status refresh
    TickType_t lastPoll = xTaskGetTickCount();
    // S499's dev guard ("90 s with no input => leave, so a build that cannot see keys cannot own the
    // device") is GONE as of S500. It did its job: the key path is proven on glass (codes 21-25, Esc as a
    // keyboard event). It was actively harmful after that — it ended the app after 90 quiet seconds, which
    // is exactly what a radio test or an unattended listen looks like. Leave by Esc, which works.
    bool dirty = true;
    // S552-L: a status-bar-only change (the 1 Hz clock, the icons, the GPS cell, the battery/charging). Kept
    // apart from `dirty` so the loop can redraw just the bar and push the 26 px strip after a full frame.
    bool status_dirty = false;
    uint32_t next_mem_log_s = 10u;   // S551-F: first mem line 10 s after boot, then every 60 s

    // S552-L: the auto-off timer starts when the loop is about to run, not during the boot work above.
    g_screen_idle.begin(g_screen_idle_prefs.choiceIndex(), (uint32_t)(esp_timer_get_time() / 1000));

    // S552-L: everything that pauses the auto-off timer: an open composer or text field, a sheet, confirm,
    // picker or list sub-page, a map pick in progress, and the incoming-message plate. An incoming message
    // that arrives while the screen is already dark never reaches step() (it takes screenOn = false).
    auto idleBlockersNow = [&]() {
        om::IdleBlockers b;
        const tm::Page pg = core.router().current();
        b.keyboard = (pg == tm::Page::Chat && chat_open) ||
                     (pg == tm::Page::Nodes && nodes_bar) ||
                     (pg == tm::Page::Rptr && g_rptr_mode == 1) ||
                     g_ping_pw_edit ||   // S556 F5: Ping sheet Password field
                     g_rptr_set_edit || g_rptr_region_name_edit || g_radio_freq_edit ||
                     g_region_edit_open ||   // S552 merge (Claude): H's "New region..." field on the Chat list
                     (pg == tm::Page::Settings && settings_frame.subPage() && g_chat_field != ChatField::None);
        b.popup = settings_frame.confirmOpen() || leave_confirm_open || g_emoji_picker.open ||
                  g_radio_pick_kind != RadioPickKind::None ||
                  (pg == tm::Page::Settings && settings_frame.subPage()) ||
                  (pg == tm::Page::Nodes && (node_menu_open || node_trace_shown || node_ping_open)) ||
                  (pg == tm::Page::Rptr && g_rptr_ping_open) ||   // S556 F7-5: RPTR Ping sheet blocks auto-off
                  (pg == tm::Page::Chat && (chat_menu_open || chat_info_open)) ||
                  (pg == tm::Page::Map && (map_menu_open || map_sheet != 0 || map_pos_popup)) ||
                  g_rptr_region_pick || g_rptr_region_menu || g_rptr_region_parent_pick ||
                  g_region_pick_open;   // S552 merge (Claude): H's region picker sheet on the Chat list
        b.mapGesture = (pg == tm::Page::Map && map_pick);
        om::ui::MsgPopupView pv;
        b.toast = om::ui::msgPopupView(&pv);
        return b;
    };

    // S552-L: ONE dark state for the power button and the auto-off timer. screenLightsOff() zeros BOTH
    // backlights (the display and the keyboard, remembering g_kbd_bright for the wake restore); the LED task
    // and any pending message pop-up are told at the edge, exactly as the power-button tap did. The key lock
    // is g_screen_power.off, so the same power-button wake is the only way back.
    auto applyScreenSleep = [&](const char* suffix) {
        screenLightsOff();
        om::led::setScreenOff(true);
        (void)om::ui::msgPopupPoll((uint32_t)(esp_timer_get_time() / 1000), true, false,
                                   om::ui::PopupChat::None, 0, nullptr);
        ESP_LOGI(TAG, "[screen] off%s", suffix);
    };

    // S526 rB: the TWO DOORS into PICK MODE. (a) Settings > MAP > My position -> here with
    // `from_settings=true`: the view starts at My position when one is set, else at the Map's normal start
    // view; Enter/Esc returns to the Settings page on the same row. (b) Map's 'p' -> `from_settings=false`:
    // the CURRENT view is kept and Enter/Esc stays on the Map. The HEARD panel is closed with the existing
    // width re-anchor, so the crosshair has the full 800 px.
    auto enterMapPick = [&](bool from_settings) {
        if (map_panel_open) {
            om::map::reanchorViewForZoomWidth(map_z2, &map_wx, om::ui::mapDrawW(true), om::ui::mapDrawW(false));
            om::map::clampWorldPixelZoom(map_z2, &map_wx, &map_wy, om::ui::mapDrawW(false), om::ui::kMapAreaH);
            map_panel_open = false;
            map_panel_list = false;
            map_panel_fp   = 0;
        }
        map_menu_open = false;
        map_sheet     = 0;
        map_sheet_scroll = 0;
        map_pos_popup = false;
        map_pick      = true;
        map_pick_return_settings = from_settings;
        map_pick_door = om::ui::pickDoorFrom(from_settings);   // S552-Q: which door started this pick
        map_highlight = false;
        if (from_settings) {
            // Settings › MAP › Start zoom is a WHOLE level, so z2 is even here.
            map_z2 = 2 * (int)om::maplink::mapStartZoom();
            om::map::MyPosition mp;
            (void)om::gpslink::effective(&mp, nullptr);
            if (mp.set) {
                mapPlaceAt((double)mp.lat_e6 / 1000000.0, (double)mp.lon_e6 / 1000000.0, map_z2,
                           om::ui::kMapAreaW, om::ui::kMapAreaH, &map_wx, &map_wy);
            } else {
                map_wx = -1;   // the Map's normal start view (Last position or Ljubljana), placed on first draw
                map_wy = -1;
            }
        } else if (map_wx < 0 || map_wy < 0) {
            map_z2 = 2 * (int)om::maplink::mapStartZoom();
        }
        core.goPage(tm::Page::Map);
        ESP_LOGI(TAG, "map: pick mode (%s)", from_settings ? "Settings > My position" : "'p'");
        dirty = true;
    };
    // Enter saves (the caller does it first); Esc cancels. Both leave pick mode and, for door (a), go back to
    // Settings without touching the frame's focus, so the same row is under the ring.
    auto endMapPick = [&]() {
        map_pick = false;
        map_pick_door = om::ui::PickDoor::None;   // S552-Q: cleared on save and on cancel
        if (map_pick_return_settings) {
            map_pick_return_settings = false;
            core.goPage(tm::Page::Settings);
        }
        dirty = true;
    };

    // S514/EST-444 (Filip): the module's own-symbol-key hook. Inside an inner level it closes one step:
    // an open channel/DM (mark read, list returns, message scroll resets, composer kept), the Nodes search
    // bar, an RPTR login/status page. S514/EST-454 extends the SAME answer: when there is no inner level
    // (the page is already at its top), the key moves the selection to the first row instead of doing
    // nothing. The arithmetic is core/own_top.h, host-tested; this lambda only copies the state in and out
    // and performs the close side effects.
    // A captureless lambda because Module stores a plain function pointer; the state is `static` above.
    // `page` is why the guard is first: OM Lite owns five pages, and one page's level must not close another's.
    g_om_lite.onTop = +[](tm::Core& core, tm::Page page) -> bool {
        if (page == tm::Page::Nodes) {
            // S556 C-B7: the Ping sheet, the trace sheet and the node menu are inner levels, closed one
            // press each WITHOUT moving the row box (so the loop's ack cannot clear another node's dot).
            if (node_ping_open) {
                // S556 F5: the Password entry is the inner level over the Ping sheet; one press closes it
                // back to the sheet unchanged, the next closes the sheet as before.
                if (g_ping_pw_edit) {
                    clearPingPasswordEntry();
                    return true;
                }
                om::rptrlink::pingCancel();
                clearPingPasswordEntry();
                node_ping_open   = false;
                node_ping_scroll = 0;
                return true;
            }
            if (node_trace_shown) {
                node_trace_shown = false;
                return true;
            }
            if (node_menu_open) {
                node_menu_open  = false;
                node_menu_index = -1;
                return true;
            }
            tm::ListTop top;
            top.inner = nodes_bar;
            top.row   = nodes_focus;
            const bool closed = tm::ownTopList(top);
            nodes_bar   = top.inner;
            nodes_focus = top.row;   // first node at the top; unchanged when the bar was the one closed
            // S515/EST-461: the own key's RETURN TO THE TOP is a key press landing on row 0, so it acks that
            // row like Up/Down do. Closing the search bar is not a move and acks nothing.
            if (!closed) nodes_key_moved = true;
            return closed;           // the typed query is deliberately untouched
        }
        if (page == tm::Page::Chat) {
            // S552-H: one level per press. The region picker or its New region field is an inner level
            // over the list, so the Chat key closes that first and leaves the card focus where it was.
            if (!chat_open && (g_region_pick_open || g_region_edit_open)) {
                g_region_pick_open    = false;
                g_region_pick_channel = -1;
                g_region_pick_focus   = 0;
                g_region_pick_scroll  = 0;
                g_region_edit_open    = false;
                g_region_edit_channel = -1;
                return true;
            }
            // S531 (Filip): one level per press. Scrolling the messages (the selection box, its menu or Info)
            // -> the FIRST press goes back to the text line only (= chatCloseSelection(), inlined: this hook
            // cannot capture); the next press closes the chat with it still selected; the next goes to the top.
            if (chat_open && (chat_sel || chat_menu_open || chat_info_open)) {
                chat_sel        = false;
                chat_sel_seq    = 0;
                chat_sel_index  = -1;
                chat_scroll     = 0;   // the view returns to the newest message, as Esc out of the box does
                chat_menu_open  = false;
                chat_menu_focus = 0;
                chat_info_open  = false;
                return true;           // handled: stay in the chat, nothing else moves
            }
            tm::CardListTop top;
            top.inner = chat_open;
            top.col   = chat_col;
            top.row   = chat_focus;
            for (int i = 0; i < om::mc::kCardCols; ++i) top.scroll[i] = chat_card_scroll[i];
            const bool closed = tm::ownTopCardList(top);
            chat_open  = top.inner;
            chat_col   = top.col;
            chat_focus = top.row;
            for (int i = 0; i < om::mc::kCardCols; ++i) chat_card_scroll[i] = top.scroll[i];
            if (closed) {
                if (chat_dm_open) {
                    om::mc::noteDmRead(chat_dm_pub);
                    chat_dm_open = false;
                } else {
                    om::mc::noteChannelRead((uint8_t)chat_focus);
                }
                om::mc::flushSeenPoints(true);   // S530 P8: the own key closes the chat = leave
                chat_scroll     = 0;
                // S515/EST-469: the own key closing the chat also drops the box and any sheet on it.
                chat_sel        = false;
                chat_sel_seq    = 0;
                chat_sel_index  = -1;
                chat_menu_open  = false;
                chat_menu_focus = 0;
                chat_info_open  = false;
                // S516/EST-481: and the mention mode with its picker, so an abandoned "@[…" cannot come back
                // when the chat is opened again. The draft itself is kept, as it always was.
                chat_mention       = false;
                chat_mention_pick  = false;
                chat_mention_focus = 0;
                chat_mention_count = 0;
                g_emoji_picker.close();   // S529 M3: never outlive the open chat that owns the composer
                g_emoji_target = om::emoji::Field::None;
            }
            return closed;
        }
        if (page == tm::Page::Rptr) {
            // S556 F5: the Ping sheet (and its Password entry above it) is an inner level, closed one press
            // each, exactly like the Nodes page's Ping sheet.
            if (g_rptr_ping_open) {
                if (g_ping_pw_edit) {
                    clearPingPasswordEntry();
                    return true;
                }
                om::rptrlink::pingCancel();
                clearPingPasswordEntry();
                g_rptr_ping_open   = false;
                g_rptr_ping_scroll = 0;
                return true;
            }
            // S514/EST-454: RPTR has a list too, so it gets the same rule: first row at the top; inside
            // login/status one press returns to the list and does not also jump.
            tm::ListTop top;
            top.inner = g_rptr_mode != 0;
            top.row   = g_rptr_focus;
            const bool closed = tm::ownTopList(top);
            g_rptr_focus = top.row;
            if (!closed) {
                // S529 (Filip: "pressing the RPTR mngmnt key should also do the same"): the SAME reset as a page
                // entry (M1). Without dropping the key-follow, the list snapped back to the focused repeater,
                // and the page-local scroll stayed where it was.
                g_rptr_focus_key_valid = false;
                om::ui::rptrListResetScroll();
            }
            if (closed) {
                g_rptr_mode  = 0;
                g_rptr_pw[0] = '\0';
                g_rptr_pw_len = 0;
                g_rptr_pw_cursor = 0;
                om::rptrlink::logout();
            }
            return closed;
        }
        if (page == tm::Page::Settings) {
            // S516/EST-478: the diamond is Settings' own key. From a sub-page (a list, the sound picker,
            // a chat field) it goes back to the Settings ROOT. S555 (Filip): at the ROOT it goes to the
            // top of the CURRENT tab (first row, scroll 0), the same rootTop() the shell's Settings
            // branch runs through settingsKey. The shell handles the key itself; this is the same
            // decision for the core's route.
            if (g_settings_frame == nullptr) return false;
            if (g_settings_frame->subPage()) {
                g_settings_frame->closeSubPage();
                g_keys_help_sub    = false;
                g_keys_help_from_shortcut = false;
                g_sound_sub        = false;
                g_sound_preview_id = kNoSoundPreview;
                g_sound_preview_row = -1;
                g_nodes_list       = false;
                g_chat_sub         = ChatSub::None;
                g_chat_field       = ChatField::None;
                g_chat_channel     = -1;
                g_radio_sub        = RadioSub::None;        // S556 C-B3
                g_radio_freq_edit  = false;
                g_radio_pick_kind  = RadioPickKind::None;
                return true;
            }
            int count = 0;
            const tm::SettingsSection* secs = shellSettingsSections(core, g_settings_frame->tab, &count);
            (void)g_settings_frame->rootTop(secs, count);
            return false;   // already at the root: the same page, not a closed level
        }
        return false;   // Map has no list; the Launcher has no module
    };

    // S513/EST-435: an advert press either queues one or says why not, and the sentence comes from the rule itself
    // (core/advert_rule.cpp), so the wording the host test pins is the wording on the glass. A refusal is a 3 s
    // notice in the shared chrome; a fresh advert clears the last refusal, which would now be stale.
    // S526 rC (Filip): 'a' no longer sends at once. It raises the shared confirm sheet with three buttons,
    // Cancel / Local / Flood, OPENING ON LOCAL. The 5 s gate is checked BEFORE the sheet opens (a blocked
    // press shows today's wait notice and no sheet); Enter then checks it again through queueAdvert().
    auto sendAdvertKind = [&](om::mc::AdvertKind kind) {
        const om::mc::AdvertDecision d = om::mc::queueAdvert(kind);
        char                        text[48];
        if (om::mc::advertRefusalText(d, text, sizeof(text))) {
            om::ui::noticeSet(text, 3000);
        } else {
            om::ui::noticeClear();   // the real "sent"/"NOT sent" arrives from doAdvert()
        }
        dirty = true;
    };
    auto pressAdvert = [&]() {
        const om::mc::AdvertDecision d = om::mc::advertPeek();
        char                        text[48];
        if (om::mc::advertRefusalText(d, text, sizeof(text))) {
            om::ui::noticeSet(text, 3000);
            dirty = true;
            return;
        }
        om::map::MyPosition pos;
        const bool with_pos =
            om::mc::advertSharePosition() && om::gpslink::effective(&pos, nullptr) && pos.set;
        g_confirm_target  = ConfirmTarget::Advert;
        snprintf(g_confirm_title, sizeof(g_confirm_title), "Send advert");
        snprintf(g_confirm_text, sizeof(g_confirm_text),
                 "Local: neighbours only (zero hops). Flood: the whole mesh.%s",
                 with_pos ? " With my position." : "");
        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Flood");
        snprintf(g_confirm_alt, sizeof(g_confirm_alt), "Local");
        g_confirm_danger = false;
        settings_frame.beginConfirm(0);   // any row id; only confirmOpen() matters off the Settings page
        settings_frame.confirm_has_alt = true;
        settings_frame.confirm_pick    = (uint8_t)om::ui::kConfirmPickAlt;   // OPEN ON LOCAL
        settings_frame.confirm_cancel  = false;
        dirty = true;
    };

    // S556 C-B3: one place to drop EVERY Settings sub-page / picker flag. Only one of them may be live, and
    // none may outlive the page or sub-page that raised it (the old openSettings reset only a few, so a stale
    // sound/radio/frequency/picker flag won over Keys & shortcuts and blocked '?' and auto-off on other pages).
    auto clearSettingsSubState = [&]() {
        g_nodes_list = false;
        g_nodes_sub_focus = -1;
        g_nodes_sub_scroll = 0;
        g_chat_sub = ChatSub::None;
        g_chat_field = ChatField::None;
        g_chat_channel = -1;
        g_keys_help_sub = false;
        g_keys_help_from_shortcut = false;
        g_keys_help_focus = -1;
        g_keys_help_scroll = 0;
        g_sound_sub = false;
        g_sound_preview_id = kNoSoundPreview;
        g_sound_preview_row = -1;
        g_radio_sub = RadioSub::None;
        g_radio_freq_edit = false;
        g_radio_pick_kind = RadioPickKind::None;
        g_radio_pick_focus = 0;
        g_radio_pick_scroll = 0;
        settings_draft[0] = '\0';
        settings_draft_len = 0;
        settings_draft_cursor = 0;
    };

    // EST-445/EST-448: the one way into Settings, reached by the DIAMOND from any page (S516/EST-478; the
    // old comma is gone). The tab and SECTION come from the registry
    // (core/settings.h::settingsTargetForPage): an OM Lite page lands on the OM Lite tab at that page's
    // section (Nodes->NODES, Chat->CHAT, Map->MAP, RPTR->RPTR) and the menu land on
    // General. `from` is remembered because Esc at the root returns THERE, not always to the Launcher.
    auto openSettings = [&](tm::Page from) {
        settings_return_page = from;
        refreshSettingsTabs();
        const tm::SettingsTarget target = tm::settingsTargetForPage(core.registry(), from);
        settings_frame.reset(target.tab, settings_tab_count);
        settings_frame.setBodyHeight(om::ui::kSetBodyH);
        // A previous visit may have ended on a list sub-page or an open picker; the frame's depth is reset
        // above, and every Settings sub-page flag must not outlive it (S556 C-B3).
        clearSettingsSubState();
        if (!cards[0].running) {
            const tm::StartResult r = core.start("om-lite");
            ESP_LOGI(TAG, "settings: start om-lite: code=%d busy=%s", (int)r.code, tm::resource_name(r.busy));
            if ((bool)r) {
                cards[0].running = true;
                om_started_us    = esp_timer_get_time();
                refreshOmNumbers();
            }
        }
        if (cards[0].running) {
            // Land on the requested section (or the tab's first row) before the first frame is drawn.
            int ns = 0;
            const tm::SettingsSection* secs = settingsSectionsForTab(settings_frame.tab, &ns);
            if (target.section >= 0)
                settings_frame.focusSection(secs, ns, target.section);
            else
                settings_frame.focusFirst(secs, ns);
            core.goPage(tm::Page::Settings);
            ESP_LOGI(TAG, "settings: opened on %s%s (from %s)",
                     tm::settingsTabLabel(settings_tabs, settings_tab_count, settings_frame.tab),
                     target.section >= 0 ? " at its page's section" : "", tm::page_name(from));
        } else {
            om::ui::noticeSet("OM Lite is not running", 3000);
        }
        dirty = true;
    };
    // S552 K8: open the Keys & shortcuts manual (a Settings › General › DEVICE sub-page). `shortcut` is the
    // '?' path: Esc closes the manual back to the page it was opened from instead of the Settings root.
    auto openKeysHelp = [&](tm::Page from, bool shortcut) {
        openSettings(from);
        if (core.router().current() != tm::Page::Settings) return;
        settings_frame.openSubPage();
        g_keys_help_sub           = true;
        g_keys_help_from_shortcut = shortcut;
        g_keys_help_return        = from;
        int sn = 0;
        const tm::SettingsSection* ss = keysHelpSections(&sn);
        // S556 C-I1: '?' lands on the current page's group; the Settings row still opens at PAGE KEYS.
        const int group = shortcut ? tm::keyshelp::keysHelpGroupForPage(from) : 0;
        g_keys_help_focus  = tm::settingsFirstFocusableInSection(ss, sn, group);
        if (g_keys_help_focus < 0) g_keys_help_focus = tm::settingsFirstFocusable(ss, sn);
        g_keys_help_scroll = tm::settingsScrollToSection(ss, sn, group, om::ui::kSetSubBodyH);
        dirty              = true;
    };
    // S530 P4: key handlers resolve the focused row with rptrFocusRow() (by the full 6-byte row key)
    // against the shared list; the draw's sorted copy only decides WHICH key is focused.
    auto drawRptrPage = [&]() {
        om::ui::RptrView rv;
        rv.clock       = clockText();
        rv.battery_pct = view.battery_pct;
        rv.charging    = view.charging;
        rv.mode        = (om::ui::RptrMode)g_rptr_mode;
        // ONE copy under the link lock: the radio task writes these fields as answers arrive.
        static om::rptr::FoundList found_copy;
        static om::rptr::LoginMachine login_copy;
        static om::rptr::Status status_copy;
        static char target_copy[48];
        bool pending = false;
        uint32_t serial = 0;
        const uint32_t now_epoch = om::time_source::epochNow();
        const uint32_t now_ms    = (uint32_t)(esp_timer_get_time() / 1000);
        om::rptrlink::lock();
        found_copy = om::rptrlink::found();
        login_copy = om::rptrlink::login();
        status_copy = om::rptrlink::status();
        pending = om::rptrlink::statusPending();
        serial = om::rptrlink::statusSerial();
        snprintf(target_copy, sizeof(target_copy), "%s", om::rptrlink::target());
        // S530 P4: the shared list is already kept in the ONE display order (newest heard first) by
        // addAnswer()/upsertContact(). Re-sort the copy only when that order changed or the wall clock just
        // became plausible — not on every frame. The copied rows are in that same order either way.
        static uint32_t sort_serial     = 0;
        static bool     sort_clock_real = false;
        const bool      clock_real      = now_epoch >= 1704067200u;   // 2024-01-01, heardAgeSeconds' floor
        if (found_copy.serial != sort_serial || clock_real != sort_clock_real) {
            found_copy.setClock(now_epoch);
            found_copy.sortNow(now_ms);
            sort_serial     = found_copy.serial;
            sort_clock_real = clock_real;
        }
        // Resolve the cursor against THIS copy (the same order the page will draw): find the focused row by
        // its prefix, or take the clamped index when the row is gone. Never a stale index over a re-sorted list.
        if (found_copy.count <= 0) {
            g_rptr_focus = 0;
            g_rptr_focus_key_valid = false;
        } else {
            const int at = g_rptr_focus_key_valid ? found_copy.indexOf(g_rptr_focus_key) : -1;
            if (at < 0) {
                if (g_rptr_focus < 0) g_rptr_focus = 0;
                if (g_rptr_focus >= found_copy.count) g_rptr_focus = found_copy.count - 1;
                memcpy(g_rptr_focus_key, found_copy.rows[g_rptr_focus].prefix, sizeof(g_rptr_focus_key));
                g_rptr_focus_key_valid = true;
            } else {
                g_rptr_focus = at;
            }
        }
        rv.found_total = found_copy.totalRepeaters(om::rptrlink::repeaterContactTotal());
        om::rptrlink::unlock();
        (void)serial;
        rv.scanning     = found_copy.listening;
        rv.found        = &found_copy;
        rv.focus        = g_rptr_focus;
        rv.now_epoch    = now_epoch;
        rv.now_ms       = now_ms;
        rv.target       = target_copy;
        rv.login_state  = login_copy.state;
        rv.password_text   = g_rptr_pw;   // S529 I1: the typed text, in clear; nothing here logs it
        rv.password_len    = g_rptr_pw_len;
        rv.password_cursor = g_rptr_pw_cursor;
        rv.remember     = om::rptrlink::rememberEnabled();
        rv.status       = &status_copy;
        rv.status_pending = pending;
        rv.status_age_s = status_copy.valid && g_rptr_status_ms != 0
                              ? (uint32_t)((esp_timer_get_time() / 1000 - g_rptr_status_ms) / 1000)
                              : 0;
        // EST-470: the SETTINGS section, from one copy taken under the link's lock.
        static om::rptr::Settings set_copy;
        static char set_answer_copy[96];
        om::rptrlink::lock();
        set_copy = om::rptrlink::settings();
        snprintf(set_answer_copy, sizeof(set_answer_copy), "%s", om::rptrlink::lastAnswer());
        rv.set_pending   = om::rptrlink::cliBusy();
        rv.set_answer_bad = om::rptrlink::lastAnswerBad();
        rv.set_reading_all = om::rptrlink::settingsReadingAll();
        // S529 round K: the ONE row a read is filling right now says "reading…" instead of "r reads" or "…".
        rv.set_reading_row = om::rptrlink::settingsRowReadState() ==
                                     om::rptrlink::SettingsRowReadState::Waiting
                                 ? om::rptrlink::settingsRowReadRow()
                                 : -1;
        om::rptrlink::unlock();
        rv.set           = &set_copy;
        rv.set_focus     = g_rptr_set_focus;
        rv.set_answer    = set_answer_copy;
        rv.set_edit      = g_rptr_set_edit;
        rv.set_edit_label = g_rptr_set_focus >= 0 ? om::rptr::setRowLabel(g_rptr_set_focus) : "";
        rv.set_edit_text = g_rptr_set_text;
        rv.set_edit_len  = g_rptr_set_text_len;
        rv.set_edit_cursor = g_rptr_set_cursor;
        // S529 M4: the picker and the hint bar chip for the row being edited (Name/Owner yes; Position,
        // numeric rows and the Admin password no).
        rv.picker = &g_emoji_picker;
        rv.set_edit_emoji = om::emoji::fieldTakesEmoji(emojiFieldForRptrRow(g_rptr_set_focus));
        rv.set_tx_draft  = g_rptr_set_tx;
        rv.region_pick   = g_rptr_region_pick;               // S528 v113
        rv.region_pick_focus = g_rptr_region_pick_focus;
        // S528 v116
        rv.region_menu = g_rptr_region_menu;
        rv.region_menu_focus = g_rptr_region_menu_focus;
        rv.region_menu_name = g_rptr_region_sel;
        rv.region_parent_pick = g_rptr_region_parent_pick;
        rv.region_parent_pick_focus = g_rptr_region_parent_focus;
        rv.region_parent_move = g_rptr_region_parent_move;
        rv.region_parent_exclude = g_rptr_region_exclude;
        rv.region_name_edit = g_rptr_region_name_edit;
        rv.region_name_text = g_rptr_region_name;
        rv.region_name_cursor = g_rptr_region_name_cursor;
        // S556 B-I2: the shared Ping sheet from the scan list. One snapshot under the link lock; the
        // page draws the visible window and scrolls with Up/Down (same rows as Nodes/Map).
        if (g_rptr_ping_open) {
            om::rptrlink::pingSnapshot(&g_rptr_ping_view);
            const int total = om::rptr::pingSheetLineCount(g_rptr_ping_view);
            const int max_scroll = total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
            if (g_rptr_ping_scroll < 0) g_rptr_ping_scroll = 0;
            if (g_rptr_ping_scroll > max_scroll) g_rptr_ping_scroll = max_scroll;
            rv.ping            = &g_rptr_ping_view;
            rv.ping_scroll     = g_rptr_ping_scroll;
            rv.ping_total      = total;
            rv.ping_scrollable = max_scroll > 0;
            // S556 F5: the Password entry drawn over the Ping sheet while the field is open.
            rv.ping_pw_edit     = g_ping_pw_edit;
            rv.ping_pw_text     = g_ping_pw;
            rv.ping_pw_len      = g_ping_pw_len;
            rv.ping_pw_cursor   = g_ping_pw_cursor;
            rv.ping_pw_remember = om::rptrlink::rememberEnabled();
        }
        if (g_rptr_mode == 1) {
            if (g_rptr_note[0] != '\0')
                rv.note = g_rptr_note;
            else if (login_copy.state == om::rptr::LoginState::Sending)
                rv.note = "waiting for the answer…";
            else if (login_copy.state == om::rptr::LoginState::NoAnswer)
                rv.note = "no answer (wrong password, or out of range)";
            else if (login_copy.state == om::rptr::LoginState::Refused)
                rv.note = "refused by the repeater";
        }
        om::ui::drawRptr(g_screen, rv);
        // EST-470: every change goes through the shared confirm sheet, drawn over the status view (the same
        // frame the Settings sub-page and the Nodes page use). The row behind keeps the OLD value: the sheet is
        // what will put a line on the air, and only an answer from the repeater changes a value.
        if (settings_frame.confirmOpen() &&
            (g_confirm_target == ConfirmTarget::RptrSetting ||
             g_confirm_target == ConfirmTarget::RptrSavedLogin)) {
            om::ui::SettingsView sv;
            sv.confirm        = true;
            sv.confirm_title  = g_confirm_title;
            sv.confirm_text   = g_confirm_text;
            sv.confirm_apply  = g_confirm_apply;
            sv.confirm_danger = g_confirm_danger;
            sv.confirm_cancel = settings_frame.confirm_cancel;
            sv.confirm_cancel_label = g_confirm_target == ConfirmTarget::RptrSavedLogin ? "Close" : nullptr;
            om::ui::drawConfirmSheet(g_screen, sv);
        }
    };

    // ---- EST-470: the SETTINGS section's two helpers ------------------------------------------------
    // The row's value as the repeater answered it ("" when it has not been read yet).
    auto rptrRowValue = [](int row, char* out, size_t cap) -> bool {
        if (out == nullptr || cap == 0) return false;
        out[0] = '\0';
        om::rptrlink::lock();
        const bool ok = om::rptr::settingsRowValue(om::rptrlink::settings(), row, out, cap);
        om::rptrlink::unlock();
        return ok;
    };
    // Raise the shared sheet for ONE change. The question NAMES the line(s) and the value the row shows now
    // (EST-470 item 3); it is the only way a line reaches the air, and Cancel changes nothing. `send_line` and
    // `send_line2` are what goes out: a Position change is `set lat` then `set lon`, two commands for one row.
    auto rptrConfirm = [&](int row, const char* question_line, const char* send_line, const char* send_line2,
                           bool danger) {
        const char* question = question_line != nullptr ? question_line : "";
        const char* first    = send_line != nullptr ? send_line : question;
        snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", first);
        snprintf(g_rptr_set_line2, sizeof(g_rptr_set_line2), "%s", send_line2 != nullptr ? send_line2 : "");
        char cur[64] = "";
        rptrRowValue(row, cur, sizeof(cur));
        char text[192] = "";
        char target_copy[48] = "";
        om::rptrlink::lock();
        snprintf(target_copy, sizeof(target_copy), "%s", om::rptrlink::target());
        om::rptrlink::unlock();
        if (row == (int)om::rptr::SetRow::Reboot) {
            om::rptr::confirmRebootText(text, sizeof(text), target_copy);
            snprintf(g_confirm_title, sizeof(g_confirm_title), "Reboot the repeater");
            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Reboot");
            danger = true;
        } else {
            om::rptr::confirmWriteText(text, sizeof(text), question, cur);
            snprintf(g_confirm_title, sizeof(g_confirm_title), "Send this line?");
            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Send");
        }
        snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
        g_confirm_danger = danger;
        g_confirm_target = ConfirmTarget::RptrSetting;
        settings_frame.beginConfirm(row);
        dirty = true;
    };

    // ---- S529 round K: the ONE Enter body for a settings row ---------------------------------------
    // Both the finger and the automatic replay after a one-row read call THIS lambda, so there is one action,
    // one set of words and one confirm. The pure rule in core/rptr_model.cpp decides whether this Enter runs
    // now, reads the row first, is refused, or is stale. An unread row with a read line queues only its own
    // line(s); when the value arrives the caller invokes this same lambda again.
    auto rptrEnterRow = [&](int row) {
        if (row < 0) return;
        char has_text[128] = "";
        const bool has_value = rptrRowValue(row, has_text, sizeof(has_text));
        bool read_in_flight = false;
        om::rptrlink::lock();
        read_in_flight = om::rptrlink::settingsReadBusy();
        om::rptrlink::unlock();
        const bool sheet_open = settings_frame.confirmOpen() || g_rptr_set_edit || g_rptr_region_pick ||
                                g_rptr_region_menu || g_rptr_region_parent_pick || g_rptr_region_name_edit;
        const om::rptr::SetRowKind kind = om::rptr::setRowKind(row);
        const om::rptr::SettingsEnterAction act =
            om::rptr::settingsEnterAction(kind, has_value, read_in_flight, g_rptr_set_focus == row, sheet_open);
        if (act == om::rptr::SettingsEnterAction::Drop) return;
        if (act == om::rptr::SettingsEnterAction::Refuse) {
            if (kind == om::rptr::SetRowKind::ReadOnly)
                om::ui::noticeSet("Radio is read-only here", 2500);
            else if (kind == om::rptr::SetRowKind::None)
                om::ui::noticeSet("Not read: this row has no read line", 3000);
            else
                om::ui::noticeSet("Not read: a line is still waiting for its answer", 3500);
            dirty = true;
            return;
        }
        if (act == om::rptr::SettingsEnterAction::StartRead) {
            if (om::rptrlink::settingsReadRow(row)) {
                g_rptr_enter_pending = true;
                g_rptr_enter_row     = row;
            } else {
                om::ui::noticeSet("Not read: a line is still waiting for its answer", 3500);
            }
            dirty = true;
            return;
        }
        // RunNow: the existing action, unchanged.
        if (om::rptr::setRowIsRegionHeading(row)) {
            // S528 v113: Enter on the heading is the REGIONS read (three lines).
            if (!om::rptrlink::regionsReadStart())
                om::ui::noticeSet("Not read: the repeater is not logged in", 3000);
        } else if (om::rptr::setRowIsRegionDefault(row)) {
            // The picker's choices are ONLY the names the repeater answered, plus
            // "<null> (no default)". Nothing is typed and nothing is sent yet.
            om::rptrlink::lock();
            g_rptr_set_copy = om::rptrlink::settings();
            om::rptrlink::unlock();
            const om::rptr::Regions& regs = g_rptr_set_copy.regions;
            if (!regs.haveAllowed || !regs.haveDenied) {
                om::ui::noticeSet("Read the regions first: Enter on REGIONS", 3000);
            } else {
                const int named = om::rptr::regionSelectableCount(regs);
                int focus = named;   // "<null> (no default)" is the last row
                if (regs.defaultKnown && regs.hasDefault) {
                    for (int i = 0; i < named; ++i) {
                        const char* nm = nullptr;
                        if (om::rptr::regionSelectableName(regs, i, &nm) && nm != nullptr &&
                            strcmp(nm, regs.defaultName) == 0) {
                            focus = i;
                            break;
                        }
                    }
                }
                g_rptr_region_pick_focus = focus;
                g_rptr_region_pick       = true;
            }
        } else if (om::rptr::setRowIsRegionSave(row)) {
            // The ONE line that persists allowf/denyf (`region save`).
            snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", om::rptr::kCliRegionSave);
            g_rptr_set_line2[0] = '\0';
            snprintf(g_confirm_title, sizeof(g_confirm_title), "Save regions");
            snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", om::rptr::kRegionSaveQuestion);
            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Save");
            g_confirm_danger = false;
            g_confirm_target = ConfirmTarget::RptrSetting;
            settings_frame.beginConfirm(row);   // opens on Cancel
        } else if (om::rptr::setRowIsRegionHome(row)) {
            // Read-only: the tree's '^'. Enter explains where it is changed.
            om::ui::noticeSet("Home is set from a region row's menu", 3000);
        } else if (om::rptr::setRowIsRegionAdd(row)) {
            // Round E Add: name field, then parent picker, then the confirm.
            om::rptrlink::lock();
            g_rptr_set_copy = om::rptrlink::settings();
            om::rptrlink::unlock();
            if (!g_rptr_set_copy.regions.haveTree || g_rptr_set_copy.regions.treeBad) {
                om::ui::noticeSet("Read the regions first: Enter on REGIONS", 3000);
            } else {
                g_rptr_region_name[0]     = '\0';
                g_rptr_region_name_len    = 0;
                g_rptr_region_name_cursor = 0;
                g_rptr_region_name_edit   = true;
                g_rptr_region_parent_pick = false;
                g_rptr_region_menu        = false;
            }
        } else if (om::rptr::setRowIsRegionSlot(row)) {
            // Round E: Enter on a named region opens the action sheet (flood on/off, move, home,
            // remove). The wildcard is READ-ONLY: denying it would stop every unscoped flood, so Enter
            // only says so.
            om::rptrlink::lock();
            g_rptr_set_copy = om::rptrlink::settings();
            om::rptrlink::unlock();
            const int slot = row - (int)om::rptr::SetRow::RegionFirst;
            if (slot < 0 || slot >= g_rptr_set_copy.regions.count) {
                om::ui::noticeSet("This region is not read yet", 2500);
            } else {
                const om::rptr::RegionRow& rr = g_rptr_set_copy.regions.rows[slot];
                if (rr.wildcard) {
                    om::ui::noticeSet("* is read-only: it repeats every other region's flood", 3500);
                } else {
                    snprintf(g_rptr_region_sel, sizeof(g_rptr_region_sel), "%s", rr.name);
                    g_rptr_region_sel_flood   = rr.floodOn;
                    g_rptr_region_menu_focus  = 0;
                    g_rptr_region_menu        = true;
                    g_rptr_region_parent_pick = false;
                    g_rptr_region_name_edit   = false;
                }
            }
        } else if (om::rptr::setRowIsPassword(row)) {
            // S529 I1: the field opens EMPTY and is drawn in clear; the stored password is never read
            // back into it (this is a NEW admin password, not a saved one).
            g_rptr_set_text[0]  = '\0';
            g_rptr_set_text_len = 0;
            g_rptr_set_cursor   = 0;
            g_rptr_set_edit     = true;
        } else if (om::rptr::setRowIsText(row)) {
            // Pre-filled with the repeater's own answer, so a change is an EDIT.
            char v[128] = "";
            rptrRowValue(row, v, sizeof(v));
            snprintf(g_rptr_set_text, sizeof(g_rptr_set_text), "%s", v);
            g_rptr_set_text_len = strlen(g_rptr_set_text);
            g_rptr_set_cursor   = g_rptr_set_text_len;   // prefilled: caret at the end
            g_rptr_set_edit     = true;
        } else if (om::rptr::setRowIsReadOnly(row)) {
            // S527 rB: the user's decision. Enter on RADIO never sends: these four values come from
            // `get radio` and are changed only on the repeater.
            om::ui::noticeSet("Radio is read-only here", 2500);
        } else if (om::rptr::setRowIsCycle(row)) {
            // loop.detect is UPSTREAM's four-word enum, not an on/off switch.
            char cur[24] = "";
            if (!rptrRowValue(row, cur, sizeof(cur))) {
                om::ui::noticeSet("Not read yet; press r to read the values", 3000);
            } else {
                const int at = om::rptr::loopDetectFromText(cur);
                const unsigned next = (unsigned)((at < 0 ? 0 : at + 1) & 3);
                char line[48] = "";
                if (om::rptr::cliLoopDetect(line, sizeof(line), next) > 0)
                    rptrConfirm(row, line, nullptr, nullptr, false);
            }
        } else if (om::rptr::setRowIsConfirm(row)) {
            // S527 rB: path.hash.mode. Enter proposes the NEXT value and opens the shared sheet; only
            // Apply sends. The sentence is the user's own.
            char cur[16] = "";
            if (!rptrRowValue(row, cur, sizeof(cur))) {
                om::ui::noticeSet("Not read yet; press r to read the values", 3000);
            } else {
                unsigned mode = (unsigned)atoi(cur);
                if (mode > om::rptr::kPathHashMax) mode = 0;
                const unsigned next = (mode + 1) % (om::rptr::kPathHashMax + 1);
                char line[48] = "";
                char text[192] = "";
                if (om::rptr::cliPathHash(line, sizeof(line), next) > 0 &&
                    om::rptr::confirmPathHashText(text, sizeof(text), next) > 0) {
                    snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                    g_rptr_set_line2[0] = '\0';
                    snprintf(g_confirm_title, sizeof(g_confirm_title), "Path hash mode");
                    snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                    snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Change");
                    g_confirm_danger = false;
                    g_confirm_target = ConfirmTarget::RptrSetting;
                    settings_frame.beginConfirm(row);   // opens on Cancel
                    dirty = true;
                }
            }
        } else if (om::rptr::setRowIsToggle(row)) {
            char cur[16] = "";
            char line[48] = "";
            bool on = false;
            if (!rptrRowValue(row, cur, sizeof(cur))) {
                om::ui::noticeSet("Not read yet; press r to read the values", 3000);
            } else {
                on = strcmp(cur, "on") == 0;
                int n = 0;
                if (row == (int)om::rptr::SetRow::Repeat)
                    n = om::rptr::cliRepeat(line, sizeof(line), !on);
                else if (row == (int)om::rptr::SetRow::PowerSave)
                    n = om::rptr::cliPowerSaving(line, sizeof(line), !on);
                else if (row == (int)om::rptr::SetRow::MultiAcks)
                    n = om::rptr::cliMultiAcks(line, sizeof(line), !on);
                else if (row == (int)om::rptr::SetRow::Cad)
                    n = om::rptr::cliCad(line, sizeof(line), !on);
                else if (row == (int)om::rptr::SetRow::RxGain)
                    n = om::rptr::cliRxGain(line, sizeof(line), !on);
                if (n > 0) rptrConfirm(row, line, nullptr, nullptr, false);
            }
        } else if (om::rptr::setRowIsStepper(row)) {
            // S529 round K: an Enter-triggered read fills the draft too, so the confirm proposes the
            // repeater's own value; only a genuinely unread row falls back to the old 14 dBm start.
            char cur[16] = "";
            if (g_rptr_set_tx < (int)om::rptr::kTxMin && rptrRowValue(row, cur, sizeof(cur))) {
                const int v = atoi(cur);
                if (v >= (int)om::rptr::kTxMin && v <= (int)om::rptr::kTxMax) g_rptr_set_tx = v;
            }
            char line[32] = "";
            if (g_rptr_set_tx < (int)om::rptr::kTxMin) g_rptr_set_tx = 14;
            if (om::rptr::cliTx(line, sizeof(line), (unsigned)g_rptr_set_tx) > 0)
                rptrConfirm(row, line, nullptr, nullptr, false);
        } else {
            const char* line = om::rptr::setRowActionCmd(row);
            if (line != nullptr)
                rptrConfirm(row, line, nullptr, nullptr, row == (int)om::rptr::SetRow::Reboot);
        }
        dirty = true;
    };

    // ---- S525/S552-P: the one goodbye. Called from the hold tick and from the Launcher's "Power off" button.
    // ORDER matters:
    //  * the HOLD path (`clean == false`) is cut by the CH32 ~550 ms after the press, so its short 250 ms
    //    "Soft Lo" is queued FIRST, then the lights, then ONE full-screen frame, then the write flag, then
    //    the existing 300-400 ms wait and the power-off call. It does NOT call nodeStorageShutdown (the cut
    //    may land mid-write). Its timing is unchanged.
    //  * the SHEET path (`clean == true`) has time: it plays the 0.4 s "Power down", keeps the frame's 3 s
    //    minimum, and does its storage save + /int unmount AFTER the phrase has finished, so no flash/SD
    //    write can starve the audio task or share the bus with the phrase.
    auto powerOffSequence = [&](bool clean) {
        if (powering_off) return;
        const int64_t t0_us = esp_timer_get_time();
        // a. the goodbye phrase FIRST, before even the log line (v89 on the glass: the hold queued it 60 ms after
        //    its own log, and the cut came before a sample played). Both phrases are pre-rendered.
        const uint32_t sound_ms = clean ? om::audioout::playShutdownDusk() : om::audioout::playShutdown();
        // S525 r6 / S530 P8: the last NVS/SD writes before the "no new NVS write" flag. On the HOLD path they
        // stay here (the CH32 may cut at any moment). On the SHEET path they wait until the phrase has been
        // played (step d): flash writes disable the cache / stall the audio task and must not overlap it.
        if (!clean) {
            om::brightstore::flush();
            om::msgsizestore::flush();
            om::soundstore::flush();   // S556 D-B5: save a pending volume change before the CH32 can cut power
            om::mc::flushSeenPoints(true);
            om::mc::stopNewWrites();   // S530 P7: drop any queued contact write; no new flash starts
        }
        powering_off = true;   // no new SD/NVS write from the main task past this line
        ESP_LOGI(TAG, "[power] %s: powering off", clean ? "sheet" : "hold");
        // b. if the screen was off, light it: the frame below is for the user, not for a dark panel.
        if (g_screen_power.off) {
            g_screen_power.off = false;
            screenLightsOn();
            om::led::setScreenOff(false);
            ESP_LOGI(TAG, "[screen] on (power-off)");
        }
        // c. one full-screen frame. S556 A-B6 / F1b: when the outbox or TX queue still has a message not sent
        // yet, or a pending DM is not confirmed yet, the frame says so plainly ("1 message not sent yet",
        // "1 DM not confirmed yet", or both joined with ", "); nothing claims it was sent.
        int unsent      = om::mc::unsentMessageCount();
        int unconfirmed = om::mc::unconfirmedDmCount();
        auto drawPowerOffFrame = [&]() {
            g_screen.clear((uint16_t)kBg);
            drawTextCentred(g_screen, Face::Row, kTmW / 2, 236, "Powering off", kInk);
            drawTextCentred(g_screen, Face::Body, kTmW / 2, 268,
                            "OM Lite is off the mesh until you switch the Tanmatsu on again.", kDim);
            // Filip, S525: the CH32 firmware's own comment on its power-off call (main.c:358), on the glass.
            drawTextCentred(g_screen, Face::Body, kTmW / 2, 300, "So long, and thanks for all the fish.", kAcc);
            if (unsent > 0 || unconfirmed > 0) {
                char line[64];
                om::mc::unsentMessageText(line, sizeof(line), unsent, unconfirmed);
                drawTextCentred(g_screen, Face::Body, kTmW / 2, 332, line, kWarn);
            }
            return g_screen.present();
        };
        bool          shown     = drawPowerOffFrame();
        const int64_t t_blit_us = esp_timer_get_time();   // S526 rB: the frame's hold is measured from HERE
        ESP_LOGI(TAG,
                 "power-off frame drawn (panel blit %s), %d message(s) not sent yet, %d DM(s) not confirmed yet",
                 shown ? "ok" : "REFUSED", unsent, unconfirmed);
        // d. the sheet path saves AFTER the words are on the glass AND after the phrase has finished (say it
        //    first, then do the slow work underneath the words, without touching the audio). The hold path
        //    does not save (see above).
        if (clean) {
            if (sound_ms > 0) {
                const uint32_t phrase_ms = sound_ms + om::audioout::kAmpSettleMs + om::audioout::kPhraseMarginMs;
                const uint32_t played_ms = (uint32_t)((esp_timer_get_time() - t0_us) / 1000);
                if (played_ms < phrase_ms) vTaskDelay(pdMS_TO_TICKS(phrase_ms - played_ms));
            }
            // S556 A-B6 / F1b / F7-4: the sheet path waits (bounded, inside the existing 3 s hold) ONLY for the
            // NOT-SENT work (TX queue messages and a draining outbox; a DM outbox counts as one DM, not its
            // parts) to drain; a pending DM that is already on the air waiting for its ACK is not a reason to
            // stall the power-off. It also stops early when both counts reach 0 and no outbox is draining. We
            // are on the main task inside this function, so tick the outbox and the DM retry here or the
            // outbox's next part is never handed to the radio; the radio task keeps sending. 2500 ms from t0
            // leaves the tail of the hold for the storage save. Redraw if either count changed, so the screen
            // never keeps a stale line.
            if (unsent > 0 || om::mc::outboxDraining()) {
                const int drawn_unsent      = unsent;
                const int drawn_unconfirmed = unconfirmed;
                while (unsent > 0 || om::mc::outboxDraining()) {
                    const uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t0_us) / 1000);
                    if (elapsed_ms >= 2500u) break;
                    (void)om::mc::dmTick();
                    (void)om::mc::outboxTick();
                    vTaskDelay(pdMS_TO_TICKS(50));
                    unsent      = om::mc::unsentMessageCount();
                    unconfirmed = om::mc::unconfirmedDmCount();
                }
                if (unsent != drawn_unsent || unconfirmed != drawn_unconfirmed) {
                    shown = drawPowerOffFrame();
                    ESP_LOGI(TAG,
                             "[power] drain wait ended with %d message(s) not sent yet, %d DM(s) not confirmed yet "
                             "(blit %s)",
                             unsent, unconfirmed, shown ? "ok" : "REFUSED");
                }
            }
            om::brightstore::flush();
            om::msgsizestore::flush();
            om::soundstore::flush();   // S556 D-B5: same rule on the Launcher sheet's Power off
            om::mc::flushSeenPoints(true);
            om::mc::nodeStorageShutdown();
            ESP_LOGI(TAG, "[power] sheet: storage shut down (full save, /int unmounted)");
        }
        // e. let the phrase play, then ask the CH32 to cut. If the hold's own ~550 ms cut comes first, this
        //    function never returns and the bsp_power_off line never appears — that is the expected case.
        //    S525 review: at least 300 ms from the start, so the frame is readable with the sound off too.
        //    S552-P: the sheet path also waits at least phrase + amplifier settle + margin (the 3 s frame
        //    minimum still wins for Power down); the hold path keeps its exact old 300-400 ms cap.
        uint32_t want_ms = sound_ms > 0
                               ? sound_ms + om::audioout::kAmpSettleMs +
                                     (clean ? om::audioout::kPhraseMarginMs : 30u)
                               : 0u;
        if (clean) {
            // S526 rB (the user: 1.5 s was too short to read): the sheet path has no CH32 cut behind it, so the
            // frame stays 3 s. The hold path below keeps its 300-400 ms cap: the CH32 cuts it anyway.
            if (want_ms < 3000u) want_ms = 3000u;
        } else {
            if (want_ms < 300u) want_ms = 300u;
            if (want_ms > 400u) want_ms = 400u;
        }
        const uint32_t spent_ms = (uint32_t)((esp_timer_get_time() - t0_us) / 1000);
        if (spent_ms < want_ms) vTaskDelay(pdMS_TO_TICKS(want_ms - spent_ms));
        // S526 rB: how long the goodbye frame was really on the glass, measured from its blit.
        const uint32_t held_ms = (uint32_t)((esp_timer_get_time() - t_blit_us) / 1000);
        ESP_LOGI(TAG, "[power] frame held %u ms (want %u)", (unsigned)held_ms, (unsigned)want_ms);
        const esp_err_t rc = bsp_power_off(false);
        ESP_LOGI(TAG, "[power] bsp_power_off rc=%d", (int)rc);
        // S525 review: if the CH32 refused, do not leave the app stuck on "Powering off" with writes stopped
        // and a dead power button. Hand everything back and say so.
        vTaskDelay(pdMS_TO_TICKS(200));
        powering_off                = false;
        om::mc::resumeNewWrites();   // S530 P7: the hold path's flag goes back; nothing was cut
        g_screen_power.powered_off  = false;
        g_screen_power.held         = false;
        om::ui::noticeSet("Power off failed: hold the power button", 3000);
        dirty = true;
        ESP_LOGW(TAG, "[power] still running after bsp_power_off: back to the app");
    };
    // S530 round O (O0): one summary line per 5 s while frames are drawn (the Map's per-frame line stays).
    static om::ui::FrameStats g_frame_stats;
    for (;;) {
        // S530 round O (O1): the events already drained behind the one that woke the loop. They are handled
        // one per pass by the SAME body below, in queue order, and the frame is drawn once after the last.
        // Declared before the hold check so a queued press/release is never mistaken for a hold.
        static bsp_input_event_t s_pending[32];
        static int               s_pending_pos = 0;
        static int               s_pending_n   = 0;
        const bool               input_idle    = (s_pending_pos >= s_pending_n);
        // S525: the hold clock, checked every pass. While the button is down the queue wait below is 20 ms, so
        // this runs often enough that PowerOff lands at ~250 ms, before the CH32's ~550 ms cut.
        // S525 review: only with the input queue EMPTY (a queued release must be seen first: the events carry no
        // timestamp, so a busy loop would otherwise turn a tap into a hold) and only while a LIVE read of the
        // button says it is still down. A failed read never powers off (the CH32 still cuts a real hold).
        if (g_screen_power.heldDown() && input_idle && g_input_queue &&
            uxQueueMessagesWaiting(g_input_queue) == 0) {
            const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (g_screen_power.heldMs(now_ms) >= om::ui::kPowerHoldMs) {
                bool live_down = false;
                const esp_err_t rr = bsp_input_read_action(BSP_INPUT_ACTION_TYPE_POWER_BUTTON, &live_down);
                if (rr == ESP_OK && live_down) {
                    if (g_screen_power.tick(now_ms) == om::ui::ScreenAct::PowerOff) powerOffSequence(false);
                } else if (rr == ESP_OK) {
                    // The button is UP but its release is not queued yet (or was lost). It was a tap: act on it as
                    // the release, here. The real release, if it comes, finds nothing held and is ignored.
                    ESP_LOGI(TAG, "[power] up after %lu ms (tap, by live read)",
                             (unsigned long)g_screen_power.heldMs(now_ms));
                    const om::ui::ScreenAct a = g_screen_power.onEvent(om::ui::ScreenEv::PowerRelease, now_ms);
                    if (a == om::ui::ScreenAct::Off) {
                        applyScreenSleep("");
                    } else if (a == om::ui::ScreenAct::OnByPower) {
                        (void)om::ui::msgPopupPoll(now_ms, true, false, om::ui::PopupChat::None, 0, nullptr);
                        om::led::setScreenOff(false);
                        screenLightsOn();
                        g_screen_idle.onActivity(now_ms);   // S552-L: wake restarts the full time
                        ESP_LOGI(TAG, "[screen] on (by power)");
                        dirty = true;
                    }
                }
                // A failed read: keep waiting for the event (20 ms passes); the CH32 still cuts a real hold.
            }
        }
        bsp_input_event_t ev = {};
        bool              have_ev = false;
        // While the map is filling in, wake up often so a decoded tile reaches the panel within a frame instead of
        // waiting for the next 250 ms poll (S506). With nothing being fetched this is the old 250 ms. S525: while
        // the power button is down it is at most 20 ms, so the hold clock above is checked in time.
        const bool trace_frame = map_traces && core.router().current() == tm::Page::Map &&
                                 !g_screen_power.off && om::ui::mapTraceAnimating();
        TickType_t wait = g_screen_power.heldDown()
                              ? pdMS_TO_TICKS(20)
                              : (trace_frame ? pdMS_TO_TICKS(50)
                                             : ((om::maplink::busy() && !g_screen_power.off)
                                                    ? pdMS_TO_TICKS(30)
                                                    : pdMS_TO_TICKS(250)));
        // S533 rR (R4): a split message's next part is due 1.8 s after the previous hand-over. Wake often enough
        // that the gap is 1.8 s on the wire, not 1.8 s + a 250 ms poll.
        if (om::mc::outboxDraining() && wait > pdMS_TO_TICKS(50)) wait = pdMS_TO_TICKS(50);
        if (!input_idle) {
            // S530 O1: the next event of the batch drained on the pass that woke us. No wait: the backlog is
            // handled first, in queue order, and the frame is drawn once afterwards.
            ev = s_pending[s_pending_pos++];
            if (s_pending_pos >= s_pending_n) {
                s_pending_pos = 0;
                s_pending_n   = 0;
            }
            have_ev = true;
            g_frame_stats.input();
        } else if (g_input_queue && xQueueReceive(g_input_queue, &ev, wait) == pdTRUE) {
            // S530 O1: ONE blocking receive, then take every further event already queued (timeout 0, cap 32
            // per pass: this event + up to 31). Each is still handled by the SAME body below, exactly as before,
            // so no key is lost or reordered; typing fast still delivers every character and Enter/Esc/power
            // keep their semantics. The cap keeps the power-button hold clock checked at least every event.
            int extra = 0;
            while (extra < 31 && xQueueReceive(g_input_queue, &s_pending[extra], 0) == pdTRUE) ++extra;
            s_pending_pos = 0;
            s_pending_n   = extra;
            have_ev       = true;
            // Counts this event AND records how many were already behind it (the O0 "coalesced" number).
            g_frame_stats.input((uint32_t)extra);
        }
        // Read AFTER the pop above: true only while another drained event is waiting, so the page is composed
        // and presented once, after the last one.
        const bool drain_more = (s_pending_pos < s_pending_n);
        if (have_ev) {
            logInputEvent(ev);
            trackCtrlModifier(ev);   // S552-H: Ctrl state before the volume-key branch decides brightness
            // S552-L: any key press (while the screen is on) or power-button press restarts the auto-off
            // count. A key that arrives while the screen is dark is swallowed below and resets nothing:
            // the screen stays dark until the power button wakes it.
            {
                const uint32_t idle_ev_ms = (uint32_t)(esp_timer_get_time() / 1000);
                if (ev.type == INPUT_EVENT_TYPE_ACTION) {
                    if (ev.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON)
                        g_screen_idle.onActivity(idle_ev_ms);
                } else if (!g_screen_power.off) {
                    g_screen_idle.onActivity(idle_ev_ms);
                }
            }
            // ---- S515/EST-461 / S525: the power button and the screen state machine (core/screen_power.h).
            // A PRESS only remembers the time; a SHORT TAP toggles the screen on the RELEASE; a HOLD (250 ms)
            // calls PowerOff ONCE, performed by powerOffSequence() below. While OFF every KEY is SWALLOWED and
            // the screen stays dark (Filip, S515: the power button is also a key-lock for transport, only it
            // wakes the screen). An arriving message never comes through here at all, so it cannot wake the
            // panel.
            if (ev.type == INPUT_EVENT_TYPE_ACTION) {
                if (ev.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON) {
                    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
                    const bool     down   = ev.args_action.state;
                    if (down) {
                        ESP_LOGI(TAG, "[power] down");
                    } else {
                        // Read the held time BEFORE the event moves the state. The suffix is how we tune
                        // kPowerHoldMs from real taps: a hold that already started the goodbye says so.
                        const uint32_t held = g_screen_power.heldMs(now_ms);
                        ESP_LOGI(TAG, "[power] up after %lu ms (%s)", (unsigned long)held,
                                 g_screen_power.powered_off ? "after power-off started" : "tap");
                    }
                    const om::ui::ScreenAct act = g_screen_power.onEvent(
                        down ? om::ui::ScreenEv::PowerPress : om::ui::ScreenEv::PowerRelease, now_ms);
                    if (act == om::ui::ScreenAct::Off) {
                        // S515/EST-468: tell the LED task at the EDGE, not at the next 250 ms poll, so a blink
                        // stops the moment the screen comes back and starts at once when it goes dark.
                        // S515/EST-467: a pop-up is not shown while the screen is off, and it is not kept
                        // for later. Polling with screen_off discards the live one (and any pending one).
                        applyScreenSleep("");
                    } else if (act == om::ui::ScreenAct::OnByPower) {
                        // S516 (EST-472 item 4): a message that arrived while the screen was locked may not have
                        // been polled yet (the poll is 250 ms later, and this key press `continue`s past it). The
                        // OFF rule says such a message is NOT kept for later, so discard the pending one HERE,
                        // with screen_off still true, before the panel lights: otherwise it pops up on wake.
                        (void)om::ui::msgPopupPoll((uint32_t)(esp_timer_get_time() / 1000), true, false,
                                                   om::ui::PopupChat::None, 0, nullptr);
                        om::led::setScreenOff(false);
                        screenLightsOn();
                        g_screen_idle.onActivity((uint32_t)(esp_timer_get_time() / 1000));   // S552-L
                        ESP_LOGI(TAG, "[screen] on (by power)");
                        dirty = true;   // one repaint of the page the user left
                    } else if (act == om::ui::ScreenAct::PowerOff) {
                        // A hold whose release reached kPowerHoldMs before tick() did: still a hold, never a tap.
                        powerOffSequence(false);
                    }
                }
                continue;   // no other action event is a key (audio jack, PMIC faults)
            }
            if (g_screen_power.off &&
                (ev.type == INPUT_EVENT_TYPE_NAVIGATION || ev.type == INPUT_EVENT_TYPE_KEYBOARD ||
                 ev.type == INPUT_EVENT_TYPE_SCANCODE)) {
                (void)g_screen_power.onEvent(om::ui::ScreenEv::Key, 0);   // Swallow: locked, stays dark
                continue;   // a key while locked does NOTHING
            }
            const tm::Page page_now = core.router().current();
            tm::Key        k        = mapKey(ev);
            // S515/EST-467: the new-message pop-up owns the FIRST key after it appears. It dismisses the
            // pop-up and the key is SWALLOWED — `k = None` means no page branch below can see it, so "any
            // button dismisses it and doesnt do anything else on that page", symbol keys included.
            if ((ev.type == INPUT_EVENT_TYPE_NAVIGATION || ev.type == INPUT_EVENT_TYPE_KEYBOARD ||
                 ev.type == INPUT_EVENT_TYPE_SCANCODE) &&
                om::ui::msgPopupKey()) {
                ESP_LOGI(TAG, "[popup] dismissed by a key (swallowed)");
                dirty = true;
                k     = tm::Key::None;
            }
            // S516/EST-478: the volume keys are GLOBAL — they never reach a page (or the Launcher's own
            // branch), and they do not take a key from anything. One press = one 10 % step on the SAME
            // stored volume the Settings row shows, clamped; the pop-up re-arms even at a clamp; the tick
            // only plays when the level really changed (and is silent when Muted or Sound off). NVS is
            // written later, once, by the loop's soundstore::volumeTick(). A locked screen never gets here
            // (the key-lock above swallows every key).
            if (tm::is_volume_key(k)) {
                const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
                if (g_ctrl_held) {
                    // S552-H: Ctrl + volume = screen brightness, the same row rule and coalesced save as
                    // Settings > General > Screen brightness, no volume tick sound.
                    if (tm::volume::volumeKeyActs(g_screen_power.off) && g_bright_gate.due(now_ms)) {
                        const uint8_t cur = om::brightstore::value();
                        const uint8_t next =
                            tm::bright::step(cur, k == tm::Key::VolUp ? tm::bright::kStep : -tm::bright::kStep);
                        om::brightstore::touch(now_ms);   // a clamp press re-arms the write window
                        ESP_LOGI(TAG, "brightness key -> %u %%", (unsigned)next);
                        if (next != cur) {
                            om::brightstore::setLive(next, now_ms);
                            applyScreenBrightness(next);
                        }
                        om::ui::brightnessPopupPress(now_ms, next);
                        dirty = true;
                    }
                } else if (tm::volume::volumeKeyActs(g_screen_power.off) && g_vol_gate.due(now_ms)) {
                    const uint8_t cur  = om::soundstore::settings().volume;
                    const uint8_t next = tm::volume::step(cur, k == tm::Key::VolUp ? tm::volume::kStep
                                                                                  : -tm::volume::kStep);
                    om::soundstore::volumeTouch(now_ms);   // any press moves the coalesced write later
                    if (next != cur) {
                        om::soundstore::setVolumeLive(next, now_ms);
                        om::audioout::volumeTick(next);
                        ESP_LOGI(TAG, "volume key -> %u %%%s", (unsigned)next,
                                 om::soundstore::settings().master ? "" : " (Sound off)");
                    }
                    om::ui::volumePopupPress(now_ms, next, om::soundstore::settings().master);
                    dirty = true;
                }
                k = tm::Key::None;   // consumed here; no page branch below may see it
            }
            // S552 K8: '?' (Shift+/) opens the Keys & shortcuts manual from any page that is not a text
            // field, composer, search, mention picker, picker, sheet, confirm or pick mode. In every text
            // field the page branch still sees the '?' character and types it.
            if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD && ev.args_keyboard.ascii == '?') {
                tm::keyshelp::HelpKeyOwners own;
                own.picker  = g_emoji_picker.open || g_radio_pick_kind != RadioPickKind::None;
                own.confirm = settings_frame.confirmOpen() || leave_confirm_open;
                if (page_now == tm::Page::Chat && chat_open) {
                    own.composer       = true;
                    own.mention_picker = chat_mention;
                }
                if (page_now == tm::Page::Chat) {
                    // S552 merge (Claude): H's region picker / "New region..." field own their keys too.
                    if (g_region_edit_open) own.text_field = true;
                    if (g_region_pick_open || chat_menu_open || chat_info_open) own.sheet = true;
                }
                if (page_now == tm::Page::Nodes) {
                    own.search = nodes_bar;
                    own.sheet  = node_menu_open || node_trace_shown || node_ping_open;   // S556 C-B5
                    if (g_ping_pw_edit) own.text_field = true;   // S556 F5: '?' is typed into the password
                }
                if (page_now == tm::Page::Map) {
                    own.pick_mode = map_pick;
                    own.sheet     = map_menu_open || map_sheet != 0 || map_pos_popup;
                    if (g_ping_pw_edit) own.text_field = true;
                }
                if (page_now == tm::Page::Rptr) {
                    own.text_field = g_rptr_mode == 1 || g_rptr_set_edit || g_rptr_region_name_edit ||
                                     g_ping_pw_edit;
                    own.sheet = g_rptr_region_pick || g_rptr_region_menu || g_rptr_region_parent_pick ||
                                g_rptr_ping_open;
                }
                if (page_now == tm::Page::Settings && settings_frame.subPage()) {
                    const bool list_sub = g_sound_sub || g_nodes_list || g_radio_sub != RadioSub::None ||
                                          g_chat_sub != ChatSub::None || g_keys_help_sub;
                    const bool text_sub = g_chat_field != ChatField::None || g_radio_freq_edit || !list_sub;
                    if (text_sub) own.text_field = true;
                    if (g_radio_pick_kind != RadioPickKind::None) own.sheet = true;
                }
                if (tm::keyshelp::keysHelpShortcutAllowed(own) &&
                    !(page_now == tm::Page::Settings && g_keys_help_sub)) {
                    openKeysHelp(page_now, true);
                    k = tm::Key::None;
                }
            }
            if (k != tm::Key::None) {
                // S529 M4: the picker belongs to the field it was opened on. If that field is gone (a page
                // change, or an answer closed the session), close it rather than insert into a stale buffer.
                if (g_emoji_picker.open && emojiFieldNow() != g_emoji_target) {
                    g_emoji_picker.close();
                    g_emoji_target = om::emoji::Field::None;
                    dirty          = true;
                }
                bool handled = false;

                // ---- S529 M4: the emoji picker is modal over the WHOLE app. It was opened from the active text
                // field on whichever page owns it; Esc and Super close it, Tab (and Left/Right at a row end)
                // change category, arrows move, Enter inserts through the OPENED FIELD's buffer and byte cap.
                // Every other key is swallowed, so a stray letter cannot type behind the sheet.
                if (g_emoji_picker.open) {
                    handled = true;
                    dirty   = true;
                    if (k == tm::Key::Esc || k == tm::Key::Super) {
                        g_emoji_picker.close();
                        g_emoji_target = om::emoji::Field::None;
                    } else if (k == tm::Key::Tab) {
                        g_emoji_picker.nextGroup(1);
                    } else if (k == tm::Key::Left) {
                        g_emoji_picker.move(-1, 0);
                    } else if (k == tm::Key::Right) {
                        g_emoji_picker.move(1, 0);
                    } else if (k == tm::Key::Up) {
                        g_emoji_picker.move(0, -1);
                    } else if (k == tm::Key::Down) {
                        g_emoji_picker.move(0, 1);
                    } else if (k == tm::Key::Enter) {
                        emojiInsertAtTarget();
                    }
                } else if (page_now == tm::Page::Chat && chat_open) {
                    if (tm::is_symbol(k)) {
                        // S530 (Filip): a PAGE key always leaves this branch unhandled, so the core route below
                        // gets it whatever is up inside the chat (the selection box while scrolling, the
                        // message menu, Info). Before, those three claimed every key and the Chat key only
                        // worked from the text line. The own key's onTop closes the box, menu and Info too.
                    } else if (chat_info_open) {
                        handled = true;
                        dirty   = true;
                        if (k == tm::Key::Esc) chat_info_open = false;   // back to the selection box
                    } else if (chat_menu_open) {
                        handled = true;
                        dirty   = true;
                        ChatSelMsg         sm;
                        om::ui::ChatMsgRow rows[om::ui::kMaxChatMenuRows];
                        int                node = -1;
                        const int rc = chatSelLoad(&sm) ? chatMenuBuild(sm, rows, &node) : 0;
                        if (k == tm::Key::Esc) {
                            chat_menu_open = false;   // back to the box
                        } else if (k == tm::Key::Up) {
                            chat_menu_focus = om::ui::nodeMenuFocusMove(chat_menu_focus, -1, rc);
                        } else if (k == tm::Key::Down) {
                            chat_menu_focus = om::ui::nodeMenuFocusMove(chat_menu_focus, 1, rc);
                        } else if (k == tm::Key::Enter && rc > 0 && chat_menu_focus >= 0 &&
                                   chat_menu_focus < rc && !rows[chat_menu_focus].dim) {
                            // A DIM row runs nothing at all: its reason is already on the row, and doing half an
                            // action (a DM to nobody) is worse than doing none.
                            switch (rows[chat_menu_focus].action) {
                                case om::ui::ChatMsgAction::Reply:
                                    chatDoReply(sm);
                                    break;
                                case om::ui::ChatMsgAction::CopyText:
                                    chatDoCopy(sm);
                                    break;
                                case om::ui::ChatMsgAction::DirectMessage:
                                    openDmThread(node);
                                    chatCloseSelection();
                                    break;
                                case om::ui::ChatMsgAction::Map:
                                    if (centreMapOnStoreNode(node)) chatCloseSelection();
                                    break;
                                case om::ui::ChatMsgAction::Node:
                                    focusNodeInNodesList(node);
                                    chatCloseSelection();
                                    break;
                                case om::ui::ChatMsgAction::Info:
                                    chat_menu_open = false;
                                    chat_info_open = true;   // Esc there comes back to the box
                                    break;
                                case om::ui::ChatMsgAction::None:
                                    break;
                            }
                        }
                    } else if (chat_sel) {
                        handled = true;
                        dirty   = true;
                        if (k == tm::Key::Esc) {
                            chatCloseSelection();   // the composer takes keys again; the draft is untouched
                        } else if (k == tm::Key::Up || k == tm::Key::Down) {
                            uint32_t seq = 0;
                            if (!chatSelStep(k == tm::Key::Up ? -1 : 1, &seq)) {
                                chatCloseSelection();   // Down past the newest leaves the box
                            } else if (seq != 0) {
                                chat_sel_seq = seq;     // follow the MESSAGE, not the slot number
                            }
                        } else if (k == tm::Key::Enter) {
                            ChatSelMsg         sm;
                            om::ui::ChatMsgRow rows[om::ui::kMaxChatMenuRows];
                            const int rc = chatSelLoad(&sm) ? chatMenuBuild(sm, rows, nullptr) : 0;
                            if (rc > 0) {
                                chat_menu_open  = true;
                                chat_menu_focus = 0;
                            }
                        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD &&
                                   (ev.args_keyboard.ascii == 'r' || ev.args_keyboard.ascii == 'R')) {
                            // S524 r3: the menu's Reply without opening the menu; on our own line, nothing.
                            ChatSelMsg sm;
                            if (chatSelLoad(&sm)) chatDoReply(sm);
                        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD &&
                                   (ev.args_keyboard.ascii == 'c' || ev.args_keyboard.ascii == 'C')) {
                            // S524 r3: copy the selected message's stored text into the composer, any kind.
                            ChatSelMsg sm;
                            if (chatSelLoad(&sm)) chatDoCopy(sm);
                        }
                        // every other key falls out of here swallowed: typing is off while selecting
                    } else if (k == tm::Key::Super) {
                        // S529 M4: the ONE door. The composer takes an emoji (channel, DM and mention mode);
                        // emojiFieldNow/fieldTakesEmoji decide, never this branch.
                        handled = emojiTryOpen();
                        dirty   = true;
                    } else if (chat_mention && k == tm::Key::Esc && chat_mention_pick) {
                        // S516/EST-481: Esc closes the suggestion pop-up ONLY; the draft and the mention mode
                        // stay. A second Esc (now with no pop-up) does what Esc does in the composer today.
                        handled           = true;
                        dirty             = true;
                        chat_mention_pick = false;
                    } else if (chat_mention) {
                        // ---- the mention mode owns the composer's keys (core/chat_mention_edit.h). Enter PICKS,
                        // it never sends; Up/Down move the pop-up's highlight and do NOT open the message box.
                        handled = true;
                        dirty   = true;
                        if (k == tm::Key::Esc) {
                            chatLeaveOpen();   // no pop-up left to close: today's Esc
                        } else if (k == tm::Key::Up || k == tm::Key::Down) {
                            // S556 C-B2: the highlight only moves while the pop-up is VISIBLE. After Esc closed
                            // it, arrows do nothing; Enter below leaves the mention with the text as typed.
                            if (chat_mention_pick && chat_mention_count > 0) {
                                chat_mention_focus += (k == tm::Key::Up ? -1 : 1);
                                if (chat_mention_focus < 0) chat_mention_focus = 0;
                                if (chat_mention_focus >= chat_mention_count)
                                    chat_mention_focus = chat_mention_count - 1;
                            }
                        } else if (k == tm::Key::Enter) {
                            if (chat_mention_pick && chat_mention_count > 0) {
                                int focus = chat_mention_focus;
                                if (focus < 0) focus = 0;
                                if (focus >= chat_mention_count) focus = chat_mention_count - 1;
                                char picked[om::mc::kNameBytes];
                                snprintf(picked, sizeof(picked), "%s", chat_mention_rows[focus].name);
                                if (om::ui::mentionPick(composer, &composer_len, sizeof(composer), &chat_mention,
                                                        picked) == om::ui::MentionPick::Picked) {
                                    chat_mention_pick  = false;
                                    chat_mention_count = 0;
                                    chat_mention_focus = 0;
                                    composer_cursor    = composer_len;   // S526 rG: mention edits end at the tail
                                } else {
                                    // Refused rather than cut: a half name would mention the wrong node.
                                    chat_notice          = "no room for that name";
                                    chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                }
                            } else {
                                // S556 C-B2: no visible suggestion = leave the mention, keep the typed text.
                                om::ui::mentionLeave(&chat_mention);
                                chat_mention_pick = false;
                            }
                        } else if (k == tm::Key::Right) {
                            om::ui::mentionLeave(&chat_mention);
                            chat_mention_pick = false;
                        } else if (k == tm::Key::Backspace) {
                            om::ui::mentionBackspace(composer, &composer_len, &chat_mention);
                            composer_cursor = composer_len;
                            if (chat_mention)
                                mentionPickRefresh();
                            else
                                chat_mention_pick = false;
                        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD) {
                            // S556 C-B1: the BSP hands the whole UTF-8 sequence in utf8[] (Alt_R+c -> "č");
                            // ascii is only the base key. Insert the WHOLE sequence before the auto ']'.
                            const char*             ins = ev.args_keyboard.utf8;
                            const char              c   = (char)ev.args_keyboard.ascii;
                            const om::ui::MentionType r =
                                (ins[0] != '\0')
                                    ? om::ui::mentionTypeUtf8(composer, &composer_len, sizeof(composer),
                                                              &chat_mention, ins)
                                    : om::ui::mentionTypeChar(composer, &composer_len, sizeof(composer),
                                                              &chat_mention, c);
                            composer_cursor = composer_len;
                            if (r == om::ui::MentionType::Inserted)
                                mentionPickRefresh();
                            else if (r == om::ui::MentionType::SteppedOver)
                                chat_mention_pick = false;
                        }
                    } else if (k == tm::Key::Esc) {
                        // A DM thread and a channel leave the same way; each marks itself read on the way up.
                        chatLeaveOpen();
                        // What you were looking at is READ — in the store AND on the card (the seen point), so it
                        // is still read after a restart. Without this a message that arrived while the channel
                        // was open came back as a badge the moment you went up a level (Filip, S502).
                        handled = true;
                    } else if (k == tm::Key::Enter) {
                        if (composer_len > 0) {
                            // S533 rR (R4): ONE split message drains at a time. A second Enter in ANY chat is
                            // refused with the part still on its way, and the draft is kept. This check is first
                            // so it cannot be mistaken for "radio busy".
                            if (om::mc::outboxDraining()) {
                                snprintf(chat_notice_buf, sizeof(chat_notice_buf), "Still sending part %d/%d",
                                         om::mc::outboxSendingPart(), om::mc::outboxPartCount());
                                chat_notice          = chat_notice_buf;
                                chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                om::audioout::playEvent(tm::soundcfg::Event::Error);
                                ESP_LOGW(TAG, "chat: not sent (split outbox still draining part %d/%d)",
                                         om::mc::outboxSendingPart(), om::mc::outboxPartCount());
                            } else {
                                // S533 rR (R1/R2/R4/R6): split with the OPEN chat's own limit. One part takes
                                // exactly today's queueDm/queueText path; several parts go to the outbox, whose
                                // first part must be accepted now (all-or-none). Only then is the whole message
                                // accepted: the composer clears and Sent plays once.
                                const size_t limit = chat_dm_open
                                                         ? om::mc::dmPartLimit()
                                                         : om::mc::channelPartLimit(strlen(om::mc::nodeName()));
                                static om::mc::SplitResult split;   // ~1 KB: not on the 8 KB main stack
                                split = om::mc::splitText(composer, limit);
                                if (split.error != om::mc::SplitError::None) {
                                    // Over 6 parts (or any other refusal) keeps the text and says so. The counter
                                    // already shows "too long" in danger; Enter's words are the ticket's.
                                    chat_notice = split.error == om::mc::SplitError::TooManyParts
                                                      ? "Too long: 6 messages at most"
                                                      : "Message too long to split";
                                    chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                    om::audioout::playEvent(tm::soundcfg::Event::Error);
                                    ESP_LOGW(TAG, "chat: not sent (%s); the text is kept in the composer",
                                             om::mc::splitErrorText(split.error));
                                } else if (split.count <= 0 || split.part[0][0] == '\0') {
                                    // S533 (Claude, review of rR): a draft of only spaces trims to nothing (zero
                                    // parts over the limit, ONE EMPTY part under it); the radio refuses an empty
                                    // text, which used to read as "radio busy".
                                    chat_notice          = "Nothing to send";
                                    chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                    om::audioout::playEvent(tm::soundcfg::Event::Error);
                                } else {
                                    // S513/EST-441: a DM to a thread restored from the card has no KEY yet. That
                                    // is a different refusal from "radio busy", so it is asked first and named.
                                    // S533 rR: asked ONCE, before the outbox accepts any part.
                                    bool ready = true;
                                    if (chat_dm_open) {
                                        char peer_name[24] = {0};
                                        ready = om::mc::dmPeerReady(chat_dm_pub, peer_name, sizeof(peer_name));
                                        if (!ready) {
                                            snprintf(chat_notice_buf, sizeof(chat_notice_buf),
                                                     "No key for %s yet: waiting for its advert",
                                                     peer_name[0] != '\0' ? peer_name : "this contact");
                                        }
                                    }
                                    bool queued = false;
                                    if (ready && split.count == 1) {
                                        // Exactly today's path: one part, no prefix, one queue call.
                                        queued = chat_dm_open ? om::mc::queueDm(chat_dm_pub, split.part[0])
                                                              : om::mc::queueText((size_t)chat_focus, split.part[0]);
                                    } else if (ready) {
                                        const char* parts[om::mc::kMaxAutoSplitParts];
                                        for (int i = 0; i < split.count; ++i) parts[i] = split.part[i];
                                        queued = chat_dm_open
                                                     ? om::mc::outboxBeginDm(chat_dm_pub, parts, split.count)
                                                     : om::mc::outboxBeginChannel((size_t)chat_focus, parts,
                                                                                  split.count);
                                    }
                                    if (queued) {
                                        ESP_LOGI(TAG, "chat: queued %s in %d part(s) (%u chars)",
                                                 chat_dm_open ? "a DM" : "a channel text", split.count,
                                                 (unsigned)composer_len);
                                        // S514/EST-450: Sent is played when the send path ACCEPTS the message —
                                        // once for the whole split message, not once per part.
                                        om::audioout::playEvent(tm::soundcfg::Event::Sent);
                                        composer[0]          = '\0';
                                        composer_len         = 0;
                                        composer_cursor      = 0;
                                        chat_notice          = nullptr;   // a send that worked clears the last refusal
                                        chat_notice_until_us = 0;
                                    } else {
                                        // S513: the queue is FULL, or the DM peer has no key yet (EST-441). The
                                        // first part was refused, so nothing was accepted and the text stays.
                                        om::audioout::playEvent(tm::soundcfg::Event::Error);
                                        chat_notice          = ready ? "radio busy, not sent" : chat_notice_buf;
                                        chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                        ESP_LOGW(TAG, "chat: not sent (%s); the text is kept in the composer",
                                                 ready ? "queue full" : "no key for the peer yet");
                                    }
                                }
                            }
                        }
                        handled = true;
                    } else if (k == tm::Key::Backspace) {
                        // S526 rG: the ONE model deletes one UTF-8 code point LEFT of the caret. The old
                        // tail-only code could not edit the middle at all.
                        om::text::Edit ce{composer, sizeof(composer), composer_len, composer_cursor};
                        if (om::text::backspace(ce)) {
                            composer_len    = ce.len;
                            composer_cursor = ce.cursor;
                        }
                        handled = true;
                    } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                               k == tm::Key::End) {
                        // S526 rG (2c): Left/Right/Home/End are the composer's cursor here. In mention mode
                        // the branch ABOVE keeps Right for "leave the mention" — that conflict is deliberate.
                        om::text::Edit ce{composer, sizeof(composer), composer_len, composer_cursor};
                        if (k == tm::Key::Left) om::text::left(ce);
                        else if (k == tm::Key::Right) om::text::right(ce);
                        else if (k == tm::Key::Home) om::text::home(ce);
                        else om::text::end(ce);
                        composer_cursor = ce.cursor;
                        handled = true;
                    } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD) {
                        const char ch = (char)ev.args_keyboard.ascii;
                        if (ch == '@') {
                            // S516/EST-481: '@' at the position rule opens "@[]" and the picker (with nothing
                            // typed yet: the most recently heard). Mid-word, or with no room for the brackets,
                            // core/chat_mention_edit.h leaves a plain '@' and the mode stays off.
                            const om::ui::MentionAt at =
                                om::ui::mentionTypeAt(composer, &composer_len, sizeof(composer), &chat_mention);
                            composer_cursor = composer_len;
                            if (at == om::ui::MentionAt::Opened) {
                                chat_mention_focus = 0;
                                mentionPickRefresh();
                            }
                        } else {
                            om::text::Edit ce{composer, sizeof(composer), composer_len, composer_cursor};
                            const char*  ins = ev.args_keyboard.utf8;
                            const bool   ok  = (ins[0] != '\0')
                                                   ? om::text::insert(ce, ins, strlen(ins), sizeof(composer) - 1)
                                                   : om::text::insertChar(ce, ch, sizeof(composer) - 1);
                            if (ok) {
                                composer_len    = ce.len;
                                composer_cursor = ce.cursor;
                            }
                        }
                        handled = true;
                    } else if (k == tm::Key::Up || k == tm::Key::Down) {
                        // S515/EST-469 (Filip): Up from the composer is no longer a scroll — it puts the selection
                        // box on the NEWEST message, and the box is what moves. Down with nothing selected does
                        // nothing (there is no "scroll without selecting" any more). The message must exist: an
                        // empty channel leaves the box closed and the composer typing.
                        if (k == tm::Key::Up) {
                            const uint32_t seq = chatSeqAtFromNewest(0);
                            if (seq != 0) {
                                chat_sel       = true;
                                chat_sel_seq   = seq;
                                chat_sel_index = chatMsgCount() - 1;
                                chat_scroll    = 0;
                            }
                        }
                        handled = true;
                    }
                    dirty = true;
                } else if (page_now == tm::Page::Chat) {
                    // S524: the DM-delete confirm owns every key while it is up. It opens on Cancel, Left/Right
                    // move to Delete, Enter chooses, Esc cancels — the app's one sheet.
                    // S552-H: the saved-region removal question uses the SAME sheet over the picker.
                    if (settings_frame.confirmOpen() &&
                        (g_confirm_target == ConfirmTarget::DeleteDmConversation ||
                         g_confirm_target == ConfirmTarget::RemoveSavedRegion)) {
                        handled = true;
                        dirty   = true;
                        const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                               : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                               : (k == tm::Key::Left) ? tm::SetKey::Left
                                               : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                       : tm::SetKey::None;
                        const tm::SettingsKeyResult r = tm::settingsKey(settings_frame, sk, nullptr, 0);
                        if (r.event == tm::SettingsEvent::ConfirmApplied &&
                            g_confirm_target == ConfirmTarget::DeleteDmConversation) {
                            if (om::mc::dmSendingTo(g_confirm_pub)) {
                                // One of OUR DMs to this peer is still waiting for its ACK / a retry: the
                                // conversation must stay, because the next retry would recreate it.
                                chat_notice          = "Still sending, try again in a moment";
                                chat_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                om::ui::noticeSet("Still sending, try again in a moment", 3000);
                                ESP_LOGI(TAG, "chat: DM delete refused, a message to that peer is still sending");
                            } else {
                                size_t removed = 0;
                                {
                                    om::mc::StoreLock l;   // the same lock the radio task's DM writes use
                                    removed = om::mc::dmDeletePeer(om::mc::dmThreads(), om::mc::contacts(),
                                                                   g_confirm_pub);
                                }
                                const bool file_gone = om::sdhistory::deleteDmThread(g_confirm_pub);
                                ESP_LOGI(TAG, "chat: DM conversation deleted (%u message(s), file %s)",
                                         (unsigned)removed, file_gone ? "deleted" : "NOT deleted");
                                chat_dm_focus = 0;   // the thread is gone; the list re-clamps on the next draw
                            }
                        } else if (r.event == tm::SettingsEvent::ConfirmApplied &&
                                   g_confirm_target == ConfirmTarget::RemoveSavedRegion) {
                            if (om::regions::remove(g_confirm_region)) {
                                char msg[80];
                                snprintf(msg, sizeof(msg), "Removed #%s from saved regions", g_confirm_region);
                                om::ui::noticeSet(msg, 3000);
                            } else {
                                om::ui::noticeSet("Saved region not removed", 3000);
                            }
                            g_confirm_region[0] = '\0';
                            regionPickClamp();
                        }
                    } else if (g_region_edit_open) {
                        // S552-H: the New region text sheet over the Chat list (same field rules as
                        // Settings > Chat > Region / scope: canonical 1..30 chars, case matters).
                        if (tm::is_symbol(k)) {
                            // page keys fall through to the core route; leaving the page closes the sheet
                        } else {
                            handled = true;
                            dirty   = true;
                            const bool is_char = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                            const char ch      = is_char ? (char)ev.args_keyboard.ascii : '\0';
                            if (k == tm::Key::Esc) {
                                const int ech = g_region_edit_channel;
                                regionScopeEditClose();
                                regionPickOpenFor(ech);
                            } else if (k == tm::Key::Backspace) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (om::text::backspace(de)) {
                                    settings_draft_len    = de.len;
                                    settings_draft_cursor = de.cursor;
                                }
                            } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                                       k == tm::Key::End) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (k == tm::Key::Left) om::text::left(de);
                                else if (k == tm::Key::Right) om::text::right(de);
                                else if (k == tm::Key::Home) om::text::home(de);
                                else om::text::end(de);
                                settings_draft_cursor = de.cursor;
                            } else if (k == tm::Key::Enter) {
                                const int ech = g_region_edit_channel;
                                if (chatApplyTypedRegion(ech, settings_draft, nullptr, 0)) {
                                    char msg[96];
                                    chatScopeAppliedNotice(msg, sizeof(msg),
                                                           ech >= 0 ? om::mc::channelName((size_t)ech) : "",
                                                           settings_draft);
                                    om::ui::noticeSet(msg, 3000);
                                    regionScopeEditClose();
                                } else {
                                    om::ui::noticeSet("Region: 1-30 chars, letters/digits - $ #", 3000);
                                }
                            } else if (is_char) {
                                // S556 C-B1: the whole BSP UTF-8 sequence (Alt_R+c -> "č"), not only ascii.
                                const char* ins = ev.args_keyboard.utf8;
                                if (fieldAllowsText(ChatField::ScopeRegion, ins, ch)) {
                                    om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                      settings_draft_cursor};
                                    if (om::text::insertTyped(de, ins, ch, meshcore::kScopeNameMax)) {
                                        settings_draft_len    = de.len;
                                        settings_draft_cursor = de.cursor;
                                    }
                                }
                            }
                        }
                    } else if (g_region_pick_open) {
                        // S552-H: the region quick-set sheet owns the list keys while it is up. Page keys
                        // still route away (the portal resets the sheet when the page changes).
                        if (tm::is_symbol(k)) {
                            // core's page switch wins
                        } else {
                            handled = true;
                            dirty   = true;
                            const int rch       = g_region_pick_channel;
                            const int count     = regionPickCount();
                            const int saved_n   = count - 3;   // Default, No scope, saved..., New region...
                            if (k == tm::Key::Esc) {
                                regionPickClose();
                            } else if (k == tm::Key::Up) {
                                if (g_region_pick_focus > 0) --g_region_pick_focus;
                                regionPickClamp();
                            } else if (k == tm::Key::Down) {
                                if (g_region_pick_focus + 1 < count) ++g_region_pick_focus;
                                regionPickClamp();
                            } else if (k == tm::Key::Enter && rch >= 0 && rch < (int)om::mc::channelCount()) {
                                if (g_region_pick_focus == 0) {
                                    if (om::mc::channelScopeSet((size_t)rch, "")) {
                                        char msg[96];
                                        chatScopeAppliedNotice(msg, sizeof(msg), om::mc::channelName((size_t)rch), "");
                                        om::ui::noticeSet(msg, 3000);
                                    } else {
                                        om::ui::noticeSet("Scope not saved", 3000);
                                    }
                                    regionPickClose();
                                } else if (g_region_pick_focus == 1) {
                                    if (om::mc::channelScopeSet((size_t)rch, meshcore::kScopeNone)) {
                                        char msg[96];
                                        chatScopeAppliedNotice(msg, sizeof(msg), om::mc::channelName((size_t)rch),
                                                               meshcore::kScopeNone);
                                        om::ui::noticeSet(msg, 3000);
                                    } else {
                                        om::ui::noticeSet("Scope not saved", 3000);
                                    }
                                    regionPickClose();
                                } else if (g_region_pick_focus >= 2 && g_region_pick_focus < 2 + saved_n) {
                                    const int idx = g_region_pick_focus - 2;
                                    const meshcore::RegionList& saved = om::regions::list();
                                    if (idx >= 0 && idx < saved.count) {
                                        const char* name = saved.name[idx];
                                        if (om::mc::channelScopeSet((size_t)rch, name)) {
                                            char msg[96];
                                            chatScopeAppliedNotice(msg, sizeof(msg),
                                                                   om::mc::channelName((size_t)rch), name);
                                            om::ui::noticeSet(msg, 3000);
                                        } else {
                                            om::ui::noticeSet("Scope not saved", 3000);
                                        }
                                        regionPickClose();
                                    }
                                } else {
                                    // New region...: keep the channel and reuse the ChatField::ScopeRegion
                                    // field rules on the Chat page.
                                    regionPickClose();
                                    regionScopeEditOpen(rch);
                                }
                            } else if (k == tm::Key::Backspace && rch >= 0 &&
                                       g_region_pick_focus >= 2 && g_region_pick_focus < 2 + saved_n) {
                                const int idx = g_region_pick_focus - 2;
                                const meshcore::RegionList& saved = om::regions::list();
                                if (idx >= 0 && idx < saved.count) {
                                    snprintf(g_confirm_region, sizeof(g_confirm_region), "%s", saved.name[idx]);
                                    g_confirm_target = ConfirmTarget::RemoveSavedRegion;
                                    snprintf(g_confirm_title, sizeof(g_confirm_title), "Remove saved region");
                                    snprintf(g_confirm_text, sizeof(g_confirm_text),
                                             "Remove #%.30s from saved regions? Channels using it keep their setting.",
                                             g_confirm_region);
                                    snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
                                    g_confirm_danger = false;
                                    settings_frame.beginConfirm(g_region_pick_focus);   // Cancel focused first
                                }
                            }
                        }
                    } else if (k == tm::Key::Backspace) {
                        // S524: Backspace on a DM card asks before deleting the WHOLE conversation. On a channel
                        // card it does nothing. The keyboard event is the one used (mapKey ignores the duplicated
                        // navigation event), so one press opens exactly one sheet.
                        handled = true;
                        if (chat_col == om::mc::kColDms && chat_dm_count > 0) {
                            om::mc::DmSummary sums[om::ui::kChatRows];
                            size_t            dn = 0;
                            {
                                om::mc::StoreLock l;
                                dn = om::mc::dmThreadSummaries(om::mc::dmThreads(), om::mc::contacts(), sums,
                                                               om::ui::kChatRows);
                            }
                            if (chat_dm_focus >= 0 && (size_t)chat_dm_focus < dn) {
                                const om::mc::DmSummary& sum = sums[chat_dm_focus];
                                memcpy(g_confirm_pub, sum.pub, sizeof(g_confirm_pub));
                                char name[48] = "";
                                snprintf(name, sizeof(name), "%s",
                                         sum.name != nullptr && sum.name[0] != '\0' ? sum.name : "");
                                if (name[0] == '\0')
                                    snprintf(name, sizeof(name), "%02x%02x%02x%02x", sum.pub[0], sum.pub[1],
                                             sum.pub[2], sum.pub[3]);
                                g_confirm_target = ConfirmTarget::DeleteDmConversation;
                                snprintf(g_confirm_title, sizeof(g_confirm_title), "Delete conversation?");
                                snprintf(g_confirm_text, sizeof(g_confirm_text),
                                         "%s: all messages, also on the SD card.", name);
                                snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Delete");
                                g_confirm_danger = true;
                                settings_frame.beginConfirm(chat_dm_focus);   // Cancel focused first
                                dirty = true;
                            }
                        }
                    } else {
                    // S513/EST-430: Up/Down move inside a column, Left/Right switch column (landing on the nearest
                    // row, clamped to that column's last card), and an empty column cannot take focus. All of that
                    // is core/chat_cards::cardMoveFocus — this only hands it the counts.
                    const bool is_char = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                    const char ch      = is_char ? (char)ev.args_keyboard.ascii : '\0';
                    const bool is_move = k == tm::Key::Up || k == tm::Key::Down || k == tm::Key::Left ||
                                         k == tm::Key::Right;
                    if (is_move) {
                        const om::mc::CardMove move = (k == tm::Key::Up)     ? om::mc::CardMove::Up
                                                      : (k == tm::Key::Down) ? om::mc::CardMove::Down
                                                      : (k == tm::Key::Left) ? om::mc::CardMove::Left
                                                                             : om::mc::CardMove::Right;
                        const int counts[om::mc::kCardCols] = {(int)om::mc::channelCount(), chat_dm_count};
                        const om::mc::CardFocus from{chat_col, chat_col == om::mc::kColChannels ? chat_focus
                                                                                              : chat_dm_focus};
                        const om::mc::CardFocus to = om::mc::cardMoveFocus(from, move, counts, om::mc::kCardCols);
                        chat_col = to.col;
                        if (to.col == om::mc::kColChannels)
                            chat_focus = to.row;
                        else
                            chat_dm_focus = to.row;
                        handled = true;
                        dirty   = true;
                    } else if (k == tm::Key::Enter) {
                        // Enter opens the focused card: a channel, or a DM thread. The DM thread's key and name
                        // come from the same summaries the column drew, so the card and the open view agree.
                        if (chat_col == om::mc::kColChannels && om::mc::channelCount() > 0) {
                            chat_dm_open    = false;
                            chat_open       = true;
                            chat_scroll     = 0;    // always opens at the newest message
                            chatCloseSelection();   // S515/EST-469: a fresh chat starts with no box
                            om::mc::noteChannelRead((uint8_t)chat_focus);   // opening a channel marks it read
                        } else if (chat_col == om::mc::kColDms && chat_dm_count > 0) {
                            om::mc::DmSummary sums[om::ui::kChatRows];
                            size_t            dn = 0;
                            {
                                om::mc::StoreLock l;
                                dn = om::mc::dmThreadSummaries(om::mc::dmThreads(), om::mc::contacts(), sums,
                                                               om::ui::kChatRows);
                            }
                            if (chat_dm_focus >= 0 && (size_t)chat_dm_focus < dn) {
                                const om::mc::DmSummary& sum = sums[chat_dm_focus];
                                memcpy(chat_dm_pub, sum.pub, sizeof(chat_dm_pub));
                                snprintf(chat_dm_name, sizeof(chat_dm_name), "%s",
                                         sum.name != nullptr && sum.name[0] != '\0' ? sum.name : "");
                                if (chat_dm_name[0] == '\0') {
                                    snprintf(chat_dm_name, sizeof(chat_dm_name), "%02x%02x%02x%02x", sum.pub[0],
                                             sum.pub[1], sum.pub[2], sum.pub[3]);
                                }
                                chat_dm_open    = true;
                                chat_open       = true;
                                chat_scroll     = 0;
                                chatCloseSelection();   // S515/EST-469: a fresh thread starts with no box
                                om::mc::noteDmRead(chat_dm_pub);   // opening a thread marks it read
                            }
                        }
                        handled = true;
                        dirty   = true;
                    } else if (is_char && ch >= '1' && ch <= '8') {
                        // S552-H: 1..8 opens channel 1..8 in the channel column's drawing order, exactly
                        // what Enter on that card does, and leaves the list focus on the card for Back.
                        handled = true;
                        const int n     = ch - '0';
                        const int chans = (int)om::mc::channelCount();
                        if (n <= chans) {
                            chat_col        = om::mc::kColChannels;
                            chat_focus      = n - 1;
                            chat_dm_open    = false;
                            chat_open       = true;
                            chat_scroll     = 0;    // always opens at the newest message
                            chatCloseSelection();   // a fresh chat starts with no box
                            om::mc::noteChannelRead((uint8_t)chat_focus);
                            dirty = true;
                        } else {
                            char msg[24];
                            snprintf(msg, sizeof(msg), "No channel %d", n);
                            om::ui::noticeSet(msg, 2000);
                            dirty = true;
                        }
                    } else if (is_char && ch >= '0' && ch <= '9') {
                        handled = true;   // 9 and 0 do nothing on the Chat list
                    } else if (is_char && (ch == 'r' || ch == 'R')) {
                        // S552-H: R on a focused CHANNEL card opens its region picker; DM cards do nothing.
                        handled = true;
                        if (chat_col == om::mc::kColChannels && chat_focus >= 0 &&
                            chat_focus < (int)om::mc::channelCount()) {
                            regionPickOpenFor(chat_focus);
                            dirty = true;
                        }
                    }
                    }   // S524: the else that holds the list's normal keys
                } else if (page_now == tm::Page::Rptr) {
                    // S514/EST-453: RPTR part 1. The page has three levels (list -> login -> status); the link owns
                    // the radio and NVS, this branch only feeds it keys and moves the cursor.
                    if (tm::is_symbol(k)) {
                        // S556 C-B6: the confirm sheet owns every key, page keys included. A page key with a
                        // confirm open does nothing; the sheet's own Esc cancels it (and clears the saved-login
                        // password). Without a sheet the core's page switch wins.
                        if (settings_frame.confirmOpen()) {
                            handled = true;
                            dirty   = true;
                        } else {
                            handled = false;
                        }
                    } else {
                        handled = true;
                        const bool is_char = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                        const char ch      = is_char ? (char)ev.args_keyboard.ascii : '\0';
                        if (g_rptr_mode == 0) {
                            // S529 I2: the Saved login sheet owns every key while it is up; it opens on
                            // Close (the default) and Close changes nothing.
                            if (settings_frame.confirmOpen() &&
                                g_confirm_target == ConfirmTarget::RptrSavedLogin) {
                                handled = true;
                                dirty   = true;
                                const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                                       : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                                       : (k == tm::Key::Left) ? tm::SetKey::Left
                                                       : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                               : tm::SetKey::None;
                                const tm::SettingsKeyResult r =
                                    tm::settingsKey(settings_frame, sk, nullptr, 0);
                                if (r.event == tm::SettingsEvent::ConfirmApplied) {
                                    const bool gone = g_confirm_rptr_key_ok &&
                                                       om::rptrlink::forgetPasswordByKey(g_confirm_rptr_key);
                                    g_confirm_rptr_key_ok = false;
                                    char notice[80];
                                    if (gone) {
                                        snprintf(notice, sizeof(notice), "Stored login forgotten for %s",
                                                 g_confirm_rptr_shown);
                                    } else {
                                        // S529 H7's rule: only claim success when NVS committed. This sheet
                                        // only opens for a record that existed, so false means storage failed.
                                        snprintf(notice, sizeof(notice), "Login not forgotten: storage error");
                                    }
                                    om::ui::noticeSet(notice, 3000);
                                }
                                // Close/Esc (ConfirmCancelled) and Forget (ConfirmApplied) both close the
                                // sheet; the password must not outlive it.
                                if (!settings_frame.confirmOpen()) clearRptrSavedLoginPassword();
                            } else {
                                // S530 P4: resolve the focused row BY ITS FULL KEY, never by g_rptr_focus into
                                // another order (the draw sorts a copy; the shared list can be in a different
                                // order after a late scan answer). A key that is gone means: do nothing, redraw.
                                int n = 0, at = -1;
                                {
                                    om::rptrlink::lock();
                                    const om::rptr::FoundList& fl = om::rptrlink::found();
                                    n  = fl.count;
                                    at = om::rptr::rptrFocusRow(fl, g_rptr_focus_key_valid, g_rptr_focus_key);
                                    // S531 (Claude): v130's P4 rewrite dropped this unlock. The lock is a plain
                                    // (non-recursive) mutex, so every list key left it held and the NEXT lock()
                                    // on this task waited forever: 's' froze the screen task on 2026-12-02.
                                    om::rptrlink::unlock();
                                }
                                if (g_rptr_ping_open) {
                                    // S556 B-I2: the Ping sheet from the scan list is modal over the list: Esc stops
                                    // waiting and closes it (the log says packets already sent cannot be recalled);
                                    // Up/Down scroll when the result is longer than 8 rows.
                                    // S556 F5: p opens the Password field; Esc there returns to the sheet unchanged.
                                    if (g_ping_pw_edit) {
                                        const bool entered = (k == tm::Key::Enter);
                                        pingPasswordEntryHandle(k, ev);
                                        if (entered) g_rptr_ping_scroll = 0;
                                    } else if (k == tm::Key::Esc) {
                                        clearPingPasswordEntry();
                                        om::rptrlink::pingCancel();
                                        g_rptr_ping_open   = false;
                                        g_rptr_ping_scroll = 0;
                                    } else if (is_char && (ch == om::rptr::kPingPasswordKey || ch == 'P')) {
                                        pingPasswordEntryOpen();
                                    } else if (k == tm::Key::Up || k == tm::Key::Down) {
                                        om::rptrlink::pingSnapshot(&g_rptr_ping_view);
                                        const int total = om::rptr::pingSheetLineCount(g_rptr_ping_view);
                                        const int max_scroll =
                                            total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
                                        g_rptr_ping_scroll += (k == tm::Key::Down ? 1 : -1);
                                        if (g_rptr_ping_scroll < 0) g_rptr_ping_scroll = 0;
                                        if (g_rptr_ping_scroll > max_scroll) g_rptr_ping_scroll = max_scroll;
                                    }
                                    dirty = true;
                                } else if (k == tm::Key::Up || k == tm::Key::Down) {
                                    if (at >= 0) {
                                        const int want = at + (k == tm::Key::Up ? -1 : 1);
                                        if (want >= 0 && want < n) {
                                            om::rptrlink::lock();
                                            memcpy(g_rptr_focus_key, om::rptrlink::found().rows[want].prefix,
                                                   sizeof(g_rptr_focus_key));
                                            om::rptrlink::unlock();
                                            g_rptr_focus           = want;
                                            g_rptr_focus_key_valid = true;
                                        }
                                    }
                                    dirty = true;
                                } else if (is_char && ch == 's') {
                                    if (om::rptrlink::scanStart()) {
                                        g_rptr_focus = 0;
                                        g_rptr_focus_key_valid = false;
                                        om::ui::noticeSet("Scanning for repeaters", 2000);
                                    } else {
                                        om::ui::noticeSet("Scan not sent (radio busy)", 3000);
                                    }
                                    dirty = true;
                                } else if (is_char && ch == 'r') {
                                    // S526 rE: 'r' forgets THAT row's remembered login. The contact (and
                                    // therefore the row) is deliberately NOT removed.
                                    char shown[40]  = "";
                                    char saved_pw[om::rptr::kPasswordMax + 1] = "";
                                    bool row_ok     = false;
                                    bool found_ok   = false;
                                    uint8_t key[om::rptr::kPubKeyBytes] = {};
                                    {
                                        om::rptrlink::lock();
                                        const om::rptr::FoundList& fl = om::rptrlink::found();
                                        const int at = om::rptr::rptrFocusRow(fl, g_rptr_focus_key_valid,
                                                                             g_rptr_focus_key);
                                        if (at >= 0) {
                                            const om::rptr::Found& f = fl.rows[at];
                                            rptrRememberName(f, shown, sizeof(shown));
                                            // S529 I2: the ONE key reader, now allowed to return the password
                                            // to the glass (never to a log). P: the full 32-byte key.
                                            found_ok = rptrRememberedLogin(f, saved_pw, sizeof(saved_pw));
                                            if (f.keyLen >= om::rptr::kPubKeyBytes)
                                                memcpy(key, f.key, sizeof(key));
                                            row_ok = true;
                                        }
                                        om::rptrlink::unlock();
                                    }
                                    if (row_ok && found_ok) {
                                        // G7: the sheet, the notice and the erase all name the SAME string.
                                        snprintf(g_confirm_rptr_shown, sizeof(g_confirm_rptr_shown), "%s", shown);
                                        memcpy(g_confirm_rptr_key, key, sizeof(key));
                                        g_confirm_rptr_key_ok = true;
                                        snprintf(g_confirm_rptr_pw, sizeof(g_confirm_rptr_pw), "%s", saved_pw);
                                        snprintf(g_confirm_title, sizeof(g_confirm_title), "Saved login");
                                        snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                 "Name: %s\nPassword: %s", shown, g_confirm_rptr_pw);
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Forget");
                                        g_confirm_danger = false;
                                        g_confirm_target = ConfirmTarget::RptrSavedLogin;
                                        settings_frame.beginConfirm(0);   // opens on Close
                                    } else if (row_ok) {
                                        // S530 P4: a key that is gone does NOTHING (row_ok == false);
                                        // a live row with no saved login still says so.
                                        char notice[80];
                                        snprintf(notice, sizeof(notice), "No saved login for %s", shown);
                                        om::ui::noticeSet(notice, 3000);
                                    }
                                    memset(saved_pw, 0, sizeof(saved_pw));
                                    dirty = true;
                                } else if (k == tm::Key::Enter && n > 0) {
                                    uint8_t  key[6]       = {};
                                    char     pw[om::rptr::kPasswordMax + 1] = "";
                                    bool     row_ok   = false;
                                    bool     login_ok = false;
                                    {
                                        om::rptrlink::lock();
                                        const om::rptr::FoundList& fl = om::rptrlink::found();
                                        const int at = om::rptr::rptrFocusRow(fl, g_rptr_focus_key_valid,
                                                                             g_rptr_focus_key);
                                        if (at >= 0) {
                                            const om::rptr::Found& f = fl.rows[at];
                                            memcpy(key, f.prefix, sizeof(key));
                                            // S529 P: the ONE lookup rule - the full 32-byte key, nothing else.
                                            login_ok = rptrRememberedLogin(f, pw, sizeof(pw));
                                            row_ok   = true;
                                        }
                                        om::rptrlink::unlock();
                                    }
                                    // The L2 remembers the password per repeater: a known one is pre-filled and the
                                    // page draws it in clear (S529 I1). rptrRememberedLogin() is the one reader
                                    // and it never logs.
                                    if (row_ok) {
                                        g_rptr_pw[0] = '\0';
                                        g_rptr_pw_len = 0;
                                        g_rptr_pw_cursor = 0;
                                        if (login_ok)
                                            g_rptr_pw_len =
                                                (size_t)om::rptr::passwordFilter(pw, g_rptr_pw, sizeof(g_rptr_pw));
                                        memset(pw, 0, sizeof(pw));
                                        g_rptr_pw_cursor = g_rptr_pw_len;   // a remembered password opens with the caret at its end
                                        memcpy(g_rptr_focus_key, key, sizeof(g_rptr_focus_key));
                                        g_rptr_focus_key_valid = true;
                                        g_rptr_mode = 1;
                                        g_rptr_note[0] = '\0';
                                    }
                                    // S530 P4: a key that is gone does nothing at all (not even opening login).
                                    dirty = true;
                                } else if (is_char && ch == 'p') {
                                    // S556 B-I2: Ping the focused scan row. Any row with the repeater's full 32-byte
                                    // key can be pinged without being a contact; a short key says why not.
                                    char    notice[96] = "";
                                    uint8_t prefix6[6] = {};
                                    uint8_t key_len    = 0;
                                    bool    row_ok     = false;
                                    {
                                        om::rptrlink::lock();
                                        const om::rptr::FoundList& fl = om::rptrlink::found();
                                        const int at = om::rptr::rptrFocusRow(fl, g_rptr_focus_key_valid,
                                                                             g_rptr_focus_key);
                                        if (at >= 0) {
                                            const om::rptr::Found& f = fl.rows[at];
                                            memcpy(prefix6, f.prefix, sizeof(prefix6));
                                            key_len = f.keyLen;
                                            row_ok  = true;
                                        }
                                        om::rptrlink::unlock();
                                    }
                                    if (row_ok) {
                                        if (om::rptr::pingFoundKeyNotice(key_len, notice, sizeof(notice)) == 0) {
                                            om::ui::noticeSet(notice, 3000);
                                        } else if (om::rptrlink::pingActive() || om::mc::nodePingActive()) {
                                            om::ui::noticeSet("Ping already running", 3000);
                                        } else if (om::rptrlink::pingStartFoundByKey(prefix6)) {
                                            clearPingPasswordEntry();
                                            g_rptr_ping_open   = true;
                                            g_rptr_ping_scroll = 0;
                                        } else {
                                            om::ui::noticeSet("Ping not sent (radio busy)", 3000);
                                        }
                                    }
                                    dirty = true;
                                } else if (k == tm::Key::Esc) {
                                    handled = false;   // the normal OM Lite back path
                                }
                            }
                        } else if (g_rptr_mode == 1) {
                            // S526 rG (2): the login password uses the ONE cursor model. Its own rule stays:
                            // printable ASCII only, at most kPasswordMax bytes.
                            om::text::Edit pw{g_rptr_pw, sizeof(g_rptr_pw), g_rptr_pw_len, g_rptr_pw_cursor};
                            if (k == tm::Key::Super) {
                                // S529 M4: a password cannot hold an emoji (ASCII only, and never logged).
                                // The one field decision says so; the notice is the exact words.
                                emojiTryOpen();   // handled is already true on this branch
                                dirty   = true;
                            } else if (k == tm::Key::Esc) {
                                g_rptr_mode = 0;
                                pw.reset();
                                // S529 sweep 4 #3 (Claude): reset() only ends the string; clear the whole buffer so
                                // a typed or pre-filled password does not stay in RAM after Esc.
                                memset(g_rptr_pw, 0, sizeof(g_rptr_pw));
                                g_rptr_pw_len = 0;
                                g_rptr_pw_cursor = 0;
                                om::rptrlink::logout();
                                dirty = true;
                            } else if (k == tm::Key::Backspace) {
                                if (om::text::backspace(pw)) {
                                    g_rptr_pw_len    = pw.len;
                                    g_rptr_pw_cursor = pw.cursor;
                                }
                                dirty = true;
                            } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                                       k == tm::Key::End) {
                                if (k == tm::Key::Left) om::text::left(pw);
                                else if (k == tm::Key::Right) om::text::right(pw);
                                else if (k == tm::Key::Home) om::text::home(pw);
                                else om::text::end(pw);
                                g_rptr_pw_cursor = pw.cursor;
                                dirty = true;
                            } else if (k == tm::Key::Enter) {
                                if (g_rptr_pw_len == 0) {
                                    snprintf(g_rptr_note, sizeof(g_rptr_note), "type the password first");
                                } else if (om::rptrlink::loginStartByKey(g_rptr_focus_key, g_rptr_pw)) {
                                    snprintf(g_rptr_note, sizeof(g_rptr_note), "sending…");
                                } else {
                                    snprintf(g_rptr_note, sizeof(g_rptr_note), "not sent (no key or radio busy)");
                                }
                                dirty = true;
                            } else if (is_char) {
                                // S556 C-B1: the login password stays printable ASCII; a non-ASCII base-key
                                // combination is refused rather than inserting the wrong base letter.
                                const char ac = typedAsciiKey(ev.args_keyboard.utf8, ch);
                                if (ac != '\0' && om::rptr::passwordChar(ac) &&
                                    om::text::insertChar(pw, ac, (size_t)om::rptr::kPasswordMax)) {
                                    g_rptr_pw_len    = pw.len;
                                    g_rptr_pw_cursor = pw.cursor;
                                    dirty = true;
                                }
                            }
                        } else {
                            // EST-470 item 3: the status view's SETTINGS rows. Enter edits (the shared text
                            // field, a toggle, `+`/`-`, or an action), and EVERY change goes through the shared
                            // confirm sheet, which names the exact CLI line it will send.
                            // S528 v113: the list position follows the parsed region count; the core skips the
                            // hidden region slots and keeps Up from the first row on the stats page.
                            if (g_rptr_region_pick) {
                                // S528 v113: the Default region picker. It owns every key while it is up;
                                // only a name the repeater ANSWERED (or the null row) can be chosen.
                                handled = true;
                                dirty   = true;
                                om::rptrlink::lock();
                                g_rptr_set_copy = om::rptrlink::settings();
                                om::rptrlink::unlock();
                                const int named = om::rptr::regionSelectableCount(g_rptr_set_copy.regions);
                                if (k == tm::Key::Esc) {
                                g_rptr_region_pick = false;
                                } else if (k == tm::Key::Up) {
                                    if (g_rptr_region_pick_focus > 0) --g_rptr_region_pick_focus;
                                } else if (k == tm::Key::Down) {
                                    if (g_rptr_region_pick_focus < named) ++g_rptr_region_pick_focus;
                                } else if (k == tm::Key::Enter) {
                                    char line[64] = "";
                                    const int pick = g_rptr_region_pick_focus;
                                    const bool is_null = (pick == named);
                                    const char* picked = nullptr;
                                    if (!is_null)
                                        om::rptr::regionSelectableName(g_rptr_set_copy.regions, pick, &picked);
                                    const int n = om::rptr::cliRegionDefaultPick(
                                        line, sizeof(line), g_rptr_set_copy.regions, pick);
                                    if (n > 0 && (is_null || picked != nullptr)) {
                                        char text[192] = "";
                                        om::rptr::confirmRegionDefaultText(text, sizeof(text), !is_null,
                                                                           picked);
                                        snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                        g_rptr_set_line2[0] = '\0';
                                        snprintf(g_confirm_title, sizeof(g_confirm_title), "Default region");
                                        snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "%s",
                                                 is_null ? "Clear" : "Make default");
                                        g_confirm_danger = false;
                                        g_confirm_target = ConfirmTarget::RptrSetting;
                                        settings_frame.beginConfirm((int)om::rptr::SetRow::RegionDefault);
                                    } else {
                                        om::ui::noticeSet("No region chosen; nothing sent", 3000);
                                    }
                                    g_rptr_region_pick = false;
                                }
                            } else if (g_rptr_region_menu) {
                                // Round E's action sheet. It owns the keys; every choice below opens the
                                // existing confirm or a picker, and nothing is sent from here.
                                handled = true;
                                dirty   = true;
                                om::rptrlink::lock();
                                g_rptr_set_copy = om::rptrlink::settings();
                                om::rptrlink::unlock();
                                const om::rptr::Regions& regs = g_rptr_set_copy.regions;
                                if (k == tm::Key::Esc) {
                                    g_rptr_region_menu = false;
                                } else if (k == tm::Key::Up) {
                                    if (g_rptr_region_menu_focus > 0) --g_rptr_region_menu_focus;
                                } else if (k == tm::Key::Down) {
                                    if (g_rptr_region_menu_focus < 3) ++g_rptr_region_menu_focus;
                                } else if (k == tm::Key::Enter) {
                                    if (g_rptr_region_menu_focus == 0) {
                                        // Flood on/off: EXACTLY round C's confirm and command.
                                        om::rptr::RegionRow rr;
                                        snprintf(rr.name, sizeof(rr.name), "%s", g_rptr_region_sel);
                                        rr.floodOn = g_rptr_region_sel_flood;
                                        char line[64] = "";
                                        char text[192] = "";
                                        if (om::rptr::cliRegionToggle(line, sizeof(line), rr) > 0 &&
                                            om::rptr::confirmRegionFloodText(text, sizeof(text), rr.name,
                                                                             rr.floodOn) > 0) {
                                            snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                            g_rptr_set_line2[0] = '\0';
                                            snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                     "Region flood");
                                            snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                                            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "%s",
                                                     rr.floodOn ? "Stop" : "Allow");
                                            g_confirm_danger = false;
                                            g_confirm_target = ConfirmTarget::RptrSetting;
                                            settings_frame.beginConfirm((int)om::rptr::SetRow::RegionFirst);
                                        }
                                        g_rptr_region_menu = false;
                                    } else if (g_rptr_region_menu_focus == 1) {
                                        // Move under…: the parent picker skips self + every descendant. It
                                        // needs the tree, or it could offer a descendant (a loop, F3).
                                        if (!regs.haveTree || regs.treeBad) {
                                            om::ui::noticeSet("Read the regions first: Enter on REGIONS", 3000);
                                        } else if (!om::rptr::regionTreeComplete(regs)) {
                                            // Claude S528 review: a cut tree can hide a descendant (F3).
                                            om::ui::noticeSet("The region list is cut off: Move is off here", 3500);
                                        } else {
                                            snprintf(g_rptr_region_exclude, sizeof(g_rptr_region_exclude),
                                                     "%s", g_rptr_region_sel);
                                            g_rptr_region_parent_move = true;
                                            g_rptr_region_parent_focus = 0;
                                            g_rptr_region_parent_pick = true;
                                        }
                                        g_rptr_region_menu = false;
                                    } else if (g_rptr_region_menu_focus == 2) {
                                        char line[64] = "";
                                        char text[192] = "";
                                        const bool wild_home =
                                            regs.hasHome && strcmp(regs.homeName, "*") == 0;
                                        if (om::rptr::cliRegionHome(line, sizeof(line),
                                                                    g_rptr_region_sel) > 0 &&
                                            om::rptr::confirmRegionHomeText(text, sizeof(text),
                                                                            g_rptr_region_sel, wild_home) > 0) {
                                            snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                            g_rptr_set_line2[0] = '\0';
                                            snprintf(g_confirm_title, sizeof(g_confirm_title), "Home region");
                                            snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                                            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Make home");
                                            g_confirm_danger = false;
                                            g_confirm_target = ConfirmTarget::RptrSetting;
                                            settings_frame.beginConfirm((int)om::rptr::SetRow::RegionHome);
                                        }
                                        g_rptr_region_menu = false;
                                    } else {
                                        // S529 G2: Remove has the SAME gate as Add/Move. A cut tree cannot
                                        // prove "not empty" (regionHasChildren walks tree[0..0)) and cannot see
                                        // the home mark, so nothing is sent from one. Pure core rule.
                                        char why[96];
                                        if (om::rptr::regionRemoveCheck(regs, g_rptr_region_sel, why,
                                                                        sizeof(why)) !=
                                            om::rptr::RegionRemoveCheck::Ok) {
                                            om::ui::noticeSet(why, 3500);
                                        } else {
                                            char line[64] = "";
                                            char text[192] = "";
                                            const bool is_def = regs.hasDefault &&
                                                strcmp(regs.defaultName, g_rptr_region_sel) == 0;
                                            const bool is_home = regs.hasHome &&
                                                strcmp(regs.homeName, g_rptr_region_sel) == 0;
                                            if (om::rptr::cliRegionRemove(line, sizeof(line),
                                                                          g_rptr_region_sel) > 0 &&
                                                om::rptr::confirmRegionRemoveText(text, sizeof(text),
                                                                                  g_rptr_region_sel, is_def,
                                                                                  is_home) > 0) {
                                                snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                                g_rptr_set_line2[0] = '\0';
                                                snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                         "Remove region");
                                                snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                                                snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
                                                g_confirm_danger = true;
                                                g_confirm_target = ConfirmTarget::RptrSetting;
                                                settings_frame.beginConfirm((int)om::rptr::SetRow::AddRegion);
                                            }
                                        }
                                        g_rptr_region_menu = false;
                                    }
                                }
                            } else if (g_rptr_region_parent_pick) {
                                // One picker for Add and Move. Its choices are the parsed tree's names
                                // (the core removes the moved subtree) plus "* top level".
                                handled = true;
                                dirty   = true;
                                om::rptrlink::lock();
                                g_rptr_set_copy = om::rptrlink::settings();
                                om::rptrlink::unlock();
                                const om::rptr::Regions& regs = g_rptr_set_copy.regions;
                                const char* exclude = g_rptr_region_parent_move ? g_rptr_region_exclude : nullptr;
                                const int total = om::rptr::regionParentPickCount(regs, exclude);
                                // S529 G5: a re-read can shrink `total` while the picker is open. Clamp the
                                // focus before EVERY key uses it (Enter included), not just the drawn window.
                                g_rptr_region_parent_focus =
                                    om::rptr::regionFocusClamp(g_rptr_region_parent_focus, total);
                                if (k == tm::Key::Esc) {
                                    g_rptr_region_parent_pick = false;
                                } else if (k == tm::Key::Up) {
                                    if (g_rptr_region_parent_focus > 0) --g_rptr_region_parent_focus;
                                } else if (k == tm::Key::Down) {
                                    if (g_rptr_region_parent_focus + 1 < total) ++g_rptr_region_parent_focus;
                                } else if (k == tm::Key::Enter) {
                                    g_rptr_region_parent_focus =
                                        om::rptr::regionFocusClamp(g_rptr_region_parent_focus, total);
                                    const char* parent = nullptr;
                                    bool        top    = false;
                                    if (!om::rptr::regionParentPickName(regs, exclude, g_rptr_region_parent_focus,
                                                                       &parent, &top)) {
                                        om::ui::noticeSet("No parent chosen; nothing sent", 3000);
                                    } else {
                                        const char* name = g_rptr_region_parent_move
                                                               ? g_rptr_region_sel
                                                               : g_rptr_region_add_name;
                                        char line[96] = "";
                                        char second[64] = "";
                                        char text[192] = "";
                                        const int n = om::rptr::cliRegionPut(line, sizeof(line), name,
                                                                             top ? nullptr : parent);
                                        const char* secondp = nullptr;
                                        if (n > 0 && g_rptr_region_parent_move &&
                                            om::rptr::cliRegionMoveSecond(second, sizeof(second), name,
                                                                          g_rptr_region_sel_flood) > 0)
                                            secondp = second;   // item 4: one line in flight, then this
                                        if (n > 0) {
                                            if (g_rptr_region_parent_move)
                                                om::rptr::confirmRegionMoveText(
                                                    text, sizeof(text), name, top ? nullptr : parent,
                                                    g_rptr_region_sel_flood);
                                            else
                                                om::rptr::confirmRegionAddText(text, sizeof(text), name,
                                                                               top ? nullptr : parent);
                                        }
                                        if (n > 0 && text[0] != '\0') {
                                            snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                            snprintf(g_rptr_set_line2, sizeof(g_rptr_set_line2), "%s",
                                                     secondp != nullptr ? secondp : "");
                                            snprintf(g_confirm_title, sizeof(g_confirm_title), "%s",
                                                     g_rptr_region_parent_move ? "Move region"
                                                                               : "Add region");
                                            snprintf(g_confirm_text, sizeof(g_confirm_text), "%s", text);
                                            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "%s",
                                                     g_rptr_region_parent_move ? "Move" : "Add");
                                            g_confirm_danger = false;
                                            g_confirm_target = ConfirmTarget::RptrSetting;
                                            settings_frame.beginConfirm((int)om::rptr::SetRow::AddRegion);
                                        } else {
                                            om::ui::noticeSet("Nothing sent: the line could not be built",
                                                              3500);
                                        }
                                    }
                                    g_rptr_region_parent_pick = false;
                                }
                            } else if (settings_frame.confirmOpen() && g_confirm_target == ConfirmTarget::RptrSetting) {
                                // The sheet owns every key: it opens on Cancel, Left/Right move to Send, Esc
                                // cancels. Nothing behind it moves.
                                handled = true;
                                dirty   = true;
                                const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                                       : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                                       : (k == tm::Key::Left) ? tm::SetKey::Left
                                                       : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                             : tm::SetKey::None;
                                const tm::SettingsKeyResult r =
                                    tm::settingsKey(settings_frame, sk, nullptr, 0);
                                if (r.event == tm::SettingsEvent::ConfirmApplied) {
                                    const int row = r.row;
                                    if (!om::rptrlink::settingsSend(g_rptr_set_line, row, false,
                                                                    g_rptr_set_line2[0] != '\0'
                                                                        ? g_rptr_set_line2
                                                                        : nullptr)) {
                                        om::ui::noticeSet("Not sent: a line is still waiting for its answer", 3500);
                                    } else if (row == (int)om::rptr::SetRow::Reboot) {
                                        // The repeater is rebooting: this login is over, so the page goes back
                                        // to the list with the honest sentence rather than a dead session.
                                        om::ui::noticeSet("Reboot sent; the repeater is off the mesh for ~10 s",
                                                          4000);
                                        g_rptr_mode      = 0;
                                        g_rptr_set_focus = -1;
                                        g_rptr_region_pick = false;   // S528 v113: no picker survives leaving the section
                                        g_rptr_region_menu = false;
                                        g_rptr_region_parent_pick = false;
                                        g_rptr_region_name_edit = false;
                                        g_rptr_set_edit  = false;
                                        om::rptrlink::logout();
                                    } else {
                                        char shown[128];
                                        om::rptr::cliLogText(shown, sizeof(shown), g_rptr_set_line);
                                        ESP_LOGI(TAG, "rptr: \"%s\" sent", shown);
                                    }
                                } else if (r.event == tm::SettingsEvent::ConfirmCancelled) {
                                    char shown[128];
                                    om::rptr::cliLogText(shown, sizeof(shown), g_rptr_set_line);
                                    ESP_LOGI(TAG, "rptr: \"%s\" cancelled; nothing sent", shown);
                                }
                            } else if (g_rptr_region_name_edit) {
                                // Round E Add: the NAME draft. Enter runs every client-side check before the
                                // parent picker opens; nothing has been sent and nothing is built until then.
                                handled = true;
                                dirty   = true;
                                om::text::Edit te{g_rptr_region_name, sizeof(g_rptr_region_name),
                                                  g_rptr_region_name_len, g_rptr_region_name_cursor};
                                if (k == tm::Key::Super) {
                                    // S529 M4: a region name goes through regionNameValid (MeshCore's region
                                    // alphabet); an emoji is not a name character, so the picker stays shut.
                                    emojiTryOpen();   // handled is already true on this branch
                                } else if (k == tm::Key::Esc) {
                                    g_rptr_region_name_edit = false;
                                } else if (k == tm::Key::Backspace) {
                                    if (om::text::backspace(te)) {
                                        g_rptr_region_name_len    = te.len;
                                        g_rptr_region_name_cursor = te.cursor;
                                    }
                                } else if (k == tm::Key::Left || k == tm::Key::Right ||
                                           k == tm::Key::Home || k == tm::Key::End) {
                                    if (k == tm::Key::Left) om::text::left(te);
                                    else if (k == tm::Key::Right) om::text::right(te);
                                    else if (k == tm::Key::Home) om::text::home(te);
                                    else om::text::end(te);
                                    g_rptr_region_name_cursor = te.cursor;
                                } else if (k == tm::Key::Enter) {
                                    om::rptrlink::lock();
                                    g_rptr_set_copy = om::rptrlink::settings();
                                    om::rptrlink::unlock();
                                    char why[96] = "";
                                    if (om::rptr::regionAddCheck(g_rptr_set_copy.regions, g_rptr_region_name,
                                                                 why, sizeof(why)) !=
                                        om::rptr::RegionAddCheck::Ok) {
                                        om::ui::noticeSet(why, 4000);
                                    } else {
                                        const char* nm = g_rptr_region_name[0] == '#'
                                                             ? g_rptr_region_name + 1
                                                             : g_rptr_region_name;
                                        snprintf(g_rptr_region_add_name, sizeof(g_rptr_region_add_name),
                                                 "%s", nm);
                                        g_rptr_region_name_edit   = false;
                                        g_rptr_region_parent_move = false;
                                        g_rptr_region_exclude[0]  = '\0';
                                        g_rptr_region_parent_focus = 0;
                                        g_rptr_region_parent_pick  = true;
                                    }
                                } else if (is_char) {
                                    // S556 C-B1: the region alphabet is bytes >= 'A' (upstream takes uint8_t),
                                    // so the whole UTF-8 sequence is inserted; control bytes stay refused and
                                    // regionNameValid decides on Enter.
                                    const char* ins = ev.args_keyboard.utf8;
                                    bool        ok  = true;
                                    if (ins[0] != '\0') {
                                        for (const char* p = ins; *p != '\0'; ++p) {
                                            const unsigned char u = (unsigned char)*p;
                                            if (u < 0x20 || u == 0x7F) {
                                                ok = false;
                                                break;
                                            }
                                        }
                                    } else {
                                        const unsigned char u = (unsigned char)ch;
                                        ok = u >= 0x20 && u != 0x7F;
                                    }
                                    if (ok && om::text::insertTyped(te, ins, ch, (size_t)om::rptr::kRegionNameMax)) {
                                        g_rptr_region_name_len    = te.len;
                                        g_rptr_region_name_cursor = te.cursor;
                                    }
                                }
                            } else if (g_rptr_set_edit) {
                                // The shared text field. Nothing is sent from here: Enter builds the line and
                                // raises the confirm, so the draft never reaches the air unconfirmed.
                                handled = true;
                                dirty   = true;
                                const int row = g_rptr_set_focus;
                                om::text::Edit te{g_rptr_set_text, sizeof(g_rptr_set_text), g_rptr_set_text_len,
                                                  g_rptr_set_cursor};
                                if (k == tm::Key::Super) {
                                    // S529 M4: Name and Owner info take an emoji; Position, every numeric
                                    // row and the Admin password do not. emojiFieldNow/fieldTakesEmoji decide
                                    // from the row, and the notice is shown for a refusal.
                                    emojiTryOpen();   // handled is already true on this branch
                                } else if (k == tm::Key::Esc) {
                                    g_rptr_set_edit = false;
                                } else if (k == tm::Key::Backspace) {
                                    if (om::text::backspace(te)) {
                                        g_rptr_set_text_len = te.len;
                                        g_rptr_set_cursor   = te.cursor;
                                    }
                                } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                                           k == tm::Key::End) {
                                    if (k == tm::Key::Left) om::text::left(te);
                                    else if (k == tm::Key::Right) om::text::right(te);
                                    else if (k == tm::Key::Home) om::text::home(te);
                                    else om::text::end(te);
                                    g_rptr_set_cursor = te.cursor;
                                } else if (k == tm::Key::Enter) {
                                    char line[128] = "";
                                    int  n = 0;
                                    if (row == (int)om::rptr::SetRow::Name) {
                                        om::rptrlink::lock();
                                        const bool shared = om::rptrlink::settings().positionOk();
                                        om::rptrlink::unlock();
                                        n = om::rptr::cliName(line, sizeof(line), g_rptr_set_text, shared);
                                        if (n == 0) {
                                            om::ui::noticeSet(shared ? "Not sent: 1-23 characters, no [ ] \\ : , ? *"
                                                                     : "Not sent: 1-31 characters, no [ ] \\ : , ? *",
                                                              3500);
                                        }
                                    } else if (row == (int)om::rptr::SetRow::Owner) {
                                        n = om::rptr::cliOwner(line, sizeof(line), g_rptr_set_text);
                                        if (n == 0) om::ui::noticeSet("Not sent: the owner info is too long", 3500);
                                    } else if (row == (int)om::rptr::SetRow::Position) {
                                        int32_t lat = 0, lon = 0;
                                        if (om::rptr::cliParseTypedPosition(g_rptr_set_text, &lat, &lon)) {
                                            n = om::rptr::cliPosition(line, sizeof(line), lat, lon);
                                        }
                                        if (n == 0) {
                                            om::ui::noticeSet("Not sent: type \"lat, lon\", e.g. 46.25, 14.50",
                                                              3500);
                                        }
                                    } else if (row == (int)om::rptr::SetRow::AdminPassword) {
                                        // S526 rE: `password <new>`; empty, spaces-only and >15 are refused
                                        // before a sheet is raised. The line stays in RAM and is never logged.
                                        n = om::rptr::cliPassword(line, sizeof(line), g_rptr_set_text);
                                        if (n == 0) {
                                            om::ui::noticeSet(
                                                "Not sent: 1-15 characters, and spaces only is not a password",
                                                3500);
                                        }
                                    } else if (om::rptr::setRowRangeText(row) != nullptr) {
                                        // S527 rB: ONE entry for every numeric text row; the builder parses
                                        // the draft and enforces upstream's range BEFORE anything is queued.
                                        n = om::rptr::buildSetLine(row, g_rptr_set_text, line, sizeof(line));
                                        if (n == 0) {
                                            char msg[96];
                                            snprintf(msg, sizeof(msg), "Not sent: must be %s",
                                                     om::rptr::setRowRangeText(row));
                                            om::ui::noticeSet(msg, 3500);
                                        }
                                    }
                                    if (n > 0) {
                                        g_rptr_set_edit = false;
                                        if (row == (int)om::rptr::SetRow::AdminPassword) {
                                            // The sheet's fixed words never contain the password or the line.
                                            snprintf(g_rptr_set_line, sizeof(g_rptr_set_line), "%s", line);
                                            g_rptr_set_line2[0] = '\0';
                                            snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                     "Change admin password?");
                                            snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                     "The repeater's admin password changes now. Keep the new one "
                                                     "somewhere safe.");
                                            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Change");
                                            g_confirm_danger = false;
                                            g_confirm_target = ConfirmTarget::RptrSetting;
                                            settings_frame.beginConfirm(row);   // opens on Cancel
                                            dirty = true;
                                        } else {
                                            // A Position change is TWO commands (`set lat` then `set lon`,
                                            // CommonCLI.cpp:557-563): the sheet names both (the joined line), the link
                                            // sends `set lat` and then `set lon`, the second only after the first OK.
                                            char        lat_line[48] = "";
                                            char        lon_line[48] = "";
                                            const char* second       = nullptr;
                                            if (row == (int)om::rptr::SetRow::Position) {
                                                int32_t la = 0, lo = 0;
                                                if (om::rptr::cliParseTypedPosition(g_rptr_set_text, &la, &lo) &&
                                                    om::rptr::cliLat(lat_line, sizeof(lat_line), la) > 0 &&
                                                    om::rptr::cliLon(lon_line, sizeof(lon_line), lo) > 0) {
                                                    second = lon_line;
                                                }
                                            }
                                            rptrConfirm(row, line, lat_line[0] != '\0' ? lat_line : nullptr, second,
                                                        false);
                                        }
                                    }
                                } else if (is_char && rptrAllowsKey(row, ev.args_keyboard.utf8, ch)) {
                                    // S556 C-B1: Name/Owner take the whole BSP UTF-8 sequence under their own
                                    // rules; Position, numeric rows and the Admin password stay ASCII. S526
                                    // rG: the insertion is AT THE CURSOR, under the field's own byte cap.
                                    if (om::text::insertTyped(te, ev.args_keyboard.utf8, ch, rptrRowMax(row))) {
                                        g_rptr_set_text_len = te.len;
                                        g_rptr_set_cursor   = te.cursor;
                                    }
                                }
                            } else if (k == tm::Key::Esc) {
                                // S529 round K: Esc cancels a pending Enter explicitly; the logout below also
                                // clears the link's one-row read state.
                                g_rptr_enter_pending = false;
                                g_rptr_enter_row     = -1;
                                g_rptr_mode = 0;
                                g_rptr_pw[0] = '\0';
                                g_rptr_pw_len = 0;
                                g_rptr_pw_cursor = 0;
                                g_rptr_set_focus = -1;
                                g_rptr_region_pick = false;   // S528 v113: no picker survives leaving the section
                                g_rptr_region_menu = false;
                                g_rptr_region_parent_pick = false;
                                g_rptr_region_name_edit = false;
                                g_rptr_set_edit  = false;
                                om::rptrlink::logout();
                                dirty = true;
                            } else if (k == tm::Key::Up || k == tm::Key::Down) {
                                const int step = k == tm::Key::Down ? 1 : -1;
                                const int before_focus = g_rptr_set_focus;
                                om::rptrlink::lock();
                                g_rptr_set_copy = om::rptrlink::settings();
                                om::rptrlink::unlock();
                                // S526 v105 (Claude; Filip: "when I scroll to the top of the RPTR mng list, this
                                // info page is seen"): Up from the first settings row goes back to -1, the stats.
                                // S528 v113: the core skips the region slots the current answers do not fill.
                                g_rptr_set_focus =
                                    om::rptr::settingsRowStep(g_rptr_set_copy, g_rptr_set_focus, step);
                                // S529 round K: a pending Enter belongs to the row it was pressed on. A real
                                // focus move drops it; a clamped arrow that stays on the row leaves it alone.
                                if (g_rptr_enter_pending && g_rptr_set_focus != before_focus) {
                                    g_rptr_enter_pending = false;
                                    g_rptr_enter_row     = -1;
                                }
                                // The TX power draft starts from the repeater's OWN value; unread stays unread
                                // (-1) until the first step, so the row cannot show a number nobody answered.
                                if (g_rptr_set_focus == (int)om::rptr::SetRow::TxPower) {
                                    g_rptr_set_tx = -1;
                                    om::rptrlink::lock();
                                    if (om::rptrlink::settings().txOk) g_rptr_set_tx = om::rptrlink::settings().tx;
                                    om::rptrlink::unlock();
                                }
                                dirty = true;
                            } else if ((k == tm::Key::Left || k == tm::Key::Right ||
                                        (is_char && (ch == '+' || ch == '-'))) &&
                                       g_rptr_set_focus == (int)om::rptr::SetRow::TxPower) {
                                const bool up = (k == tm::Key::Right) || (is_char && ch == '+');
                                if (g_rptr_set_tx < (int)om::rptr::kTxMin) g_rptr_set_tx = 14;   // nothing read yet
                                else g_rptr_set_tx += up ? 1 : -1;
                                if (g_rptr_set_tx < (int)om::rptr::kTxMin) g_rptr_set_tx = (int)om::rptr::kTxMin;
                                if (g_rptr_set_tx > (int)om::rptr::kTxMax) g_rptr_set_tx = (int)om::rptr::kTxMax;
                                dirty = true;
                            } else if (is_char && ch == 'r') {
                                // S529 round L (Filip's design): on the INFO page `r` is the status request only;
                                // on a settings ROW it reads THAT row only (Position's two lines). A row read is
                                // manual, so it never gets the login's one retry.
                                g_rptr_enter_pending = false;
                                g_rptr_enter_row     = -1;
                                if (g_rptr_set_focus >= 0) {
                                    const int row = g_rptr_set_focus;
                                    // The REGIONS heading's own "read" is the four-line region pass, exactly as
                                    // Enter on it; every other row uses its own `get` line.
                                    const bool ok = om::rptr::setRowIsRegionHeading(row)
                                                        ? om::rptrlink::regionsReadStart()
                                                        : om::rptrlink::settingsReadRow(row);
                                    if (!ok) {
                                        if (om::rptr::setRowReadCmd(row) == nullptr)
                                            om::ui::noticeSet("Not read: this row has no read line", 3000);
                                        else
                                            om::ui::noticeSet("Not read: a line is still waiting for its answer",
                                                              3500);
                                    }
                                } else if (om::rptrlink::statusRequest()) {
                                    g_rptr_status_ms = (uint32_t)(esp_timer_get_time() / 1000);
                                } else {
                                    om::ui::noticeSet("Status request not sent", 3000);
                                }
                                dirty = true;
                            } else if (is_char && ch == 'a') {
                                // S529 round L: `a` is the status request AND all 23 lines (plus the region
                                // read, exactly as the old full `r`). It is free in this view; the menu's
                                // advert `a` and the Nodes page's `a` are untouched.
                                g_rptr_enter_pending = false;
                                g_rptr_enter_row     = -1;
                                if (om::rptrlink::statusRequest()) {
                                    g_rptr_status_ms = (uint32_t)(esp_timer_get_time() / 1000);
                                } else {
                                    om::ui::noticeSet("Status request not sent", 3000);
                                }
                                if (!om::rptrlink::settingsReadStart(true))
                                    om::ui::noticeSet("Not read: the repeater is not logged in", 3000);
                                dirty = true;
                            } else if (k == tm::Key::Enter && g_rptr_set_focus >= 0) {
                                // S529 round K: ONE body for the finger and the automatic replay.
                                rptrEnterRow(g_rptr_set_focus);
                            }
                        }
                    }
                } else if (page_now == tm::Page::Settings) {
                    // EST-445: the frame + General. core/settings.h decides; this branch only feeds it the
                    // keys and performs the row actions against the real stores.
                    // S516/EST-478: the diamond is Settings' OWN key (page_for_symbol maps it here), so it
                    // is handled as SetKey::Settings below instead of being passed back to the router: inside
                    // a sub-page it returns to the root, at the root it changes nothing. Every OTHER page key
                    // still routes away.
                    const bool own_settings_key = tm::is_settings_key(k);
                    // S556 C-B6: while a confirm sheet is open it owns every key, page keys included; other
                    // page keys still route away only when no sheet is up.
                    if (tm::is_symbol(k) && !own_settings_key && !settings_frame.confirmOpen()) {
                        handled = false;   // the core's page route still wins on another page key
                    } else {
                        handled = true;
                        const bool is_char = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                        const char ch      = is_char ? (char)ev.args_keyboard.ascii : '\0';

                        // S514/EST-451: '+' (and '=' where '+' needs Shift) raises the Volume row by ten,
                        // '-' lowers it. The store and the audio are the shell's, so the key is decided here,
                        // before the frame; it is swallowed even at a clamp. Enter keeps the frame's cycle.
                        // S525 r6: the Screen brightness row uses the same +/- keys AND Left/Right as a
                        // stepper (Left = darker, Right = brighter), swallowed while that row is focused,
                        // so its steps never switch the Settings tab.
                        bool row_key = false;
                        const bool step_char = is_char && (ch == '+' || ch == '=' || ch == '-');
                        const bool arrow_key = (k == tm::Key::Left || k == tm::Key::Right);
                        if ((step_char || arrow_key) && settings_frame.tab == tm::kSettingsGeneralTab &&
                            !settings_frame.confirmOpen() && !settings_frame.subPage() &&
                            g_radio_pick_kind == RadioPickKind::None) {
                            int vn = 0;
                            const tm::SettingsSection* vs = settingsSectionsForTab(settings_frame.tab, &vn);
                            const tm::SettingRow* vr = tm::settingsRowAt(vs, vn, settings_frame.focus);
                            if (vr != nullptr && vr->id == kSetRowSoundVolume && step_char) {
                                adjustSoundVolume(ch == '-' ? -10 : 10);
                                row_key = true;
                                dirty   = true;
                            } else if (vr != nullptr && vr->id == kSetRowScreenBright) {
                                const int dir = step_char ? (ch == '-' ? -1 : 1) : (k == tm::Key::Left ? -1 : 1);
                                adjustScreenBright(dir * tm::bright::kStep);
                                row_key = true;
                                dirty   = true;
                            } else if (vr != nullptr && vr->id == kSetRowTxPower) {
                                // S534: TX power is a stepper too (-9..22 dBm), with the same keys; no tab
                                // switch while it is focused.
                                const int dir = step_char ? (ch == '-' ? -1 : 1) : (k == tm::Key::Left ? -1 : 1);
                                adjustTxPower(dir);
                                row_key = true;
                                dirty   = true;
                            }
                        }

                        if (row_key) {
                            // Handled above: the focused row did not move.
                        } else if (g_radio_pick_kind != RadioPickKind::None) {
                            // S535 U: the ONE picker owns every key while it is up. Up/Down move, Enter
                            // picks, Esc closes unchanged. A custom bandwidth's extra row only closes.
                            if (k == tm::Key::Up || k == tm::Key::Down) {
                                const int dir = (k == tm::Key::Down) ? 1 : -1;
                                int f = g_radio_pick_focus + dir;
                                if (f < 0) f = 0;
                                if (f >= g_radio_pick_count) f = g_radio_pick_count > 0 ? g_radio_pick_count - 1 : 0;
                                g_radio_pick_focus = f;
                                constexpr int kPickerRowH = 28;
                                constexpr int kPickerBodyH = 286;
                                if (g_radio_pick_focus * kPickerRowH < g_radio_pick_scroll)
                                    g_radio_pick_scroll = g_radio_pick_focus * kPickerRowH;
                                if ((g_radio_pick_focus + 1) * kPickerRowH >
                                    g_radio_pick_scroll + kPickerBodyH)
                                    g_radio_pick_scroll =
                                        (g_radio_pick_focus + 1) * kPickerRowH - kPickerBodyH;
                                dirty = true;
                            } else if (k == tm::Key::Esc) {
                                g_radio_pick_kind = RadioPickKind::None;
                                dirty = true;
                            } else if (k == tm::Key::Enter && g_radio_pick_focus >= 0 &&
                                       g_radio_pick_focus < g_radio_pick_count) {
                                const tm::SettingRow& prow = g_radio_pick_rows[g_radio_pick_focus];
                                if (isGpsPick(g_radio_pick_kind)) {
                                    // S535 round V: the SAME pop-up, applied through gps_link's NVS setters.
                                    const bool ok = gpsPickApply(g_radio_pick_kind, (int)prow.id);
                                    if (!ok) {
                                        om::ui::noticeSet(g_radio_pick_kind == RadioPickKind::GpsRx ||
                                                                  g_radio_pick_kind == RadioPickKind::GpsTx
                                                              ? "RX and TX must be different pins"
                                                              : "GPS setting not saved",
                                                          3000);
                                    }
                                    g_radio_pick_kind = RadioPickKind::None;
                                } else if (prow.id != kRadioPickCustomId) {
                                    int pn = 0;
                                    const tm::RadioPickItem* pitems =
                                        tm::radioPickItems(radioPickFromKind(g_radio_pick_kind), &pn);
                                    if (prow.id < (uint16_t)pn) {
                                        const int value = pitems[prow.id].value;
                                        if (g_radio_pick_kind == RadioPickKind::Bandwidth) {
                                            g_radio_staged.bw_set = true;
                                            g_radio_staged.bw_khz = (uint16_t)value;
                                            g_radio_pick_kind = RadioPickKind::None;
                                        } else if (g_radio_pick_kind == RadioPickKind::Spreading) {
                                            g_radio_staged.sf_set = true;
                                            g_radio_staged.sf = (uint8_t)value;
                                            g_radio_pick_kind = RadioPickKind::None;
                                        } else if (g_radio_pick_kind == RadioPickKind::Coding) {
                                            g_radio_staged.cr_set = true;
                                            g_radio_staged.cr = (uint8_t)value;
                                            g_radio_pick_kind = RadioPickKind::None;
                                        } else if (g_radio_pick_kind == RadioPickKind::TxPower) {
                                            if (om::radiosettings::setTxPower(value))
                                                om::ui::noticeSet("TX power changed", 3000);
                                            else
                                                om::ui::noticeSet("TX power not saved", 3000);
                                            g_radio_pick_kind = RadioPickKind::None;
                                        } else if (g_radio_pick_kind == RadioPickKind::PathHash) {
                                            if (om::radiosettings::setPathHash((uint8_t)value))
                                                om::ui::noticeSet("Path hash changed", 3000);
                                            else
                                                om::ui::noticeSet("Path hash not saved", 3000);
                                            g_radio_pick_kind = RadioPickKind::None;
                                        }
                                    }
                                } else {
                                    g_radio_pick_kind = RadioPickKind::None;
                                }
                                dirty = true;
                            }
                            dirty = true;
                        } else if (settings_frame.confirmOpen()) {
                            // The shared sheet owns every key: it opens on Cancel (S515/EST-467), Left/Right
                            // move its focus, Enter chooses the focused button and Esc always cancels. Every
                            // other key is swallowed so a held arrow cannot move the page behind the question.
                            const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                                   : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                                   : (k == tm::Key::Left) ? tm::SetKey::Left
                                                   : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                         : tm::SetKey::None;
                            const tm::SettingsKeyResult r =
                                tm::settingsKey(settings_frame, sk, nullptr, 0);
                            if (r.event == tm::SettingsEvent::ConfirmApplied) {
                                // S514/EST-446: the ONE sheet serves the name, the channel removal and the
                                // key display. The target was set where the sheet was raised; Cancel never
                                // reaches this branch, so it changes nothing on any of the three paths.
                                if (g_confirm_target == ConfirmTarget::RemoveChannel) {
                                    if (g_confirm_channel >= 0 &&
                                        om::mc::channelsRemove((size_t)g_confirm_channel)) {
                                        om::ui::noticeSet("Channel removed; its history stays", 3000);
                                    } else {
                                        om::ui::noticeSet("Channel not removed", 3000);
                                    }
                                    closeChatPage();
                                } else if (g_confirm_target == ConfirmTarget::RemoveSavedRegion) {
                                    // S552-H: remove the name from the saved list only; channels using it keep
                                    // their scope. Refresh the scope page so the row and focus update.
                                    if (om::regions::remove(g_confirm_region)) {
                                        char msg[80];
                                        snprintf(msg, sizeof(msg), "Removed #%s from saved regions",
                                                 g_confirm_region);
                                        om::ui::noticeSet(msg, 3000);
                                    } else {
                                        om::ui::noticeSet("Saved region not removed", 3000);
                                    }
                                    g_confirm_region[0] = '\0';
                                    if (g_chat_sub == ChatSub::Scope) refreshChatScopeFocus();
                                } else if (g_confirm_target == ConfirmTarget::ShowKey) {
                                    uint8_t key[meshcore::kKeyBytes];
                                    if (g_confirm_channel >= 0 &&
                                        om::mc::channelsKeyCopy((size_t)g_confirm_channel, key) &&
                                        meshcore::channelKeyToBase64(key, g_chat_show_key,
                                                                     sizeof(g_chat_show_key))) {
                                        g_chat_sub   = ChatSub::KeyShown;
                                        g_chat_field = ChatField::None;
                                        openChatList(ChatSub::KeyShown);
                                        ESP_LOGI(TAG, "settings: channel key shown on screen");
                                    } else {
                                        om::ui::noticeSet("Key not available", 3000);
                                    }
                                } else if (g_confirm_target == ConfirmTarget::RemoveContact) {
                                    // S514/EST-447: remove ONE contact from RAM; contactsPersistTick() below
                                    // rewrites the mcct blob on this pass. Its DM logs are not touched.
                                    if (g_confirm_contact >= 0 &&
                                        om::mc::contactsRemove((size_t)g_confirm_contact)) {
                                        om::ui::noticeSet("Contact removed; its DM history stays", 3000);
                                    } else {
                                        om::ui::noticeSet("Contact not removed", 3000);
                                    }
                                    closeNodesPage();
                                } else if (g_confirm_target == ConfirmTarget::RemoveFromRadio) {
                                    // S515/EST-467: the Settings › NODES list is the RADIO list. Take the node
                                    // out of the radio only; the row (and its SD copy) stays.
                                    uint8_t pub[32];
                                    memcpy(pub, g_confirm_pub, sizeof(pub));
                                    if (om::mc::nodeRemoveFromRadio(pub) == om::mc::RadioResult::Ok) {
                                        om::ui::noticeSet(om::ui::nodeRemovedFromRadioNotice(), 3000);
                                    } else {
                                        om::ui::noticeSet("Not in the radio; nothing changed", 3000);
                                    }
                                    closeNodesPage();
                                } else if (g_confirm_target == ConfirmTarget::ForgetRptr) {
                                    // S529 H7: only say it happened when NVS actually committed.
                                    if (om::rptrlink::forgetAllPasswords())
                                        om::ui::noticeSet("Remembered passwords forgotten", 3000);
                                    else
                                        om::ui::noticeSet("Passwords not forgotten: storage error", 3000);
                                } else if (g_confirm_target == ConfirmTarget::ClearContacts) {
                                    const size_t removed = om::mc::contactsClear();
                                    if (removed > 0)
                                        om::ui::noticeSet("All contacts removed; their DM history stays", 3000);
                                    else
                                        om::ui::noticeSet("No contacts to clear", 3000);
                                    // This sheet was raised at the ROOT (the Clear row), so there is no
                                    // sub-page to close; closing one would restore a stale root focus.
                                    if (settings_frame.subPage()) closeNodesPage();
                                } else if (g_confirm_target == ConfirmTarget::ClearRadio) {
                                    const size_t moved = om::mc::nodeClearRadio();
                                    if (moved > 0)
                                        om::ui::noticeSet("Radio cleared; the SD card keeps every node", 3000);
                                    else
                                        om::ui::noticeSet("The radio is already empty", 3000);
                                } else if (g_confirm_target == ConfirmTarget::MyPosition) {
                                    // S526 rB: DOOR (a). "Pick on map" does not save the unseen last view; it
                                    // opens the Map in PICK MODE at My position (when set) or the normal start
                                    // view. Enter saves there; Esc leaves it unchanged; both return HERE.
                                    enterMapPick(true);
                                } else if (g_confirm_target == ConfirmTarget::MapPackOff) {
                                    // S534 round T: the switch is only reported once it really happened.
                                    // S535 T2 (F4): the notice names the REAL cause (still loading vs storage).
                                    const om::map::PackSwitch result =
                                        g_confirm_pack >= 0 ? om::maplink::setPackEnabled(g_confirm_pack, false)
                                                            : om::map::PackSwitch::Storage;
                                    if (result == om::map::PackSwitch::Ok) {
                                        om::ui::noticeSet("Map pack switched off", 3000);
                                    } else {
                                        om::ui::noticeSet(om::map::packSwitchNotice(result), 3000);
                                    }
                                    g_confirm_pack = -1;
                                } else if (g_confirm_target == ConfirmTarget::RadioPreset) {
                                    // S534: the confirmed preset is now written and the radio task pushes it
                                    // on its next loop. Return to the RADIO section at the row we came from.
                                    if (g_radio_pending_preset >= 0 && om::radiosettings::setPreset(g_radio_pending_preset)) {
                                        g_radio_staged.clear();   // S535 U: a preset supersedes staged edits
                                        om::ui::noticeSet("Radio preset changed", 3000);
                                    } else {
                                        om::ui::noticeSet("Radio preset not changed: storage error", 3000);
                                    }
                                    g_radio_pending_preset = -1;
                                    if (settings_frame.subPage()) settings_frame.closeSubPage();
                                    g_radio_sub = RadioSub::None;
                                } else if (g_confirm_target == ConfirmTarget::RadioApply) {
                                    // S535 U: ALL staged values at once, through the existing apply path:
                                    // one NVS write set and one push to the radio task.
                                    const tm::RadioPlan p = radioShownPlan();
                                    if (om::radiosettings::setPlan(p)) {
                                        g_radio_staged.clear();
                                        g_radio_pick_kind = RadioPickKind::None;
                                        int an = 0;
                                        const tm::SettingsSection* as =
                                            settingsSectionsForTab(settings_frame.tab, &an);
                                        settings_frame.focusSection(as, an, 5);   // back to RADIO
                                        om::ui::noticeSet("Radio settings applied", 3000);
                                    } else {
                                        om::ui::noticeSet("Radio settings not applied: storage error", 3000);
                                    }
                                } else if (om::mc::setNodeName(settings_pending_name)) {
                                    om::ui::noticeSet("Node name saved", 3000);
                                    ESP_LOGI(TAG, "settings: node name saved");
                                } else {
                                    om::ui::noticeSet("Name not saved", 3000);
                                }
                            } else if (r.event == tm::SettingsEvent::ConfirmAltApplied) {
                                // S525 r4: the third button. Only My position has one ("Clear").
                                if (g_confirm_target == ConfirmTarget::MyPosition) {
                                    if (om::maplink::clearMyPosition())
                                        om::ui::noticeSet("My position cleared", 3000);
                                    else
                                        om::ui::noticeSet("My position not saved", 3000);
                                }
                            } else if (r.event == tm::SettingsEvent::ConfirmCancelled) {
                                ESP_LOGI(TAG, "settings: change cancelled; the old value stays");
                            }
                            dirty = true;
                        } else if (settings_frame.subPage() && g_radio_freq_edit) {
                            // S535 U: the shared text field on Frequency. Enter stages a legal value;
                            // Esc (or the diamond) cancels without changing anything.
                            if (own_settings_key || k == tm::Key::Esc) {
                                g_radio_freq_edit = false;
                                settings_frame.closeSubPage();
                                dirty = true;
                            } else if (k == tm::Key::Backspace) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (om::text::backspace(de)) {
                                    settings_draft_len    = de.len;
                                    settings_draft_cursor = de.cursor;
                                }
                                dirty = true;
                            } else if (k == tm::Key::Left || k == tm::Key::Right ||
                                       k == tm::Key::Home || k == tm::Key::End) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (k == tm::Key::Left) om::text::left(de);
                                else if (k == tm::Key::Right) om::text::right(de);
                                else if (k == tm::Key::Home) om::text::home(de);
                                else om::text::end(de);
                                settings_draft_cursor = de.cursor;
                                dirty = true;
                            } else if (k == tm::Key::Enter) {
                                uint32_t hz = 0;
                                bool w915 = false;
                                if (tm::radioFrequencyFromText(settings_draft, &hz, &w915) ==
                                    tm::RadioFreqParse::Ok) {
                                    g_radio_staged.freq_set = true;
                                    g_radio_staged.freq_hz  = hz;
                                    g_radio_freq_edit       = false;
                                    settings_frame.closeSubPage();
                                    om::ui::noticeClear();
                                } else {
                                    // Both a bad draft and an out-of-range value are refused with the
                                    // ticket's own words; nothing is staged.
                                    om::ui::noticeSet("Frequency must be 863-870 or 902-928 MHz", 3500);
                                }
                                dirty = true;
                            } else if (is_char) {
                                // S556 C-B1: the frequency field is ASCII digits and one '.', so a non-ASCII
                                // base-key combination is refused instead of inserting its base digit.
                                const char ac = typedAsciiKey(ev.args_keyboard.utf8, ch);
                                if (ac != '\0' && tm::radioFrequencyDraftAccepts(settings_draft, ac)) {
                                    om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                      settings_draft_cursor};
                                    if (om::text::insertChar(de, ac, 10)) {
                                        settings_draft_len    = de.len;
                                        settings_draft_cursor = de.cursor;
                                    }
                                    dirty = true;
                                }
                            }
                        } else if (settings_frame.subPage() && g_chat_field != ChatField::None) {
                            // A chat TEXT page: the shared field, with THAT page's character rules. Esc goes
                            // back to the list it was opened from, or closes the page when there is none.
                            // S516/EST-478: the diamond is the page's own key, so it goes all the way back to
                            // the Settings root (a typed comma is TEXT here and never a key).
                            if (own_settings_key) {
                                closeChatPage();
                                dirty = true;
                            } else if (k == tm::Key::Super) {
                                // S529 M4: our own node name and both channel-name pages take an emoji; the
                                // tag, the base64 key and the region name do not. One decision, one notice.
                                emojiTryOpen();   // handled is already true on this page branch
                                dirty   = true;
                            } else if (k == tm::Key::Esc) {
                                if (g_chat_sub != ChatSub::None)
                                    g_chat_field = ChatField::None;
                                else
                                    closeChatPage();
                                dirty = true;
                            } else if (k == tm::Key::Backspace) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (om::text::backspace(de)) {
                                    settings_draft_len    = de.len;
                                    settings_draft_cursor = de.cursor;
                                }
                                dirty = true;
                            } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                                       k == tm::Key::End) {
                                om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                  settings_draft_cursor};
                                if (k == tm::Key::Left) om::text::left(de);
                                else if (k == tm::Key::Right) om::text::right(de);
                                else if (k == tm::Key::Home) om::text::home(de);
                                else om::text::end(de);
                                settings_draft_cursor = de.cursor;
                                dirty = true;
                            } else if (k == tm::Key::Enter) {
                                applyChatField();
                                dirty = true;
                            } else if (is_char) {
                                // S556 C-B1: the whole BSP UTF-8 sequence under this field's own rule and
                                // byte cap (node/channel/tag/region take UTF-8; Base64 stays ASCII).
                                const char* ins = ev.args_keyboard.utf8;
                                if (fieldAllowsText(g_chat_field, ins, ch)) {
                                    om::text::Edit de{settings_draft, sizeof(settings_draft), settings_draft_len,
                                                      settings_draft_cursor};
                                    if (om::text::insertTyped(de, ins, ch, fieldMax(g_chat_field))) {
                                        settings_draft_len    = de.len;
                                        settings_draft_cursor = de.cursor;
                                    }
                                }
                                dirty = true;
                            }
                        } else if (settings_frame.subPage() && g_sound_sub) {
                            // S514/EST-450: the event's picker. Up/Down/Enter/Esc use the SAME list
                            // arithmetic as every other sub-page; the choice is the part only this page
                            // has: the first Enter PLAYS the focused sound, the second Enter on that same
                            // row chooses it. Off is chosen on the first Enter (nothing to preview).
                            tm::SetKey sk = tm::SetKey::None;
                            if (k == tm::Key::Up) sk = tm::SetKey::Up;
                            else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                            else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                            else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                            else if (own_settings_key) sk = tm::SetKey::Settings;

                            int sn = 0;
                            const tm::SettingsSection* ss = soundSubSections(&sn);
                            const tm::SettingsKeyResult r =
                                tm::settingsSubPageKey(settings_frame, sk, ss, sn, &g_sound_sub_focus,
                                                       &g_sound_sub_scroll,
                                                       om::ui::kSetSubBodyH);
                            const tm::soundcfg::Event ev =
                                (tm::soundcfg::Event)g_sound_event;
                            if (r.event == tm::SettingsEvent::CloseSubPage) {
                                g_sound_sub        = false;
                                g_sound_preview_id = kNoSoundPreview;
                                g_sound_preview_row = -1;
                            } else if (r.event == tm::SettingsEvent::FocusMoved) {
                                // A preview belongs to the row it was played on. A clamped Up/Down at
                                // the end reports the same row, so that case keeps the pending choice.
                                if (r.row != g_sound_preview_row) {
                                    g_sound_preview_id  = kNoSoundPreview;
                                    g_sound_preview_row = -1;
                                }
                            } else if (r.event == tm::SettingsEvent::ActionRow) {
                                const tm::SettingRow* pick = tm::settingsRowAt(ss, sn, r.row);
                                if (pick != nullptr) {
                                    const uint8_t id =
                                        pick->id == kSoundPickOffId
                                            ? om::sound::kSoundOff
                                            : (uint8_t)pick->id;
                                    const bool second = (id != om::sound::kSoundOff &&
                                                         id == g_sound_preview_id &&
                                                         r.row == g_sound_preview_row);
                                    if (id == om::sound::kSoundOff || second) {
                                        if (!om::soundstore::setChoice(ev, id)) {
                                            // Keep the picker open so the choice can be tried again.
                                            om::ui::noticeSet("Sound not saved", 3000);
                                        } else {
                                            ESP_LOGI(TAG, "settings: %s sound -> %s",
                                                     tm::soundcfg::eventKey(ev),
                                                     tm::soundcfg::choiceName(id));
                                            g_sound_sub         = false;
                                            g_sound_preview_id  = kNoSoundPreview;
                                            g_sound_preview_row = -1;
                                            // The frame is still at depth 1; close it so the draw returns
                                            // to the SOUND section at the same focus/scroll it was opened
                                            // from.
                                            settings_frame.closeSubPage();
                                        }
                                    } else {
                                        g_sound_preview_id  = id;
                                        g_sound_preview_row = r.row;
                                        if (!om::audioout::preview(id)) {
                                            om::ui::noticeSet(
                                                om::soundstore::settings().master
                                                    ? "Sound not available"
                                                    : "Sound is Off",
                                                3000);
                                        }
                                    }
                                }
                            }
                            dirty = true;
                        } else if (settings_frame.subPage() && g_radio_sub != RadioSub::None) {
                            // S534: the preset / time-zone picker. Same list arithmetic as every sub-page.
                            // A preset's Enter raises the shared sheet (Cancel focused); a time zone applies
                            // at once (no destructive change) and closes the list.
                            tm::SetKey sk = tm::SetKey::None;
                            if (k == tm::Key::Up) sk = tm::SetKey::Up;
                            else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                            else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                            else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                            else if (own_settings_key) sk = tm::SetKey::Settings;

                            int sn = 0;
                            const tm::SettingsSection* ss = (g_radio_sub == RadioSub::Preset)
                                                                ? radioPresetSections(&sn)
                                                                : radioTimeZoneSections(&sn);
                            const tm::SettingsKeyResult r =
                                tm::settingsSubPageKey(settings_frame, sk, ss, sn, &g_radio_sub_focus,
                                                       &g_radio_sub_scroll, om::ui::kSetSubBodyH);
                            if (r.event == tm::SettingsEvent::CloseSubPage) {
                                g_radio_sub = RadioSub::None;
                            } else if (r.event == tm::SettingsEvent::ActionRow) {
                                const tm::SettingRow* row = tm::settingsRowAt(ss, sn, r.row);
                                if (row != nullptr && g_radio_sub == RadioSub::Preset) {
                                    if (tm::radioPresetIndexValid((int)row->id)) {
                                        g_radio_pending_preset = (int)row->id;
                                        snprintf(g_confirm_title, sizeof(g_confirm_title), "Change radio to %.30s?",
                                                 tm::kRadioPresets[g_radio_pending_preset].title);
                                        snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                 "A node on a different preset than the mesh hears nothing. Use "
                                                 "only the preset for your region and your radio's band.");
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Change");
                                        g_confirm_danger = false;
                                        g_confirm_target = ConfirmTarget::RadioPreset;
                                        settings_frame.beginConfirm(r.row);   // opens on Cancel
                                    }
                                } else if (row != nullptr && g_radio_sub == RadioSub::TimeZone) {
                                    if (om::radiosettings::setTimeZoneIndex((int)row->id)) {
                                        om::ui::noticeSet("Time zone changed", 3000);
                                        settings_frame.closeSubPage();
                                        g_radio_sub = RadioSub::None;
                                    } else {
                                        om::ui::noticeSet("Time zone not saved", 3000);
                                    }
                                }
                            }
                            dirty = true;
                        } else if (settings_frame.subPage() && g_nodes_list) {
                            // S514/EST-447: the Remove-a-contact list. Same row arithmetic as every other list
                            // sub-page; Enter on a contact raises the shared sheet (nodesSubAction), Esc closes.
                            tm::SetKey sk = tm::SetKey::None;
                            if (k == tm::Key::Up) sk = tm::SetKey::Up;
                            else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                            else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                            else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                            else if (own_settings_key) sk = tm::SetKey::Settings;

                            int sn = 0;
                            const tm::SettingsSection* ss = nodesSubSections(&sn);
                            const tm::SettingsKeyResult r =
                                tm::settingsSubPageKey(settings_frame, sk, ss, sn, &g_nodes_sub_focus,
                                                       &g_nodes_sub_scroll,
                                                       om::ui::kSetSubBodyH);
                            if (r.event == tm::SettingsEvent::CloseSubPage) {
                                closeNodesPage();
                            } else if (r.event == tm::SettingsEvent::ActionRow) {
                                const tm::SettingRow* row = tm::settingsRowAt(ss, sn, r.row);
                                if (row != nullptr) nodesSubAction(row->id);
                            }
                            dirty = true;
                        } else if (settings_frame.subPage() && g_chat_sub != ChatSub::None) {
                            // A chat LIST page (channel / scope / add-by-key): the frame's own row arithmetic
                            // through settingsSubPageKey, and the same event vocabulary as the root.
                            int sn = 0;
                            const tm::SettingsSection* ss = chatSubSections(&sn);
                            if (k == tm::Key::Backspace && g_chat_sub == ChatSub::Scope) {
                                // S552-H: Backspace on a saved region row asks once through the one confirm
                                // sheet; Cancel is focused first and only the saved list changes.
                                const tm::SettingRow* row = tm::settingsRowAt(ss, sn, g_chat_sub_focus);
                                if (row != nullptr && row->id >= kChatSubScopeSavedBase &&
                                    row->id < kChatSubScopeSavedBase + meshcore::kRegionListMax) {
                                    const int idx = (int)row->id - (int)kChatSubScopeSavedBase;
                                    const meshcore::RegionList& saved = om::regions::list();
                                    if (idx < saved.count) {
                                        snprintf(g_confirm_region, sizeof(g_confirm_region), "%s",
                                                 saved.name[idx]);
                                        g_confirm_target = ConfirmTarget::RemoveSavedRegion;
                                        snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                 "Remove saved region");
                                        snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                 "Remove #%.30s from saved regions? Channels using it keep their setting.",
                                                 g_confirm_region);
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Remove");
                                        g_confirm_danger = false;
                                        settings_frame.beginConfirm(g_chat_sub_focus);   // Cancel focused first
                                    }
                                }
                                dirty = true;
                            } else {
                                tm::SetKey sk = tm::SetKey::None;
                                if (k == tm::Key::Up) sk = tm::SetKey::Up;
                                else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                                else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                                else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                                else if (own_settings_key) sk = tm::SetKey::Settings;

                                const tm::SettingsKeyResult r =
                                    tm::settingsSubPageKey(settings_frame, sk, ss, sn, &g_chat_sub_focus,
                                                           &g_chat_sub_scroll,
                                                           om::ui::kSetSubBodyH);
                                if (r.event == tm::SettingsEvent::CloseSubPage) {
                                    closeChatPage();
                                } else if (r.event == tm::SettingsEvent::OpenSubPage ||
                                           r.event == tm::SettingsEvent::ActionRow) {
                                    const tm::SettingRow* row = tm::settingsRowAt(ss, sn, r.row);
                                    if (row != nullptr) chatSubAction(row->id);
                                }
                                dirty = true;
                            }
                        } else if (settings_frame.subPage() && g_keys_help_sub) {
                            // S552 K8: the Keys & shortcuts list scrolls with the same sub-page arithmetic.
                            // Esc closes it; when '?' opened it from another page, Esc returns there.
                            tm::SetKey sk = tm::SetKey::None;
                            if (k == tm::Key::Up) sk = tm::SetKey::Up;
                            else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                            else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                            else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                            else if (own_settings_key) sk = tm::SetKey::Settings;

                            int sn = 0;
                            const tm::SettingsSection* ss = keysHelpSections(&sn);
                            const tm::SettingsKeyResult r =
                                tm::settingsSubPageKey(settings_frame, sk, ss, sn, &g_keys_help_focus,
                                                       &g_keys_help_scroll, om::ui::kSetSubBodyH);
                            if (r.event == tm::SettingsEvent::CloseSubPage) {
                                g_keys_help_sub = false;
                                if (g_keys_help_from_shortcut) {
                                    g_keys_help_from_shortcut = false;
                                    const tm::Page back = g_keys_help_return;
                                    if (back != tm::Page::Settings && back != tm::Page::Count)
                                        core.goPage(back);
                                }
                            }
                            dirty = true;
                        } else if (settings_frame.subPage()) {
                            // Defensive: a sub-page whose own state is not one of the known ones. The own
                            // key still returns to the Settings root; any other key is swallowed there.
                            if (own_settings_key) {
                                settings_frame.closeSubPage();
                                g_keys_help_sub    = false;
                                g_sound_sub        = false;
                                g_nodes_list       = false;
                                g_chat_sub         = ChatSub::None;
                                g_chat_field       = ChatField::None;
                                g_chat_channel     = -1;
                                settings_draft[0]  = '\0';
                                settings_draft_len = 0;
                                settings_draft_cursor = 0;
                                dirty              = true;
                            }
                        } else {
                            tm::SetKey sk = tm::SetKey::None;
                            if (k == tm::Key::Up) sk = tm::SetKey::Up;
                            else if (k == tm::Key::Down) sk = tm::SetKey::Down;
                            else if (k == tm::Key::Left) sk = tm::SetKey::Left;
                            else if (k == tm::Key::Right) sk = tm::SetKey::Right;
                            else if (k == tm::Key::Enter) sk = tm::SetKey::Enter;
                            else if (k == tm::Key::Esc) sk = tm::SetKey::Esc;
                            else if (own_settings_key) sk = tm::SetKey::Settings;

                            int ns = 0;
                            const tm::SettingsSection* secs = settingsSectionsForTab(settings_frame.tab, &ns);
                            settings_frame.setTabRunning(settingsTabRunning(settings_frame.tab));
                            const tm::SettingsKeyResult r = tm::settingsKey(settings_frame, sk, secs, ns);
                            const tm::SettingRow* row = tm::settingsRowAt(secs, ns, r.row);
                            switch (r.event) {
                                case tm::SettingsEvent::TabChanged: {
                                    // The NEW tab's sections, then its first row and the running state of
                                    // its owner (a LATER app is stopped, so its actions say so).
                                    refreshSettingsTabs();
                                    secs = settingsSectionsForTab(settings_frame.tab, &ns);
                                    settings_frame.setTabRunning(settingsTabRunning(settings_frame.tab));
                                    settings_frame.focusFirst(secs, ns);
                                    break;
                                }
                                case tm::SettingsEvent::OpenSubPage:
                                    if (row != nullptr && row->id == kNodesRowRemove) {
                                        // S514/EST-447: the Remove-a-contact list sub-page.
                                        openNodesPage();
                                    } else if (row != nullptr && row->id >= kChatRowChannelBase) {
                                        g_chat_channel = row->id - kChatRowChannelBase;
                                        fillStoredScope(g_chat_channel);
                                        openChatList(ChatSub::Channel);
                                    } else if (row != nullptr && row->id == kChatRowAddTag) {
                                        g_chat_add_name[0] = '\0';
                                        g_chat_add_key[0]  = '\0';
                                        g_chat_sub         = ChatSub::None;
                                        openChatFieldPage(ChatField::Tag, "", "Add hashtag");
                                    } else if (row != nullptr && row->id == kChatRowAddKey) {
                                        g_chat_add_name[0] = '\0';
                                        g_chat_add_key[0]  = '\0';
                                        openChatList(ChatSub::AddKey);
                                    } else if (row != nullptr && row->id == kSetRowName) {
                                        // S526 rG: the Name row opens the SAME text page as the chat fields;
                                        // Enter there raises the confirm sheet (applyChatField NodeName).
                                        g_confirm_channel = -1;
                                        openChatFieldPage(ChatField::NodeName, om::mc::nodeName(), "Node name");
                                    } else if (row != nullptr && row->id == kSetRowRadioPreset) {
                                        // S534: the 27-title preset list. The frame already opened the
                                        // sub-page; this fills its own focus/scroll.
                                        g_radio_sub = RadioSub::Preset;
                                        g_sound_sub = false;
                                        g_nodes_list = false;
                                        g_chat_sub  = ChatSub::None;
                                        g_chat_field = ChatField::None;
                                        int sn = 0;
                                        const tm::SettingsSection* ss = radioPresetSections(&sn);
                                        g_radio_sub_focus  = tm::settingsFirstFocusable(ss, sn);
                                        g_radio_sub_scroll = 0;
                                    } else if (row != nullptr && row->id == kSetRowTimeZone) {
                                        // S534: the 15-name time-zone list.
                                        g_radio_sub = RadioSub::TimeZone;
                                        g_sound_sub = false;
                                        g_nodes_list = false;
                                        g_chat_sub  = ChatSub::None;
                                        g_chat_field = ChatField::None;
                                        int sn = 0;
                                        const tm::SettingsSection* ss = radioTimeZoneSections(&sn);
                                        g_radio_sub_focus  = tm::settingsFirstFocusable(ss, sn);
                                        g_radio_sub_scroll = 0;
                                    } else if (row != nullptr && row->id == kSetRowKeysHelp) {
                                        // S552 K8: the static Keys & shortcuts manual (the frame has
                                        // already opened the sub-page).
                                        g_keys_help_sub           = true;
                                        g_keys_help_from_shortcut = false;
                                        g_sound_sub  = false;
                                        g_nodes_list = false;
                                        g_chat_sub   = ChatSub::None;
                                        g_chat_field = ChatField::None;
                                        g_chat_channel = -1;
                                        g_radio_sub  = RadioSub::None;
                                        g_radio_freq_edit = false;
                                        int sn = 0;
                                        const tm::SettingsSection* ss = keysHelpSections(&sn);
                                        g_keys_help_focus  = tm::settingsFirstFocusable(ss, sn);
                                        g_keys_help_scroll = 0;
                                    } else if (row != nullptr &&
                                               row->id >= kSetRowSoundEventBase &&
                                               row->id <
                                                   kSetRowSoundEventBase + tm::soundcfg::kEventCount) {
                                        // S514/EST-450: open this event's picker. The frame already
                                        // opened the sub-page; this fills its own focus/scroll and clears
                                        // any left-over preview from the previous event.
                                        g_sound_event      = (int)row->id - (int)kSetRowSoundEventBase;
                                        g_sound_sub        = true;
                                        g_nodes_list       = false;
                                        g_chat_sub         = ChatSub::None;
                                        g_chat_field       = ChatField::None;
                                        g_radio_sub        = RadioSub::None;   // S534
                                        g_sound_preview_id = kNoSoundPreview;
                                        g_sound_preview_row = -1;
                                        int sn = 0;
                                        const tm::SettingsSection* ss = soundSubSections(&sn);
                                        g_sound_sub_focus  = tm::settingsFirstFocusable(ss, sn);
                                        g_sound_sub_scroll = 0;
                                    }
                                    break;
                                case tm::SettingsEvent::ToggleValue:
                                case tm::SettingsEvent::CycleValue:
                                case tm::SettingsEvent::ActionRow:
                                    // The row carries its own handler for the plain changes (a toggle, a cycle).
                                    // Two rows need the SHEET or the map's own state, which live in this scope:
                                    // Clear all contacts raises the shared confirm, and a MAP start row
                                    // re-places the map so the next Map draw uses the new choice.
                                    // S535 U: the RADIO editor's row actions come first, so a TX power Enter
                                    // opens the picker (the +/- stepper still works off Enter).
                                    if (row != nullptr && row->id == kSetRowRadioFreq) {
                                        g_radio_freq_edit = true;
                                        g_radio_pick_kind = RadioPickKind::None;
                                        g_radio_sub       = RadioSub::None;
                                        g_sound_sub       = false;
                                        g_nodes_list      = false;
                                        g_chat_sub        = ChatSub::None;
                                        g_chat_field      = ChatField::None;
                                        char txt[20];
                                        tm::radioFrequencyText(radioShownPlan().freq_hz, txt, sizeof(txt));
                                        snprintf(settings_draft, sizeof(settings_draft), "%s", txt);
                                        settings_draft_len    = strlen(settings_draft);
                                        settings_draft_cursor = settings_draft_len;
                                        if (!settings_frame.subPage()) settings_frame.openSubPage();
                                    } else if (row != nullptr && radioPickKindForRow(row->id) != RadioPickKind::None) {
                                        openRadioPicker(radioPickKindForRow(row->id));
                                    } else if (row != nullptr && row->id == kSetRowRadioApply) {
                                        // One sheet for ALL staged values, Cancel focused; Apply runs the
                                        // existing plan write (one NVS set, one radio push).
                                        g_confirm_target = ConfirmTarget::RadioApply;
                                        snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                 "Apply radio settings?");
                                        tm::radioApplySheetText(om::radiosettings::plan(), g_radio_staged,
                                                                g_confirm_text, sizeof(g_confirm_text));
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Apply");
                                        g_confirm_danger = false;
                                        settings_frame.beginConfirm(r.row);   // opens on Cancel
                                    } else if (row != nullptr && row->id == kSetRowRadioDiscard) {
                                        g_radio_staged.clear();
                                        settings_frame.focusSection(secs, ns, 5);   // back to RADIO
                                        om::ui::noticeSet("Staged radio changes discarded", 3000);
                                    } else if (row != nullptr && row->id >= kMapRowPackBase &&
                                        row->id < kMapRowPackBase + om::map::kMaxMapPacks) {
                                        const int pi = (int)row->id - (int)kMapRowPackBase;
                                        om::map::PackInfo pp;
                                        if (om::maplink::packAt(pi, &pp) && pp.on) {
                                            g_confirm_pack = pi;
                                            snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                     "Switch off map pack");
                                            snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                     "Switch off map pack %s? Its tiles will not be drawn.",
                                                     pp.name);
                                            snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Switch off");
                                            g_confirm_danger = false;
                                            g_confirm_target = ConfirmTarget::MapPackOff;
                                            settings_frame.beginConfirm(r.row);   // opens on Cancel
                                        } else if (row->on_enter != nullptr) {
                                            row->on_enter(core, *row);
                                        }
                                    } else if (row != nullptr && row->id == kRptrRowForget) {
                                        // S514/EST-453: the shared confirm sheet; Cancel changes nothing.
                                        g_confirm_target = ConfirmTarget::ForgetRptr;
                                        snprintf(g_confirm_title, sizeof(g_confirm_title),
                                                 "Forget all passwords");
                                        snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                 "Forget every remembered repeater password? The repeaters "
                                                 "themselves are not changed.");
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Forget all");
                                        g_confirm_danger = true;
                                        settings_frame.beginConfirm(r.row);
                                    } else if (row != nullptr && row->id == kNodesRowClearRadio) {
                                        raiseClearRadio(r.row);
                                    } else if (row != nullptr && row->id == kNodesRowClear) {
                                        raiseClearContacts(r.row);
                                    } else if (row != nullptr && row->id == kMapRowMyPosition) {
                                        // S526 rB: the sheet is now DOOR (a). "Pick on map" opens the Map in
                                        // pick mode; "Clear" is the same optional third button as before.
                                        om::map::MyPosition cur;
                                        om::maplink::loadMyPosition(&cur);
                                        snprintf(g_confirm_title, sizeof(g_confirm_title), "My position");
                                        snprintf(g_confirm_text, sizeof(g_confirm_text),
                                                 "Move the crosshair on the map to your position. "
                                                 "Stored on this device only and never sent on the air.");
                                        snprintf(g_confirm_apply, sizeof(g_confirm_apply), "Pick on map");
                                        g_confirm_alt[0] = '\0';
                                        g_confirm_danger = false;
                                        g_confirm_target = ConfirmTarget::MyPosition;
                                        settings_frame.beginConfirm(r.row);
                                        if (cur.set) {
                                            snprintf(g_confirm_alt, sizeof(g_confirm_alt), "Clear");
                                            settings_frame.confirm_has_alt = true;
                                            // The shared sheet's safety rule (EST-467): it opens on CANCEL,
                                            // so a key pressed out of habit changes nothing.
                                            settings_frame.confirm_pick =
                                                (uint8_t)om::ui::kConfirmPickCancel;
                                        }
                                    } else if (row != nullptr && row->id == kChatRowMsgSize) {
                                        // S555: cycle the message size, live. On a REAL change the open chat
                                        // goes back to the newest message with no selection/menu/Info and the
                                        // wrap cache is dropped, so nothing jumps (core/chat_size's rule).
                                        const om::mc::MsgSize before = om::msgsizestore::value();
                                        row->on_enter(core, *row);
                                        const om::mc::ChatSizeReset rs =
                                            om::mc::chatSizeReset(before, om::msgsizestore::value());
                                        if (rs.reset_cache) g_chat_wrap_cache.clear();
                                        if (rs.reset_scroll) chat_scroll = 0;
                                        if (rs.reset_selection) chatCloseSelection();
                                        dirty = true;
                                    } else {
                                        if (row != nullptr && row->on_enter != nullptr)
                                            row->on_enter(core, *row);
                                        if (row != nullptr &&
                                            (row->id == kMapRowStartPos || row->id == kMapRowStartZoom)) {
                                            map_z2            = 2 * (int)om::maplink::mapStartZoom();
                                            map_wx           = -1;
                                            map_wy           = -1;
                                            map_view_changed = false;
                                        }
                                    }
                                    break;
                                case tm::SettingsEvent::NeedsRunning: {
                                    char msg[48];
                                    snprintf(msg, sizeof(msg), "%s is not running",
                                             tm::settingsTabLabel(settings_tabs, settings_tab_count,
                                                                  settings_frame.tab));
                                    om::ui::noticeSet(msg, 3000);
                                    break;
                                }
                                case tm::SettingsEvent::LeaveSettings: {
                                    // Esc at the root leaves Settings for the page it was opened from (the
                                    // Launcher if it was opened from the menu).
                                    const tm::Page back = settings_return_page;
                                    if (back == tm::Page::Settings || back == tm::Page::Count)
                                        core.goPage(tm::Page::Launcher);
                                    else
                                        core.goPage(back);
                                    break;
                                }
                                default:
                                    break;
                            }
                            dirty = true;
                        }
                    }
                } else if (page_now == tm::Page::Map) {
                    // S524 r5: the map is 600 px while the HEARD panel is open; mapDrawW() is the ONE helper that
                    // says so, shared with the page's own compose. Pan steps: plain = a quarter tile (64 px),
                    // Shift = x4, Ctrl = /8 (core/map_focus.h's mapPanStepPx, host-tested).
                    static_assert((int)(om::map::kTilePx / 4) == om::ui::kMapPanPxNormal,
                                  "the plain pan step must stay kTilePx/4");
                    static_assert((int)om::map::kTilePx == om::ui::kMapPanPxShift, "Shift pans one tile");
                    const int  map_w = om::ui::mapDrawW(map_panel_open);
                    const bool is_ch = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                    const char ch    = is_ch ? (char)ev.args_keyboard.ascii : '\0';
                    // S526 rA: the BSP carries modifiers on BOTH event kinds (bsp/input.h:212-238). Grey-arrow
                    // NAVIGATION events get the modifier state held at that moment, so Shift/Ctrl + an arrow
                    // arrives here; the keyboard copy does too (a letter's own event). Only the Map uses it.
                    const uint32_t mods = (ev.type == INPUT_EVENT_TYPE_NAVIGATION)
                                              ? ev.args_navigation.modifiers
                                              : ((ev.type == INPUT_EVENT_TYPE_KEYBOARD)
                                                     ? ev.args_keyboard.modifiers
                                                     : 0u);
                    const bool mod_shift = (mods & BSP_INPUT_MODIFIER_SHIFT) != 0;
                    const bool mod_ctrl  = (mods & BSP_INPUT_MODIFIER_CTRL) != 0;
                    // Once per boot, at info, on the FIRST modified PAN (set in the Pan case below): proof for
                    // the console that the modifier really arrived with an arrow, and no line per key press.
                    static bool s_shift_logged = false, s_ctrl_logged = false, s_zoom_half_logged = false;
                    auto mapZoom = [&](int want_z2) {
                        map_z2 = om::map::zoomToZoom(map_z2, want_z2, &map_wx, &map_wy, map_w, om::ui::kMapAreaH);
                        map_highlight    = false;
                        map_view_changed = true;
                    };
                    // S531: Ctrl +/- is a HALF step, plain +/- is a WHOLE one. The rule is map_view.h
                    // (zoomHalfStep / zoomPlainStep, host-tested), so from 14.5 plain + is 15 and plain - is 14.
                    auto mapZoomStep = [&](int dir, bool half) {
                        if (half && !s_zoom_half_logged) {
                            s_zoom_half_logged = true;
                            // One line per new key path, exactly like the pan's first modified arrow. The BSP keeps
                            // ascii '-' / '=' while Ctrl is held (it only substitutes Shift), so 'ch' above is
                            // still the real character; this line proves the pair arrived.
                            ESP_LOGI(TAG, "map zoom: ctrl half step seen");
                        }
                        mapZoom(half ? om::map::zoomHalfStep(map_z2, dir) : om::map::zoomPlainStep(map_z2, dir));
                    };

                    // S524 r8: helpers for the transmission menu and its two sheets. Everything is read under
                    // the store lock at the moment a sheet is opened; the fingerprint names the transmission.
                    auto mapOpenMenu = [&]() {
                        om::mc::StoreLock l;
                        // S526 rA: the selection is a fingerprint, not a slot; find it directly so a packet
                        // that arrived between two resyncs cannot open the menu on a neighbour.
                        size_t live = 0;
                        if (map_panel_fp == 0 || !om::mc::rxLogFind(om::mc::rxLog(), map_panel_fp, &live)) return;
                        const om::mc::RxRow* r = om::mc::rxLogAt(om::mc::rxLog(), live);
                        if (r == nullptr || r->fp == 0) return;
                        map_menu_fp     = r->fp;
                        map_menu_sender = -1;
                        const int sn = om::mc::rxPathSenderNode(om::mc::contacts(), r->sender_key, r->sender_key_len,
                                                                 r->label);
                        if (sn >= 0) {
                            const om::mc::Contact& c = om::mc::contacts().c[sn];
                            if (om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6))
                                map_menu_sender = sn;
                        }
                        map_menu_count = om::ui::rxMenuRows(map_menu_sender >= 0, map_menu_rows,
                                                            om::ui::kMaxRxMenuRows);
                        char hhmmss[12];
                        if (r->local_ts != 0) om::time_source::hhmmssOf(r->local_ts, hhmmss, sizeof(hhmmss));
                        else snprintf(hhmmss, sizeof(hhmmss), "--:--:--");
                        snprintf(map_menu_title, sizeof(map_menu_title), "Transmission");
                        snprintf(map_menu_sub, sizeof(map_menu_sub), "%s \xC2\xB7 %s", hhmmss,
                                 r->label[0] != '\0' ? r->label : "unknown");
                        map_menu_open  = true;
                        map_menu_focus = 0;
                        map_sheet      = 0;
                        map_menu_nodes = false;   // S527 rA: the transmission menu, not a NODES row's
                    };

                    // S527 rA: centre the Map on a positioned contact and give it the node menu's gold ring
                    // (the node menu's Map item at :5924, copied as the ticket asks).
                    auto mapCentreOnContact = [&](const uint8_t pub[32]) -> bool {
                        int32_t lat_e6 = 0, lon_e6 = 0;
                        {
                            om::mc::StoreLock l;
                            const int idx = om::mc::contactsFind(om::mc::contacts(), pub);
                            if (idx < 0) return false;
                            const om::mc::Contact& c = om::mc::contacts().c[idx];
                            if (!om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) return false;
                            lat_e6 = c.lat_e6;
                            lon_e6 = c.lon_e6;
                        }
                        int     nz2 = 30;   // z15, whole
                        int64_t nwx = 0, nwy = 0;
                        if (!om::map::centreOnZoomNode(lat_e6, lon_e6, 30, map_w, om::ui::kMapAreaH, &nz2, &nwx,
                                                       &nwy))
                            return false;
                        map_z2            = nz2;
                        map_wx           = nwx;
                        map_wy           = nwy;
                        memcpy(map_highlight_pub, pub, 32);
                        map_highlight    = true;
                        map_view_changed = true;
                        return true;
                    };

                    // S527 rA: Enter on a NODES row. The row is found BY KEY, so a newer advert between the key
                    // and this call cannot open the menu on a neighbour. A repeater gets Ping + Manage; any other
                    // type gets "Show on map" only with a position (core/rx_menu.h::nodeMapMenuRows).
                    auto mapOpenNodeMenu = [&]() {
                        if (!map_nodes_sel_valid) return;
                        map_menu_nodes = false;
                        om::mc::StoreLock l;
                        const int idx = om::mc::contactsFind(om::mc::contacts(), map_nodes_sel_pub);
                        if (idx < 0) {
                            map_nodes_sel_valid = false;
                            return;
                        }
                        const om::mc::Contact& c = om::mc::contacts().c[idx];
                        const bool positioned =
                            om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6);
                        map_menu_count = om::ui::nodeMapMenuRows(c.type, positioned, map_menu_rows,
                                                                 om::ui::kMaxRxMenuRows);
                        if (map_menu_count <= 0) {
                            om::ui::noticeSet(om::ui::nodeNoPositionNotice(), 3000);
                            return;
                        }
                        memcpy(map_menu_node_pub, c.pub, sizeof(map_menu_node_pub));
                        map_menu_nodes = true;
                        snprintf(map_menu_title, sizeof(map_menu_title), "%s",
                                 c.name[0] != '\0' ? c.name : "Node");
                        snprintf(map_menu_sub, sizeof(map_menu_sub), "%s", om::mc::contactTypeLabel(c.type));
                        map_menu_open  = true;
                        map_menu_focus = 0;
                        map_sheet      = 0;
                    };

                    auto mapBuildHopSheet = [&]() -> bool {
                        om::mc::StoreLock l;
                        size_t live = 0;
                        if (!om::mc::rxLogFind(om::mc::rxLog(), map_menu_fp, &live)) return false;
                        const om::mc::RxRow* r = om::mc::rxLogAt(om::mc::rxLog(), live);
                        if (r == nullptr) return false;
                        om::ui::RxHopPath hp;
                        if (r->hops > 0) {
                            om::mc::RxPathResult p;
                            if (!om::mc::resolveRxPath(om::mc::contacts(), r->path, r->hops, r->hash_size, &p))
                                return false;
                            hp.count = p.count > om::ui::kRxSheetMaxRows ? om::ui::kRxSheetMaxRows : p.count;
                            for (int i = 0; i < hp.count; ++i) {
                                om::ui::RxHopInfo& h = hp.hop[i];
                                h.len = p.hop[i].len;
                                memcpy(h.hash, p.hop[i].hash, 3);
                                int matches = 0;
                                for (size_t k2 = 0; k2 < om::mc::contacts().count; ++k2) {
                                    const om::mc::Contact& c = om::mc::contacts().c[k2];
                                    if (om::mc::contactKeyIncomplete(c.pub)) continue;
                                    if (memcmp(c.pub, h.hash, h.len) != 0) continue;
                                    ++matches;
                                    if (matches == 1) snprintf(h.name, sizeof(h.name), "%s", c.name);
                                }
                                h.matches = matches;
                                if (p.hop[i].node >= 0) {
                                    const om::mc::Contact& c = om::mc::contacts().c[p.hop[i].node];
                                    h.positioned = om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6);
                                    h.lat_e6     = c.lat_e6;
                                    h.lon_e6     = c.lon_e6;
                                }
                            }
                        }
                        const int sn = om::mc::rxPathSenderNode(om::mc::contacts(), r->sender_key, r->sender_key_len,
                                                                 r->label);
                        if (sn >= 0) {
                            const om::mc::Contact& c = om::mc::contacts().c[sn];
                            if (om::map::positionDrawable(c.has_position, c.lat_e6, c.lon_e6)) {
                                hp.sender_positioned = true;
                                hp.sender_lat_e6     = c.lat_e6;
                                hp.sender_lon_e6     = c.lon_e6;
                            }
                        }
                        map_sheet_count = om::ui::rxHopSheetLines(hp, map_sheet_lines, om::ui::kRxSheetMaxRows);
                        snprintf(map_sheet_title, sizeof(map_sheet_title), "Hop list");
                        if (hp.count == 0) snprintf(map_sheet_sub, sizeof(map_sheet_sub), "Direct packet");
                        else snprintf(map_sheet_sub, sizeof(map_sheet_sub), "%d hops, nearest sender first",
                                      (int)hp.count);
                        map_sheet = 1;
                        map_sheet_scroll = 0;
                        return true;
                    };

                    auto mapBuildDetailSheet = [&]() -> bool {
                        om::mc::StoreLock l;
                        size_t live = 0;
                        if (!om::mc::rxLogFind(om::mc::rxLog(), map_menu_fp, &live)) return false;
                        const om::mc::RxRow* r = om::mc::rxLogAt(om::mc::rxLog(), live);
                        if (r == nullptr) return false;
                        om::ui::RxDetailInfo d;
                        d.type       = r->type;
                        d.hops       = r->hops;
                        d.hash_size  = r->hash_size;
                        d.signal_dbm = r->signal_dbm;
                        d.copies     = r->copies;
                        d.route      = r->route;
                        // S526 v100: how many hops are on the map, by the SAME resolver + My-position anchor the
                        // HEARD row's badge uses, so the sheet and the row never disagree.
                        if (r->hops > 0) {
                            om::map::MyPosition myp;
                            (void)om::gpslink::effective(&myp, nullptr);
                            om::mc::RxPathResult p;
                            d.placed = om::mc::resolveRxPath(om::mc::contacts(), r->path, r->hops, r->hash_size,
                                                             &p, myp.set, myp.lat_e6, myp.lon_e6)
                                           ? (int)p.placed
                                           : 0;
                        }
                        snprintf(d.from, sizeof(d.from), "%s", r->label);
                        if (r->local_ts != 0) om::time_source::hhmmssOf(r->local_ts, d.heard, sizeof(d.heard));
                        else snprintf(d.heard, sizeof(d.heard), "unknown");
                        map_sheet_count = om::ui::rxDetailSheetLines(d, map_sheet_lines, om::ui::kRxSheetMaxRows);
                        snprintf(map_sheet_title, sizeof(map_sheet_title), "Details");
                        // S556 B-5: d.from now holds a full 31-byte name; bound both fields so the
                        // 48-byte sub fits (12 + 3 + 31 = 46).
                        snprintf(map_sheet_sub, sizeof(map_sheet_sub), "%.12s \xC2\xB7 %.31s",
                                 d.heard[0] != '\0' ? d.heard : "unknown",
                                 d.from[0] != '\0' ? d.from : "unknown");
                        map_sheet = 2;
                        map_sheet_scroll = 0;
                        return true;
                    };

                    if (map_pos_popup) {
                        // S552-Q / S553-A: the 'p' Position source pop-up owns every key while it is up
                        // (page keys included): Up/Down move, Enter chooses, g chooses GPS at once, and
                        // p/P or Esc closes unchanged (pressing 'p' again must not pick or select).
                        const om::ui::PosSourceAction pa =
                            om::ui::posSourceKeyAction(k, ch, map_pos_popup_focus);
                        handled = true;
                        dirty   = true;
                        switch (pa) {
                            case om::ui::PosSourceAction::MoveUp:
                                map_pos_popup_focus =
                                    om::ui::posSourceFocusMove(map_pos_popup_focus, -1);
                                break;
                            case om::ui::PosSourceAction::MoveDown:
                                map_pos_popup_focus =
                                    om::ui::posSourceFocusMove(map_pos_popup_focus, 1);
                                break;
                            case om::ui::PosSourceAction::Close:
                                map_pos_popup = false;
                                ESP_LOGI(TAG, "map: position source popup closed");
                                break;
                            case om::ui::PosSourceAction::ChooseGps: {
                                map_pos_popup = false;
                                if (om::gpslink::setPositionChoice(true)) {
                                    om::gps::Fix gfix;
                                    bool        ghave = false;
                                    om::gpslink::snapshot(&gfix, &ghave);
                                    const bool fresh = om::ui::posSourceFreshFix(
                                        (om::gps::Source)om::gpslink::settings().source, gfix,
                                        (uint32_t)(esp_timer_get_time() / 1000));
                                    om::ui::noticeSet(om::ui::posSourceGpsNotice(fresh), 3000);
                                    ESP_LOGI(TAG, "map: position source -> GPS");
                                } else {
                                    om::ui::noticeSet(om::ui::kPosSourceNotSavedNotice, 3000);
                                }
                                break;
                            }
                            case om::ui::PosSourceAction::ChoosePick:
                                map_pos_popup = false;
                                enterMapPick(false);
                                break;
                            case om::ui::PosSourceAction::None:
                            default:
                                break;
                        }
                    } else if (map_sheet != 0) {
                        // S524 r8: a sheet closes back to the menu, never straight to the list.
                        if (map_sheet == 3 && g_ping_pw_edit) {
                            // S556 F5: Esc returns to the sheet unchanged; Enter Pings again at once.
                            const bool entered = (k == tm::Key::Enter);
                            pingPasswordEntryHandle(k, ev);
                            if (entered) map_sheet_scroll = 0;
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Esc) {
                            // S556: Esc leaves the PING sheet and stops waiting. The log says it; the packets
                            // already queued cannot be recalled and late answers are dropped there.
                            if (map_sheet == 3) om::rptrlink::pingCancel();
                            clearPingPasswordEntry();
                            map_sheet        = 0;
                            map_sheet_scroll = 0;
                            map_menu_open = true;
                            handled = true;
                            dirty   = true;
                        } else if (map_sheet == 3 && is_ch &&
                                   (ch == om::rptr::kPingPasswordKey || ch == 'P')) {
                            // S556 F5: the Ping sheet's Password action.
                            pingPasswordEntryOpen();
                            handled = true;
                            dirty   = true;
                        } else if (map_sheet == 3 && (k == tm::Key::Up || k == tm::Key::Down)) {
                            // S556: the Ping sheet scrolls: count the rows the full result needs, then move the
                            // 8-row window by one (clamped at both ends, no wrap).
                            static om::rptr::PingResult pr;
                            om::rptrlink::pingSnapshot(&pr);
                            const int total = om::rptr::pingSheetLineCount(pr);
                            const int max_scroll = total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
                            map_sheet_scroll += (k == tm::Key::Down ? 1 : -1);
                            if (map_sheet_scroll < 0) map_sheet_scroll = 0;
                            if (map_sheet_scroll > max_scroll) map_sheet_scroll = max_scroll;
                            handled = true;
                            dirty   = true;
                        } else {
                            handled = true;
                        }
                    } else if (map_menu_open) {
                        // S524 r8: the transmission menu owns the keys. Up/Down move (clamped), Enter chooses a
                        // row that is not dim, Esc goes back to the LIST.
                        if (k == tm::Key::Up || k == tm::Key::Down) {
                            map_menu_focus = om::ui::nodeMenuFocusMove(map_menu_focus,
                                                                        k == tm::Key::Down ? 1 : -1,
                                                                        map_menu_count);
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Enter) {
                            if (map_menu_focus >= 0 && map_menu_focus < map_menu_count &&
                                !map_menu_rows[map_menu_focus].dim) {
                                switch (map_menu_rows[map_menu_focus].action) {
                                    case om::ui::RxMenuAction::CentreSender:
                                        if (map_menu_sender >= 0) {
                                            const om::mc::Contact& c =
                                                om::mc::contacts().c[map_menu_sender];
                                            int     nz2 = map_z2;
                                            int64_t nwx = map_wx, nwy = map_wy;
                                            if (om::map::centreOnZoomNode(c.lat_e6, c.lon_e6, map_z2, map_w,
                                                                          om::ui::kMapAreaH, &nz2, &nwx, &nwy)) {
                                                map_z2            = nz2;
                                                map_wx           = nwx;
                                                map_wy           = nwy;
                                                map_highlight    = false;
                                                map_view_changed = true;
                                            }
                                        }
                                        map_menu_open = false;
                                        break;
                                    case om::ui::RxMenuAction::HopList:
                                        if (!mapBuildHopSheet())
                                            om::ui::noticeSet("Path unavailable", 1500);
                                        break;
                                    case om::ui::RxMenuAction::Details:
                                        if (!mapBuildDetailSheet())
                                            om::ui::noticeSet("Transmission gone", 1500);
                                        break;
                                    // ---- S527 rA: the NODES row's three actions ------------------------
                                    case om::ui::RxMenuAction::ShowOnMap:
                                        if (map_menu_nodes) {
                                            if (mapCentreOnContact(map_menu_node_pub))
                                                map_menu_open = false;
                                            else
                                                om::ui::noticeSet(om::ui::nodeNoPositionNotice(), 3000);
                                        }
                                        break;
                                    case om::ui::RxMenuAction::Ping:
                                        if (map_menu_nodes) {
                                            if (om::rptrlink::pingActive() || om::mc::nodePingActive()) {
                                                om::ui::noticeSet("Ping already running", 3000);
                                            } else {
                                                char who[40];
                                                snprintf(who, sizeof(who), "%s",
                                                         map_menu_title[0] != '\0' ? map_menu_title : "repeater");
                                                if (om::rptrlink::pingStart(map_menu_node_pub, who)) {
                                                    clearPingPasswordEntry();
                                                    map_menu_open   = false;
                                                    map_sheet       = 3;   // the shared Ping engine's sheet
                                                    map_sheet_count = 0;
                                                    map_sheet_scroll = 0;
                                                    snprintf(map_sheet_title, sizeof(map_sheet_title), "%s", who);
                                                    snprintf(map_sheet_sub, sizeof(map_sheet_sub), "%s", "ping");
                                                } else {
                                                    om::ui::noticeSet("Ping not sent (radio busy)", 3000);
                                                }
                                            }
                                        }
                                        break;
                                    case om::ui::RxMenuAction::Manage:
                                        if (map_menu_nodes) {
                                            // Part 4: switch to RPTR with this repeater focused, reusing the
                                            // page's own Enter state (key prefix + mode 1 + remembered password).
                                            int     at = -1;
                                            char    pw[om::rptr::kPasswordMax + 1] = "";
                                            uint8_t key6[6]   = {};
                                            bool    login_ok  = false;
                                            {
                                                om::rptrlink::lock();
                                                const om::rptr::FoundList& fl = om::rptrlink::found();
                                                at = fl.indexOf(map_menu_node_pub);
                                                if (at >= 0 && at < fl.count) {
                                                    const om::rptr::Found& f = fl.rows[at];
                                                    memcpy(key6, f.prefix, sizeof(key6));
                                                    // S529 P: same ONE lookup as RPTR Enter (full key).
                                                    login_ok = rptrRememberedLogin(f, pw, sizeof(pw));
                                                }
                                                om::rptrlink::unlock();
                                            }
                                            if (at < 0) {
                                                om::ui::noticeSet("Not in the RPTR list", 3000);
                                                map_menu_open = false;   // stay on the Map, and show the notice
                                            } else {
                                                memcpy(g_rptr_focus_key, key6, sizeof(g_rptr_focus_key));
                                                g_rptr_focus_key_valid = true;
                                                g_rptr_focus           = at;
                                                // S529 M1: this is the ONE page entry that must NOT reset to
                                                // row 0 — Manage deliberately lands on this repeater's row.
                                                g_rptr_keep_focus_on_entry = true;
                                                g_rptr_mode            = 1;
                                                g_rptr_note[0]         = '\0';
                                                g_rptr_pw[0]           = '\0';
                                                g_rptr_pw_len          = 0;
                                                g_rptr_pw_cursor       = 0;
                                                if (login_ok)
                                                    g_rptr_pw_len = (size_t)om::rptr::passwordFilter(
                                                        pw, g_rptr_pw, sizeof(g_rptr_pw));
                                                memset(pw, 0, sizeof(pw));
                                                g_rptr_pw_cursor = g_rptr_pw_len;
                                                map_menu_open    = false;
                                                map_sheet        = 0;
                                                core.goPage(tm::Page::Rptr);
                                            }
                                        }
                                        break;
                                }
                            }
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Esc) {
                            map_menu_open = false;   // back to the LIST
                            map_sheet     = 0;
                            handled = true;
                            dirty   = true;
                        } else {
                            handled = true;   // a sheet is modal: no other key acts on the page
                        }
                    } else {
                        using om::ui::MapAction;
                        // S527 rA: "a row is selected" is the ACTIVE tab's selection. The HEARD tab keeps its
                        // fingerprint; NODES uses its key. Enter/Esc must never act on the other tab's row.
                        const bool map_has_sel =
                            (map_panel_tab == om::ui::kMapTabNodes) ? map_nodes_sel_valid : (map_panel_fp != 0);
                        const MapAction act = om::ui::mapKeyAction(
                            map_panel_open, map_panel_list ? om::ui::MapFocus::List : om::ui::MapFocus::Map,
                            map_has_sel, k, ch, map_pick);
                        switch (act) {
                            case MapAction::OpenPanel:
                                // S525: the canvas narrows 800 -> 600; shift the top-left so the visible CENTRE
                                // stays put (the real widths, never the 100 px literal).
                                om::map::reanchorViewForZoomWidth(map_z2, &map_wx,
                                                                  om::ui::mapDrawW(map_panel_open),
                                                                  om::ui::mapDrawW(true));
                                om::map::clampWorldPixelZoom(map_z2, &map_wx, &map_wy, om::ui::mapDrawW(true),
                                                             om::ui::kMapAreaH);
                                map_panel_open   = true;
                                map_panel_list   = false;   // D opens it ON THE MAP
                                map_panel_sel    = 0;
                                map_panel_scroll = 0;
                                map_panel_fp     = 0;
                                // S527 rA: the panel opens with NOTHING selected in either tab. The TAB itself
                                // is not reset: it is the tab used last in this boot (HEARD on the first open).
                                map_nodes_sel_valid = false;
                                map_nodes_sel       = 0;
                                map_nodes_scroll    = 0;
                                map_menu_nodes      = false;
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::ClosePanel:
                                // S525: 600 -> 800; the same re-anchor in reverse.
                                om::map::reanchorViewForZoomWidth(map_z2, &map_wx, om::ui::mapDrawW(true),
                                                                  om::ui::mapDrawW(false));
                                om::map::clampWorldPixelZoom(map_z2, &map_wx, &map_wy, om::ui::mapDrawW(false),
                                                             om::ui::kMapAreaH);
                                map_panel_open = false;
                                map_panel_list = false;
                                map_panel_fp   = 0;   // closing removes the drawn path
                                map_menu_open  = false;
                                map_menu_nodes = false;
                                map_nodes_sel_valid = false;
                                if (map_sheet == 3) om::rptrlink::pingCancel();   // closing the panel stops a ping
                                clearPingPasswordEntry();
                                map_sheet      = 0;
                                map_sheet_scroll = 0;
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::LeavePage:
                                handled = false;   // the core's Esc route leaves the page
                                break;
                            case MapAction::FocusList:
                                // S526 rA: Tab does NOT select a row. The panel opens with nothing selected
                                // and only Up/Down pick the newest one.
                                map_panel_list = true;
                                (void)mapPanelResync();
                                if (map_panel_tab == om::ui::kMapTabNodes) (void)mapNodesResync();
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::ClearSelection:
                                // S526 rA: Esc with a row selected. The path goes, the panel STAYS open, and
                                // the focus returns to the MAP (so the next Esc closes the panel). S527 rA:
                                // on the NODES tab it is that tab's key selection (and its gold ring) that goes.
                                if (map_panel_tab == om::ui::kMapTabNodes) {
                                    map_nodes_sel_valid = false;
                                    map_highlight       = false;
                                } else {
                                    map_panel_fp = 0;
                                }
                                map_panel_list = false;
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::TabPrev:
                            case MapAction::TabNext: {
                                // S527 rA: LIST focus only (MAP focus still returns PanLeft/PanRight above).
                                const int delta = (act == MapAction::TabNext) ? 1 : -1;
                                map_panel_tab   = om::ui::mapTabStep(map_panel_tab, delta);
                                if (map_panel_tab == om::ui::kMapTabNodes) (void)mapNodesResync();
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::ToggleNames: {
                                // S526 rA: 'l' toggles the node / repeater labels (markers stay), remembered in
                                // NVS "mcset" like the other map settings.
                                const bool on = !om::maplink::namesShown();
                                if (om::maplink::setNamesShown(on)) {
                                    om::ui::noticeSet(on ? "Names on" : "Names off", 1500);
                                } else {
                                    om::ui::noticeSet("Names not saved", 2000);
                                }
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::FocusMap:
                                map_panel_list = false;
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::SelUp:
                            case MapAction::SelDown: {
                                if (map_panel_tab == om::ui::kMapTabNodes) {
                                    // S527 rA: the same rA rules — nothing selected, either arrow picks the
                                    // newest row; then Up/Down move clamped. A positioned node centres the map
                                    // and takes the gold ring; a row without a position changes nothing.
                                    const int count = mapNodesResync();
                                    if (count > 0) {
                                        if (!map_nodes_sel_valid) {
                                            map_nodes_sel       = 0;
                                            map_nodes_sel_valid = true;
                                        } else {
                                            map_nodes_sel += (act == MapAction::SelDown) ? 1 : -1;
                                            if (map_nodes_sel < 0) map_nodes_sel = 0;
                                            if (map_nodes_sel >= count) map_nodes_sel = count - 1;
                                        }
                                        uint8_t pub[32]     = {0};
                                        bool    positioned  = false;
                                        int32_t lat_e6 = 0, lon_e6 = 0;
                                        {
                                            om::mc::StoreLock l;
                                            const int idx = g_nodes_order[map_nodes_sel];
                                            const om::mc::Contact& c = om::mc::contacts().c[idx];
                                            memcpy(pub, c.pub, sizeof(pub));
                                            positioned = om::map::positionDrawable(c.has_position, c.lat_e6,
                                                                                   c.lon_e6);
                                            lat_e6 = c.lat_e6;
                                            lon_e6 = c.lon_e6;
                                        }
                                        memcpy(map_nodes_sel_pub, pub, sizeof(map_nodes_sel_pub));
                                        if (positioned) {
                                            int     nz2 = 30;   // z15, whole
                                            int64_t nwx = 0, nwy = 0;
                                            if (om::map::centreOnZoomNode(lat_e6, lon_e6, 30, map_w,
                                                                          om::ui::kMapAreaH, &nz2, &nwx, &nwy)) {
                                                map_z2            = nz2;
                                                map_wx           = nwx;
                                                map_wy           = nwy;
                                                memcpy(map_highlight_pub, pub, 32);
                                                map_highlight    = true;
                                                map_view_changed = true;
                                            }
                                        }
                                        if (map_nodes_sel < map_nodes_scroll) map_nodes_scroll = map_nodes_sel;
                                        if (map_nodes_sel >= map_nodes_scroll + om::ui::kHeardRows)
                                            map_nodes_scroll = map_nodes_sel - om::ui::kHeardRows + 1;
                                    }
                                } else {
                                    const int count = mapPanelResync();
                                    if (count > 0) {
                                        // S530 round O (O4): the HEARD tab has a REAL "nothing selected"
                                        // state, the same as NODES. Nothing + either arrow = the newest row;
                                        // Up on the TOP row = nothing selected again (fp 0 -> no path), and
                                        // the list sits at the top. The rule is core/map_panel.h
                                        // (mapHeardSelStep, host-tested) so this only performs it.
                                        const om::ui::MapHeardSel hs = om::ui::mapHeardSelStep(
                                            map_panel_fp != 0, map_panel_sel, map_panel_scroll, count,
                                            om::ui::kHeardRows, (act == MapAction::SelDown) ? 1 : -1);
                                        map_panel_sel    = hs.sel;
                                        map_panel_scroll = hs.scroll;
                                        map_panel_fp = (hs.valid && hs.sel >= 0 && hs.sel < count)
                                                           ? map_panel_view_fp[hs.sel]
                                                           : 0;
                                    }
                                }
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::OpenMenu:
                                // S527 rA: Enter opens the ACTIVE tab's menu (transmission or NODES row).
                                if (map_panel_tab == om::ui::kMapTabNodes)
                                    mapOpenNodeMenu();
                                else
                                    mapOpenMenu();
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::PanUp:
                            case MapAction::PanDown:
                            case MapAction::PanLeft:
                            case MapAction::PanRight: {
                                // S526 rA: Shift = 256 px (x4), Ctrl = 8 px (/8), plain = 64 px, decided by the
                                // pure mapPanStepPx (host-tested). Modifiers are read per event, above.
                                if (mod_shift && !s_shift_logged) {
                                    s_shift_logged = true;
                                    ESP_LOGI(TAG, "map pan: shift x4 seen");
                                    om::ui::noticeSet("Shift pan x4", 1500);
                                }
                                if (mod_ctrl && !s_ctrl_logged) {
                                    s_ctrl_logged = true;
                                    ESP_LOGI(TAG, "map pan: ctrl /8 seen");
                                    om::ui::noticeSet("Ctrl pan /8", 1500);
                                }
                                const int pstep = om::ui::mapPanStepPx(mod_shift, mod_ctrl);
                                const int dx = (act == MapAction::PanLeft) ? -pstep
                                               : (act == MapAction::PanRight) ? pstep : 0;
                                const int dy = (act == MapAction::PanUp) ? -pstep
                                               : (act == MapAction::PanDown) ? pstep : 0;
                                om::map::panByZoom(map_z2, &map_wx, &map_wy, dx, dy, map_w, om::ui::kMapAreaH);
                                map_highlight    = false;
                                map_view_changed = true;
                                // S529 N2: a pan asks to look SOMEWHERE ELSE, so FOLLOW goes off (the 'c' chip
                                // loses its gold). Pure transition, host-tested: mapFollowPan.
                                if (map_follow) ESP_LOGI(TAG, "map: follow off (panned)");
                                map_follow = om::ui::mapFollowPan().follow;
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::ZoomIn:
                            case MapAction::ZoomOut: {
                                mapZoomStep(act == MapAction::ZoomIn ? 1 : -1, mod_ctrl);
                                // S529 N2: zooming KEEPS follow and zooms ABOUT My position: the new zoom's
                                // centre is My position again (clamped like every other move).
                                om::map::MyPosition my;
                                (void)om::gpslink::effective(&my, nullptr);
                                const om::ui::MapFollow st = om::ui::mapFollowZoom(map_follow, my.set);
                                map_follow = st.follow;
                                if (st.centre) {
                                    mapCentreMy(my, map_z2, om::ui::mapDrawW(map_panel_open));
                                    map_follow_seen_set = my.set;
                                    map_follow_lat_e6   = my.lat_e6;
                                    map_follow_lon_e6   = my.lon_e6;
                                }
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::ToggleTraces:
                                map_traces = !map_traces;
                                // S525 r3: ON replays the newest 12 HEARD rows, oldest first, 260 ms apart; OFF
                                // drops the engine so nothing animates (or costs) behind the notice.
                                if (map_traces) {
                                    om::ui::mapTracesEnable((uint32_t)(esp_timer_get_time() / 1000), map_show_all);
                                } else {
                                    om::ui::mapTracesDisable();
                                }
                                om::ui::noticeSet(map_traces ? "Traces on" : "Traces off", 1500);
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::ToggleAll:
                                map_show_all     = !map_show_all;
                                map_panel_sel    = 0;
                                map_panel_scroll = 0;
                                map_panel_fp     = 0;
                                om::ui::noticeSet(map_show_all ? "All packets" : "Messages + adverts", 1500);
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::CentreFollow: {
                                // S529 N2: 'c' centres on My position and turns FOLLOW ON. With no position
                                // stored nothing moves and FOLLOW stays OFF: the notice names the Settings row
                                // (2.5 s, the ticket's wording) instead of guessing a place.
                                om::map::MyPosition my;
                                (void)om::gpslink::effective(&my, nullptr);
                                const om::ui::MapFollow st = om::ui::mapFollowCentre(my.set);
                                map_follow = st.follow;
                                if (st.notice_unset) {
                                    om::ui::noticeSet(kMapNoMyPos, 2500);
                                    ESP_LOGI(TAG, "map: 'c' with My position unset; follow stays off");
                                } else if (st.centre) {
                                    mapCentreMy(my, map_z2, om::ui::mapDrawW(map_panel_open));
                                    map_follow_seen_set = my.set;
                                    map_follow_lat_e6   = my.lat_e6;
                                    map_follow_lon_e6   = my.lon_e6;
                                    map_follow_last_centre_ms =
                                        (uint32_t)(esp_timer_get_time() / 1000) | 1u;
                                    map_my_centre_until_ms =
                                        (uint32_t)(esp_timer_get_time() / 1000) + 2000u;
                                    om::ui::noticeSet("Following my position", 1500);
                                    char ztext[8];
                                    om::map::zoomText(map_z2, ztext, sizeof(ztext));
                                    ESP_LOGI(TAG, "map: follow on (centred at %s)", ztext);   // no coordinates
                                }
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::SetMyPosition:
                                // S552-Q / S553-A: 'p' first asks the position SOURCE. The pop-up owns the
                                // keys until Enter / g / p / P / Esc; choosing Pick on map (Down + Enter)
                                // then enters the old pick mode, while p/P closes it unchanged.
                                map_pos_popup       = true;
                                map_pos_popup_focus = om::ui::posSourceInitialFocus(
                                    om::gpslink::settings().pos_choice != 0);
                                map_menu_open = false;
                                map_sheet     = 0;
                                handled = true;
                                dirty   = true;
                                ESP_LOGI(TAG, "map: position source popup ('p')");
                                break;
                            case MapAction::SavePick: {
                                // S526 rB: Enter in pick mode saves the CROSSHAIR point through the same
                                // local-only path 'p' used (myPositionFromStored + saveMyPosition; never sent).
                                // S552-Q: when this pick was started from the 'p' pop-up, also select Picked
                                // so the just-picked point is used instead of a fresh GPS fix. The Settings
                                // door leaves pos_choice alone (there the picked point is the no-fix fallback).
                                int32_t lat = 0, lon = 0;
                                om::map::MyPosition mp;
                                const bool saved = mapCentreLatLon(&lat, &lon) &&
                                                   om::map::myPositionFromStored(true, lat, lon, &mp) &&
                                                   om::maplink::saveMyPosition(mp);
                                if (saved) {
                                    bool source_ok = true;
                                    if (om::ui::pickSaveChoosesPicked(map_pick_door))
                                        source_ok = om::gpslink::setPositionChoice(false);
                                    if (source_ok) {
                                        om::ui::noticeSet("My position saved", 3000);
                                        map_my_centre_until_ms =
                                            (uint32_t)(esp_timer_get_time() / 1000) + 2000u;
                                        ESP_LOGI(TAG, "map: pick saved %ld,%ld (local only)", (long)lat,
                                                 (long)lon);
                                    } else {
                                        om::ui::noticeSet(om::ui::kPosSourceNotSavedNotice, 3000);
                                    }
                                } else {
                                    om::ui::noticeSet("My position not saved", 2500);
                                }
                                endMapPick();
                                handled = true;
                                dirty   = true;
                                break;
                            }
                            case MapAction::CancelPick:
                                // S526 rB: Esc in pick mode leaves the stored position untouched.
                                om::ui::noticeSet("Not changed", 2000);
                                ESP_LOGI(TAG, "map: pick cancelled; My position unchanged");
                                endMapPick();
                                handled = true;
                                dirty   = true;
                                break;
                            case MapAction::None:
                            default:
                                // S526 rB: every other map key is IGNORED while picking, including the page
                                // keys: handled=true keeps the core's route away from the crosshair.
                                handled = map_pick;
                                break;
                        }
                    }
                } else if (page_now == tm::Page::Nodes) {
                    // S514/EST-449: the search bar is the list's top row and owns the keys while it has the
                    // focus. A symbol key is a NAVIGATION event, never a Char, so the page switch still works
                    // from either half.
                    const bool is_char = (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD);
                    const char ch      = is_char ? (char)ev.args_keyboard.ascii : '\0';
                    // S556 C-B6: a confirm sheet raised on this page owns every key, page keys included, so
                    // the own triangle cannot move the box and ack a node behind the question.
                    const bool nodes_confirm_open =
                        settings_frame.confirmOpen() &&
                        (g_confirm_target == ConfirmTarget::RemoveContact ||
                         g_confirm_target == ConfirmTarget::DeleteEverywhere ||
                         g_confirm_target == ConfirmTarget::ResetPath ||
                         g_confirm_target == ConfirmTarget::Advert);

                    if (tm::is_symbol(k) && !nodes_confirm_open) {
                        handled = false;   // the core's page switch wins
                    } else if (node_ping_open) {
                        // S556: the Ping sheet is modal: Esc stops waiting and closes it (the log says the packets
                        // already sent cannot be recalled); Up/Down scroll when the result is longer than 8 rows.
                        // S556 F5: p opens the Password field; Esc there returns to the sheet unchanged.
                        handled = true;
                        dirty   = true;
                        if (g_ping_pw_edit) {
                            const bool entered = (k == tm::Key::Enter);
                            pingPasswordEntryHandle(k, ev);
                            if (entered) node_ping_scroll = 0;
                        } else if (k == tm::Key::Esc) {
                            clearPingPasswordEntry();
                            om::rptrlink::pingCancel();
                            node_ping_open   = false;
                            node_ping_scroll = 0;
                        } else if (is_char && (ch == om::rptr::kPingPasswordKey || ch == 'P')) {
                            pingPasswordEntryOpen();
                        } else if (k == tm::Key::Up || k == tm::Key::Down) {
                            static om::rptr::PingResult pr;
                            om::rptrlink::pingSnapshot(&pr);
                            const int total = om::rptr::pingSheetLineCount(pr);
                            const int max_scroll = total > om::ui::kRxSheetMaxRows ? total - om::ui::kRxSheetMaxRows : 0;
                            node_ping_scroll += (k == tm::Key::Down ? 1 : -1);
                            if (node_ping_scroll < 0) node_ping_scroll = 0;
                            if (node_ping_scroll > max_scroll) node_ping_scroll = max_scroll;
                        }
                    } else if (node_trace_shown) {
                        // S556 C-B4: the trace result is modal like the node menu: Esc closes it, every
                        // other non-page key is swallowed so it can never act on the list behind the sheet.
                        handled = true;
                        dirty   = true;
                        if (k == tm::Key::Esc) node_trace_shown = false;
                    } else if (settings_frame.confirmOpen() &&
                               (g_confirm_target == ConfirmTarget::RemoveContact ||
                                g_confirm_target == ConfirmTarget::DeleteEverywhere ||
                                g_confirm_target == ConfirmTarget::ResetPath ||
                                g_confirm_target == ConfirmTarget::Advert)) {
                        // S514/EST-455: Remove's EST-447 question, raised on THIS page. The shared sheet owns
                        // every key: Enter = Apply, Esc = Cancel, everything else is swallowed so a held arrow
                        // cannot move the list behind the question. S526 rC: the 'a' sheet uses the same block
                        // (three buttons; Apply = Flood, Alt = Local).
                        handled = true;
                        dirty   = true;
                        const tm::SetKey sk = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                               : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                               : (k == tm::Key::Left) ? tm::SetKey::Left
                                               : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                     : tm::SetKey::None;
                        const tm::SettingsKeyResult r = tm::settingsKey(settings_frame, sk, nullptr, 0);
                        if (r.event == tm::SettingsEvent::ConfirmApplied) {
                            if (g_confirm_target == ConfirmTarget::Advert) {
                                sendAdvertKind(om::mc::AdvertKind::Flood);
                            } else if (g_confirm_target == ConfirmTarget::RemoveContact) {
                                if (g_confirm_contact >= 0 &&
                                    om::mc::contactsRemove((size_t)g_confirm_contact)) {
                                    om::ui::noticeSet("Contact removed; its DM history stays", 3000);
                                } else {
                                    om::ui::noticeSet("Contact not removed", 3000);
                                }
                                g_confirm_contact = -1;
                                closeNodesPage();   // also closes the menu; a cancel below leaves it open
                            } else if (g_confirm_target == ConfirmTarget::DeleteEverywhere) {
                                uint8_t pub[32];
                                memcpy(pub, g_confirm_pub, sizeof(pub));
                                const int old_focus = nodes_focus;
                                // S516/EST-473: the frozen order holds STORE INDEXES and Delete everywhere shifts
                                // the rows after the deleted one DOWN one. The index is therefore taken by KEY
                                // before the delete and the snapshot re-mapped after it, or every row below the
                                // delete would name the next node (see core/nodes_fresh.h). An index of -1 (the
                                // node left the table in between) remaps nothing.
                                int removed_row = -1;
                                {
                                    om::mc::StoreLock l;
                                    removed_row = om::mc::contactsFind(om::mc::contacts(), pub);
                                }
                                if (om::mc::nodeDeleteEverywhere(pub)) {
                                    om::ui::noticeSet("Deleted from the radio and the SD card; its DM history stays",
                                                      3000);
                                    (void)om::ui::nodesFrozenAfterRemove(nodes_frozen, removed_row);
                                } else {
                                    om::ui::noticeSet("Node not deleted", 3000);
                                }
                                // The menu's node is gone: close the sheet and leave the box on the row that
                                // slid into its place (by key, then clamped).
                                node_menu_open  = false;
                                node_menu_index = -1;
                                refocusAfterDelete(pub, old_focus);
                                // S516/EST-475 (A5): the dwell (`nodes_ack`) holds a SHOWN ROW, and the row that
                                // now sits under the box is a different node. Without this the dwell timer the
                                // box started on the deleted node could already be past 1.5 s and ack (clear the
                                // red dot of) the node that slid up, on this very pass, without the box ever
                                // resting on it. Restart the dwell on the new row: it acks only after a real rest.
                                om::ui::nodesAckEnter(nodes_ack, nodes_focus,
                                                      (uint32_t)(esp_timer_get_time() / 1000));
                            } else if (g_confirm_target == ConfirmTarget::ResetPath) {
                                // S552 M1: clear the stored route under the store lock and persist the change.
                                uint8_t pub[32];
                                memcpy(pub, g_confirm_pub, sizeof(pub));
                                if (om::mc::nodeResetPath(pub)) {
                                    om::ui::noticeSet(om::ui::nodeResetPathNotice(), 3000);
                                    // Trace and Reset path are gone from the rebuilt sheet; keep the focus
                                    // inside it so Enter cannot run a stale row number.
                                    om::ui::NodeMenuRow rows2[om::ui::kMaxNodeMenuRows];
                                    const int rc2 = nodeMenuRowCount(node_menu_index, rows2,
                                                                     om::ui::kMaxNodeMenuRows);
                                    node_menu_focus = om::ui::nodeMenuFocusMove(node_menu_focus, 0, rc2);
                                } else {
                                    om::ui::noticeSet("Path not cleared", 3000);
                                }
                            }
                        } else if (r.event == tm::SettingsEvent::ConfirmAltApplied) {
                            // S526 rC: the middle button is Local (the zero-hop advert).
                            if (g_confirm_target == ConfirmTarget::Advert)
                                sendAdvertKind(om::mc::AdvertKind::Local);
                        } else if (r.event == tm::SettingsEvent::ConfirmCancelled) {
                            ESP_LOGI(TAG, "nodes: confirm cancelled; nothing changed");
                        }
                    } else if (node_menu_open) {
                        // S514/EST-455: the node menu owns the keys while it is up. The rows come from
                        // core/node_menu.h; every action here works on the CAPTURED store row, never on
                        // whatever happens to be focused after a re-sort.
                        handled = true;
                        dirty   = true;
                        om::ui::NodeMenuRow rows[om::ui::kMaxNodeMenuRows];
                        const int             row_count =
                            nodeMenuRowCount(node_menu_index, rows, om::ui::kMaxNodeMenuRows);
                        if (k == tm::Key::Esc) {
                            // S514/EST-456: Esc stops WAITING first; the packet already queued is not recalled.
                            uint8_t pub[32];
                            if (nodeMenuPub(pub)) {
                                const bool waiting = om::mc::nodePingPendingFor(pub) ||
                                                     om::mc::nodeTracePendingFor(pub);
                                om::mc::nodeOpsCancel();
                                if (waiting) om::ui::noticeSet("Cancelled; the packet stays sent", 2500);
                            }
                            node_menu_open  = false;
                            node_menu_index = -1;
                        } else if (k == tm::Key::Up) {
                            node_menu_focus = om::ui::nodeMenuFocusMove(node_menu_focus, -1, row_count);
                        } else if (k == tm::Key::Down) {
                            node_menu_focus = om::ui::nodeMenuFocusMove(node_menu_focus, 1, row_count);
                        } else if (k == tm::Key::Enter) {
                            switch (om::ui::nodeMenuActionAt(rows, row_count, node_menu_focus)) {
                                case om::ui::NodeAction::DirectMessage:
                                    openDmThread(node_menu_index);
                                    node_menu_open  = false;
                                    node_menu_index = -1;
                                    break;
                                case om::ui::NodeAction::Info:
                                    // The detail pane behind the sheet IS the info view; choosing it closes
                                    // the sheet and leaves the focus on this node.
                                    node_menu_open  = false;
                                    node_menu_index = -1;
                                    break;
                                case om::ui::NodeAction::Ping: {
                                    // S556: a REPEATER runs the ONE new Ping engine and opens the shared sheet
                                    // here (the Nodes page owns its own sheet, the same rows the Map draws).
                                    // Non-repeaters (including room servers) keep today's single status request.
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        uint8_t ctype = 0;
                                        char    cname[40] = "";
                                        {
                                            om::mc::StoreLock      lck;
                                            om::mc::ContactStore&  cs  = om::mc::contacts();
                                            const int              idx = om::mc::contactsFind(cs, pub);
                                            if (idx >= 0) {
                                                ctype = cs.c[idx].type;
                                                snprintf(cname, sizeof(cname), "%s", cs.c[idx].name);
                                            }
                                        }
                                        if (om::rptrlink::pingActive() || om::mc::nodePingActive()) {
                                            om::ui::noticeSet("Ping already running", 3000);
                                        } else if (ctype == om::rptr::kAdvTypeRepeater) {
                                            if (om::rptrlink::pingStart(pub, cname[0] ? cname : "repeater")) {
                                                clearPingPasswordEntry();
                                                node_menu_open   = false;
                                                node_menu_index  = -1;
                                                node_ping_open   = true;
                                                node_ping_scroll = 0;
                                                node_trace_shown = false;
                                            } else {
                                                om::ui::noticeSet("Ping not sent (radio busy)", 3000);
                                            }
                                        } else {
                                            const bool ok = om::mc::nodePing(pub);
                                            om::ops::PingJob pj;
                                            om::mc::nodePingJob(&pj);
                                            char text[64];
                                            om::ops::pingText(text, sizeof(text), pj);
                                            om::ui::noticeSet(ok ? text : "Ping: send failed", 3000);
                                        }
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::Trace: {
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        const bool ok = om::mc::nodeTrace(pub);
                                        om::ui::noticeSet(ok ? "Trace: waiting..." : "Trace: not sent", 3000);
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::ResetPath:
                                    // S552 M1: the destructive node-menu rows all use the app's one confirm
                                    // sheet, so Reset path asks too (Cancel focused first).
                                    raiseResetPathConfirm(node_menu_index);
                                    break;
                                case om::ui::NodeAction::Map: {
                                    // S515/EST-466: centre the Map page on this node at z15, inside the zooms the
                                    // map itself has (9..17; z15 lives in the "slo" pack). A node that never told us
                                    // a position keeps the sheet up and says why — the row is dim for the same
                                    // reason, and this is what its Enter answers.
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        // S516 (EST-472 item 1): the lookup and the read of lat/lon happen
                                        // UNDER the store lock, and only the two int32s are copied out. The
                                        // old code took `&contacts().c[idx]` with no lock and kept the POINTER:
                                        // the radio task writes that table, and a row can move on a delete
                                        // (core/node_table.h says so). Copied, not pointed at.
                                        int32_t lat_e6 = 0, lon_e6 = 0;
                                        bool    have_position = false;
                                        {
                                            om::mc::StoreLock      l;
                                            om::mc::ContactStore&  cs = om::mc::contacts();
                                            const int              idx = om::mc::contactsFind(cs, pub);
                                            if (idx >= 0) {
                                                lat_e6        = cs.c[idx].lat_e6;
                                                lon_e6        = cs.c[idx].lon_e6;
                                                have_position = true;
                                            }
                                        }
                                        int     nz2 = 30;   // z15, whole
                                        int64_t nwx = 0, nwy = 0;
                                        if (have_position &&
                                            om::map::centreOnZoomNode(lat_e6, lon_e6, 30,
                                                                      om::ui::mapDrawW(map_panel_open),
                                                                      om::ui::kMapAreaH, &nz2, &nwx, &nwy)) {
                                            map_z2 = nz2;
                                            map_wx = nwx;
                                            map_wy = nwy;
                                            memcpy(map_highlight_pub, pub, 32);
                                            map_highlight    = true;
                                            map_view_changed = true;
                                            node_menu_open   = false;
                                            node_menu_index  = -1;
                                            core.goPage(tm::Page::Map);
                                        } else {
                                            om::ui::noticeSet(om::ui::nodeNoPositionNotice(), 3000);
                                        }
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::SaveToSd: {
                                    // S516 (Claude): a session-only node to the SD archive only; the sheet stays up
                                    // and the row's "Save to SD" disappears on the next frame.
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        if (om::mc::nodeSaveToSd(pub)) om::ui::noticeSet("Saved to the SD card", 2500);
                                        else om::ui::noticeSet("Already saved", 2500);
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::AddToRadio: {
                                    // Filip's rule 2: a FULL radio refuses and NOTHING changes. The sheet stays
                                    // up so the row flips to "Remove from radio (stays on SD)" on the next frame.
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        const om::mc::RadioResult r = om::mc::nodeAddToRadio(pub);
                                        if (r == om::mc::RadioResult::Ok) {
                                            om::ui::noticeSet(om::ui::nodeAddedToRadioNotice(), 3000);
                                        } else if (r == om::mc::RadioResult::RadioFull) {
                                            char text[80];
                                            // S516/EST-472 item 6: the numbers are the store in use's cap.
                                            om::ui::nodeRadioFullNotice(text, sizeof(text), om::mc::radioCapacity());
                                            om::ui::noticeSet(text, 4000);
                                        } else if (r == om::mc::RadioResult::AlreadyIn) {
                                            om::ui::noticeSet("Already in the radio", 2500);
                                        }
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::MoveToArchive: {
                                    uint8_t pub[32];
                                    if (nodeMenuPub(pub)) {
                                        const om::mc::RadioResult r = om::mc::nodeRemoveFromRadio(pub);
                                        if (r == om::mc::RadioResult::Ok)
                                            om::ui::noticeSet(om::ui::nodeMovedToArchiveNotice(), 3000);
                                        else if (r == om::mc::RadioResult::AlreadyIn)
                                            om::ui::noticeSet("Already on the SD card", 2500);
                                    }
                                    break;
                                }
                                case om::ui::NodeAction::Favourite:
                                    // The list re-sorts at once; the focus follows. The sheet stays up so a
                                    // second press can undo it.
                                    toggleFavourite(node_menu_index);
                                    break;
                                case om::ui::NodeAction::DeleteEverywhere:
                                    // The shared question, naming the node; a Cancel brings this sheet back.
                                    raiseDeleteConfirm(node_menu_index);
                                    break;
                                case om::ui::NodeAction::RemoveContact:
                                    // The EST-447 question; a Cancel brings this sheet back unchanged.
                                    raiseRemoveContactConfirm(node_menu_index);
                                    break;
                                case om::ui::NodeAction::None:
                                    break;
                            }
                        }
                    } else if (nodes_bar) {
                        handled = true;
                        dirty   = true;
                        om::text::Edit qe{nodes_query, sizeof(nodes_query), nodes_query_len, nodes_query_cursor};
                        if (k == tm::Key::Super) {
                            // S529 M4: the search is free text, so Super opens the picker here.
                            emojiTryOpen();   // handled is already true on this branch
                        } else if (k == tm::Key::Esc) {
                            // Esc clears a non-empty query first; a second Esc (empty) returns to the list.
                            om::ui::nodesFocusEsc(&nodes_bar, nodes_query, &nodes_query_len, &nodes_focus);
                            nodes_query_cursor = nodes_query_len;
                        } else if (k == tm::Key::Backspace) {
                            if (om::text::backspace(qe)) {
                                nodes_query_len    = qe.len;
                                nodes_query_cursor = qe.cursor;
                            }
                            nodes_focus = 0;   // the list just changed under the bar
                        } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Home ||
                                   k == tm::Key::End) {
                            if (k == tm::Key::Left) om::text::left(qe);
                            else if (k == tm::Key::Right) om::text::right(qe);
                            else if (k == tm::Key::Home) om::text::home(qe);
                            else om::text::end(qe);
                            nodes_query_cursor = qe.cursor;
                        } else if (k == tm::Key::Down) {
                            // Out of the bar onto the first match: that is a move onto a row (S515/EST-461).
                            if (om::ui::nodesFocusDown(&nodes_bar, &nodes_focus, nodesShownCount()) && !nodes_bar)
                                nodes_key_moved = true;
                        } else if (k == tm::Key::Up) {
                            // The bar IS the top row: Up there does nothing (and must never type).
                        } else if (is_char) {
                            // The BSP hands the whole UTF-8 sequence in utf8[] (Alt_R+e -> "é"); `ascii`
                            // is only the base key. S526 rG: insert the WHOLE sequence AT THE CURSOR through
                            // the one model, so a Slovenian letter is stepped over/deleted as one code point.
                            const char* ins = ev.args_keyboard.utf8;
                            const bool added =
                                (ins[0] != '\0')
                                    ? om::text::insert(qe, ins, strlen(ins), sizeof(nodes_query) - 1)
                                    : om::text::insertChar(qe, ch, sizeof(nodes_query) - 1);
                            if (added) {
                                nodes_query_len    = qe.len;
                                nodes_query_cursor = qe.cursor;
                                nodes_focus        = 0;   // a new query starts at its first match
                            }
                        }
                        ESP_LOGI(TAG, "nodes search: %u byte(s), %d shown", (unsigned)nodes_query_len,
                                 nodesShownCount());
                    } else {
                        // The LIST has the focus. Up/Down move; Up from the FIRST row goes to the bar; `/`
                        // opens it from anywhere; Enter opens this node's menu; `f` toggles favourite without
                        // the menu. Every other key keeps its old meaning (the `!handled` block below:
                        // ',' = Settings, 'a' = advert, Esc = back).
                        if (k == tm::Key::Up) {
                            // S515/EST-461: a move that LANDS on a row acks its NEW dot at once.
                            if (om::ui::nodesFocusUp(&nodes_bar, &nodes_focus) && !nodes_bar) nodes_key_moved = true;
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Down) {
                            if (om::ui::nodesFocusDown(&nodes_bar, &nodes_focus, nodesShownCount()) && !nodes_bar)
                                nodes_key_moved = true;
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Left || k == tm::Key::Right) {
                            // S515/EST-465: the store filter. Left/Right are free on this page (Up/Down are the
                            // list, Enter the menu, and every letter already has a job), so the filter adds no
                            // new typed character to steal. The box goes to the new view's first row and the
                            // ack dwell is re-seated there WITHOUT acking it.
                            const om::ui::NodeView next =
                                om::ui::nodeViewCycle(nodes_view, k == tm::Key::Left ? -1 : 1);
                            if (next != nodes_view) {
                                nodes_view         = next;
                                nodes_focus        = 0;
                                nodes_view_changed = true;
                                ESP_LOGI(TAG, "nodes: view -> %s", om::ui::nodeViewText(nodes_view));
                            }
                            handled = true;
                            dirty   = true;
                        } else if (k == tm::Key::Enter) {
                            // S514/EST-455: the node menu belongs to the FOCUSED contact, captured by its
                            // STORE index so the sheet cannot act on a row that moved under it.
                            const int ci = nodesFocusedStoreIndex();
                            if (ci >= 0) {
                                node_menu_index = ci;
                                node_menu_focus = 0;
                                node_menu_open  = true;
                            }
                            handled = true;
                            dirty   = true;
                        } else if (is_char && ch == 'f') {
                            // The ticket's shortcut: the same toggle the menu row runs, no sheet.
                            toggleFavourite(nodesFocusedStoreIndex());
                            handled = true;
                            dirty   = true;
                        } else if (is_char && om::ui::nodesSearchKeyOpensSearch(ch)) {
                            nodes_bar = true;
                            handled   = true;
                            dirty     = true;
                            ESP_LOGI(TAG, "nodes search: opened with 's'");
                        }
                    }
                }

                if (!handled) {
                    // S516/EST-478: the DIAMOND opens Settings from any page, on the tab/section that page
                    // owns (the old comma's job). On Settings itself the branch above already treated it as
                    // the own key. A typed comma never reaches this line: text fields consume it above, and
                    // outside a field it now does nothing at all (Filip: "remove the ',' for settings").
                    // S526 rC: while the 'a' sheet is up it is MODAL on every page, including a symbol key
                    // (a page switch must not leave a stale sheet pointing at an advert). Non-symbol keys on
                    // the Launcher/Nodes were already routed to the same sheet by their own branches.
                    if (settings_frame.confirmOpen() && g_confirm_target == ConfirmTarget::Advert) {
                        handled = true;
                        dirty   = true;
                        const tm::SetKey ask = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                               : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                               : (k == tm::Key::Left) ? tm::SetKey::Left
                                               : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                     : tm::SetKey::None;
                        const tm::SettingsKeyResult ar = tm::settingsKey(settings_frame, ask, nullptr, 0);
                        if (ar.event == tm::SettingsEvent::ConfirmApplied)
                            sendAdvertKind(om::mc::AdvertKind::Flood);
                        else if (ar.event == tm::SettingsEvent::ConfirmAltApplied)
                            sendAdvertKind(om::mc::AdvertKind::Local);
                    } else if (leave_confirm_open && page_now == tm::Page::Launcher && tm::is_symbol(k)) {
                        // S556 C-B6: the Launcher's leave sheet owns every key, page keys included; a page
                        // key must not dismiss the pending Reboot/Power off question and navigate away.
                        handled = true;
                        dirty   = true;
                    } else if (tm::is_settings_key(k)) {
                        openSettings(page_now);
                    } else if (tm::is_symbol(k)) {
                        // S514/EST-455: a page key navigates away; the page-away cleanup below closes any
                        // sheet that belonged to the page being left (S556 C-B5/C-B6). The page's OWN key
                        // reaches onTop through core.handleKey, which closes one inner level there.
                        core.handleKey(k);   // the core's route: a module never sees a page key
                        if (core.lastRoute().action == tm::RouteAction::OfferStart) {
                            // S552 M3a: the router never auto-starts a stopped module. Pressing the page key
                            // is already the user's request to open that page, so start OM Lite directly (the
                            // diamond's openSettings() and Enter on the Launcher card do the same) and go
                            // there. Without this the page keys were dead after Stop.
                            const char* mod = core.lastRoute().module;
                            bool        started = false;
                            if (mod != nullptr && strcmp(mod, "om-lite") == 0) {
                                const tm::StartResult sr = core.start("om-lite");
                                ESP_LOGI(TAG, "page key -> start om-lite: code=%d busy=%s", (int)sr.code,
                                         tm::resource_name(sr.busy));
                                if ((bool)sr) {
                                    cards[0].running = true;
                                    om_started_us    = esp_timer_get_time();
                                    refreshOmNumbers();
                                    started = true;
                                }
                            }
                            if (started) {
                                const tm::Page target = tm::page_for_symbol(k);
                                if (target != tm::Page::Count) core.goPage(target);
                            } else {
                                om::ui::noticeSet("OM Lite is not running", 3000);
                            }
                        }
                        dirty = true;
                    } else if (page_now == tm::Page::Launcher) {
                        // S513/EST-432: the menu is three app cards. The S499 two-area rule (Enter -> the
                        // actions, Esc back to the list) is deliberately RETIRED here: there is no second area
                        // any more, so Enter opens the focused app and Esc leaves the app. The exit path below
                        // is S501's, untouched.
                        // S526 rC: the 'a' sheet is the SHARED confirm sheet, and on the Launcher it owns
                        // every key exactly as the reboot sheet does. Apply = Flood, Alt = Local.
                        if (g_confirm_target == ConfirmTarget::Advert && settings_frame.confirmOpen()) {
                            handled = true;
                            dirty   = true;
                            const tm::SetKey ask = (k == tm::Key::Enter) ? tm::SetKey::Enter
                                                   : (k == tm::Key::Esc) ? tm::SetKey::Esc
                                                   : (k == tm::Key::Left) ? tm::SetKey::Left
                                                   : (k == tm::Key::Right) ? tm::SetKey::Right
                                                                         : tm::SetKey::None;
                            const tm::SettingsKeyResult ar =
                                tm::settingsKey(settings_frame, ask, nullptr, 0);
                            if (ar.event == tm::SettingsEvent::ConfirmApplied)
                                sendAdvertKind(om::mc::AdvertKind::Flood);
                            else if (ar.event == tm::SettingsEvent::ConfirmAltApplied)
                                sendAdvertKind(om::mc::AdvertKind::Local);
                        } else if (leave_confirm_open) {
                            // S516: the sheet owns every key while it is up (nothing behind it moves).
                            // S525: THREE buttons now. Default is REBOOT (kConfirmPickApply); Left/Right walk
                            // Cancel -> Power off -> Reboot and wrap; Esc is Cancel exactly as before.
                            if (k == tm::Key::Left) {
                                leave_confirm_pick = (leave_confirm_pick == om::ui::kConfirmPickCancel)
                                                         ? (uint8_t)om::ui::kConfirmPickApply
                                                         : (uint8_t)(leave_confirm_pick - 1);
                                dirty = true;
                            } else if (k == tm::Key::Right) {
                                leave_confirm_pick = (leave_confirm_pick == om::ui::kConfirmPickApply)
                                                         ? (uint8_t)om::ui::kConfirmPickCancel
                                                         : (uint8_t)(leave_confirm_pick + 1);
                                dirty = true;
                            } else if (k == tm::Key::Enter) {
                                if (leave_confirm_pick == om::ui::kConfirmPickAlt) {
                                    leave_confirm_open = false;
                                    ESP_LOGI(TAG, "power off from the launcher sheet (confirmed)");
                                    powerOffSequence(true);   // full save + unmount /int first
                                } else if (leave_confirm_pick == om::ui::kConfirmPickApply) {
                                    leave_confirm_open = false;
                                    ESP_LOGI(TAG, "rebooting to the stock launcher (confirmed)");
                                    leaveToLauncher();
                                } else {
                                    leave_confirm_open = false;
                                    dirty              = true;
                                    ESP_LOGI(TAG, "reboot: cancelled, OM Lite stays");
                                }
                            } else if (k == tm::Key::Esc) {
                                leave_confirm_open = false;
                                dirty              = true;
                                ESP_LOGI(TAG, "reboot: cancelled, OM Lite stays");
                            }
                        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD &&
                            ev.args_keyboard.ascii == 'a') {
                            pressAdvert();   // the advert key still works on the menu
                        } else if (k == tm::Key::Esc) {
                            leave_confirm_open = true;
                            leave_confirm_pick = om::ui::kConfirmPickApply;   // Reboot focused (Filip's choice)
                            dirty              = true;
                            ESP_LOGI(TAG, "reboot: asking first");
                        } else if (k == tm::Key::Left || k == tm::Key::Right || k == tm::Key::Up ||
                                   k == tm::Key::Down) {
                            // S516/EST-482: Left/Right move between the three cards (clamped, no wrap);
                            // Up/Down stay on the card row now that the Settings bar is gone. Settings is the
                            // diamond symbol key. All of that is core/menu_cards, host-tested.
                            const tm::MenuMove move = (k == tm::Key::Left)     ? tm::MenuMove::Left
                                                      : (k == tm::Key::Right) ? tm::MenuMove::Right
                                                      : (k == tm::Key::Up)    ? tm::MenuMove::Up
                                                                              : tm::MenuMove::Down;
                            menu_focus = tm::menuFocusMove(menu_focus, move, view.card_count);
                            dirty      = true;
                        } else if (k == tm::Key::Enter) {
                            // S516/EST-482: the Settings bar is gone; the menu has only the three cards, so
                            // Enter always acts on the focused card. Settings stays on the diamond symbol key.
                            if (menu_focus >= 0 && menu_focus < view.card_count) {
                                const tm::MenuAction act =
                                    tm::menuEnterAction(cards[menu_focus].available);
                                if (act == tm::MenuAction::Open) {
                                    if (!cards[menu_focus].running) {
                                        // Enter OPENS: a stopped app is started first, then the router goes to its
                                        // home page (OM Lite: Nodes). Only OM Lite is available today.
                                        const tm::StartResult r = core.start(kCardIds[menu_focus]);
                                        ESP_LOGI(TAG, "open -> start %s: code=%d busy=%s", kCardIds[menu_focus],
                                                 (int)r.code, tm::resource_name(r.busy));
                                        if ((bool)r) {
                                            cards[menu_focus].running = true;
                                            om_started_us             = esp_timer_get_time();
                                            refreshOmNumbers();
                                        }
                                    }
                                    if (cards[menu_focus].running) {
                                        core.goPage(kCardHome[menu_focus]);
                                        dirty = true;
                                    }
                                } else if (act == tm::MenuAction::ComingLater) {
                                    // A LATER card changes nothing visible except a three-second notice in the
                                    // head's right slot (the EST-428 pattern: main.cpp only passes it while live).
                                    snprintf(launcher_notice, sizeof(launcher_notice), "%s: coming later",
                                             cards[menu_focus].name);
                                    launcher_notice_until_us = esp_timer_get_time() + 3 * 1000 * 1000;
                                    ESP_LOGI(TAG, "open: %s is not available yet", cards[menu_focus].name);
                                    dirty = true;
                                }
                            }
                        } else if (k == tm::Key::Char && ev.type == INPUT_EVENT_TYPE_KEYBOARD &&
                                   ev.args_keyboard.ascii == 's' && menu_focus < view.card_count) {
                            // s STOPS the focused running app: no confirm, it is reversible. The leak line
                            // is logged exactly as before.
                            const tm::MenuAction act =
                                tm::menuStopAction(cards[menu_focus].available, cards[menu_focus].running);
                            if (act == tm::MenuAction::Stop) {
                                const tm::StopResult r = core.stop(kCardIds[menu_focus]);
                                char                 leak[96];
                                core.leakLine(leak, sizeof(leak));
                                ESP_LOGI(TAG, "stop %s: code=%d leaked=%s %s", kCardIds[menu_focus], (int)r.code,
                                         r.leaked ? r.leaked : "none", leak);
                                cards[menu_focus].running = false;
                                refreshOmNumbers();
                                dirty = true;
                            }
                        } else if (core.handleKey(k)) {
                            dirty = true;   // a non-symbol key a module claimed (none on the menu today)
                        }
                    } else if (page_now == tm::Page::Nodes && k == tm::Key::Char &&
                               ev.type == INPUT_EVENT_TYPE_KEYBOARD && ev.args_keyboard.ascii == 'a' &&
                               om::ui::nodesAdvertAllowed(nodes_bar)) {
                        // S513/EST-432: the advert key is on the Nodes page too (its empty-list text points at
                        // it), so the page that shows who was heard can ask for a fresh advert without leaving.
                        // S514/EST-449: ONLY while the list has focus; in the search bar 'a' is a typed letter
                        // (that branch consumes it, so this is belt-and-braces with the rule in one place).
                        pressAdvert();
                    } else if (k == tm::Key::Esc) {
                        core.handleKey(k);   // back one page through the router's history
                        dirty = true;
                    }
                }
            }

            // S514/EST-447: leaving the Map page is the one write that ignores the once-a-minute floor (the
            // ticket: "written at most once a minute and on leaving"). It is still only written when the view
            // moved, so opening and closing the page without touching it writes nothing.
            if (page_now == tm::Page::Map && core.router().current() != tm::Page::Map) {
                saveMapLastView(true);
                // S556 F5: a Ping sheet / its Password field must not outlive the Map page.
                if (map_sheet == 3) om::rptrlink::pingCancel();
                map_sheet        = 0;
                map_sheet_scroll = 0;
                clearPingPasswordEntry();
            }
            // S552-H: the Chat list's region picker and New region field belong to the Chat page; any
            // other way off the page must not leave either half-open for the next visit.
            if (page_now == tm::Page::Chat && core.router().current() != tm::Page::Chat) {
                g_region_pick_open    = false;
                g_region_pick_channel = -1;
                g_region_pick_focus   = 0;
                g_region_pick_scroll  = 0;
                g_region_edit_open    = false;
                g_region_edit_channel = -1;
            }
            // S556 C-B5: leaving the Nodes page closes its sheets/menu and stops a Ping still waiting (the
            // packets already sent cannot be recalled; the cancel log says so).
            if (page_now == tm::Page::Nodes && core.router().current() != tm::Page::Nodes) {
                if (node_ping_open) om::rptrlink::pingCancel();
                clearPingPasswordEntry();
                node_ping_open   = false;
                node_ping_scroll = 0;
                node_trace_shown = false;
                node_menu_open   = false;
                node_menu_index  = -1;
            }
            // S556 C-B3: leaving Settings drops every sub-page / picker flag so none can win over Keys &
            // shortcuts, block '?' or pause auto-off on the next page.
            if (page_now == tm::Page::Settings && core.router().current() != tm::Page::Settings) {
                if (settings_frame.subPage()) settings_frame.closeSubPage();
                clearSettingsSubState();
            }
            // S556 C-B6: a confirm sheet belongs to the page that raised it; if the page changed anyway,
            // cancel it rather than leaving confirmOpen() true (it would block '?' and auto-off elsewhere).
            if (page_now != core.router().current() && settings_frame.confirmOpen()) {
                if (g_confirm_target == ConfirmTarget::RptrSavedLogin) clearRptrSavedLoginPassword();
                settings_frame.cancelConfirm();
                dirty = true;
            }
            // S529 M1: every ENTRY to RPTR starts the LIST at row 0 — focus and the page-local scroll. This
            // catches every door (symbol keys, Launcher, router history) after the switch and before the draw.
            // Map › Manage raises the keep-flag because landing on a named repeater is its whole purpose.
            if (page_now != tm::Page::Rptr && core.router().current() == tm::Page::Rptr) {
                if (!g_rptr_keep_focus_on_entry) {
                    g_rptr_focus           = 0;
                    g_rptr_focus_key_valid = false;
                }
                g_rptr_keep_focus_on_entry = false;
                om::ui::rptrListResetScroll();
                dirty = true;
            }
            // S556 B-I2: leaving the RPTR page closes its Ping sheet and stops waiting (same rule as the
            // Nodes Ping sheet's Esc: packets already sent cannot be recalled).
            if (page_now == tm::Page::Rptr && core.router().current() != tm::Page::Rptr && g_rptr_ping_open) {
                om::rptrlink::pingCancel();
                clearPingPasswordEntry();
                g_rptr_ping_open   = false;
                g_rptr_ping_scroll = 0;
                dirty = true;
            }
            // S526 review (Claude): pick mode belongs to the Map page. Enter/Esc end it (endMapPick); any OTHER
            // way off the page must not leave it half-active for the next visit or a stale Settings return.
            if (map_pick && core.router().current() != tm::Page::Map) {
                map_pick                 = false;
                map_pick_return_settings = false;
                map_pick_door            = om::ui::PickDoor::None;   // S552-Q: clear the door flag too
                ESP_LOGW(TAG, "map: pick mode ended by leaving the Map page");
            }
            // S552-Q: the Position source pop-up belongs to the Map page; any other way off closes it.
            if (map_pos_popup && core.router().current() != tm::Page::Map) {
                map_pos_popup = false;
                ESP_LOGW(TAG, "map: position source popup closed by leaving the Map page");
            }
            if (leave_confirm_open && core.router().current() != tm::Page::Launcher) leave_confirm_open = false;
        }

        // A tile the worker finished: repaint, so the map fills in from the centre out while the keys stay live.
        // S556 D-B3: while the screen is off no frame is composed; the wake path sets dirty and redraws.
        if (!g_screen_power.off && om::maplink::takeLanded() && core.router().current() == tm::Page::Map)
            dirty = true;
        // S525 r4: the 'p' centre mark lives 2 s; this pass clears it and repaints exactly once.
        if (map_my_centre_until_ms != 0 && core.router().current() == tm::Page::Map) {
            const uint32_t mynow = (uint32_t)(esp_timer_get_time() / 1000);
            if ((int32_t)(mynow - map_my_centre_until_ms) >= 0) {
                map_my_centre_until_ms = 0;
                dirty                  = true;
            }
        }
        // S524 r5: new traffic while the HEARD panel (or the trace overlay) is on screen. The ring's rev is the
        // one counter, so a duplicate copy bumping a row also repaints its +n.
        {
            const bool map_now  = core.router().current() == tm::Page::Map;
            const bool trace_ok = map_traces && map_now && !g_screen_power.off;
            // The rev is read whenever T is on, even away or dark: rows that arrive then must be MARKED SEEN so
            // returning to the Map cannot replay them ("animations queued while away are dropped, not replayed").
            if (map_traces || (map_now && map_panel_open)) {
                static uint32_t s_rx_rev = 0;
                const uint32_t  rev      = om::mc::rxLogRevision();
                if (rev != s_rx_rev) {
                    s_rx_rev = rev;
                    if (map_now) dirty = true;   // the panel's +n and the repaint only matter on screen
                    // S525 r3: every NEWLY heard row the panel would list starts its animation ONCE, here on the
                    // main task (the engine is main-task only). While away or dark: mark seen, queue nothing.
                    if (trace_ok)
                        om::ui::mapTracesFeed((uint32_t)(esp_timer_get_time() / 1000), map_show_all);
                    else if (map_traces)
                        om::ui::mapTracesMarkSeenAndDrop(map_show_all);
                }
            }
            // Leaving the Map page (or the screen going off) with T on: drop what is queued, remember the rows.
            static bool s_trace_armed = false;
            if (!trace_ok && s_trace_armed) om::ui::mapTracesMarkSeenAndDrop(map_show_all);
            s_trace_armed = trace_ok;
            // 20 fps while a route animates: the loop must come back for the next frame.
            if (trace_ok && om::ui::mapTraceAnimating()) dirty = true;
        }
        if (om::ui::noticeNeedsRepaint()) dirty = true;   // S513 (Claude): a notice set by the radio task, or one that ran out

        // ---- S516/EST-478: the volume keys' two clocks, once per pass.
        //  * the coalesced NVS write fires ~2 s after the last press (never per press);
        //  * the 1.5 s pop-up going away is one repaint of the page underneath.
        {
            const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (!powering_off) om::soundstore::volumeTick(now_ms);   // S525: no NEW NVS write after PowerOff
            if (!powering_off) om::brightstore::tick(now_ms);        // S525 r6: the brightness byte, same rule
            if (!powering_off) om::msgsizestore::tick(now_ms);       // S555: the message size byte, same rule
            if (om::ui::volumePopupTick(now_ms)) dirty = true;
        }

        // ---- S515/EST-467: the new-message pop-up's rules, on the MAIN task (core/msg_popup.h decides).
        // The open chat's identity is passed in so "not while that same chat is on screen" is a comparison,
        // not a page lookup; screen-off drops a message instead of queueing it for later.
        {
            const tm::Page pnow      = core.router().current();
            const bool     chat_now  = (pnow == tm::Page::Chat && chat_open);
            om::ui::PopupChat pchat  = om::ui::PopupChat::None;
            uint8_t           pchan  = 0;
            const uint8_t*    ppeer  = nullptr;
            if (chat_now) {
                if (chat_dm_open) {
                    pchat = om::ui::PopupChat::Dm;
                    ppeer = chat_dm_pub;
                } else {
                    pchat = om::ui::PopupChat::Channel;
                    pchan = (uint8_t)chat_focus;
                }
            }
            const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (om::ui::msgPopupPoll(now_ms, g_screen_power.off, chat_now, pchat, pchan, ppeer)) dirty = true;
            if (om::ui::msgPopupNeedsRepaint()) dirty = true;
        }

        if (xTaskGetTickCount() - lastPoll > pdMS_TO_TICKS(2000)) {
            lastPoll = xTaskGetTickCount();
            // S530 P10: remember what the bar SHOWS before the poll, so a static page is not repainted
            // every 2 s. The icons have their own statusIconsNeedsRepaint() below; S551-F: the clock has
            // its own 1 Hz check after this poll.
            char    old_right[sizeof(view.right_head)];
            snprintf(old_right, sizeof(old_right), "%s", view.right_head);
            const int  old_batt     = view.battery_pct;
            const bool old_charging = view.charging;
            char       old_uptime[sizeof(om_uptime)];
            snprintf(old_uptime, sizeof(old_uptime), "%s", om_uptime);
            batteryPoll();
            batteryStrings(battery, sizeof(battery), &charging);
            view.battery_pct = g_batt.battery_available ? (int)(g_batt.remaining_percentage + 0.5f) : -1;
            view.charging    = charging;
            // Step 3a: the status bar carries the radio's live state and packet counters.
            view.right_head = om::radio::statusText();
            // A message that arrives while its channel is open is being READ, not waiting: the badge means
            // "you have not seen this", and you are looking at it (Filip, S502). The seen point on the card moves
            // with it, so after a restart it is still read (S503) — and it only costs a write when it moved.
            // S525: both calls append a seen point to the SD card, so they stop once the goodbye has started.
            // S556 D-B4: with the screen OFF nobody is looking at the open chat, so it must not mark new
            // messages read (the LED keeps blinking and unread survives a power-off while dark). The first
            // poll after the screen wakes marks them read.
            if (!powering_off && !g_screen_power.off && chat_open &&
                core.router().current() == tm::Page::Chat) {
                if (chat_dm_open) om::mc::noteDmRead(chat_dm_pub);
                else om::mc::noteChannelRead((uint8_t)chat_focus);
            }
            // S530 P8: at most one SD append per 30 s while a seen point moved; leaving a chat forces it.
            // S556 D-B4: no seen-point write while the screen is off (power-off flushes on exit).
            if (!powering_off && !g_screen_power.off) om::mc::flushSeenPoints(false);
            // S502: apply a time the radio task heard (and correct the CH32 RTC / store the floor), then show it.
            // S525: the floor is an NVS write; no NEW write after the goodbye has started.
            char old_source[16];
            snprintf(old_source, sizeof(old_source), "%s", om::time_source::currentSource());
            if (!powering_off) om::time_source::service();
            // S535 round V: freshness first-fix/fix-lost logs, the minute summary, and the GPS clock rule.
            if (!powering_off && om::gpslink::service()) dirty = true;
            // S552 K5: a GPS or mesh adoption changes the source label; repaint it even on Settings.
            if (strcmp(old_source, om::time_source::currentSource()) != 0) dirty = true;
            // S552-L: the Launcher's head shows right_head, so that is page content; the battery and
            // charging values are status-bar only and take the strip path when nothing else changed.
            if (strcmp(old_right, view.right_head) != 0) dirty = true;
            if (old_batt != view.battery_pct || old_charging != view.charging) status_dirty = true;
            // S530 (Claude's review of P10): the pages with live lists keep the 2 s repaint. Their rows show
            // ages that move with time alone ("45 s", "3 min ago" on Nodes, RPTR, Chat cards, the Map's
            // NODES tab), and a message landing in the OPEN chat raises no pop-up, so before v130 this poll
            // was what put it on screen. Only pages with nothing time-dependent (Settings) stay quiet.
            {
                // S556 D-B3: no page work while the screen is off; the wake path repaints the page.
                const tm::Page live_pg = core.router().current();
                if (!g_screen_power.off && (live_pg == tm::Page::Nodes || live_pg == tm::Page::Chat ||
                                            live_pg == tm::Page::Map || live_pg == tm::Page::Rptr))
                    dirty = true;
            }
            core.tick();
            refreshOmNumbers();   // the running card's memory + uptime, refreshed with the rest of the chrome
            if (strcmp(old_uptime, om_uptime) != 0) dirty = true;   // only the Launcher shows it
            // S551-F: one memory line 10 s after boot, then every 60 s (log only, no screen output,
            // no allocation, no task -- this is the existing 2 s housekeeping tick).
            {
                const uint32_t up_s = (uint32_t)((esp_timer_get_time() - app_boot_us) / 1000000);
                if (up_s >= next_mem_log_s) {
                    ESP_LOGI("mem",
                             "internal free %u KB, largest block %u KB, min ever %u KB; psram free %u KB, "
                             "largest %u KB; dma-capable free %u KB",
                             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024u),
                             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024u),
                             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024u),
                             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u),
                             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024u),
                             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA) / 1024u));
                    next_mem_log_s = up_s + 60u;
                }
            }
        }

        // ---- S551-F: seconds in the status bar clock. The loop wakes at least every 250 ms, so checking
        // the text each pass reaches the glass within that delay of the wall-clock second. A repaint is
        // requested only when the text CHANGED, i.e. once per second. While the screen is off the clock
        // is not even sampled: no wake, no repaint, no work in power save. The wake path already asks for
        // one repaint, and this block refreshes view.clock before that frame is composed.
        if (!g_screen_power.off) {
            const char* now_clock = clockText();
            if (strcmp(now_clock, view.clock) != 0) {
                snprintf(view.clock, sizeof(view.clock), "%s", now_clock);
                // S552-L: the clock is status-bar only. The loop pushes just the 26 px strip when the
                // previous full frame was this same page; otherwise the repaint rule falls back to full.
                status_dirty = true;
            }
        }

        // S514/EST-447: while the Map page is on screen, a moved view is written at most once a minute. The
        // RULE is core/map_settings.h (time passed in); this only supplies the monotonic clock and the view.
        // S525: after a PowerOff no NEW SD write may start.
        if (!powering_off && core.router().current() == tm::Page::Map) saveMapLastView(false);

        // S529 N2: FOLLOW, once per pass while the Map page is on screen and the view is placed. A My-position
        // change (the manual pick today, GPS later) re-centres the view at the CURRENT zoom; a cleared position
        // turns FOLLOW off with the one notice. Nothing happens (and nothing is read from flash) when unchanged:
        // loadMyPosition is a cached copy and this is one compare. The first placement is always the START
        // position row's job, so the sync waits for map_wx >= 0.
        // S552-Q: while the Position source pop-up owns the Map, do not re-centre behind it; FOLLOW resumes
        // on the next pass after the pop-up closes.
        // S556 D-B3: FOLLOW does not recentre (or queue tile decodes) in the dark; on wake the same compare
        // sees the movement that happened while dark and recentres once.
        if (!g_screen_power.off && core.router().current() == tm::Page::Map && !map_pos_popup && map_wx >= 0 &&
            map_wy >= 0 && mapFollowSync())
            dirty = true;

        // S513/EST-437: the contact table's one NVS write, on the MAIN task. The radio task only raised a flag;
        // a structural change goes on this pass, last-heard/SNR waits for the blob's 10-minute floor. Cheap when
        // nothing is dirty, which is almost always. S525: stopped once the goodbye has started (the hold's cut
        // may land mid-write; the files are cut-safe, but a new write is not wanted).
        // S552 M3b: while OM Lite is stopped its persist task is quiesced, so start no new write either.
        if (!powering_off && cards[0].running) om::mc::contactsPersistTick();

        // S513/EST-439: the DM retry rule, on the MAIN task — it composes the next attempt and QUEUES it, and
        // marks "no confirmation" when the attempts are spent. True = a message's state moved, so repaint.
        if (om::mc::dmTick()) dirty = true;
        // S533 rR (R4): the split-send outbox's own clock, whatever page is showing (leaving the chat must not
        // stop a draining message). True = a part went out or the 30 s give-up notice was raised.
        // S552 M2: also repaint when the progress text moves or clears, even if outboxTick() reported nothing.
        {
            const bool drain_before = om::mc::outboxDraining();
            const int  part_before  = om::mc::outboxSendingPart();
            if (om::mc::outboxTick()) dirty = true;
            if (om::mc::outboxDraining() != drain_before || om::mc::outboxSendingPart() != part_before)
                dirty = true;
        }
        // S514/EST-456: a ping's reply/timeout and a trace's result arrive from the radio task. The trace result
        // closes the menu (its own sheet takes over); a ping only raises its notice.
        if (om::mc::nodeOpsPoll()) {
            om::ops::TraceView tv;
            if (om::mc::nodeTraceResult(&tv)) {
                node_trace_shown = true;
                node_menu_open   = false;
                node_menu_index  = -1;
            } else {
                node_trace_shown = false;
                om::ui::noticeSet("Trace: no data back", 3000);
            }
            dirty = true;
        }
        // S514/EST-453: the scan window and the login/status deadlines. Also a repaint when a login answer
        // moved the state, so the page cannot sit on "sending" after it was answered.
        {
            const om::rptr::LoginState before = om::rptrlink::login().state;
            om::rptrlink::tick();
            // S527 rA: the map ping's answer/timeout changes the link's serial; repaint its sheet once.
            static uint32_t last_ping_serial = 0;
            const uint32_t  ping_serial      = om::rptrlink::pingSerial();
            if (ping_serial != last_ping_serial) {
                last_ping_serial = ping_serial;
                dirty            = true;
            }
            if (om::rptrlink::login().state != before) {
                dirty = true;
                // S514 (Claude; Filip: "stuck on sending"): the "sending…" note set when the login went out was
                // only cleared on success, and the note wins over the state text, so "no answer" and "refused"
                // could never show. Any state change ends the note.
                g_rptr_note[0] = '\0';
            }
            if (g_rptr_mode == 1 && om::rptrlink::login().loggedIn()) {
                // Logged in: the STATUS view opens and asks for the repeater's own counters once.
                g_rptr_mode = 2;
                g_rptr_note[0] = '\0';
                om::rptrlink::statusRequest(true);
                g_rptr_status_ms = (uint32_t)(esp_timer_get_time() / 1000);
                // EST-470 item 2: READ BEFORE WRITE. The `get` lines go out one at a time from here, so every
                // settings row shows the repeater's REAL value instead of a placeholder.
                // S529 round L: the login reads ONLY the info page's basics - name, lat, lon, repeat, tx and
                // radio (six lines). Owner info and Power save are read by `r` on their row, or by `a`. Each of
                // the status request and these six lines gets ONE automatic retry if its own late window closes.
                om::rptrlink::settingsReadStart(false, true);
                g_rptr_set_focus = -1;
                g_rptr_region_pick = false;   // S528 v113: no picker survives leaving the section
                g_rptr_region_menu = false;
                g_rptr_region_parent_pick = false;
                g_rptr_region_name_edit = false;
                g_rptr_set_edit  = false;
                dirty = true;
            }
            if (g_rptr_mode == 2) {
                static uint32_t last_status_serial = 0;
                const uint32_t ss = om::rptrlink::statusSerial();
                if (ss != last_status_serial) {
                    last_status_serial = ss;
                    g_rptr_status_ms = (uint32_t)(esp_timer_get_time() / 1000);
                    dirty = true;
                }
                // EST-470: a settings value or an answer arrived on the radio task. The answer also goes to the
                // shared notice line, so it is seen from anywhere on the page and not only by the row it changed.
                uint32_t set_serial = 0;
                uint32_t ans_serial = 0;
                char     answer[96] = "";
                bool     answer_bad = false;
                om::rptrlink::lock();
                set_serial = om::rptrlink::settingsSerial();
                ans_serial = om::rptrlink::answerSerial();
                snprintf(answer, sizeof(answer), "%s", om::rptrlink::lastAnswer());
                answer_bad = om::rptrlink::lastAnswerBad();
                om::rptrlink::unlock();
                static uint32_t last_set_serial = 0;
                if (set_serial != last_set_serial) {
                    last_set_serial = set_serial;
                    dirty = true;
                }
                if (ans_serial != g_rptr_answer_seen) {
                    g_rptr_answer_seen = ans_serial;
                    if (answer[0] != '\0') {
                        om::ui::noticeSet(answer, answer_bad ? 4000 : 2500);
                    }
                    dirty = true;
                }
            } else {
                // Leaving the status view (Esc, a reboot, a logout) drops the section's cursor and its draft.
                g_rptr_set_focus = -1;
                g_rptr_region_pick = false;   // S528 v113: no picker survives leaving the section
                g_rptr_region_menu = false;
                g_rptr_region_parent_pick = false;
                g_rptr_region_name_edit = false;
                g_rptr_set_edit  = false;
            }
            // S529 round K: Enter on an unread row queued only that row's read. When its value arrives - and
            // the user is still on that row in the logged-in view with no sheet/edit open - replay the SAME
            // Enter body once. A moved focus, a sheet, Esc (which logs out) or an explicit full pass drops it;
            // a line whose deadline and late window close with no answer is dropped with one honest notice,
            // never retried on its own.
            if (g_rptr_enter_pending) {
                const int  pending_row = g_rptr_enter_row;
                const bool sheet_open = settings_frame.confirmOpen() || g_rptr_set_edit ||
                                        g_rptr_region_pick || g_rptr_region_menu ||
                                        g_rptr_region_parent_pick || g_rptr_region_name_edit;
                // A page switch leaves g_rptr_mode at 2 (the session is still logged in), so the page itself
                // must be part of "the user is still there": otherwise an answer could act on another page.
                if (g_rptr_mode != 2 || core.router().current() != tm::Page::Rptr ||
                    g_rptr_set_focus != pending_row || sheet_open) {
                    g_rptr_enter_pending = false;
                    g_rptr_enter_row     = -1;
                } else {
                    char got[128] = "";
                    const bool has_value = rptrRowValue(pending_row, got, sizeof(got));
                    om::rptrlink::SettingsRowReadState read_state = om::rptrlink::SettingsRowReadState::Idle;
                    om::rptrlink::lock();
                    read_state = om::rptrlink::settingsRowReadState();
                    om::rptrlink::unlock();
                    if (has_value) {
                        g_rptr_enter_pending = false;
                        g_rptr_enter_row     = -1;
                        rptrEnterRow(pending_row);
                        dirty = true;
                    } else if (read_state == om::rptrlink::SettingsRowReadState::NoAnswer) {
                        g_rptr_enter_pending = false;
                        g_rptr_enter_row     = -1;
                        om::ui::noticeSet("No answer from the repeater; Enter tries again", 4000);
                        dirty = true;
                    } else if (read_state == om::rptrlink::SettingsRowReadState::Idle) {
                        // Replaced by a full/login pass (or a new session): the row Enter is stale.
                        g_rptr_enter_pending = false;
                        g_rptr_enter_row     = -1;
                    }
                }
            }
            static uint32_t last_scan_serial = 0;
            if (om::rptrlink::found().serial != last_scan_serial) {
                last_scan_serial = om::rptrlink::found().serial;
                dirty = true;
            }
        }

        // ---- S516/EST-482: the top status bar's notification icons, then the Nodes page's frozen order and the
        // NEW-contact ack. The counts come from the SAME functions the chat list's badges use (unreadTotals
        // sums unreadForChannel + dmUnreadForPeer), so an icon and its badge cannot disagree.
        {
            uint8_t  mask      = 0;
            uint32_t unread_all = 0;
            {
                om::mc::StoreLock l;
                static om::mc::UnreadCache unread_cache;   // S530 P5: keyed on rings/read state/store serial
                uint32_t          unread_ch = 0, unread_dm = 0;
                om::mc::unreadTotalsCached(om::mc::messages(), om::mc::readState(), om::mc::channelCount(),
                                           om::mc::dmThreads(), om::mc::contacts(), unread_cache, &unread_ch,
                                           &unread_dm);
                unread_all = unread_ch + unread_dm;
                mask = om::ui::statusIconMask(unread_ch, unread_dm, om::mc::contactsFreshCount(om::mc::contacts()));
            }
            om::ui::statusIconsSet(mask);
            // S535 round V: the GPS cell is drawn while Source != Off; dim = no data/no fix, lit = a fresh fix.
            // S550-C v148: the same snapshot also feeds the "<used>/<in view>" number right of the satellite
            // (empty until any sentence has arrived).
            {
                om::gps::Fix  gfix;
                bool          ghave = false;
                om::gpslink::snapshot(&gfix, &ghave);
                const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
                char           gps_sats[8];
                bool           gps_lit = false;
                om::gps::headerSatsText(gfix, ghave, now_ms, gps_sats, sizeof(gps_sats), &gps_lit);
                om::ui::statusBarGpsSet(om::gpslink::sourceOn(), gps_lit, gps_sats);
            }
            // S515/EST-468 / S516/EST-477: the LED rule reads the SAME unread total as the Chat icon, plus the
            // battery facts the power LED emulates and whether our C6 link is up. The task polls these every
            // 25 ms, so the main loop never does an LED write itself. S516/EST-479: the Settings page flag ends a
            // running colour preview the moment the user leaves Settings, by any key or route.
            om::led::publish(g_screen_power.off, core.router().current() == tm::Page::Settings, unread_all,
                             g_batt.battery_available, g_batt.battery_charging, om::radio::started());
            // A message arriving while the Map (or any page) is on screen raises this with no key press behind
            // it, so the icon appears at the next 250 ms pass. The GPS number/lit uses the same change-only rule.
            if (om::ui::statusIconsNeedsRepaint()) status_dirty = true;   // S552-L strip path
            if (om::ui::statusBarGpsNeedsRepaint()) status_dirty = true;
            // S552 K4: the LoRa radio's honest marker on every page, in a fixed slot.
            om::ui::statusBarRadioSet(om::radio::started(), om::radio::stateText());
            if (om::ui::statusBarRadioNeedsRepaint()) status_dirty = true;   // status-bar slot: strip path
            // S552 K5: dim the clock while the time is only the stored floor.
            om::ui::statusBarClockFloorSet(om::time_source::currentSourceIsFloor());
            if (om::ui::statusBarClockFloorNeedsRepaint()) status_dirty = true;
        }
        {
            const tm::Page pnow   = core.router().current();
            const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (pnow != nodes_page_prev) {
                // Leaving: the one ack write that does not wait for the 5 s floor.
                if (nodes_page_prev == tm::Page::Nodes) om::mc::contactsAckLeave();
                if (pnow == tm::Page::Nodes) {
                    // Entering: RE-SORT (a fresh snapshot of the live order) and start the dwell. Entry alone
                    // acks nothing — the top row is acked after 1.5 s of rest, or by the first key press.
                    int* live = g_nodes_order;
                    int  n;
                    {
                        om::mc::StoreLock l;
                        n = (int)om::mc::contactsOrder(om::mc::contacts(), live, om::mc::kMaxNodes);
                    }
                    om::ui::nodesFrozenBegin(nodes_frozen, live, n);
                    om::ui::nodesAckEnter(nodes_ack, nodes_focus, now_ms);
                }
                nodes_page_prev = pnow;
            }
            if (pnow == tm::Page::Nodes) {
                if (nodes_view_changed) {
                    nodes_view_changed = false;
                    om::ui::nodesAckEnter(nodes_ack, nodes_focus, now_ms);   // a new view's row 0: rest, no ack
                } else if (nodes_key_moved) {
                    nodes_key_moved = false;
                    if (om::ui::nodesAckKeyMoved(nodes_ack, nodes_focus, now_ms) >= 0) {
                        const int si = nodesFocusedStoreIndex();
                        if (si >= 0 && om::mc::contactsAckFresh((size_t)si)) dirty = true;   // the dot goes at once
                    }
                } else {
                    const int row = om::ui::nodesAckTick(nodes_ack, now_ms);
                    if (row >= 0) {
                        int*      shown = g_nodes_shown;
                        const int n     = nodesShownOrder(shown);
                        const int si = (row >= 0 && row < n) ? shown[row] : -1;
                        if (si >= 0 && om::mc::contactsAckFresh((size_t)si)) dirty = true;
                    }
                }
            }
        }

        // S552-L: the screen auto-off timer runs after this pass's input, so a key or power press handled
        // above already restarted it. While the screen is dark step() is a no-op (an incoming message cannot
        // wake it: the same key-lock rule as the power button). "Sleep now" sets the very same dark state
        // the power-button tap sets and calls the same screenLightsOff() (display + keyboard backlight).
        if (!g_screen_power.off && !powering_off) {
            const uint32_t idle_now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (g_screen_idle.step(idle_now_ms, true, idleBlockersNow())) {
                g_screen_power.off = true;
                applyScreenSleep(" (auto-off)");
            }
        }

        // S552-L: decide between the full page path and the status-bar-only strip. A page change, any
        // page-content change, a dark-to-lit wake with no full frame yet, or a missing strip buffer all
        // fall back to the full path; only a status-bar-only change after a full present of THIS page
        // takes the strip. S556 D-B3: while the screen is dark NOTHING is composed (a dark page would waste
        // CPU/PSRAM on the map's showView/tile decode for a frame nobody sees); `dirty` stays set and the
        // power-button wake sets it again, so the first lit pass draws the full page correctly.
        const tm::Page draw_page = core.router().current();
        const om::ui::RepaintMode repaint_mode =
            repaint.decide(dirty, status_dirty, !g_screen_power.off, g_screen.stripsAvailable(), (int)draw_page);
        const bool full_needed =
            !drain_more && !g_screen_power.off && (dirty || repaint_mode == om::ui::RepaintMode::Full);
        const bool strip_needed = !drain_more && repaint_mode == om::ui::RepaintMode::Strip;

        if (full_needed) {
            const int64_t compose_t0 = esp_timer_get_time();
            switch (core.router().current()) {
                case tm::Page::Launcher:
                    view.focused = menu_focus;
                    // The notice is only in the view while it is live (EST-428), so the drawer needs no clock:
                    // when it lapses, the head's right slot is the core line again.
                    view.notice = (launcher_notice[0] != '\0' && esp_timer_get_time() < launcher_notice_until_us)
                                      ? launcher_notice
                                      : nullptr;
                    drawLauncher(g_screen, view);
                    if (leave_confirm_open) {
                        om::ui::SettingsView sv;   // 96 B: only the shared sheet's fields are read
                        sv.confirm        = true;
                        sv.confirm_title  = "Reboot to launcher?";
                        // S526 rB (the user: "Leave" reads as leaving the mesh): the action is a REBOOT into
                        // the launcher. Measured with the sheet's Face::Body (sans_body13): 799 px in all,
                        // wrapping at the sheet's 596 px (and its 79-byte line buffer) into 521 + 278 px,
                        // two of the three body lines.
                        // S556 A-B6 / F1b: Power off from this sheet and Reboot both drop what is not sent yet
                        // and abandon unconfirmed DMs; say both on the same confirm screen when there is any
                        // ("1 message not sent yet", "1 DM not confirmed yet", or both joined with ", ").
                        // S556 F1b: static so the buffer outlives the draw (sv.confirm_text points at it); the
                        // longest joined line is about 178 bytes including the surrounding sentence.
                        static char leave_text[224];
                        const int   unsent      = om::mc::unsentMessageCount();
                        const int   unconfirmed = om::mc::unconfirmedDmCount();
                        if (unsent > 0 || unconfirmed > 0) {
                            char line[64];
                            om::mc::unsentMessageText(line, sizeof(line), unsent, unconfirmed);
                            snprintf(leave_text, sizeof(leave_text),
                                     "Reboot: restart into the launcher menu. Power off: switch the Tanmatsu off. OM Lite is off the mesh until you start it again. %s.",
                                     line);
                            sv.confirm_text = leave_text;
                        } else {
                            sv.confirm_text = "Reboot: restart into the launcher menu. Power off: switch the Tanmatsu off. OM Lite is off the mesh until you start it again.";
                        }
                        sv.confirm_apply  = "Reboot";
                        sv.confirm_danger = false;
                        // S525: the sheet's ONLY third button. Cancel left, Power off middle, Reboot right; the
                        // sheet opens on Reboot (Filip's rule for this sheet).
                        sv.confirm_alt    = "Power off";
                        sv.confirm_pick   = leave_confirm_pick;
                        sv.confirm_cancel = (leave_confirm_pick == om::ui::kConfirmPickCancel);
                        om::ui::drawConfirmSheet(g_screen, sv);
                    } else if (g_confirm_target == ConfirmTarget::Advert && settings_frame.confirmOpen()) {
                        // S526 rC: the 'a' key's three-button sheet over the menu.
                        om::ui::SettingsView sv;
                        sv.confirm        = true;
                        sv.confirm_title  = g_confirm_title;
                        sv.confirm_text   = g_confirm_text;
                        sv.confirm_apply  = g_confirm_apply;
                        sv.confirm_alt    = g_confirm_alt;
                        sv.confirm_pick   = settings_frame.confirm_pick;
                        sv.confirm_cancel = settings_frame.confirm_cancel;
                        sv.confirm_danger = false;
                        om::ui::drawConfirmSheet(g_screen, sv);
                    }
                    break;
                case tm::Page::Nodes:
                    drawNodesPage();
                    break;
                case tm::Page::Chat:
                    drawChatPage();
                    break;
                case tm::Page::Map:
                    drawMapPage();
                    break;
                case tm::Page::Rptr:
                    drawRptrPage();
                    break;
                case tm::Page::Settings:
                    drawSettingsPage();
                    break;
                default:
                    drawPlaceholder(core.router().current());
                    break;
            }
            const long compose_us = (long)(esp_timer_get_time() - compose_t0);
            // S515/EST-461: while the screen is OFF the frame is still COMPOSED (the state stays current), but
            // it is not pushed to the panel. The backlights are at 0, so a blit would be invisible work.
            if (!g_screen_power.off) {
                const int64_t present_t0 = esp_timer_get_time();
                const bool    shown      = g_screen.present();
                const long    present_us = (long)(esp_timer_get_time() - present_t0);
                // S552-L: only a full frame that really reached the panel unlocks the strip path, and only
                // for the page it was drawn for. A refused present forgets any older full frame.
                if (shown)
                    repaint.fullPresented((int)core.router().current());
                else
                    repaint.invalidate();
                // S530 O0: this frame's real cost, for the once-per-5-s summary. Present includes the swap
                // guard when the page composed faster than one panel refresh.
                g_frame_stats.frame(compose_us, present_us);
                // S531 (Claude): compose per page, for the split line below (diagnostic only).
                {
                    const int pg = (int)core.router().current();
                    if (pg >= 0 && pg < (int)tm::Page::Count) {
                        g_split_compose_us[pg] += compose_us > 0 ? compose_us : 0;
                        ++g_split_frames[pg];
                    }
                }
                // On the Map page the panel blit is a big share of a frame (it transposes 384k pixels on the CPU), so
                // it is measured, not assumed: a fill-in only looks smooth if compose + present stays short.
                if (core.router().current() == tm::Page::Map) {
                    // S530 P9: every 50th frame only; the 5 s summary below carries the rest.
                    static uint32_t s_map_frame_no = 0;
                    if ((++s_map_frame_no % 50u) == 0u)
                        ESP_LOGI(TAG, "map frame: present %ld ms", present_us / 1000);
                    // S525 r3: the animation's own cost line, at most once every 5 s while a route is in flight.
                    if (map_traces && om::ui::mapTraceAnimating()) {
                        static uint32_t s_trace_log_ms = 0;
                        const uint32_t  now_ms         = (uint32_t)(esp_timer_get_time() / 1000);
                        if (s_trace_log_ms == 0 || (uint32_t)(now_ms - s_trace_log_ms) >= 5000) {
                            ESP_LOGI("tm/map", "trace frames: %d in flight, compose %ld ms, present %ld ms",
                                     om::ui::mapTraceInFlight(), om::ui::mapTraceLastComposeMs(),
                                     present_us / 1000);
                            s_trace_log_ms = now_ms;
                        }
                    }
                }
            }
            dirty        = false;
            status_dirty = false;
        } else if (strip_needed) {
            // S552-L: only the 26 px status bar changed. Redraw it into the landscape framebuffer and push
            // just that strip; the page's own compose and the 800x480 rotate/swap are skipped entirely.
            const int64_t compose_t0 = esp_timer_get_time();
            drawStatusBar(g_screen, view.clock, view.battery_pct, view.charging);
            const long compose_us = (long)(esp_timer_get_time() - compose_t0);
            const int64_t present_t0 = esp_timer_get_time();
            const bool    shown      = g_screen.presentStrip(0, kTmStatusH);
            const long    present_us = (long)(esp_timer_get_time() - present_t0);
            g_frame_stats.frame(compose_us, present_us);
            status_dirty = false;
            if (!shown) {
                // The strip did not reach the panel: ask for one full repaint on the next pass instead of
                // pretending the bar was updated. (Screen::Split still counts the attempt honestly.)
                dirty = true;
                repaint.invalidate();
            }
        }
        // S530 round O (O0): ONE summary line per 5 s while frames are being drawn, on any page. A window with
        // no frames logs nothing but still restarts, so the next line always covers its own 5 s.
        {
            const uint32_t stats_now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (g_frame_stats.due(stats_now_ms)) {
                char stats_line[256];
                if (g_frame_stats.format(stats_now_ms, stats_line, sizeof(stats_line)) > 0) {
                    ESP_LOGI(TAG, "%s", stats_line);
                    logFrameSplit();   // S531: the second line, where the time goes
                }
                g_frame_stats.reset(stats_now_ms);
                resetFrameSplit();
            }
        }
    }
}
