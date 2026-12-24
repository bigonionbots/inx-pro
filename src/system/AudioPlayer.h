#pragma once

/**
 * @file AudioPlayer.h
 * @brief Audiobook playback from the SD card through the external audio module, or through USB
 *        headphones on the T5's port (AudioOutput.h).
 *
 * A book is an audio file (.m4b / .m4a / .mp4 / .mp3) or a folder of them (played in natural name
 * order) under /Audiobooks, or an Audiobookshelf item streamed over Wi-Fi (openRemote()). Folders
 * downloaded from Audiobookshelf carry an AbsLocal `.abs.json` and play in the server's order.
 * Progress (track and position) is kept per book in /.system/audio_progress.txt; Audiobookshelf
 * books share theirs between the downloaded and the streamed copy and sync it with the server.
 *
 * Threading: everything here runs on the main loop task. service() reads the SD card (holding
 * SdIoMutex) in short slices into a large PSRAM queue, so file access never races the reader's SD
 * use. A sender task drains that queue into AudioLink, which blocks on the module's buffer credit,
 * and touches neither the card nor this module's state. The queue holds about a minute of audio,
 * which rides out long main-loop stalls such as EPUB page layout. Streamed tracks are read by a
 * feeder task instead (HTTP only, no SD), and progress sync runs on a task of its own; both hand
 * their results to service().
 */

#if INX_HAS_AUDIO_MODULE

#include <AudioLinkProtocol.h>

#include <cstdint>
#include <string>
#include <vector>

#include "abs/AbsClient.h"
#include "plex/PlexClient.h"
#include "system/AudioBookmarks.h"

