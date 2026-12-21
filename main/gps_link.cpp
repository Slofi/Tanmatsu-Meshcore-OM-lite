// SPDX-License-Identifier: MIT
// S535 round V: the device glue for the external GPS. See main/gps_link.h and core/gps.h.
#include "gps_link.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usb/vcp_ch34x.h"   // the C API: no C++ exceptions, so no .eh_frame cost on the app
#include "usb/vcp_cp210x.h"
#include "usb/vcp_ftdi.h"

extern "C" {
#include "bsp/power.h"
}

#include "map_link.h"       // the stored PICKED record (mcset/mylat/mylon/myset)
#include "time_source.h"    // the ONE clock path (system clock + CH32 RTC + NVS floor)

namespace om {
namespace gpslink {
namespace {

const char* TAG = "tm/gps";

constexpr uart_port_t kUartPort = UART_NUM_1;   // the console is USB-Serial-JTAG (CONFIG_ESP_CONSOLE_UART_NUM -1)
constexpr int          kUartRxBuf = 2048;
constexpr int          kGpsTaskStack = 4096;
constexpr int          kUsbTaskStack = 8192;
constexpr int          kUsbRing = 4096;

Settings g_settings;

// The ONE snapshot the UI reads. A real mutex: the GPS tasks write, the main/UI task copies. The radio/UI never
// parse a line themselves.
SemaphoreHandle_t g_fix_lock = nullptr;
gps::Fix          g_fix;
bool              g_have_data = false;

volatile bool g_task_stop = false;
volatile bool g_task_running = false;
uint8_t       g_running_source = 0;
TaskHandle_t  g_uart_task = nullptr;
TaskHandle_t  g_usb_task  = nullptr;

// Main-task state for the state-change log lines and the once-a-minute summary.
bool     g_last_fresh = false;
uint32_t g_summary_ms = 0;
bool     g_clock_set_valid = false;
uint32_t g_clock_set_mono_s = 0;
uint32_t g_last_clock_epoch = 0;
char     g_last_status[64] = {};
bool     g_status_valid = false;
uint32_t g_last_age_s = 0;
bool     g_age_valid = false;

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }
uint32_t monoSeconds() { return (uint32_t)(esp_timer_get_time() / 1000000); }

bool baudAllowed(uint32_t b) {
    if (b == 0) return true;
    for (uint8_t i = 0; i < gps::kAutoBaudCount; ++i)
        if (gps::kAutoBaudCandidates[i] == b) return true;
    return false;
}

bool nvsWriteU8(const char* key, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u8(h, key, v);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK;
}

bool nvsWriteU32(const char* key, uint32_t v) {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r = nvs_set_u32(h, key, v);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK;
}

void loadSettings() {
    g_settings = Settings{};
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t  u8 = 0;
    uint32_t u32 = 0;
    if (nvs_get_u8(h, "src", &u8) == ESP_OK && u8 <= 2) g_settings.source = u8;
    if (nvs_get_u8(h, "pos", &u8) == ESP_OK && u8 <= 1) g_settings.pos_choice = u8;
    if (nvs_get_u8(h, "urx", &u8) == ESP_OK && gps::gpsGpioAllowed(u8)) g_settings.rx_gpio = u8;
    if (nvs_get_u8(h, "utx", &u8) == ESP_OK && gps::gpsGpioAllowed(u8)) g_settings.tx_gpio = u8;
    if (nvs_get_u32(h, "baud", &u32) == ESP_OK && baudAllowed(u32)) g_settings.baud = u32;
    if (nvs_get_u32(h, "clk", &u32) == ESP_OK) g_last_clock_epoch = u32;
    nvs_close(h);
}

// ----------------------------------------------------------------------------------------------- parser glue
void resetSnapshot() {
    if (g_fix_lock == nullptr) return;
    xSemaphoreTake(g_fix_lock, portMAX_DELAY);
    g_fix        = gps::Fix{};
    g_have_data  = false;
    xSemaphoreGive(g_fix_lock);
}

void feedLine(const char* line) {
    const bool checksum_ok = gps::nmeaChecksumOk(line);
    if (!checksum_ok) return;
    if (g_fix_lock == nullptr) return;
    xSemaphoreTake(g_fix_lock, portMAX_DELAY);
    const bool known = gps::applyNmea(g_fix, line, nowMs());
    if (known) g_have_data = true;
    xSemaphoreGive(g_fix_lock);
}

// ---------------------------------------------------------------------------------------------------- UART1
// S550: one CASIC query proves the TX wire. Sent once when the baud is known (fixed at start, or the first
// auto-baud lock); ONLY the firmware answer ($GPTXT/$GNTXT whose text field starts with "SW=") within 3 s
// proves it. Unsolicited TXT lines (antenna status, the power-up banner) are counted, never taken as the
// answer and never end the window. The check never blocks or delays the NMEA parsing, and no other bytes are
// ever written.
constexpr char     kPcas06Query[]    = "$PCAS06,0*1B\r\n";   // AT6558R: query firmware/product info
constexpr uint32_t kPcas06WindowMs   = 3000u;

void uartTask(void* arg) {
    (void)arg;
    gps::LineAssembler asm_;
    gps::AutoBaud      ab;
    const bool         auto_baud = g_settings.baud == 0;
    bool baud_logged = false;
    bool proof_sent = false;
    bool proof_done = false;
    uint32_t proof_ms = 0;
    unsigned other_txt_count = 0;
    char     last_other_txt[41] = {};

    auto copyTxtText = [](const gps::NmeaFields& nf, char* out, size_t cap) {
        if (out == nullptr || cap == 0) return;
        out[0] = '\0';
        if (nf.count <= 4 || nf.field[4].p == nullptr) return;
        size_t len = nf.field[4].n;
        if (len > cap - 1) len = cap - 1;
        memcpy(out, nf.field[4].p, len);
        out[len] = '\0';
    };
    auto sendPcas06 = [&]() {
        if (proof_sent) return;
        proof_sent = true;
        proof_ms = nowMs();
        (void)uart_write_bytes(kUartPort, kPcas06Query, strlen(kPcas06Query));
    };
    auto checkPcas06Answer = [&](const char* line) {
        if (!proof_sent || proof_done) return;
        if ((uint32_t)(nowMs() - proof_ms) >= kPcas06WindowMs) return;
        gps::NmeaFields nf;
        if (!gps::parseNmea(line, &nf)) return;
        if (strcmp(nf.type, "TXT") != 0) return;
        if (gps::isPcas06Answer(nf)) {
            char text[61] = {};
            copyTxtText(nf, text, sizeof(text));
            proof_done = true;
            ESP_LOGI(TAG, "TX wire OK: module answered PCAS06: %s", text);
            return;
        }
        // Unsolicited TXT (antenna status, power-up banner): count it, keep waiting for the SW= answer.
        ++other_txt_count;
        copyTxtText(nf, last_other_txt, sizeof(last_other_txt));
    };

    if (auto_baud) {
        gps::autoBaudBegin(ab, nowMs());
        ESP_LOGI(TAG, "UART1 on RX GPIO%u / TX GPIO%u: Auto baud (tries 9600, 38400, 115200, 4800, 57600)",
                 (unsigned)g_settings.rx_gpio, (unsigned)g_settings.tx_gpio);
    } else {
        ESP_LOGI(TAG, "UART1 on RX GPIO%u / TX GPIO%u: %u baud", (unsigned)g_settings.rx_gpio,
                 (unsigned)g_settings.tx_gpio, (unsigned)g_settings.baud);
        sendPcas06();
    }
    uint32_t last_tick = nowMs();
    while (!g_task_stop) {
        uint8_t buf[128];
        const int n = uart_read_bytes(kUartPort, buf, sizeof(buf), pdMS_TO_TICKS(20));
        if (n > 0) {
            char line[gps::kLineMax];
            for (int i = 0; i < n; ++i) {
                const int r = gps::assemblerFeed(asm_, buf[i], line, sizeof(line));
                if (r != 1) continue;
                const bool ok = gps::nmeaChecksumOk(line);
                if (ok) checkPcas06Answer(line);
                if (auto_baud) {
                    if (gps::autoBaudSentence(ab, ok, nowMs()) == gps::AutoBaudResult::Retune) {
                        uart_set_baudrate(kUartPort, gps::autoBaudCandidate(ab));
                        uart_flush_input(kUartPort);
                        gps::assemblerReset(asm_);
                        baud_logged = false;
                        ESP_LOGI(TAG, "UART1 auto baud: trying %u", (unsigned)gps::autoBaudCandidate(ab));
                    }
                    if (ok && ab.locked && !baud_logged) {
                        // One line per lock, not one per sentence.
                        baud_logged = true;
                        ESP_LOGI(TAG, "UART1 auto baud: %u found (2 valid NMEA sentences)",
                                 (unsigned)ab.baud);
                        sendPcas06();
                    }
                }
                feedLine(line);
            }
        }
        const uint32_t t = nowMs();
        if (proof_sent && !proof_done && (uint32_t)(t - proof_ms) >= kPcas06WindowMs) {
            proof_done = true;
            ESP_LOGI(TAG,
                     "no answer to PCAS06 in 3 s (TX wire, or the module does not answer this query); "
                     "other TXT lines seen: %u, last: %s",
                     other_txt_count, other_txt_count ? last_other_txt : "(none)");
        }
        if (auto_baud && (uint32_t)(t - last_tick) >= 100u) {
            last_tick = t;
            if (gps::autoBaudTick(ab, t) == gps::AutoBaudResult::Retune) {
                uart_set_baudrate(kUartPort, gps::autoBaudCandidate(ab));
                uart_flush_input(kUartPort);
                gps::assemblerReset(asm_);
                baud_logged = false;
                ESP_LOGI(TAG, "UART1 auto baud: %s, trying %u",
                         ab.locked ? "silence" : "no sentences", (unsigned)gps::autoBaudCandidate(ab));
            }
        }
    }
    g_task_running = false;
    vTaskDelete(nullptr);
}

bool stopTransport() {
    if (!g_task_running) {
        g_uart_task = nullptr;
        g_usb_task  = nullptr;
        g_running_source = 0;
        g_task_stop = false;
        return true;
    }
    g_task_stop = true;
    // The USB task can be inside a 500 ms open attempt for each of CP210x/CH34x/FTDI/CDC; 5 s is a bound, not a
    // guess. If it somehow has not stopped, keep g_task_stop set and let the caller refuse to start a second
    // transport: two owners of UART1 or the USB host is worse than a row that says it did not apply.
    for (int i = 0; i < 500 && g_task_running; ++i) vTaskDelay(pdMS_TO_TICKS(10));
    if (g_task_running) {
        ESP_LOGE(TAG, "transport did not stop in 5 s; refusing to start a second one");
        return false;
    }
    if (g_running_source == (uint8_t)gps::Source::Uart) uart_driver_delete(kUartPort);
    g_uart_task      = nullptr;
    g_usb_task       = nullptr;
    g_running_source = 0;
    g_task_stop      = false;
    ESP_LOGI(TAG, "transport stopped");
    return true;
}

void startUart() {
    if (!pinsSet()) {
        ESP_LOGW(TAG, "UART source: pins not set (RX GPIO%u / TX GPIO%u); no driver installed",
                 (unsigned)g_settings.rx_gpio, (unsigned)g_settings.tx_gpio);
        return;
    }
    resetSnapshot();
    const uint32_t baud = g_settings.baud == 0 ? gps::kAutoBaudCandidates[0] : g_settings.baud;
    uart_config_t cfg = {};
    cfg.baud_rate  = (int)baud;
    cfg.data_bits  = UART_DATA_8_BITS;
    cfg.parity     = UART_PARITY_DISABLE;
    cfg.stop_bits  = UART_STOP_BITS_1;
    cfg.flow_ctrl  = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    esp_err_t r = uart_param_config(kUartPort, &cfg);
    if (r == ESP_OK)
        r = uart_set_pin(kUartPort, g_settings.tx_gpio, g_settings.rx_gpio, UART_PIN_NO_CHANGE,
                         UART_PIN_NO_CHANGE);
    if (r == ESP_OK) r = uart_driver_install(kUartPort, kUartRxBuf, 0, 0, nullptr, 0);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "UART1 install failed: %s", esp_err_to_name(r));
        if (uart_is_driver_installed(kUartPort)) uart_driver_delete(kUartPort);
        return;
    }
    uart_flush_input(kUartPort);
    g_task_stop      = false;
    g_task_running   = true;
    g_running_source = (uint8_t)gps::Source::Uart;
    if (xTaskCreate(uartTask, "gps_uart", kGpsTaskStack, nullptr, 0, &g_uart_task) != pdPASS) {
        ESP_LOGE(TAG, "UART1 GPS task could not be created");
        uart_driver_delete(kUartPort);
        g_task_running = false;
    }
}

