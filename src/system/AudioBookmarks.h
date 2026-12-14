/**
 * @file AudioBookmarks.h
 * @brief Audiobook bookmarks, saved on the card and kept in step with Audiobookshelf.
 */
#pragma once

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

#include "abs/AbsClient.h"

/**
 * Bookmarks follow Audiobookshelf's model: a bookmark is a title at a time in the book (seconds),
 * and the time is what names it, so a book has at most one bookmark at each time. They are kept
 * per book (the player's progress key) in /.system/audio_bookmarks.json.
 *
 * A book on an Audiobookshelf server (streamed, downloaded or linked; not podcast episodes, which
 * the server cannot bookmark) also has them there. Changes are made here first and marked pending;
 * a sync sends the pending ones (create, rename, delete) and then takes the server's list as the
 * truth, keeping only what is still pending on top of it. So a bookmark made offline goes up at the
 * next sync, and one deleted on another device goes here too.
 *
 * Main loop only (SD card).
 */
namespace AudioBookmarks {

enum class Pending : uint8_t {
  None,    ///< as on the server (or a book with no server)
  Create,  ///< not on the server yet
  Rename,  ///< its title is newer than the server's
};

struct Mark {
  double timeSeconds = 0.0;  ///< in the whole book; the bookmark's identity
  std::string title;
  uint64_t createdAtMs = 0;  ///< Unix ms, 0 when unknown
  Pending pending = Pending::None;

  uint32_t ms() const { return static_cast<uint32_t>(timeSeconds * 1000.0 + 0.5); }
};

/** The book's bookmarks, by time. */
std::vector<Mark> list(const std::string& key);

/**
 * Adds one at `ms` (whole seconds, as the apps make them); a bookmark already at that second gets
 * the new title. `server` is whether the book's bookmarks go to Audiobookshelf. Returns its time.
 */
double add(const std::string& key, uint32_t ms, const std::string& title, bool server);
void rename(const std::string& key, double timeSeconds, const std::string& title, bool server);
void remove(const std::string& key, double timeSeconds, bool server);

/** What a sync has to send for the book. */
struct Changes {
  std::vector<Abs::Bookmark> creates;  ///< create (the server renames one already at the time)
  std::vector<Abs::Bookmark> renames;
  std::vector<double> deletes;
  bool empty() const { return creates.empty() && renames.empty() && deletes.empty(); }
};
Changes pending(const std::string& key);

/**
 * After a sync: `sent` is what the server took, `server` its list now. Sent changes stop being
 * pending (unless changed again since), and the rest of the list becomes the server's.
 */
void applySync(const std::string& key, const Changes& sent, const std::vector<Abs::Bookmark>& server);

}  // namespace AudioBookmarks

#endif  // INX_HAS_AUDIO_MODULE
