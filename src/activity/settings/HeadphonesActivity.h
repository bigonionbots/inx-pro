#pragma once

/**
 * @file HeadphonesActivity.h
 * @brief Settings > Bluetooth on the Metalio when page-turner BLE is compiled out: the headphones
 *        its audio chip plays to (MetalioHeadphones.h), not the S31's own radio.
 *
 * With FREEINK_CAP_BLE_HID_HOST the same rows are BluetoothActivity's Headphones view.
 */

#if !FREEINK_CAP_BLE_HID_HOST && INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
#define INX_HAS_HEADPHONES_PAGE 1

#include <cstdint>
#include <functional>
#include <utility>

#include "activity/Activity.h"

class HeadphonesActivity final : public Activity {
 public:
  HeadphonesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onBack)
      : Activity("Bluetooth", renderer, mappedInput), onBack_(std::move(onBack)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;

 private:
  void render();
  void handleTap(int row);
  uint32_t signature() const;

  bool scanning_ = false;
  uint32_t renderedSignature_ = 0;
  std::function<void()> onBack_;
};

#else
#define INX_HAS_HEADPHONES_PAGE 0
#endif
