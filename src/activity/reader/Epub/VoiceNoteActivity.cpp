#include "VoiceNoteActivity.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cstring>

#include "images/MicOn.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

namespace {
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kReadSamples = 256;
constexpr uint32_t kMaxRecordingBytes = kSampleRate * sizeof(int16_t) * 60;
constexpr uint32_t kCaptureTaskStackWords = 4096;
constexpr int kRecordButtonRadius = 86;
constexpr int kMicIconWidth = 72;
constexpr int kMicIconHeight = 75;
constexpr int kWaveBarWidth = 6;
constexpr int kWaveBarGap = 8;
constexpr int kWaveBarCount = 7;

int recordButtonCenterX(const GfxRenderer& renderer) { return renderer.getScreenWidth() / 2; }

int recordButtonCenterY(const GfxRenderer& renderer) { return renderer.getScreenHeight() / 2; }

bool isRecordButtonTap(const GfxRenderer& renderer, const int x, const int y) {
  const int dx = x - recordButtonCenterX(renderer);
  const int dy = y - recordButtonCenterY(renderer);
  constexpr int hitRadius = kRecordButtonRadius + 24;
  return dx * dx + dy * dy <= hitRadius * hitRadius;
}

void putLe16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void putLe32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

bool writeWavHeader(FsFile& file, uint32_t dataBytes) {
  uint8_t h[44] = {};
  memcpy(h + 0, "RIFF", 4);
  putLe32(h + 4, 36u + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  putLe32(h + 16, 16);
  putLe16(h + 20, 1);
  putLe16(h + 22, 1);
  putLe32(h + 24, kSampleRate);
  putLe32(h + 28, kSampleRate * sizeof(int16_t));
  putLe16(h + 32, sizeof(int16_t));
  putLe16(h + 34, 16);
  memcpy(h + 36, "data", 4);
  putLe32(h + 40, dataBytes);
  return file.seek(0) && file.write(h, sizeof(h)) == sizeof(h);
}

void correctDcOffset(int16_t* samples, size_t sampleCount, int32_t& previousInput, int32_t& previousOutput) {
  constexpr int dcFilterShift = 10;
  for (size_t index = 0; index < sampleCount; ++index) {
    const int32_t input = static_cast<int32_t>(samples[index]) << 16;
    const int32_t output = std::clamp<int64_t>(
        static_cast<int64_t>(input) - previousInput + previousOutput - (previousOutput >> dcFilterShift), INT32_MIN,
        INT32_MAX);
    previousInput = input;
    previousOutput = output;
    const int32_t pcm = output >> 16;
    samples[index] = static_cast<int16_t>(std::clamp(pcm, static_cast<int32_t>(-32768), static_cast<int32_t>(32767)));
  }
}
}

VoiceNoteActivity::VoiceNoteActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                     std::string outputDirectory,
                                     std::function<void(const std::string&, bool)> onComplete,
                                     std::function<void()> onCancel, std::function<void()> onType)
    : Activity("VoiceNote", renderer, mappedInput),
      outputDirectory_(std::move(outputDirectory)),
      onComplete_(std::move(onComplete)),
      onCancel_(std::move(onCancel)),
      onType_(std::move(onType)) {}

VoiceNoteActivity::~VoiceNoteActivity() { stopCapture(false); }

void VoiceNoteActivity::onEnter() {
  Activity::onEnter();
  render();
}

bool VoiceNoteActivity::saveRecording() {
  SdIoMutex::Lock sd;
  if (!captureBuffer_ || !audioBytes_ || !SdMan.ensureDirectoryExists(outputDirectory_.c_str())) return false;
  // Never truncate an existing note if the uptime repeats after reboot.
  uint32_t id = millis();
  do {
    audioPath_ = outputDirectory_ + "/voice_" + std::to_string(id++) + ".wav";
  } while (SdMan.exists(audioPath_.c_str()));

  FsFile file;
  if (!SdMan.openFileForWrite("VOICE", audioPath_.c_str(), file)) return false;
  const size_t bytes = audioBytes_.load();
  bool ok = writeWavHeader(file, bytes);
  size_t written = 0;
  while (ok && written < bytes) {
    const size_t chunk = std::min<size_t>(32 * 1024, bytes - written);
    ok = file.write(captureBuffer_ + written, chunk) == chunk;
    written += chunk;
  }
  if (!file.close()) ok = false;
  if (!ok) SdMan.remove(audioPath_.c_str());
  return ok;
}

