/**
 * @file AudioLinkMetalio.cpp
 * @brief AudioLink on the Metalio E-Ink4-Plus: there is no module to link to.
 *
 * AudioOutput sends everything to the local decoder (UsbAudioSink over I2sAudioOutMetalio.cpp),
 * which is always the output here, so this link is never ready and never used. It exists so the
 * player compiles unchanged; its Bluetooth device list is the audio chip's (MetalioHeadphones.h).
 */

#include "system/AudioLink.h"

#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include "system/metalio/MetalioHeadphones.h"

namespace AudioLink {

void begin() {}
void setSuspended(bool) {}
bool ready() { return false; }
audiolink::HelloPayload hello() { return {}; }
uint32_t sessionCounter() { return 0; }
ModuleStatus status() { return {}; }
std::vector<BtDevice> btDevices() { return MetalioHeadphones::devices(); }
void clearBtDevices() { MetalioHeadphones::clearDevices(); }
bool send(audiolink::Type, const void*, size_t, uint32_t) { return false; }
bool sendAudio(uint8_t, const uint8_t*, size_t, uint32_t) { return false; }
Counters counters() { return {}; }

}  // namespace AudioLink

#endif  // INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
