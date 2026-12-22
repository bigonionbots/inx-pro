#pragma once

/**
 * @file GameBoyControls.h
 * @brief Portrait Game Boy layout and touch hit testing, shared by GameBoyActivity (normal UI)
 *        and the Metalio game mode (games/metalio/GameModeMetalio.h).
 *
 * Positions follow the screen size (684 x 1216 on the Metalio): the 4x frame at the top, A and B
 * high on the right, the D-pad low on the left, SELECT and START bottom right, Exit (and the game
 * mode's Clean) in the top bar.
 */

#if INX_HAS_GAMES

#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "games/gb/GbSession.h"

namespace GameBoyControls {

constexpr int SCALE = 4;
constexpr int LCD_W = GBS_LCD_W * SCALE;  // 640
constexpr int LCD_H = GBS_LCD_H * SCALE;  // 576
constexpr int BAR_H = 64;
constexpr int LCD_Y = 72;  // a multiple of 8: in portrait the frame's rows fill whole framebuffer bytes
constexpr int BUTTON_W = 120;

struct Pad {
  int cx, cy, arm, half, dead;
};
struct Round {
  int cx, cy, r;
};
struct Box {
  int x, y, w, h;
};

inline int lcdX(const int screenW) { return (screenW - LCD_W) / 2; }
inline int controlsTop() { return LCD_Y + LCD_H + 24; }

// The Metalio's touch controller cannot tell two fingers apart on the same horizontal line, so the
// D-pad (low, left) and A/B (high, right) never share one: a thumb on each always reads as two.
inline Pad dpad(const int screenW, const int screenH) { return {screenW / 4, screenH - 200, 125, 44, 26}; }
inline Round buttonA(const int screenW, const int /*screenH*/) { return {screenW - 90, controlsTop() + 75, 56}; }
inline Round buttonB(const int screenW, const int /*screenH*/) { return {screenW - 225, controlsTop() + 115, 56}; }
inline Box buttonSelect(const int screenW, const int screenH) { return {screenW - 300, screenH - 84, 130, 52}; }
inline Box buttonStart(const int screenW, const int screenH) { return {screenW - 150, screenH - 84, 130, 52}; }
inline Box buttonExit(const int screenW) { return {screenW - BUTTON_W - 8, 8, BUTTON_W, BAR_H - 16}; }
/** Game mode only: a full clearing refresh against ghosting. */
inline Box buttonClean(const int screenW) { return {screenW - 2 * BUTTON_W - 20, 8, BUTTON_W, BAR_H - 16}; }

inline bool inBox(const Box& b, const int x, const int y, const int slack = 0) {
  return x >= b.x - slack && x < b.x + b.w + slack && y >= b.y - slack && y < b.y + b.h + slack;
}

/** Joypad bits (GBS_*) for a finger held at screen (x, y). */
inline uint8_t buttonsAt(const int x, const int y, const int screenW, const int screenH) {
  if (y < controlsTop()) return 0;
  const Pad p = dpad(screenW, screenH);
  const int dx = x - p.cx;
  const int dy = y - p.cy;
  if (x < screenW / 2 - 40 && std::abs(dx) <= p.arm + 40 && std::abs(dy) <= p.arm + 40) {
    // 8-way: a touch off an axis by more than ~22 degrees presses both directions.
    if (dx * dx + dy * dy < p.dead * p.dead) return 0;
    const float angle = std::atan2(static_cast<float>(-dy), static_cast<float>(dx)) * 180.0f / 3.14159265f;
    const float a = angle < 0 ? angle + 360.0f : angle;
    uint8_t pressed = 0;
    if (a < 67.5f || a >= 292.5f) pressed |= GBS_RIGHT;
    if (a >= 22.5f && a < 157.5f) pressed |= GBS_UP;
    if (a >= 112.5f && a < 247.5f) pressed |= GBS_LEFT;
    if (a >= 202.5f && a < 337.5f) pressed |= GBS_DOWN;
    return pressed;
  }
  if (inBox(buttonSelect(screenW, screenH), x, y, 16)) return GBS_SELECT;
  if (inBox(buttonStart(screenW, screenH), x, y, 16)) return GBS_START;
  const Round a = buttonA(screenW, screenH);
  const Round b = buttonB(screenW, screenH);
  const int da = (x - a.cx) * (x - a.cx) + (y - a.cy) * (y - a.cy);
  const int db = (x - b.cx) * (x - b.cx) + (y - b.cy) * (y - b.cy);
  const int reach = a.r + 50;
  if (da < reach * reach || db < reach * reach) return da <= db ? GBS_A : GBS_B;
  return 0;
}

}  // namespace GameBoyControls

#endif  // INX_HAS_GAMES
