/**
 * @file GameBoyActivity.cpp
 * @brief Definitions for GameBoyActivity.
 */

#include "GameBoyActivity.h"

#if INX_HAS_GAMES

#include <Arduino.h>
#include <GfxRenderer.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "activity/page/SubPage.h"
#include "games/PanelScanTest.h"
#include "games/metalio/ControllerTest.h"
#include "games/metalio/GameModeMetalio.h"
#include "games/gb/GbSession.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

namespace {

constexpr const char* kRomDirectory = "/Games";
constexpr size_t kMaxRomBytes = 4u * 1024 * 1024;
constexpr int64_t kFrameUs = 16743;  // 59.73 Hz
constexpr int64_t kMaxLagUs = 4 * kFrameUs;
constexpr int kMaxFramesPerLoop = 4;
constexpr uint32_t kSaveIdleMs = 3000;  // write the .sav this long after the game stops writing
constexpr uint32_t kStatsMs = 4000;

// Game screen layout (portrait, 684 x 1216 on the Metalio; positions follow the screen size).
constexpr int kScale = 4;
constexpr int kLcdW = GBS_LCD_W * kScale;  // 640
constexpr int kLcdH = GBS_LCD_H * kScale;  // 576
constexpr int kBarH = 64;
constexpr int kLcdY = 72;  // a multiple of 8: the frame's rows fill whole framebuffer bytes in portrait
constexpr int kFrameBytesPerRow = kLcdW / 8;
constexpr int kExitW = 120;

int lcdX(const GfxRenderer& r) { return (r.getScreenWidth() - kLcdW) / 2; }
int controlsTop() { return kLcdY + kLcdH + 24; }

struct Pad {
  int cx, cy, arm, half, dead;
};
struct Round {
  int cx, cy, r;
};
struct Box {
  int x, y, w, h;
};

Pad dpad(const GfxRenderer& r) {
  const int top = controlsTop();
  const int bottom = r.getScreenHeight() - 90;
  return {r.getScreenWidth() / 4, (top + bottom) / 2, 130, 46, 28};
}
Round buttonA(const GfxRenderer& r) {
  const Pad p = dpad(r);
  return {r.getScreenWidth() - 90, p.cy - 50, 60};
}
Round buttonB(const GfxRenderer& r) {
  const Pad p = dpad(r);
  return {r.getScreenWidth() - 230, p.cy + 40, 60};
}
Box buttonSelect(const GfxRenderer& r) { return {r.getScreenWidth() / 2 - 150, r.getScreenHeight() - 84, 130, 52}; }
Box buttonStart(const GfxRenderer& r) { return {r.getScreenWidth() / 2 + 20, r.getScreenHeight() - 84, 130, 52}; }
Box buttonExit(const GfxRenderer& r) { return {r.getScreenWidth() - kExitW - 8, 8, kExitW, kBarH - 16}; }

bool inBox(const Box& b, const int x, const int y, const int slack = 0) {
  return x >= b.x - slack && x < b.x + b.w + slack && y >= b.y - slack && y < b.y + b.h + slack;
}

/** 16 output pixels (MSB first, 1 = ink) for one LCD byte (4 Game Boy pixels), per dither row. */
EXT_RAM_BSS_ATTR uint16_t pixelLut[2][256];  // PSRAM: a static in internal RAM is held on every boot

void buildLut() {
  constexpr int kBayer[2][2] = {{0, 2}, {3, 1}};
  constexpr int kInk[4] = {0, 1, 3, 4};  // black pixels out of 4, per shade (0 white .. 3 black)
  for (int phase = 0; phase < 2; ++phase) {
    for (int b = 0; b < 256; ++b) {
      uint16_t out = 0;
      for (int o = 0; o < 4 * kScale; ++o) {
        const int shade = (b >> ((o / kScale) * 2)) & 3;
        const bool black = kBayer[phase][o & 1] < kInk[shade];
        out = static_cast<uint16_t>((out << 1) | (black ? 1 : 0));
      }
      pixelLut[phase][b] = out;
    }
  }
}

bool hasRomExtension(const char* name) {
  const char* dot = std::strrchr(name, '.');
  return dot && (strcasecmp(dot, ".gb") == 0 || strcasecmp(dot, ".gbc") == 0);
}

const char* baseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1;
}

std::string savePathFor(const std::string& romPath) {
  std::string path = romPath;
  const size_t dot = path.find_last_of('.');
  const size_t slash = path.find_last_of('/');
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) path.erase(dot);
  return path + ".sav";
}

