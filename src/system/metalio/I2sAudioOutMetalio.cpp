/**
 * @file I2sAudioOutMetalio.cpp
 * @brief UsbAudioOut's interface on the Metalio E-Ink4-Plus: its audio chip over I2S.
 *
 * On the T5 S3, UsbAudioSink decodes a book and writes PCM to a USB headphone adapter through
 * UsbAudioOut. The Metalio has no USB audio, but the same decoder fits its BH1098 chip
 * (lib/hal_metalio/MetalioBtAudio.h): this file implements UsbAudioOut.h for it, so UsbAudioSink
 * and the player run unchanged.
 *
 * - install() brings the chip up in a task (its mode switch takes ~1 s): UART, then mode 1, the
 *   onboard speaker. isConnected() is true once it acknowledged.
 * - The chip clocks I2S at 16 kHz and its firmware (V1.00) cannot change that, so bestRate() is
 *   always 16000 and the sink's Resampler converts the book to it.
 * - A panel refresh runs EPDiy's two line producers at top priority on both cores for 0.2-1.4 s,
 *   which starved the decoder long enough to drain the I2S DMA (90 ms): the sound broke up. So
 *   streamWrite() fills a PSRAM ring (RING_MS of decoded audio) and a feeder task at the
 *   producers' priority keeps the DMA topped up from it; the decoder catches up afterwards.
 *   Pausing stops the feeder (the ring keeps its audio for the resume); flush() empties the ring
 *   for a seek or a stop. streamBufferedMs() counts the ring, so the position can leave it out.
 * - Volume is applied by the feeder in software, as the vendor firmware does ((percent/100)^2).
 * - After the bring-up the chip task runs MetalioHeadphones (speaker or Bluetooth headphones); the
 *   feeder waits while it holds the output (headphones connecting), and the amplifier is on only
 *   on the speaker.
 */

#include "system/UsbAudioOut.h"

#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <Arduino.h>
#include <MetalioBtAudio.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "MetalioMicrophone.h"
#include "system/AudioModule.h"
#include "system/metalio/MetalioHeadphones.h"

