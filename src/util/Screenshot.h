/**
 * @file Screenshot.h
 * @brief What the screen shows, as a 1-bit BMP: saved to the card or streamed (web dashboard).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>

class GfxRenderer;

/**
 * The renderer's framebuffer read back in screen coordinates (its rotation applied), as you see it:
 * black and white. Greys are an overlay the panel adds on the last black-and-white frame and are not
 * in the framebuffer, so a picture shows its dithered black-and-white base.
 */
namespace Screenshot {

/** BMP header plus rows: the size of the image `write()` produces for the current screen. */
uint32_t size(const GfxRenderer& renderer);

/**
 * Produces the BMP in pieces (the header, then one row at a time, bottom row first as BMP stores
 * them); `sink` gets each and returns false to stop. False if a piece was refused.
 */
bool write(const GfxRenderer& renderer, const std::function<bool(const uint8_t* data, size_t length)>& sink);

/**
 * Saves it to /screenshots/shot-<stamp>.bmp: `stamp` as "YYYYMMDD-HHMMSS" from the caller's clock
 * (the board's RTC), else the system time once synced, else the uptime. Main loop.
 */
bool save(const GfxRenderer& renderer, std::string& path, const std::string& stamp = "");

}  // namespace Screenshot
