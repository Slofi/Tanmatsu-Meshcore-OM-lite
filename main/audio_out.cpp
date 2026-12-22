// SPDX-License-Identifier: MIT
// S514/EST-450: the one owner of the Tanmatsu I2S channel. See audio_out.h for the split.
//
// WHY 16 kHz: sound_synth.h fixes kRate = 16000 and its low-pass / alias guard are written for an
// 8 kHz Nyquist. The BSP's own default is 44.1 kHz (targets/tanmatsu/badge_bsp_audio.c,
// initialize_i2s(44100)); playing the same samples at that clock would make every phrase ~2.76x too
// fast and too high. bsp_audio_set_rate() reconfigures only the I2S clock (badge_bsp_audio.c:64-67),
// which is exactly the one thing we need, so begin() asks for 16000 Hz.
//
// THE BSP ALREADY OWNS THE I2C CODEC: bsp_device_initialize() calls bsp_audio_initialize()
// (common/badge_bsp_device.c:84), which takes the primary I2C bus handle (badge_bsp_audio.c:70) and
// configures the ES8156 at 0x08. Calling it again would create a second I2S channel and run the codec
// bring-up twice, so this file takes the published handle and only falls back to the initializer if
// the BSP's attempt failed. The amplifier is a CH32 coprocessor command (badge_bsp_audio.c:103-107),
// the same coprocessor this app power-cycles for the C6, so it is only touched after boot is past.
#include "audio_out.h"

#include <string.h>

#include "bsp/audio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "sound_store.h"
#include "sound_gain.h"       // S528 rD: the Tanmatsu-only "Even out volumes" lift
#include "welcome_sound.h"    // S551-G: the Tanmatsu-only "Space Dawn" welcome renderer

// bsp/audio.h does not declare the initializer (the BSP's own device init declares it in its .c);
// forward-declaring it is what lets us use it as the one fallback when the BSP's handle is missing.
extern "C" esp_err_t bsp_audio_initialize(void);