void textCentered(const GfxRenderer& r, const int font, const int cx, const int cy, const char* text) {
  const int w = r.text.getWidth(font, text);
  r.text.render(font, cx - w / 2, cy - r.text.getLineHeight(font) / 2, text);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// ROM list

void GameBoyActivity::onEnter() {
  Activity::onEnter();
  scanRoms();
  renderList();
}

void GameBoyActivity::onExit() {
  stopGame();
  Activity::onExit();
}

void GameBoyActivity::scanRoms() {
  roms.clear();
  SdIoMutex::Lock lock;
  FsFile dir = SdMan.open(kRomDirectory);
  if (!dir || !dir.isDirectory()) return;
  char name[256];
  for (FsFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
    if (!file.isDirectory()) {
      file.getName(name, sizeof(name));
      if (name[0] != '.' && hasRomExtension(name)) roms.emplace_back(name);
    }
    file.close();
  }
  dir.close();
  std::sort(roms.begin(), roms.end(), [](const std::string& a, const std::string& b) {
    return strcasecmp(a.c_str(), b.c_str()) < 0;
  });
}

void GameBoyActivity::renderList() {
  renderer.clearScreen();
  listTop = SubPage::header(renderer, "Game Boy");
  const int font = systemFontId();
  const int small = systemFontIdForPointSize(8);
  rowHeight = 80;
  footerY = renderer.getScreenHeight() - 70;
  rowsPerPage = std::max(1, (footerY - 100 - listTop) / rowHeight);  // room for the message and test rows
  const int pages = std::max(1, (static_cast<int>(roms.size()) + rowsPerPage - 1) / rowsPerPage);
  page = std::min(page, pages - 1);
  const int screenW = renderer.getScreenWidth();

  if (roms.empty()) {
    renderer.text.render(font, 24, listTop + 30, "No games found.");
    renderer.text.render(small, 24, listTop + 80, "Put .gb or .gbc ROMs in /Games on the card.");
  }
  for (int i = 0; i < rowsPerPage; ++i) {
    const int index = page * rowsPerPage + i;
    if (index >= static_cast<int>(roms.size())) break;
    const int y = listTop + i * rowHeight;
    const std::string shown = renderer.text.truncate(font, roms[index].c_str(), screenW - 48);
    renderer.text.render(font, 24, y + (rowHeight - renderer.text.getLineHeight(font)) / 2, shown.c_str());
    renderer.line.render(20, y + rowHeight - 1, screenW - 20, y + rowHeight - 1, true, LineRender::Style::Dotted);
  }
  if (pages > 1) {
    char label[24];
    std::snprintf(label, sizeof(label), "%d / %d", page + 1, pages);
    textCentered(renderer, font, screenW / 2, footerY + 30, label);
    textCentered(renderer, font, 80, footerY + 30, "< Prev");
    textCentered(renderer, font, screenW - 80, footerY + 30, "Next >");
  }
  if (!message.empty()) renderer.text.render(small, 24, footerY - 30, message.c_str());
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  renderer.line.render(20, footerY - 90, screenW - 20, footerY - 90, true);
  renderer.text.render(small, 24, footerY - 76, "Bluetooth controller test (restarts the device, about 1 min)");
#endif
  mappedInput.mapLabels("\xC2\xAB Back", "Play", "Prev", "Next");
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

void GameBoyActivity::listLoop() {
  if (SubPage::closeInput(renderer, mappedInput, onClose)) return;
  const int pages = std::max(1, (static_cast<int>(roms.size()) + rowsPerPage - 1) / rowsPerPage);
  float nx = 0.0f;
  float ny = 0.0f;
  if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * renderer.getScreenWidth());
    const int y = static_cast<int>(ny * renderer.getScreenHeight());
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    if (y >= footerY - 90 && y < footerY - 40) ControllerTest::launch();
#endif
    if (y >= footerY && pages > 1) {
      if (x < renderer.getScreenWidth() / 3) page = (page + pages - 1) % pages;
      if (x > renderer.getScreenWidth() * 2 / 3) page = (page + 1) % pages;
      renderList();
      return;
    }
    if (y >= listTop && y < listTop + rowsPerPage * rowHeight) {
      const int index = page * rowsPerPage + (y - listTop) / rowHeight;
      if (index < static_cast<int>(roms.size())) {
        play(std::string(kRomDirectory) + "/" + roms[index]);
      }
    }
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up) && pages > 1) {
    page = (page + pages - 1) % pages;
    renderList();
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Down) && pages > 1) {
    page = (page + 1) % pages;
    renderList();
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) && !roms.empty()) {
    play(std::string(kRomDirectory) + "/" + roms[page * rowsPerPage]);
  }
}

