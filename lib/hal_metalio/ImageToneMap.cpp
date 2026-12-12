/**
 * @file ImageToneMap.cpp
 * @brief Metalio E-Ink4-Plus image tone mapping.
 *
 * freeink-sdk's EpdiyDriver, like the T5 S3's LgfxEpdDriver, overlays the two 1-bpp
 * planes on the frame the last B/W push left behind (overlayGray()):
 *
 *     LSB  MSB   pixel
 *      0    0    unchanged - keeps the B/W base (white, or black where the base drew ink)
 *      1    x    dark grey  (EPDiy level 3)
 *      0    1    light grey (EPDiy level 5)
 *
 * So the codes are the T5 S3's: absolute, with white and black both 0b00.
 *
 * Index order is the dither level order, which is NOT brightness order:
 * 0 white, 1 DARK grey, 2 LIGHT grey, 3 black.
 */

#include <cstdint>

namespace {
constexpr uint8_t kOverlayKeep = 0b00;
constexpr uint8_t kOverlayDark = 0b01;
constexpr uint8_t kOverlayLight = 0b10;
}  // namespace

const uint8_t* grayscaleCodeTable() {
  static constexpr uint8_t kTable[4] = {
      kOverlayKeep,
      kOverlayDark,
      kOverlayLight,
      kOverlayKeep,
  };
  return kTable;
}

uint8_t mapQualityGray2Level(const uint8_t level) { return grayscaleCodeTable()[level & 3u]; }

const uint8_t* mediumTextCodeTable() { return grayscaleCodeTable(); }

int applyDeviceToneCurve(const int gray) { return gray; }
