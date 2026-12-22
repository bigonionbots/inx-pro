/**
 * @file HalGPIO.cpp
 * @brief Metalio E-Ink4-Plus (ESP32-S31) variant of HalGPIO — delegates to freeink-sdk.
 */

#include <BatteryMonitor.h>
#include <BoardConfig.h>
#include <HalGPIO.h>
#include <MetalioEInk4PlusBoard.h>
#include <PowerManager.h>
#include <Rtc.h>
#include <Wire.h>

#include <algorithm>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include <cmath>

#include "MetalioBtAudio.h"

namespace {
/**
 * The PCF8563, set up once. Rtc::begin() checks the chip is there and writes its CLKOUT
 * register; running that on every clock read (the status bar and the clock and calendar
 * widgets read it constantly) doubled the bus traffic, and its presence read is the one
 * that fails now and then on this shared bus (Rtc retries it). Retried on the next read
 * until it succeeds.
 */
freeink::Rtc* readyRtc() {
  static freeink::Rtc rtc;
  static bool begun = false;
  if (!begun) begun = rtc.begin();
  return begun ? &rtc : nullptr;
}

uint8_t weekdayFromCalendarDate(const uint16_t year, const uint8_t month, const uint8_t day) {
  if (year < 1900 || month < 1 || month > 12 || day < 1 || day > 31) {
    return 0;
  }
  static constexpr uint8_t monthOffsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  uint16_t adjustedYear = year;
  if (month < 3) --adjustedYear;
  const uint8_t sundayZero = static_cast<uint8_t>(
      (adjustedYear + adjustedYear / 4 - adjustedYear / 100 + adjustedYear / 400 + monthOffsets[month - 1] + day) % 7);
  return static_cast<uint8_t>(sundayZero == 0 ? 7 : sundayZero);
}

}  // namespace

namespace {
/**
 * Holding the AI button (BOOT, GPIO61) for RESET_HOLD_MS restarts the device, even when the main
 * loop is stuck: this task reads the pin directly (no I2C, no input code) and needs nothing else to
 * run. Nothing else holds that button anywhere near this long.
 */
constexpr uint32_t RESET_HOLD_MS = 10000;
void resetWatchTask(void*) {
  constexpr uint32_t POLL_MS = 100;
  uint32_t heldMs = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    heldMs = gpio_get_level(GPIO_NUM_61) == 0 ? heldMs + POLL_MS : 0;
    if (heldMs >= RESET_HOLD_MS) {
      INX_SERIAL.printf("[METALIO] AI button held %lu s: restarting\n",
                        static_cast<unsigned long>(RESET_HOLD_MS / 1000));
      esp_restart();
    }
  }
}
}  // namespace

void HalGPIO::begin() {
  // Room for a burst (the USB session trace at boot): with no waiting below, what does not fit is dropped.
  INX_SERIAL.setTxBufferSize(2048);
  INX_SERIAL.begin(115200);
  // Never wait for the host: with USB plugged into a computer that is not reading the port, each
  // log line waited up to 2 s (HWCDC retries 20 x 100 ms), so touch and the UI stalled until the
  // cable came out. Lines that do not fit in the buffer are dropped instead.
  INX_SERIAL.setTxTimeoutMs(0);
  INX_SERIAL.printf("[METALIO][BOOT] reset_reason=%d\n", static_cast<int>(esp_reset_reason()));

  // Arduino boots the S31 at 240 MHz, where EPDiy's two line producers cannot keep the
  // panel's LCD stream fed; 320 MHz is the chip's ceiling.
  setCpuFrequencyMhz(320);
  INX_SERIAL.printf("[METALIO] CPU %lu MHz\n", static_cast<unsigned long>(getCpuFrequencyMhz()));

  // Powers the screen and radio rails, wakes the TCA9555 and resets the FT6336U
  // (freeink::metalioplus::ensureBooted()).
  BoardConfig::holdPowerRails();

  inputMgr.begin();
  xTaskCreatePinnedToCore(resetWatchTask, "reset_watch", 2048, nullptr, configMAX_PRIORITIES - 2, nullptr, 0);
#if METALIO_AUDIO_SELFTEST
  metalio_audio::startSelfTest();
#endif
  // The shared I2C bus (expander, touch, TPS65185, gauge, charger, RTC, IMU) at 100 kHz, as the
  // vendor firmware runs it. At the SDK's 400 kHz, transfers failed with a NACK
  // (ESP_ERR_INVALID_RESPONSE) about every 7 s around screen refreshes; at 100 kHz none did.
  // The libraries that call Wire.begin() later find the bus started and keep this clock.
  Wire.setClock(100000);
  INX_SERIAL.printf("[METALIO] I2C clock %lu Hz\n", static_cast<unsigned long>(Wire.getClock()));
  INX_SERIAL.printf("[METALIO] touch controller ready=%d ranges=x:%u..%u y:%u..%u\n", inputMgr.hasTouch() ? 1 : 0,
                    BoardConfig::ACTIVE.touch.rawMinX, BoardConfig::ACTIVE.touch.rawMaxX,
                    BoardConfig::ACTIVE.touch.rawMinY, BoardConfig::ACTIVE.touch.rawMaxY);
}

