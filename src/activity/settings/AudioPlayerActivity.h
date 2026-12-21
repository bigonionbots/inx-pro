#pragma once

/**
 * @file AudioPlayerActivity.h
 * @brief Public interface and types for AudioPlayerActivity.
 */

#if INX_HAS_AUDIO_MODULE

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "activity/Activity.h"
#include "system/AudioPlayer.h"

/**
 * Audiobook player screen (Home -> Shortcuts -> Audiobooks). Three views:
 * - Now playing: transport, volume and output; playback keeps going after the screen closes.
 * - Books (the Audiobooks page): recently streamed Audiobookshelf books (tap to carry on), the
 *   books on the device under /Audiobooks, and the way into Audiobookshelf (AbsActivity).
 * - Chapters: the open book's chapters, to jump to one (books with chapters only).
 * - Output: Bluetooth headphones (scan, connect, forget), the wired DAC, or the silent test sink.
 *
 * Confirm toggles play/pause and Up/Down change the volume; everything else is touch. While a
 * book plays the screen redraws its position every few seconds with a fast refresh.
 */
class AudioPlayerActivity final : public Activity {
 public:
  /** startOnBooks: open on the Audiobooks page even while a book plays (back from its Stats). */
  explicit AudioPlayerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                               const std::function<void()>& onClose, const bool startOnBooks = false)
      : Activity("AudioPlayer", renderer, mappedInput), onClose(onClose), startOnBooks(startOnBooks) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return AudioPlayer::keepAwake(); }

 private:
  enum class View : uint8_t { NowPlaying, Books, Output, Chapters, Speed, Sleep, Menu, Bookmarks };

  enum class Action : uint8_t {
    None,
    PlayPause,
    Back10,
    Back30,
    Forward30,
    PreviousTrack,
    NextTrack,
    PreviousChapter,
    NextChapter,
    ShowChapters,
    OpenChapter,
    ChaptersPageUp,
    ChaptersPageDown,
    VolumeDown,
    VolumeUp,
    ShowSpeed,  ///< the speed picker
    PickSpeed,  ///< index = into SPEEDS
    ShowSleep,  ///< the sleep timer
    PickSleep,  ///< index = minutes, 0 = the end of the chapter
    SleepLess,
    SleepMore,
    SleepCancel,
    ShowBookmarks,
    CycleRepeat,     ///< music: off, the album or playlist, the track
    AddBookmark,     ///< at the position now
    OpenBookmark,    ///< index = into markList: play on from it
    RenameBookmark,  ///< index = into markList: the keyboard
    DeleteBookmark,  ///< index = into markList: the first tap asks, the second deletes
    BookmarksPageUp,
    BookmarksPageDown,
    Lock,      ///< listening mode (ListeningLock): a still screen, every control off
    ShowMenu,  ///< Books, Audiobookshelf, stats, output (from the Now Playing menu icon)
    ShowBooks,
    ShowOutput,
    ShowAudiobookshelf,
    ShowAudioModule,
    ShowStats,  ///< listening stats (ListeningStatsActivity), back to here  ///< Device Management's Audio module page,
                ///< back to here
    OpenBook,
    ResumeRecent,  ///< index = position in `recent`
    ShowDownloads,
    BooksPageUp,
    BooksPageDown,
    UseBluetooth,
    UseWired,
    UseTest,
    ToggleScan,
    Forget,
    ResetAudioChip,  ///< power-cycle the board's audio chip (BH1098)
    Connect,
    CloseBook,  ///< stop and unload what is playing (the audio bar goes with it)
  };

  struct Target {
    int x, y, w, h;
    Action action;
    int index;
  };

  const std::function<void()> onClose;
  const bool startOnBooks;
  View view = View::NowPlaying;
  std::vector<AudioPlayer::Book> books;
  std::vector<AudioPlayer::RecentAudiobook> recent;  ///< while the Books view is open
  std::vector<std::string> bookCovers;               ///< per book, "" when none (found once per visit)
  int booksFirst = 0;
  std::vector<AudioChapter> chapterList;  ///< while the Chapters view is open
  int chaptersFirst = 0;
  std::vector<AudioBookmarks::Mark> markList;  ///< while the Bookmarks view is open
  uint32_t markListVersion = 0;                ///< AudioPlayer's bookmarksVersion it was read at
  int marksFirst = 0;
  int armedDelete = -1;  ///< the bookmark whose Delete was tapped once
  /** The keyboard while a bookmark is renamed; runs over this screen. */
  std::unique_ptr<Activity> keyboard;
  bool keyboardClosed = false;
  double renameTime = 0.0;
  std::string renameTitle;  ///< what the keyboard gave, "" when cancelled
  int contentTop = 120;  ///< where views start under the header, from the last render
  bool scanning = false;
  std::vector<Target> targets;
  bool updateRequired = false;
  unsigned long lastRenderMs = 0;
  uint32_t renderedSecond = UINT32_MAX;
  std::string renderedState;

  void run(Action action, int index);
  void showView(View next);
  void render();
  void renderNowPlaying(int top);
  void renderBooks(int top);
  void renderOutput(int top);
  void renderChapters(int top);
  void renderSpeed(int top);
  void renderSleep(int top);
  void renderMenu(int top);
  void renderBookmarks(int top);
  /** Listening mode's still screen, drawn once before locking. */
  void renderLocked();
  int bookmarkRows() const;
  void loadMarks();
  /** A 48 px icon drawn `size` px, centred on (cx, cy), tappable over `hit` x `hit`. */
  void iconButton(const uint8_t* icon, int cx, int cy, Action action, int index = 0, int hit = 88, int size = 48);
  /** Now Playing on a portrait screen: the cover across the top, the book under it, then the controls. */
  void renderNowPlayingPortrait(int top);
  /** The round play / pause button, filled, its glyph in white. */
  void playButton(int cx, int cy, int radius, bool showPlay);
  void drawCover(const std::string& path, int x, int y, int size);
  int bookRows(int top) const;
  /** Word-wrapped text from (x, y) within maxWidth; returns the y under its last line. */
  int paragraph(int fontId, int x, int y, int maxWidth, const std::string& text);
  int listRows() const;
  void button(int x, int y, int w, int h, const char* label, Action action, int index = 0, bool filled = false);
  std::string stateKey() const;
};

#endif  // INX_HAS_AUDIO_MODULE
