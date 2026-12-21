// SPDX-License-Identifier: MIT
// Host tests for S514/EST-450 + S528 round D + S551-G: the event -> L2 default mapping, Boot Off on this
// device, Mention (appended, the L2's Chime Bright), the 400 ms rate gate (time passed in, 32-bit wrap
// pinned), the echo/duplicate/restored refusal, the v1->v2->v3 settings migrations and the v3 round
// trip, the L2's kRedirect rule for a retired/unknown id, which event an incoming chat line chooses, and
// the welcome sound's gate (master, volume 0, Welcome switch, and NOT DND-exempt).
//
// The synth itself is NOT retested here: the L2's `firmware/test/host/test_est369.cpp` already pins
// every waveform, edge at zero and headroom, and it compiles the same sound_synth.cpp this suite links.
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "sound_events.h"
#include "chat_mentions.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);            \
      ++g_failures;                                                       \
      return;                                                             \
    }                                                                     \
  } while (0)

#define CHECK_EQ(got, want)                                                          \
  do {                                                                               \
    ++g_checks;                                                                      \
    const long g_ = static_cast<long>(got);                                          \
    const long w_ = static_cast<long>(want);                                         \
    if (g_ != w_) {                                                                  \
      printf("FAIL %s:%d  %s == %s (got %ld, want %ld)\n", __FILE__, __LINE__,      \
             #got, #want, g_, w_);                                                    \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

#define CHECK_STR(got, want)                                                         \
  do {                                                                               \
    ++g_checks;                                                                      \
    if (strcmp((got), (want)) != 0) {                                                \
      printf("FAIL %s:%d  \"%s\" == \"%s\"\n", __FILE__, __LINE__, (got), (want));  \
      ++g_failures;                                                                  \
      return;                                                                        \
    }                                                                                \
  } while (0)

using tm::soundcfg::Event;
using tm::soundcfg::SoundSettings;

void test_event_defaults() {
  printf("test  event -> the L2's default sound; Boot Off here, the L2's Boot is Bell TK-TK\n");
  const SoundSettings s = tm::soundcfg::defaultSettings();
  CHECK(s.master);                                       // Sound On, the ticket's default
  CHECK(s.even_out);                                     // S528 rD: "Even out volumes" defaults On
  CHECK(s.welcome);                                      // S551-G: "Welcome sound" defaults On (L2's welc)
  CHECK_EQ(s.volume, 60);                                // the L2's own default (sound_events.cpp)
  CHECK_EQ(s.volume, tm::soundcfg::kDefaultVolume);

  CHECK_EQ(s.ids[(int)Event::Message], om::sound::defaultSound(om::sound::Event::Message));
  CHECK_EQ(s.ids[(int)Event::Dm], om::sound::defaultSound(om::sound::Event::Dm));
  CHECK_EQ(s.ids[(int)Event::Sent], om::sound::defaultSound(om::sound::Event::Sent));
  CHECK_EQ(s.ids[(int)Event::Error], om::sound::defaultSound(om::sound::Event::Error));
  CHECK_EQ(s.ids[(int)Event::NewNode], om::sound::defaultSound(om::sound::Event::NewNode));
  // S528 rD: the SHARED library's own Mention default, Chime Bright (id 69).
  CHECK_EQ(s.ids[(int)Event::Mention], om::sound::defaultSound(om::sound::Event::Mention));
  CHECK_EQ(s.ids[(int)Event::Mention], 69);

  // Names, so a silent renumbering in the shared library is a red test rather than a wrong chime.
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Message]), "Soft Hi");
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Dm]), "Wood Warm");
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Sent]), "Soft Tick");
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::NewNode]), "Soft Lo");
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Error]), "Bell Fall");
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Mention]), "Chime Bright");

  // The L2's own Boot default is the TK-TK phrase; this device's default is deliberately Off (Filip
  // removed the boot advert, so a boot chime would announce nothing).
  CHECK_STR(tm::soundcfg::choiceName(om::sound::defaultSound(om::sound::Event::Boot)), "Bell TK-TK");
  CHECK_EQ(s.ids[(int)Event::Boot], om::sound::kSoundOff);
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Boot]), "Off");

  CHECK_STR(tm::soundcfg::eventKey(Event::Message), "message");
  CHECK_STR(tm::soundcfg::eventKey(Event::Dm), "dm");
  CHECK_STR(tm::soundcfg::eventKey(Event::NewNode), "newnode");
  CHECK_STR(tm::soundcfg::eventKey(Event::Mention), "mention");
  CHECK_STR(tm::soundcfg::eventLabel(Event::Dm), "Direct message");
  CHECK_STR(tm::soundcfg::eventLabel(Event::Mention), "Mention");
  CHECK_STR(tm::soundcfg::eventTag(Event::Mention), "MENT");
}