// ---------------------------------------------------------------------------------------------------- USB
portMUX_TYPE g_usb_mux = portMUX_INITIALIZER_UNLOCKED;
uint8_t      g_usb_ring[kUsbRing];
size_t       g_usb_head = 0, g_usb_tail = 0;
uint32_t     g_usb_dropped = 0;
volatile bool g_usb_disconnected = false;
SemaphoreHandle_t g_usb_sem = nullptr;

void usbRingPush(const uint8_t* data, size_t len) {
    if (data == nullptr) return;
    taskENTER_CRITICAL(&g_usb_mux);
    for (size_t i = 0; i < len; ++i) {
        const size_t next = (g_usb_head + 1) % kUsbRing;
        if (next == g_usb_tail) {
            ++g_usb_dropped;
            break;
        }
        g_usb_ring[g_usb_head] = data[i];
        g_usb_head = next;
    }
    taskEXIT_CRITICAL(&g_usb_mux);
}

size_t usbRingPop(uint8_t* out, size_t cap) {
    size_t n = 0;
    taskENTER_CRITICAL(&g_usb_mux);
    while (n < cap && g_usb_tail != g_usb_head) {
        out[n++] = g_usb_ring[g_usb_tail];
        g_usb_tail = (g_usb_tail + 1) % kUsbRing;
    }
    taskEXIT_CRITICAL(&g_usb_mux);
    return n;
}

