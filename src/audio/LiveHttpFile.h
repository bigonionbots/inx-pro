#pragma once

/**
 * @file LiveHttpFile.h
 * @brief AudioFile over one plain HTTP GET, read straight through: a stream made as it is sent.
 *
 * For audio a server converts while it sends it (Plex's transcoder): such a reply has no length
 * and takes no ranges, so HttpAudioFile (which fetches ranges and needs the size) cannot read it.
 * This one only goes forward: seekSet() to a later position reads and drops the bytes between,
 * an earlier one fails. Seeking within the track is the server's job (a new request that starts
 * later). fileSize() is 0: unknown. Blocking: a network task only.
 */

#if INX_HAS_AUDIO_MODULE

#include <atomic>
#include <cstdint>
#include <string>

#include "audio/AudioFile.h"

struct esp_http_client;

class LiveHttpFile final : public AudioFile {
 public:
  explicit LiveHttpFile(std::string url);
  ~LiveHttpFile() override;

  /** Sends the request; false with `error` unless the server answers 200. */
  bool open(std::string& error);
  /** Reads give up at once (the player stopping or seeking). Any task. */
  void cancel() { cancelled_ = true; }

  bool seekSet(uint64_t position) override;
  int read(void* buffer, size_t length) override;
  uint64_t fileSize() override { return 0; }

  /** A read stopped on a network error rather than the end of the stream. */
  bool failed() const { return failed_; }
  bool cancelled() const { return cancelled_; }
  const std::string& lastError() const { return lastError_; }

 private:
  std::string url_;
  esp_http_client* client_ = nullptr;
  uint64_t position_ = 0;
  std::atomic<bool> cancelled_{false};
  bool failed_ = false;
  bool ended_ = false;
  std::string lastError_;
};

#endif  // INX_HAS_AUDIO_MODULE
