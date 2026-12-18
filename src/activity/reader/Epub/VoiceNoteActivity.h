#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <functional>
#include <string>

#include "activity/Activity.h"
#if INX_AUDIO_OUTPUT_BH1098
#include "system/metalio/MetalioMicrophone.h"
#else
#include <Microphone.h>
#endif

/**
 * Voice-note capture screen.
 *
 * Capture runs separately from the display loop, and transcription is
 * explicitly started later from the saved highlight.
 */
class VoiceNoteActivity final : public Activity {
 public:
  VoiceNoteActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string outputDirectory,
                    std::function<void(const std::string&, bool)> onComplete, std::function<void()> onCancel,
                    std::function<void()> onType);
  ~VoiceNoteActivity() override;

  void onEnter() override;
  void onExit() override;
  void loop() override;

  bool isComplete() const { return complete_; }
  bool succeeded() const { return succeeded_; }
  const std::string& audioPath() const { return audioPath_; }

 private:
  std::string outputDirectory_;
  std::string audioPath_;
  std::function<void(const std::string&, bool)> onComplete_;
  std::function<void()> onCancel_;
#if INX_AUDIO_OUTPUT_BH1098
  UsbAudioOut::MetalioMicrophone microphone_;
#else
  freeink::Microphone microphone_;
#endif
  std::function<void()> onType_;
  bool unavailable_ = false;
  bool micStarted_ = false;
  std::atomic<bool> recording_{false};
  bool complete_ = false;
  bool succeeded_ = false;
  std::atomic<bool> captureTaskDone_ = true;
  std::atomic<bool> captureError_ = false;
  std::atomic<bool> captureLimitReached_ = false;
  std::atomic<uint32_t> audioBytes_ = 0;
  std::atomic<uint32_t> audioLevel_ = 0;
  uint32_t displayedAudioLevel_ = 0;
  uint8_t* captureBuffer_ = nullptr;
  TaskHandle_t captureTask_ = nullptr;
  unsigned long lastRenderMs_ = 0;

  static void captureTaskEntry(void* context);
  bool startCapture();
  bool saveRecording();
  void stopCapture(bool keepFile);
  void finish(bool success);
  void render();
};