void test_rate_gate() {
  printf("test  400 ms rate gate, exact edges and the 32-bit wrap\n");
  CHECK_EQ(tm::soundcfg::kSoundMinGapMs, 400);
  CHECK(!tm::soundcfg::rateDue(1000, 1399));
  CHECK(tm::soundcfg::rateDue(1000, 1400));
  CHECK(tm::soundcfg::rateDue(1000, 1401));
  CHECK(!tm::soundcfg::rateDue(1000, 1000));

  // 0xFFFFFF00 + 400 wraps to 0x00000090; 399 wraps to 0x0000008F.
  CHECK(!tm::soundcfg::rateDue(0xFFFFFF00u, 0x0000008Fu));
  CHECK(tm::soundcfg::rateDue(0xFFFFFF00u, 0x00000090u));
}

void test_never_for_echo_duplicate_restored() {
  printf("test  no sound for our echo, a duplicate, a restored line; New node follows the notice\n");
  SoundSettings s = tm::soundcfg::defaultSettings();
  CHECK(tm::soundcfg::shouldPlay(s, Event::Message, false, false, false, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Message, true, false, false, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Message, false, true, false, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Message, false, false, true, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Message, true, true, true, true));

  // The ticket: the new-node sound uses the SAME condition as the notice.
  CHECK(tm::soundcfg::shouldPlay(s, Event::NewNode, false, false, false, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::NewNode, false, false, false, false));

  // Master Off silences everything; Off silences one event; Boot is Off by default.
  s.master = false;
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Error, false, false, false, true));
  s.master = true;
  s.ids[(int)Event::Error] = om::sound::kSoundOff;
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Error, false, false, false, true));
  CHECK(!tm::soundcfg::shouldPlay(tm::soundcfg::defaultSettings(), Event::Boot, false, false, false,
                                  true));
}

// S551-G: the Tanmatsu-only welcome sound follows the same sound settings and is NOT DND-exempt.
void test_welcome_policy() {
  printf("test  welcome gate: master, volume 0, Welcome switch, and DND silences it\n");
  SoundSettings s = tm::soundcfg::defaultSettings();
  CHECK(tm::soundcfg::shouldPlayWelcome(s, false));
  CHECK(!tm::soundcfg::shouldPlayWelcome(s, true));   // NOT dnd-exempt: DND silences it
  s.master = false;
  CHECK(!tm::soundcfg::shouldPlayWelcome(s, false));
  s = tm::soundcfg::defaultSettings();
  s.volume = 0;
  CHECK(!tm::soundcfg::shouldPlayWelcome(s, false));
  s = tm::soundcfg::defaultSettings();
  s.welcome = false;
  CHECK(!tm::soundcfg::shouldPlayWelcome(s, false));
  // Other sounds have real DND exemptions (Error/LowBattery); the welcome has none.
  CHECK(om::sound::dndExempt(om::sound::Event::Error));
  CHECK(!om::sound::dndExempt(om::sound::Event::Message));
}

