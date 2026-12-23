/**
 * @file HeadphonesActivity.cpp
 * @brief Definitions for HeadphonesActivity (see the header).
 */

#include "HeadphonesActivity.h"

#if INX_HAS_HEADPHONES_PAGE

#include <GfxRenderer.h>

#include <string>

#include "activity/page/SubPage.h"
#include "activity/page/components/global/Toggle.h"
#include "activity/settings/SettingsListLayout.h"
#include "images/LibraryFilterRight.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"
#include "system/MappedInputManager.h"
#include "system/metalio/MetalioHeadphones.h"

namespace {
constexpr int kSideMargin = 20;
constexpr int kRightInset = 24;
constexpr int kCaretWidth = 32;
constexpr int kCaretHeight = 30;
constexpr int kRowHeight = SettingsListLayout::kRowHeight;

// The rows as BluetoothActivity draws them.
void drawRow(GfxRenderer& renderer, const int y, const char* label, const char* value, const bool hasCaret,
             const bool disabled = false) {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  const int textY = y + (kRowHeight - lineHeight) / 2;
  const int caretX = width - kRightInset - kCaretWidth;
  const int valueRight = hasCaret ? caretX - 12 : width - kRightInset;
  const char* translatedLabel = LanguageManager::translateText(label ? label : "");
  const char* translatedValue = LanguageManager::translateText(value ? value : "");
  const int valueWidth =
      translatedValue && translatedValue[0] != '\0' ? renderer.text.getWidth(font, translatedValue) : 0;
  const int labelMaxWidth = valueWidth > 0 ? valueRight - kSideMargin - valueWidth - 18 : valueRight - kSideMargin;
  const std::string labelText = renderer.text.truncate(font, translatedLabel ? translatedLabel : "", labelMaxWidth);
  if (disabled) {
    renderer.text.renderGray(font, kSideMargin, textY, labelText.c_str(), true, EpdFontFamily::REGULAR);
  } else {
    renderer.text.render(font, kSideMargin, textY, labelText.c_str(), true, EpdFontFamily::REGULAR);
  }
  if (valueWidth > 0) {
    if (disabled) {
      renderer.text.renderGray(font, valueRight - valueWidth, textY, translatedValue, true, EpdFontFamily::REGULAR);
    } else {
      renderer.text.render(font, valueRight - valueWidth, textY, translatedValue, true, EpdFontFamily::REGULAR);
    }
  }
  if (hasCaret) {
    renderer.bitmap.icon(LibraryFilterRight, caretX, y + (kRowHeight - kCaretHeight) / 2, kCaretWidth, kCaretHeight);
  }
  renderer.line.render(SettingsListLayout::kDividerInset, y + kRowHeight - 1, width - SettingsListLayout::kDividerInset,
                       y + kRowHeight - 1, true, LineRender::Style::Dotted);
}

void drawToggleRow(GfxRenderer& renderer, const int y, const char* label, const bool enabled) {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  const int textY = y + (kRowHeight - lineHeight) / 2;
  renderer.text.render(font, kSideMargin, textY, LanguageManager::translateText(label ? label : ""), true,
                       EpdFontFamily::REGULAR);
  Toggle::render(renderer, width - kRightInset, y, kRowHeight, enabled);
  renderer.line.render(SettingsListLayout::kDividerInset, y + kRowHeight - 1, width - SettingsListLayout::kDividerInset,
                       y + kRowHeight - 1, true, LineRender::Style::Dotted);
}

const char* stateName(const audiolink::BtState state) {
  switch (state) {
    case audiolink::BtState::Off:
      return "Speaker in use";
    case audiolink::BtState::Idle:
      return "Not connected";
    case audiolink::BtState::Scanning:
      return "Scanning";
    case audiolink::BtState::Connecting:
      return "Connecting";
    case audiolink::BtState::Connected:
      return "Connected";
  }
  return "";
}
}  // namespace