bool onUsbData(const uint8_t* data, size_t len, void* arg) {
    (void)arg;
    usbRingPush(data, len);
    return true;
}

void onUsbEvent(const cdc_acm_host_dev_event_data_t* event, void* user_ctx) {
    (void)user_ctx;
    if (event == nullptr) return;
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        g_usb_disconnected = true;
        if (g_usb_sem != nullptr) xSemaphoreGive(g_usb_sem);
    } else if (event->type == CDC_ACM_HOST_ERROR) {
        ESP_LOGW(TAG, "USB CDC error %d", event->data.error);
    }
}

void usbSetCoding(cdc_acm_dev_hdl_t raw, uint32_t baud) {
    if (baud == 0 || raw == nullptr) return;
    cdc_acm_line_coding_t lc = {};
    lc.dwDTERate   = baud;
    lc.bCharFormat = 0;   // 1 stop bit
    lc.bParityType = 0;   // none
    lc.bDataBits   = 8;
    (void)cdc_acm_host_line_coding_set(raw, &lc);
}

void usbTask(void* arg) {
    (void)arg;
    if (g_usb_sem == nullptr) g_usb_sem = xSemaphoreCreateBinary();

    const usb_host_config_t host_config = [] {
        usb_host_config_t c = {};
        c.skip_phy_setup = false;
        c.intr_flags     = ESP_INTR_FLAG_LOWMED;
        return c;
    }();
    esp_err_t r = usb_host_install(&host_config);
    ESP_LOGI(TAG, "USB: port power ON (%s), host install %s",
             "only while Source = USB", esp_err_to_name(r));
    if (r != ESP_OK) {
        if (g_usb_sem != nullptr) vSemaphoreDelete(g_usb_sem);
        g_usb_sem = nullptr;
        bsp_power_set_usb_host_boost_enabled(false);
        g_task_running = false;
        vTaskDelete(nullptr);
    }
    (void)cdc_acm_host_install(nullptr);

    gps::LineAssembler asm_;
    gps::AutoBaud      ab;
    const bool         auto_baud = g_settings.baud == 0;
    bool               baud_logged = false;
    if (auto_baud) gps::autoBaudBegin(ab, nowMs());
    uint32_t last_tick = nowMs();

    while (!g_task_stop) {
        g_usb_disconnected = false;
        cdc_acm_dev_hdl_t             raw = nullptr;
        cdc_acm_host_device_config_t  cfg = {};
        cfg.connection_timeout_ms = 500;
        cfg.out_buffer_size       = 512;
        cfg.in_buffer_size        = 512;
        cfg.event_cb              = onUsbEvent;
        cfg.data_cb               = onUsbData;
        cfg.user_arg              = nullptr;

        // The per-chip C drivers first: CP210x, CH34x, FTDI. A plain CDC-ACM device is the last try.
        // PID_AUTO makes each driver probe its own supported PIDs; a miss is ESP_ERR_NOT_FOUND, not a stall.
        const char* chip = "CP210x";
        esp_err_t   oe   = cp210x_vcp_open(CP210X_PID_AUTO, 0, &cfg, &raw);
        if (oe != ESP_OK || raw == nullptr) {
            chip = "CH34x";
            raw  = nullptr;
            oe   = ch34x_vcp_open(CH34X_PID_AUTO, 0, &cfg, &raw);
        }
        if (oe != ESP_OK || raw == nullptr) {
            chip = "FTDI";
            raw  = nullptr;
            oe   = ftdi_vcp_open(FTDI_PID_AUTO, 0, &cfg, &raw);
        }
        if ((oe != ESP_OK || raw == nullptr) && !g_task_stop) {
            chip = "CDC-ACM";
            raw  = nullptr;
            oe   = cdc_acm_host_open(CDC_HOST_ANY_VID, CDC_HOST_ANY_PID, 0, &cfg, &raw);
        }
        if (oe != ESP_OK || raw == nullptr) {
            raw = nullptr;
            uint32_t flags = 0;
            usb_host_lib_handle_events(pdMS_TO_TICKS(50), &flags);
            if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) (void)usb_host_device_free_all();
            continue;
        }
        const uint32_t first_baud = auto_baud ? gps::autoBaudCandidate(ab) : g_settings.baud;
        usbSetCoding(raw, first_baud);
        ESP_LOGI(TAG, "USB GPS attached (%s, %u baud%s)", chip, (unsigned)first_baud,
                 auto_baud ? " auto" : "");

        while (!g_task_stop && !g_usb_disconnected) {
            uint32_t flags = 0;
            usb_host_lib_handle_events(0, &flags);
            uint8_t buf[128];
            const size_t n = usbRingPop(buf, sizeof(buf));
            char line[gps::kLineMax];
            for (size_t i = 0; i < n; ++i) {
                const int rr = gps::assemblerFeed(asm_, buf[i], line, sizeof(line));
                if (rr != 1) continue;
                const bool ok = gps::nmeaChecksumOk(line);
                if (auto_baud && gps::autoBaudSentence(ab, ok, nowMs()) == gps::AutoBaudResult::Retune) {
                    usbSetCoding(raw, gps::autoBaudCandidate(ab));
                    gps::assemblerReset(asm_);
                    baud_logged = false;
                    ESP_LOGI(TAG, "USB auto baud: trying %u", (unsigned)gps::autoBaudCandidate(ab));
                }
                if (ok && auto_baud && ab.locked && !baud_logged) {
                    baud_logged = true;
                    ESP_LOGI(TAG, "USB auto baud: %u found (2 valid NMEA sentences)", (unsigned)ab.baud);
                }
                feedLine(line);
            }
            const uint32_t t = nowMs();
            if (auto_baud && (uint32_t)(t - last_tick) >= 100u) {
                last_tick = t;
                if (gps::autoBaudTick(ab, t) == gps::AutoBaudResult::Retune) {
                    usbSetCoding(raw, gps::autoBaudCandidate(ab));
                    gps::assemblerReset(asm_);
                    baud_logged = false;
                    ESP_LOGI(TAG, "USB auto baud: trying %u", (unsigned)gps::autoBaudCandidate(ab));
                }
            }
            if (g_usb_dropped != 0 && (g_usb_dropped % 1000u) == 0)
                ESP_LOGW(TAG, "USB RX ring full: %u bytes dropped", (unsigned)g_usb_dropped);
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        if (raw != nullptr) (void)cdc_acm_host_close(raw);
        raw = nullptr;
        ESP_LOGI(TAG, "USB GPS detached");
        gps::assemblerReset(asm_);
    }

    (void)cdc_acm_host_uninstall();
    (void)usb_host_uninstall();
    bsp_power_set_usb_host_boost_enabled(false);
    if (g_usb_sem != nullptr) vSemaphoreDelete(g_usb_sem);
    g_usb_sem = nullptr;
    ESP_LOGI(TAG, "USB: host stopped, port power OFF");
    g_task_running = false;
    vTaskDelete(nullptr);
}

