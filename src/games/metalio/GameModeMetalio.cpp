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
#include <inx_gamepad.h>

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
/** The last layout chosen with Rotate, kept across game launches (until power is lost). */
constexpr uint32_t kLandscapeMagic = 0x1A4D5CA9u;
RTC_NOINIT_ATTR uint32_t gLandscapeChoice;

/** Scans per colour change. More gives deeper black and white, fewer gives quicker motion. */
constexpr int kPasses = 5;
constexpr size_t kMaxRomBytes = 4u * 1024 * 1024;
constexpr int64_t kFrameUs = 16743;  // 59.73 Hz
constexpr int64_t kMaxLagUs = 4 * kFrameUs;
constexpr uint32_t kSaveIdleMs = 3000;
constexpr uint32_t kStatsMs = 4000;
constexpr size_t kBluetoothReserve = 16 * 1024;
// Adaptive pacing: behind the Game Boy's clock by more than a frame, rest the scanner 3 ms longer;
// on time, a quarter less (at least 1 ms), every step. The rest falls from its 60 ms cap to a few
// ms in about half a second, so one slow frame does not hold the screen at ~13 scans a second.
constexpr uint32_t kPaceStepMs = 50;
constexpr int kRestUpMs = 3;
constexpr int kRestMaxMs = 60;

// Two layouts, switched with Rotate. Portrait (touch controls), as the normal UI draws it: screen
// x maps to panel row 683 - x, screen y to panel column y. Landscape (for a Bluetooth gamepad): the
// panel's own frame (the normal UI's LandscapeCounterClockwise), screen x = panel column, y = panel
// row, the frame centred and only Exit, Clean and Rotate on screen.
bool gLandscape = false;
int gScreenW = ScanVideo::HEIGHT;  // 684 in portrait, 1216 in landscape
int gScreenH = ScanVideo::WIDTH;   // 1216 in portrait, 684 in landscape

constexpr int kLandLcdX = (ScanVideo::WIDTH - LCD_W) / 2;   // 288, a multiple of 8: whole bytes
constexpr int kLandLcdY = (ScanVideo::HEIGHT - LCD_H) / 2;  // 54
static_assert(kLandLcdX % 8 == 0, "the landscape frame must start on a framebuffer byte");
// The panel's last 12 columns sit under the bezel (INX_STATUS_BAR_BOTTOM_INSET): the right edge here.
constexpr int kLandRight = ScanVideo::WIDTH - 12;
constexpr Box kLandExit = {kLandRight - BUTTON_W - 16, 16, BUTTON_W, BAR_H - 16};
constexpr Box kLandClean = {kLandRight - BUTTON_W - 16, 16 + BAR_H, BUTTON_W, BAR_H - 16};
constexpr Box kLandRotate = {kLandRight - BUTTON_W - 16, 16 + 2 * BAR_H, BUTTON_W, BAR_H - 16};
/** In landscape the keys and touch (only Exit, Clean, Rotate) are read this often, not every frame. */
constexpr uint32_t kLandInputMs = 50;

Box exitButton() { return gLandscape ? kLandExit : buttonExit(gScreenW); }
Box cleanButton() { return gLandscape ? kLandClean : buttonClean(gScreenW); }
Box rotateButton() {
  return gLandscape ? kLandRotate : Box{gScreenW - 3 * BUTTON_W - 32, 8, BUTTON_W, BAR_H - 16};
}

// ---------------------------------------------------------------------------------------------
// Drawing into ScanVideo::target() in screen coordinates.

