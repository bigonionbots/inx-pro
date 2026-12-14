#pragma once

/**
 * @file Listening.h
 * @brief Home widgets for audiobooks (INX_HAS_AUDIO_MODULE builds): Recently Listened and Now Playing.
 *
 * - Recently Listened: the last audiobooks listened to (AudioPlayer::recentAudiobooks(): books on
 *   the card, downloads and streams alike), as square covers with title and progress. Tap one to
 *   continue it.
 * - Now Playing: the open audiobook (cover, title, chapter, progress) with a play/pause button; with
 *   none open, the last one listened to, to continue. Tap elsewhere to open the player.
 *
 * Without the audio module both draw a short note and never hit.
 */

#include <cstdint>
#include <string>

class GfxRenderer;

class RecentlyListened final {
 public:
  explicit RecentlyListened(GfxRenderer& renderer) : renderer_(renderer) {}

  void render(int x, int y, int width, int height) const;
  /** The picker's preview: sample covers. */
  void preview(int x, int y, int width, int height) const;
  /** The recent-list index of the cover at (tapX, tapY), -1 if none (geometry of the last render). */
  int hitTest(int tapX, int tapY, int areaX, int areaY, int areaWidth, int areaHeight) const;
  bool needsRefresh() const;

 private:
  void draw(int x, int y, int width, int height, bool sample) const;
  GfxRenderer& renderer_;
  mutable int shown_ = 0;  ///< covers drawn by the last render
  mutable uint32_t renderedKey_ = 0;
  mutable uint32_t checkedMs_ = 0;  ///< needsRefresh() reads the card at most every few seconds
};

class NowPlaying final {
 public:
  enum class Hit { None, Open, PlayPause };

  explicit NowPlaying(GfxRenderer& renderer) : renderer_(renderer) {}

  void render(int x, int y, int width, int height) const;
  void preview(int x, int y, int width, int height) const;
  Hit hitTest(int tapX, int tapY, int areaX, int areaY, int areaWidth, int areaHeight) const;
  /** True when what it shows changed (book, chapter, playing, the minute): redraw. */
  bool needsRefresh() const;

 private:
  void draw(int x, int y, int width, int height, bool sample) const;
  GfxRenderer& renderer_;
  mutable uint32_t renderedKey_ = 0;
  mutable uint32_t checkedMs_ = 0;
};

/**
 * Listening Stats: today, the last 7 days and the streak, over a bar per day for the week
 * (ListeningLog, this device). Tap to open the listening stats.
 */
class ListeningStatsTile final {
 public:
  explicit ListeningStatsTile(GfxRenderer& renderer) : renderer_(renderer) {}

  void render(int x, int y, int width, int height) const;
  void preview(int x, int y, int width, int height) const;
  bool hitTest(int tapX, int tapY, int areaX, int areaY, int areaWidth, int areaHeight) const;
  bool needsRefresh() const;

 private:
  void draw(int x, int y, int width, int height, bool sample) const;
  GfxRenderer& renderer_;
  mutable uint32_t renderedKey_ = 0;
  mutable uint32_t checkedMs_ = 0;
};

/** Plays/pauses the open audiobook, or opens the last one listened to (Now Playing's button). */
void nowPlayingToggle();