void startUsb() {
    resetSnapshot();
    ESP_LOGI(TAG, "USB source: powering the port and starting the host (no USB GPS is testable on this box)");
    esp_err_t pr = bsp_power_set_usb_host_boost_enabled(true);
    if (pr != ESP_OK) ESP_LOGW(TAG, "USB port power: %s", esp_err_to_name(pr));
    g_task_stop      = false;
    g_task_running   = true;
    g_running_source = (uint8_t)gps::Source::Usb;
    if (xTaskCreate(usbTask, "gps_usb", kUsbTaskStack, nullptr, 2, &g_usb_task) != pdPASS) {
        ESP_LOGE(TAG, "USB GPS task could not be created");
        bsp_power_set_usb_host_boost_enabled(false);
        g_task_running = false;
    }
}

void startTransport() {
    resetSnapshot();
    g_last_fresh = false;
    if (g_settings.source == (uint8_t)gps::Source::Uart) {
        startUart();
    } else if (g_settings.source == (uint8_t)gps::Source::Usb) {
        startUsb();
    } else {
        ESP_LOGI(TAG, "GPS source Off: no UART driver, no USB host, no port power");
    }
}

}  // namespace

// ----------------------------------------------------------------------------------------------------- public
bool pinsSet() {
    return gps::gpsGpioAllowed(g_settings.rx_gpio) && gps::gpsGpioAllowed(g_settings.tx_gpio) &&
           g_settings.rx_gpio != g_settings.tx_gpio;
}

