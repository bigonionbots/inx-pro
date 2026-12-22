/**
 * @file GameModeMetalio.cpp
 * @brief Definitions for GameModeMetalio (see the header).
 */

#include "GameModeMetalio.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "ScanVideo.h"
#include "games/GameBoyControls.h"
#include "games/gb/GbSession.h"
#include "system/TouchOrientation.h"

extern HalGPIO gpio;

namespace GameModeMetalio {

namespace {

using namespace GameBoyControls;

constexpr uint32_t kMagic = 0x6A3EB0A7u;
struct LaunchRecord {
  uint32_t magic;
  char path[256];
};
RTC_NOINIT_ATTR LaunchRecord gLaunch;

/** Scans per colour change. More gives deeper black and white, fewer gives quicker motion. */
constexpr int kPasses = 5;
constexpr size_t kMaxRomBytes = 4u * 1024 * 1024;
constexpr int64_t kFrameUs = 16743;  // 59.73 Hz
constexpr int64_t kMaxLagUs = 4 * kFrameUs;
constexpr uint32_t kSaveIdleMs = 3000;
constexpr uint32_t kStatsMs = 4000;
// Adaptive pacing: behind the Game Boy's clock by more than a frame, rest the scanner 3 ms longer;
// on time, a quarter less (at least 1 ms), every step. The rest falls from its 60 ms cap to a few
// ms in about half a second, so one slow frame does not hold the screen at ~13 scans a second.
constexpr uint32_t kPaceStepMs = 50;
constexpr int kRestUpMs = 3;
constexpr int kRestMaxMs = 60;

// The screen in portrait, as the normal UI draws it: screen x maps to panel row 683 - x, screen y
// to panel column y.
constexpr int kScreenW = ScanVideo::HEIGHT;  // 684
constexpr int kScreenH = ScanVideo::WIDTH;   // 1216

// ---------------------------------------------------------------------------------------------
// Drawing into ScanVideo::target() in screen coordinates.

void setPixel(const int x, const int y, const bool black = true) {
  if (x < 0 || x >= kScreenW || y < 0 || y >= kScreenH) return;
  uint8_t* byte = ScanVideo::target() + static_cast<size_t>(ScanVideo::HEIGHT - 1 - x) * ScanVideo::ROW_BYTES + y / 8;
  const uint8_t bit = static_cast<uint8_t>(0x80u >> (y % 8));
  *byte = black ? (*byte | bit) : (*byte & static_cast<uint8_t>(~bit));
}

void fillRect(const int x, const int y, const int w, const int h, const bool black = true) {
  for (int i = x; i < x + w; ++i) {
    for (int j = y; j < y + h; ++j) setPixel(i, j, black);
  }
}

void frameRect(const int x, const int y, const int w, const int h, const int t = 3) {
  fillRect(x, y, w, t);
  fillRect(x, y + h - t, w, t);
  fillRect(x, y, t, h);
  fillRect(x + w - t, y, t, h);
}

void ring(const int cx, const int cy, const int r, const int t = 3) {
  for (int y = -r; y <= r; ++y) {
    for (int x = -r; x <= r; ++x) {
      const int d = x * x + y * y;
      if (d <= r * r && d >= (r - t) * (r - t)) setPixel(cx + x, cy + y);
    }
  }
}

/** A filled triangle pointing up/down/left/right, centred on (cx, cy). */
void arrow(const int cx, const int cy, const int size, const int dir) {
  for (int i = 0; i < size; ++i) {
    const int half = i / 2;
    for (int j = -half; j <= half; ++j) {
      switch (dir) {
        case 0: setPixel(cx + j, cy - size / 2 + i); break;  // up
        case 1: setPixel(cx + j, cy + size / 2 - i); break;  // down
        case 2: setPixel(cx - size / 2 + i, cy + j); break;  // left
        default: setPixel(cx + size / 2 - i, cy + j); break;  // right
      }
    }
  }
}

// A 5x7 font with only the letters the screen uses (rows top to bottom, bit 4 = left column).
struct Glyph {
  char c;
  uint8_t rows[7];
};
constexpr Glyph kFont[] = {
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}}, {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}}, {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}}, {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}}, {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
};

int textWidth(const char* s, const int scale) { return static_cast<int>(std::strlen(s)) * 6 * scale - scale; }

void text(int x, const int y, const char* s, const int scale) {
  for (; *s; ++s, x += 6 * scale) {
    const Glyph* g = nullptr;
    for (const Glyph& candidate : kFont) {
      if (candidate.c == *s) g = &candidate;
    }
    if (!g) continue;
    for (int row = 0; row < 7; ++row) {
      for (int col = 0; col < 5; ++col) {
        if (g->rows[row] & (0x10 >> col)) fillRect(x + col * scale, y + row * scale, scale, scale);
      }
    }
  }
}

