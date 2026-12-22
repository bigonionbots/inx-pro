#pragma once

/**
 * @file GameBoyActivity.h
 * @brief Game Boy / Color in the normal UI (Metalio): ROM list, then the game in portrait.
 *
 * Unlike t5s3's game mode (games/GameMode.h), which restarts into a boot that scans the panel
 * itself, this runs as an ordinary screen and shows frames with the panel's fast (DU) refresh:
 * the emulator keeps full speed and the screen shows the latest frame each time the panel is free
 * (a few times a second). The core is the same (games/gb/GbSession.h).
 *
 * Input: the Metalio's touch controller reports one finger, so the on-screen pad gives one control
 * at a time. The side buttons are A (Up) and B (Down), Confirm is START and Back is SELECT, so a
 * direction on the screen and a button can be held together.
 */

#if INX_HAS_GAMES

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "activity/Activity.h"

class GameBoyActivity final : public Activity {
 public:
  GameBoyActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onClose)
      : Activity("GameBoy", renderer, mappedInput), onClose(std::move(onClose)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return playing; }
  bool allowGlobalGestures() override { return !playing; }

 private:
  const std::function<void()> onClose;

  // ROM list
  std::vector<std::string> roms;
  int listTop = 0;
  int rowHeight = 0;
  int rowsPerPage = 1;
  int page = 0;
  int footerY = 0;
  std::string message;  // shown under the list (why a game did not start)

  // Game
  bool playing = false;
  std::string romPath;
  std::string savePath;
  uint8_t* rom = nullptr;
  uint8_t* frameRows = nullptr;  // the scaled frame, 1 bpp packed rows (1 = ink)
  uint8_t lastLcd[144 * 40] = {};
  bool lcdChanged = true;
  int64_t nextFrameUs = 0;
  bool cartWritten = false;
  uint32_t lastCartWriteMs = 0;
  uint32_t statsStartMs = 0;
  uint32_t statsFrames = 0;
  uint32_t statsShown = 0;
  uint32_t statsEmuUs = 0;
  uint32_t statsDrawUs = 0;

  void scanRoms();
  void renderList();
  void listLoop();
  /** Opens a ROM: game mode on the Metalio (a restart), else the in-UI screen below. */
  void play(const std::string& path);

  bool startGame(const std::string& path);
  void stopGame();
  void renderGameScreen();
  void drawFrame();
  uint8_t readButtons() const;
  void gameLoop();
  void writeSave();
};

#endif  // INX_HAS_GAMES