void test_settings_round_trip() {
  printf("test  v3 settings round trip, volume clamp, short/long/wrong-version refusal\n");
  SoundSettings a = tm::soundcfg::defaultSettings();
  a.master        = false;
  a.volume        = 30;
  a.even_out      = false;   // S528 rD: must survive the round trip
  a.welcome       = false;   // S551-G: must survive the round trip
  tm::soundcfg::setChoice(a, Event::Message, om::sound::libraryId(3));   // a current id
  tm::soundcfg::setChoice(a, Event::NewNode, om::sound::kSoundOff);

  uint8_t buf[32];
  CHECK_EQ(tm::soundcfg::encodeSettings(a, buf, sizeof(buf)), tm::soundcfg::kSettingsBytes);
  CHECK_EQ(tm::soundcfg::kSettingsBytes, 12);   // v3: version + master + volume + even_out + welcome + ids
  CHECK_EQ(buf[0], 3);
  CHECK_EQ(buf[3], 0);   // even_out off
  CHECK_EQ(buf[4], 0);   // welcome off

  SoundSettings b;
  CHECK(tm::soundcfg::decodeSettings(buf, tm::soundcfg::kSettingsBytes, &b));
  CHECK_EQ(b.master, a.master);
  CHECK_EQ(b.volume, 30);
  CHECK_EQ(b.even_out, false);
  CHECK_EQ(b.welcome, false);
  for (int i = 0; i < tm::soundcfg::kEventCount; ++i) CHECK_EQ(b.ids[i], a.ids[i]);

  // A buffer one byte short is not written at all.
  uint8_t tiny[tm::soundcfg::kSettingsBytes - 1];
  memset(tiny, 0xA5, sizeof(tiny));
  CHECK_EQ(tm::soundcfg::encodeSettings(a, tiny, sizeof(tiny)), 0);
  CHECK_EQ(tiny[0], 0xA5);

  SoundSettings untouched = tm::soundcfg::defaultSettings();
  SoundSettings before    = untouched;
  CHECK(!tm::soundcfg::decodeSettings(buf, tm::soundcfg::kSettingsBytes - 1, &untouched));
  CHECK_EQ(untouched.volume, before.volume);
  CHECK(!tm::soundcfg::decodeSettings(buf, tm::soundcfg::kSettingsBytes + 1, &untouched));

  uint8_t bad[20];
  memcpy(bad, buf, tm::soundcfg::kSettingsBytes);
  bad[0] = (uint8_t)(tm::soundcfg::kSettingsVersion + 1);
  CHECK(!tm::soundcfg::decodeSettings(bad, tm::soundcfg::kSettingsBytes, &untouched));

  memcpy(bad, buf, tm::soundcfg::kSettingsBytes);
  bad[2] = 200;   // a corrupt volume: clamped, never 200
  CHECK(tm::soundcfg::decodeSettings(bad, tm::soundcfg::kSettingsBytes, &b));
  CHECK_EQ(b.volume, 100);
}

// S528 rD + S551-G: the critical migration. A v1 nine-byte save [1][master][volume][6 ids] must decode with
// EVERY stored value kept, and the newer fields take their defaults; the next encode is v3.
void test_v1_migration() {
  printf("test  v1 9-byte blob -> all values kept, Mention + even_out + welcome defaults, encode as v3\n");
  CHECK_EQ(tm::soundcfg::kSettingsBytesV1, 9);
  const uint8_t v1[9] = {
      1,     // version
      0,     // master Off (a stored value that must NOT be reset to On)
      77,    // volume 77 (not the 60 default)
      0xFF,  // Boot     = Off          (v1 id order: Boot, Message, Dm, Sent, Error, NewNode)
      65,    // Message  = Soft Hi
      68,    // Dm       = Wood Warm
      56,    // Sent     = Soft Tick
      77,    // Error    = Bell Fall
      70,    // NewNode  = Soft Lo
  };
  SoundSettings out;
  out.master = true;
  out.volume = 3;
  CHECK(tm::soundcfg::decodeSettings(v1, sizeof(v1), &out));
  CHECK_EQ(out.master, false);
  CHECK_EQ(out.volume, 77);
  CHECK_EQ(out.ids[(int)Event::Message], 65);
  CHECK_EQ(out.ids[(int)Event::Dm], 68);
  CHECK_EQ(out.ids[(int)Event::Sent], 56);
  CHECK_EQ(out.ids[(int)Event::Error], 77);
  CHECK_EQ(out.ids[(int)Event::NewNode], 70);
  CHECK_EQ(out.ids[(int)Event::Boot], om::sound::kSoundOff);
  // New fields: the L2's Mention default and the On default.
  CHECK_EQ(out.ids[(int)Event::Mention], om::sound::defaultSound(om::sound::Event::Mention));
  CHECK_EQ(out.ids[(int)Event::Mention], 69);
  CHECK(out.even_out);
  CHECK(out.welcome);

  // The next save is v3 and carries all of it (v1 had no even_out or welcome field).
  uint8_t v3[16];
  CHECK_EQ(tm::soundcfg::encodeSettings(out, v3, sizeof(v3)), 12);
  CHECK_EQ(v3[0], 3);
  CHECK_EQ(v3[1], 0);
  CHECK_EQ(v3[2], 77);
  CHECK_EQ(v3[3], 1);
  CHECK_EQ(v3[4], 1);
  CHECK_EQ(v3[5 + (int)Event::Message], 65);
  CHECK_EQ(v3[5 + (int)Event::Mention], 69);

  SoundSettings back;
  CHECK(tm::soundcfg::decodeSettings(v3, tm::soundcfg::kSettingsBytes, &back));
  CHECK_EQ(back.master, out.master);
  CHECK_EQ(back.volume, out.volume);
  CHECK_EQ(back.even_out, out.even_out);
  CHECK_EQ(back.welcome, out.welcome);
  for (int i = 0; i < tm::soundcfg::kEventCount; ++i) CHECK_EQ(back.ids[i], out.ids[i]);
}

