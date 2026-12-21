// SPDX-License-Identifier: MIT
// Sounds on the Tanmatsu, S514/EST-450: the notification events, their L2 defaults, the 400 ms
// rate gate and the stored settings, as plain C++.  S528 round D adds Mention (the L2's own event,
// default Chime Bright, id 69) and the v2 settings blob that can carry it without resetting a v1 save.
//
// The sound ITSELF is not here. The L2's shared phrase library is the one source for both devices:
// `firmware/src/sound_synth.h/.cpp` (EST-361/369, plain C++, no allocation) is included/compiled
// straight across the tree, exactly as `core/mc_history.*` already uses the L2's history format.
// That means a Tanmatsu sound and an L2 sound cannot drift into two different waveforms.
//
// What this header owns is the POLICY the ticket names:
//   * the L2's event names and default sounds (`sound::kEvents` in sound_synth.cpp);
//   * Boot is OFF on the Tanmatsu (the L2's own default is Bell TK-TK);
//   * never a sound for our own echo, a duplicate or a restored history line;
//   * at most one sound per kSoundMinGapMs (400 ms), with the time passed in so the host test can
//     drive exact instants and the 32-bit millisecond clock's wrap is pinned;
//   * the settings' byte format (a library id per event, kSoundOff for Off), and the L2's kRedirect
//     rule for a stored id whose sound was retired.
//
// No Arduino, no IDF, no NVS. `main/sound_store.*` is the device's NVS wrapper and `main/audio_out.*`
// is the one owner of I2S; the host tests drive this header and the real `sound_synth.cpp`.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../../firmware/src/sound_synth.h"

