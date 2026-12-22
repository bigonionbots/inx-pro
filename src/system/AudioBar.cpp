/**
 * @file AudioBar.cpp
 * @brief The audio bar (see AudioBar.h).
 */
#include "AudioBar.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <GfxRenderer.h>
#include <ImageRender.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "activity/Activity.h"
#include "images/PlayerForward30.h"
#include "images/PlayerReplay10.h"
#include "images/PlayerSkipNext.h"
#include "images/PlayerSkipPrevious.h"
#include "system/AudioPlayer.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

#ifndef INX_STATUS_BAR_BOTTOM_INSET
#define INX_STATUS_BAR_BOTTOM_INSET 0
#endif

namespace AudioBar {
namespace {

// The bar's rows: a multiple of 8, so a refresh of the bar alone stays clear of the screen above it
// (windows are widened to whole panel bytes). The bezel hides the bottom INX_STATUS_BAR_BOTTOM_INSET.
constexpr int kBarRows = 112;
constexpr int kBezelRows = INX_STATUS_BAR_BOTTOM_INSET;
constexpr int kSideMargin = 16;
constexpr int kCover = 72;
constexpr int kIcon = 48;  // the player's icon bitmaps (scripts/make_player_icons.py)
constexpr int kPlayRadius = 26;
constexpr int kSlots = 6;  // previous, back 10, play/pause, forward 30, next, menu
constexpr unsigned long kCoverRetryMs = 3000;

enum class Control : uint8_t { Previous, Back10, PlayPause, Forward30, Next, Menu };

GfxRenderer* gRenderer = nullptr;
std::function<void()> gOpenPlayer;

// What the bar shows; service() redraws its rows when this changes.
struct Shown {
  bool open = false;
  bool paused = false;
  bool music = false;
  bool chaptered = false;
  bool hasCover = false;
};
Shown gShown;
bool gShownValid = false;

// The cover, decoded once on the main loop (the painter runs in other tasks' frames and must not touch
// the card): 1 bit per pixel, 1 = ink, kCover x kCover.
std::vector<uint8_t> gCoverBits;
std::string gCoverPath;
bool gCoverReady = false;
unsigned long gCoverTriedAt = 0;
/** The cover file was there but would not decode: not tried again until the path or orientation changes. */
bool gCoverFailed = false;
int gCoverOrientation = -1;

int barTop(const GfxRenderer& r) { return r.getFullScreenHeight() - kBarRows; }
int contentCenterY(const GfxRenderer& r) { return barTop(r) + (kBarRows - kBezelRows) / 2; }
int slotsLeft() { return kSideMargin + kCover + 12; }
int slotWidth(const GfxRenderer& r) { return std::max(1, (r.getScreenWidth() - kSideMargin / 2 - slotsLeft()) / kSlots); }
int slotCenterX(const GfxRenderer& r, const int i) { return slotsLeft() + slotWidth(r) * i + slotWidth(r) / 2; }

bool excluded(const Activity* screen) {
  if (!screen) return true;
  static constexpr const char* kFullScreen[] = {"AudioPlayer", "Sleep", "BootActivity", "ImageViewer", "FullScreenMessage", "USB", "GameBoy"};
  for (const char* name : kFullScreen) {
    if (std::strcmp(screen->getName(), name) == 0) return true;
  }
  return false;
}

Shown currentShown(const AudioPlayer::View& v) {
  Shown s;
  s.open = v.open;
  s.paused = v.paused || v.finished;
  s.music = v.music;
  s.chaptered = !v.music && v.chapterCount > 0;
  s.hasCover = gCoverReady;
  return s;
}

bool sameShown(const Shown& a, const Shown& b) {
  return a.open == b.open && a.paused == b.paused && a.music == b.music && a.chaptered == b.chaptered &&
         a.hasCover == b.hasCover;
}

void drawPlayPause(const GfxRenderer& r, const int cx, const int cy, const bool showPlay) {
  r.circle.render(cx, cy, kPlayRadius, true);
  const int inner = kPlayRadius;
  const int top = cy - inner / 2;
  if (showPlay) {
    const int left = cx - inner / 3;
    for (int row = 0; row < inner; ++row) {
      const int fromEdge = row < inner / 2 ? row : inner - 1 - row;
      r.line.render(left, top + row, left + (2 * fromEdge + 1), top + row, false);
    }
  } else {
    const int bar = std::max(4, inner / 4);
    const int gap = inner / 4;
    r.rectangle.fill(cx - gap / 2 - bar, top, bar, inner, false);
    r.rectangle.fill(cx + gap / 2, top, bar, inner, false);
  }
}

void drawMenu(const GfxRenderer& r, const int cx, const int cy) {
  constexpr int w = 30;
  for (int i = -1; i <= 1; ++i) r.rectangle.fill(cx - w / 2, cy + i * 10 - 1, w, 3, true);
}

void drawCover(const GfxRenderer& r, const int x, const int y) {
  if (gCoverReady && static_cast<int>(gCoverBits.size()) == kCover * ((kCover + 7) / 8)) {
    // The cover's pixels as decoded: not inverted again in dark mode.
    auto& mutableRenderer = const_cast<GfxRenderer&>(r);
    const bool wasImage = r.isImageRendering();
    mutableRenderer.setImageRendering(true);
    const int rowBytes = (kCover + 7) / 8;
    for (int row = 0; row < kCover; ++row) r.drawPackedRow1bpp(x, y + row, kCover, &gCoverBits[row * rowBytes]);
    mutableRenderer.setImageRendering(wasImage);
    r.rectangle.render(x, y, kCover, kCover, true);
  } else {
    r.rectangle.dotted(x, y, kCover, kCover, true);  // none, or still being fetched
  }
}

/** Draws the bar into its rows (the renderer is inside a FullHeightScope). */
void paint(const GfxRenderer& r) {
  const int top = barTop(r);
  const int width = r.getScreenWidth();
  r.rectangle.fill(0, top, width, kBarRows, false);
  const AudioPlayer::View v = AudioPlayer::view();
  if (!v.open) return;  // stopped while this screen is up: blank until the next screen gives the rows back
  r.line.render(kSideMargin / 2, top, width - kSideMargin / 2, top, true);
  const int cy = contentCenterY(r);
  drawCover(r, kSideMargin, cy - kCover / 2);
  const auto icon = [&](const uint8_t* bitmap, const int slot) {
    r.bitmap.icon(bitmap, slotCenterX(r, slot) - kIcon / 2, cy - kIcon / 2, kIcon, kIcon);
  };
  icon(PlayerSkipPrevious, 0);
  icon(PlayerReplay10, 1);
  drawPlayPause(r, slotCenterX(r, 2), cy, v.paused || v.finished);
  icon(PlayerForward30, 3);
  icon(PlayerSkipNext, 4);
  drawMenu(r, slotCenterX(r, 5), cy);
}

void painter(const GfxRenderer& r) { paint(r); }

/** Decodes the cover into gCoverBits by drawing it in the bar's rows and reading them back. */
void loadCover(const std::string& path) {
  gCoverReady = false;
  gCoverBits.clear();
  gCoverPath = path;
  gCoverTriedAt = millis();
  gCoverOrientation = static_cast<int>(gRenderer->getOrientation());
  gCoverFailed = false;
  if (path.empty()) return;
  {
    SdIoMutex::Lock lock;
    if (!SdMan.exists(path.c_str())) return;
  }
  GfxRenderer& r = *gRenderer;
  auto displayLock = r.lockDisplay();
  GfxRenderer::FullHeightScope fullHeight;
  const int x = kSideMargin;
  const int y = contentCenterY(r) - kCover / 2;
  r.rectangle.fill(x, y, kCover, kCover, false);
  ImageRender::Options options;
  options.cropToFill = true;
  const unsigned long startMs = millis();
  const bool ok = ImageRender::create(r, path).render(x, y, kCover, kCover, options);
  INX_SERIAL.printf("[%lu] [AUDIOBAR] cover %s in %lu ms: %s\n", millis(), ok ? "decoded" : "failed",
                    millis() - startMs, path.c_str());
  if (!ok) {
    // Decoding runs on the main loop: retrying a cover that will not decode froze touch for minutes.
    gCoverFailed = true;
    return;
  }
  const int rowBytes = (kCover + 7) / 8;
  gCoverBits.assign(static_cast<size_t>(rowBytes * kCover), 0);
  for (int row = 0; row < kCover; ++row) r.readPackedRow1bpp(x, y + row, kCover, &gCoverBits[row * rowBytes]);
  gCoverReady = true;
}

/** Redraws the bar's rows on the panel alone. */
void refreshBar() {
  GfxRenderer& r = *gRenderer;
  auto displayLock = r.lockDisplay();
  GfxRenderer::FullHeightScope fullHeight;
  paint(r);
  r.displayWindow({0, barTop(r), r.getScreenWidth(), kBarRows}, HalDisplay::FAST_REFRESH);
}

}  // namespace

void begin(GfxRenderer& renderer, std::function<void()> openPlayer) {
  gRenderer = &renderer;
  gOpenPlayer = std::move(openPlayer);
  renderer.setOverlayPainter(&painter);
}

void beforeEnter(const Activity* next) {
  if (!gRenderer) return;
  const bool show = AudioPlayer::view().open && !excluded(next);
  gRenderer->setBottomReserve(show ? kBarRows : 0);
  gShownValid = false;  // the new screen's first frame paints the bar as it is
}

bool handleInput(const MappedInputManager& input) {
  if (!gRenderer || gRenderer->getBottomReserve() <= 0) return false;
  int x = 0;
  int y = 0;
  if (!input.takeTapInBottomReserve(*gRenderer, x, y)) return false;
  const AudioPlayer::View v = AudioPlayer::view();
  if (!v.open) return true;
  if (x < slotsLeft()) {  // the cover
    if (gOpenPlayer) gOpenPlayer();
    return true;
  }
  const int slot = std::min(kSlots - 1, std::max(0, (x - slotsLeft()) / slotWidth(*gRenderer)));
  const bool chaptered = !v.music && v.chapterCount > 0;
  switch (static_cast<Control>(slot)) {
    case Control::Previous:
      chaptered ? AudioPlayer::previousChapter() : AudioPlayer::previousTrack();
      break;
    case Control::Back10:
      AudioPlayer::skip(-10000);
      break;
    case Control::PlayPause:
      AudioPlayer::togglePause();
      break;
    case Control::Forward30:
      AudioPlayer::skip(30000);
      break;
    case Control::Next:
      chaptered ? AudioPlayer::nextChapter() : AudioPlayer::nextTrack();
      break;
    case Control::Menu:
      if (gOpenPlayer) gOpenPlayer();
      break;
  }
  return true;
}

void service() {
  if (!gRenderer || gRenderer->getBottomReserve() <= 0) return;
  const AudioPlayer::View v = AudioPlayer::view();
  // The cover: decoded when it changes, retried while it is still being fetched, and again for a new
  // orientation (the bar's rows are elsewhere in the framebuffer).
  const bool orientationChanged = gCoverOrientation != static_cast<int>(gRenderer->getOrientation());
  bool coverChanged = false;
  if (v.open && (v.coverPath != gCoverPath || orientationChanged ||
                 (!gCoverReady && !gCoverFailed && !v.coverPath.empty() && millis() - gCoverTriedAt >= kCoverRetryMs))) {
    const bool hadCover = gCoverReady;
    loadCover(v.coverPath);
    coverChanged = gCoverReady || hadCover;
  }
  const Shown now = currentShown(v);
  const bool changed = gShownValid && !sameShown(now, gShown);
  gShown = now;
  gShownValid = true;
  // A new screen's first frame paints the bar as it is; the panel needs the bar's rows only for a
  // change made since (play/pause from elsewhere, a cover that arrived, playback stopped).
  if (changed || coverChanged) refreshBar();
}

}  // namespace AudioBar

#else

namespace AudioBar {
void begin(GfxRenderer&, std::function<void()>) {}
void beforeEnter(const Activity*) {}
bool handleInput(const MappedInputManager&) { return false; }
void service() {}
}  // namespace AudioBar

#endif  // INX_HAS_AUDIO_MODULE