void HeadphonesActivity::onEnter() {
  Activity::onEnter();
  scanning_ = false;
  renderedSignature_ = 0;
  render();
}

void HeadphonesActivity::onExit() {
  if (scanning_) MetalioHeadphones::scan(false);
  scanning_ = false;
  Activity::onExit();
}

uint32_t HeadphonesActivity::signature() const {
  // The headphones' state, route and found count change what the page shows.
  return static_cast<uint32_t>(MetalioHeadphones::state()) * 31u +
         static_cast<uint32_t>(MetalioHeadphones::output()) * 7u +
         static_cast<uint32_t>(MetalioHeadphones::devices().size()) * 131u +
         static_cast<uint32_t>(MetalioHeadphones::rememberedLabel().size()) * 1009u + (scanning_ ? 1u : 0u);
}

/** Rows: play on headphones (toggle), the remembered headphones and their state, scan, forget, then
 * the headphones found. */
void HeadphonesActivity::render() {
  renderer.clearScreen();
  int y = SubPage::header(renderer, "Bluetooth");

  const bool onHeadphones = MetalioHeadphones::output() == audiolink::Output::Bluetooth;
  drawToggleRow(renderer, y, "Play audio on headphones", onHeadphones);
  y += kRowHeight;
  const std::string label = MetalioHeadphones::rememberedLabel();
  drawRow(renderer, y, label.empty() ? "No headphones paired" : label.c_str(), stateName(MetalioHeadphones::state()),
          false);
  y += kRowHeight;
  drawRow(renderer, y, scanning_ ? "Stop scan" : "Scan for headphones", "", true);
  y += kRowHeight;
  drawRow(renderer, y, "Forget headphones", "", false, label.empty());
  y += kRowHeight;
  if (scanning_) {
    const auto found = MetalioHeadphones::devices();
    if (found.empty()) {
      drawRow(renderer, y,
              MetalioHeadphones::state() == audiolink::BtState::Scanning ? "Put the headphones in pairing mode..."
                                                                         : "No headphones found",
              "", false);
    }
    const int bottom = renderer.getScreenHeight() - kRowHeight;
    for (size_t i = 0; i < found.size() && y <= bottom; ++i) {
      drawRow(renderer, y, found[i].name.empty() ? "(no name)" : found[i].name.c_str(), "Connect", true);
      y += kRowHeight;
    }
  }

  mappedInput.mapLabels("\xC2\xAB Back", "", "", "");
  renderer.displayBuffer();
  renderedSignature_ = signature();
}

void HeadphonesActivity::handleTap(const int row) {
  if (row == 0) {
    const bool onHeadphones = MetalioHeadphones::output() == audiolink::Output::Bluetooth;
    MetalioHeadphones::selectOutput(onHeadphones ? audiolink::Output::I2s : audiolink::Output::Bluetooth);
  } else if (row == 2) {
    scanning_ = !scanning_;
    MetalioHeadphones::scan(scanning_);
  } else if (row == 3) {
    if (!MetalioHeadphones::rememberedLabel().empty()) MetalioHeadphones::forget();
  } else if (row >= 4 && scanning_) {
    const auto found = MetalioHeadphones::devices();
    const int index = row - 4;
    if (index < static_cast<int>(found.size())) {
      scanning_ = false;
      MetalioHeadphones::connect(found[index].address);
    }
  }
  render();
}

void HeadphonesActivity::loop() {
  if (SubPage::closeInput(renderer, mappedInput, [this] { onBack_(); })) return;
  if (mappedInput.hasTouch()) {
    float tapNx = 0.0f;
    float tapNy = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, tapNx, tapNy)) {
      const int tapY = static_cast<int>(tapNy * renderer.getScreenHeight());
      const int bodyTop = navigation::Menu::topPadding + navigation::Menu::iconSize + 20;
      if (tapY >= bodyTop) handleTap((tapY - bodyTop) / kRowHeight);
      return;
    }
  }
  if (signature() != renderedSignature_) render();
}

#endif