// S551-G: a v2 eleven-byte save [2][master][volume][even_out][7 ids] keeps every stored value and gets
// Welcome = On (default), then re-encodes as v3.
void test_v2_migration() {
  printf("test  v2 11-byte blob -> all values kept, welcome defaults On, encode as v3\n");
  CHECK_EQ(tm::soundcfg::kSettingsBytesV2, 11);
  const uint8_t v2[11] = {
      2,     // version
      0,     // master Off
      44,    // volume 44
      0,     // even_out Off
      0xFF,  // Boot = Off
      65,    // Message = Soft Hi
      68,    // Dm = Wood Warm
      56,    // Sent = Soft Tick
      77,    // Error = Bell Fall
      70,    // NewNode = Soft Lo
      69,    // Mention = Chime Bright
  };
  SoundSettings out;
  CHECK(tm::soundcfg::decodeSettings(v2, sizeof(v2), &out));
  CHECK_EQ(out.master, false);
  CHECK_EQ(out.volume, 44);
  CHECK_EQ(out.even_out, false);
  CHECK(out.welcome);   // new in v3: default On
  CHECK_EQ(out.ids[(int)Event::Boot], om::sound::kSoundOff);
  CHECK_EQ(out.ids[(int)Event::Message], 65);
  CHECK_EQ(out.ids[(int)Event::Dm], 68);
  CHECK_EQ(out.ids[(int)Event::Sent], 56);
  CHECK_EQ(out.ids[(int)Event::Error], 77);
  CHECK_EQ(out.ids[(int)Event::NewNode], 70);
  CHECK_EQ(out.ids[(int)Event::Mention], 69);

  uint8_t v3[16];
  CHECK_EQ(tm::soundcfg::encodeSettings(out, v3, sizeof(v3)), 12);
  CHECK_EQ(v3[0], 3);
  CHECK_EQ(v3[1], 0);
  CHECK_EQ(v3[2], 44);
  CHECK_EQ(v3[3], 0);
  CHECK_EQ(v3[4], 1);   // welcome On
  SoundSettings back;
  CHECK(tm::soundcfg::decodeSettings(v3, tm::soundcfg::kSettingsBytes, &back));
  CHECK_EQ(back.master, out.master);
  CHECK_EQ(back.volume, out.volume);
  CHECK_EQ(back.even_out, out.even_out);
  CHECK_EQ(back.welcome, out.welcome);
  for (int i = 0; i < tm::soundcfg::kEventCount; ++i) CHECK_EQ(back.ids[i], out.ids[i]);
}