void HalGPIO::serviceTouchGestures() {
  touchPressedEvents = 0;
  touchReleasedEvents = 0;
  touchSwipeDirection = TouchSwipe::None;
  touchSwipeStartNx = 0.0f;
  touchSwipeStartNy = 0.0f;
  if (suppressTouchUntilRelease) {
    if (!inputMgr.isTouchPressed()) suppressTouchUntilRelease = false;
    return;
  }
  if (!inputMgr.hasTouch()) {
    return;
  }

  if (inputMgr.wasHomeKeyPressed()) {
    touchPressedEvents |= (1 << BTN_BACK);
  }
  if (inputMgr.wasHomeKeyTapped()) {
    touchReleasedEvents |= (1 << BTN_BACK);
  }

  float sx = 0.0f, sy = 0.0f, ex = 0.0f, ey = 0.0f;
  if (touchGesture.wasSwipe(sx, sy, ex, ey)) {
    INX_SERIAL.printf("[METALIO][TOUCH] swipe start=(%.3f,%.3f) end=(%.3f,%.3f)\n", sx, sy, ex, ey);
    touchSwipeStartNx = sx;
    touchSwipeStartNy = sy;
    const float dx = ex - sx;
    const float dy = ey - sy;
    if (std::fabs(dy) > std::fabs(dx)) {
      touchSwipeDirection = dy < 0.0f ? TouchSwipe::Up : TouchSwipe::Down;
      INX_SERIAL.printf("[METALIO][TOUCH] SWIPE %s\n", dy < 0.0f ? "up" : "down");

      return;
    }

    touchSwipeDirection = dx < 0.0f ? TouchSwipe::Left : TouchSwipe::Right;
    INX_SERIAL.printf("[METALIO][TOUCH] SWIPE %s\n", dx < 0.0f ? "left" : "right");
  }
}

bool HalGPIO::isAiButtonPressed() const { return gpio_get_level(GPIO_NUM_61) == 0; }