const Settings& settings() { return g_settings; }

void begin() {
    if (g_fix_lock == nullptr) g_fix_lock = xSemaphoreCreateMutex();
    loadSettings();
    resetSnapshot();
    ESP_LOGI(TAG, "settings: source %s, position %s, RX GPIO%u, TX GPIO%u, baud %s",
             g_settings.source == 0 ? "Off" : (g_settings.source == 1 ? "UART" : "USB"),
             g_settings.pos_choice == 0 ? "Picked" : "GPS", (unsigned)g_settings.rx_gpio,
             (unsigned)g_settings.tx_gpio,
             g_settings.baud == 0 ? "Auto" : "");
    if (g_settings.baud != 0) ESP_LOGI(TAG, "settings: fixed baud %u", (unsigned)g_settings.baud);
    startTransport();
}

void snapshot(gps::Fix* fix, bool* have_data) {
    if (fix == nullptr) return;
    if (g_fix_lock == nullptr) {
        *fix = gps::Fix{};
        if (have_data != nullptr) *have_data = false;
        return;
    }
    xSemaphoreTake(g_fix_lock, portMAX_DELAY);
    *fix = g_fix;
    if (have_data != nullptr) *have_data = g_have_data;
    xSemaphoreGive(g_fix_lock);
}

const char* statusText(char* out, size_t cap) {
    gps::Fix fix;
    bool     have = false;
    snapshot(&fix, &have);
    return gps::statusText(out, cap, (gps::Source)g_settings.source, pinsSet(), have, fix, nowMs());
}