namespace tm {
namespace soundcfg {

// The events this device sounds. The order is this file's own; the L2's ids/names are used for the
// shared events, and Boot is here because the settings page still offers it. Mention is APPENDED (not
// inserted after Dm) so every existing event keeps its numeric value — the Settings row ids and the
// v1 blob's six-id positions are that value. The row ORDER on the page is the page's own (see main.cpp).
enum class Event : uint8_t {
  Boot = 0,
  Message,
  Dm,
  Sent,
  Error,
  NewNode,
  Mention,
  Count,
};
constexpr int kEventCount = (int)Event::Count;

// The ticket's floor: a burst of adverts must not machine-gun the speaker or the audio queue.
constexpr uint32_t kSoundMinGapMs = 400;

// The L2's volume default (`sound_events.cpp`: getUChar("vol", 60)); the settings row walks it by 10.
constexpr uint8_t kDefaultVolume = 60;

// S525: the goodbye phrase on a power-off hold. It is the L2's "Soft Lo" (firmware/src/sound_synth.cpp:186),
// library id 70 in picker order, NOT a notification event: no Settings row, no stored id.
// 250 ms, two falling soft notes — long enough to be heard before the CH32's ~550 ms hold cut, short enough to
// fit in the ~300 ms the app has. test/host/test_screen_power.cpp pins this id to the name and the length.
constexpr uint8_t kShutdownSound = 70;

// S514 (Claude; Filip: "I have it set to 100% and it is still barely hearable"). The volume CURVE is the L2's
// (firmware/src/audio.cpp:279-285): the codec's DAC volume register runs -95.5 dB (0x00) .. +32 dB (0xFF) in
// 0.5 dB steps on both the L2's ES8311 and the Tanmatsu's ES8156 (es8156.c:796-798), and the L2 maps
// 1..100 % onto 0x60 (-47.5 dB) .. 0xFF (+32 dB), so 60 % is 0 dB (register 0xBF) and 0 % mutes (0x00).
// The Tanmatsu BSP instead maps its percentage linearly over the whole -95.5..+32 dB span after a 0.70 factor
// (badge_bsp_audio.c:16,100), so 100 % reached only -6.25 dB and 60 % about -42 dB.
constexpr uint8_t volumeRegister(uint8_t pct) {
  if (pct == 0) return 0x00;
  const uint32_t p     = pct > 100 ? 100u : pct;
  constexpr uint32_t kFloor = 0x60;
  return (uint8_t)(kFloor + ((uint32_t)(0xFF - kFloor) * p) / 100u);
}

// The percentage to hand bsp_audio_set_volume() so the codec lands on volumeRegister(pct): the BSP multiplies by
// 0.70 and es8156_set_volume_percentage() maps 0..100 linearly onto the 255 register steps with lroundf, so the
// BSP value is reg * (100 / 255) / 0.70. Values above 100 are fine: the codec driver clamps its own input.
constexpr float bspVolumeForRegister(uint8_t reg) { return ((float)reg * 100.0f / 255.0f) / 0.70f; }

// The L2 event a Tanmatsu event maps to. Every event here is one of the L2's own; Mention was added
// in S528 round D with the L2's name, tag and default (firmware/src/sound_synth.cpp:235-242).
constexpr om::sound::Event l2Event(Event ev) {
  switch (ev) {
    case Event::Boot:    return om::sound::Event::Boot;
    case Event::Message: return om::sound::Event::Message;
    case Event::Dm:      return om::sound::Event::Dm;
    case Event::Sent:    return om::sound::Event::Sent;
    case Event::Error:   return om::sound::Event::Error;
    case Event::NewNode: return om::sound::Event::NewNode;
    case Event::Mention: return om::sound::Event::Mention;
    default:             return om::sound::Event::Message;
  }
}

// The shared synth owns the words. eventTag is the L2 picker's short tag ("MENT"); the Tanmatsu picker
// has no tag column today, but the key/label/tag still come from the one table, so they cannot drift.
inline const char* eventKey(Event ev) { return om::sound::eventKey(l2Event(ev)); }
inline const char* eventLabel(Event ev) { return om::sound::eventLabel(l2Event(ev)); }
inline const char* eventTag(Event ev) { return om::sound::eventTag(l2Event(ev)); }

// The L2's default sound for the event — EXCEPT Boot, which the ticket sets Off here (Filip removed the
// boot advert; a boot chime would be a sound for something that no longer happens). The L2's own Boot
// default is Bell TK-TK and its welcome sound is enabled by default.
inline uint8_t defaultSoundFor(Event ev) {
  if (ev == Event::Boot) return om::sound::kSoundOff;
  return om::sound::defaultSound(l2Event(ev));
}

// A stored id as the sound it means now: the L2's kRedirect for a retired EST-361 id, the event's
// default for a corrupt/out-of-range id, and Off exactly as stored.
inline uint8_t resolveStoredSound(Event ev, uint8_t id) {
  if (id == om::sound::kSoundOff) return om::sound::kSoundOff;
  const uint8_t kept = om::sound::resolveSound(id);
  return kept != om::sound::kSoundOff ? kept : defaultSoundFor(ev);
}

// The row/panel name of a stored choice. "Off" for kSoundOff (the L2's picker row's own word).
inline const char* choiceName(uint8_t id) {
  if (id == om::sound::kSoundOff) return "Off";
  const char* name = om::sound::soundName(id);
  return name != nullptr ? name : "Off";
}

// --------------------------------------------------------------------------------------------- settings
// What the device stores: a master switch, a volume 0..100, the "Even out volumes" switch, the
// "Welcome sound" switch (S551-G), and one library id per event.
struct SoundSettings {
  bool    master = true;            // the ticket's default: Sound On
  uint8_t volume = kDefaultVolume;  // the L2's 60
  bool    even_out = true;          // S528 rD: lift quiet sounds toward -11 dBFS, default On
  bool    welcome = true;           // S551-G: "Welcome sound", default On (the L2's `welc`)
  uint8_t ids[kEventCount] = {0};
};

// v1 (S514) is kept READ-ONLY for migration. It had six events in this order: Boot, Message, Dm, Sent,
// Error, NewNode. Mention was appended to Event, so those six indices are unchanged — but the migration
// still spells the mapping out so a future reorder cannot quietly reinterpret an old save.
constexpr uint8_t kSettingsVersionV1 = 1;
constexpr int     kEventCountV1      = 6;
constexpr size_t  kSettingsBytesV1   = 3 + (size_t)kEventCountV1;   // 9

// v2 (S528 rD): [version=2][master][volume][even_out][ids ...] = 4 + 7 = 11 bytes. Kept READ-ONLY for
// migration: a v2 save decodes with welcome = On (the v3 default).
constexpr uint8_t kSettingsVersionV2 = 2;
constexpr size_t  kSettingsBytesV2   = 4 + (size_t)kEventCount;
static_assert(kSettingsBytesV2 == 11, "v2 is 11 bytes: version, master, volume, even_out, seven ids");

// v3 (S551-G) appends the Welcome sound switch: [version=3][master][volume][even_out][welcome][ids ...]
// = 5 + 7 = 12 bytes. Appending keeps v1 and v2 saves readable without resetting anything.
constexpr uint8_t kSettingsVersion = 3;
constexpr size_t  kSettingsBytes   = 5 + (size_t)kEventCount;
static_assert(kSettingsBytes == 12, "v3 is 12 bytes: version, master, volume, even_out, welcome, seven ids");
// The v1 migration's direct index copy is only correct while Mention stays APPENDED.
static_assert((int)Event::Mention == kEventCountV1, "Mention must remain the event after the six v1 events");

inline SoundSettings defaultSettings() {
  SoundSettings s;
  for (int i = 0; i < kEventCount; ++i) s.ids[i] = defaultSoundFor((Event)i);
  return s;
}

// The one setter: a retired id becomes the kept sound it means, Off stays Off, and a value that cannot
// be a sound at all falls back to the event's default. The L2 does the same on load.
inline void setChoice(SoundSettings& s, Event ev, uint8_t id) {
  const int i = (int)ev;
  if (i < 0 || i >= kEventCount) return;
  s.ids[i] = resolveStoredSound(ev, id);
}

// Encode into a caller's buffer. Always v3. Returns the number of bytes, or 0 when the buffer is too small.
inline size_t encodeSettings(const SoundSettings& s, uint8_t* out, size_t cap) {
  if (out == nullptr || cap < kSettingsBytes) return 0;
  uint8_t volume = s.volume > 100 ? 100 : s.volume;
  out[0] = kSettingsVersion;
  out[1] = s.master ? 1 : 0;
  out[2] = volume;
  out[3] = s.even_out ? 1 : 0;
  out[4] = s.welcome ? 1 : 0;
  for (int i = 0; i < kEventCount; ++i) out[5 + i] = s.ids[i];
  return kSettingsBytes;
}

// Decode what the device stored. v1, v2 and v3 are accepted: an older save keeps every stored value and
// gets the newer fields' defaults (Mention = the L2's Chime Bright, even_out = On, welcome = On).
// A wrong length or an unknown version is refused (the caller then keeps the defaults). `out` is only
// written on success, so a corrupt blob can never half-apply. Nothing is written back here: the next real
// save re-encodes as v3 (main/sound_store.cpp::begin reads only; every setter writes the whole blob).
inline bool decodeSettings(const uint8_t* in, size_t len, SoundSettings* out) {
  if (in == nullptr || out == nullptr) return false;
  SoundSettings s = defaultSettings();
  if (in[0] == kSettingsVersionV1) {
    if (len != kSettingsBytesV1) return false;
    s.master = in[1] != 0;
    s.volume = in[2] > 100 ? 100 : in[2];
    // The v1 indices are the same six first events; resolveStoredSound keeps every stored value and the
    // L2's retired-id rule. Mention (index 6), even_out and welcome keep defaultSettings()'s values.
    for (int i = 0; i < kEventCountV1; ++i) s.ids[i] = resolveStoredSound((Event)i, in[3 + i]);
    *out = s;
    return true;
  }
  if (in[0] == kSettingsVersionV2) {
    if (len != kSettingsBytesV2) return false;
    s.master = in[1] != 0;
    s.volume = in[2] > 100 ? 100 : in[2];
    s.even_out = in[3] != 0;
    for (int i = 0; i < kEventCount; ++i) s.ids[i] = resolveStoredSound((Event)i, in[4 + i]);
    // welcome keeps defaultSettings()'s On.
    *out = s;
    return true;
  }
  if (in[0] != kSettingsVersion) return false;
  if (len != kSettingsBytes) return false;
  s.master = in[1] != 0;
  s.volume = in[2] > 100 ? 100 : in[2];
  s.even_out = in[3] != 0;
  s.welcome = in[4] != 0;
  for (int i = 0; i < kEventCount; ++i) s.ids[i] = resolveStoredSound((Event)i, in[5 + i]);
  *out = s;
  return true;
}

// Enter on the Volume row: 0, 10, … 100, then back to 0.
inline uint8_t nextVolume(uint8_t v) {
  if (v >= 100) return 0;
  return (uint8_t)(((v / 10) + 1) * 10 > 100 ? 0 : ((v / 10) + 1) * 10);
}

// S514/EST-451: '+' / '-' on the Volume row, ten at a time and CLAMPED at both ends (no wrap: 100 then
// '+' stays 100, 0 then '-' stays 0). Enter keeps nextVolume() above. A corrupt stored value is treated
// as 100 before the step, so the row can always be recovered with '-'.
inline uint8_t stepVolume(uint8_t v, int delta) {
  int n = (int)(v > 100 ? 100 : v) + delta;
  if (n < 0) n = 0;
  if (n > 100) n = 100;
  return (uint8_t)n;
}

// --------------------------------------------------------------------------------------------- policy
// A stored choice that can actually make a sound: master on, not Off, a real library sound.
inline bool choiceAudible(const SoundSettings& s, Event ev) {
  const int i = (int)ev;
  if (i < 0 || i >= kEventCount) return false;
  const uint8_t id = s.ids[i];
  return id != om::sound::kSoundOff && om::sound::validSound(id);
}

// The whole decision in one place, with the three "never" flags passed in:
//   own_echo   — our own frame heard back (the seen ring's `ours`),
//   duplicate  — a second copy of a flood (the seen ring's `seen`),
//   restored   — a line restored from history/NVS, not a live arrival.
// `notice_enabled` is the NODES section's New-node notice: the ticket asks the new-node SOUND to use the
// SAME condition as that notice, so turning the notice off silences the chime too.
inline bool shouldPlay(const SoundSettings& s, Event ev, bool own_echo, bool duplicate, bool restored,
                       bool notice_enabled) {
  if (own_echo || duplicate || restored) return false;
  if (!s.master) return false;
  if (ev == Event::NewNode && !notice_enabled) return false;
  return choiceAudible(s, ev);
}

// S551-G: the Tanmatsu-only welcome sound ("Space Dawn") follows the same sound settings as every other
// sound: master On, not Muted (volume 0), the Welcome sound switch On, and it is NOT dnd-exempt — when a
// Do not disturb mode exists, welcome is silenced like Message/Dm. (This build has no DND state of its
// own; the parameter pins the rule host-side and gives a future DND flag one place to land.)
inline bool shouldPlayWelcome(const SoundSettings& s, bool dnd) {
  if (!s.master || s.volume == 0 || !s.welcome) return false;
  if (dnd) return false;   // welcome is NOT dnd-exempt
  return true;
}

// S528 rD: which sound a chat line asks for. Only an INCOMING line can mention us; our own line returns
// Event::Count (not an event, so nothing is played). A mention replaces the Message/DM choice, exactly
// as the L2's own receiver does. Mute/DND/master/rate rules are NOT here: the caller reaches them through
// playEvent(), the same door the replaced event used (main/audio_out.cpp::playEvent), so a mention can
// never get a second rule of its own. The Tanmatsu has no per-chat mute or DND state (grep of core/ and
// main/ finds none; the only silence controls are the Sound master switch, the stored Off and volume 0).
inline Event incomingChatEvent(bool direct, bool mentions_me, bool own_line) {
  if (own_line) return Event::Count;
  if (mentions_me) return Event::Mention;
  return direct ? Event::Dm : Event::Message;
}

// At most one sound per kSoundMinGapMs. `lastMs` is the previous accepted play; set it to
// `nowMs - kSoundMinGapMs` at boot (or use the `ever` form below) so the first event is not delayed.
// The subtraction is unsigned, so a wrap of the 32-bit millisecond clock is measured as the real gap.
inline bool rateDue(uint32_t lastMs, uint32_t nowMs) {
  return (uint32_t)(nowMs - lastMs) >= kSoundMinGapMs;
}

}  // namespace soundcfg
}  // namespace tm