void HalGPIO::update() {
  inputMgr.update();
  for (uint8_t b = 0; b < 8; ++b) {  // a suppressed button is shown again once its release has passed
    if (hidden(b) && !inputMgr.isPressed(b) && !inputMgr.wasReleased(b)) {
      suppressed_ = static_cast<uint8_t>(suppressed_ & ~(1u << b));
    }
  }
  if (inputMgr.wasPressed(BTN_UP) || inputMgr.wasPressed(BTN_DOWN)) {
    // The SDK just sampled the expander for this update; readPressedKeys() returns that cached
    // sample (20 ms), so this costs no bus traffic. A bezel key press shows no volume key.
    namespace plus = freeink::metalioplus;
    const uint16_t keys = plus::readPressedKeys();
    pressedVolumeKey_ = (keys & (1u << plus::PIN_VOLUME_UP))     ? VolumeKey::Up
                        : (keys & (1u << plus::PIN_VOLUME_DOWN)) ? VolumeKey::Down
                                                                 : VolumeKey::None;
    bezelSwap_ = pressedVolumeKey_ == VolumeKey::None;
  } else if (!inputMgr.isPressed(BTN_UP) && !inputMgr.isPressed(BTN_DOWN) && !inputMgr.wasReleased(BTN_UP) &&
             !inputMgr.wasReleased(BTN_DOWN)) {
    bezelSwap_ = false;  // kept through the release edge, so a press and its release name the same key
  }
  const auto& touch = BoardConfig::ACTIVE.touch;
  touchGesture.update(inputMgr, touch.rawMaxX - touch.rawMinX, touch.rawMaxY - touch.rawMinY);
  float pressedNx = 0.0f;
  float pressedNy = 0.0f;
  if (inputMgr.wasTouchPressedAt(pressedNx, pressedNy)) {
    INX_SERIAL.printf("[METALIO][TOUCH] DOWN native=(%.3f,%.3f)\n", pressedNx, pressedNy);
  }
  if (inputMgr.wasTouchPressed()) {
    const InputManager::TouchPoint point = inputMgr.getTouchPoint();
    INX_SERIAL.printf("[METALIO][TOUCH] point=(%u,%u) valid=%d\n", point.x, point.y, point.valid ? 1 : 0);
  }
  if (inputMgr.wasTouchReleased()) {
    float tapNx = 0.0f;
    float tapNy = 0.0f;
    const bool isTap = touchGesture.wasTap(tapNx, tapNy);
    INX_SERIAL.printf("[METALIO][TOUCH] UP tap=%d native=(%.3f,%.3f) held=%lu\n", isTap ? 1 : 0, tapNx, tapNy,
                      inputMgr.lastTouchHeldMs());
  }
  serviceTouchGestures();
}

bool HalGPIO::hasTouch() const { return inputMgr.hasTouch(); }

bool HalGPIO::isTouchPressed() const { return inputMgr.isTouchPressed(); }

bool HalGPIO::wasTouchPressedAt(float& nx, float& ny) const { return inputMgr.wasTouchPressedAt(nx, ny); }

bool HalGPIO::isTouchHeldAt(float& nx, float& ny) const { return inputMgr.isTouchHeldAt(nx, ny); }

int HalGPIO::touchContacts(float* nx, float* ny, const int max) const {
  if (!inputMgr.isTouchPressed()) return 0;
  const auto& t = BoardConfig::ACTIVE.touch;
  const float w = t.rawMaxX > t.rawMinX ? static_cast<float>(t.rawMaxX - t.rawMinX) : 1.0f;
  const float h = t.rawMaxY > t.rawMinY ? static_cast<float>(t.rawMaxY - t.rawMinY) : 1.0f;
  const InputManager::TouchSnapshot snapshot = inputMgr.getTouchSnapshot();
  int count = 0;
  for (int i = 0; i < snapshot.count && i < InputManager::MAX_TOUCH_CONTACTS && count < max; ++i) {
    const InputManager::TouchPoint& p = snapshot.points[i].point;
    if (!p.valid) continue;
    nx[count] = std::min(1.0f, std::max(0.0f, p.x / w));
    ny[count] = std::min(1.0f, std::max(0.0f, p.y / h));
    ++count;
  }
  return count;
}

bool HalGPIO::wasTouchActivity() const { return inputMgr.wasTouchActivity(); }

bool HalGPIO::wasTouchTap(float& nx, float& ny) const {
  if (suppressTouchUntilRelease) return false;
  const bool tapped = touchGesture.wasTap(nx, ny);
  if (tapped) {
    INX_SERIAL.printf("[METALIO] wasTouchTap() -> nx=%.3f ny=%.3f\n", nx, ny);
  }
  return tapped;
}

bool HalGPIO::touchSwipeStart(float& nx, float& ny) const {
  if (touchSwipeDirection == TouchSwipe::None) return false;
  nx = touchSwipeStartNx;
  ny = touchSwipeStartNy;
  return true;
}

