#pragma once

/**
 * @file GameModeSettings.h
 * @brief Metalio game mode's settings on the card (/.system/gamemode.txt): the starting
 *        orientation, the game chooser's view, and the Bluetooth controllers chosen in its menu.
 *
 * A text file, one setting a line: "orientation=landscape", "view=grid", "sound=speaker" (off,
 * speaker or headphones), "volume=60" (percent), and up to
 * INX_PAD_MAX_ALLOWED lines "pad=98:B6:E8:F8:38:D3 Gamepad". With no pad lines any gamepad in
 * pairing mode may connect.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <cstdint>
#include <string>
#include <vector>

namespace GameModeSettings {

struct Pad {
  uint8_t address[6];
  std::string name;
};

/** Reads the file (defaults if it is missing). */
void load();
/** Writes the file; false if the card would not take it. */
bool save();

bool startLandscape();
void setStartLandscape(bool landscape);

/** The game chooser shows a list (true) or a grid of thumbnails (false). */
bool listView();
void setListView(bool list);

/** Where game sound goes: nowhere, the board's speaker, or the Bluetooth headphones the reader paired. */
enum class Sound : uint8_t { Off, Speaker, Headphones };
Sound sound();
void setSound(Sound sound);
/** Game sound volume, 0-100. */
int volume();
void setVolume(int percent);

const std::vector<Pad>& pads();
/** Remembers a controller (its name updated if it is already there); false if the list is full. */
bool addPad(const uint8_t address[6], const char* name);
void removePad(size_t index);
bool hasPad(const uint8_t address[6]);

/** Tells the gamepad host which controllers may connect (all, if none are chosen). */
void applyToGamepad();

/** "98:B6:E8:F8:38:D3". */
std::string addressText(const uint8_t address[6]);

}  // namespace GameModeSettings

#endif
