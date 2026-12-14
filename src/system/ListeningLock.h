/**
 * @file ListeningLock.h
 * @brief Listening mode: the screen frozen and every control off while an audiobook plays.
 */
#pragma once

#if INX_HAS_AUDIO_MODULE && FREEINK_DEVICE_METALIO_EINK4_PLUS

class HalGPIO;

/**
 * For long listening with the device in a pocket or bag. The player draws one still screen and
 * locks; from then the main loop runs the audio, sync and download services and nothing else:
 * no touch, no buttons, no gestures, no screen updates, the front light off. The headphones' own
 * buttons still play and pause (they reach the player through the audio chip).
 *
 * Only holding volume down and the AI button together for UNLOCK_HOLD_MS unlocks, which a pocket
 * does not do by chance. Presses while locked do not count as activity, so a paused book still lets
 * the device sleep on its usual timeout. The restart chords (volume down + power, AI for 10 s) stay.
 */
namespace ListeningLock {

constexpr unsigned long UNLOCK_HOLD_MS = 1000;

/** Locks (the caller has drawn the still screen). Turns the front light off. */
void lock();
bool active();
/** Main loop, while locked: watches for the unlock chord; unlocks (light back on) when held. */
void service(const HalGPIO& gpio);
/** True once after an unlock, for the screen to redraw itself. */
bool takeUnlocked();

}  // namespace ListeningLock

#endif
