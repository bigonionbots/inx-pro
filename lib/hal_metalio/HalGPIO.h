#pragma once

/**
 * @file HalGPIO.h
 * @brief Hardware abstraction for the Metalio E-Ink4-Plus (ESP32-S31).
 *
 * Same public interface as lib/hal_t5s3/HalGPIO.h so src/ compiles unchanged.
 * Delegates to freeink-sdk (git submodule; the board support is Free-Ink/freeink-sdk#262):
 *  - BoardConfig / MetalioEInk4PlusBoard.h: shared I2C bus, the TCA9555 expander, the
 *    screen and radio rails, touch reset and the power switch.
 *  - InputManager: FT6336U touch and its HOME/PREV/NEXT bezel keys below the glass,
 *    BOOT (GPIO61) as confirm, and the expander's volume and power keys.
 *  - BatteryMonitor: BQ27220 gauge, CX25601N charger (read only).
 *  - Rtc: PCF8563 at 0x51.
 *
 * Not wired yet: the SC7A20H accelerometer, the BH1098 Bluetooth audio chip, the 4G
 * modem and the camera.
 */

#include <Arduino.h>
#include <InputManager.h>

#include "system/TouchGestureClassifier.h"

class HalGPIO {
 public:
  struct DateTime {
    uint16_t year = 0;
    uint8_t month = 0;
    uint8_t day = 0;
    uint8_t hour = 0;
    uint8_t minute = 0;
    uint8_t second = 0;
    uint8_t weekday = 0;
  };

  HalGPIO() = default;

  void begin();
  void update();
  void injectOneShotPress(uint8_t buttonIndex);
  bool isPressed(uint8_t buttonIndex) const;
  bool wasPressed(uint8_t buttonIndex) const;
  bool wasAnyPressed() const;
  bool wasReleased(uint8_t buttonIndex) const;
  bool wasAnyReleased() const;
  unsigned long getHeldTime() const;

  /** Drops a swipe latched for this update cycle, plus any button edges synthesized from
   *  it. A swipe stays set for the whole cycle so it survives the touch release; without
   *  this, a gesture that closes an activity is still latched when the next activity's
   *  loop runs and gets handled a second time there. */
  void discardTouchSwipe();

  /** Hides a button's press, hold and release from the screens until it is let go: a chord that
   *  used it (AI + volume up, a screenshot) does not also play or confirm. */
  void suppressUntilRelease(uint8_t buttonIndex) { suppressed_ |= static_cast<uint8_t>(1u << buttonIndex); }

  /** Swallow the touch that is currently held, up to and including its release.
   *  A finger can stay down across an activity transition — a page-turn refresh here runs
   *  ~1.8 s — and the release then synthesizes a tap/swipe on whichever screen is showing
   *  by the time it lands. Call this when an activity exits with a touch still in progress
   *  so that gesture belongs to the activity that started it. */
  void ignoreCurrentTouchUntilRelease();

  bool hasTouch() const;
  bool isTouchPressed() const;
  bool wasTouchPressedAt(float& nx, float& ny) const;
  bool isTouchHeldAt(float& nx, float& ny) const;
  /**
   * Fingers down now (the Plus reports up to two), panel-native and normalized like isTouchHeldAt(),
   * even during a two-finger contact (when isTouchHeldAt() reports none). Returns how many.
   */
  int touchContacts(float* nx, float* ny, int max) const;
  bool wasTouchActivity() const;
  bool wasTouchTap(float& nx, float& ny) const;
  unsigned long lastTouchHeldMs() const;

  enum class TouchSwipe : uint8_t { None, Up, Down, Left, Right };
  TouchSwipe touchSwipe() const { return touchSwipeDirection; }
  bool touchSwipeStart(float& nx, float& ny) const;

  /** Which volume key, if either, started the latest BTN_UP/BTN_DOWN press. The SDK reports the
   *  volume rocker as BTN_UP/BTN_DOWN, the same as the PREV/NEXT keys below the glass; the
   *  reader maps the two apart (INX_HAS_VOLUME_KEYS). */
  enum class VolumeKey : uint8_t { None, Up, Down };
  VolumeKey pressedVolumeKey() const { return pressedVolumeKey_; }
  /** The AI button (BOOT, GPIO61), read from its pin now. Not one of the mapped buttons. */
  bool isAiButtonPressed() const;

  enum class MotionGesture : uint8_t { None, Previous, Next };
  MotionGesture readMotionGesture(uint8_t orientation, uint8_t mode, uint8_t sensitivity);

  void startDeepSleep();

  int getBatteryPercentage() const;
  bool isCharging() const;

  bool isUsbConnected() const;

  bool readDateTime(DateTime& outDateTime) const;
  bool writeDateTime(const DateTime& dateTime) const;
  bool syncRtcFromSystemTime() const;

  enum class WakeupReason { PowerButton, AfterFlash, AfterUSBPower, Other };

  WakeupReason getWakeupReason() const;

  bool getTemperatureAndHumidity(float& outTempC, float& outHumidityPct) const;

  static constexpr uint8_t BTN_BACK = 0;
  static constexpr uint8_t BTN_CONFIRM = 1;
  static constexpr uint8_t BTN_LEFT = 2;
  static constexpr uint8_t BTN_RIGHT = 3;
  static constexpr uint8_t BTN_UP = 4;
  static constexpr uint8_t BTN_DOWN = 5;
  static constexpr uint8_t BTN_POWER = 6;

 private:
  InputManager inputMgr;
  // A finger rolling off this panel can drift well past the shared 20 px
  // threshold. Match InputManager's tap/swipe boundary on Metalio.
  TouchGestureClassifier touchGesture{60};

  uint8_t touchPressedEvents = 0;
  uint8_t touchReleasedEvents = 0;
  TouchSwipe touchSwipeDirection = TouchSwipe::None;
  float touchSwipeStartNx = 0.0f;
  float touchSwipeStartNy = 0.0f;

  mutable int batteryCachedPercent = 0;
  mutable unsigned long batteryLastPollMs = 0;
  static constexpr unsigned long BATTERY_POLL_MS = 1500;

  bool motionSensorInitialized = false;
  bool motionGestureInProgress = false;
  unsigned long motionLastPollMs = 0;
  unsigned long motionSensorStartedMs = 0;
  unsigned long motionLastGestureMs = 0;

  void serviceTouchGestures();

  bool suppressTouchUntilRelease = false;
  VolumeKey pressedVolumeKey_ = VolumeKey::None;
  /** The press under way is a bezel key: its Up/Down are swapped, so the left grey key is Previous
   *  (Up) and the right one Next (Down). The SDK reports them the other way round (vendor layout:
   *  HOME, NEXT, PREV); the volume rocker is left as it is. */
  bool bezelSwap_ = false;
  uint8_t suppressed_ = 0;  ///< suppressUntilRelease() buttons, by bit
  bool hidden(uint8_t buttonIndex) const { return (suppressed_ >> buttonIndex) & 1; }
  uint8_t mapButton(uint8_t buttonIndex) const;
};

extern HalGPIO gpio;

/**
 * Whether a tap should be discarded because it is really the tail of a bottom-edge swipe.
 *
 * @param ny      touch-down point in logical screen coords (0 = top, 1 = bottom)
 * @param heldMs  how long the touch was held before release
 *
 * Defined per device in lib/hal_<device>/HalGPIO.cpp; return false to disable.
 */
bool suppressBottomEdgeTap(float ny, unsigned long heldMs);
