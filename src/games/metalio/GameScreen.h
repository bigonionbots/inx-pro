#pragma once

/**
 * @file GameScreen.h
 * @brief Metalio game mode: drawing into ScanVideo's picture in screen coordinates, in either
 *        orientation, with the firmware's built-in Libron fonts.
 *
 * Portrait is the normal UI's frame (684 x 1216): screen x maps to panel row 683 - x, screen y to
 * panel column y. Landscape is the panel's own frame (1216 x 684, the normal UI's
 * LandscapeCounterClockwise): screen x = panel column, y = panel row. Black and white only (the
 * scanning display has no grey). Drawing marks nothing: call markAll() (or ScanVideo::markRows)
 * once a screen is drawn.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <cstdint>

namespace GameScreen {

void setLandscape(bool landscape);
bool landscape();
int width();
int height();

/** All white. */
void clear();
/** Every panel row is driven again (after drawing a whole screen). */
void markAll();

void setPixel(int x, int y, bool black = true);
void fillRect(int x, int y, int w, int h, bool black = true);
void frameRect(int x, int y, int w, int h, int thickness = 3);

enum class Font : uint8_t { Small, Normal, Large };
int lineHeight(Font font);
int textWidth(Font font, const char* text);
/** Draws UTF-8 text with its top at y; past maxWidth (> 0) it is cut and ends in "...". */
void text(Font font, int x, int y, const char* text, int maxWidth = 0, bool black = true);
/** Centred on (cx, cy). */
void textCentered(Font font, int cx, int cy, const char* text, int maxWidth = 0, bool black = true);

/** A 1-bit picture (MSB = leftmost, 1 = black), w x h, rowBytes a row, top-left at (x, y). */
void blit(int x, int y, int w, int h, const uint8_t* bits, int rowBytes);

}  // namespace GameScreen

#endif