// S528 rD + S551-G: a wrong length or an unknown version is still refused, and `out` is untouched on failure.
void test_bad_blobs_refused() {
  printf("test  wrong length / unknown version refused; every version only accepts its own length\n");
  uint8_t v3[16];
  SoundSettings src = tm::soundcfg::defaultSettings();
  CHECK_EQ(tm::soundcfg::encodeSettings(src, v3, sizeof(v3)), 12);

  SoundSettings out = tm::soundcfg::defaultSettings();
  const SoundSettings before = out;
  CHECK(!tm::soundcfg::decodeSettings(nullptr, 0, &out));
  CHECK(!tm::soundcfg::decodeSettings(v3, 0, &out));
  CHECK(!tm::soundcfg::decodeSettings(v3, 8, &out));
  CHECK(!tm::soundcfg::decodeSettings(v3, 10, &out));
  CHECK(!tm::soundcfg::decodeSettings(v3, 11, &out));   // a v3 header with a v2 length
  CHECK(!tm::soundcfg::decodeSettings(v3, 13, &out));

  uint8_t bad[16];
  memcpy(bad, v3, 12);
  bad[0] = 0;
  CHECK(!tm::soundcfg::decodeSettings(bad, 12, &out));
  bad[0] = 4;
  CHECK(!tm::soundcfg::decodeSettings(bad, 12, &out));
  bad[0] = 1;   // a v1 header with a v3 length
  CHECK(!tm::soundcfg::decodeSettings(bad, 12, &out));
  bad[0] = 2;   // a v2 header with a v3 length
  CHECK(!tm::soundcfg::decodeSettings(bad, 12, &out));
  bad[0] = 2;   // a v2 header with a v1 length
  CHECK(!tm::soundcfg::decodeSettings(bad, 9, &out));

  CHECK_EQ(out.master, before.master);
  CHECK_EQ(out.volume, before.volume);
  CHECK_EQ(out.even_out, before.even_out);
  CHECK_EQ(out.welcome, before.welcome);
  for (int i = 0; i < tm::soundcfg::kEventCount; ++i) CHECK_EQ(out.ids[i], before.ids[i]);
}

// S528 rD: a mention replaces Message/DM only on an INCOMING line, and uses the real mentionsUs().
void test_mention_choice() {
  printf("test  mentionsUs true -> Mention over Message/DM; own line -> no event; Off still silences\n");
  const char* self = "TNMT";
  CHECK(om::ui::mentionsUs("hi @[TNMT]", self));
  CHECK(!om::ui::mentionsUs("hi there", self));

  const bool ch_mention = om::ui::mentionsUs("#chat hi @[TNMT]", self);
  const bool dm_mention = om::ui::mentionsUs("hello @TNMT, ping", self);
  CHECK(ch_mention);
  CHECK(dm_mention);
  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(false, ch_mention, false), (int)Event::Mention);
  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(true, dm_mention, false), (int)Event::Mention);

  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(false, false, false), (int)Event::Message);
  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(true, false, false), (int)Event::Dm);

  // Our own line never sounds, even when it contains our name.
  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(false, true, true), (int)Event::Count);
  CHECK_EQ((int)tm::soundcfg::incomingChatEvent(true, true, true), (int)Event::Count);

  // The SAME policy door as the replaced event: master Off or a stored Off silences Mention.
  SoundSettings s = tm::soundcfg::defaultSettings();
  CHECK(tm::soundcfg::shouldPlay(s, Event::Mention, false, false, false, true));
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Mention, true, false, false, true));
  s.master = false;
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Mention, false, false, false, true));
  s.master = true;
  s.ids[(int)Event::Mention] = om::sound::kSoundOff;
  CHECK(!tm::soundcfg::shouldPlay(s, Event::Mention, false, false, false, true));
}

void test_unknown_id_redirect() {
  printf("test  a retired id resolves through the L2's kRedirect, an unknown one falls back\n");
  SoundSettings s = tm::soundcfg::defaultSettings();
  tm::soundcfg::setChoice(s, Event::Message, 0);   // a retired EST-361 id
  CHECK_EQ(s.ids[(int)Event::Message], om::sound::resolveSound(0));
  CHECK_STR(tm::soundcfg::choiceName(s.ids[(int)Event::Message]), "Bell TK-TK");

  tm::soundcfg::setChoice(s, Event::Message, 3);   // another retired id
  CHECK_EQ(s.ids[(int)Event::Message], om::sound::resolveSound(3));

  tm::soundcfg::setChoice(s, Event::Message, 200);   // not an id at all
  CHECK_EQ(s.ids[(int)Event::Message], tm::soundcfg::defaultSoundFor(Event::Message));

  tm::soundcfg::setChoice(s, Event::Message, om::sound::kSoundOff);
  CHECK_EQ(s.ids[(int)Event::Message], om::sound::kSoundOff);

  // The same rule must run when a blob comes back: a stored 200 must not reach the synth.
  SoundSettings enc = tm::soundcfg::defaultSettings();
  uint8_t buf[tm::soundcfg::kSettingsBytes];
  tm::soundcfg::encodeSettings(enc, buf, sizeof(buf));
  buf[5 + (int)Event::Message] = 200;
  SoundSettings loaded;
  CHECK(tm::soundcfg::decodeSettings(buf, sizeof(buf), &loaded));
  CHECK_EQ(loaded.ids[(int)Event::Message], tm::soundcfg::defaultSoundFor(Event::Message));
}