void VoiceNoteActivity::onExit() {
  stopCapture(false);
  Activity::onExit();
}

bool VoiceNoteActivity::startCapture() {
  if (recording_) return true;

  if (!captureBuffer_) {
    captureBuffer_ = static_cast<uint8_t*>(ps_malloc(kMaxRecordingBytes));
    if (!captureBuffer_) return false;
  }
  const auto releaseCaptureBuffer = [this]() {
    if (captureBuffer_) {
      free(captureBuffer_);
      captureBuffer_ = nullptr;
    }
  };

  if (!microphone_.begin(kSampleRate)) {
    releaseCaptureBuffer();
    return false;
  }
  micStarted_ = true;
  audioBytes_ = 0;
  audioLevel_ = 0;
  displayedAudioLevel_ = 0;
  captureError_ = false;
  captureLimitReached_ = false;
  captureTaskDone_ = false;
  recording_ = true;
  if (xTaskCreatePinnedToCore(captureTaskEntry, "voice_capture", kCaptureTaskStackWords, this, 2, &captureTask_, 1) !=
      pdPASS) {
    recording_ = false;
    captureTaskDone_ = true;
    microphone_.end();
    micStarted_ = false;
    releaseCaptureBuffer();
    return false;
  }
  return true;
}

void VoiceNoteActivity::captureTaskEntry(void* context) {
  auto* activity = static_cast<VoiceNoteActivity*>(context);
  int16_t samples[kReadSamples];
  uint32_t blockCount = 0;
  uint32_t lastSample = millis();
  int32_t previousInput = 0;
  int32_t previousOutput = 0;

  while (activity->recording_ && activity->audioBytes_ < kMaxRecordingBytes) {
    const int samplesRead = activity->microphone_.read(samples, kReadSamples, 100);
    if (samplesRead <= 0) {
      if (samplesRead < 0 || millis() - lastSample > 1500) {
        activity->captureError_ = true;
        break;
      }
      vTaskDelay(1);
      continue;
    }
    lastSample = millis();
    const size_t bytesRead = static_cast<size_t>(samplesRead) * sizeof(int16_t);

    correctDcOffset(samples, bytesRead / sizeof(int16_t), previousInput, previousOutput);

    int32_t peak = 0;
    uint32_t absoluteSum = 0;
    for (size_t index = 0; index < bytesRead / sizeof(int16_t); ++index) {
      const int32_t value = samples[index];
      const uint32_t absolute = static_cast<uint32_t>(value < 0 ? -value : value);
      peak = std::max(peak, static_cast<int32_t>(absolute));
      absoluteSum += absolute;
    }
    activity->audioLevel_ = absoluteSum / (bytesRead / sizeof(int16_t));
    ++blockCount;
    if ((blockCount & 31u) == 0) {
      INX_SERIAL.printf("[%lu] [VOICE-PCM] bytes=%lu peak=%ld first=%d\n", millis(),
                        static_cast<unsigned long>(activity->audioBytes_), static_cast<long>(peak), samples[0]);
    }

    const uint32_t recordedBytes = activity->audioBytes_;
    const uint32_t allowed = kMaxRecordingBytes - std::min(kMaxRecordingBytes, recordedBytes);
    const size_t toWrite = std::min<size_t>(bytesRead, allowed);
    if (toWrite == 0 || !activity->captureBuffer_) {
      activity->captureError_ = true;
      activity->recording_ = false;
      break;
    }
    memcpy(activity->captureBuffer_ + recordedBytes, samples, toWrite);
    activity->audioBytes_ += static_cast<uint32_t>(toWrite);
    if (activity->audioBytes_ >= kMaxRecordingBytes) {
      activity->captureLimitReached_ = true;
      activity->recording_ = false;
    }
  }

  activity->captureTaskDone_ = true;
  vTaskDelete(nullptr);
}

