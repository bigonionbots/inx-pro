/**
 * @file GameSound.cpp
 * @brief Definitions for GameSound (see the header).
 */

#include "GameSound.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS && INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <Arduino.h>
#include <Preferences.h>
#include <esp_heap_caps.h>

#include <algorithm>

#include "GameModeSettings.h"
#include "games/gb/GbSession.h"
#include "system/UsbAudioOut.h"
#include "system/metalio/MetalioHeadphones.h"

namespace GameSound {

namespace {

using GameModeSettings::Sound;

constexpr uint32_t kChipRate = 16000;
/** Past this much queued (the chip's 60 ms DMA included), a frame's sound is dropped. */
constexpr uint32_t kMaxQueuedMs = 160;
constexpr uint32_t kStatsMs = 4000;
// Per frame: 16000 * 16743 us = ~268 samples.
constexpr int kFrameMax = 512;
static_assert(GBS_AUDIO_RATE == kChipRate, "the APU renders at the chip's rate (GbApu.c)");

int16_t* gMono = nullptr;    // one frame, PSRAM
int16_t* gStereo = nullptr;  // the same in both channels, PSRAM
int64_t gRemainderUs = 0;    // frame time not yet turned into whole samples (x GBS_AUDIO_RATE)

bool gEnabled = false;   // this game emulates sound
int gStartFailures = 0;  // this game's failed stream starts (no I2S DMA memory)
bool gHeadphonesPaired = false;
int gRequested = 0;  // the audiolink::Output last asked of MetalioHeadphones, 0 none

uint32_t gStatsStart = 0;
uint32_t gWritten = 0;
uint32_t gDropped = 0;
uint32_t gFrames = 0;

/** The reader's paired headphones (MetalioHeadphones keeps them in NVS "metalio_bt"). */
bool headphonesPaired() {
  Preferences prefs;
  if (!prefs.begin("metalio_bt", true)) return false;
  uint8_t address[6];
  const bool paired = prefs.getBytes("addr", address, 6) == 6;
  prefs.end();
  return paired;
}

bool chipReady() { return UsbAudioOut::isConnected(); }

/** Points MetalioHeadphones at the chosen output, once the chip runs it. */
void resolveOutput() {
  const Sound sound = GameModeSettings::sound();
  if (sound == Sound::Off || !chipReady()) return;
  // Headphones only if the reader paired some: otherwise the chip would wait in Bluetooth mode.
  const audiolink::Output want =
      sound == Sound::Headphones && gHeadphonesPaired ? audiolink::Output::Bluetooth : audiolink::Output::I2s;
  if (gRequested == static_cast<int>(want)) return;
  gRequested = static_cast<int>(want);
  MetalioHeadphones::selectOutput(want);
  INX_SERIAL.printf("[GAMEMODE] sound: %s\n", want == audiolink::Output::Bluetooth ? "headphones" : "speaker");
}

bool buffers() {
  constexpr uint32_t kCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  if (!gMono) gMono = static_cast<int16_t*>(heap_caps_malloc(kFrameMax * sizeof(int16_t), kCaps));
  if (!gStereo) gStereo = static_cast<int16_t*>(heap_caps_malloc(kFrameMax * 2 * sizeof(int16_t), kCaps));
  return gMono && gStereo;
}

}  // namespace

void begin() {
  gHeadphonesPaired = headphonesPaired();
  apply();
}

void apply() {
  UsbAudioOut::setVolume(static_cast<uint8_t>(GameModeSettings::volume()));
  if (GameModeSettings::sound() == Sound::Off) return;
  if (UsbAudioOut::state() == UsbAudioOut::State::Off) {
    INX_SERIAL.printf("[GAMEMODE] sound: starting the audio chip\n");
    UsbAudioOut::install();
  }
  resolveOutput();
}

void poll() { resolveOutput(); }

void waitForChip() {
  if (GameModeSettings::sound() == Sound::Off) return;
  const uint32_t started = millis();
  while (UsbAudioOut::state() == UsbAudioOut::State::Waiting && millis() - started < 4000) delay(20);
}

bool enabled() { return GameModeSettings::sound() != Sound::Off && buffers(); }

void startGame() {
  gEnabled = enabled();
  gRemainderUs = 0;
  gStatsStart = millis();
  gWritten = gDropped = gFrames = 0;
  gStartFailures = 0;
  if (!gEnabled) return;
  resolveOutput();
  if (chipReady() && !UsbAudioOut::streamStart(kChipRate)) ++gStartFailures;
}

void stopGame() {
  if (UsbAudioOut::streamRate() != 0) UsbAudioOut::streamStop();
  gEnabled = false;
}

void frame(const int64_t frameUs) {
  if (!gEnabled) return;
  // This frame's samples; the fraction is carried to the next frame.
  const int64_t scaled = frameUs * GBS_AUDIO_RATE + gRemainderUs;
  const int made = std::min<int>(static_cast<int>(scaled / 1000000), kFrameMax);
  gRemainderUs = scaled % 1000000;
  gbs_render_audio(gMono, made);
  for (int i = 0; i < made; ++i) gStereo[i * 2] = gStereo[i * 2 + 1] = gMono[i];

  ++gFrames;
  // A start that fails (no DMA memory for I2S) is tried three times, then not again this game:
  // retried every second, the I2S setup's attempts disturbed the panel's DMA (heavy ghosting).
  constexpr int kMaxStartFailures = 3;
  static uint32_t lastTryMs = 0;
  if (UsbAudioOut::streamRate() == 0 && chipReady() && gStartFailures < kMaxStartFailures &&
      millis() - lastTryMs >= 1000) {
    lastTryMs = millis();
    resolveOutput();
    if (!UsbAudioOut::streamStart(kChipRate) && ++gStartFailures == kMaxStartFailures) {
      INX_SERIAL.printf("[GAMEMODE] sound: the audio output would not start (no DMA memory); off for this game\n");
    }
  }
  if (UsbAudioOut::streamRate() != 0 && made > 0) {
    if (UsbAudioOut::streamBufferedMs() > kMaxQueuedMs) {
      ++gDropped;
    } else {
      gWritten += static_cast<uint32_t>(UsbAudioOut::streamWrite(gStereo, static_cast<size_t>(made), 0));
    }
  } else {
    ++gDropped;
  }

  if (millis() - gStatsStart >= kStatsMs) {
    INX_SERIAL.printf("[GAMEMODE] sound: %s, %lu Hz out, %lu of %lu frames dropped, %lu ms queued\n", statusText(),
                      static_cast<unsigned long>(gWritten * 1000 / (millis() - gStatsStart)),
                      static_cast<unsigned long>(gDropped), static_cast<unsigned long>(gFrames),
                      static_cast<unsigned long>(UsbAudioOut::streamRate() ? UsbAudioOut::streamBufferedMs() : 0));
    gStatsStart = millis();
    gWritten = gDropped = gFrames = 0;
  }
}

const char* statusText() {
  const Sound sound = GameModeSettings::sound();
  if (sound == Sound::Off) return "Off";
  switch (UsbAudioOut::state()) {
    case UsbAudioOut::State::Off:
    case UsbAudioOut::State::Waiting:
      return "Starting";
    case UsbAudioOut::State::Failed:
      return "Audio chip not answering";
    default:
      break;
  }
  if (sound == Sound::Headphones) {
    if (!gHeadphonesPaired) return "No headphones paired";
    if (MetalioHeadphones::state() == audiolink::BtState::Connected) return "Headphones";
    return "Headphones (connecting)";
  }
  return "Speaker";
}

}  // namespace GameSound

#endif
