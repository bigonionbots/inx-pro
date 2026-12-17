#pragma once

/**
 * @file Mp3StreamSource.h
 * @brief An MP3 stream read straight through (a LiveHttpFile from a server's converter).
 *
 * Mp3Source reads a file in any order (its tags, its end, a VBR table); a stream made as it is
 * sent has no such access. This one skips a leading ID3v2 tag and passes the rest through to the
 * decoder, which finds the frames itself. The duration is told (the server's figure for the
 * track), and the stream already starts where it was asked to (the request carried the offset),
 * so seek() only reports that position.
 */

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <vector>

#include "audio/AudioSource.h"

class Mp3StreamSource final : public AudioSource {
 public:
  /** `startMs`: where in the track the stream begins; `durationMs`: the whole track's. */
  Mp3StreamSource(uint32_t startMs, uint32_t durationMs) : startMs_(startMs), durationMs_(durationMs) {}

  bool open(std::unique_ptr<AudioFile> file) override;
  audiolink::Codec codec() const override { return audiolink::Codec::Mp3; }
  uint32_t durationMs() const override { return durationMs_; }
  uint32_t seek(uint32_t ms) override {
    (void)ms;
    return startMs_;
  }
  size_t read(uint8_t* out, size_t max) override;
  bool atEnd() const override { return ended_; }
  AudioFile* file() { return file_.get(); }

 private:
  std::unique_ptr<AudioFile> file_;
  std::vector<uint8_t> pending_;  // read while looking for a tag, not yet handed on
  uint32_t startMs_;
  uint32_t durationMs_;
  bool ended_ = false;
};

#endif  // INX_HAS_AUDIO_MODULE