bool effective(om::map::MyPosition* out, gps::Origin* origin) {
    if (out == nullptr) return false;
    om::map::MyPosition picked;
    om::maplink::loadMyPosition(&picked);
    gps::Position p;
    p.set = picked.set;
    p.lat_e6 = picked.lat_e6;
    p.lon_e6 = picked.lon_e6;
    gps::Fix fix;
    bool     have = false;
    snapshot(&fix, &have);
    const gps::Effective eff =
        gps::choosePosition(g_settings.pos_choice == 1, (gps::Source)g_settings.source, p, fix, nowMs());
    if (origin != nullptr) *origin = eff.origin;
    out->set    = eff.pos.set;
    out->lat_e6 = eff.pos.lat_e6;
    out->lon_e6 = eff.pos.lon_e6;
    return out->set;
}

const char* positionText(char* out, size_t cap) {
    om::map::MyPosition picked;
    om::maplink::loadMyPosition(&picked);
    gps::Position p;
    p.set    = picked.set;
    p.lat_e6 = picked.lat_e6;
    p.lon_e6 = picked.lon_e6;
    gps::Fix fix;
    bool     have = false;
    snapshot(&fix, &have);
    const gps::Effective eff =
        gps::choosePosition(g_settings.pos_choice == 1, (gps::Source)g_settings.source, p, fix, nowMs());
    return gps::positionValueText(out, cap, eff, nowMs());
}

