/**
 * @file MusicLibrary.h
 * @brief Music on the card (/music) and the recently played list, for Apps -> Music.
 *
 * An album is a folder of audio files (MP3, M4A): /music/<Artist>/<Album>, or any folder the user
 * copies in, one or two levels down. A download from Plex also leaves .album.json in it (its
 * title, artist and tracks with their lengths, so Now Playing has a track list from the start).
 *
 * Every function here touches the card: main loop only (it takes the SD lock).
 */
#pragma once

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

namespace MusicLibrary {

constexpr const char* ROOT = "/music";
constexpr const char* SIDECAR = ".album.json";

struct Album {
  std::string path;  ///< its folder
  std::string title;
  std::string artist;  ///< "" when unknown
};

/** A downloaded track, as .album.json lists it. */
struct Track {
  std::string file;  ///< in the album's folder
  std::string title;
  std::string key;  ///< Plex ratingKey ("" for files copied in)
  uint32_t durationMs = 0;
};

/** What the recently played list keeps. */
struct Recent {
  enum class Kind : uint8_t { PlexAlbum, PlexPlaylist, Device };
  Kind kind = Kind::Device;
  std::string key;  ///< Plex ratingKey, or the folder for Device
  std::string title;
  std::string subtitle;
  std::string thumb;  ///< Plex picture path ("" for Device)
};

/** "/music/Green Day/21st Century Breakdown": names made safe for the card. */
std::string folderFor(const std::string& artist, const std::string& album);
/** A file name for a track: "03 Know Your Enemy.mp3". */
std::string fileFor(int number, const std::string& title, const std::string& extension);

/** The albums on the card, by artist then title. */
std::vector<Album> scan();
/**
 * A finished download's tracks (from .album.json); false when the folder has none. `full`: the
 * whole album or playlist is there (not only tracks downloaded one at a time).
 */
bool downloaded(const std::string& folder, std::vector<Track>& tracks, bool* full = nullptr,
                std::string* plexKey = nullptr);
/**
 * Records `tracks` as on the card in .album.json. `full`: they are the whole album; otherwise they
 * join the tracks it lists already (single tracks downloaded one by one), in file name order.
 */
bool recordDownload(const std::string& folder, const std::string& title, const std::string& artist,
                    const std::vector<Track>& tracks, bool full, const std::string& plexKey);
/**
 * Where a Plex album or playlist (`plexKey`) goes on the card: folderFor(), unless another one of
 * the same name is there already ("21st Century Breakdown" twice), then "<name> (<key>)".
 */
std::string folderForPlex(const std::string& artist, const std::string& title, const std::string& plexKey);

std::vector<Recent> recent();
/** To the front of the list (at most 10). */
void played(const Recent& entry);

}  // namespace MusicLibrary

#endif  // INX_HAS_AUDIO_MODULE
