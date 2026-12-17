/**
 * @file PlexClient.h
 * @brief Music from a Plex Media Server: sign-in with a plex.tv link code, the server, its library.
 *
 * Signing in uses plex.tv's PIN flow: startLink() gets a four-character code the user enters at
 * plex.tv/link, and checkLink() then yields the account token, without a password typed on the
 * reader. findServer() reads the account's servers (plex.tv resources) and keeps the first one
 * that answers, trying its local addresses before the remote and relay ones; its own access token
 * is what the library calls and the stream URLs carry.
 *
 * Everything here blocks on the network: call it from AbsWorker, never the main loop. The
 * settings file (/.system/plex.json) is read with begin() on the main loop and written under the
 * SD lock by whichever task signs in.
 */
#pragma once

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

namespace Plex {

struct Link {
  uint64_t id = 0;
  std::string code;  ///< "GKSH": entered at plex.tv/link
};

enum class LinkState : uint8_t { Waiting, Linked, Expired, Failed };

/** An artist, album or playlist. */
struct Item {
  std::string key;  ///< ratingKey
  std::string title;
  std::string subtitle;  ///< an album's artist and year, a playlist's track count
  std::string thumb;     ///< server path of its picture, "" when none
  uint32_t durationMs = 0;
};

struct Track {
  std::string key;  ///< ratingKey
  std::string title;
  std::string artist;
  std::string album;
  std::string albumArtist;  ///< the album's artist (a compilation's tracks name their own)
  std::string albumKey;     ///< the album's ratingKey
  int number = 0;           ///< its place on the album (0 when unknown)
  std::string thumb;        ///< the album's picture
  std::string partKey;      ///< the file on the server, /library/parts/...
  std::string container;    ///< "mp3", "mp4", "flac", ...
  uint32_t durationMs = 0;
  uint64_t size = 0;
  /** A file it can play: any (what the player does not decode, the server converts to MP3). */
  bool playable() const;
  /** A file the player decodes as it is (MP3, AAC in MP4). */
  bool decodable() const;
  /** Streamed through the server's converter: the data saver is on, or the player cannot decode it. */
  bool converted() const;
  /** The name the player picks its reader by: "<key>.mp3" or "<key>.m4a". */
  std::string fileName() const;
};

/** Loads the settings file. Main loop (SD). */
void begin();
bool signedIn();   ///< an account token is held
bool hasServer();  ///< and a server was found
std::string serverName();
std::string accountName();
/** Forgets the account and the server (and saves). Any task. */
void signOut();

bool startLink(Link& link, std::string& error);
/** Once Linked, the account token is kept (and saved). */
LinkState checkLink(const Link& link, std::string& error);
/** The account's first server that answers, kept (and saved). */
bool findServer(std::string& error);

enum class Browse : uint8_t { Albums, Artists, Playlists };
/**
 * A page of the music libraries' albums or artists, or the audio playlists, A to Z. `total` is how
 * many there are in all, for paging. `query`: only those whose title contains it (any case).
 */
bool list(Browse what, int start, int count, std::vector<Item>& out, int& total, std::string& error,
          const std::string& query = "");
/** An artist's albums. */
bool albumsOf(const std::string& artistKey, std::vector<Item>& out, std::string& error);
/** An album's tracks, or a playlist's (`playlist`). */
bool tracksOf(const std::string& key, bool playlist, std::vector<Track>& out, std::string& error);
/** One track by its ratingKey. */
bool track(const std::string& key, Track& out, std::string& error);

/**
 * Where the player streams a track from (the server's token in the query). Converted tracks
 * (Track::converted()) have "{offset}" in it, for the start in seconds.
 */
std::string streamUrl(const Track& track);
/** Where a download fetches it: the file itself if the player decodes it, else converted to MP3. */
std::string downloadUrl(const Track& track);
/**
 * Data saver (on unless turned off): every track streams converted on the server, as MP3 at
 * about 80-110 kbit/s and 32 kHz, instead of the original (FLAC is ~1000, MP3 up to 320). The
 * reader plays at 16 kHz, so nothing is lost; a slow connection keeps up. Saved.
 */
bool dataSaver();
void setDataSaver(bool on);
/** A picture (`thumb`) scaled on the server to `size` px square, as JPEG, saved to `path`. */
bool fetchPicture(const std::string& thumb, int size, const std::string& path, std::string& error);
/** The URL fetchPicture() reads (for the downloader, which writes on the main loop). */
std::string pictureUrl(const std::string& thumb, int size);

}  // namespace Plex

#endif  // INX_HAS_AUDIO_MODULE
