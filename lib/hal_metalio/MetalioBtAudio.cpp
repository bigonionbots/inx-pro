/**
 * @file MetalioBtAudio.cpp
 * @brief Definitions for the Metalio E-Ink4-Plus audio chip interface (see MetalioBtAudio.h).
 */

#include "MetalioBtAudio.h"

#include <Arduino.h>
#include <HardwareSerial.h>
#include <MetalioEInk4PlusBoard.h>
#include <driver/i2s_std.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace metalio_audio {
namespace {

constexpr int kUartTx = 39;
constexpr int kUartRx = 38;
constexpr uint32_t kUartBaud = 115200;
constexpr gpio_num_t kBclk = GPIO_NUM_42;
constexpr gpio_num_t kWs = GPIO_NUM_43;
constexpr gpio_num_t kDout = GPIO_NUM_44;
constexpr gpio_num_t kDin = GPIO_NUM_45;

HardwareSerial& uart() { return Serial1; }
bool g_uartReady = false;
i2s_chan_handle_t g_tx = nullptr;
i2s_chan_handle_t g_rx = nullptr;  // the microphone, only while recording
bool g_rxEnabled = false;
std::string g_line;

}  // namespace

/** Reads what has arrived; returns true with a complete line in `line`. */
bool readLine(std::string& line) {
  while (uart().available() > 0) {
    const int c = uart().read();
    if (c == '\r' || c == '\n') {
      if (g_line.empty()) continue;
      line.swap(g_line);
      g_line.clear();
      INX_SERIAL.printf("[%lu] [BTAUDIO] < %s\n", millis(), line.c_str());
      return true;
    }
    if (c >= 32 && c < 127 && g_line.size() < 160) g_line.push_back(static_cast<char>(c));
  }
  return false;
}

namespace {

/** Logs whatever the chip sends for `ms`. */
void drain(const uint32_t ms) {
  const uint32_t until = millis() + ms;
  std::string line;
  while (static_cast<int32_t>(until - millis()) > 0) {
    if (!readLine(line)) delay(5);
  }
}

}  // namespace

bool begin() {
  if (g_uartReady) return true;
  uart().begin(kUartBaud, SERIAL_8N1, kUartRx, kUartTx);
  g_uartReady = true;
  INX_SERIAL.printf("[%lu] [BTAUDIO] UART1 up (TX %d, RX %d)\n", millis(), kUartTx, kUartRx);
  return true;
}

bool command(const char* cmd, const char* expect, const int timeoutMs, std::string* reply) {
  if (!begin()) return false;
  std::string line;
  while (readLine(line)) {
  }  // drop anything stale (logged)
  INX_SERIAL.printf("[%lu] [BTAUDIO] > %s\n", millis(), cmd);
  uart().print(cmd);
  uart().print("\r\n");
  const uint32_t until = millis() + static_cast<uint32_t>(timeoutMs);
  while (static_cast<int32_t>(until - millis()) > 0) {
    if (!readLine(line)) {
      delay(5);
      continue;
    }
    if (!expect || line.find(expect) != std::string::npos) {
      if (reply) *reply = line;
      return true;
    }
  }
  INX_SERIAL.printf("[%lu] [BTAUDIO] no reply%s%s to %s\n", millis(), expect ? " with " : "", expect ? expect : "",
                    cmd);
  return false;
}

void send(const char* cmd) {
  if (!begin()) return;
  INX_SERIAL.printf("[%lu] [BTAUDIO] > %s\n", millis(), cmd);
  uart().print(cmd);
  uart().print("\r\n");
}

void powerCycleChip() {
  namespace plus = freeink::metalioplus;
  INX_SERIAL.printf("[%lu] [BTAUDIO] power-cycling the chip\n", millis());
  setAmplifier(false);
  plus::setOutput(plus::PIN_RADIO_POWER, false);
  delay(600);
  plus::setOutput(plus::PIN_RADIO_POWER, true);
  drain(1500);  // its boot chatter
}

bool setSpeakerMode() {
  command("AT+RX=2", nullptr, 0);
  drain(700);
  return command("AT+MODE=1", "SET MODE 1", 1000);
}

