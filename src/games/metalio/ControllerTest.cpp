/**
 * @file ControllerTest.cpp
 * @brief Metalio experiment: scan for a BLE game controller, pair with it and log its reports.
 */

#include "ControllerTest.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <NimBLEDevice.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "system/Fonts.h"

namespace ControllerTest {

namespace {

constexpr uint32_t kMagic = 0xC0A7B1E5u;
RTC_NOINIT_ATTR uint32_t gRequest;

constexpr const char* kResultsPath = "/.system/controllertest.log";
constexpr size_t kResultsMax = 48 * 1024;
constexpr uint32_t kScanMs = 12000;
constexpr uint32_t kRecordMs = 40000;

constexpr uint16_t kHidService = 0x1812;
constexpr uint16_t kCharReport = 0x2A4D;
constexpr uint16_t kCharReportMap = 0x2A4B;
constexpr uint16_t kCharProtocolMode = 0x2A4E;
constexpr uint16_t kDescReportReference = 0x2908;

std::string gResults;
std::mutex gResultsLock;

/** Logs a line and keeps it for the results file (the logger may miss the boot after a restart). */
void report(const char* format, ...) {
  char line[320];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  INX_SERIAL.printf("[PADTEST] %s\n", line);
  std::lock_guard<std::mutex> lock(gResultsLock);
  if (gResults.size() + std::strlen(line) + 1 < kResultsMax) {
    gResults += line;
    gResults += '\n';
  }
}

void toHex(const uint8_t* data, const size_t len, char* out, const size_t outLen) {
  size_t o = 0;
  for (size_t i = 0; i < len && o + 3 < outLen; ++i) o += std::snprintf(out + o, outLen - o, "%02x", data[i]);
  if (o < outLen) out[o] = '\0';
}

void saveResults() {
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(kResultsPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  std::lock_guard<std::mutex> lock(gResultsLock);
  file.write(reinterpret_cast<const uint8_t*>(gResults.data()), gResults.size());
  file.close();
}

/** The screen: a title and a few lines of plain text. */
void show(GfxRenderer& renderer, const std::vector<std::string>& lines, const bool full = false) {
  renderer.clearScreen();
  const int font = systemFontId();
  const int small = systemFontIdForPointSize(10);
  int y = 60;
  renderer.text.render(font, 24, y, "Controller test");
  y += 70;
  for (const std::string& line : lines) {
    renderer.text.render(small, 24, y, line.c_str());
    y += renderer.text.getLineHeight(small) + 10;
  }
  renderer.displayBuffer(full ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH);
}

struct Seen {
  NimBLEAddress address;
  std::string name;
  int rssi = 0;
  uint16_t appearance = 0;
  bool hid = false;
  bool connectable = false;
};

std::vector<Seen> gSeen;
portMUX_TYPE gSeenLock = portMUX_INITIALIZER_UNLOCKED;

bool contains(std::string text, const char* word) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text.find(word) != std::string::npos;
}

/** Higher for a likelier game controller; 0 for none. */
int score(const Seen& s) {
  if (!s.connectable) return 0;
  int points = 0;
  if (s.appearance == 0x03C4 || s.appearance == 0x03C3) points += 8;  // gamepad, joystick
  else if ((s.appearance & 0xFFC0) == 0x03C0) points += 3;            // another HID appearance
  if (s.hid) points += 4;
  if (contains(s.name, "abxylute") || contains(s.name, "m4") || contains(s.name, "controller") ||
      contains(s.name, "gamepad") || contains(s.name, "pad")) {
    points += 3;
  }
  return points >= 4 ? points : 0;
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (!dev) return;
    Seen now;
    now.address = dev->getAddress();
    now.name = dev->haveName() ? dev->getName() : std::string();
    now.rssi = dev->getRSSI();
    now.appearance = dev->haveAppearance() ? dev->getAppearance() : 0;
    now.hid = dev->isAdvertisingService(NimBLEUUID(kHidService));
    now.connectable = dev->isConnectable();

    bool fresh = false;
    portENTER_CRITICAL(&gSeenLock);
    Seen* known = nullptr;
    for (Seen& s : gSeen) {
      if (s.address == now.address) known = &s;
    }
    if (!known) {
      if (gSeen.size() < 64) {
        gSeen.push_back(now);
        fresh = true;
      }
    } else {
      known->rssi = now.rssi;
      if (!now.name.empty() && known->name.empty()) known->name = now.name, fresh = true;
      if (now.appearance && !known->appearance) known->appearance = now.appearance, fresh = true;
      if (now.hid && !known->hid) known->hid = true, fresh = true;
      if (now.connectable) known->connectable = true;
    }
    portEXIT_CRITICAL(&gSeenLock);
    if (!fresh) return;

    char hex[2 * 62 + 1];
    const std::vector<uint8_t>& payload = dev->getPayload();
    toHex(payload.data(), payload.size() < 62 ? payload.size() : 62, hex, sizeof(hex));
    report("adv %s type=%u name='%s' rssi=%d appearance=0x%04x hid=%d connectable=%d payload=%s",
           now.address.toString().c_str(), now.address.getType(), now.name.c_str(), now.rssi, now.appearance,
           now.hid ? 1 : 0, now.connectable ? 1 : 0, hex);
  }
};

ScanCallbacks gScanCallbacks;

struct InputReport {
  NimBLERemoteCharacteristic* chr;
  uint8_t reportId;
  std::vector<uint8_t> last;
};
std::vector<InputReport> gInputs;
std::atomic<uint32_t> gReports{0};

void onNotify(NimBLERemoteCharacteristic* chr, uint8_t* data, const size_t len, bool) {
  ++gReports;
  for (InputReport& in : gInputs) {
    if (in.chr != chr) continue;
    if (in.last.size() == len && std::memcmp(in.last.data(), data, len) == 0) return;  // unchanged
    in.last.assign(data, data + len);
    char hex[2 * 64 + 1];
    toHex(data, len < 64 ? len : 64, hex, sizeof(hex));
    report("report id=%u len=%u at %lu ms: %s", in.reportId, static_cast<unsigned>(len), millis(), hex);
    return;
  }
}

/** Logs every service and characteristic, the HID report map, and subscribes to the input reports. */
bool setupHid(NimBLEClient* client) {
  for (NimBLERemoteService* service : client->getServices(true)) {
    report("service %s", service->getUUID().toString().c_str());
    for (NimBLERemoteCharacteristic* c : service->getCharacteristics(true)) {
      report("  characteristic %s handle=%u read=%d notify=%d write=%d", c->getUUID().toString().c_str(),
             c->getHandle(), c->canRead() ? 1 : 0, c->canNotify() ? 1 : 0, c->canWrite() ? 1 : 0);
    }
  }
  NimBLERemoteService* hid = client->getService(NimBLEUUID(kHidService));
  if (!hid) {
    report("no HID service");
    return false;
  }
  if (NimBLERemoteCharacteristic* proto = hid->getCharacteristic(NimBLEUUID(kCharProtocolMode))) {
    if (proto->canWrite()) {
      const uint8_t mode = 1;  // Report Protocol
      proto->writeValue(&mode, 1, false);
    }
  }
  if (NimBLERemoteCharacteristic* map = hid->getCharacteristic(NimBLEUUID(kCharReportMap))) {
    const NimBLEAttValue value = map->readValue();
    report("report map, %u bytes:", static_cast<unsigned>(value.size()));
    for (size_t at = 0; at < value.size(); at += 64) {
      char hex[2 * 64 + 1];
      const size_t n = value.size() - at < 64 ? value.size() - at : 64;
      toHex(value.data() + at, n, hex, sizeof(hex));
      report("  map %04u: %s", static_cast<unsigned>(at), hex);
    }
  }
  bool subscribed = false;
  for (NimBLERemoteCharacteristic* c : hid->getCharacteristics(true)) {
    if (c->getUUID() != NimBLEUUID(kCharReport)) continue;
    uint8_t reportId = 0;
    uint8_t type = 0;
    if (NimBLERemoteDescriptor* ref = c->getDescriptor(NimBLEUUID(kDescReportReference))) {
      const NimBLEAttValue v = ref->readValue();
      if (v.size() >= 1) reportId = v[0];
      if (v.size() >= 2) type = v[1];
    }
    report("report characteristic handle=%u id=%u type=%u (1 input, 2 output, 3 feature) notify=%d", c->getHandle(),
           reportId, type, c->canNotify() ? 1 : 0);
    if (!c->canNotify() || (type != 0 && type != 1)) continue;
    gInputs.push_back({c, reportId, {}});
  }
  // Subscribe only after gInputs is complete: onNotify reads it from the host task.
  for (InputReport& in : gInputs) {
    if (in.chr->subscribe(true, onNotify)) subscribed = true;
    else report("subscribe failed for id=%u", in.reportId);
  }
  return subscribed;
}

[[noreturn]] void finish(GfxRenderer& renderer, const char* line) {
  report("end: %s", line);
  saveResults();
  show(renderer, {line, "Restarting..."});
  delay(3000);
  esp_restart();
  for (;;) {
  }
}

}  // namespace