void setPixel(const int x, const int y, const bool black = true) {
  if (x < 0 || x >= gScreenW || y < 0 || y >= gScreenH) return;
  const int row = gLandscape ? y : ScanVideo::HEIGHT - 1 - x;
  const int column = gLandscape ? x : y;
  uint8_t* byte = ScanVideo::target() + static_cast<size_t>(row) * ScanVideo::ROW_BYTES + column / 8;
  const uint8_t bit = static_cast<uint8_t>(0x80u >> (column % 8));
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
  const Box exit = exitButton();
  frameRect(exit.x, exit.y, exit.w, exit.h);
  textCentered(exit.x + exit.w / 2, exit.y + exit.h / 2, "EXIT", 4);
  const Box clean = cleanButton();
  frameRect(clean.x, clean.y, clean.w, clean.h);
  textCentered(clean.x + clean.w / 2, clean.y + clean.h / 2, "CLEAN", 3);
  const Box rotate = rotateButton();
  frameRect(rotate.x, rotate.y, rotate.w, rotate.h);
  textCentered(rotate.x + rotate.w / 2, rotate.y + rotate.h / 2, "ROTATE", 3);

  if (gLandscape) {  // a gamepad has the controls
    frameRect(kLandLcdX - 4, kLandLcdY - 4, LCD_W + 8, LCD_H + 8, 2);
    return;
  }
  frameRect(lcdX(gScreenW) - 4, LCD_Y - 4, LCD_W + 8, LCD_H + 8, 2);

  const Pad p = dpad(gScreenW, gScreenH);
  frameRect(p.cx - p.arm, p.cy - p.half, p.arm * 2, p.half * 2);
  frameRect(p.cx - p.half, p.cy - p.arm, p.half * 2, p.arm * 2);
  fillRect(p.cx - p.half + 3, p.cy - p.half + 3, p.half * 2 - 6, p.half * 2 - 6, false);
  arrow(p.cx, p.cy - p.arm + 40, 36, 0);
  arrow(p.cx, p.cy + p.arm - 40, 36, 1);
  arrow(p.cx - p.arm + 40, p.cy, 36, 2);
  arrow(p.cx + p.arm - 40, p.cy, 36, 3);

  const Round a = buttonA(gScreenW, gScreenH);
  ring(a.cx, a.cy, a.r);
  textCentered(a.cx, a.cy, "A", 5);
  const Round b = buttonB(gScreenW, gScreenH);
  ring(b.cx, b.cy, b.r);
  textCentered(b.cx, b.cy, "B", 5);
  const Box select = buttonSelect(gScreenW, gScreenH);
  frameRect(select.x, select.y, select.w, select.h);
  textCentered(select.x + select.w / 2, select.y + select.h / 2, "SELECT", 3);
  const Box start = buttonStart(gScreenW, gScreenH);
  frameRect(start.x, start.y, start.w, start.h);
  textCentered(start.x + start.w / 2, start.y + start.h / 2, "START", 3);
}

// ---------------------------------------------------------------------------------------------
// The Game Boy frame: 4x, 2x2 Bayer dither, written a panel row at a time (a screen column in
// portrait, a screen row in landscape).

uint8_t gNibble[2][4];      // portrait: 4 screen rows of one Game Boy pixel (MSB = top), per column parity
uint8_t gNibbleLand[2][4];  // landscape: 4 screen columns of one pixel (MSB = left), per row parity

void buildNibbles() {
  constexpr int kBayer[2][2] = {{0, 2}, {3, 1}};  // [row parity][column parity]
  constexpr int kInk[4] = {0, 1, 3, 4};           // black pixels out of 4, per shade (0 white .. 3 black)
  for (int parity = 0; parity < 2; ++parity) {
    for (int shade = 0; shade < 4; ++shade) {
      uint8_t portrait = 0;
      uint8_t landscape = 0;
      for (int j = 0; j < SCALE; ++j) {
        portrait = static_cast<uint8_t>((portrait << 1) | (kBayer[j & 1][parity] < kInk[shade] ? 1 : 0));
        landscape = static_cast<uint8_t>((landscape << 1) | (kBayer[parity][j & 1] < kInk[shade] ? 1 : 0));
      }
      gNibble[parity][shade] = portrait;
      gNibbleLand[parity][shade] = landscape;
    }
  }
}

void drawFrameLandscape(const uint8_t* lcd) {
  constexpr int kLineBytes = LCD_W / 8;  // 80: one Game Boy row, 4x, in one panel row
  uint8_t line[2][kLineBytes];           // per screen row parity
  for (int gy = 0; gy < GBS_LCD_H; ++gy) {
    const uint8_t* src = lcd + gy * GBS_LCD_ROW_BYTES;
    for (int parity = 0; parity < 2; ++parity) {
      const uint8_t* nib = gNibbleLand[parity];
      for (int gx = 0; gx < GBS_LCD_W; gx += 2) {
        const uint8_t left = nib[(src[gx / 4] >> ((gx % 4) * 2)) & 3];
        const uint8_t right = nib[(src[(gx + 1) / 4] >> (((gx + 1) % 4) * 2)) & 3];
        line[parity][gx / 2] = static_cast<uint8_t>((left << 4) | right);
      }
    }
    for (int i = 0; i < SCALE; ++i) {
      const int row = kLandLcdY + gy * SCALE + i;
      const uint8_t* bytes = line[row & 1];
      uint8_t* dst = ScanVideo::target() + static_cast<size_t>(row) * ScanVideo::ROW_BYTES + kLandLcdX / 8;
      if (std::memcmp(dst, bytes, kLineBytes) != 0) {
        std::memcpy(dst, bytes, kLineBytes);
        ScanVideo::markRows(row, row);
      }
    }
  }
}