namespace {
uint32_t g_rate = 0;
bool g_enabled = false;

/** Deletes the microphone channel and frees its DMA buffers. */
void releaseInput() {
  if (!g_rx) return;
  if (g_rxEnabled) i2s_channel_disable(g_rx);
  i2s_del_channel(g_rx);
  g_rx = nullptr;
  g_rxEnabled = false;
}

/** Deletes the channels and frees their DMA buffers. */
void releaseI2s() {
  releaseInput();
  if (g_tx) {
    if (g_enabled) i2s_channel_disable(g_tx);
    i2s_del_channel(g_tx);
    g_tx = nullptr;
  }
  g_enabled = false;
  g_rate = 0;
}

/** As the vendor: slave, stereo 32-bit, Philips; no clock divider (the chip drives BCLK). */
i2s_std_config_t stdConfig(const uint32_t sampleRate) {
  i2s_std_config_t std = {};
  std.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
  std.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  std.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  std.gpio_cfg.bclk = kBclk;
  std.gpio_cfg.ws = kWs;
  std.gpio_cfg.dout = kDout;
  std.gpio_cfg.din = kDin;
  return std;
}
}  // namespace

void stopI2s() {
  // The channel and its DMA buffers stay: once Wi-Fi is up there may be no internal DMA memory to
  // allocate them again (startI2s() at a new rate still recreates them).
  if (g_tx && g_enabled) i2s_channel_disable(g_tx);
  g_enabled = false;
}

bool startI2s(const uint32_t sampleRate) {
  if (g_tx && g_rate == sampleRate) {
    if (g_enabled) return true;
    const esp_err_t err = i2s_channel_enable(g_tx);
    g_enabled = err == ESP_OK;
    if (!g_enabled) INX_SERIAL.printf("[%lu] [BTAUDIO] I2S enable: %s\n", millis(), esp_err_to_name(err));
    return g_enabled;
  }
  releaseI2s();
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
  chan.dma_desc_num = 4;  // 60 ms: the feeder's PSRAM ring covers refreshes, and internal RAM is short
  chan.dma_frame_num = 240;
  chan.auto_clear_after_cb = true;
  // TX only: the microphone (RX) channel is created only while recording, so its DMA buffers do
  // not hold internal RAM that Wi-Fi and Bluetooth need.
  esp_err_t err = i2s_new_channel(&chan, &g_tx, nullptr);
  if (err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [BTAUDIO] i2s_new_channel: %s\n", millis(), esp_err_to_name(err));
    return false;
  }
  const i2s_std_config_t std = stdConfig(sampleRate);
  const char* stage = "tx init";
  err = i2s_channel_init_std_mode(g_tx, &std);

  if (err == ESP_OK) {
    stage = "tx enable";
    err = i2s_channel_enable(g_tx);
  }

  if (err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [BTAUDIO] I2S %s: %s\n", millis(), stage, esp_err_to_name(err));
    releaseI2s();
    return false;
  }
  g_rate = sampleRate;
  g_enabled = true;
  INX_SERIAL.printf("[%lu] [BTAUDIO] I2S slave up for %lu Hz\n", millis(), static_cast<unsigned long>(sampleRate));
  return true;
}

const char* g_inputError = nullptr;

bool enableInput() {
  // The RX channel joins the TX channel's port; the driver shares BCLK/WS (full duplex) because the
  // configurations match. It needs the TX channel's rate, so the output must have been set up.
  g_inputError = nullptr;
  if (g_rxEnabled) return true;
  if (!g_tx || !g_rate) {
    g_inputError = "Audio output not ready";
    return false;
  }
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
  // Only the microphone slot, 16 bits: 6 x 128 frames x 2 bytes = 1.5 KB of internal DMA RAM for
  // 48 ms at 16 kHz (both 32-bit slots took 4 KB, which a long Wi-Fi session leaves no room for).
  chan.dma_desc_num = 6;
  chan.dma_frame_num = 128;
  esp_err_t err = i2s_new_channel(&chan, nullptr, &g_rx);
  const char* stage = "rx new";
  if (err == ESP_OK) {
    // BH1098 mode 1: left is the microphone, right the playback reference. Frames stay 2 x 32 bits
    // so the channel shares BCLK/WS with the output (full duplex); the 16 bits are the slot's top.
    i2s_std_config_t std = stdConfig(g_rate);
    std.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
    std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std.slot_cfg.ws_width = 32;
    std.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    stage = "rx init";
    err = i2s_channel_init_std_mode(g_rx, &std);
  }
  if (err == ESP_OK) {
    stage = "rx enable";
    err = i2s_channel_enable(g_rx);
  }
  if (err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [BTAUDIO] I2S %s: %s (free internal %u)\n", millis(), stage, esp_err_to_name(err),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));
    g_inputError = err == ESP_ERR_NO_MEM ? "Not enough memory for the microphone" : "Microphone failed to start";
    releaseInput();
    return false;
  }
  g_rxEnabled = true;
  return true;
}