void VoiceNoteActivity::stopCapture(const bool keepFile) {
  recording_ = false;
  while (captureTask_ != nullptr && !captureTaskDone_) {
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  captureTask_ = nullptr;
  if (micStarted_) {
    microphone_.end();
    micStarted_ = false;
  }
  if (keepFile && !captureError_ && !saveRecording()) captureError_ = true;
  if (captureBuffer_) {
    free(captureBuffer_);
    captureBuffer_ = nullptr;
  }
}

void VoiceNoteActivity::finish(const bool success) {
  if (complete_) return;
  stopCapture(success);
  succeeded_ = success && !captureError_ && !audioPath_.empty();
  complete_ = true;
  if (succeeded_) {
    auto done = std::move(onComplete_);
    const std::string path = audioPath_;
    if (done) done(path, true);
  } else if (onCancel_) {
    auto cancel = std::move(onCancel_);
    cancel();
  }
}

void VoiceNoteActivity::loop() {
  if (complete_) return;

  if (captureError_) {
    finish(false);
    return;
  }
  if (captureLimitReached_) {
    finish(true);
    return;
  }

  bool tapped = false;
  float nx = 0.0f;
  float ny = 0.0f;
  if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * renderer.getScreenWidth());
    const int y = static_cast<int>(ny * renderer.getScreenHeight());
    // The label under the button: "Tap to save" while recording, else "Type a note" (if offered).
    if ((recording_ || onType_) && std::abs(x - recordButtonCenterX(renderer)) < 130 &&
        std::abs(y - recordButtonCenterY(renderer) - 154) < 36) {
      if (recording_) {
        finish(audioBytes_ > 0);
        return;
      }
      auto type = std::move(onType_);
      stopCapture(false);
      type();  // replaces this activity: touch no members after it
      return;
    }
    if (isRecordButtonTap(renderer, x, y)) {
      tapped = true;
    } else {
      finish(false);
      return;
    }
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) tapped = true;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish(false);
    return;
  }
  if (tapped) {
    if (!recording_) {
      unavailable_ = !startCapture();
      render();
    } else {
      finish(audioBytes_ > 0);
      return;
    }
  }
#if !INX_AUDIO_OUTPUT_BH1098
  if (recording_ && millis() - lastRenderMs_ > 250) render();
#endif
}

void VoiceNoteActivity::render() {
  lastRenderMs_ = millis();
  renderer.syncWriteBufferFromActive();
  const int centerX = recordButtonCenterX(renderer);
  const int centerY = recordButtonCenterY(renderer);

  const int font = systemFontId();
  const auto label = [&](int y, const char* text) {
    renderer.text.renderUntranslated(font, centerX - renderer.text.getUntranslatedWidth(font, text) / 2, y, text);
  };
  renderer.rectangle.fill(centerX - 230, centerY - 185, 460, 380, false);
  if (unavailable_) {
#if INX_AUDIO_OUTPUT_BH1098
    const char* why = microphone_.lastError();
    label(centerY - 155, why ? why : "Recorder unavailable");
#else
    label(centerY - 155, "Recorder unavailable");
#endif
  }
  if (!recording_ && onType_) label(centerY + 135, "Type a note");
  if (recording_) label(centerY + 135, "Tap to save");
  renderer.circle.render(centerX, centerY, kRecordButtonRadius, true);
  if (!recording_) {
    renderer.bitmap.iconScaled(MicOn, centerX - kMicIconWidth / 2, centerY - kMicIconHeight / 2, 108, 112,
                               kMicIconWidth, kMicIconHeight, BitmapRender::Orientation::None, true);
  } else {
    constexpr uint32_t kFullScaleVisualLevel = 2048;
    const uint32_t measuredLevel = audioLevel_;
    if (measuredLevel > displayedAudioLevel_) {
      displayedAudioLevel_ += std::max<uint32_t>(1, (measuredLevel - displayedAudioLevel_) / 2);
    } else if (displayedAudioLevel_ > measuredLevel) {
      displayedAudioLevel_ -= std::max<uint32_t>(1, (displayedAudioLevel_ - measuredLevel) / 6);
    }
    const uint32_t level = std::min(displayedAudioLevel_, kFullScaleVisualLevel);
    const int signal = static_cast<int>((level * 100u) / kFullScaleVisualLevel);
    static constexpr uint8_t kWaveShape[kWaveBarCount] = {26, 52, 78, 100, 70, 46, 24};
    const uint32_t phase = (millis() / 250u) % kWaveBarCount;
    const int totalWidth = kWaveBarCount * kWaveBarWidth + (kWaveBarCount - 1) * kWaveBarGap;
    const int firstX = centerX - totalWidth / 2;
    const int maximumHeight = 20 + signal * 55 / 100;
    for (int index = 0; index < kWaveBarCount; ++index) {
      const int shape = kWaveShape[(index + phase) % kWaveBarCount];
      const int height = 8 + maximumHeight * shape / 100;
      renderer.rectangle.fill(firstX + index * (kWaveBarWidth + kWaveBarGap), centerY - height / 2,
                              kWaveBarWidth, height, false);
    }
  }
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