namespace om {
namespace audioout {
namespace {

const char* TAG = "tm/aud";

constexpr int kQueueLen = 3;   // one playing + a couple waiting; a full queue drops the newest
constexpr int kStageFrames = 256;
// kAmpSettleMs is the header's: a caller that must not cut a phrase short (the S525 shutdown) waits for it too.
constexpr int kTailSilenceMs = 30;
// S552-P: the audio task is normally below the radio (5) and persist (3) tasks, which is fine for a short
// notification but NOT for the long goodbye: a packet's Ed25519 verify or an async flash write can hold the
// CPU past the I2S DMA ring and cut a glitch into the phrase. Space Dusk (and only it) runs at 6 until the
// amplifier is off; the hold path's Soft Lo keeps its existing priority/scheduling.
constexpr UBaseType_t kAudioTaskPriority = 2;
constexpr UBaseType_t kGoodbyePriority   = 6;
// S516/EST-478: the volume tick's own floor. The key repeat is capped at ~6/s, so this is only a guard
// against a repeat arriving twice; it is separate from the 400 ms notification gate.
constexpr uint32_t kVolumeTickGapMs = 100;

struct PlayRequest {
  uint8_t sound;
  uint8_t event;
};

i2s_chan_handle_t s_i2s = nullptr;
QueueHandle_t     s_queue = nullptr;
int16_t*          s_buf = nullptr;
int               s_bufSamples = 0;
bool              s_bufPsram = false;
bool              s_ready = false;
uint32_t          s_lastPlayMs = 0;
uint32_t          s_lastVolumeTickMs = 0;   // S516/EST-478
bool              s_volumeTickEver = false;
uint32_t          s_played = 0;
uint32_t          s_dropped = 0;
// S525 (Claude, after Filip's "there is no sound"): the goodbye phrase is rendered ONCE at begin(), because
// "Soft Lo" takes ~62 ms to render (render_us=61678 in the S524 logs) and the CH32 cuts a hold ~550 ms after
// the press: the v89 hold queued it at +320 ms and the cut came first. A request with this event byte plays
// the ready buffer and skips the render.
constexpr uint8_t kPrerenderedEvent = 0xFF;
int16_t*          s_shutBuf = nullptr;
int               s_shutN   = 0;
int               s_shutPeak = 0;   // S526 rB: the pre-rendered buffer's real peak (the play log used to say 0)
// S551-G: the Tanmatsu-only welcome, pre-rendered ONCE at begin() into its own PSRAM buffer (s_buf is the
// audio task's scratch for library sounds and s_shutBuf holds the goodbye). A second request byte plays
// this ready buffer through the same queue and skips the per-play render, exactly like the shutdown path.
constexpr uint8_t kWelcomeEvent = 0xFE;
int16_t*          s_welcomeBuf  = nullptr;
int               s_welcomeN    = 0;
int               s_welcomePeak = 0;
// S552-P: "Space Dusk", the long goodbye, pre-rendered ONCE at begin() into its own PSRAM buffer. Its
// request byte plays this buffer through the same queue, like the short shutdown and the welcome. The I2S
// DMA ring size is measured once too, so the tail can flush every queued descriptor before amp off.
constexpr uint8_t kDuskEvent = 0xFD;
int16_t*          s_duskBuf  = nullptr;
int               s_duskN    = 0;
int               s_duskPeak = 0;
int               s_dmaRingFrames = 0;

uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

bool enqueue(uint8_t sound, uint8_t event) {
  if (s_queue == nullptr) return false;
  const PlayRequest req{sound, event};
  if (xQueueSend(s_queue, &req, 0) != pdTRUE) {
    ++s_dropped;
    const char* what = (event == kWelcomeEvent)       ? "welcome"
                       : (event == kPrerenderedEvent) ? "shutdown"
                       : (event == kDuskEvent)        ? "shutdown dusk"
                                                      : tm::soundcfg::eventKey((tm::soundcfg::Event)event);
    ESP_LOGW(TAG, "queue full, dropped %s sound %u (%lu dropped)", what, (unsigned)sound,
             (unsigned long)s_dropped);
    return false;
  }
  return true;
}

// The BSP configures the I2S slot as 16-bit STEREO (badge_bsp_audio.c:32-34), so one mono synth
// sample becomes the same value in the left and right slot.
bool writeMono(const int16_t* mono, int n, bool diag = false, int64_t t0_us = 0) {
  static int16_t stage[kStageFrames * 2];
  bool firstLogged = false;
  for (int off = 0; off < n; off += kStageFrames) {
    int frames = n - off;
    if (frames > kStageFrames) frames = kStageFrames;
    for (int i = 0; i < frames; ++i) {
      stage[2 * i]     = mono[off + i];
      stage[2 * i + 1] = mono[off + i];
    }
    size_t    written = 0;
    esp_err_t err = i2s_channel_write(s_i2s, stage, (size_t)frames * 2 * sizeof(int16_t), &written,
                                      pdMS_TO_TICKS(1000));
    if (diag && !firstLogged) {
      firstLogged = true;
      // S525 r4: the silent-power-off diagnostic. Whether the FIRST write even RETURNED separates "the phrase
      // never started" from "the CH32 cut in mid-phrase"; absolute esp_timer ms + ms since the request.
      ESP_LOGI(TAG, "shutdown diag: first i2s write returned %s at %lld ms (+%lld ms), %u frames, written=%u",
               esp_err_to_name(err), (long long)(esp_timer_get_time() / 1000),
               (long long)((esp_timer_get_time() - t0_us) / 1000), (unsigned)frames, (unsigned)written);
    }
    if (err != ESP_OK || written == 0) {
      ESP_LOGW(TAG, "i2s write stopped at %d/%d frames (%s)", off + frames, n, esp_err_to_name(err));
      return false;
    }
  }
  if (diag)
    ESP_LOGI(TAG, "shutdown diag: last i2s write returned at %lld ms (+%lld ms)",
             (long long)(esp_timer_get_time() / 1000), (long long)((esp_timer_get_time() - t0_us) / 1000));
  return true;
}

// Keep the amplifier on until the DMA has actually played the last sample, then give the hardware a
// moment of quiet before the amp goes off (no click at the end).
//
// S552-P (the "short/weird bloob"): the I2S channel runs a ring of DMA descriptors continuously, so
// i2s_channel_write() returns once the samples are copied into the ring, NOT once they have been played.
// The old 30 ms of zeros fitted in the ring and returned at once; bsp_audio_set_amplifier(false) then
// cut off the phrase's last ~45-60 ms (the end of Soft Lo's second note — literally a short bloob).
// Write one whole DMA ring of silence first: that write cannot finish until the descriptors holding the
// phrase's tail have completed, so the phrase really is out of the speaker; then wait kTailSilenceMs of
// real quiet before switching the amplifier off.
void writeTailSilence() {
  static int16_t zeros[kStageFrames * 2];
  const int ring = s_dmaRingFrames > 0 ? s_dmaRingFrames : (6 * 240);   // the BSP/IDF 16 kHz default
  int frames = ring;
  while (frames > 0) {
    const int chunk = frames > kStageFrames ? kStageFrames : frames;
    size_t    written = 0;
    const esp_err_t err = i2s_channel_write(s_i2s, zeros, (size_t)chunk * 2 * sizeof(int16_t),
                                            &written, pdMS_TO_TICKS(1000));
    if (err != ESP_OK || written == 0) break;
    frames -= chunk;
  }
  vTaskDelay(pdMS_TO_TICKS(kTailSilenceMs));
}

// S552-P: raise the audio task above the radio (5) for Space Dusk, and put it back when the iteration
// ends (including on the skip/continue paths). A tiny RAII guard keeps every exit honest.
struct TaskPriorityLift {
  bool        active = false;
  UBaseType_t old    = 0;
  explicit TaskPriorityLift(bool lift) {
    if (!lift) return;
    old = uxTaskPriorityGet(nullptr);
    if (old < kGoodbyePriority) {
      vTaskPrioritySet(nullptr, kGoodbyePriority);
      active = true;
    }
  }
  ~TaskPriorityLift() {
    if (active) vTaskPrioritySet(nullptr, old);
  }
};

void audioTask(void*) {
  PlayRequest req{};
  for (;;) {
    if (xQueueReceive(s_queue, &req, portMAX_DELAY) != pdTRUE) continue;
    const uint8_t soundId = req.sound;
    const bool    welcome = (req.event == kWelcomeEvent);
    const bool    dusk    = (req.event == kDuskEvent);
    // S552-P: Space Dusk alone gets the goodbye priority until this iteration ends (see TaskPriorityLift).
    TaskPriorityLift lift(dusk);
    if (welcome) {
      if (s_welcomeBuf == nullptr || s_welcomeN <= 0) {
        ESP_LOGW(TAG, "welcome sound skipped: not pre-rendered");
        continue;
      }
    } else if (dusk) {
      if (s_duskBuf == nullptr || s_duskN <= 0) {
        ESP_LOGW(TAG, "shutdown dusk skipped: not pre-rendered");
        continue;
      }
    } else if (!om::sound::validSound(soundId)) {
      continue;
    }
    // S525 r4: the shutdown phrases only. These four lines (dequeued, amp on, first write returned, last write
    // returned) say whether the phrase started before the CH32 cut (~550 ms after the hold). Behaviour is
    // unchanged: logging only. The long Space Dusk on the Esc paths logs the same timings.
    // Claude, S525 review: keyed on the goodbye REQUEST, not the id: "Soft Lo" (70) is also the New node default.
    const bool shutDiag = (req.event == kPrerenderedEvent) || dusk;
    const int64_t t_deq = esp_timer_get_time();
    if (shutDiag)
      ESP_LOGI(TAG, "shutdown diag: request dequeued at %lld ms", (long long)(t_deq / 1000));

    om::sound::RenderInfo info{};
    const int64_t renderStart = esp_timer_get_time();
    const bool    preShut = (req.event == kPrerenderedEvent && s_shutBuf != nullptr && s_shutN > 0);
    const bool    preDusk = (dusk && s_duskBuf != nullptr && s_duskN > 0);
    const bool    preWelc = (welcome && s_welcomeBuf != nullptr && s_welcomeN > 0);
    const bool    pre     = preShut || preDusk || preWelc;
    const int16_t* src    = preShut ? s_shutBuf : preDusk ? s_duskBuf : preWelc ? s_welcomeBuf : s_buf;
    const int n = preShut ? s_shutN
                          : preDusk ? s_duskN
                                    : preWelc ? s_welcomeN
                                              : om::sound::renderSound(soundId, s_buf, s_bufSamples, &info);
    if (preShut) {
      info.samples = s_shutN;
      info.peak    = s_shutPeak;   // S526 rB: the real peak of the pre-rendered buffer, not the unused RenderInfo's 0
    } else if (preDusk) {
      info.samples = s_duskN;
      info.peak    = s_duskPeak;
    } else if (preWelc) {
      info.samples = s_welcomeN;
      info.peak    = s_welcomePeak;
    }
    const int64_t renderUs = esp_timer_get_time() - renderStart;
    if (n <= 0) {
      ESP_LOGW(TAG, "render failed for sound %u", (unsigned)soundId);
      continue;
    }

    // S528 rD: "Even out volumes", Tanmatsu only. It is applied to the just-rendered PCM in s_buf, before
    // writeMono(), and never to the pre-rendered shutdown phrase (the ticket keeps that path untouched).
    // Off or an exempt id returns unity, so writeMono() sees exactly the old bytes.
    uint32_t evenGainQ = tm::soundgain::kGainOneQ15;
    if (!pre) {
      evenGainQ = tm::soundgain::gainQ15ForSound(
          soundId, s_buf, n, info.peak, om::soundstore::settings().even_out);
      if (evenGainQ != tm::soundgain::kGainOneQ15) {
        tm::soundgain::applyGain(s_buf, n, evenGainQ);
        int peakAfter = 0;
        for (int i = 0; i < n; ++i) {
          const int v = s_buf[i] < 0 ? -(int)s_buf[i] : (int)s_buf[i];
          if (v > peakAfter) peakAfter = v;
        }
        info.peak = peakAfter;
      }
    }

    bsp_audio_set_volume(tm::soundcfg::bspVolumeForRegister(tm::soundcfg::volumeRegister(om::soundstore::settings().volume)));
    bsp_audio_set_amplifier(true);
    if (shutDiag)
      ESP_LOGI(TAG, "shutdown diag: amplifier on at %lld ms (+%lld ms)",
               (long long)(esp_timer_get_time() / 1000), (long long)((esp_timer_get_time() - t_deq) / 1000));
    vTaskDelay(pdMS_TO_TICKS(kAmpSettleMs));
    const bool wrote = writeMono(src, n, shutDiag, t_deq);
    if (wrote) writeTailSilence();
    bsp_audio_set_amplifier(false);

    ++s_played;
    const char* what = preShut ? "shutdown"
                       : preDusk ? "shutdown"
                       : preWelc ? "welcome"
                                 : tm::soundcfg::eventKey((tm::soundcfg::Event)req.event);
    const char* name = preDusk ? "Space Dusk"
                       : preWelc ? "Space Dawn"
                       : (om::sound::soundName(soundId) != nullptr ? om::sound::soundName(soundId) : "?");
    ESP_LOGI(TAG, "play %s sound=%u \"%s\" samples=%d peak=%d even_q15=%lu render_us=%lld stack=%u",
             what, (unsigned)soundId, name, info.samples, info.peak, (unsigned long)evenGainQ,
             (long long)renderUs, (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
  }
}

}  // namespace

bool begin() {
  if (s_ready) return true;
  om::soundstore::begin();   // even if the audio path fails, the settings are readable

  i2s_chan_handle_t handle = nullptr;
  esp_err_t         err    = bsp_audio_get_i2s_handle(&handle);
  if (err != ESP_OK || handle == nullptr) {
    // The BSP's device init already tried (common/badge_bsp_device.c:84) and failed. Retry ONCE here,
    // now that the C6 link and the card are up; if this fails too, the app runs silent.
    ESP_LOGW(TAG, "BSP published no I2S handle (%s); trying bsp_audio_initialize once",
             esp_err_to_name(err));
    err = bsp_audio_initialize();
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "audio unavailable, running silent (%s)", esp_err_to_name(err));
      return false;
    }
    err = bsp_audio_get_i2s_handle(&handle);
  }
  if (err != ESP_OK || handle == nullptr) {
    ESP_LOGW(TAG, "audio unavailable, running silent (no I2S handle)");
    return false;
  }
  s_i2s = handle;