void disableInput() { releaseInput(); }

const char* inputError() { return g_inputError; }

int readInput(int16_t* samples, size_t count, uint32_t timeoutMs) {
  if (!g_rx || !g_rxEnabled) return -1;
  // The microphone slot only (enableInput()), 16 bits; x16 as before (it was the slot's 32 bits >> 12).
  size_t bytes = 0;
  i2s_channel_read(g_rx, samples, count * sizeof(int16_t), &bytes, timeoutMs);
  const size_t frames = bytes / sizeof(int16_t);
  for (size_t i = 0; i < frames; ++i) {
    samples[i] = static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>(samples[i]) * 16, -32768, 32767));
  }
  return static_cast<int>(frames);
}

size_t write(const int32_t* frames, const size_t count, const uint32_t timeoutMs) {
  if (!g_tx) return 0;
  size_t written = 0;
  i2s_channel_write(g_tx, frames, count * 2 * sizeof(int32_t), &written, timeoutMs);
  return written / (2 * sizeof(int32_t));
}

void setAmplifier(const bool on) { freeink::metalioplus::setOutput(freeink::metalioplus::PIN_AMP_ENABLE, on); }

namespace {

/** Plays `seconds` of a sine at `hz`, assuming `rate`; logs the frame rate the chip's clock gave. */
void playTone(const uint32_t rate, const float hz, const float seconds) {
  constexpr size_t kChunk = 256;
  std::unique_ptr<int32_t[]> buf(new int32_t[kChunk * 2]);
  const size_t total = static_cast<size_t>(rate * seconds);
  float phase = 0.0f;
  const float step = 2.0f * static_cast<float>(M_PI) * hz / static_cast<float>(rate);
  size_t sent = 0;
  const uint32_t started = millis();
  while (sent < total) {
    for (size_t i = 0; i < kChunk; ++i) {
      const int32_t s = static_cast<int32_t>(std::sin(phase) * 6000.0f) << 16;  // about -15 dBFS
      buf[i * 2] = s;
      buf[i * 2 + 1] = s;
      phase += step;
      if (phase > 2.0f * static_cast<float>(M_PI)) phase -= 2.0f * static_cast<float>(M_PI);
    }
    const size_t n = write(buf.get(), kChunk, 500);
    if (n == 0) {
      INX_SERIAL.printf("[%lu] [BTAUDIO] write timed out after %u frames: no I2S clock from the chip?\n", millis(),
                        static_cast<unsigned>(sent));
      return;
    }
    sent += n;
  }
  const uint32_t elapsed = millis() - started;
  INX_SERIAL.printf("[%lu] [BTAUDIO] tone %.0f Hz: %u frames in %lu ms = %lu frames/s (asked %lu)\n", millis(), hz,
                    static_cast<unsigned>(sent), static_cast<unsigned long>(elapsed),
                    static_cast<unsigned long>(elapsed ? sent * 1000ULL / elapsed : 0),
                    static_cast<unsigned long>(rate));
}

void selfTestTask(void*) {
  delay(4000);
  INX_SERIAL.printf("[%lu] [BTAUDIO] self-test start\n", millis());
  begin();
  drain(300);
  command("AT+GVER=1", "AT+GVER=", 1000);
  command("AT+GLBN=1", "AT+LOCAL_NAME=", 1000);
  const bool mode = setSpeakerMode();
  INX_SERIAL.printf("[%lu] [BTAUDIO] speaker mode %s\n", millis(), mode ? "OK" : "FAILED");

  if (startI2s(16000)) {
    setAmplifier(true);
    playTone(16000, 1000.0f, 2.0f);
    setAmplifier(false);
  }

  command("AT+SAMPLE=44100", nullptr, 1000);
  drain(1000);
  if (startI2s(44100)) {
    setAmplifier(true);
    playTone(44100, 440.0f, 2.0f);
    setAmplifier(false);
  }
  stopI2s();
  drain(500);
  INX_SERIAL.printf("[%lu] [BTAUDIO] self-test done\n", millis());
  vTaskDelete(nullptr);
}

}  // namespace

void startSelfTest() { xTaskCreatePinnedToCore(selfTestTask, "btaudio_test", 6144, nullptr, 1, nullptr, 1); }

}  // namespace metalio_audio