void test_volume_steps() {
  printf("test  volume walks 0..100 in tens and wraps; +/- steps ten and clamps\n");
  CHECK_EQ(tm::soundcfg::nextVolume(0), 10);
  CHECK_EQ(tm::soundcfg::nextVolume(50), 60);
  CHECK_EQ(tm::soundcfg::nextVolume(90), 100);
  CHECK_EQ(tm::soundcfg::nextVolume(100), 0);

  // S514/EST-451: '+' / '-' are the same ten steps but CLAMP instead of wrapping, at both ends.
  CHECK_EQ(tm::soundcfg::stepVolume(60, 10), 70);
  CHECK_EQ(tm::soundcfg::stepVolume(60, -10), 50);
  CHECK_EQ(tm::soundcfg::stepVolume(90, 10), 100);
  CHECK_EQ(tm::soundcfg::stepVolume(10, -10), 0);
  CHECK_EQ(tm::soundcfg::stepVolume(100, 10), 100);   // no wrap at the top
  CHECK_EQ(tm::soundcfg::stepVolume(0, -10), 0);      // no wrap at the bottom
  CHECK_EQ(tm::soundcfg::stepVolume(100, -10), 90);
  CHECK_EQ(tm::soundcfg::stepVolume(0, 10), 10);
  CHECK_EQ(tm::soundcfg::stepVolume(200, -10), 90);   // a corrupt value is treated as 100, then stepped
}

}  // namespace


// S514 (Claude): the L2's volume curve, through the SAME arithmetic the device runs: the BSP's x0.70
// (badge_bsp_audio.c:100) and es8156_set_volume_percentage's clamp + lroundf (es8156.c:800-815), reproduced here.
static int codecRegisterFor(float bsp_pct) {
  float v = bsp_pct * 0.70f;
  if (v < 0.0f) v = 0.0f;
  if (v > 100.0f) v = 100.0f;
  const float db  = -95.5f + (v / 100.0f) * (32.0f - (-95.5f));
  long        reg = lroundf((db - (-95.5f)) / 0.5f);
  if (reg < 0) reg = 0;
  if (reg > 255) reg = 255;
  return (int)reg;
}

void test_volume_curve() {
  printf("test  volume: the L2 curve (60 %% = 0 dB) reaches the codec exactly\n");
  CHECK_EQ((int)tm::soundcfg::volumeRegister(0), 0x00);     // mute
  CHECK_EQ((int)tm::soundcfg::volumeRegister(1), 0x61);
  CHECK_EQ((int)tm::soundcfg::volumeRegister(60), 0xBF);    // 0 dB, as on the L2
  CHECK_EQ((int)tm::soundcfg::volumeRegister(100), 0xFF);   // +32 dB, the codec's top
  CHECK_EQ((int)tm::soundcfg::volumeRegister(250), 0xFF);   // clamped
  for (int p = 0; p <= 100; p++) {
    const int want = tm::soundcfg::volumeRegister((uint8_t)p);
    CHECK_EQ(codecRegisterFor(tm::soundcfg::bspVolumeForRegister((uint8_t)want)), want);
  }
  // The old path handed the percentage straight to the BSP: 100 % landed 38 dB below the L2's 100 %.
  CHECK(codecRegisterFor(100.0f) < tm::soundcfg::volumeRegister(100));
}

int main() {
  test_event_defaults();
  test_volume_curve();
  test_rate_gate();
  test_never_for_echo_duplicate_restored();
  test_welcome_policy();
  test_settings_round_trip();
  test_v1_migration();
  test_v2_migration();
  test_bad_blobs_refused();
  test_mention_choice();
  test_unknown_id_redirect();
  test_volume_steps();
  printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
