/**
 * @file MusicDownload.h
 * @brief Downloads a Plex album into /music, in the background, whatever screen is open.
 *
 * As AbsDownloader does: a network task reads the files into a few PSRAM buffers and service(),
 * on the main loop, writes them to the card (SD access from another task would race the reader).
 * One album at a time. Files already on the card at their full size are skipped, so starting the
 * same album again after a cancel or a failure carries on; a partly written file starts over.
 */
#pragma once

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>
#include <vector>

#include "plex/MusicLibrary.h"

namespace MusicDownload {

struct File {
  std::string url;
  std::string name;   ///< in the album's folder
  uint64_t size = 0;  ///< 0: unknown (the cover picture): read to the end
};

struct Status {
  bool active = false;
  bool done = false;  ///< the last one finished
  std::string error;  ///< why the last one stopped, "" if it did not fail
  std::string key;    ///< the album's Plex key
  std::string title;
  int file = 0;  ///< 0-based, being fetched
  int files = 0;
  uint64_t doneBytes = 0;
  uint64_t totalBytes = 0;
  uint32_t bytesPerSecond = 0;
};

/**
 * Starts `files` into `folder`; `tracks` is what .album.json records once all are in (`full`: the
 * whole album, else they join what it lists). `key` names it for status(). False with `error` if
 * one is already running or memory is short. `plexKey`: the album or playlist it belongs to,
 * recorded with it. Main loop.
 */
bool start(const std::string& key, const std::string& title, const std::string& artist, const std::string& folder,
           const std::vector<File>& files, const std::vector<MusicLibrary::Track>& tracks, bool full,
           const std::string& plexKey, std::string& error);
/** Stops it (AbsQueue's pause and remove); what is on the card stays, and start() skips it. */
void cancel();
/** Writes what came in. Every main loop. */
void service();
/** Main loop, before USB detaches the volume. Flush the open file's directory entry too. */
bool syncForUsb();
Status status();
/** status().active without copying the rest (the header icon checks it every loop). Any task. */
bool active();

}  // namespace MusicDownload

#endif  // INX_HAS_AUDIO_MODULE