  // 16 kHz is the synth's own rate (sound_synth.h: kRate); see the header comment for why 44.1 kHz is
  // wrong here. If the clock cannot be changed, silence is safer than a chipmunk chime.
  // S514 (Claude, review): the BSP has already ENABLED the channel (badge_bsp_audio.c:56), and ESP-IDF only
  // changes the clock while the channel is stopped (i2s_std.h:321-330, "i2s_channel_disable should be called
  // before calling this function if I2S has started"); without this the call returns ESP_ERR_INVALID_STATE and
  // the app runs silent for ever. Stop, change, start again.
  (void)i2s_channel_disable(handle);   // ESP_ERR_INVALID_STATE here just means it was not running
  err = bsp_audio_set_rate(om::sound::kRate);
  const esp_err_t en = i2s_channel_enable(handle);
  if (err == ESP_OK && en != ESP_OK) err = en;
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "audio unavailable: cannot set %u Hz (%s)", (unsigned)om::sound::kRate,
             esp_err_to_name(err));
    s_i2s = nullptr;
    return false;
  }
  bsp_audio_set_volume(tm::soundcfg::bspVolumeForRegister(tm::soundcfg::volumeRegister(om::soundstore::settings().volume)));
  bsp_audio_set_amplifier(false);   // no hiss while nothing is playing
  // S552-P: the I2S DMA ring's total size (bytes), needed by writeTailSilence() so the amplifier stays on
  // until the phrase's last queued descriptor has really been played. 16-bit stereo -> 4 bytes per frame.
  {
    i2s_chan_info_t ci{};
    if (i2s_channel_get_info(s_i2s, &ci) == ESP_OK && ci.total_dma_buf_size > 0) {
      s_dmaRingFrames = (int)(ci.total_dma_buf_size / (2u * sizeof(int16_t)));
    }
    if (s_dmaRingFrames <= 0) s_dmaRingFrames = 6 * 240;   // I2S_CHANNEL_DEFAULT_CONFIG (6 x 240 frames)
    ESP_LOGI(TAG, "i2s dma ring: %d frames (%d ms at %u Hz)", s_dmaRingFrames,
             (int)((s_dmaRingFrames * 1000u) / (unsigned)om::sound::kRate), (unsigned)om::sound::kRate);
  }

