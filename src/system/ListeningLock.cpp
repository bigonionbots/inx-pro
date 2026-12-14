/**
 * @file ListeningLock.cpp
 * @brief Listening mode: the screen frozen and every control off while an audiobook plays.
 */
#include "ListeningLock.h"

#if INX_HAS_AUDIO_MODULE && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <FrontlightManager.h>
#include <HalGPIO.h>

#include "system/AudioModule.h"

extern FrontlightManager frontlight;  // main.cpp

namespace ListeningLock {
namespace {

bool locked = false;
bool unlocked = false;
bool lightWasOn = false;
unsigned long chordSinceMs = 0;  // 0: the chord is not held

}  // namespace

void lock() {
  if (locked) return;
  locked = true;
  chordSinceMs = 0;
  lightWasOn = frontlight.brightness() > 0;
  if (lightWasOn) frontlight.off();
  AudioModule::logf("Listening mode: locked");
}

bool active() { return locked; }

void service(const HalGPIO& gpio) {
  if (!locked) return;
  const bool volumeDown = gpio.isPressed(HalGPIO::BTN_DOWN) && gpio.pressedVolumeKey() == HalGPIO::VolumeKey::Down;
  if (!volumeDown || !gpio.isAiButtonPressed()) {
    chordSinceMs = 0;
    return;
  }
  const unsigned long now = millis();
  if (chordSinceMs == 0) {
    chordSinceMs = now == 0 ? 1 : now;
    return;
  }
  if (now - chordSinceMs < UNLOCK_HOLD_MS) return;
  locked = false;
  unlocked = true;
  if (lightWasOn) frontlight.on();
  AudioModule::logf("Listening mode: unlocked");
}

bool takeUnlocked() {
  const bool was = unlocked;
  unlocked = false;
  return was;
}

}  // namespace ListeningLock

#endif
