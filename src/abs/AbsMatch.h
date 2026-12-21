#pragma once

/**
 * @file AbsMatch.h
 * @brief Audiobooks on the card matched to Audiobookshelf, so they sync like downloads.
 *
 * A book copied to /audiobooks by hand (often a file downloaded from the server elsewhere) has no
 * link to its server item, so its place and listening never reach the server. AbsMatch links it:
 * it writes the .abs.json a download has (a folder's, or <file>.abs.json next to a single file),
 * marked as linked so removing it never deletes the user's files (AbsLocal::remove()).
 *
 * The matching uses the library copies cached on the card (AbsLibrary: every book's title, author,
 * duration and audio size), so it works offline:
 * - exactMatch(): the book's audio size equals one server book's exactly (the same file). The
 *   audiobook index links these by itself.
 * - candidates(): books with a similar title, the closest durations first, for the user to pick
 *   (the details page's Link to Audiobookshelf).
 *
 * service() keeps the library copies current: whenever Wi-Fi is up (at most every REFRESH_MS), the
 * libraries are fetched on the AbsWorker task, saved on the main loop, and the index links again.
 * Main loop only, apart from that fetch.
 */

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

#include "audio/AudiobookIndex.h"

namespace AbsMatch {

struct Candidate {
  std::string itemId;
  std::string title;
  std::string author;
  uint32_t durationSec = 0;
  uint64_t sizeBytes = 0;
  bool exactSize = false;  ///< the same audio size as the book on the card
};

/** The one server book whose audio size is exactly `sizeBytes`; false if none, or several. */
bool exactMatch(uint64_t sizeBytes, Candidate& out);
/** Server books that may be this one: similar title, nearest duration first (exact size first of all). */
std::vector<Candidate> candidates(const AudiobookIndex::Book& book, size_t max = 8);
/** True when there is a library copy to match against (the Audiobookshelf screen was opened, or service() ran). */
bool haveLibrary();

/** Links the book on the card to `candidate` (writes its sidecar). */
bool link(const AudiobookIndex::Book& book, const Candidate& candidate);
/** Removes a link made by link() (never a download's). */
bool unlink(const AudiobookIndex::Book& book);
/** The book's link: true and the item if it has one, and whether it was linked (not downloaded). */
bool linkOf(const AudiobookIndex::Book& book, std::string& itemId, bool& linkedByUser);

/**
 * Refreshes the library copies when Wi-Fi is up, and applies the result. Main loop.
 * idleScreen: the screen shown does no network work of its own (Home, Library, Audiobooks). Elsewhere
 * nothing starts and a finished fetch waits: the refresh's TLS connection took the internal RAM an
 * OPDS download needed, and saving and linking its result stalled the screen shown.
 */
void service(bool idleScreen);

}  // namespace AbsMatch

#endif  // INX_HAS_AUDIO_MODULE
