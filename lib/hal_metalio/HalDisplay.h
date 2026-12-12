#pragma once

/**
 * @file HalDisplay.h
 * @brief Metalio E-Ink4-Plus (ESP32-S31) variant of HalDisplay.
 *
 * Same public interface as lib/hal_sticky/HalDisplay.h so src/ compiles unchanged.
 * A passthrough to freeink-sdk's FreeInkDisplay (aliased to EInkDisplay), like the T5 S3:
 *
 *  - The E0470A14-AF is a raw 1216x684 16-gray parallel panel with no on-glass
 *    controller. freeink-sdk's EpdiyDriver expands the 1-bpp framebuffer into EPDiy's
 *    4-bpp frame and clocks it out of the S31's LCD peripheral; a TPS65185 PMIC behind
 *    the TCA9555 expander supplies the rails.
 *  - Grayscale is an overlay on the last B/W push (see ImageToneMap.cpp).
 *  - The S31 must run at 320 MHz while drawing, or EPDiy's line producers fall behind.
 *
 * Geometry comes from BoardConfig::METALIO_EINK4_PLUS (landscape native). The static
 * DISPLAY_* constants are the SDK's legacy 800x480 values - use the runtime getters.
 */

#include <Arduino.h>
#include <EInkDisplay.h>

class HalDisplay {
 public:
  HalDisplay();
  ~HalDisplay();

  enum RefreshMode { FULL_REFRESH, HALF_REFRESH, FAST_REFRESH, STRONG_FAST_REFRESH, MANUAL_REFRESH };

  void begin();

  static constexpr uint16_t DISPLAY_WIDTH = EInkDisplay::DISPLAY_WIDTH;
  static constexpr uint16_t DISPLAY_HEIGHT = EInkDisplay::DISPLAY_HEIGHT;
  static constexpr uint16_t DISPLAY_WIDTH_BYTES = DISPLAY_WIDTH / 8;
  static constexpr uint32_t BUFFER_SIZE = DISPLAY_WIDTH_BYTES * DISPLAY_HEIGHT;

  void clearScreen(uint8_t color = 0xFF) const;
  void drawImage(const uint8_t* imageData, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                 bool fromProgmem = false) const;

  void displayBuffer(RefreshMode mode = RefreshMode::FAST_REFRESH);

  void displayWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h, RefreshMode mode = RefreshMode::FAST_REFRESH);
  void displayBufferAsync(RefreshMode mode = RefreshMode::FAST_REFRESH);
  bool refreshBusy();
  void refreshDisplay(RefreshMode mode = RefreshMode::FAST_REFRESH, bool turnOffScreen = false);
  void syncWriteBufferFromActive() const;

  void deepSleep();

  uint8_t* getFrameBuffer() const;

  void copyGrayscaleBuffers(const uint8_t* lsbBuffer, const uint8_t* msbBuffer);
  void copyGrayscaleLsbBuffers(const uint8_t* lsbBuffer);
  void copyGrayscaleMsbBuffers(const uint8_t* msbBuffer);
  void cleanupGrayscaleBuffers(const uint8_t* bwBuffer);

  void displayGrayBuffer(bool quality = false, bool trackForRevert = true);
  void displayGrayBufferWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h, bool quality = false,
                               bool fastQuality = false);
  bool supportsWindowedQuality() const;
  void displayGrayBufferFastQuality();
  void displayGrayscaleBase(RefreshMode fallback = HALF_REFRESH, bool turnOffScreen = false);
  void prepareQualityGrayscale();
  void prepareQualityGrayscaleWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h);

  uint16_t getDisplayWidth() const;
  uint16_t getDisplayHeight() const;
  uint16_t getDisplayWidthBytes() const;
  uint32_t getBufferSize() const;

 private:
  EInkDisplay display;
};
