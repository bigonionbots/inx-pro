#include "LightDrawer.h"

#if INX_HAS_FRONTLIGHT || FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_MURPHY_M4 || FREEINK_DEVICE_PICCO

#include <Arduino.h>
#include <GfxRenderer.h>

#include <algorithm>
#include <string>

#include "Menu.h"
#include "images/LibraryFilterLeft.h"
#include "images/LibraryFilterRight.h"
#include "images/LightOff.h"
#include "images/LightOn.h"
#include "images/Moon.h"
#include "images/Sun.h"
#include "system/Fonts.h"
#include "system/Frontlight.h"
#include "system/FrontlightPreferences.h"
#include "system/ScreenComponents.h"
#include "state/SystemSetting.h"
#if INX_HAS_AUDIO_MODULE
#include "images/Headphones.h"
#include "system/AudioPlayer.h"
#endif

namespace navigation {
namespace {
constexpr int lightButtonSize = Menu::iconSize;
constexpr int lightButtonY = Menu::topPadding;
constexpr int lightButtonRightMargin = Menu::leftMargin;
constexpr int lightButtonGap = 10;
constexpr int lightCaretSize = 30;
constexpr int lightCaretGap = 8;
constexpr int lightCaretTouchWidth = 60;
constexpr int lightCaretTouchHeight = 72;
constexpr int lightTrackX = 56;
constexpr int lightTrackWidth = 368;
constexpr int lightKnobRadius = 15;
constexpr int lightKnobBorder = 2;
constexpr int lightBrightnessLabelY = 110;
constexpr int lightBrightnessY = 176;
constexpr int lightTemperatureLabelY = 230;
constexpr int lightTemperatureY = 296;
constexpr int lightIndicatorWidth = 96;
constexpr int lightIndicatorHeight = 6;
constexpr int lightIndicatorBottomMargin = 20;



bool hasTemperatureSlider() { return frontlight.hasColorTemperature(); }
int lightDrawerHeight() { return hasTemperatureSlider() ? 380 : 240; }

/**
 * The Sound section sits under Light, laid out as Light is: a title row with its buttons on the
 * right, then the Volume label and slider. It replaces Light's bottom margin.
 */
constexpr int soundSectionOverlap = 40;
constexpr int soundSectionHeight = 240;
int soundTop() { return lightDrawerHeight() - soundSectionOverlap; }
int volumeLabelY() { return soundTop() + lightBrightnessLabelY; }
int volumeY() { return soundTop() + lightBrightnessY; }
int drawerHeight(const bool sound) { return sound ? soundTop() + soundSectionHeight : lightDrawerHeight(); }

bool audiobookOpen() {
#if INX_HAS_AUDIO_MODULE
  return AudioPlayer::view().open;
#else
  return false;
#endif
}

int lightValueFromTrack(const int tapX, const bool brightness) {
  const int clamped = std::max(lightTrackX, std::min(lightTrackX + lightTrackWidth, tapX));
  const float fraction = static_cast<float>(clamped - lightTrackX) / static_cast<float>(lightTrackWidth);
  return brightness ? frontlight_ui::percentFromFraction(fraction)
                    : static_cast<int>(fraction * 100.0f + 0.5f);
}

/** A slider's position for a value: brightness follows the perceptual curve, the others are linear. */
float trackFraction(const int value, const bool perceptual) {
  return perceptual ? frontlight_ui::fractionFromPercent(value) : static_cast<float>(value) / 100.0f;
}

void drawLightCarets(const GfxRenderer& renderer, const int y) {
  const int caretY = y - lightCaretSize / 2;
  renderer.bitmap.icon(LibraryFilterLeft, lightTrackX - lightCaretGap - lightCaretSize, caretY, lightCaretSize,
                       lightCaretSize);
  renderer.bitmap.icon(LibraryFilterRight, lightTrackX + lightTrackWidth + lightCaretGap, caretY, lightCaretSize,
                       lightCaretSize);
}

void drawLightTrackBody(const GfxRenderer& renderer, const int y, const int value, const bool perceptual = true) {
  const int markerX = lightTrackX + static_cast<int>(lightTrackWidth * trackFraction(value, perceptual));
  constexpr int activeTrackHeight = 8;
  constexpr int inactiveTrackHeight = 4;
  if (markerX > lightTrackX) {
    renderer.rectangle.fill(lightTrackX, y - activeTrackHeight / 2, markerX - lightTrackX, activeTrackHeight,
                            static_cast<int>(GfxRenderer::FillTone::Ink), true);
  }
  if (markerX < lightTrackX + lightTrackWidth) {
    renderer.rectangle.fill(markerX, y - inactiveTrackHeight / 2,
                            lightTrackX + lightTrackWidth - markerX, inactiveTrackHeight,
                            static_cast<int>(GfxRenderer::FillTone::Gray), true);
  }
  renderer.circle.render(markerX, y, lightKnobRadius, true);
  renderer.circle.render(markerX, y, lightKnobRadius - lightKnobBorder, false);
}

void drawLightTrack(const GfxRenderer& renderer, const int y, const int value, const bool perceptual = true) {
  drawLightCarets(renderer, y);
  drawLightTrackBody(renderer, y, value, perceptual);
}

void drawLightDrawerIndicator(const GfxRenderer& renderer, const int width, const int height) {
  const int x = (width - lightIndicatorWidth) / 2;
  const int y = height - lightIndicatorBottomMargin - lightIndicatorHeight;
  const int radius = lightIndicatorHeight / 2;
  const int middleWidth = lightIndicatorWidth - 2 * radius;
  renderer.rectangle.fill(x + radius, y, middleWidth, lightIndicatorHeight,
                          static_cast<int>(GfxRenderer::FillTone::Ink), true);
  renderer.circle.render(x + radius, y + radius, radius, true);
  renderer.circle.render(x + lightIndicatorWidth - radius - 1, y + radius, radius, true);
}

/**
 * Band holding both carets, the whole track, and the knob at any position along it. It is
 * blanked before the drag's frame is stored, so the stored frame carries every pixel of
 * the screen except the throbber.
 */
constexpr int lightSliderStripX = lightTrackX - lightCaretGap - lightCaretSize;
constexpr int lightSliderStripWidth = lightTrackWidth + 2 * (lightCaretGap + lightCaretSize);
constexpr int lightSliderStripHalfHeight = lightKnobRadius + 2;
constexpr int lightSliderStripHeight = lightSliderStripHalfHeight * 2;

void clearLightSliderRow(const GfxRenderer& renderer, const int trackY) {
  renderer.rectangle.fill(lightSliderStripX, trackY - lightSliderStripHalfHeight, lightSliderStripWidth,
                          lightSliderStripHeight, static_cast<int>(GfxRenderer::FillTone::Paper));
  drawLightCarets(renderer, trackY);
}

bool isInCaret(const int tapX, const int tapY, const int trackY, const bool right) {
  const int caretX = right ? lightTrackX + lightTrackWidth + lightCaretGap
                           : lightTrackX - lightCaretGap - lightCaretSize;
  const int touchX = caretX - (lightCaretTouchWidth - lightCaretSize) / 2;
  return tapX >= touchX && tapX < touchX + lightCaretTouchWidth &&
         tapY >= trackY - lightCaretTouchHeight / 2 && tapY < trackY + lightCaretTouchHeight / 2;
}

int playButtonX(const int width) { return width - lightButtonRightMargin - lightButtonSize; }
int playerButtonX(const int width) { return playButtonX(width) - lightButtonGap - lightButtonSize; }
int soundButtonY() { return soundTop() + lightButtonY; }

bool inButton(const int tapX, const int tapY, const int x, const int y) {
  return tapX >= x && tapX < x + lightButtonSize && tapY >= y && tapY < y + lightButtonSize;
}

/** Play (a triangle) or pause (two bars), drawn in a lightButtonSize box. */
void drawPlayPause(const GfxRenderer& renderer, const int x, const int y, const bool showPlay) {
  const int inset = lightButtonSize / 5;
  const int top = y + inset;
  const int height = lightButtonSize - 2 * inset;
  if (showPlay) {
    const int left = x + inset + 2;
    const int width = lightButtonSize - 2 * inset;
    for (int row = 0; row < height; ++row) {
      const int fromCentre = row < height / 2 ? row : height - 1 - row;
      const int length = width * (2 * fromCentre + 1) / height;
      renderer.line.render(left, top + row, left + length, top + row, true);
    }
  } else {
    const int bar = lightButtonSize / 5;
    renderer.rectangle.fill(x + inset, top, bar, height, static_cast<int>(GfxRenderer::FillTone::Ink), true);
    renderer.rectangle.fill(x + lightButtonSize - inset - bar, top, bar, height,
                            static_cast<int>(GfxRenderer::FillTone::Ink), true);
  }
}

void saveLightPreferences() {
  frontlight_preferences::Settings settings;
  frontlight_preferences::load(settings);
  if (frontlight.brightness() > 0) {
    settings.brightness = frontlight.brightness();
  }
  settings.enabled = frontlight.brightness() > 0 ? 1 : 0;
  settings.warmPercent = frontlight.colorTemperature();
  frontlight_preferences::save(settings);
}
}

LightDrawer& globalLightDrawer(GfxRenderer& renderer) {
  static LightDrawer drawer(renderer);
  return drawer;
}

LightDrawer::LightDrawer(GfxRenderer& renderer) : drawerRenderer(renderer) {}

void LightDrawer::refreshAfterSliderChange() const {
  drawerRenderer.syncWriteBufferFromActive();
  render();
  drawerRenderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
  drawerRenderer.syncWriteBufferFromActive();
}

/**
 * Stores the page frame for the duration of the drawer.
 */
void LightDrawer::storeDrawerFrame() const {


  drawerRenderer.syncWriteBufferFromActive();
  drawerRenderer.freeBwBufferChunks();
  drawerFrameStored = drawerRenderer.storeBwBuffer();
  frameRestorePending = false;
}

void LightDrawer::releaseDrawerFrame() const {
  if (!drawerFrameStored) return;
  drawerRenderer.freeBwBufferChunks();
  drawerFrameStored = false;
}

bool LightDrawer::restoreStoredFrameForRender() const {
  if (!drawerFrameStored || (!open && !frameRestorePending)) return false;
  if (!drawerRenderer.copyStoredBwToFramebuffer()) {
    releaseDrawerFrame();
    frameRestorePending = false;
    return false;
  }
  if (!open) {
    frameRestorePending = false;
    releaseDrawerFrame();
  }
  return true;
}

bool LightDrawer::setSliderValue(const int value) const {
#if INX_HAS_AUDIO_MODULE
  if (sliderControl == 2) {
    if (value == AudioPlayer::view().volume) return false;
    AudioPlayer::setVolume(static_cast<uint8_t>(value));
    return true;
  }
#endif
  const int current = sliderControl == 0 ? frontlight.brightness() : frontlight.colorTemperature();
  if (value == current) return false;
  if (sliderControl == 0) {
    frontlight.setBrightness(static_cast<uint8_t>(value));
  } else {
    frontlight.setColorTemperature(static_cast<uint8_t>(value));
  }
  return true;
}

/**
 * Restores the stored frame over the old throbber, draws the knob at the new value, and
 * pushes it. displayBufferAsync() drains any still-running refresh before starting the
 * next one, so this self-throttles to the panel's refresh rate and always shows the newest
 * knob position rather than queueing intermediate ones.
 */
void LightDrawer::renderSliderRowLive() const {
  if (!open || !frontlight.present()) return;







  if (drawerRenderer.isRefreshBusy()) {
    sliderRepaintPending = true;
    return;
  }
  sliderRepaintPending = false;

  const bool brightness = sliderControl == 0;
  int trackY = brightness ? lightBrightnessY : lightTemperatureY;
  int value = brightness ? frontlight.brightness() : frontlight.colorTemperature();
#if INX_HAS_AUDIO_MODULE
  if (sliderControl == 2) {
    trackY = volumeY();
    value = AudioPlayer::view().volume;
  }
#endif

  drawerRenderer.syncWriteBufferFromActive();




  clearLightSliderRow(drawerRenderer, trackY);
  drawLightTrackBody(drawerRenderer, trackY, value, brightness);

  drawerRenderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
}

void LightDrawer::render() const {
  if (!open || !frontlight.present()) return;

  const int width = drawerRenderer.getScreenWidth();
  const int height = drawerHeight(soundSection);
  ScreenComponents::drawWhiteOverlay(drawerRenderer, height);
  drawerRenderer.rectangle.fill(0, 0, width, height, static_cast<int>(GfxRenderer::FillTone::Paper));
  drawerRenderer.rectangle.render(0, 0, width, height, true);
  const int titleFont = systemFontIdForPointSize(16);
  const int titleY = Menu::topPadding + (Menu::iconSize - drawerRenderer.text.getLineHeight(titleFont)) / 2;
  drawerRenderer.text.render(titleFont, Menu::leftMargin, titleY, "Light", true, EpdFontFamily::BOLD);

  const bool on = frontlight.brightness() > 0;
  const int lightButtonX = width - lightButtonRightMargin - lightButtonSize;
  const int darkModeButtonX = lightButtonX - lightButtonGap - lightButtonSize;
  const uint8_t* modeIcon = drawerRenderer.isDarkMode() ? Sun : Moon;
  drawerRenderer.bitmap.icon(modeIcon, darkModeButtonX, lightButtonY, lightButtonSize, lightButtonSize);
  drawerRenderer.bitmap.icon(on ? LightOn : LightOff, lightButtonX, lightButtonY, lightButtonSize,
                             lightButtonSize);

  const int labelFont = systemFontId();
  drawerRenderer.text.render(labelFont, 20, lightBrightnessLabelY, "Brightness", true);
  const std::string brightnessValue = std::to_string(frontlight.brightness()) + "%";
  const int brightnessValueWidth = drawerRenderer.text.getWidth(labelFont, brightnessValue.c_str());
  drawerRenderer.text.render(labelFont, width - 20 - brightnessValueWidth, lightBrightnessLabelY,
                             brightnessValue.c_str(), true);
  drawLightTrack(drawerRenderer, lightBrightnessY, frontlight.brightness());
  if (hasTemperatureSlider()) {
    drawerRenderer.text.render(labelFont, 20, lightTemperatureLabelY, "Cool", true);
    const int warmWidth = drawerRenderer.text.getWidth(labelFont, "Warm");
    drawerRenderer.text.render(labelFont, width - 40 - warmWidth, lightTemperatureLabelY, "Warm", true);
    drawLightTrack(drawerRenderer, lightTemperatureY, frontlight.colorTemperature());
  }
#if INX_HAS_AUDIO_MODULE
  if (soundSection) {
    const AudioPlayer::View view = AudioPlayer::view();
    const int top = soundTop();
    drawerRenderer.line.render(Menu::leftMargin, top, width - Menu::leftMargin, top, true);
    const int soundTitleY = top + titleY;
    drawerRenderer.text.render(titleFont, Menu::leftMargin, soundTitleY, "Sound", true, EpdFontFamily::BOLD);
    drawerRenderer.bitmap.icon(Headphones, playerButtonX(width), soundButtonY(), lightButtonSize, lightButtonSize);
    drawPlayPause(drawerRenderer, playButtonX(width), soundButtonY(), view.paused || view.finished);
    drawerRenderer.text.render(labelFont, 20, volumeLabelY(), "Volume", true);
    const std::string volumeValue = std::to_string(view.volume) + "%";
    const int volumeValueWidth = drawerRenderer.text.getWidth(labelFont, volumeValue.c_str());
    drawerRenderer.text.render(labelFont, width - 20 - volumeValueWidth, volumeLabelY(), volumeValue.c_str(), true);
    drawLightTrack(drawerRenderer, volumeY(), view.volume, false);
  }
#endif
  if (hasTemperatureSlider() || soundSection) drawLightDrawerIndicator(drawerRenderer, width, height);
}

constexpr float kOpenFromTopMaxNy = 0.15f;

LightDrawer::Action LightDrawer::handleInput(MappedInputManager& input, const bool allowOpen) const {
  if (open && sliderDragging) {
    if (input.isTouchPressed()) {
      float nx = 0.0f;
      float ny = 0.0f;
      if (input.isTouchHeldInScreen(drawerRenderer, nx, ny)) {
        const int value = lightValueFromTrack(static_cast<int>(nx * drawerRenderer.getScreenWidth()),
                                              sliderControl == 0);
        if (setSliderValue(value)) {
          sliderDragChanged = true;
          sliderRepaintPending = true;
        }
      }




#if !FREEINK_DEVICE_PICCO
      if (sliderRepaintPending) renderSliderRowLive();
#endif
      return Action::Adjusted;
    }

    sliderDragging = false;
    sliderRepaintPending = false;
    if (sliderDragChanged) {
      if (sliderControl != 2) saveLightPreferences();  // the volume is saved by the player
      refreshAfterSliderChange();
    }
    sliderDragChanged = false;
    return Action::Adjusted;
  }

  if (open) {
    float nx = 0.0f;
    float ny = 0.0f;
    if (input.wasTouchPressedInScreen(drawerRenderer, nx, ny)) {
      const int x = static_cast<int>(nx * drawerRenderer.getScreenWidth());
      const int y = static_cast<int>(ny * drawerRenderer.getScreenHeight());

      const bool onCaret = isInCaret(x, y, lightBrightnessY, false) || isInCaret(x, y, lightBrightnessY, true) ||
                           isInCaret(x, y, lightTemperatureY, false) || isInCaret(x, y, lightTemperatureY, true) ||
                           (soundSection && (isInCaret(x, y, volumeY(), false) || isInCaret(x, y, volumeY(), true)));
      const bool inBrightnessTrack = !onCaret && y >= lightBrightnessY - 24 && y <= lightBrightnessY + 24 &&
                                     x >= lightTrackX - lightKnobRadius &&
                                     x <= lightTrackX + lightTrackWidth + lightKnobRadius;
      const bool inTemperatureTrack = !onCaret && hasTemperatureSlider() && y >= lightTemperatureY - 24 &&
                                      y <= lightTemperatureY + 24 && x >= lightTrackX - lightKnobRadius &&
                                      x <= lightTrackX + lightTrackWidth + lightKnobRadius;
      const bool inVolumeTrack = !onCaret && soundSection && y >= volumeY() - 24 && y <= volumeY() + 24 &&
                                 x >= lightTrackX - lightKnobRadius &&
                                 x <= lightTrackX + lightTrackWidth + lightKnobRadius;
      if (inBrightnessTrack || inTemperatureTrack || inVolumeTrack) {
        sliderControl = inBrightnessTrack ? 0 : (inTemperatureTrack ? 1 : 2);
        sliderDragging = true;
        sliderDragChanged = false;


        const int value = lightValueFromTrack(x, sliderControl == 0);
        if (setSliderValue(value)) sliderDragChanged = true;

#if !FREEINK_DEVICE_PICCO
        renderSliderRowLive();
#endif
        return Action::Adjusted;
      }
    }
  }

  if (open && frontlight_ui::handleEdgeSwipe(input, drawerRenderer)) {
    return Action::Adjusted;
  }
  if (open && input.wasTouchSwipeUpForRenderer(drawerRenderer)) {
    open = false;
    frameRestorePending = true;
    return Action::Closed;
  }
  if (!open && allowOpen) {
    float startNx = 0.0f;
    float startNy = 0.0f;
    if (input.wasTouchSwipeDownInScreen(drawerRenderer, startNx, startNy)) {
      const bool fromTop = startNy <= kOpenFromTopMaxNy;
      INX_SERIAL.printf("[LIGHTDRAWER] swipe-down start nx=%.3f ny=%.3f fromTop=%d\n", startNx, startNy, fromTop);
      if (fromTop) {
        storeDrawerFrame();
        soundSection = audiobookOpen();
        open = true;
        return Action::Opened;
      }
    } else if (input.wasTouchSwipeDownForRenderer(drawerRenderer)) {
      INX_SERIAL.printf("[LIGHTDRAWER] swipe-down with NO start position available\n");
      storeDrawerFrame();
      soundSection = audiobookOpen();
      open = true;
      return Action::Opened;
    }
  }
  return Action::None;
}

LightDrawer::Action LightDrawer::handleTap(const int tapX, const int tapY) const {
  const int lightButtonX = drawerRenderer.getScreenWidth() - lightButtonRightMargin - lightButtonSize;
  const int darkModeButtonX = lightButtonX - lightButtonGap - lightButtonSize;
  if (tapX < 0 || tapX >= drawerRenderer.getScreenWidth() || tapY < 0 || tapY >= drawerHeight(soundSection)) {
    open = false;
    frameRestorePending = true;
    return Action::Closed;
  }

#if INX_HAS_AUDIO_MODULE
  if (soundSection && tapY >= soundTop()) {
    const int width = drawerRenderer.getScreenWidth();
    if (inButton(tapX, tapY, playButtonX(width), soundButtonY())) {
      AudioPlayer::togglePause();
      return Action::Opened;
    }
    if (inButton(tapX, tapY, playerButtonX(width), soundButtonY())) {
      open = false;
      frameRestorePending = true;
      return Action::OpenPlayer;
    }
    if (isInCaret(tapX, tapY, volumeY(), false) || isInCaret(tapX, tapY, volumeY(), true)) {
      const bool increase = isInCaret(tapX, tapY, volumeY(), true);
      const int volume = AudioPlayer::view().volume;
      AudioPlayer::setVolume(static_cast<uint8_t>(std::max(0, std::min(100, volume + (increase ? 5 : -5)))));
      drawerRenderer.syncWriteBufferFromActive();
      return Action::Opened;
    }
    if (tapY >= volumeY() - 24 && tapY <= volumeY() + 24) {
      AudioPlayer::setVolume(static_cast<uint8_t>(lightValueFromTrack(tapX, false)));
      drawerRenderer.syncWriteBufferFromActive();
      return Action::Opened;
    }
    return Action::Opened;
  }
#endif

  if (tapX >= darkModeButtonX && tapX < darkModeButtonX + lightButtonSize && tapY >= lightButtonY &&
      tapY < lightButtonY + lightButtonSize) {



    drawerRenderer.setDarkMode(!drawerRenderer.isDarkMode());
    if (drawerFrameStored) {
      if (drawerRenderer.copyStoredBwToFramebuffer()) {
        drawerRenderer.invertScreen();
        drawerRenderer.freeBwBufferChunks();
        drawerFrameStored = drawerRenderer.storeBwBuffer();
      } else {
        releaseDrawerFrame();
        frameRestorePending = false;
      }
    }
    SETTINGS.darkMode = drawerRenderer.isDarkMode() ? 1 : 0;
    SETTINGS.saveToFile();
    return Action::DarkModeChanged;
  }

  if (tapX >= lightButtonX && tapX < lightButtonX + lightButtonSize && tapY >= lightButtonY &&
      tapY < lightButtonY + lightButtonSize) {
    frontlight_ui::toggle();
    saveLightPreferences();
    return Action::LightChanged;
  }

  if (isInCaret(tapX, tapY, lightBrightnessY, false) || isInCaret(tapX, tapY, lightBrightnessY, true)) {
    const bool increase = isInCaret(tapX, tapY, lightBrightnessY, true);
    const int next = std::max(0, std::min(100, frontlight.brightness() + (increase ? 5 : -5)));
    frontlight.setBrightness(static_cast<uint8_t>(next));
    drawerRenderer.syncWriteBufferFromActive();
    saveLightPreferences();
    return Action::Opened;
  }

  if (!hasTemperatureSlider()) return Action::Opened;

  if (isInCaret(tapX, tapY, lightTemperatureY, false) || isInCaret(tapX, tapY, lightTemperatureY, true)) {
    const bool increase = isInCaret(tapX, tapY, lightTemperatureY, true);
    const int next = frontlight_ui::stepPercent(frontlight.colorTemperature(), increase);
    frontlight.setColorTemperature(static_cast<uint8_t>(next));
    drawerRenderer.syncWriteBufferFromActive();
    saveLightPreferences();
    return Action::Opened;
  }

  if (tapY >= lightBrightnessY - 24 && tapY <= lightBrightnessY + 24) {
    frontlight.setBrightness(static_cast<uint8_t>(lightValueFromTrack(tapX, true)));
    drawerRenderer.syncWriteBufferFromActive();
    saveLightPreferences();
    return Action::Opened;
  }

  if (tapY >= lightTemperatureY - 24 && tapY <= lightTemperatureY + 24) {
    frontlight.setColorTemperature(static_cast<uint8_t>(lightValueFromTrack(tapX, false)));
    drawerRenderer.syncWriteBufferFromActive();
    saveLightPreferences();
    return Action::Opened;
  }

  return Action::Opened;
}

}

#endif