const char* lastClockSetText(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return "";
    if (g_last_clock_epoch == 0) {
        snprintf(out, cap, "never");
        return out;
    }
    om::time_source::hhmmssOf(g_last_clock_epoch, out, cap);
    return out;
}

const char* pinLabelForGpio(uint8_t gpio, char* out, size_t cap) {
    for (int i = 0; i < gps::kGpsPinCount; ++i)
        if (gps::kGpsPins[i].gpio == gpio) return gps::gpsPinLabel(i, out, cap);
    snprintf(out, cap, "not set");
    return out;
}

bool setPositionChoice(bool gps_choice) {
    const uint8_t v = gps_choice ? 1 : 0;
    if (v == g_settings.pos_choice) return true;
    if (!nvsWriteU8("pos", v)) return false;
    g_settings.pos_choice = v;
    ESP_LOGI(TAG, "position source -> %s", v ? "GPS" : "Picked");
    return true;
}

bool setSource(uint8_t source) {
    if (source > 2) return false;
    if (source == g_settings.source) return true;
    if (!nvsWriteU8("src", source)) return false;
    g_settings.source = source;
    ESP_LOGI(TAG, "GPS source -> %s", source == 0 ? "Off" : (source == 1 ? "UART" : "USB"));
    if (!stopTransport()) return false;
    startTransport();
    return true;
}

static const char* pinConnectorForGpio(uint8_t gpio) {
    for (int i = 0; i < gps::kGpsPinCount; ++i)
        if (gps::kGpsPins[i].gpio == gpio) return gps::kGpsPins[i].connector;
    return "?";
}