namespace AudioPlayer {

constexpr const char* BOOKS_DIRECTORY = "/audiobooks";  ///< AudiobookIndex::DIRECTORY

struct Book {
  std::string path;
  std::string title;
  bool folder = false;
  std::string absItemId;  ///< set for Audiobookshelf books (downloaded or streamed)
  std::string author;     ///< from the book's tags (AudiobookIndex), "" if unknown
  std::string coverPath;  ///< from the index, "" if none or unknown
  uint32_t durationMs = 0;
};

struct View {
  bool open = false;
  bool paused = false;
  bool finished = false;
  bool remote = false;  ///< streaming from Audiobookshelf
  bool music = false;   ///< music (Plex, /music): one timeline, no bookmarks, no book menu
  uint8_t repeat = 0;   ///< music's repeat: 0 off, 1 the album or playlist, 2 the track
  /** Neither the module nor USB headphones ready yet; playback resumes by itself when one is. */
  bool waitingForModule = false;
  std::string title;
  std::string trackName;
  int track = 0;  ///< 0-based
  int trackCount = 0;
  uint32_t positionMs = 0;  ///< within the track
  uint32_t durationMs = 0;  ///< of the track, 0 if unknown
  /** Chapters (Audiobookshelf's, or those in an .m4b): -1 when the book has none. */
  int chapter = -1;  ///< 0-based
  int chapterCount = 0;
  std::string chapterTitle;
  uint32_t chapterPositionMs = 0;
  uint32_t chapterDurationMs = 0;  ///< 0 if unknown
  uint32_t bookPositionMs = 0;     ///< in the whole book
  uint32_t bookDurationMs = 0;     ///< 0 if unknown
  audiolink::PlayState moduleState = audiolink::PlayState::Idle;
  audiolink::BtState btState = audiolink::BtState::Off;
  audiolink::Output output = audiolink::Output::Bluetooth;
  uint8_t volume = 0;
  float speed = 1.0f;        ///< the open book's playback speed
  bool sleepActive = false;  ///< a sleep timer runs
  bool sleepAtChapterEnd = false;
  uint32_t sleepRemainingMs = 0;  ///< of listening, for a timed one
  bool bookmarksAvailable = false;  ///< an audiobook is open (not a read-aloud EPUB's narration)
  uint32_t bookmarksVersion = 0;    ///< changes when the open book's bookmarks do (a sync, an edit)
  bool speedAvailable = false;    ///< the book is decoded here (speed needs that), not on the T5's module
  uint32_t queuedBytes = 0;  ///< audio read from the card, not yet sent to the module
  std::string message;       ///< last error or notice
  /** The book's cover image on the card (JPEG or PNG), empty if none; may appear later (fetched). */
  std::string coverPath;
};

/**
 * A recently played audiobook (/.system/audio_recent.json), for the Audiobooks page and the Home
 * widget: streamed, downloaded or a book in /audiobooks. Keyed by itemId when it has one, else path.
 */
struct RecentAudiobook {
  std::string itemId;  ///< Audiobookshelf item, "" for a book that is only on the card
  std::string path;    ///< the book on the card (file or folder), "" if only streamed
  bool folder = false;
  std::string title;
  std::string author;
  std::string coverPath;    ///< image on the card when last played ("" if none; may not exist yet)
  uint32_t positionMs = 0;  ///< in the whole book, when last saved
  uint32_t durationMs = 0;  ///< 0 if unknown
};

/** One audio file of a read-aloud EPUB: an item stored uncompressed in it (ReadAloudIndex.h). */
struct ReadAloudTrack {
  std::string name;  ///< item path, picks the reader by its extension
  uint64_t offset = 0;
  uint32_t size = 0;
};

/** Starts the sender task. Call once at boot. */
void begin();

std::vector<Book> listBooks();
/** Recently played audiobooks, most recent first (at most RECENT_MAX). Main loop (SD). */
std::vector<RecentAudiobook> recentAudiobooks();
/**
 * Plays a recent book from the card (its file or folder, if still there) at its saved position.
 * False if it is not on the card: stream it through Audiobookshelf instead (itemId). Main loop.
 */
bool openRecent(const RecentAudiobook& recent, bool startPaused = false);
/** A book's cover image if one is already on the card (no audio file is opened), else "". */
std::string coverFor(const Book& book);
/** Streams an Audiobookshelf item over Wi-Fi from its saved (and synced) position. */
bool openRemote(const Abs::ItemDetail& item);
/**
 * Streams music from Plex: an album's or playlist's (`key`) playable tracks as one book, a chapter
 * each. Starts at track `first` of `list` (-1: where it was left). `cover`: a picture on the card,
 * or "". Not in the recent list, and nothing is synced to a server.
 */
bool openPlex(const std::string& key, const std::string& title, const std::string& artist,
              const std::vector<Plex::Track>& list, int first, const std::string& cover);
/** Music's repeat: off, the whole album or playlist, then the track playing; and round again. */
void cycleRepeat();
/** Plays an album folder on the card (/music) as music, from track `first` (-1: where it was left). */
bool openMusicFolder(const std::string& folder, const std::string& title, const std::string& artist, int first);
/**
 * Opens a book at its saved position and starts playing (or, `startPaused`, waits paused there:
 * play starts the stream). Turns the module link and power on.
 */
bool open(const Book& book, bool startPaused = false);
void stop();

/**
 * Plays the narration of a read-aloud EPUB (EpubReadAloud.h) from ms in one of its tracks, read in
 * place from the book file. Not added to the recent audiobooks: the reader keeps the place. Main loop.
 */
bool openReadAloud(const std::string& epubPath, const std::string& title, const std::vector<ReadAloudTrack>& tracks,
                   int track, uint32_t ms);
/** True while the open book is that EPUB's narration. */
bool isReadAloud(const std::string& epubPath);
/** Jumps to ms in a track of the open (local) book. Main loop. */
void seekTrack(int track, uint32_t ms);

void togglePause();
/**
 * For a screen that needs the device to itself (the web server): pauses the book if it plays and
 * stops a stream (its connection and memory) as a long pause does. True if it was playing.
 * Main loop.
 */
bool suspendForScreen();
/**
 * After suspendForScreen(): plays again if it was playing. `wifiHeld`: the caller held an
 * AbsWifi user and hands it over; the player releases it once the stream has had time to take
 * its own, so Wi-Fi does not drop in between. Main loop.
 */
void resumeAfterScreen(bool wasPlaying, bool wifiHeld);
void skip(int32_t deltaMs);
void nextTrack();
void previousTrack();
/** Chapters (no-ops for a book without them). Previous restarts the chapter if it is a few seconds in. */
void nextChapter();
void previousChapter();
void seekChapter(int index);
/** The open book's chapters, times from its start. */
std::vector<AudioChapter> chapters();
void setVolume(uint8_t percent);
/**
 * The open book's playback speed (pitch kept), remembered for it (a book never played before starts
 * at the last speed used). Heard at once: the stream restarts at the place reached.
 */
void setSpeed(float speed);
/** The open book's bookmarks (AudioBookmarks), by time. */
std::vector<AudioBookmarks::Mark> bookmarks();
/** Bookmarks the position now (whole seconds), titled with its chapter. Returns its time. */
double addBookmark();
void renameBookmark(double timeSeconds, const std::string& title);
void removeBookmark(double timeSeconds);
/** Plays on from the bookmark. */
void seekBookmark(double timeSeconds);
/**
 * The sleep timer: pauses the book after `minutes` of listening (counted only while it plays), or
 * at the end of the chapter it is in (the track, for a book without chapters). 0 minutes cancels.
 */
void setSleepTimer(uint32_t minutes);
void sleepAtChapterEnd();
/** Adds (or takes off) minutes of a timed one; one that would end now is cancelled. */
void adjustSleepTimer(int32_t minutes);
void selectOutput(audiolink::Output output);

/** Turns the module link and power on (retried at most every few seconds). */
void wakeModule();
void btScan(bool start);
void btConnect(const uint8_t address[6]);
void btForget();

View view();
/** True while a book is playing, so the device should not go to sleep. */
bool keepAwake();

/** Main-loop housekeeping: SD reads into the queue, track changes, progress saving. */
void service();
/** Before deep sleep: saves progress and stops the stream. */
void shutdown();
/**
 * Before a deliberate restart (leaving a story restarts the reader): saves progress, stops the
 * stream and the output (so it does not crackle), and notes a book on the card, and whether it was
 * playing, for resumeAfterRestart(). A stream from a server, music or narration is only stopped.
 */
void prepareRestart();
/** At boot: reopens the book prepareRestart() noted, playing or paused as it was. Once. Main loop. */
void resumeAfterRestart();

}  // namespace AudioPlayer

#endif  // INX_HAS_AUDIO_MODULE
