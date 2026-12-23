#pragma once

/**
 * @file GameThumbs.h
 * @brief Metalio game mode: a game's thumbnail, the picture beside its ROM with the same name
 *        (.png first, then .jpg, .jpeg, .bmp), scaled to fit a box and dithered to black and white.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <cstdint>
#include <string>

namespace GameThumbs {

/** A 1-bit picture: MSB = leftmost pixel, 1 = black. bits is in PSRAM, owned by the cache. */
struct Thumb {
  int width = 0;
  int height = 0;
  int rowBytes = 0;
  uint8_t* bits = nullptr;
};

/** The picture for a ROM, or "" if there is none. */
std::string pathFor(const std::string& romPath);

/**
 * The thumbnail for a ROM, at most boxW x boxH, decoded on first use and kept. Returns nullptr if
 * there is no picture or it would not decode (remembered too, so it is tried once).
 */
const Thumb* get(const std::string& romPath, int boxW, int boxH);

/** Whether get() has already been answered for this ROM at this size (no decode needed). */
bool ready(const std::string& romPath, int boxW, int boxH);

/** Frees every thumbnail (before a game, or when the box size changes). */
void clear();

}  // namespace GameThumbs

#endif