namespace UsbAudioOut {

namespace {

constexpr uint32_t CHIP_RATE = 16000;
/** I2S DMA: 4 descriptors of 240 frames (MetalioBtAudio.cpp), 60 ms at 16 kHz. */
constexpr uint32_t DMA_MS = 4 * 240 * 1000 / CHIP_RATE;
/** Decoded audio held in PSRAM: longer than the slowest panel refresh (a 1.4 s GC16 frame). */
constexpr uint32_t RING_MS = 2500;
constexpr size_t RING_FRAMES = CHIP_RATE * RING_MS / 1000;
constexpr size_t CHUNK_FRAMES = 256;

std::atomic<State> g_state{State::Off};
std::atomic<uint32_t> connects{0};
std::atomic<uint32_t> rate{0};
std::atomic<int32_t> gain{0};  // Q16, 65536 = full scale
std::atomic<bool> paused{false};
Counters g_counters;
std::mutex routeLock;
bool capturing = false;

SemaphoreHandle_t ringLock = nullptr;  // guards the ring (indexes and contents); never held across I2S waits
SemaphoreHandle_t i2sLock = nullptr;   // held by the feeder while it writes I2S, and by streamStop()
int16_t* ring = nullptr;               // stereo frames, PSRAM
size_t ringHead = 0;                   // next frame written
size_t ringTail = 0;                   // next frame played
size_t ringUsed = 0;

void chipTask(void*) {
  metalio_audio::begin();
  bool ok = false;
  for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
    ok = metalio_audio::setSpeakerMode();
    if (!ok) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  // Not answering: stuck from before the S31 restarted (it stays powered). Power it off and on.
  for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
    if (attempt == 0) {
      AudioModule::logf("Audio chip: no answer, power-cycling it");
      metalio_audio::powerCycleChip();
    }
    ok = metalio_audio::setSpeakerMode();
    if (!ok) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  if (ok) {
    ++connects;
    AudioModule::logf("Audio chip: speaker mode, %lu Hz", static_cast<unsigned long>(CHIP_RATE));
    // The I2S DMA buffers come from internal RAM, which Wi-Fi takes when it starts: reserve them now.
    if (metalio_audio::startI2s(CHIP_RATE)) metalio_audio::stopI2s();
    g_state.store(State::Ready);
    MetalioHeadphones::run();  // owns the chip from here: speaker or Bluetooth headphones
  }
  g_state.store(State::Failed);
  AudioModule::logf("Audio chip: no answer to the mode switch");
  vTaskDelete(nullptr);
}

/**
 * Moves the ring to the I2S DMA. At configMAX_PRIORITIES - 1, EPDiy's producers' priority, so a
 * refresh time-slices with it rather than starving it; it needs little CPU and blocks in the I2S
 * write while the DMA is full.
 */
/**
 * The chip drives the I2S clock, and changes it when it switches between the speaker and Bluetooth.
 * A switch while the stream runs (a book starting before its headphones connect) can leave our
 * slave channel out of step with no clock it follows: every write then times out, the book is
 * silent and its position stops. So the channel is restarted (disable, enable: nothing is
 * reallocated) after each hold for a switch, and whenever writes keep timing out.
 */
constexpr int STALLED_WRITES = 3;  // 3 x 500 ms with no clock
constexpr uint32_t RESTART_EVERY_MS = 3000;
constexpr int RESTARTS_BEFORE_RESET = 3;                  // channel restarts that did not help: the chip itself
constexpr uint32_t AUTO_RESET_EVERY_MS = 10 * 60 * 1000;  // a reset that did not help is not repeated soon

void restartI2s(const char* why) {
  metalio_audio::stopI2s();
  const bool ok = metalio_audio::startI2s(CHIP_RATE);
  AudioModule::logf("Audio chip: I2S restarted (%s)%s", why, ok ? "" : ", failed");
}

void feederTask(void*) {
  static int32_t wide[CHUNK_FRAMES * 2];
  bool wasHeld = false;
  int stalled = 0;
  int fruitlessRestarts = 0;  // since audio last got through
  uint32_t lastAutoResetMs = 0;
  uint32_t lastRestartMs = 0;
  for (;;) {
    const bool held = MetalioHeadphones::holdOutput();
    if (held) wasHeld = true;
    if (paused.load() || rate.load() == 0 || held) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    if (wasHeld) {
      wasHeld = false;
      stalled = 0;
      xSemaphoreTake(i2sLock, portMAX_DELAY);
      if (rate.load() != 0) restartI2s("output route changed");
      xSemaphoreGive(i2sLock);
      lastRestartMs = millis();
    }
    xSemaphoreTake(ringLock, portMAX_DELAY);
    const size_t n = std::min({CHUNK_FRAMES, ringUsed, RING_FRAMES - ringTail});
    if (n == 0 || rate.load() == 0) {
      xSemaphoreGive(ringLock);
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    const int32_t g = gain.load();
    const int16_t* src = ring + ringTail * 2;
    for (size_t i = 0; i < n * 2; ++i) wide[i] = static_cast<int32_t>(src[i]) * g;
    ringTail = (ringTail + n) % RING_FRAMES;
    ringUsed -= n;
    // The ring is free again before the (blocking) write: holding it there kept the decoder, a
    // lower priority, from ever refilling it, so the ring ran nearly empty.
    xSemaphoreGive(ringLock);
    xSemaphoreTake(i2sLock, portMAX_DELAY);  // streamStop() cannot take I2S away mid-write
    if (rate.load() != 0) {
      if (metalio_audio::write(wide, n, 500) < n) {
        ++g_counters.writeTimeouts;
        if (++stalled >= STALLED_WRITES && millis() - lastRestartMs >= RESTART_EVERY_MS) {
          if (++fruitlessRestarts > RESTARTS_BEFORE_RESET &&
              (lastAutoResetMs == 0 || millis() - lastAutoResetMs >= AUTO_RESET_EVERY_MS)) {
            AudioModule::logf("Audio chip: still no clock, resetting the chip");
            MetalioHeadphones::requestChipReset();  // holds the output while it runs
            lastAutoResetMs = millis();
            fruitlessRestarts = 0;
          } else {
            restartI2s("no clock from the chip");
          }
          lastRestartMs = millis();
          stalled = 0;
        }
      } else {
        stalled = 0;
        fruitlessRestarts = 0;
      }
    }
    xSemaphoreGive(i2sLock);
  }
}

}  // namespace

bool install() {
  State expected = State::Off;
  if (!g_state.compare_exchange_strong(expected, State::Waiting)) return expected != State::Failed;
  if (gain.load() == 0) setVolume(60);
  ring =
      static_cast<int16_t*>(heap_caps_malloc(RING_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  ringLock = xSemaphoreCreateMutex();
  i2sLock = xSemaphoreCreateMutex();
  if (!ring || !ringLock || !i2sLock) {
    g_state.store(State::Failed);
    AudioModule::logf("Audio chip: out of memory for the output buffer");
    return false;
  }
  xTaskCreatePinnedToCore(feederTask, "audio_feed", 4096, nullptr, configMAX_PRIORITIES - 1, nullptr, 1);
  return xTaskCreatePinnedToCore(chipTask, "audio_chip", 6144, nullptr, 2, nullptr, 1) == pdPASS;
}

void uninstall() {
  streamStop();
  g_state.store(State::Off);
}

State state() { return g_state.load(); }

DeviceInfo device() {
  DeviceInfo info;
  snprintf(info.product, sizeof(info.product), "BH1098 speaker");
  snprintf(info.formats, sizeof(info.formats), "16-bit 2ch 16000");
  info.rates[0] = CHIP_RATE;
  info.rateCount = 1;
  return info;
}

Counters counters() { return g_counters; }

bool isConnected() {
  const State s = g_state.load();
  return s == State::Ready || s == State::Playing;
}

bool playTestTone() {
  if (!isConnected() || !streamStart(CHIP_RATE)) return false;
  int16_t frames[CHUNK_FRAMES * 2];
  float phase = 0.0f;
  for (uint32_t done = 0; done < CHIP_RATE; done += CHUNK_FRAMES) {
    for (size_t i = 0; i < CHUNK_FRAMES; ++i) {
      const auto s = static_cast<int16_t>(std::sin(phase) * 8000.0f);
      frames[i * 2] = frames[i * 2 + 1] = s;
      phase += 2.0f * static_cast<float>(M_PI) * 1000.0f / CHIP_RATE;
    }
    streamWrite(frames, CHUNK_FRAMES, 500);
  }
  vTaskDelay(pdMS_TO_TICKS(streamBufferedMs()));
  streamStop();
  ++g_counters.tones;
  return true;
}

uint32_t connectCounter() { return connects.load(); }

uint32_t bestRate(uint32_t) { return isConnected() ? CHIP_RATE : 0; }

bool MetalioMicrophone::begin(uint32_t sampleRate) {
  std::lock_guard<std::mutex> guard(routeLock);
  error_ = nullptr;
  if (sampleRate != CHIP_RATE || !isConnected()) {
    error_ = "Audio chip not ready";
    return false;
  }
  if (rate.load() || capturing || !MetalioHeadphones::speakerRoute() || MetalioHeadphones::holdOutput()) {
    error_ = "Stop playback and use speaker mode";
    return false;
  }
  capturing = metalio_audio::enableInput();
  if (!capturing) error_ = metalio_audio::inputError();
  return capturing;
}

int MetalioMicrophone::read(int16_t* samples, size_t count, uint32_t timeoutMs) {
  if (!MetalioHeadphones::speakerRoute() || MetalioHeadphones::holdOutput()) return -1;
  return metalio_audio::readInput(samples, count, timeoutMs);
}

void MetalioMicrophone::end() {
  std::lock_guard<std::mutex> guard(routeLock);
  if (capturing) metalio_audio::disableInput();
  capturing = false;
}

bool streamStart(const uint32_t requested) {
  std::lock_guard<std::mutex> guard(routeLock);
  if (capturing) return false;
  if (!isConnected() || requested != CHIP_RATE || !ring) return false;
  if (rate.load() == CHIP_RATE) return true;
  // A failed start (no internal RAM for the DMA) is retried at most every second, not on every
  // call: the retries flooded the log and slowed the screens.
  static bool failed = false;
  static uint32_t failedAtMs = 0;
  if (failed && millis() - failedAtMs < 1000) return false;
  if (!metalio_audio::startI2s(CHIP_RATE)) {
    failed = true;
    failedAtMs = millis();
    return false;
  }
  failed = false;
  metalio_audio::setAmplifier(MetalioHeadphones::speakerRoute());
  rate.store(CHIP_RATE);
  MetalioHeadphones::onPlay();
  return true;
}

size_t streamWrite(const int16_t* frames, const size_t count, const uint32_t timeoutMs) {
  if (rate.load() == 0 || !ring) return 0;
  const uint32_t started = millis();
  size_t done = 0;
  while (done < count) {
    xSemaphoreTake(ringLock, portMAX_DELAY);
    const size_t n = std::min({count - done, RING_FRAMES - ringUsed, RING_FRAMES - ringHead});
    if (n > 0) {
      std::memcpy(ring + ringHead * 2, frames + done * 2, n * 2 * sizeof(int16_t));
      ringHead = (ringHead + n) % RING_FRAMES;
      ringUsed += n;
      done += n;
    }
    xSemaphoreGive(ringLock);
    if (n == 0) {
      if (millis() - started >= timeoutMs) break;  // full: the caller retries
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  return done;
}

void streamStop() {
  std::lock_guard<std::mutex> guard(routeLock);
  flush();
  if (rate.exchange(0) == 0) return;
  xSemaphoreTake(i2sLock, portMAX_DELAY);  // the feeder writes I2S only while holding it
  metalio_audio::setAmplifier(false);
  metalio_audio::stopI2s();
  xSemaphoreGive(i2sLock);
}

uint32_t streamRate() { return rate.load(); }

uint32_t streamBufferedMs() {
  if (!ringLock) return DMA_MS;
  xSemaphoreTake(ringLock, portMAX_DELAY);
  const size_t used = ringUsed;
  xSemaphoreGive(ringLock);
  return static_cast<uint32_t>(used * 1000 / CHIP_RATE) + DMA_MS;
}

bool setVolume(const uint8_t percent) {
  const float v = std::min<uint8_t>(percent, 100) / 100.0f;
  gain.store(static_cast<int32_t>(v * v * 65536.0f));
  return true;
}

void flush() {
  if (!ringLock) return;
  xSemaphoreTake(ringLock, portMAX_DELAY);
  ringHead = ringTail = ringUsed = 0;
  xSemaphoreGive(ringLock);
}

void setPaused(const bool on) { paused.store(on); }

}  // namespace UsbAudioOut

#endif  // INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