void drawFrame(const uint8_t* lcd) {
  if (gLandscape) {
    drawFrameLandscape(lcd);
    return;
  }
  constexpr int kRowBytes = LCD_H / 8;  // 72: the frame's 576 screen rows in one panel row
  uint8_t column[kRowBytes];
  const int x0 = lcdX(gScreenW);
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
  inx::touch::nativeToScreen(gLandscape ? GfxRenderer::LandscapeCounterClockwise : GfxRenderer::Portrait, nativeX,
                             nativeY, nx, ny);
  x = static_cast<int>(nx * gScreenW);
  y = static_cast<int>(ny * gScreenH);
  return true;
}

/** Joypad bits from every finger down (up to two on the Plus); none in landscape. */
uint8_t touchButtons() {
  if (gLandscape) return 0;
  float nativeX[2];
  float nativeY[2];
  const int count = gpio.touchContacts(nativeX, nativeY, 2);
  uint8_t pressed = 0;
  for (int i = 0; i < count; ++i) {
    float nx = 0.0f;
    float ny = 0.0f;
    inx::touch::nativeToScreen(GfxRenderer::Portrait, nativeX[i], nativeY[i], nx, ny);
    pressed |= buttonsAt(static_cast<int>(nx * gScreenW), static_cast<int>(ny * gScreenH), gScreenW, gScreenH);
  }
  return pressed;
}

/**
 * Joypad bits from the Bluetooth gamepad, by position as on a Game Boy: the right face button (and
 * the top one) is A, the bottom one (and the left one) is B.
 */
uint8_t padButtons(const uint32_t pad) {
  uint8_t pressed = 0;
  if (pad & INX_PAD_UP) pressed |= GBS_UP;
  if (pad & INX_PAD_DOWN) pressed |= GBS_DOWN;
  if (pad & INX_PAD_LEFT) pressed |= GBS_LEFT;
  if (pad & INX_PAD_RIGHT) pressed |= GBS_RIGHT;
  if (pad & (INX_PAD_EAST | INX_PAD_NORTH)) pressed |= GBS_A;
  if (pad & (INX_PAD_SOUTH | INX_PAD_WEST)) pressed |= GBS_B;
  if (pad & INX_PAD_SELECT) pressed |= GBS_SELECT;
  if (pad & INX_PAD_START) pressed |= GBS_START;
  return pressed;
}

/** Redraws the screen for a layout. */
void setLayout(const bool landscape) {
  gLandscape = landscape;
  gScreenW = landscape ? ScanVideo::WIDTH : ScanVideo::HEIGHT;
  gScreenH = landscape ? ScanVideo::HEIGHT : ScanVideo::WIDTH;
  std::memset(ScanVideo::target(), 0, static_cast<size_t>(ScanVideo::ROW_BYTES) * ScanVideo::HEIGHT);
  drawControls();
  ScanVideo::markRows(0, ScanVideo::HEIGHT - 1);
}

