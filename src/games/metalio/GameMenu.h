#pragma once

/**
 * @file GameMenu.h
 * @brief Metalio game mode's own menu, drawn on the scanning display (GameScreen.h).
 *
 * Main: Play, Starting orientation, Controllers, Exit to reader. Play opens the game chooser
 * (/Games: a grid of thumbnails, or a list; GameThumbs.h). Controllers lists the chosen
 * controllers (GameModeSettings.h), forgets them, remembers the connected one, or finds pads in
 * pairing mode to choose from. A Bluetooth gamepad (d-pad, A to choose, B back, Select switches the
 * chooser's view, L/R a clearing refresh), the Metalio's keys and touch all work.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <string>

namespace GameMenu {

/**
 * Shows the menu until a game is chosen (its path) or Exit to reader ("" ). Call with ScanVideo
 * running; the orientation is the starting one from GameModeSettings.
 */
std::string run();

}  // namespace GameMenu

#endif
