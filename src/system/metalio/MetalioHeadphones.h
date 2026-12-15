#pragma once

/**
 * @file MetalioHeadphones.h
 * @brief Bluetooth headphones on the Metalio E-Ink4-Plus, through its audio chip (BH1098).
 *
 * The chip plays the I2S audio on the speaker (mode 1) or sends it to Bluetooth headphones
 * (mode 2), where it scans, connects and remembers them itself; the S31 drives it with AT
 * commands (vendor docs/ble_chip-audio-protocol.en.md). One task owns the chip's UART: it runs the
 * requests below and reads what the chip reports.
 *
 * Headphones first: with headphones remembered and chosen, a book starting (or resuming) holds its
 * audio while the chip connects to them, up to CONNECT_WAIT_MS, then plays on the speaker if they
 * did not come. Headphones dropping while a book plays pause it (takeLost()).
 */

#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <cstdint>
#include <string>
#include <vector>

#include "AudioLinkProtocol.h"
#include "system/AudioLink.h"

namespace MetalioHeadphones {

/** The chip task's loop, after the chip came up in speaker mode. Never returns. */
[[noreturn]] void run();

/** Output requests (AudioPlayer's SetOutput / BT messages). Bluetooth or I2s (the speaker). */
void selectOutput(audiolink::Output output);
void scan(bool start);
void connect(const uint8_t address[6]);
void forget();
/** A book's audio starts or resumes: connect the remembered headphones if they are the choice. */
void onPlay();

/** True while the audio must wait (the route is changing, or headphones are being connected). */
bool holdOutput();
/** True while the chip plays on the speaker (mode 1), so the amplifier should be on. */
bool speakerRoute();

/** The route in use (Bluetooth while connecting or connected), the headphones' state, the remembered address. */
audiolink::Output output();
audiolink::BtState state();
bool remembered(uint8_t address[6]);
/** The remembered headphones' name (their address if they gave none); empty if none. */
std::string rememberedLabel();
std::vector<AudioLink::BtDevice> devices();
void clearDevices();

/**
 * Power-cycles the audio chip and brings back the output in use (the headphones reconnect). For a
 * chip that stopped clocking the audio or garbles it. Runs on the chip task; any task may ask.
 */
void requestChipReset();
/** True while the chip does not answer, even after a reset (the player says so). */
bool chipFailed();

/** True once after headphones dropped while a book played (the player pauses it). */
bool takeLost();

/** A play or pause the headphones' own buttons sent (AVRCP, through the chip). */
enum class MediaKey : uint8_t { None, Play, Pause };
/** The latest one, once (the player acts on it). Volume keys never come here: the chip or the
 *  headphones handle those themselves. */
MediaKey takeMediaKey();

}  // namespace MetalioHeadphones

#endif  // INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