void textCentered(const int cx, const int cy, const char* s, const int scale) {
  text(cx - textWidth(s, scale) / 2, cy - 7 * scale / 2, s, scale);
}

void drawControls() {
  const Box exit = buttonExit(kScreenW);
  frameRect(exit.x, exit.y, exit.w, exit.h);
  textCentered(exit.x + exit.w / 2, exit.y + exit.h / 2, "EXIT", 4);
  const Box clean = buttonClean(kScreenW);
  frameRect(clean.x, clean.y, clean.w, clean.h);
  textCentered(clean.x + clean.w / 2, clean.y + clean.h / 2, "CLEAN", 3);

  frameRect(lcdX(kScreenW) - 4, LCD_Y - 4, LCD_W + 8, LCD_H + 8, 2);

  const Pad p = dpad(kScreenW, kScreenH);
  frameRect(p.cx - p.arm, p.cy - p.half, p.arm * 2, p.half * 2);
  frameRect(p.cx - p.half, p.cy - p.arm, p.half * 2, p.arm * 2);
  fillRect(p.cx - p.half + 3, p.cy - p.half + 3, p.half * 2 - 6, p.half * 2 - 6, false);
  arrow(p.cx, p.cy - p.arm + 40, 36, 0);
  arrow(p.cx, p.cy + p.arm - 40, 36, 1);
  arrow(p.cx - p.arm + 40, p.cy, 36, 2);
  arrow(p.cx + p.arm - 40, p.cy, 36, 3);

  const Round a = buttonA(kScreenW, kScreenH);
  ring(a.cx, a.cy, a.r);
  textCentered(a.cx, a.cy, "A", 5);
  const Round b = buttonB(kScreenW, kScreenH);
  ring(b.cx, b.cy, b.r);
  textCentered(b.cx, b.cy, "B", 5);
  const Box select = buttonSelect(kScreenW, kScreenH);
  frameRect(select.x, select.y, select.w, select.h);
  textCentered(select.x + select.w / 2, select.y + select.h / 2, "SELECT", 3);
  const Box start = buttonStart(kScreenW, kScreenH);
  frameRect(start.x, start.y, start.w, start.h);
  textCentered(start.x + start.w / 2, start.y + start.h / 2, "START", 3);
}

// ---------------------------------------------------------------------------------------------
// The Game Boy frame: 4x, 2x2 Bayer dither, written a panel row (a screen column) at a time.

uint8_t gNibble[2][4];  // 4 screen rows of one Game Boy pixel (MSB = top), per screen column parity

void buildNibbles() {
  constexpr int kBayer[2][2] = {{0, 2}, {3, 1}};
  constexpr int kInk[4] = {0, 1, 3, 4};  // black pixels out of 4, per shade (0 white .. 3 black)
  for (int xp = 0; xp < 2; ++xp) {
    for (int shade = 0; shade < 4; ++shade) {
      uint8_t n = 0;
      for (int j = 0; j < SCALE; ++j) n = static_cast<uint8_t>((n << 1) | (kBayer[j & 1][xp] < kInk[shade] ? 1 : 0));
      gNibble[xp][shade] = n;
    }
  }
}

