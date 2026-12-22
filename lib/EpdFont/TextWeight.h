/**
 * @file TextWeight.h
 * @brief Reader text weight: how heavy outline-font strokes are drawn, without changing layout.
 *
 * A TrueType glyph is rasterized to 256 coverage levels and then cut to the 2-bit levels the
 * renderer draws. The weight bends that coverage first: lifting edge coverage reads as a heavier
 * stroke, lowering it as a lighter one, in grey text and in black-and-white alike (where it moves
 * the point an edge pixel becomes ink). The heaviest step also spreads every stroke a pixel to the
 * right inside the glyph box. Advances and boxes never change, so pages lay out the same.
 *
 * The reader sets its weight (setReader) and Page::render applies it while it draws (Scope), so
 * the UI keeps the font as designed.
 */
#pragma once

#include <cstdint>

namespace TextWeight {

/** Steps: 0 thinnest, 1 thin, 2 the font as drawn, 3 bold, 4 boldest. */
constexpr uint8_t kThinnest = 0;
constexpr uint8_t kStandard = 2;
constexpr uint8_t kBoldest = 4;
constexpr uint8_t kCount = 5;

namespace detail {
inline uint8_t& reader() {
  static uint8_t weight = kStandard;
  return weight;
}
inline uint8_t& active() {
  static uint8_t weight = kStandard;
  return weight;
}
}  // namespace detail

/** The weight the reader's next page draws with. */
inline void setReader(const uint8_t weight) { detail::reader() = weight < kCount ? weight : kStandard; }
inline uint8_t reader() { return detail::reader(); }

/** The weight glyphs are rasterized with right now. */
inline uint8_t active() { return detail::active(); }

/** Applies the reader's weight while in scope (one page drawn), then restores what was there. */
class Scope {
 public:
  Scope() : previous_(detail::active()) { detail::active() = detail::reader(); }
  ~Scope() { detail::active() = previous_; }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  uint8_t previous_;
};

}  // namespace TextWeight
