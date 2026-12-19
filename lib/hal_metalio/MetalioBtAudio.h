#pragma once

/**
 * @file MetalioBtAudio.h
 * @brief The Metalio E-Ink4-Plus's audio chip (BH1098, "ble_chip" in the vendor docs).
 *
 * The chip owns the speaker amplifier path and Bluetooth audio. The S31 talks to it over:
 *  - UART1, 115200 8N1 (ESP TX GPIO39, RX GPIO38): AT commands that select its mode
 *    (1 = onboard speaker + mic, 2 = Bluetooth transmit to headphones/speakers, 3 = receive).
 *  - I2S0 with the S31 as SLAVE (BCLK 42, WS 43, DOUT 44, DIN 45): the chip supplies the clock.
 *    Stereo 32-bit slots, Philips framing; the vendor runs it at 16 kHz.
 *  - The amplifier enable on TCA9555 P0.4. P0.6 (amplifier input select) stays an input, so the
 *    board's pulldown keeps it on the chip rather than the 4G voice path.
 * The chip is powered from the radio rail (P1.4), which the board bring-up keeps on.
 *
 * See vendor docs/ble_chip-audio-protocol.en.md (CloudZao/Metalio-E-INK4-Plus).
 */

#include <cstddef>
#include <cstdint>
#include <string>

namespace metalio_audio {

/** Opens the chip's UART. Idempotent. */
bool begin();

/**
 * Sends `command` (CRLF added) and waits up to timeoutMs for a reply line containing `expect`
 * (or any line when null); the line goes to `reply`. Every line received is logged.
 */
bool command(const char* command, const char* expect, int timeoutMs, std::string* reply = nullptr);

/** Mode 1, the onboard speaker: AT+RX=2, 700 ms, AT+MODE=1, then waits for "SET MODE 1". */
bool setSpeakerMode();
/**
 * Switches the chip's power rail (TCA9555 P1.4, shared with the 4G modem and the speaker
 * amplifier) off and on, and waits for it to boot. A chip that has stopped answering, or that
 * clocks garbled audio, comes back this way; restarting the S31 alone leaves it powered as it was.
 * Ends in the chip's boot state: setSpeakerMode() next.
 */
void powerCycleChip();

/** Sends `command` (CRLF added) without waiting for anything. */
void send(const char* command);

/** A complete line from the chip if one has arrived (logged); never waits. */
bool readLine(std::string& line);

/**
 * Starts I2S0 as the chip's slave for `sampleRate` (stereo, 32-bit slots). The channel is made once
 * and kept: later starts at the same rate only enable it, so its internal DMA buffers (~8 KB) are
 * not needed again once Wi-Fi has taken that memory.
 */
bool startI2s(uint32_t sampleRate);
/** Stops the output; the channel and its buffers stay for the next start. */
void stopI2s();

/**
 * Mode 1 microphone. enableInput() creates the RX channel (~4 KB of internal DMA RAM) beside the TX
 * channel and disableInput() deletes it, so the buffers exist only while recording. Needs the output
 * set up by startI2s(). The audio output layer arbitrates access with playback.
 */
bool enableInput();
int readInput(int16_t* samples, size_t count, uint32_t timeoutMs);
void disableInput();
/** Why the last enableInput() failed, for the user; nullptr if it did not. */
const char* inputError();

/**
 * Writes interleaved stereo frames (left/right int32, audio in the top 16 bits). Blocks while the
 * DMA queue is full, so it runs at the chip's clock. Returns the frames written.
 */
size_t write(const int32_t* frames, size_t count, uint32_t timeoutMs);

/** The speaker amplifier (TCA9555 P0.4). */
void setAmplifier(bool on);

/** Bring-up check (METALIO_AUDIO_SELFTEST builds): logs the chip identity and plays test tones. */
void startSelfTest();

}  // namespace metalio_audio