unsigned long HalGPIO::lastTouchHeldMs() const { return inputMgr.lastTouchHeldMs(); }

void HalGPIO::injectOneShotPress(uint8_t) {}

uint8_t HalGPIO::mapButton(const uint8_t buttonIndex) const {
  if (!bezelSwap_) return buttonIndex;
  if (buttonIndex == BTN_UP) return BTN_DOWN;
  if (buttonIndex == BTN_DOWN) return BTN_UP;
  return buttonIndex;
}

bool HalGPIO::isPressed(uint8_t buttonIndex) const {
  const uint8_t b = mapButton(buttonIndex);
  return !hidden(b) && inputMgr.isPressed(b);
}

bool HalGPIO::wasPressed(uint8_t buttonIndex) const {
  const uint8_t b = mapButton(buttonIndex);
  return (!hidden(b) && inputMgr.wasPressed(b)) || ((touchPressedEvents >> buttonIndex) & 1);
}

bool HalGPIO::wasAnyPressed() const {
  if (touchPressedEvents != 0) return true;
  if (!suppressed_) return inputMgr.wasAnyPressed();
  for (uint8_t b = 0; b <= BTN_POWER; ++b) {
    if (!hidden(b) && inputMgr.wasPressed(b)) return true;
  }
  return false;
}

bool HalGPIO::wasReleased(uint8_t buttonIndex) const {
  const uint8_t b = mapButton(buttonIndex);
  return (!hidden(b) && inputMgr.wasReleased(b)) || ((touchReleasedEvents >> buttonIndex) & 1);
}

bool HalGPIO::wasAnyReleased() const {
  if (touchReleasedEvents != 0) return true;
  if (!suppressed_) return inputMgr.wasAnyReleased();
  for (uint8_t b = 0; b <= BTN_POWER; ++b) {
    if (!hidden(b) && inputMgr.wasReleased(b)) return true;
  }
  return false;
}

unsigned long HalGPIO::getHeldTime() const { return inputMgr.getHeldTime(); }

void HalGPIO::ignoreCurrentTouchUntilRelease() {
  if (!inputMgr.isTouchPressed()) return;
  inputMgr.suppressTouchContact();
  touchGesture = {};
  suppressTouchUntilRelease = true;
  touchSwipeDirection = TouchSwipe::None;
  touchPressedEvents = 0;
  touchReleasedEvents = 0;
}

void HalGPIO::discardTouchSwipe() {
  touchSwipeDirection = TouchSwipe::None;
  touchPressedEvents = 0;
  touchReleasedEvents = 0;
}

HalGPIO::MotionGesture HalGPIO::readMotionGesture(const uint8_t orientation, const uint8_t mode,
                                                  const uint8_t sensitivity) {
  (void)orientation;
  (void)mode;
  (void)sensitivity;
  return MotionGesture::None;
}

void HalGPIO::startDeepSleep() {
  // The display has drawn the sleep screen and gone to sleep by now. The power switch cuts power
  // (with USB connected too); every wake is then a power-on reset from the power key.
  freeink::metalioplus::powerOff();
  // Only if the switch did not respond: a deep sleep woken by the expander's INT line.
  if (freeink::metalioplus::prepareKeyWake()) {
    freeink::PowerManager::armWakeOnPins(1ULL << freeink::metalioplus::EXPANDER_INT_GPIO, true);
    freeink::PowerManager::deepSleep();
  }
  freeink::metalioplus::waitForPowerKeyThenRestart();
}

int HalGPIO::getBatteryPercentage() const {
  const unsigned long now = millis();
  if (batteryLastPollMs != 0 && (now - batteryLastPollMs) < BATTERY_POLL_MS) {
    return batteryCachedPercent;
  }

  static const BatteryMonitor battery;
  uint16_t percent = 0;
  if (battery.readPercentageChecked(percent)) {
    batteryCachedPercent = percent;
  }
  batteryLastPollMs = now;
  return batteryCachedPercent;
}