void GameBoyActivity::play(const std::string& path) {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  GameModeMetalio::launch(path.c_str());  // restarts into game mode, which drives the panel itself
#else
  if (!startGame(path)) renderList();
#endif
}

// ---------------------------------------------------------------------------------------------
// Game (in the normal UI)

bool GameBoyActivity::startGame(const std::string& path) {
  message.clear();
  size_t length = 0;
  {
    SdIoMutex::Lock lock;
    FsFile file = SdMan.open(path.c_str(), O_RDONLY);
    if (!file) {
      message = "Could not open the ROM.";
      return false;
    }
    length = static_cast<size_t>(file.fileSize());
    if (length < 0x150 || length > kMaxRomBytes) {
      file.close();
      message = "ROM size not supported (up to 4 MB).";
      return false;
    }
    rom = static_cast<uint8_t*>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size_t done = 0;
    while (rom && done < length) {
      const int got = file.read(rom + done, std::min<size_t>(32 * 1024, length - done));
      if (got <= 0) break;
      done += static_cast<size_t>(got);
    }
    file.close();
    if (!rom || done != length) {
      free(rom);
      rom = nullptr;
      message = "Could not read the ROM.";
      return false;
    }
  }
  frameRows = static_cast<uint8_t*>(
      heap_caps_malloc(static_cast<size_t>(kFrameBytesPerRow) * kLcdH, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!frameRows || !gbs_open(rom, length, false)) {
    free(frameRows);
    frameRows = nullptr;
    free(rom);
    rom = nullptr;
    message = "The emulator rejected this ROM (see the log).";
    return false;
  }
  romPath = path;
  savePath = savePathFor(path);
  size_t ramSize = 0;
  uint8_t* ram = gbs_cart_ram(&ramSize);
  if (ram && gbs_has_battery()) {
    SdIoMutex::Lock lock;
    FsFile file = SdMan.open(savePath.c_str(), O_RDONLY);
    if (file) {
      if (static_cast<size_t>(file.fileSize()) >= ramSize) file.read(ram, ramSize);
      file.close();
      INX_SERIAL.printf("[GAMEBOY] loaded %s\n", savePath.c_str());
    }
  }
  buildLut();
  playing = true;
  cartWritten = false;
  lcdChanged = true;
  std::memset(lastLcd, 0xFF, sizeof(lastLcd));
  nextFrameUs = esp_timer_get_time();
  statsStartMs = millis();
  statsFrames = statsShown = statsEmuUs = statsDrawUs = 0;
  INX_SERIAL.printf("[GAMEBOY] %s: %s, %u KB, internal RAM free %u (largest %u)\n", baseName(path),
                    gbs_is_color() ? "Game Boy Color" : "Game Boy", static_cast<unsigned>(length / 1024),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
  renderGameScreen();
  return true;
}

void GameBoyActivity::stopGame() {
  if (!playing) return;
  writeSave();
  playing = false;
  gbs_close();
  free(rom);
  rom = nullptr;
  free(frameRows);
  frameRows = nullptr;
}

void GameBoyActivity::writeSave() {
  if (!cartWritten) return;
  cartWritten = false;
  size_t size = 0;
  const uint8_t* ram = gbs_cart_ram(&size);
  if (!ram || !gbs_has_battery()) return;
  SdIoMutex::Lock lock;
  const std::string temp = savePath + ".tmp";
  FsFile file = SdMan.open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  const bool ok = file.write(ram, size) == size;
  file.close();
  if (!ok) {
    SdMan.remove(temp.c_str());
    return;
  }
  SdMan.remove(savePath.c_str());
  SdMan.rename(temp.c_str(), savePath.c_str());
  INX_SERIAL.printf("[GAMEBOY] saved %s\n", savePath.c_str());
}

void GameBoyActivity::renderGameScreen() {
  renderer.clearScreen();
  const int font = systemFontId();
  const int screenW = renderer.getScreenWidth();
  const std::string title = renderer.text.truncate(font, baseName(romPath), screenW - kExitW - 40);
  renderer.text.render(font, 16, (kBarH - renderer.text.getLineHeight(font)) / 2, title.c_str());
  const Box exit = buttonExit(renderer);
  renderer.rectangle.render(exit.x, exit.y, exit.w, exit.h, true, true);
  textCentered(renderer, font, exit.x + exit.w / 2, exit.y + exit.h / 2, "Exit");

  renderer.rectangle.render(lcdX(renderer) - 3, kLcdY - 3, kLcdW + 6, kLcdH + 6, true);

  const Pad p = dpad(renderer);
  renderer.rectangle.render(p.cx - p.arm, p.cy - p.half, p.arm * 2, p.half * 2, true, true);
  renderer.rectangle.render(p.cx - p.half, p.cy - p.arm, p.half * 2, p.arm * 2, true, true);
  renderer.rectangle.fill(p.cx - p.half + 2, p.cy - p.half + 2, p.half * 2 - 4, p.half * 2 - 4, false);
  textCentered(renderer, font, p.cx, p.cy - p.arm + 30, "^");
  textCentered(renderer, font, p.cx, p.cy + p.arm - 30, "v");
  textCentered(renderer, font, p.cx - p.arm + 26, p.cy, "<");
  textCentered(renderer, font, p.cx + p.arm - 26, p.cy, ">");

  for (const auto& [b, label] : {std::pair<Round, const char*>{buttonA(renderer), "A"}, {buttonB(renderer), "B"}}) {
    renderer.circle.render(b.cx, b.cy, b.r, true);
    renderer.circle.render(b.cx, b.cy, b.r - 1, true);
    textCentered(renderer, font, b.cx, b.cy, label);
  }
  const int small = systemFontIdForPointSize(8);
  for (const auto& [b, label] : {std::pair<Box, const char*>{buttonSelect(renderer), "SELECT"},
                                 {buttonStart(renderer), "START"}}) {
    renderer.rectangle.render(b.x, b.y, b.w, b.h, true, true);
    textCentered(renderer, small, b.x + b.w / 2, b.y + b.h / 2, label);
  }
  renderer.text.render(small, 16, controlsTop() - 18, "Side buttons: A (up) and B (down). Confirm: START, Back: SELECT");
  drawFrame();
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}

void GameBoyActivity::drawFrame() {
  const int64_t started = esp_timer_get_time();
  const uint8_t* lcd = gbs_lcd();
  for (int gy = 0; gy < GBS_LCD_H; ++gy) {
    const uint8_t* src = lcd + gy * GBS_LCD_ROW_BYTES;
    for (int sub = 0; sub < kScale; ++sub) {
      const uint16_t* lut = pixelLut[sub & 1];
      uint8_t* out = frameRows + static_cast<size_t>(gy * kScale + sub) * kFrameBytesPerRow;
      for (int b = 0; b < GBS_LCD_ROW_BYTES; ++b) {
        const uint16_t bits = lut[src[b]];
        out[b * 2] = static_cast<uint8_t>(bits >> 8);
        out[b * 2 + 1] = static_cast<uint8_t>(bits);
      }
    }
  }
  renderer.drawPackedRows1bpp(lcdX(renderer), kLcdY, kLcdW, kLcdH, frameRows, kFrameBytesPerRow);
  statsDrawUs += static_cast<uint32_t>(esp_timer_get_time() - started);
}

uint8_t GameBoyActivity::readButtons() const {
  uint8_t pressed = 0;
  if (mappedInput.isPressed(MappedInputManager::Button::Up)) pressed |= GBS_A;
  if (mappedInput.isPressed(MappedInputManager::Button::Down)) pressed |= GBS_B;
  if (mappedInput.isPressed(MappedInputManager::Button::Confirm)) pressed |= GBS_START;
  if (mappedInput.isPressed(MappedInputManager::Button::Back)) pressed |= GBS_SELECT;

  float nx = 0.0f;
  float ny = 0.0f;
  if (!mappedInput.isTouchHeldInScreen(renderer, nx, ny)) return pressed;
  const int x = static_cast<int>(nx * renderer.getScreenWidth());
  const int y = static_cast<int>(ny * renderer.getScreenHeight());
  if (y < controlsTop()) return pressed;

  const Pad p = dpad(renderer);
  const int dx = x - p.cx;
  const int dy = y - p.cy;
  if (x < renderer.getScreenWidth() / 2 - 40 && std::abs(dx) <= p.arm + 40 && std::abs(dy) <= p.arm + 40) {
    // 8-way: a touch off an axis by more than ~22 degrees presses both directions.
    if (dx * dx + dy * dy < p.dead * p.dead) return pressed;
    const float angle = std::atan2(static_cast<float>(-dy), static_cast<float>(dx)) * 180.0f / 3.14159265f;
    const float a = angle < 0 ? angle + 360.0f : angle;
    if (a < 67.5f || a >= 292.5f) pressed |= GBS_RIGHT;
    if (a >= 22.5f && a < 157.5f) pressed |= GBS_UP;
    if (a >= 112.5f && a < 247.5f) pressed |= GBS_LEFT;
    if (a >= 202.5f && a < 337.5f) pressed |= GBS_DOWN;
    return pressed;
  }
  if (inBox(buttonSelect(renderer), x, y, 16)) return pressed | GBS_SELECT;
  if (inBox(buttonStart(renderer), x, y, 16)) return pressed | GBS_START;
  const Round a = buttonA(renderer);
  const Round b = buttonB(renderer);
  const int da = (x - a.cx) * (x - a.cx) + (y - a.cy) * (y - a.cy);
  const int db = (x - b.cx) * (x - b.cx) + (y - b.cy) * (y - b.cy);
  const int reach = a.r + 50;
  if (std::min(da, db) < reach * reach) pressed |= da <= db ? GBS_A : GBS_B;
  return pressed;
}

void GameBoyActivity::gameLoop() {
  float nx = 0.0f;
  float ny = 0.0f;
  if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * renderer.getScreenWidth());
    const int y = static_cast<int>(ny * renderer.getScreenHeight());
    if (inBox(buttonExit(renderer), x, y, 12)) {
      stopGame();
      renderList();
      return;
    }
  }

  // Emulate at full speed: catch up on the frames real time owes, a few per pass at most.
  const uint8_t buttons = readButtons();
  int64_t now = esp_timer_get_time();
  if (now - nextFrameUs > kMaxLagUs) nextFrameUs = now - kMaxLagUs;
  for (int ran = 0; ran < kMaxFramesPerLoop && now >= nextFrameUs; ++ran) {
    gbs_set_buttons(buttons);
    const int64_t started = esp_timer_get_time();
    gbs_run_frame();
    now = esp_timer_get_time();
    statsEmuUs += static_cast<uint32_t>(now - started);
    nextFrameUs += kFrameUs;
    ++statsFrames;
  }
  const uint8_t* lcd = gbs_lcd();
  if (std::memcmp(lcd, lastLcd, sizeof(lastLcd)) != 0) {
    std::memcpy(lastLcd, lcd, sizeof(lastLcd));
    lcdChanged = true;
  }

  // Show the newest frame whenever the panel is free (a fast refresh takes ~0.2 s).
  if (lcdChanged && !renderer.isRefreshBusy()) {
    // The display swaps its two buffers after each refresh: the one drawn into next still holds an
    // older screen (at first the ROM list). Start from what is on the panel, then draw the frame.
    renderer.syncWriteBufferFromActive();
    drawFrame();
    renderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
    lcdChanged = false;
    ++statsShown;
  }

  if (gbs_take_cart_ram_written()) {
    cartWritten = true;
    lastCartWriteMs = millis();
  }
  if (cartWritten && millis() - lastCartWriteMs >= kSaveIdleMs) writeSave();

  const uint32_t elapsed = millis() - statsStartMs;
  if (elapsed >= kStatsMs) {
    INX_SERIAL.printf("[GAMEBOY] emu %lu fps (%lu ms/frame), shown %lu.%lu fps, draw %lu ms\n",
                      static_cast<unsigned long>(statsFrames * 1000 / elapsed),
                      static_cast<unsigned long>(statsFrames ? statsEmuUs / statsFrames / 1000 : 0),
                      static_cast<unsigned long>(statsShown * 1000 / elapsed),
                      static_cast<unsigned long>(statsShown * 10000 / elapsed % 10),
                      static_cast<unsigned long>(statsShown ? statsDrawUs / statsShown / 1000 : 0));
    statsStartMs = millis();
    statsFrames = statsShown = statsEmuUs = statsDrawUs = 0;
  }
}

void GameBoyActivity::loop() {
  if (playing) {
    gameLoop();
  } else {
    listLoop();
  }
}

#endif  // INX_HAS_GAMES
