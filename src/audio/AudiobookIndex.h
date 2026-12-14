#pragma once

/**
 * @file AudiobookIndex.h
 * @brief The audiobooks on the card, with what their files say about them.
 *
 * Every entry of /audiobooks is a book: a single audio file (.m4b, .m4a, .mp3, ...) or a folder
 * of them, played in natural order as its tracks. For each book the index keeps what its tags say
 * (AudioTags: the book is the album, the author the artist, the narrator the composer), its
 * duration, chapters (the file's own; one per track for a folder without them) and cover (the
 * file's embedded art, else cover/folder images in the folder). Audiobookshelf downloads keep the
 * server's title, author and chapters, and its cover; so do books linked to the server (AbsMatch,
 * which links a book by itself when its audio size is exactly a server book's).
 *
 * Reading a book's tags opens its files, so it is done once: the index is cached on the card
 * (/.metadata/audio/index.json, details in /.metadata/audio/<id>.json, extracted covers next to
 * them) and a refresh only reads books that are new or changed (by size and modification time).
 *
 * A book's id is a hash of its lowercase path, so it stays the same across a rename that only
 * changes case (as /Audiobooks to /audiobooks). Main loop only: it reads the card (SdIoMutex).
 */

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

#include "AudioChapter.h"

namespace AudiobookIndex {

constexpr const char* DIRECTORY = "/audiobooks";

struct Book {
  std::string id;    ///< 16 hex digits, from the lowercase path
  std::string path;  ///< the file, or the folder of tracks
  bool folder = false;
  std::string title;
  std::string author;
  std::string narrator;
  std::string year;
  std::string genre;
  std::string coverPath;  ///< an image on the card, "" if the book has none
  std::string absItemId;  ///< downloaded from Audiobookshelf, else ""
  uint32_t durationMs = 0;
  uint64_t sizeBytes = 0;  ///< its audio files together (what Audiobookshelf's media size counts)
  uint16_t trackCount = 0;
  uint16_t chapterCount = 0;
  uint32_t stamp = 0;  ///< sizes and modification times of its files, to see a change
};

struct Track {
  std::string path;
  std::string title;  ///< its title tag, else its file name
  uint32_t startMs = 0;
  uint32_t durationMs = 0;
};

struct Details {
  std::string description;
  std::vector<Track> tracks;
  std::vector<AudioChapter> chapters;  ///< in the whole book
};

/**
 * The books, sorted by title. `refresh` looks at the card first (reading only new or changed books;
 * the first scan of a large library takes a while); without it, what the last refresh found.
 */
std::vector<Book> books(bool refresh = true);
/** The book with this id, or whose path is `path` (any case); false if none. No refresh. */
bool find(const std::string& idOrPath, Book& out);
/** The book's tracks, chapters and description (from the cache, read again if missing). */
bool details(const Book& book, Details& out);

/** The book is read again at the next refresh (its .abs.json changed: linked or unlinked). */
void invalidate(const std::string& id);
/**
 * Links every book not yet linked whose audio size is exactly one Audiobookshelf book's
 * (AbsMatch::exactMatch()), then refreshes; books() does it after each scan. Main loop.
 */
void linkMatches();

/** `path` with a leading /audiobooks in any case written as DIRECTORY (saved paths from /Audiobooks). */
std::string canonicalPath(const std::string& path);
/** The id of the book at `path`. */
std::string idFor(const std::string& path);

/** "Part 2" before "Part 10", case-insensitive. */
bool naturalLess(const std::string& a, const std::string& b);
/** The playable files in `folder`, in natural order (full paths). Caller holds SdIoMutex. */
std::vector<std::string> audioFiles(const std::string& folder);
/** A cover image in `folder` (cover/folder names first), "" if none. */
std::string folderCover(const std::string& folder);

}  // namespace AudiobookIndex

#endif  // INX_HAS_AUDIO_MODULE