void drawFrame(const uint8_t* lcd) {
  constexpr int kRowBytes = LCD_H / 8;  // 72: the frame's 576 screen rows in one panel row
  uint8_t column[kRowBytes];
  const int x0 = lcdX(kScreenW);
  for (int gx = 0; gx < GBS_LCD_W; ++gx) {
    const int shift = (gx % 4) * 2;
    const uint8_t* src = lcd + gx / 4;
    for (int i = 0; i < SCALE; ++i) {
      const int x = x0 + gx * SCALE + i;
      const uint8_t* nib = gNibble[x & 1];
      for (int gy = 0; gy < GBS_LCD_H; gy += 2) {
        const uint8_t top = nib[(src[gy * GBS_LCD_ROW_BYTES] >> shift) & 3];
        const uint8_t bottom = nib[(src[(gy + 1) * GBS_LCD_ROW_BYTES] >> shift) & 3];
        column[gy / 2] = static_cast<uint8_t>((top << 4) | bottom);
      }
      const int row = ScanVideo::HEIGHT - 1 - x;
      uint8_t* dst = ScanVideo::target() + static_cast<size_t>(row) * ScanVideo::ROW_BYTES + LCD_Y / 8;
      if (std::memcmp(dst, column, kRowBytes) != 0) {
        std::memcpy(dst, column, kRowBytes);
        ScanVideo::markRows(row, row);
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------

std::string savePathFor(const std::string& romPath) {
  std::string path = romPath;
  const size_t dot = path.find_last_of('.');
  const size_t slash = path.find_last_of('/');
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) path.erase(dot);
  return path + ".sav";
}

uint8_t* loadRom(const char* path, size_t* size) {
  FsFile file = SdMan.open(path, O_RDONLY);
  if (!file) return nullptr;
  const size_t length = static_cast<size_t>(file.fileSize());
  if (length < 0x150 || length > kMaxRomBytes) {
    file.close();
    return nullptr;
  }
  auto* rom = static_cast<uint8_t*>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  size_t done = 0;
  while (rom && done < length) {
    const int got = file.read(rom + done, std::min<size_t>(32 * 1024, length - done));
    if (got <= 0) break;
    done += static_cast<size_t>(got);
  }
  file.close();
  if (!rom || done != length) {
    free(rom);
    return nullptr;
  }
  *size = length;
  return rom;
}

void loadSave(const std::string& path) {
  size_t size = 0;
  uint8_t* ram = gbs_cart_ram(&size);
  if (!ram || !gbs_has_battery()) return;
  FsFile file = SdMan.open(path.c_str(), O_RDONLY);
  if (!file) return;
  if (static_cast<size_t>(file.fileSize()) >= size) file.read(ram, size);
  file.close();
  INX_SERIAL.printf("[GAMEMODE] loaded %s\n", path.c_str());
}

void writeSave(const std::string& path) {
  size_t size = 0;
  const uint8_t* ram = gbs_cart_ram(&size);
  if (!ram || !gbs_has_battery()) return;
  const std::string temp = path + ".tmp";
  FsFile file = SdMan.open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  const bool ok = file.write(ram, size) == size;
  file.close();
  if (!ok) {
    SdMan.remove(temp.c_str());
    return;
  }
  SdMan.remove(path.c_str());
  SdMan.rename(temp.c_str(), path.c_str());
  INX_SERIAL.printf("[GAMEMODE] saved %s\n", path.c_str());
}

/** Touch position in screen pixels; false when no finger is down. */
bool touchAt(const bool pressEdge, int& x, int& y) {
  float nativeX = 0.0f;
  float nativeY = 0.0f;
  const bool down = pressEdge ? gpio.wasTouchPressedAt(nativeX, nativeY) : gpio.isTouchHeldAt(nativeX, nativeY);
  if (!down) return false;
  float nx = 0.0f;
  float ny = 0.0f;
  inx::touch::nativeToScreen(GfxRenderer::Portrait, nativeX, nativeY, nx, ny);
  x = static_cast<int>(nx * kScreenW);
  y = static_cast<int>(ny * kScreenH);
  return true;
}

/** Joypad bits from every finger down (up to two on the Plus). */
uint8_t touchButtons() {
  float nativeX[2];
  float nativeY[2];
  const int count = gpio.touchContacts(nativeX, nativeY, 2);
  uint8_t pressed = 0;
  for (int i = 0; i < count; ++i) {
    float nx = 0.0f;
    float ny = 0.0f;
    inx::touch::nativeToScreen(GfxRenderer::Portrait, nativeX[i], nativeY[i], nx, ny);
    pressed |= buttonsAt(static_cast<int>(nx * kScreenW), static_cast<int>(ny * kScreenH), kScreenW, kScreenH);
  }
  return pressed;
}

[[noreturn]] void leave(const char* why) {
  INX_SERIAL.printf("[GAMEMODE] leaving: %s\n", why);
  ScanVideo::stop();
  delay(200);
  esp_restart();
}

}  // namespace

bool pending() { return gLaunch.magic == kMagic; }

void launch(const char* romPath) {
  std::snprintf(gLaunch.path, sizeof(gLaunch.path), "%s", romPath);
  gLaunch.magic = kMagic;
  esp_restart();
}

void run() {
  gLaunch.magic = 0;  // a crash from here on boots back into the normal UI
  const std::string romPath(gLaunch.path, strnlen(gLaunch.path, sizeof(gLaunch.path)));
  INX_SERIAL.printf("[GAMEMODE] %s\n", romPath.c_str());

  ScanVideo::panelUp();
  if (!ScanVideo::begin(kPasses)) leave("no memory for the scan buffers");

  size_t romSize = 0;
  uint8_t* rom = loadRom(romPath.c_str(), &romSize);
  if (!rom) leave("could not read the ROM");
  if (!gbs_open(rom, romSize, false)) leave("the core rejected the ROM");
  const std::string save = savePathFor(romPath);
  loadSave(save);
  INX_SERIAL.printf("[GAMEMODE] %s, %u KB, %d scans per change, internal RAM free %u (largest %u)\n",
                    gbs_is_color() ? "Game Boy Color" : "Game Boy", static_cast<unsigned>(romSize / 1024), kPasses,
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));

  buildNibbles();
  drawControls();
  ScanVideo::markRows(0, ScanVideo::HEIGHT - 1);

  bool cartWritten = false;
  uint32_t lastCartWrite = 0;
  uint32_t statsStart = millis();
  uint32_t statsFrames = 0;
  uint32_t statsEmuUs = 0;
  uint32_t statsScans = ScanVideo::scans();
  uint64_t statsPrepareUs = ScanVideo::prepareUs();
  uint32_t lastYield = millis();
  int64_t nextFrame = esp_timer_get_time();
  uint32_t lastPace = millis();
  int restMin = 1000;
  int restMax = 0;

  for (;;) {
    gpio.update();
    int tx = 0;
    int ty = 0;
    if (gpio.wasPressed(HalGPIO::BTN_POWER)) break;
    if (touchAt(true, tx, ty)) {
      if (inBox(buttonExit(kScreenW), tx, ty, 12)) break;
      if (inBox(buttonClean(kScreenW), tx, ty, 12)) ScanVideo::clean();
    }

    int64_t now = esp_timer_get_time();
    if (now < nextFrame) {  // ahead of the Game Boy's clock: sleep (also feeds the idle task)
      if (millis() - lastPace >= kPaceStepMs) {
        const int rest = ScanVideo::restMs();
        ScanVideo::setRestMs(rest - std::max(1, rest / 4));
        lastPace = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(std::max<int64_t>(1, (nextFrame - now) / 1000)));
      lastYield = millis();
      continue;
    }
    if (now - nextFrame > kMaxLagUs) nextFrame = now - kMaxLagUs;

    uint8_t buttons = 0;
    if (gpio.isPressed(HalGPIO::BTN_UP)) buttons |= GBS_A;
    if (gpio.isPressed(HalGPIO::BTN_DOWN)) buttons |= GBS_B;
    if (gpio.isPressed(HalGPIO::BTN_CONFIRM)) buttons |= GBS_START;
    if (gpio.isPressed(HalGPIO::BTN_BACK)) buttons |= GBS_SELECT;
    buttons |= touchButtons();
    gbs_set_buttons(buttons);

    const int64_t started = esp_timer_get_time();
    gbs_run_frame();
    statsEmuUs += static_cast<uint32_t>(esp_timer_get_time() - started);
    nextFrame += kFrameUs;
    ++statsFrames;
    if (esp_timer_get_time() - nextFrame > kFrameUs && millis() - lastPace >= kPaceStepMs) {
      ScanVideo::setRestMs(std::min(kRestMaxMs, ScanVideo::restMs() + kRestUpMs));
      lastPace = millis();
    }
    restMin = std::min(restMin, ScanVideo::restMs());
    restMax = std::max(restMax, ScanVideo::restMs());
    drawFrame(gbs_lcd());

    if (gbs_take_cart_ram_written()) {
      cartWritten = true;
      lastCartWrite = millis();
    }
    if (cartWritten && millis() - lastCartWrite >= kSaveIdleMs) {
      writeSave(save);
      cartWritten = false;
    }

    const uint32_t elapsed = millis() - statsStart;
    if (elapsed >= kStatsMs) {
      const uint32_t scans = ScanVideo::scans() - statsScans;
      const uint64_t prepareUs = ScanVideo::prepareUs() - statsPrepareUs;
      INX_SERIAL.printf("[GAMEMODE] emu %lu fps (%lu.%lu ms/frame), scans %lu/s (prepare %lu.%lu ms each), rest %d..%d ms\n",
                        static_cast<unsigned long>(statsFrames * 1000 / elapsed),
                        static_cast<unsigned long>(statsFrames ? statsEmuUs / statsFrames / 1000 : 0),
                        static_cast<unsigned long>(statsFrames ? statsEmuUs / statsFrames / 100 % 10 : 0),
                        static_cast<unsigned long>(scans * 1000 / elapsed),
                        static_cast<unsigned long>(scans ? prepareUs / scans / 1000 : 0),
                        static_cast<unsigned long>(scans ? prepareUs / scans / 100 % 10 : 0), restMin, restMax);
      restMin = 1000;
      restMax = 0;
      statsStart = millis();
      statsFrames = 0;
      statsEmuUs = 0;
      statsScans = ScanVideo::scans();
      statsPrepareUs = ScanVideo::prepareUs();
    }
    if (millis() - lastYield >= 50) {  // behind for a while: still let the idle task run
      vTaskDelay(1);
      lastYield = millis();
    }
  }

  if (cartWritten) writeSave(save);
  gbs_close();
  leave("exit");
}

}  // namespace GameModeMetalio

#endif