bool setRxPin(uint8_t gpio) {
    if (!gps::gpsGpioAllowed(gpio) || gpio == g_settings.tx_gpio) return false;
    if (gpio == g_settings.rx_gpio) return true;
    if (!nvsWriteU8("urx", gpio)) return false;
    g_settings.rx_gpio = gpio;
    ESP_LOGI(TAG, "UART RX -> GPIO%u (%s pin; the GPS's TX wire)", (unsigned)gpio,
             pinConnectorForGpio(gpio));
    restart();
    return true;
}

bool setTxPin(uint8_t gpio) {
    if (!gps::gpsGpioAllowed(gpio) || gpio == g_settings.rx_gpio) return false;
    if (gpio == g_settings.tx_gpio) return true;
    if (!nvsWriteU8("utx", gpio)) return false;
    g_settings.tx_gpio = gpio;
    ESP_LOGI(TAG, "UART TX -> GPIO%u (%s pin; the GPS's RX wire)", (unsigned)gpio,
             pinConnectorForGpio(gpio));
    restart();
    return true;
}

bool setBaud(uint32_t baud) {
    if (!baudAllowed(baud)) return false;
    if (baud == g_settings.baud) return true;
    if (!nvsWriteU32("baud", baud)) return false;
    g_settings.baud = baud;
    if (baud == 0) ESP_LOGI(TAG, "UART baud -> Auto");
    else ESP_LOGI(TAG, "UART baud -> %u", (unsigned)baud);
    restart();
    return true;
}

void restart() {
    if (g_settings.source == 0) return;
    if (!stopTransport()) return;
    startTransport();
}

bool service() {
    gps::Fix fix;
    bool     have = false;
    snapshot(&fix, &have);
    const uint32_t now = nowMs();
    const uint32_t mono_s = monoSeconds();
    bool changed = false;

    if (g_settings.source != 0) {
        const bool fresh = gps::fixFresh(fix, now);
        char       st[64];
        gps::statusText(st, sizeof(st), (gps::Source)g_settings.source, pinsSet(), have, fix, now);
        if (fresh && !g_last_fresh) {
            ESP_LOGI(TAG, "GPS fix: %s", st);
            changed = true;
        } else if (!fresh && g_last_fresh) {
            ESP_LOGI(TAG, "GPS fix lost");
            changed = true;
        }
        g_last_fresh = fresh;
        // The info rows are LIVE: a sats/HDOP/status word change or the age moving by a second repaints, but
        // only on this 2 s pass, never per sentence.
        if (!g_status_valid || strcmp(g_last_status, st) != 0) {
            g_status_valid = true;
            snprintf(g_last_status, sizeof(g_last_status), "%s", st);
            changed = true;
        }
        if (have && fix.pos_valid) {
            const uint32_t age = gps::fixAgeS(fix, now);
            if (!g_age_valid || age != g_last_age_s) {
                g_age_valid = true;
                g_last_age_s = age;
                changed = true;
            }
        }

        if (g_summary_ms == 0 || (uint32_t)(now - g_summary_ms) >= 60000u) {
            g_summary_ms = now;
            ESP_LOGI(TAG, "GPS summary: %s, used %u, in view %u, fix age %u s", st, (unsigned)fix.sats,
                     (unsigned)fix.sats_view, (unsigned)gps::fixAgeS(fix, now));
        }

        const gps::ClockPlan plan = gps::clockPlan(fix, om::time_source::haveTime(),
                                                   om::time_source::epochNow(), mono_s, g_clock_set_valid,
                                                   g_clock_set_mono_s);
        if (plan.set) {
            // Throttle the ATTEMPT as well as the success: a GPS time behind the advert floor must not log the
            // refusal on every loop pass (state changes + one summary per minute only).
            g_clock_set_valid  = true;
            g_clock_set_mono_s = mono_s;
            if (om::time_source::setFromGps(plan.epoch)) {
                g_last_clock_epoch = plan.epoch;
                nvsWriteU32("clk", plan.epoch);
                changed = true;
            }
        }
    }

    return changed;
}

}  // namespace gpslink
}  // namespace om
