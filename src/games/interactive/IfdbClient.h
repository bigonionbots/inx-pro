/**
 * @file IfdbClient.h
 * @brief The Interactive Fiction Database (ifdb.org): search, a game's details, and downloading its
 *        Z-machine story to the card.
 */
#pragma once

#if INX_HAS_IF

#include <string>
#include <vector>

/**
 * IFDB's public JSON API (no key): search?json&game&searchfor=...&sortby=...&pg=N (100 games a page)
 * and viewgame?json&id=TUID. Requests go out with the reader's own User-Agent (Cloudflare refuses
 * clients without one) and one at a time, as IFDB asks of devices. Searches are limited to games
 * with a Z-machine file (`format:*z-code*`), the only stories the reader plays for now.
 *
 * Network calls block: run them on a worker task (AbsWorker), with Wi-Fi up (AbsWifi::Use).
 */
namespace Ifdb {

/** The lists the browser offers before a search. */
enum class Sort : uint8_t { TopRated, MostRated, Newest, Random };

struct Game {
  std::string tuid;
  std::string title;
  std::string author;
  std::string year;     ///< "1998", or "" when unknown
  float rating = 0.0f;  ///< stars, 0..5 (0: none yet)
  int ratings = 0;
  int minutes = 0;  ///< play time, 0 when unknown
};

struct Download {
  std::string url;
  std::string title;   ///< the file name, usually
  std::string format;  ///< "zcode", "blorb/zcode", "zip"
};

struct Details {
  Game game;
  std::string genre;
  std::string description;  ///< plain text, paragraphs split by '\n'
  std::vector<std::string> tags;
  std::vector<Download> downloads;  ///< Z-machine story files (or archives holding one)
  bool otherFormats = false;        ///< it has game files the reader cannot play (Glulx, TADS, ...)
};

/**
 * One page of games. `query` is free text ("" for the whole catalogue); `shortOnly` keeps games of
 * under an hour. False with `error` on failure.
 */
bool search(const std::string& query, Sort sort, bool shortOnly, int page, std::vector<Game>& out, std::string& error);
bool details(const std::string& tuid, Details& out, std::string& error);
/**
 * Downloads `download` into /games/if (an archive is unpacked: its Z-machine files kept, the rest
 * dropped). `storyPath` is the story's path on the card. Holds the SD lock while it writes.
 */
bool fetch(const Download& download, std::string& storyPath, std::string& error);
/**
 * The game an IFID names (see IfTitles). True with `game` filled; false with `error` empty when
 * IFDB does not know it, with `error` set when it could not be asked.
 */
bool lookup(const std::string& ifid, Game& game, std::string& error);

}  // namespace Ifdb

#endif  // INX_HAS_IF
