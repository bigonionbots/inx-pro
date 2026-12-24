#pragma once

/**
 * @file GameSound.h
 * @brief Game Boy sound in Metalio game mode, through the board's audio chip (BH1098).
 *
 * The reader's audio output (I2sAudioOutMetalio.cpp, UsbAudioOut's interface) does the work: its
 * chip task brings the chip up and then runs MetalioHeadphones, which plays on the speaker or on
 * the Bluetooth headphones the reader paired (the chip's own radio: the S31's Bluetooth stays the
 * gamepad's). Each emulated frame's sound (mono, rendered at the chip's fixed 16 kHz) is queued
 * in both channels; at most kMaxQueuedMs stays queued, so the sound keeps up with the
 * picture (frames past it are dropped, as when headphones are still connecting).
 *
 * The output and volume are GameModeSettings::sound() / volume(). Choosing the speaker or the
 * headphones here also sets the reader's audio output (MetalioHeadphones keeps one choice).
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS && INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <cstdint>

namespace GameSound {

/** Starts the audio chip (in the background, ~1 s) if the settings want sound. After Bluetooth. */
void begin();
/** The settings changed (output or volume): applies them, starting the chip if needed. */
void apply();
/** From the menu's loop: once the chip is up, points it at the chosen output (cheap). */
void poll();
/**
 * Waits (up to a few seconds) while the audio chip is still coming up, so it gets its DMA buffers
 * before the emulator takes internal RAM. Returns at once when sound is off or the chip is up.
 */
void waitForChip();
/** True if the next game should emulate the sound hardware. */
bool enabled();
/** A game starts or stops: the stream to the chip (what is queued is dropped on stop). */
void startGame();
void stopGame();
/** Renders and queues the sound of one emulated frame of `frameUs`. Cheap when sound is off. */
void frame(int64_t frameUs);
/** For the menu: "Off", "Starting", "Speaker", "Headphones", "Headphones (connecting)", ... */
const char* statusText();

}  // namespace GameSound

#endif