void logRam(const char* step) {
  INX_SERIAL.printf("[GAMEMODE] %s: internal RAM %u free (largest %u)\n", step,
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

/**
 * Bluetooth for gamepads, before the emulator takes internal RAM (its buffers move to PSRAM when
 * short). It searches in the background for the whole game; a pad in pairing mode connects then.
 */
void startGamepad() {
  constexpr uint32_t kStartMs = 5000;
  logRam("before Bluetooth");
  // Core 0 beside the controller's own task; above the Arduino loop, below Wi-Fi-class tasks.
  if (!inx_gamepad_start(0, 5)) {
    INX_SERIAL.printf("[GAMEMODE] Bluetooth task could not start\n");
    return;
  }
  const uint32_t started = millis();
  while (inx_gamepad_state() == INX_PAD_STATE_STARTING && millis() - started < kStartMs) delay(20);
  INX_SERIAL.printf("[GAMEMODE] Bluetooth %s after %lu ms\n",
                    inx_gamepad_state() == INX_PAD_STATE_STARTING ? "still starting" : "up",
                    static_cast<unsigned long>(millis() - started));
  logRam("after Bluetooth");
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
  startGamepad();

  // Bluetooth needs a few KB more as a pad connects and while it reports: past that, the core's
  // buffers go to PSRAM (slower) rather than leave the controller short.
  if (inx_gamepad_state() != INX_PAD_STATE_OFF) gbs_set_internal_reserve(kBluetoothReserve);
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
  setLayout(gLandscapeChoice == kLandscapeMagic);

  bool cartWritten = false;
  uint32_t lastCartWrite = 0;
  uint32_t statsStart = millis();
  uint32_t statsFrames = 0;
  uint32_t statsEmuUs = 0;
  uint32_t statsInputUs = 0;
  uint32_t statsInputs = 0;
  uint32_t lastInput = 0;
  uint32_t padBefore = 0;
  bool padWasConnected = false;
  uint32_t statsScans = ScanVideo::scans();
  uint64_t statsPrepareUs = ScanVideo::prepareUs();
  uint32_t lastYield = millis();
  int64_t nextFrame = esp_timer_get_time();
  uint32_t lastPace = millis();
  int restMin = 1000;
  int restMax = 0;

  for (;;) {
    // The expander keys and the touch controller are read over I2C: every frame in portrait (the
    // touch controls), every kLandInputMs in landscape (only Exit, Clean and Rotate).
    if (!gLandscape || millis() - lastInput >= kLandInputMs) {
      const int64_t inputStarted = esp_timer_get_time();
      gpio.update();
      statsInputUs += static_cast<uint32_t>(esp_timer_get_time() - inputStarted);
      ++statsInputs;
      lastInput = millis();
      if (gpio.wasPressed(HalGPIO::BTN_POWER)) break;
      int tx = 0;
      int ty = 0;
      if (touchAt(true, tx, ty)) {
        if (inBox(exitButton(), tx, ty, 12)) break;
        if (inBox(cleanButton(), tx, ty, 12)) ScanVideo::clean();
        if (inBox(rotateButton(), tx, ty, 12)) {
          gLandscapeChoice = gLandscape ? 0 : kLandscapeMagic;
          INX_SERIAL.printf("[GAMEMODE] rotate: %s\n", gLandscape ? "portrait" : "landscape");
          setLayout(!gLandscape);
          drawFrame(gbs_lcd());
          ScanVideo::clean();  // a full clearing refresh: the old layout would linger as ghosts
          nextFrame = esp_timer_get_time();
        }
      }
    }
    const uint32_t pad = inx_gamepad_buttons();
    const uint32_t padPressed = pad & ~padBefore;
    padBefore = pad;
    if (padPressed & INX_PAD_SYSTEM) break;  // Home
    if (padPressed & (INX_PAD_L | INX_PAD_R | INX_PAD_ZL | INX_PAD_ZR)) ScanVideo::clean();
    const bool padConnected = inx_gamepad_state() == INX_PAD_STATE_CONNECTED;
    if (padConnected != padWasConnected) {
      padWasConnected = padConnected;
      INX_SERIAL.printf("[GAMEMODE] gamepad %s\n", padConnected ? "connected" : "gone");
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
    buttons |= padButtons(pad);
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
      INX_SERIAL.printf("[GAMEMODE] emu %lu fps (%lu.%lu ms/frame), scans %lu/s (prepare %lu.%lu ms each), rest %d..%d ms, "
                        "%s, input %lu x %lu us\n",
                        static_cast<unsigned long>(statsFrames * 1000 / elapsed),
                        static_cast<unsigned long>(statsFrames ? statsEmuUs / statsFrames / 1000 : 0),
                        static_cast<unsigned long>(statsFrames ? statsEmuUs / statsFrames / 100 % 10 : 0),
                        static_cast<unsigned long>(scans * 1000 / elapsed),
                        static_cast<unsigned long>(scans ? prepareUs / scans / 1000 : 0),
                        static_cast<unsigned long>(scans ? prepareUs / scans / 100 % 10 : 0), restMin, restMax,
                        gLandscape ? "landscape" : "portrait", static_cast<unsigned long>(statsInputs),
                        static_cast<unsigned long>(statsInputs ? statsInputUs / statsInputs : 0));
      restMin = 1000;
      restMax = 0;
      statsStart = millis();
      statsFrames = 0;
      statsEmuUs = 0;
      statsInputUs = 0;
      statsInputs = 0;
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
