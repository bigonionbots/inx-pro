/**
 * @file ControllerTest.cpp
 * @brief Metalio experiment: scan for a BLE game controller, pair with it and log its reports.
 */

#include "ControllerTest.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <inx_gamepad.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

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
constexpr uint32_t kStartMs = 15000;
constexpr uint32_t kSearchMs = 60000;
constexpr uint32_t kRecordMs = 40000;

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

/** Names of the held INX_PAD_* buttons, for the log and the screen. */
std::string buttonNames(const uint32_t buttons) {
  static const char* const kNames[] = {"Up", "Down", "Left", "Right", "South", "East", "West", "North",
                                       "L",  "R",    "ZL",   "ZR",    "Select", "Start", "Home", "Capture"};
  std::string out;
  for (unsigned i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i) {
    if (!(buttons & (1u << i))) continue;
    if (!out.empty()) out += ' ';
    out += kNames[i];
  }
  return out.empty() ? "(none)" : out;
}

unsigned internalFree() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
unsigned internalLargest() { return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }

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
  show(renderer, {"Starting Bluetooth (Classic and LE)..."}, true);

  const unsigned before = internalFree();
  report("start: internal RAM %u free (largest %u)", before, internalLargest());
  // Core 0 beside the controller's own task; above the Arduino loop, below Wi-Fi-class tasks.
  if (!inx_gamepad_start(0, 5)) finish(renderer, "Could not start the Bluetooth task");
  const uint32_t startedAt = millis();
  while (inx_gamepad_state() == INX_PAD_STATE_STARTING && millis() - startedAt < kStartMs) delay(50);
  if (inx_gamepad_state() == INX_PAD_STATE_STARTING) {
    report("Bluetooth did not come up in %lu s: internal RAM %u free (largest %u)",
           static_cast<unsigned long>(kStartMs / 1000), internalFree(), internalLargest());
    finish(renderer, "Bluetooth did not start");
  }
  report("Bluetooth up in %lu ms: internal RAM %u -> %u free (largest %u)",
         static_cast<unsigned long>(millis() - startedAt), before, internalFree(), internalLargest());

  // Searching: a new gamepad in pairing mode, or a bonded one reconnecting by itself.
  const uint32_t searchFrom = millis();
  uint32_t lastShown = 0;
  while (inx_gamepad_state() != INX_PAD_STATE_CONNECTED && millis() - searchFrom < kSearchMs) {
    gpio.update();
    if (gpio.wasPressed(HalGPIO::BTN_POWER)) finish(renderer, "Stopped while searching");
    if (millis() - lastShown >= 5000) {
      lastShown = millis();
      char left[48];
      std::snprintf(left, sizeof(left), "%lu s left",
                    static_cast<unsigned long>((kSearchMs - (millis() - searchFrom)) / 1000));
      show(renderer, {"Put the controller in pairing mode now.", "(abxylute M4: hold A + pair for HID,",
                      "B + pair for PS, or pair alone for NS.)", "Searching...", left, "Power button: stop"});
    }
    delay(50);
  }
  if (inx_gamepad_state() != INX_PAD_STATE_CONNECTED) {
    report("no gamepad connected in %lu s: internal RAM %u free", static_cast<unsigned long>(kSearchMs / 1000),
           internalFree());
    finish(renderer, "No controller connected");
  }
  char name[48];
  inx_gamepad_name(name, sizeof(name));
  report("connected: '%s' after %lu s: internal RAM %u free (largest %u)", name,
         static_cast<unsigned long>((millis() - searchFrom) / 1000), internalFree(), internalLargest());

  const uint32_t recordFrom = millis();
  uint32_t shownButtons = ~0u;
  uint32_t loggedButtons = 0;
  lastShown = 0;
  while (millis() - recordFrom < kRecordMs && inx_gamepad_state() == INX_PAD_STATE_CONNECTED) {
    gpio.update();
    if (gpio.wasPressed(HalGPIO::BTN_POWER)) break;
    const uint32_t buttons = inx_gamepad_buttons();
    if (buttons != loggedButtons) {
      loggedButtons = buttons;
      report("+%5lu ms  %s", static_cast<unsigned long>(millis() - recordFrom), buttonNames(buttons).c_str());
    }
    if (buttons != shownButtons && millis() - lastShown >= 400) {
      shownButtons = buttons;
      lastShown = millis();
      char left[64];
      std::snprintf(left, sizeof(left), "%lu s left, %lu reports",
                    static_cast<unsigned long>((kRecordMs - (millis() - recordFrom)) / 1000),
                    static_cast<unsigned long>(inx_gamepad_report_count()));
      show(renderer, {std::string("Connected: ") + name, "Press each button; they show here:",
                      "Held: " + buttonNames(buttons), left, "Power button: finish"});
    }
    delay(5);
  }
  const bool dropped = inx_gamepad_state() != INX_PAD_STATE_CONNECTED;
  char line[64];
  std::snprintf(line, sizeof(line), "%s, %lu reports", dropped ? "Controller disconnected" : "Done",
                static_cast<unsigned long>(inx_gamepad_report_count()));
  finish(renderer, line);
}

}  // namespace ControllerTest

#endif
