/**
 * @file PanelScanTest.cpp
 * @brief Definitions for PanelScanTest (see the header).
 */

#include "PanelScanTest.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <MetalioPlusEpdBoard.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" {
#include <epd_display.h>
#include <epdiy.h>
}

namespace PanelScanTest {

namespace {

constexpr uint32_t kMagic = 0x5CA77E57u;
RTC_NOINIT_ATTR uint32_t gRequest;

constexpr const char* kResultsPath = "/.system/scantest.log";
std::string gResults;

/** Logs a line and keeps it for the results file (the logger may not be back yet after the restart). */
void report(const char* format, ...) {
  char line[160];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  INX_SERIAL.printf("[SCANTEST] %s\n", line);
  gResults += line;
  gResults += '\n';
}

constexpr int kMaxPhases = 8;
constexpr int kRepeats = 5;

// Waveforms of 1, 4 and 8 phases that drive no pixel and set no per-phase hold time, so each
// phase is one scan at the panel's natural pace (EPDiy's own NULL waveform holds 1 ms per phase).
EXT_RAM_BSS_ATTR uint8_t gNoDrive[kMaxPhases][16][4];  // PSRAM: only the test uses it
const EpdWaveformTempInterval kIntervals[] = {{-100, 100}};

struct TestWaveform {
  EpdWaveformPhases phases;
  const EpdWaveformPhases* ranges[1];
  EpdWaveformMode mode;
  const EpdWaveformMode* modes[1];
  EpdWaveform waveform;

  explicit TestWaveform(const int count) {
    phases = {count, reinterpret_cast<const uint8_t*>(gNoDrive), nullptr};
    ranges[0] = &phases;
    mode = {MODE_DU, 1, ranges};
    modes[0] = &mode;
    waveform = {1, 1, modes, kIntervals};
  }
};

/** Average ms of kRepeats draws that scan `window` (nullptr: the whole panel), skipping rows not in `lines`. */
float timeDraws(const EpdWaveform* waveform, const uint8_t* frame, const EpdRect* window, const bool* lines,
                int& errors, unsigned& lastError) {
  int64_t total = 0;
  for (int i = 0; i < kRepeats; ++i) {
    const int64_t started = esp_timer_get_time();
    const enum EpdDrawError err = epd_draw_base(epd_full_screen(), frame, epd_full_screen(),
                                                static_cast<enum EpdDrawMode>(MODE_DU | MODE_PACKING_1PPB_DIFFERENCE), 25,
                                                lines, nullptr, waveform, window);
    total += esp_timer_get_time() - started;
    if (err != EPD_DRAW_SUCCESS) {
      ++errors;
      lastError = static_cast<unsigned>(err);
    }
  }
  return static_cast<float>(total) / kRepeats / 1000.0f;
}

}  // namespace

bool pending() { return gRequest == kMagic; }

void printPreviousResults() {
  FsFile file = SdMan.open(kResultsPath, O_RDONLY);
  if (!file) return;
  INX_SERIAL.printf("[SCANTEST] results of the last test (%s):\n", kResultsPath);
  char line[160];
  int length = 0;
  while ((length = file.fgets(line, sizeof(line))) > 0) INX_SERIAL.printf("[SCANTEST]   %s", line);
  file.close();
}

void launch() {
  gRequest = kMagic;
  esp_restart();
}

void run() {
  gRequest = 0;  // a crash from here on boots back into the normal UI
  delay(10000);   // let the serial logger reconnect after the restart
  report("start");

  epd_init(&freeink::metalioplus::epdBoard(), &E0470A14_AF, EPD_LUT_64K);
  epd_set_vcom(freeink::metalioplus::DEFAULT_VCOM_MV);
  const int width = epd_width();
  const int height = epd_height();
  report("panel %dx%d (%d rows scanned per pass), internal RAM free %u", width, height,
                    height, static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));

  // The SDK's packing: one byte per pixel, the new level in the high nibble and the old in the low.
  const size_t frameBytes = static_cast<size_t>(width) * height;
  auto* frame = static_cast<uint8_t*>(heap_caps_malloc(frameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  auto* lines = static_cast<bool*>(heap_caps_calloc(height, sizeof(bool), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!frame || !lines) {
    report("out of memory");
    delay(2000);
    esp_restart();
  }
  std::memset(frame, 0xFF, frameBytes);  // white to white everywhere

  const int64_t powerStarted = esp_timer_get_time();
  epd_poweron();
  report("power on %lld ms, rails %s", (esp_timer_get_time() - powerStarted) / 1000,
                    freeink::metalioplus::panelPowerGood() ? "good" : "NOT good");

  static TestWaveform one(1);
  static TestWaveform four(4);
  static TestWaveform eight(kMaxPhases);
  int errors = 0;
  unsigned lastError = 0;

  // Whole panel.
  for (TestWaveform* w : {&one, &four, &eight}) {
    const float ms = timeDraws(&w->waveform, frame, nullptr, nullptr, errors, lastError);
    report("whole panel, %d phase(s): %.1f ms per draw, %.2f ms per scan", w->phases.phases,
                      ms, ms / w->phases.phases);
  }
  // A window of rows: how the scan time follows the rows streamed.
  for (const int rows : {height / 2, height / 4, 144}) {
    const EpdRect window = {0, (height - rows) / 2, width, rows};
    const float ms = timeDraws(&four.waveform, frame, &window, nullptr, errors, lastError);
    report("window of %d rows, 4 phases: %.2f ms per scan", rows, ms / 4);
  }
  // Whole panel with most rows skipped (drawn_lines): how cheap an unchanged row is.
  for (int y = 0; y < height; ++y) lines[y] = (y % 4) == 0;
  {
    const float ms = timeDraws(&four.waveform, frame, nullptr, lines, errors, lastError);
    report("whole panel, 1 row in 4 driven, 4 phases: %.2f ms per scan", ms / 4);
  }
  for (int y = 0; y < height; ++y) lines[y] = false;
  {
    const float ms = timeDraws(&four.waveform, frame, nullptr, lines, errors, lastError);
    report("whole panel, no row driven, 4 phases: %.2f ms per scan", ms / 4);
  }
  report("draw errors: %d (last 0x%X)", errors, lastError);

  // Show the panel answers: drive a box dark one scan at a time, then light again.
  const EpdRect box = {width / 4, height / 4, width / 2, height / 2};
  for (const int color : {0, 1}) {
    int64_t total = 0;
    constexpr int kPushes = 12;
    for (int i = 0; i < kPushes; ++i) {
      const int64_t started = esp_timer_get_time();
      epd_push_pixels(box, 20, color);
      total += esp_timer_get_time() - started;
    }
    report("box %s: %d pushes, %.2f ms each", color == 0 ? "dark" : "light", kPushes,
                      static_cast<float>(total) / kPushes / 1000.0f);
    delay(1500);
  }

  epd_poweroff();
  report("done, restarting");
  FsFile file = SdMan.open(kResultsPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (file) {
    file.write(reinterpret_cast<const uint8_t*>(gResults.data()), gResults.size());
    file.close();
  }
  delay(500);
  esp_restart();
}

}  // namespace PanelScanTest

#endif
