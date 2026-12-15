/**
 * @file MetalioHeadphones.cpp
 * @brief Definitions for MetalioHeadphones (see MetalioHeadphones.h).
 */

#include "MetalioHeadphones.h"

#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <Arduino.h>
#include <MetalioBtAudio.h>
#include <Preferences.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "system/AudioModule.h"
#include "system/UsbAudioOut.h"

namespace MetalioHeadphones {
namespace {

using audiolink::BtState;
using audiolink::Output;

/** How long a book waits for remembered headphones before it plays on the speaker. */
constexpr uint32_t CONNECT_WAIT_MS = 10000;
/** After headphones did not come, a book resuming tries again only after this. */
constexpr uint32_t RETRY_AFTER_MS = 60000;
/** The chip may reconnect stored headphones by itself on entering mode 2: give it this first. */
constexpr uint32_t SELF_RECONNECT_MS = 2000;
/** The chip's own rejoin: waited for while it last said so within REJOIN_QUIET_MS, up to the max. */
constexpr uint32_t REJOIN_QUIET_MS = 8000;
constexpr uint32_t REJOIN_WAIT_MAX_MS = 25000;
constexpr uint32_t RETRY_AFTER_RESET_MS = 30000;
constexpr uint32_t MODE_SETTLE_MS = 700;
constexpr uint32_t MODE_ACK_MS = 1500;
constexpr size_t MAX_DEVICES = 24;

enum class Mode : uint8_t { Speaker, Bluetooth };

std::atomic<Mode> mode{Mode::Speaker};
std::atomic<BtState> bt{BtState::Off};
std::atomic<bool> hold{false};
std::atomic<bool> lost{false};
std::atomic<uint8_t> mediaKey{0};  // a MediaKey the player has not taken yet
std::atomic<bool> modeAck{false};
std::atomic<bool> connectFailed{false};

std::mutex lock;  // devices, remembered, rememberedName, requests' addresses
std::vector<AudioLink::BtDevice> found;
uint8_t rememberedAddress[6] = {};
bool hasRemembered = false;
std::string rememberedName;
Output preferred = Output::I2s;  // the chip task only

// Requests, taken by the chip task.
std::atomic<int> outputRequest{0};  // an Output value, 0 for none
std::atomic<int> scanRequest{-1};   // 1 start, 0 stop
std::atomic<bool> connectRequest{false};
uint8_t connectAddress[6] = {};
std::atomic<bool> forgetRequest{false};
std::atomic<bool> resetRequest{false};
std::atomic<uint32_t> rejoiningSinceMs{0};
uint32_t retryAfterResetAt = 0;  // chip task: one more try for the headphones a reset did not bring back  // the chip
                                 // said it is reconnecting the headphones itself
std::atomic<bool> failed{false};
std::atomic<bool> playRequest{false};
uint32_t lastFailMs = 0;
bool failedOnce = false;

bool streaming() { return UsbAudioOut::streamRate() != 0; }

std::string hex(const uint8_t a[6]) {
  char text[13];
  snprintf(text, sizeof(text), "%02X%02X%02X%02X%02X%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
  return text;
}

bool parseHex(const char* text, uint8_t out[6]) {
  for (int i = 0; i < 6; ++i) {
    unsigned value = 0;
    for (int j = 0; j < 2; ++j) {
      const char c = text[i * 2 + j];
      if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
      value = value * 16 + (std::isdigit(static_cast<unsigned char>(c)) ? c - '0' : (std::toupper(c) - 'A' + 10));
    }
    out[i] = static_cast<uint8_t>(value);
  }
  return true;
}

void save() {
  Preferences prefs;
  if (!prefs.begin("metalio_bt", false)) return;
  std::lock_guard<std::mutex> guard(lock);
  prefs.putUChar("out", static_cast<uint8_t>(preferred));
  if (hasRemembered) {
    prefs.putBytes("addr", rememberedAddress, 6);
    prefs.putString("name", rememberedName.c_str());
  } else {
    prefs.remove("addr");
    prefs.remove("name");
  }
  prefs.end();
}

void load() {
  Preferences prefs;
  if (!prefs.begin("metalio_bt", true)) return;
  std::lock_guard<std::mutex> guard(lock);
  const uint8_t out = prefs.getUChar("out", static_cast<uint8_t>(Output::I2s));
  preferred = out == static_cast<uint8_t>(Output::Bluetooth) ? Output::Bluetooth : Output::I2s;
  hasRemembered = prefs.getBytes("addr", rememberedAddress, 6) == 6;
  rememberedName = prefs.getString("name", "").c_str();
  prefs.end();
}

/** What the chip reports, in or out of a request. */
void handleLine(const std::string& line) {
  if (line.find("SET MODE") != std::string::npos) {
    modeAck.store(true);
    return;
  }
  if (line.rfind("AT+BT:", 0) == 0 && line.size() >= 6 + 12) {
    AudioLink::BtDevice device{};
    if (!parseHex(line.c_str() + 6, device.address)) return;
    device.rssi = 0;  // the chip does not report it
    device.name = line.substr(6 + 12);
    std::lock_guard<std::mutex> guard(lock);
    for (AudioLink::BtDevice& known : found) {
      if (std::memcmp(known.address, device.address, 6) == 0) {
        known = device;
        return;
      }
    }
    if (found.size() < MAX_DEVICES) found.push_back(device);
    return;
  }
  // The headphones' buttons, as the chip passes them on (AVRCP): 2 play, 3 pause, 4 volume up,
  // 5 volume down. The headphones keep their own idea of the state and send play and pause in
  // turn, so each is taken as asked (pause pauses, play plays), not as a toggle.
  if (line.rfind("AT+AVRCP=", 0) == 0) {
    const int code = std::atoi(line.c_str() + 9);
    if (code == 2) mediaKey.store(static_cast<uint8_t>(MediaKey::Play));
    if (code == 3) mediaKey.store(static_cast<uint8_t>(MediaKey::Pause));
    if (code == 2 || code == 3 || code == 4 || code == 5) return;  // volume: done by the chip or the headphones
  }
  AudioModule::logf("Chip: %s", line.c_str());
  if (line.rfind("RECONNECT DEVICE NAME:", 0) == 0 && line.size() > 22) rejoiningSinceMs.store(millis() | 1u);
  if (line.find("INQUIRING START") != std::string::npos) {
    bt.store(BtState::Scanning);
  } else if (line.find("INQ COMPLETE") != std::string::npos) {
    if (bt.load() == BtState::Scanning) bt.store(BtState::Idle);
  } else if (line.find("DISCONN") != std::string::npos) {
    if (bt.load() == BtState::Connected) {
      bt.store(BtState::Idle);
      if (streaming()) lost.store(true);
    }
  } else if (line.find("CONNECT SUCCESS") != std::string::npos ||
             (line.find("RECONNECT") != std::string::npos && line.find("SUCCESS") != std::string::npos)) {
    bt.store(BtState::Connected);
  } else if (line.find("SLC ") != std::string::npos) {
    // The hands-free control channel (SLC) after the A2DP link: its timeout is not the
    // headphones failing, and audio plays either way.
  } else if (line.find("TIMEOUT") != std::string::npos || line.find("FAIL") != std::string::npos) {
    connectFailed.store(true);
    if (bt.load() == BtState::Connecting) bt.store(BtState::Idle);
  } else if (line.find("CONNECTING") != std::string::npos) {
    if (bt.load() != BtState::Connected) bt.store(BtState::Connecting);
  }
}

/** Reads the chip for `ms` (or until `until` holds). */
template <typename Done>
bool pump(const uint32_t ms, Done until) {
  const uint32_t start = millis();
  std::string line;
  for (;;) {
    while (metalio_audio::readLine(line)) handleLine(line);
    if (until()) return true;
    if (millis() - start >= ms) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void pump(const uint32_t ms) {
  pump(ms, [] { return false; });
}

bool switchMode(const Mode target) {
  if (mode.load() == target) return true;
  hold.store(true);
  metalio_audio::setAmplifier(false);
  const bool toBluetooth = target == Mode::Bluetooth;
  for (int attempt = 0; attempt < 2; ++attempt) {
    metalio_audio::send(toBluetooth ? "AT+TX=1" : "AT+RX=2");
    pump(MODE_SETTLE_MS);
    modeAck.store(false);
    metalio_audio::send(toBluetooth ? "AT+MODE=2" : "AT+MODE=1");
    if (pump(MODE_ACK_MS, [] { return modeAck.load(); })) {
      mode.store(target);
      bt.store(toBluetooth ? BtState::Idle : BtState::Off);
      AudioModule::logf("Audio chip: %s", toBluetooth ? "Bluetooth mode" : "speaker mode");
      return true;
    }
  }
  AudioModule::logf("Audio chip: no answer to the %s mode switch", toBluetooth ? "Bluetooth" : "speaker");
  return false;
}

void toSpeaker() {
  if (mode.load() == Mode::Speaker) {
    hold.store(false);
    return;
  }
  switchMode(Mode::Speaker);
  mode.store(Mode::Speaker);  // the chip's boot default either way
  bt.store(BtState::Off);
  metalio_audio::setAmplifier(streaming());
  hold.store(false);
}

/**
 * Connects `address` (the chip may have done it itself); false falls back to the speaker.
 * `afterReset`: just after the chip's power came back, when the headphones (in use a moment ago)
 * take a while to accept it and the chip's own rejoin is worth waiting longer for.
 */
bool connectTo(const uint8_t address[6], const bool afterReset = false) {
  if (!switchMode(Mode::Bluetooth)) {
    toSpeaker();
    return false;
  }
  hold.store(true);
  if (bt.load() != BtState::Connected) {
    bt.store(BtState::Connecting);
    connectFailed.store(false);
    bool connected = pump(SELF_RECONNECT_MS, [] { return bt.load() == BtState::Connected; });
    // Rejoining them itself (after a power-up it always does): let it finish. A connect sent over
    // it leaves a link that says connected but carries no audio.
    // It retries on its own when the headphones are slow to take it back (just after the chip's
    // power went, they took two tries, 7 s apart): wait as long as it keeps saying so.
    const uint32_t waitStart = millis();
    const uint32_t waitMax = afterReset ? REJOIN_WAIT_MAX_MS : CONNECT_WAIT_MS;
    while (!connected && millis() - waitStart < waitMax) {
      const uint32_t rejoining = rejoiningSinceMs.load();
      if (rejoining == 0 || millis() - rejoining >= REJOIN_QUIET_MS) break;
      connected = pump(250, [] { return bt.load() == BtState::Connected; });
    }
    if (!connected) {
      connectFailed.store(false);  // a timeout of its own rejoin is not this connect failing
      metalio_audio::send(("AT+CONNECT=" + hex(address)).c_str());
      pump(CONNECT_WAIT_MS, [] { return bt.load() == BtState::Connected || connectFailed.load(); });
    }
  }
  if (bt.load() != BtState::Connected) {
    AudioModule::logf("Headphones: %s did not connect, playing on the speaker", hex(address).c_str());
    lastFailMs = millis();
    failedOnce = true;
    toSpeaker();
    return false;
  }
  {
    std::lock_guard<std::mutex> guard(lock);
    std::memcpy(rememberedAddress, address, 6);
    hasRemembered = true;
    for (const AudioLink::BtDevice& device : found) {
      if (std::memcmp(device.address, address, 6) == 0) rememberedName = device.name;
    }
    preferred = Output::Bluetooth;
  }
  save();
  failedOnce = false;
  AudioModule::logf("Headphones: connected (%s)", hex(address).c_str());
  hold.store(false);
  return true;
}

bool rememberedCopy(uint8_t out[6]);

/** The chip off and on, then the output it had (headphones reconnect, or the speaker). */
void resetChip() {
  hold.store(true);
  // Headphones connected: end the link properly first (speaker mode disconnects them). Cut without
  // it they think it is still up and refuse the chip for ~30 s. A chip too stuck to answer is cut
  // anyway.
  if (mode.load() == Mode::Bluetooth) {
    metalio_audio::send("AT+RX=2");
    pump(MODE_SETTLE_MS);
    modeAck.store(false);
    metalio_audio::send("AT+MODE=1");
    pump(MODE_ACK_MS, [] { return modeAck.load(); });
  }
  rejoiningSinceMs.store(0);
  metalio_audio::powerCycleChip();
  mode.store(Mode::Speaker);  // its boot mode, confirmed below
  bt.store(BtState::Off);
  uint8_t address[6];
  // Headphones in use: to Bluetooth mode at once, where the chip rejoins them by itself. Going by the
  // speaker first interrupted that rejoin.
  if (preferred == Output::Bluetooth && rememberedCopy(address)) {
    failedOnce = false;
    if (connectTo(address, true)) {
      failed.store(false);
      AudioModule::logf("Audio chip: reset, headphones back");
      return;
    }
    // On the speaker now; below confirms the chip answers at all. The headphones may only have
    // been slow to take the chip back: one more try later.
    retryAfterResetAt = millis() + RETRY_AFTER_RESET_MS;
  }
  bool ok = false;
  for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
    modeAck.store(false);
    metalio_audio::send("AT+RX=2");
    pump(MODE_SETTLE_MS);
    metalio_audio::send("AT+MODE=1");
    ok = pump(MODE_ACK_MS, [] { return modeAck.load(); });
  }
  failed.store(!ok);
  if (!ok) {
    AudioModule::logf("Audio chip: no answer after a reset");
    hold.store(false);
    return;
  }
  AudioModule::logf("Audio chip: reset, speaker mode");
  metalio_audio::setAmplifier(streaming());
  hold.store(false);
}

bool rememberedCopy(uint8_t out[6]) {
  std::lock_guard<std::mutex> guard(lock);
  if (hasRemembered) std::memcpy(out, rememberedAddress, 6);
  return hasRemembered;
}

}  // namespace

[[noreturn]] void run() {
  load();
  mode.store(Mode::Speaker);
  bt.store(BtState::Off);
  uint8_t address[6];
  for (;;) {
    pump(0);

    if (resetRequest.exchange(false)) resetChip();
    if (retryAfterResetAt != 0 && static_cast<int32_t>(millis() - retryAfterResetAt) >= 0) {
      retryAfterResetAt = 0;
      if (preferred == Output::Bluetooth && bt.load() != BtState::Connected && rememberedCopy(address)) {
        AudioModule::logf("Headphones: trying again after the reset");
        failedOnce = false;
        connectTo(address);
      }
    }

    if (forgetRequest.exchange(false)) {
      {
        std::lock_guard<std::mutex> guard(lock);
        hasRemembered = false;
        rememberedName.clear();
        preferred = Output::I2s;
      }
      save();
      toSpeaker();
      AudioModule::logf("Headphones: forgotten");
    }

    const int output = outputRequest.exchange(0);
    if (output == static_cast<int>(Output::I2s)) {
      preferred = Output::I2s;
      save();
      toSpeaker();
    } else if (output == static_cast<int>(Output::Bluetooth)) {
      preferred = Output::Bluetooth;
      save();
      if (rememberedCopy(address)) {
        connectTo(address);
      } else {
        switchMode(Mode::Bluetooth);  // ready to scan; the book waits for headphones
      }
    }

    if (connectRequest.load()) scanRequest.store(-1);  // a scan tapped twice must not restart after it
    const int scanning = scanRequest.exchange(-1);
    if (scanning == 1 && bt.load() != BtState::Scanning && switchMode(Mode::Bluetooth)) {
      clearDevices();
      metalio_audio::send("AT+INQUIRING");
      bt.store(BtState::Scanning);
    } else if (scanning == 0 && bt.load() == BtState::Scanning) {
      bt.store(BtState::Idle);  // the chip has no command to stop: its scan runs out on its own
    }

    if (connectRequest.exchange(false)) {
      {
        std::lock_guard<std::mutex> guard(lock);
        std::memcpy(address, connectAddress, 6);
      }
      connectTo(address);
    }

    if (playRequest.exchange(false) && preferred == Output::Bluetooth && bt.load() != BtState::Connected &&
        (!failedOnce || millis() - lastFailMs >= RETRY_AFTER_MS) && rememberedCopy(address)) {
      connectTo(address);
    }

    if (lost.load() && mode.load() == Mode::Bluetooth && bt.load() != BtState::Connected) {
      toSpeaker();  // the player pauses; a resume tries the headphones again
    }

    // The book is not heard in Bluetooth mode without headphones: once nothing is being set up,
    // it goes back to the speaker (unless headphones are the choice and none are remembered yet).
    const BtState now = bt.load();
    if (streaming() && mode.load() == Mode::Bluetooth && now == BtState::Idle &&
        !(preferred == Output::Bluetooth && !rememberedCopy(address))) {
      toSpeaker();
    }
    hold.store(mode.load() == Mode::Bluetooth && bt.load() != BtState::Connected);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void selectOutput(const Output output) {
  if (output == Output::Bluetooth || output == Output::I2s) outputRequest.store(static_cast<int>(output));
}

void scan(const bool start) { scanRequest.store(start ? 1 : 0); }

void connect(const uint8_t address[6]) {
  {
    std::lock_guard<std::mutex> guard(lock);
    std::memcpy(connectAddress, address, 6);
  }
  connectRequest.store(true);
}

void forget() { forgetRequest.store(true); }
void onPlay() { playRequest.store(true); }
bool holdOutput() { return hold.load(); }
bool speakerRoute() { return mode.load() == Mode::Speaker; }

Output output() { return mode.load() == Mode::Bluetooth ? Output::Bluetooth : Output::I2s; }

BtState state() { return bt.load(); }

bool remembered(uint8_t address[6]) { return rememberedCopy(address); }

std::string rememberedLabel() {
  std::lock_guard<std::mutex> guard(lock);
  if (!hasRemembered) return "";
  return rememberedName.empty() ? hex(rememberedAddress) : rememberedName;
}

std::vector<AudioLink::BtDevice> devices() {
  std::lock_guard<std::mutex> guard(lock);
  return found;
}

void clearDevices() {
  std::lock_guard<std::mutex> guard(lock);
  found.clear();
}

void requestChipReset() { resetRequest.store(true); }

bool chipFailed() { return failed.load(); }

MediaKey takeMediaKey() { return static_cast<MediaKey>(mediaKey.exchange(0)); }

bool takeLost() { return lost.exchange(false); }

}  // namespace MetalioHeadphones

#endif  // INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
