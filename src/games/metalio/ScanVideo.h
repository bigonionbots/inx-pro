#pragma once

/**
 * @file ScanVideo.h
 * @brief Metalio game mode: continuous panel scanning through EPDiy (t5s3's GameVideo, for this panel).
 *
 * The game draws into target(), a 1-bpp picture in the panel's own layout (684 rows of 1216 pixels,
 * 152 bytes a row, MSB first, 1 = black: the normal firmware's framebuffer layout with ink set),
 * then marks the rows it changed. A task on core 0 scans the panel over and over: each pixel that
 * differs from what the panel shows is driven toward its new colour for `passes` scans (one EPDiy
 * phase each, ~16 ms for the whole panel), then left alone. Rows with nothing to drive are skipped.
 *
 * All EPDiy calls live in ScanVideo.cpp: EPDiy's font types share names with lib/EpdFont, so a file
 * that includes GfxRenderer.h cannot include epdiy.h.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <cstdint>

namespace ScanVideo {

constexpr int WIDTH = 1216;
constexpr int HEIGHT = 684;
constexpr int ROW_BYTES = WIDTH / 8;

/** Brings the panel up through EPDiy (before the SDK display would), powers it and clears it white. */
void panelUp();
/** Starts scanning. False if the buffers or the task could not be had. Call after panelUp(). */
bool begin(int passes);
/** Stops after the current scan, clears the glass white (a full clearing refresh) and powers the panel down. */
void stop();

/** The picture to show. Write rows, then markRows() them. */
uint8_t* target();
/** Rows top..bottom (inclusive, panel rows) changed in target(). */
void markRows(int top, int bottom);

/**
 * Full clearing refresh (epd_clear) against ghosting: pauses scanning, clears the glass, then
 * drives the whole target again.
 */
void clean();

/**
 * Rest after each scan, in ms (at least 1). EPDiy's helper tasks take CPU on both cores during a
 * scan, so the game lengthens this while its emulator falls behind and shortens it again after.
 */
void setRestMs(int ms);
int restMs();

/** Completed scans since begin(). */
uint32_t scans();
/** Microseconds spent preparing scans (the CPU side) since begin(). */
uint64_t prepareUs();

}  // namespace ScanVideo

#endif