bool pending() { return gRequest == kMagic; }

void launch() {
  gRequest = kMagic;
  esp_restart();
  for (;;) {
  }
}

void printPreviousResults() {
  FsFile file = SdMan.open(kResultsPath, O_RDONLY);
  if (!file) return;
  INX_SERIAL.printf("[PADTEST] results of the last test (%s):\n", kResultsPath);
  char line[340];
  int length = 0;
  while ((length = file.fgets(line, sizeof(line))) > 0) INX_SERIAL.printf("[PADTEST]   %s", line);
  file.close();
}

void run(GfxRenderer& renderer, HalGPIO& gpio) {
  gRequest = 0;  // a crash from here on boots back into the normal UI
  gResults.reserve(kResultsMax);  // one block, in PSRAM
  show(renderer, {"Put the controller in pairing mode now.", "Starting Bluetooth..."}, true);
  delay(5000);  // time to press the pairing buttons, and for the serial logger to reconnect

  const unsigned before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  report("start: internal RAM %u free (largest %u)", before,
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  if (!NimBLEDevice::init("Inx Reader")) finish(renderer, "Bluetooth did not start");
  report("Bluetooth up: internal RAM %u -> %u free (largest %u)", before,
         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  // Just Works bonding (the controller has no keypad or display), Secure Connections when offered.
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);

  gSeen.reserve(64);
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(&gScanCallbacks, true);  // duplicates on: names often come in a later scan response
  scan->setMaxResults(0);
  scan->setActiveScan(true);
  scan->setInterval(160);
  scan->setWindow(160);
  if (!scan->start(kScanMs, false, true)) finish(renderer, "The scan did not start");
  show(renderer, {"Put the controller in pairing mode now.", "Scanning for 12 seconds..."});
  const uint32_t scanStarted = millis();
  while (scan->isScanning() && millis() - scanStarted < kScanMs + 2000) delay(100);
  scan->stop();

  portENTER_CRITICAL(&gSeenLock);
  const std::vector<Seen> seen = gSeen;
  portEXIT_CRITICAL(&gSeenLock);
  const Seen* best = nullptr;
  for (const Seen& s : seen) {
    if (score(s) > 0 && (!best || score(s) > score(*best) || (score(s) == score(*best) && s.rssi > best->rssi))) {
      best = &s;
    }
  }
  report("scan done: %u devices heard", static_cast<unsigned>(seen.size()));
  if (!best) {
    char line[64];
    std::snprintf(line, sizeof(line), "No controller found (%u devices heard)", static_cast<unsigned>(seen.size()));
    finish(renderer, line);
  }
  const std::string label = best->name.empty() ? best->address.toString() : best->name;
  report("connecting to %s (%s, appearance 0x%04x, hid=%d, rssi %d)", label.c_str(), best->address.toString().c_str(),
         best->appearance, best->hid ? 1 : 0, best->rssi);
  show(renderer, {"Found " + label, "Connecting and pairing..."});

  NimBLEClient* client = NimBLEDevice::createClient();
  if (!client) finish(renderer, "Could not create a Bluetooth client");
  client->setConnectTimeout(10000);
  if (!client->connect(best->address)) {
    report("connect failed, error %d", client->getLastError());
    finish(renderer, "Could not connect");
  }
  report("connected, MTU %u", client->getMTU());
  if (!client->secureConnection()) {
    report("pairing failed, error %d", client->getLastError());
    // Some controllers only encrypt when a protected characteristic is read: carry on and see.
  } else {
    report("paired");
  }
  if (!setupHid(client)) {
    client->disconnect();
    finish(renderer, "No input reports to read");
  }

  report("recording reports for %lu s", static_cast<unsigned long>(kRecordMs / 1000));
  const uint32_t recordStarted = millis();
  uint32_t lastShown = 0;
  while (millis() - recordStarted < kRecordMs && client->isConnected()) {
    gpio.update();
    if (gpio.wasPressed(HalGPIO::BTN_POWER)) break;
    const uint32_t left = (kRecordMs - (millis() - recordStarted)) / 1000;
    if (millis() - lastShown >= 5000) {
      lastShown = millis();
      char countdown[64];
      std::snprintf(countdown, sizeof(countdown), "%lu s left, %lu reports so far", static_cast<unsigned long>(left),
                    static_cast<unsigned long>(gReports.load()));
      show(renderer, {"Connected to " + label, "Press each button once, slowly,", "then a few together (D-pad + A).",
                      countdown, "Power button: finish early"});
    }
    delay(20);
  }
  const bool dropped = !client->isConnected();
  client->disconnect();
  char line[64];
  std::snprintf(line, sizeof(line), "%s, %lu reports", dropped ? "Controller disconnected" : "Done",
                static_cast<unsigned long>(gReports.load()));
  finish(renderer, line);
}

}  // namespace ControllerTest

#endif
