/**
 * @file GameScreen.cpp
 * @brief Definitions for GameScreen (see the header).
 */

#include "GameScreen.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <EpdFont.h>

#include <cstring>
#include <string>

#include "ScanVideo.h"
#include "system/font/libron_12_regular.h"
#include "system/font/libron_16_regular.h"
#include "system/font/libron_18_bold.h"

namespace GameScreen {

namespace {

bool gLandscape = false;

const EpdFont& fontFor(const Font font) {
  static const EpdFont small(&libron_12_regular);
  static const EpdFont normal(&libron_16_regular);
  static const EpdFont large(&libron_18_bold);
  switch (font) {
    case Font::Small:
      return small;
    case Font::Large:
      return large;
    default:
      return normal;
  }
}

/** The next code point of UTF-8 text (invalid bytes read as '?'). */
uint32_t nextCodepoint(const char*& s) {
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  uint32_t cp = *p++;
  int extra = 0;
  if (cp >= 0xF0) {
    cp &= 0x07;
    extra = 3;
  } else if (cp >= 0xE0) {
    cp &= 0x0F;
    extra = 2;
  } else if (cp >= 0xC0) {
    cp &= 0x1F;
    extra = 1;
  } else if (cp >= 0x80) {
    cp = '?';
  }
  for (; extra > 0; --extra) {
    if ((*p & 0xC0) != 0x80) {
      cp = '?';
      break;
    }
    cp = (cp << 6) | (*p++ & 0x3F);
  }
  s = reinterpret_cast<const char*>(p);
  return cp;
}

const EpdGlyph* glyphFor(const EpdFont& font, const uint32_t cp) {
  const EpdGlyph* glyph = font.getGlyph(cp);
  return glyph ? glyph : font.getGlyph('?');
}

int advance(const EpdGlyph& glyph) { return glyph.advanceX > 0 ? glyph.advanceX : glyph.width; }

/** Draws one line of text (no cutting); returns the pen's x after it. */
int drawRun(const EpdFont& font, int x, const int y, const char* s, const char* end, const bool black) {
  const EpdFontData* data = font.data;
  const int baseline = y + data->ascender;
  while (*s && (!end || s < end)) {
    const EpdGlyph* glyph = glyphFor(font, nextCodepoint(s));
    if (!glyph) continue;
    const uint8_t* bitmap = data->bitmap + glyph->dataOffset;
    for (int gy = 0; gy < glyph->height; ++gy) {
      for (int gx = 0; gx < glyph->width; ++gx) {
        const int bit = gy * glyph->width + gx;
        if (bitmap[bit / 8] & (0x80 >> (bit % 8))) setPixel(x + glyph->left + gx, baseline - glyph->top + gy, black);
      }
    }
    x += advance(*glyph);
  }
  return x;
}

int runWidth(const EpdFont& font, const char* s, const char* end = nullptr) {
  int width = 0;
  while (*s && (!end || s < end)) {
    const EpdGlyph* glyph = glyphFor(font, nextCodepoint(s));
    if (glyph) width += advance(*glyph);
  }
  return width;
}

}  // namespace

void setLandscape(const bool landscape) { gLandscape = landscape; }
bool landscape() { return gLandscape; }
int width() { return gLandscape ? ScanVideo::WIDTH : ScanVideo::HEIGHT; }
int height() { return gLandscape ? ScanVideo::HEIGHT : ScanVideo::WIDTH; }

void clear() { std::memset(ScanVideo::target(), 0, static_cast<size_t>(ScanVideo::ROW_BYTES) * ScanVideo::HEIGHT); }

void markAll() { ScanVideo::markRows(0, ScanVideo::HEIGHT - 1); }

void setPixel(const int x, const int y, const bool black) {
  if (x < 0 || x >= width() || y < 0 || y >= height()) return;
  const int row = gLandscape ? y : ScanVideo::HEIGHT - 1 - x;
  const int column = gLandscape ? x : y;
  uint8_t* byte = ScanVideo::target() + static_cast<size_t>(row) * ScanVideo::ROW_BYTES + column / 8;
  const uint8_t bit = static_cast<uint8_t>(0x80u >> (column % 8));
  *byte = black ? (*byte | bit) : (*byte & static_cast<uint8_t>(~bit));
}

void fillRect(const int x, const int y, const int w, const int h, const bool black) {
  for (int j = y; j < y + h; ++j) {
    for (int i = x; i < x + w; ++i) setPixel(i, j, black);
  }
}

void frameRect(const int x, const int y, const int w, const int h, const int t) {
  fillRect(x, y, w, t);
  fillRect(x, y + h - t, w, t);
  fillRect(x, y, t, h);
  fillRect(x + w - t, y, t, h);
}

int lineHeight(const Font font) { return fontFor(font).data->advanceY; }

int textWidth(const Font font, const char* s) { return s ? runWidth(fontFor(font), s) : 0; }

void text(const Font font, const int x, const int y, const char* s, const int maxWidth, const bool black) {
  if (!s) return;
  const EpdFont& f = fontFor(font);
  if (maxWidth <= 0 || runWidth(f, s) <= maxWidth) {
    drawRun(f, x, y, s, nullptr, black);
    return;
  }
  const int dots = runWidth(f, "...");
  const char* end = s;
  int used = 0;
  while (*end) {
    const char* next = end;
    const EpdGlyph* glyph = glyphFor(f, nextCodepoint(next));
    const int w = glyph ? advance(*glyph) : 0;
    if (used + w + dots > maxWidth) break;
    used += w;
    end = next;
  }
  const int after = drawRun(f, x, y, s, end, black);
  drawRun(f, after, y, "...", nullptr, black);
}

void textCentered(const Font font, const int cx, const int cy, const char* s, const int maxWidth, const bool black) {
  if (!s) return;
  int w = textWidth(font, s);
  if (maxWidth > 0 && w > maxWidth) w = maxWidth;
  text(font, cx - w / 2, cy - lineHeight(font) / 2, s, maxWidth, black);
}

void blit(const int x, const int y, const int w, const int h, const uint8_t* bits, const int rowBytes) {
  for (int j = 0; j < h; ++j) {
    const uint8_t* row = bits + static_cast<size_t>(j) * rowBytes;
    for (int i = 0; i < w; ++i) setPixel(x + i, y + j, (row[i / 8] & (0x80 >> (i % 8))) != 0);
  }
}

}  // namespace GameScreen

#endif
