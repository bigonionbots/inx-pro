/**
 * @file ScanVideo.cpp
 * @brief Definitions for ScanVideo (see the header).
 */

#include "ScanVideo.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <MetalioPlusEpdBoard.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <soc/soc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cstring>

extern "C" {
#include <epd_display.h>
#include <epdiy.h>
}

namespace ScanVideo {

namespace {

// One phase per scan. EPDiy's difference packing holds one byte per pixel, the new level in the
// high nibble and the old in the low; the table is indexed [new][old / 4], 2 bits per old level
// (code 1 darkens, 2 lightens). A pixel being driven to black reads 0x0F (white to black), to
// white 0xF0; an idle pixel reads 0x00 or 0xFF (no change, no drive).
constexpr uint8_t DRIVE_BLACK = 0x0F;
constexpr uint8_t DRIVE_WHITE = 0xF0;
constexpr uint8_t IDLE_BLACK = 0x00;
constexpr uint8_t IDLE_WHITE = 0xFF;

uint8_t gScanLut[1][16][4];
const EpdWaveformTempInterval kIntervals[] = {{-100, 100}};
const EpdWaveformPhases kPhases = {1, reinterpret_cast<const uint8_t*>(gScanLut), nullptr};
const EpdWaveformPhases* const kRanges[] = {&kPhases};
const EpdWaveformMode kMode = {MODE_DU, 1, const_cast<const EpdWaveformPhases**>(kRanges)};
const EpdWaveformMode* const kModes[] = {&kMode};
const EpdWaveform kWaveform = {1, 1, const_cast<const EpdWaveformMode**>(kModes), kIntervals};

uint8_t* gTarget = nullptr;           // what the game wants shown (1 bpp, 1 = black)
uint8_t* gShown = nullptr;            // what the panel is being driven to (1 bpp)
uint8_t* gDriving = nullptr;          // pixels still being driven (1 bpp)
uint8_t* gCounters = nullptr;         // scans left per driven pixel
uint8_t* gFrame = nullptr;            // EPDiy difference frame, 1 byte per pixel
bool* gLines = nullptr;               // rows with a pixel to drive in the next scan
volatile uint8_t* gMarked = nullptr;  // rows changed since their last scan (heap: see begin())
uint8_t* gSettling = nullptr;         // rows driven in the last scan
int gPasses = 4;

TaskHandle_t gTask = nullptr;
SemaphoreHandle_t gWake = nullptr;
std::atomic<bool> gRunning{false};
std::atomic<bool> gCleanRequested{false};
std::atomic<uint32_t> gScans{0};
std::atomic<uint64_t> gPrepareUs{0};
std::atomic<int> gRestMs{1};

// The rails drop after this long with nothing to drive (a paused game, the menu), as the reader's
// do after a frame: held on, the glass sat at VCOM for whole sessions, and the page left afterwards
// went grey and kept darkening. Back on (~85 ms) for the next scan.
constexpr int64_t kPowerHoldUs = 1000 * 1000;
bool gPowered = false;  // the scan task's, and stop()'s once it has ended

void powerOn() {
  if (!gPowered) epd_poweron();
  gPowered = true;
}

void powerOff() {
  if (gPowered) epd_poweroff();
  gPowered = false;
}

void* psram(const size_t bytes) { return heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

/** Internal RAM, but not the S31's LP RAM (uncached and slow, handed out once SRAM is short): PSRAM then. */
void* fastInternal(const size_t bytes) {
  void* p = heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const auto at = reinterpret_cast<uintptr_t>(p);
  if (p && at >= SOC_LP_RAM_LOW && at < SOC_LP_RAM_HIGH) {
    heap_caps_free(p);
    p = nullptr;
  }
  return p ? p : psram(bytes);
}

/** Updates row `r`'s drive codes for the next scan; true if any of its pixels is driven in it. */
bool prepareRow(const int r) {
  const size_t rowStart = static_cast<size_t>(r) * ROW_BYTES;
  uint8_t* frameRow = gFrame + static_cast<size_t>(r) * WIDTH;
  uint8_t* counterRow = gCounters + static_cast<size_t>(r) * WIDTH;
  bool driven = false;
  for (int b = 0; b < ROW_BYTES; ++b) {
    const uint8_t t = gTarget[rowStart + b];
    uint8_t s = gShown[rowStart + b];
    uint8_t d = gDriving[rowStart + b];
    const uint8_t changed = t ^ s;
    if ((changed | d) == 0) continue;
    for (int k = 7; k >= 0; --k) {
      const uint8_t m = static_cast<uint8_t>(1u << k);
      const int x = b * 8 + (7 - k);
      if (changed & m) {  // a new colour: drive it for gPasses scans, starting with this one
        counterRow[x] = static_cast<uint8_t>(gPasses);
        frameRow[x] = (t & m) ? DRIVE_BLACK : DRIVE_WHITE;
        d |= m;
      } else if (d & m) {  // still settling: one scan fewer; idle once it has had them all
        if (--counterRow[x] == 0) {
          frameRow[x] = (s & m) ? IDLE_BLACK : IDLE_WHITE;
          d &= static_cast<uint8_t>(~m);
        }
      }
    }
    s ^= changed;
    gShown[rowStart + b] = s;
    gDriving[rowStart + b] = d;
    if (d) driven = true;
  }
  return driven;
}

void doClean() {
  epd_clear();
  std::memset(gShown, 0, static_cast<size_t>(ROW_BYTES) * HEIGHT);
  std::memset(gDriving, 0, static_cast<size_t>(ROW_BYTES) * HEIGHT);
  std::memset(gFrame, IDLE_WHITE, static_cast<size_t>(WIDTH) * HEIGHT);
  for (int r = 0; r < HEIGHT; ++r) {
    gMarked[r] = 1;
    gSettling[r] = 0;
  }
}

void scanTask(void*) {
  int64_t idleSince = esp_timer_get_time();
  while (gRunning.load()) {
    if (gCleanRequested.exchange(false)) {
      powerOn();
      doClean();
      idleSince = esp_timer_get_time();
    }
    const int64_t started = esp_timer_get_time();
    bool any = false;
    for (int r = 0; r < HEIGHT; ++r) {
      if (!gMarked[r] && !gSettling[r]) {
        gLines[r] = false;
        continue;
      }
      gMarked[r] = 0;  // before reading the row: a later mark brings it back next scan
      const bool driven = prepareRow(r);
      // A row driven in the last scan is scanned once more after its last pixel settles: that scan
      // writes it neutral. Otherwise, once the picture stopped changing, its pixels held the last
      // drive voltage until something else in the game moved.
      const bool settled = gSettling[r] != 0;
      gLines[r] = driven || settled;
      gSettling[r] = driven ? 1 : 0;
      any = any || driven || settled;
    }
    gPrepareUs.fetch_add(static_cast<uint64_t>(esp_timer_get_time() - started));
    if (!any) {
      if (gPowered && esp_timer_get_time() - idleSince >= kPowerHoldUs) powerOff();
      xSemaphoreTake(gWake, pdMS_TO_TICKS(20));  // nothing to drive: wait for the game
      continue;
    }
    powerOn();
    epd_draw_base(epd_full_screen(), gFrame, epd_full_screen(),
                  static_cast<enum EpdDrawMode>(MODE_DU | MODE_PACKING_1PPB_DIFFERENCE), 25, gLines, nullptr,
                  &kWaveform, nullptr);
    gScans.fetch_add(1);
    idleSince = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(gRestMs.load()));  // the game's share of the CPU; also feeds the idle task
  }
  gTask = nullptr;
  vTaskDelete(nullptr);
}

}  // namespace

void panelUp() {
  epd_init(&freeink::metalioplus::epdBoard(), &E0470A14_AF, EPD_LUT_64K);
  epd_set_vcom(freeink::metalioplus::DEFAULT_VCOM_MV);
  powerOn();
  epd_clear();
}

bool begin(const int passes) {
  gPasses = passes < 1 ? 1 : (passes > 200 ? 200 : passes);
  std::memset(gScanLut, 0, sizeof(gScanLut));
  gScanLut[0][0][3] = 0x01;   // new 0 (black), old 15 (white): darken
  gScanLut[0][15][0] = 0x80;  // new 15 (white), old 0 (black): lighten

  gTarget = static_cast<uint8_t*>(psram(static_cast<size_t>(ROW_BYTES) * HEIGHT));
  gShown = static_cast<uint8_t*>(psram(static_cast<size_t>(ROW_BYTES) * HEIGHT));
  gDriving = static_cast<uint8_t*>(psram(static_cast<size_t>(ROW_BYTES) * HEIGHT));
  gCounters = static_cast<uint8_t*>(psram(static_cast<size_t>(WIDTH) * HEIGHT));
  gFrame = static_cast<uint8_t*>(psram(static_cast<size_t>(WIDTH) * HEIGHT));
  gLines = static_cast<bool*>(psram(HEIGHT * sizeof(bool)));
  // Read every scan, so internal RAM, which game mode has to spare; as statics they took it on
  // every boot, from Wi-Fi and audio.
  gMarked = static_cast<volatile uint8_t*>(fastInternal(HEIGHT));
  gSettling = static_cast<uint8_t*>(fastInternal(HEIGHT));
  gWake = xSemaphoreCreateBinary();
  if (!gTarget || !gShown || !gDriving || !gCounters || !gFrame || !gLines || !gMarked || !gSettling || !gWake)
    return false;
  std::memset(gFrame, IDLE_WHITE, static_cast<size_t>(WIDTH) * HEIGHT);
  for (int r = 0; r < HEIGHT; ++r) gMarked[r] = gSettling[r] = 0;

  gRunning.store(true);
  if (xTaskCreatePinnedToCore(scanTask, "scan_video", 6144, nullptr, 5, &gTask, 0) != pdPASS) {
    gRunning.store(false);
    return false;
  }
  return true;
}

void stop() {
  gRunning.store(false);
  if (gWake) xSemaphoreGive(gWake);
  for (int i = 0; i < 100 && gTask; ++i) vTaskDelay(pdMS_TO_TICKS(10));
  // Leave the glass white and settled: after minutes of 1-bit scanning the reader's first full
  // refresh left the whole page greyish until the next one.
  powerOn();
  epd_clear();
  powerOff();
}

uint8_t* target() { return gTarget; }

void markRows(int top, int bottom) {
  if (top < 0) top = 0;
  if (bottom >= HEIGHT) bottom = HEIGHT - 1;
  for (int r = top; r <= bottom; ++r) gMarked[r] = 1;
  if (gWake) xSemaphoreGive(gWake);
}

void clean() {
  gCleanRequested.store(true);
  if (gWake) xSemaphoreGive(gWake);
}

void setRestMs(const int ms) { gRestMs.store(ms < 1 ? 1 : (ms > 100 ? 100 : ms)); }
int restMs() { return gRestMs.load(); }

uint32_t scans() { return gScans.load(); }
uint64_t prepareUs() { return gPrepareUs.load(); }

}  // namespace ScanVideo

#endif
