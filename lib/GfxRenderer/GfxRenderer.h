#pragma once

/**
 * @file GfxRenderer.h
 * @brief Public interface and types for GfxRenderer.
 */

#include <EpdFontFamily.h>
#include <HalDisplay.h>

#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "../../src/system/ExternalFont.h"
#include "BitmapRender.h"
#include "Circle.h"
#include "IconRender.h"
#include "LineRender.h"
#include "PolygonRender.h"
#include "RectangleRender.h"
#include "TextRender.h"
#include "UiRender.h"

#ifndef INX_VIEWABLE_MARGIN_TOP
#define INX_VIEWABLE_MARGIN_TOP 9
#endif
#ifndef INX_VIEWABLE_MARGIN_RIGHT
#define INX_VIEWABLE_MARGIN_RIGHT 3
#endif
#ifndef INX_VIEWABLE_MARGIN_BOTTOM
#define INX_VIEWABLE_MARGIN_BOTTOM 3
#endif
#ifndef INX_VIEWABLE_MARGIN_LEFT
#define INX_VIEWABLE_MARGIN_LEFT 3
#endif

class GfxRenderer {
 public:
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB, GRAY2_LSB, GRAY2_MSB };

  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };

  enum ImageOrientation { None, Rotate90CW, Rotate180, Rotate270CW };

  struct DisplayRegion {
    int x;
    int y;
    int width;
    int height;
  };

 private:
  static constexpr size_t BW_BUFFER_CHUNK_SIZE = 8000;

  HalDisplay& display;
  RenderMode renderMode;
  Orientation orientation;
  bool darkMode = false;
  /** Rows at the bottom kept for a system bar (the audio bar): getScreenHeight() leaves them out. */
  int bottomReserve = 0;
  void (*overlayPainter)(const GfxRenderer&) = nullptr;
  /** Frames and partial refreshes go out one at a time (a screen's display task, the bar's own updates). */
  mutable std::recursive_mutex displayMutex;
  void paintOverlay() const;
  bool imageRendering = false;
  bool deferImageDecode = false;
  uint16_t panelWidth = HalDisplay::DISPLAY_WIDTH;
  uint16_t panelHeight = HalDisplay::DISPLAY_HEIGHT;
  uint16_t panelWidthBytes = HalDisplay::DISPLAY_WIDTH_BYTES;
  uint32_t frameBufferSize = HalDisplay::BUFFER_SIZE;
  std::vector<uint8_t*> bwBufferChunks;
  struct FontSlot {
    int id;
    EpdFontFamily family;
    FontSlot(int fontId, EpdFontFamily font) : id(fontId), family(std::move(font)) {}
  };
  struct StreamingFontSlot {
    const EpdFontData* data = nullptr;
    std::unique_ptr<ExternalFont> stream;
    StreamingFontSlot(const EpdFontData* fontData, std::unique_ptr<ExternalFont> fontStream)
        : data(fontData), stream(std::move(fontStream)) {}
  };
  // A list, not a vector: findFontFamily() hands out pointers into it, and a font can be added
  // while text is being drawn (a fallback for a missing glyph, a style or font loaded on demand,
  // e.g. after KOReader sync unloaded the SD fonts). A vector moved every slot when it grew, and the
  // drawing code went on through the freed copy (heap corruption, a panic in the glyph rasterizer).
  std::list<FontSlot> fontSlots;
  std::vector<StreamingFontSlot> streamingFontSlots;

  friend class BitmapRender;
  friend class TextRender;

  void rotateCoordinates(int x, int y, int* rotatedX, int* rotatedY) const;
  bool mapDisplayRegion(const DisplayRegion& region, uint16_t* x, uint16_t* y, uint16_t* width,
                        uint16_t* height) const;

 public:
  explicit GfxRenderer(HalDisplay& halDisplay);
  ~GfxRenderer();




  static constexpr int VIEWABLE_MARGIN_TOP = INX_VIEWABLE_MARGIN_TOP;
  static constexpr int VIEWABLE_MARGIN_RIGHT = INX_VIEWABLE_MARGIN_RIGHT;
  static constexpr int VIEWABLE_MARGIN_BOTTOM = INX_VIEWABLE_MARGIN_BOTTOM;
  static constexpr int VIEWABLE_MARGIN_LEFT = INX_VIEWABLE_MARGIN_LEFT;

  void insertFont(int fontId, EpdFontFamily font);
  void insertStreamingFont(int fontId, std::unique_ptr<ExternalFont> streamingFont, const EpdFontFamily& font);
  void removeFont(int fontId);
  void removeAllStreamingFonts();
  void addStreamingFontStyle(int fontId, EpdFontFamily::Style style, std::unique_ptr<ExternalFont> streamingFont);
  const EpdFontFamily* findFontFamily(int fontId) const;
  ExternalFont* findStreamingFont(const EpdFontData* data) const;

  void setOrientation(const Orientation o) { orientation = o; }
  Orientation getOrientation() const { return orientation; }
  void setDarkMode(bool enabled) { darkMode = enabled; }
  bool isDarkMode() const { return darkMode; }
  void setImageRendering(bool rendering) { imageRendering = rendering; }
  bool isImageRendering() const { return imageRendering; }
  /** Skip synchronous image decoding for a first-pass UI frame. */
  void setDeferImageDecode(bool defer) { deferImageDecode = defer; }
  bool shouldDeferImageDecode() const { return deferImageDecode; }

  int getScreenWidth() const;
  /** The height screens lay out in: the whole screen less the bottom reserve (see setBottomReserve). */
  int getScreenHeight() const;
  /** The whole screen's height, the bottom reserve included. */
  int getFullScreenHeight() const;

  /**
   * Keeps `rows` at the bottom of the screen for a system bar: getScreenHeight() (and so every
   * screen's layout, clipping and touch mapping) leaves them out, and the overlay painter draws them
   * before each black-and-white frame goes out. 0 gives the screen back. Main loop, between screens.
   */
  void setBottomReserve(int rows) { bottomReserve = rows < 0 ? 0 : rows; }
  int getBottomReserve() const { return bottomReserve; }
  /** Draws the bottom reserve (inside a FullHeightScope); nullptr for none. */
  void setOverlayPainter(void (*painter)(const GfxRenderer&)) { overlayPainter = painter; }
  /**
   * While it lives, on this task only, getScreenHeight() is the full height: the bar draws (and
   * refreshes) its rows. Other tasks keep the reserved height.
   */
  class FullHeightScope {
   public:
    FullHeightScope();
    ~FullHeightScope();
    FullHeightScope(const FullHeightScope&) = delete;
    FullHeightScope& operator=(const FullHeightScope&) = delete;

   private:
#ifdef SIMULATOR
    bool previous;
#else
    void* previousOwner;  // the task that held the scope before this one (nested scopes)
#endif
  };
  /** Holds the display between a frame's drawing and its refresh (the bar updates its rows alone). */
  std::unique_lock<std::recursive_mutex> lockDisplay() const { return std::unique_lock<std::recursive_mutex>(displayMutex); }
  /** Native (unrotated) panel dimensions, as reported by the display at begin(). */
  uint16_t getPanelWidth() const { return panelWidth; }
  uint16_t getPanelHeight() const { return panelHeight; }
  void displayBuffer(const HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  /** Refreshes only a logical-coordinate rectangle, expanded to panel byte boundaries. */
  void displayWindow(const DisplayRegion& region,
                     HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  /** Starts a panel refresh and returns while the waveform is running. */
  void displayBufferAsync(const HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  /** Synchronizes the writable framebuffer from the currently displayed frame for partial redraws. */
  void syncWriteBufferFromActive() const;
  /** True while the panel is still running a refresh started by displayBufferAsync(). */
  bool isRefreshBusy() const;
  void invertScreen() const;
  void invertRect(const DisplayRegion& region) const;
  void clearScreen(uint8_t color = 0xFF) const;
  /** Clears only a logical-coordinate rectangle, preserving pixels outside it. */
  void clearRect(const DisplayRegion& region, uint8_t color = 0xFF) const;
  void begin();

  /** Solid ink/paper, or Gray (50% checkerboard dither in BW, similar to light fills in list UIs). */
  enum class FillTone : uint8_t { Paper, Ink, Gray };

  void drawPixel(int x, int y, bool state = true) const;
  bool readPixel(int x, int y) const;
  bool readPackedRow1bpp(int x, int y, int width, uint8_t* outRow) const;
  void drawPackedRow1bpp(int x, int y, int width, const uint8_t* row) const;
  /**
   * `height` packed rows (`rowBytes` apart) at once. In portrait a screen row is a panel column, so
   * row-at-a-time drawing rewrites every framebuffer byte 8 times, each in a different panel row;
   * this gathers 8 rows into each byte instead (a full-page image plane: ~1 s down to well under).
   */
  void drawPackedRows1bpp(int x, int y, int width, int height, const uint8_t* rows, size_t rowBytes) const;
  /**
   * A solid rectangle, drawPixel's clipping and dark mode, a panel row at a time. As screen rows it
   * was one drawPixel per pixel, each in a different panel row in portrait: ~360 ms for a full-page
   * image's rectangle, cleared twice per grey pass.
   */
  void fillRectSolid(int x, int y, int width, int height, bool state) const;

  void drawImage(const uint8_t bitmap[], int x, int y, int width, int height,
                 ImageOrientation imgOrientation = None) const;

  /** Pixels outside the rounded clip after `Bitmap.Draw` (same geometry as rounded `fillRect`). */
  enum class BitmapRoundedCornerOutside : uint8_t {
    None = 0,
    PaperOutside = 1,
    /** ~25% ink on screen even/even pixels outside rounded corners (matches Recent carousel dither). */
    SparseInkAlignedOutside = 2,
  };

 private:
 public:
  void setRenderMode(const RenderMode mode) { this->renderMode = mode; }
  RenderMode getRenderMode() const { return renderMode; }
  void copyGrayscaleLsbBuffers() const;
  void copyGrayscaleMsbBuffers() const;
  void displayGrayBuffer(bool quality = false, bool trackForRevert = true) const;
  void displayGrayBufferFastQuality() const;
  void displayGrayBufferWindow(const DisplayRegion& region, bool quality = true, bool fastQuality = false) const;
  bool supportsWindowedQuality() const;
  void displayGrayscaleBase(HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH,
                            bool turnOffScreen = false) const;
  void prepareQualityGrayscale() const;
  void prepareQualityGrayscaleWindow(const DisplayRegion& region) const;
  bool storeBwBuffer();
  void restoreBwBuffer();
  bool copyStoredBwToFramebuffer() const;
  /** Drops a stored BW frame without restoring it or touching grayscale driver state. */
  void freeBwBufferChunks();
  void cleanupGrayscaleWithFrameBuffer() const;

  void renderGrayscalePasses(bool quality, bool preserveText, const std::function<void()>& drawPlane,
                             bool fastQuality = false, const DisplayRegion* window = nullptr);
  /** Drop BW shadow chunks, grayscale HAL state, and force BW mode (call when leaving image-heavy readers). */
  void resetTransientReaderState();

  uint8_t* getFrameBuffer() const;
  size_t getBufferSize() const;
  void grayscaleRevert() const;
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;

  RectangleRender rectangle;
  LineRender line;
  Circle circle;
  IconRender icon;
  PolygonRender polygon;
  BitmapRender bitmap;
  TextRender text;
  UiRender ui;
};
