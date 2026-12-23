idf_build_get_property(idf_target IDF_TARGET)
if("${idf_target}" STREQUAL "esp32p4")
list(APPEND extra_requires esp-hosted-tanmatsu)
endif()

# Our app. Project shape and the `esp-hosted-tanmatsu` requirement are the vendor template's
# (tanmatsu-template/main/CMakeLists.txt); `core/` is our host-tested core as its own component.
idf_component_register(
    SRCS
        "main.cpp"
        "font.cpp"
        # S514/EST-457: the emoji subset blob (tools/mkemoji_subset.py) handed to core/emoji.cpp.
        "emoji_blob.cpp"
        # S529 M3: the Super key's picker sheet (state in core/emoji_picker.*, host-tested).
        "emoji_sheet.cpp"
        "screen.cpp"
        # S551-D: the animated boot splash (deep space mesh, scaled to 800x480; rules in core/boot_splash_logic.*).
        "boot_splash.cpp"
        "launcher_page.cpp"
        "radio_link.cpp"
        # S534: the live radio plan / TX power / path hash / time zone (NVS mcrad).
        "radio_settings.cpp"
        # S534: setenv("TZ")+tzset() alone in a <time.h> TU (no `namespace tm` here).
        "tz_apply.cpp"
        # S502 step 4: the shared chrome (status bar / page head / hint bar) and the two new pages.
        "chrome.cpp"
        "nodes_page.cpp"
        "chat_page.cpp"
        # S502 step 5: the chat history on the SD card (device glue for core/mc_history.*).
        "sd_history.cpp"
        # S502: the app's own clock (RTC / stored floor / a peer's authenticated timestamp).
        "time_source.cpp"
        "mc_link.cpp"
        # S503 step 6 slice 1: the map pack on the card (index search + tile read + JPEG decode).
        "map_link.cpp"
        "map_page.cpp"
        # EST-445: Settings, part 1 (frame + General). The rules are core/settings.h (host-tested).
        "settings_page.cpp"
        # S514/EST-453: RPTR part 1 — the page and the radio/NVS glue (every send goes through mc_link's queue).
        "rptr_page.cpp"
        "rptr_link.cpp"
        # S514/EST-450: the one owner of the I2S channel and the NVS sound settings. The synth itself
        # is compiled from the L2's own firmware/src/sound_synth.cpp in the core component.
        "audio_out.cpp"
        "sound_store.cpp"
        # S515/EST-468: the message LED's NVS choice and low-priority task (rule in core/message_led_rule.h).
        "message_led.cpp"
        # S525 r6: the screen brightness' one NVS byte (rule in core/brightness.h).
        "bright_store.cpp"
        # S555: the open chat's message text size, one NVS byte (rules in core/chat_size.h).
        "msg_size_store.cpp"
        # S552-H: the saved region list's one NVS key (rules in core/region_list.*).
        "region_store.cpp"
        # S526 rC: the REAL Wi-Fi probe task behind the status bar's Wi-Fi icon (rule in core/status_bar.h).
        "wifi_status.cpp"
        # S535 round V: the external GPS — UART1 on CATT/EXP pins, USB host/VCP, one mutex-protected snapshot, clock.
        "gps_link.cpp"
    INCLUDE_DIRS
        "."
    # The six Tanmatsu faces (tools/mkfonts.py -> main/fonts/*.bin, decoded by font.cpp).
    EMBED_FILES
        "fonts/sans_title22.bin"
        "fonts/sans_row17.bin"
        "fonts/sans_body13.bin"
        "fonts/sans_meta12.bin"
        "fonts/sans_hint11.bin"
        "fonts/mono_kv12.bin"
        # The emoji SUBSET (274 Noto cells, 120,576 B), the L2's own layout: 13x13 RGB565 + 4-bit
        # alpha, read by firmware/src/ui/emoji_table.h. tools/mkemoji_subset.py writes it.
        "emoji/emoji_subset.bin"
    PRIV_REQUIRES
        esp_lcd
        fatfs
        esp_jpeg
        esp_driver_jpeg   # S506: the P4's hardware JPEG codec, with esp_jpeg as the fallback
        esp_driver_ppa     # S530 O3: the P4 PPA (SRM) hardware rotate for Screen::present()
        nvs_flash
        bt
        badge-bsp
        tanmatsu-wifi
        tanmatsu-lora
        esp_driver_sdmmc
        sdmmc
        vfs
        esp_driver_usb_serial_jtag   # S530 P9: only log key/map lines when a host is on the USB console
        esp_driver_uart              # S535 round V: UART1 for the external GPS
        wear_levelling   # S515/EST-464: /int is the launcher's locfd partition mounted with wear levelling
        core
        ${extra_requires}
)

# S535 round V: the GPS + USB host pushed the image past the launcher's 2 MiB ota slot. Size-optimise ONLY our
# own app component (not the SDK, not a partition table, not a size limit): the UI code is not in a hot loop that
# needs -Og. This is a compile option, not an sdkconfig size setting.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)

# TEMP (S499): panel calibration build — flip to 0 to get the normal Launcher back.
set(TM_CALIBRATION 0)
if(TM_CALIBRATION)
    idf_build_set_property(COMPILE_OPTIONS "-DTM_CALIBRATION" APPEND)
endif()

idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-variable" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=unused-const-variable" APPEND)

# The palette is the L2's, parsed nowhere else: `launcher_page.cpp` includes
# ../../firmware/src/ui/theme.h directly (one source of truth; the L2 build is not touched by reading it).
