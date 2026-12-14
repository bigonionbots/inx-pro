#pragma once

/**
 * @file Mp3Source.h
 * @brief MP3 files: reads the ID3v2 tag (text, cover art, chapters), finds the duration (Xing/Info/VBRI header or CBR
 * estimate), seeks through the Xing TOC when there is one, and passes the frames through untouched.
 */

#if INX_HAS_AUDIO_MODULE

#include "AudioSource.h"

class Mp3Source final : public AudioSource {
 public:
  bool open(std::unique_ptr<AudioFile> file) override;
  audiolink::Codec codec() const override { return audiolink::Codec::Mp3; }
  uint32_t durationMs() const override { return durationMs_; }
  uint32_t seek(uint32_t ms) override;
  size_t read(uint8_t* out, size_t max) override;
  bool atEnd() const override { return position_ >= dataEnd_; }
  /** ID3v2 CHAP frames, when the file has them. */
  const std::vector<AudioChapter>& chapters() const override { return chapters_; }
  /** ID3v2 APIC (the front cover if there are several): JPEG or PNG. */
  bool embeddedCover(uint64_t& offset, uint32_t& length, bool& png) const override {
    if (coverLength_ == 0) return false;
    offset = coverOffset_;
    length = coverLength_;
    png = coverPng_;
    return true;
  }

 private:
  struct FrameHeader {
    bool valid = false;
    bool mpeg1 = false;
    bool mono = false;
    uint32_t sampleRate = 0;
    uint32_t bitrateKbps = 0;
    uint32_t frameBytes = 0;
    uint32_t samplesPerFrame = 0;
  };

  static FrameHeader parseHeader(const uint8_t* bytes);
  /** First offset >= from where two consecutive frame headers check out; UINT32_MAX if none. */
  uint32_t findFrame(uint32_t from, uint32_t limit);
  void readVbrHeader(const FrameHeader& first);
  /** The ID3v2 frames between `from` and `end` (tag version 2, 3 or 4). */
  void parseId3(uint32_t from, uint32_t end, uint8_t version);
  /** A text frame's payload (encoding byte first) as UTF-8, at most `max` bytes of it read. */
  std::string readId3Text(uint32_t at, uint32_t size, size_t max);

  std::unique_ptr<AudioFile> file_;
  uint32_t dataStart_ = 0;  ///< first frame
  uint32_t dataEnd_ = 0;    ///< before an ID3v1 tag
  uint32_t position_ = 0;
  uint32_t durationMs_ = 0;
  uint32_t sampleRate_ = 0;
  uint32_t vbrFrames_ = 0;
  uint32_t vbrBytes_ = 0;
  bool hasToc_ = false;
  uint8_t toc_[100] = {};
  std::vector<AudioChapter> chapters_;
  uint64_t coverOffset_ = 0;
  uint32_t coverLength_ = 0;
  bool coverPng_ = false;
  uint8_t coverType_ = 0xFF;       ///< APIC picture type of the cover kept (3: front cover)
  uint8_t scanWindow_[4096] = {};  ///< findFrame()'s window (SCAN_WINDOW in the .cpp)
};

#endif  // INX_HAS_AUDIO_MODULE