  s_buf = (int16_t*)heap_caps_malloc((size_t)om::sound::kMaxSamples * sizeof(int16_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_bufSamples = om::sound::kMaxSamples;
  s_bufPsram   = s_buf != nullptr;
  if (s_buf == nullptr) {
    // Same fallback as the L2 (EST-397): a quarter of the phrase in internal RAM, cut by the synth's
    // normal tail fade, rather than 48 KB of internal heap.
    s_bufSamples = om::sound::kMaxSamples / 4;
    s_buf = (int16_t*)heap_caps_malloc((size_t)s_bufSamples * sizeof(int16_t),
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  s_queue = xQueueCreate(kQueueLen, sizeof(PlayRequest));
  if (s_buf == nullptr || s_queue == nullptr) {
    ESP_LOGW(TAG, "audio unavailable, running silent (buffer=%s queue=%s)",
             s_buf != nullptr ? "ok" : "NULL", s_queue != nullptr ? "ok" : "NULL");
    if (s_buf != nullptr) heap_caps_free(s_buf);
    if (s_queue != nullptr) vQueueDelete(s_queue);
    s_buf = nullptr;
    s_queue = nullptr;
    s_i2s   = nullptr;
    return false;
  }
  if (xTaskCreate(audioTask, "om-audio", 4096, nullptr, kAudioTaskPriority, nullptr) != pdPASS) {
    ESP_LOGW(TAG, "audio unavailable, running silent (task)");
    heap_caps_free(s_buf);
    vQueueDelete(s_queue);
    s_buf = nullptr;
    s_queue = nullptr;
    s_i2s   = nullptr;
    return false;
  }

  // S525: the goodbye phrase, rendered now so a power-off hold plays it without the ~62 ms render.
  {
    const int cap = (int)((om::sound::kRate * 400u) / 1000u);   // 400 ms is ample for the 250 ms phrase
    s_shutBuf = (int16_t*)heap_caps_malloc((size_t)cap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_shutBuf != nullptr) {
      s_shutN = om::sound::renderSound(tm::soundcfg::kShutdownSound, s_shutBuf, cap, nullptr);
      if (s_shutN <= 0) {
        heap_caps_free(s_shutBuf);
        s_shutBuf = nullptr;
        s_shutN   = 0;
      }
    }
    // S526 rB: measure the buffer's real peak once, here, so the play log can report it instead of 0.
    s_shutPeak = 0;
    for (int i = 0; i < s_shutN; ++i) {
      const int v = s_shutBuf[i] < 0 ? -(int)s_shutBuf[i] : (int)s_shutBuf[i];
      if (v > s_shutPeak) s_shutPeak = v;
    }
    ESP_LOGI(TAG, "shutdown phrase %s (%d samples, peak %d)", s_shutN > 0 ? "pre-rendered" : "NOT pre-rendered",
             s_shutN, s_shutPeak);
  }
  // S551-G: the Tanmatsu-only welcome "Space Dawn", rendered ONCE here into its own PSRAM buffer. s_buf is
  // the audio task's scratch for library sounds, so it cannot also hold this; s_shutBuf is the goodbye.
  // A refused PSRAM allocation is one log line and playWelcome() skips; nothing blocks the first page.
  {
    const int cap = om::welcome::kSamples;
    s_welcomeBuf = (int16_t*)heap_caps_malloc((size_t)cap * sizeof(int16_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_welcomeBuf != nullptr) {
      s_welcomeN = om::welcome::render(s_welcomeBuf, cap);
      if (s_welcomeN <= 0) {
        heap_caps_free(s_welcomeBuf);
        s_welcomeBuf = nullptr;
        s_welcomeN   = 0;
      }
    }
    s_welcomePeak = 0;
    for (int i = 0; i < s_welcomeN; ++i) {
      const int v = s_welcomeBuf[i] < 0 ? -(int)s_welcomeBuf[i] : (int)s_welcomeBuf[i];
      if (v > s_welcomePeak) s_welcomePeak = v;
    }
    ESP_LOGI(TAG, "welcome phrase %s (%d samples, peak %d, %d ms)",
             s_welcomeN > 0 ? "pre-rendered" : "NOT pre-rendered", s_welcomeN, s_welcomePeak,
             om::welcome::kTotalMs);
  }
  // S552-P: "Space Dusk", the long goodbye, rendered ONCE here into its own PSRAM buffer (the welcome has
  // its own buffer above, the short Soft Lo has s_shutBuf, s_buf is the library scratch). If PSRAM refuses,
  // one log line; playShutdownDusk() then falls back to the short phrase rather than going silent.
  {
    const int cap = om::welcome::kDuskSamples;
    s_duskBuf = (int16_t*)heap_caps_malloc((size_t)cap * sizeof(int16_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_duskBuf != nullptr) {
      s_duskN = om::welcome::renderDusk(s_duskBuf, cap);
      if (s_duskN <= 0) {
        heap_caps_free(s_duskBuf);
        s_duskBuf = nullptr;
        s_duskN   = 0;
      }
    }
    s_duskPeak = 0;
    for (int i = 0; i < s_duskN; ++i) {
      const int v = s_duskBuf[i] < 0 ? -(int)s_duskBuf[i] : (int)s_duskBuf[i];
      if (v > s_duskPeak) s_duskPeak = v;
    }
    ESP_LOGI(TAG, "power-off phrase %s (%d samples, peak %d, %d ms)",
             s_duskN > 0 ? "pre-rendered" : "NOT pre-rendered", s_duskN, s_duskPeak,
             om::welcome::kDuskTotalMs);
  }
  s_lastPlayMs = nowMs() - tm::soundcfg::kSoundMinGapMs;
  s_ready      = true;
  ESP_LOGI(TAG, "audio up: %u Hz, %d samples (%u B) in %s, queue %d, volume %u", (unsigned)om::sound::kRate,
           s_bufSamples, (unsigned)((size_t)s_bufSamples * sizeof(int16_t)),
           s_bufPsram ? "PSRAM" : "INTERNAL (PSRAM refused)", kQueueLen,
           (unsigned)om::soundstore::settings().volume);
  return true;
}

bool ready() { return s_ready; }

bool playEvent(tm::soundcfg::Event ev, bool newnode_notice_enabled) {
  if (!s_ready) return false;
  const tm::soundcfg::SoundSettings& st = om::soundstore::settings();
  if (!tm::soundcfg::shouldPlay(st, ev, false, false, false, newnode_notice_enabled)) return false;
  const uint32_t now = nowMs();
  if (!tm::soundcfg::rateDue(s_lastPlayMs, now)) {
    ESP_LOGD(TAG, "rate limit: %lu ms since the last sound", (unsigned long)(now - s_lastPlayMs));
    return false;
  }
  const uint8_t id = st.ids[(int)ev];
  if (!enqueue(id, (uint8_t)ev)) return false;
  s_lastPlayMs = now;
  return true;
}

bool preview(uint8_t soundId) {
  if (!s_ready) return false;
  if (!om::soundstore::settings().master) return false;
  if (soundId == om::sound::kSoundOff || !om::sound::validSound(soundId)) return false;
  return enqueue(soundId, (uint8_t)tm::soundcfg::Event::Message);
}

void setVolume(uint8_t percent) {
  if (!s_ready) return;
  bsp_audio_set_volume(tm::soundcfg::bspVolumeForRegister(tm::soundcfg::volumeRegister(percent)));   // the L2 curve
}

// S516/EST-478: apply the new level FIRST (so the tick is heard at it), then one Soft Tick. Muted and
// Sound Off are silent, but the level has still moved; the pop-up says which case it is.
bool volumeTick(uint8_t percent) {
  setVolume(percent);
  if (!s_ready) return false;
  const tm::soundcfg::SoundSettings& st = om::soundstore::settings();
  if (!st.master || percent == 0) return false;
  const uint32_t now = nowMs();
  if (s_volumeTickEver && (uint32_t)(now - s_lastVolumeTickMs) < kVolumeTickGapMs) return false;
  // The fixed Soft Tick, not the user's Sent choice: a volume tick must stay short whatever a long phrase
  // was picked for a notification. It is the L2's own Sent default (sound_synth.cpp:240).
  const uint8_t id = tm::soundcfg::defaultSoundFor(tm::soundcfg::Event::Sent);
  if (!enqueue(id, (uint8_t)tm::soundcfg::Event::Sent)) return false;
  s_lastVolumeTickMs = now;
  s_volumeTickEver   = true;
  return true;
}

// S525: the hold's goodbye. No 400 ms gate (an explicit state change, and a burst cannot reach this path), but
// the Sound master switch and volume 0 are silence: the caller still draws the frame and powers off. The event
// byte is only the audio task's log key; "Sent" is the closest existing key and no policy reads it here.
uint32_t playShutdown() {
  if (!s_ready) return 0;
  const tm::soundcfg::SoundSettings& st = om::soundstore::settings();
  if (!st.master || st.volume == 0) {
    ESP_LOGI(TAG, "shutdown sound skipped (%s)", !st.master ? "Sound off" : "volume 0");
    return 0;
  }
  const uint8_t id = tm::soundcfg::kShutdownSound;
  if (!enqueue(id, s_shutN > 0 ? kPrerenderedEvent : (uint8_t)tm::soundcfg::Event::Sent)) return 0;
  s_lastPlayMs = nowMs();
  const uint32_t ms = (uint32_t)om::sound::soundMs(id);
  ESP_LOGI(TAG, "shutdown sound queued: sound=%u \"%s\" %lu ms", (unsigned)id,
           om::sound::soundName(id) != nullptr ? om::sound::soundName(id) : "?", (unsigned long)ms);
  return ms;
}

// S552-P: the long goodbye "Space Dusk" on the two exits that have time. Same skip rules as playShutdown()
// (ready, Sound master switch and volume 0; the Welcome switch does NOT silence it), no 400 ms gate, and
// the same return contract: the phrase's length in ms when queued, 0 when not. If the PSRAM buffer was not
// pre-rendered, fall back to the short Soft Lo so a power-off/reboot still has a goodbye.
uint32_t playShutdownDusk() {
  if (!s_ready) return 0;
  const tm::soundcfg::SoundSettings& st = om::soundstore::settings();
  if (!st.master || st.volume == 0) {
    ESP_LOGI(TAG, "shutdown sound skipped (%s)", !st.master ? "Sound off" : "volume 0");
    return 0;
  }
  if (s_duskBuf == nullptr || s_duskN <= 0) {
    ESP_LOGW(TAG, "shutdown dusk skipped: not pre-rendered; using the short goodbye");
    return playShutdown();
  }
  if (!enqueue(0, kDuskEvent)) return 0;
  s_lastPlayMs = nowMs();
  const uint32_t ms = (uint32_t)om::welcome::kDuskTotalMs;
  ESP_LOGI(TAG, "shutdown sound queued: \"Space Dusk\" %lu ms (%d samples)", (unsigned long)ms, s_duskN);
  return ms;
}

// S551-G: the Tanmatsu-only welcome, queued when the boot splash ends. No 400 ms notification gate (a
// once-per-boot cue, not a burst), but the Sound master switch, volume 0 and the Welcome sound switch are
// all applied through core/sound_events.h::shouldPlayWelcome(). The device has no DND state today, so the
// DND argument is false here; shouldPlayWelcome() pins that welcome is NOT dnd-exempt when DND lands.
bool playWelcome() {
  if (!s_ready) {
    ESP_LOGW(TAG, "welcome sound skipped: audio not ready");
    return false;
  }
  const tm::soundcfg::SoundSettings& st = om::soundstore::settings();
  if (!tm::soundcfg::shouldPlayWelcome(st, false)) {
    const char* why = !st.master      ? "Sound off"
                      : st.volume == 0 ? "volume 0"
                      : !st.welcome    ? "Welcome off"
                                       : "DND";
    ESP_LOGI(TAG, "welcome sound skipped (%s)", why);
    return false;
  }
  if (s_welcomeBuf == nullptr || s_welcomeN <= 0) {
    ESP_LOGW(TAG, "welcome sound skipped: not pre-rendered");
    return false;
  }
  if (!enqueue(0, kWelcomeEvent)) return false;
  ESP_LOGI(TAG, "welcome sound queued: \"Space Dawn\" %d ms (%d samples)", om::welcome::kTotalMs,
           s_welcomeN);
  return true;
}

uint32_t playedCount() { return s_played; }
uint32_t droppedCount() { return s_dropped; }

}  // namespace audioout
}  // namespace om