bool HalGPIO::isCharging() const {
  // Plugged in counts as charging, so a full battery on the charger still shows it. The
  // charger's own USB-input bit (CX25601N) sees wall chargers too, unlike HWCDC::isPlugged(),
  // which only notices a computer's USB console.
  if (isUsbConnected()) return true;

  static const BatteryMonitor battery;
  return battery.isCharging();
}

bool HalGPIO::isUsbConnected() const {
  if (BoardConfig::ACTIVE.usbDetect >= 0) {
    return digitalRead(BoardConfig::ACTIVE.usbDetect) == HIGH;
  }
  static const BatteryMonitor battery;
  bool known = false;
  const bool present = battery.isExternalPowerPresent(&known);
  return known ? present : battery.isCharging();
}

bool HalGPIO::readDateTime(DateTime& outDateTime) const {
  freeink::Rtc* rtc = readyRtc();
  if (!rtc) {
    return false;
  }
  freeink::Rtc::DateTime dt;
  if (!rtc->now(dt)) {
    return false;
  }
  outDateTime.year = dt.year;
  outDateTime.month = dt.month;
  outDateTime.day = dt.day;
  outDateTime.hour = dt.hour;
  outDateTime.minute = dt.minute;
  outDateTime.second = dt.second;
  const uint8_t calendarWeekday = weekdayFromCalendarDate(dt.year, dt.month, dt.day);
  outDateTime.weekday = calendarWeekday != 0 ? calendarWeekday : static_cast<uint8_t>(dt.weekday == 0 ? 7 : dt.weekday);
  return true;
}

bool HalGPIO::writeDateTime(const DateTime& dateTime) const {
  freeink::Rtc* rtc = readyRtc();
  if (!rtc) {
    return false;
  }
  freeink::Rtc::DateTime dt;
  dt.year = dateTime.year;
  dt.month = dateTime.month;
  dt.day = dateTime.day;
  dt.hour = dateTime.hour;
  dt.minute = dateTime.minute;
  dt.second = dateTime.second;
  dt.weekday = static_cast<uint8_t>(dateTime.weekday == 7 ? 0 : dateTime.weekday);
  return rtc->set(dt);
}

bool HalGPIO::syncRtcFromSystemTime() const {
  const time_t now = time(nullptr);
  if (now < 1704067200) {
    return false;
  }
  struct tm localTime{};
  if (localtime_r(&now, &localTime) == nullptr) {
    return false;
  }
  DateTime dt;
  dt.year = static_cast<uint16_t>(localTime.tm_year + 1900);
  dt.month = static_cast<uint8_t>(localTime.tm_mon + 1);
  dt.day = static_cast<uint8_t>(localTime.tm_mday);
  dt.hour = static_cast<uint8_t>(localTime.tm_hour);
  dt.minute = static_cast<uint8_t>(localTime.tm_min);
  dt.second = static_cast<uint8_t>(localTime.tm_sec);
  dt.weekday = static_cast<uint8_t>(localTime.tm_wday == 0 ? 7 : localTime.tm_wday);
  return writeDateTime(dt);
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const auto resetReason = esp_reset_reason();
  const bool usbConnected = isUsbConnected();

  if (resetReason == ESP_RST_DEEPSLEEP &&
      (wakeupCause == ESP_SLEEP_WAKEUP_GPIO || wakeupCause == ESP_SLEEP_WAKEUP_EXT1)) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON) {
    return WakeupReason::Other;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_UNKNOWN && usbConnected) {
    return WakeupReason::AfterFlash;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && usbConnected) {
    return WakeupReason::AfterUSBPower;
  }
  return WakeupReason::Other;
}

bool HalGPIO::getTemperatureAndHumidity(float& outTempC, float& outHumidityPct) const {
  (void)outTempC;
  (void)outHumidityPct;
  return false;
}

bool suppressBottomEdgeTap(const float ny, const unsigned long heldMs) {
  (void)ny;
  (void)heldMs;
  return false;
}
