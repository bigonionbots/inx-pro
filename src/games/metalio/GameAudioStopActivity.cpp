/**
 * @file GameAudioStopActivity.cpp
 * @brief Definitions for GameAudioStopActivity (see the header).
 */

#include "GameAudioStopActivity.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <GfxRenderer.h>

#include "activity/page/components/global/Button.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"

namespace {

constexpr int kButtonGap = 24;

ButtonBounds stopBounds(const GfxRenderer& renderer, const int font) {
  const int w = Button::width(renderer, "Stop and play", font);
  const int cancelW = Button::width(renderer, "Cancel", font);
  const int left = (renderer.getScreenWidth() - (w + kButtonGap + cancelW)) / 2;
  return {left, renderer.getScreenHeight() / 2 + 40, w, Button::height};
}

ButtonBounds cancelBounds(const GfxRenderer& renderer, const int font) {
  const ButtonBounds stop = stopBounds(renderer, font);
  return {stop.x + stop.width + kButtonGap, stop.y, Button::width(renderer, "Cancel", font), Button::height};
}

bool inside(const ButtonBounds& b, const int x, const int y) {
  return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
}

}  // namespace

void GameAudioStopActivity::onEnter() {
  Activity::onEnter();
  render();
}

void GameAudioStopActivity::render() const {
  const int titleFont = systemFontIdForPointSize(16);
  const int font = systemFontId();
  const int width = renderer.getScreenWidth();
  const int lineH = renderer.text.getLineHeight(font);
  int y = renderer.getScreenHeight() / 2 - 3 * lineH - 40;

  renderer.clearScreen();
  renderer.text.centered(titleFont, y, "Stop audio to play games?", true, EpdFontFamily::BOLD);
  y += renderer.text.getLineHeight(titleFont) + 24;
  const std::string name = renderer.text.truncate(font, what_.c_str(), width - 80);
  renderer.text.centered(font, y, name.c_str(), true);
  y += lineH + 8;
  renderer.text.centered(font, y, "Game mode cannot keep it playing.", true);
  y += lineH;
  renderer.text.centered(font, y, "Your place is saved.", true);

  Button::render(renderer, stopBounds(renderer, font), "Stop and play", true, font);
  Button::render(renderer, cancelBounds(renderer, font), "Cancel", false, font);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

void GameAudioStopActivity::loop() {
  float nx = 0.0f;
  float ny = 0.0f;
  if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * renderer.getScreenWidth());
    const int y = static_cast<int>(ny * renderer.getScreenHeight());
    const int font = systemFontId();
    if (inside(stopBounds(renderer, font), x, y)) {
      if (onStop_) onStop_();
      return;
    }
    if (inside(cancelBounds(renderer, font), x, y)) {
      if (onCancel_) onCancel_();
      return;
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    if (onStop_) onStop_();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    if (onCancel_) onCancel_();
  }
}

#endif
