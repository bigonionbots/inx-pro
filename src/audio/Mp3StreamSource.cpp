/**
 * @file Mp3StreamSource.cpp
 * @brief An MP3 stream read straight through.
 */
#include "Mp3StreamSource.h"

#if INX_HAS_AUDIO_MODULE

#include <algorithm>
#include <cstring>

bool Mp3StreamSource::open(std::unique_ptr<AudioFile> file) {
  file_ = std::move(file);
  uint8_t head[10];
  int got = 0;
  while (got < 10) {
    const int n = file_->read(head + got, 10 - got);
    if (n <= 0) break;
    got += n;
  }
  if (got < 10) {
    error_ = "The stream ended at once";
    return false;
  }
  if (std::memcmp(head, "ID3", 3) == 0) {
    // ID3v2: a syncsafe size after the 10-byte header (plus a footer, if flagged). Skipped.
    uint32_t size = (static_cast<uint32_t>(head[6] & 0x7F) << 21) | (static_cast<uint32_t>(head[7] & 0x7F) << 14) |
                    (static_cast<uint32_t>(head[8] & 0x7F) << 7) | (head[9] & 0x7F);
    if (head[5] & 0x10) size += 10;
    uint8_t scratch[512];
    while (size > 0) {
      const int n = file_->read(scratch, std::min<uint32_t>(sizeof(scratch), size));
      if (n <= 0) {
        error_ = "The stream ended in its tag";
        return false;
      }
      size -= static_cast<uint32_t>(n);
    }
  } else {
    pending_.assign(head, head + 10);  // audio already: hand it on first
  }
  return true;
}

size_t Mp3StreamSource::read(uint8_t* out, const size_t max) {
  if (ended_ || max == 0) return 0;
  size_t given = 0;
  if (!pending_.empty()) {
    given = std::min(max, pending_.size());
    std::memcpy(out, pending_.data(), given);
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<long>(given));
    if (given == max) return given;
  }
  const int n = file_->read(out + given, max - given);
  if (n <= 0) {
    if (given == 0) ended_ = true;
    return given;
  }
  return given + static_cast<size_t>(n);
}

#endif  // INX_HAS_AUDIO_MODULE
