/**
 * @file Mp3Source.cpp
 * @brief Definitions for Mp3Source.
 */

#include "Mp3Source.h"

#if INX_HAS_AUDIO_MODULE

#include <algorithm>
#include <cstring>

namespace {

constexpr uint32_t SYNC_SEARCH_BYTES = 128 * 1024;
constexpr size_t SCAN_WINDOW = 4096;  // the size of Mp3Source::scanWindow_
constexpr uint32_t NOT_FOUND = UINT32_MAX;

constexpr uint16_t BITRATE_MPEG1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
constexpr uint16_t BITRATE_MPEG2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
constexpr uint32_t SAMPLE_RATE_MPEG1[3] = {44100, 48000, 32000};

uint32_t be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint32_t syncsafe(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0] & 0x7F) << 21) | ((p[1] & 0x7F) << 14) | ((p[2] & 0x7F) << 7) | (p[3] & 0x7F);
}

/** Appends code point `c` to `out` as UTF-8. */
void appendUtf8(std::string& out, const uint32_t c) {
  if (c < 0x80) {
    out += static_cast<char>(c);
  } else if (c < 0x800) {
    out += static_cast<char>(0xC0 | (c >> 6));
    out += static_cast<char>(0x80 | (c & 0x3F));
  } else if (c < 0x10000) {
    out += static_cast<char>(0xE0 | (c >> 12));
    out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (c & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (c >> 18));
    out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (c & 0x3F));
  }
}

/**
 * ID3v2 text in `encoding` (0 ISO-8859-1, 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8) to UTF-8, up to the
 * first terminator; `used` gets the bytes consumed, the terminator included.
 */
std::string decodeId3(const uint8_t encoding, const uint8_t* p, const size_t n, size_t* used = nullptr) {
  std::string out;
  size_t i = 0;
  if (encoding == 1 || encoding == 2) {
    bool bigEndian = encoding == 2;
    if (encoding == 1 && n >= 2) {
      if (p[0] == 0xFF && p[1] == 0xFE) {
        bigEndian = false;
        i = 2;
      } else if (p[0] == 0xFE && p[1] == 0xFF) {
        bigEndian = true;
        i = 2;
      }
    }
    while (i + 1 < n) {
      uint32_t u = bigEndian ? (p[i] << 8 | p[i + 1]) : (p[i + 1] << 8 | p[i]);
      i += 2;
      if (u == 0) break;
      if (u >= 0xD800 && u < 0xDC00 && i + 1 < n) {
        const uint32_t low = bigEndian ? (p[i] << 8 | p[i + 1]) : (p[i + 1] << 8 | p[i]);
        if (low >= 0xDC00 && low < 0xE000) {
          u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
          i += 2;
        }
      }
      appendUtf8(out, u);
    }
  } else {
    while (i < n && p[i] != 0) {
      if (encoding == 0) {
        appendUtf8(out, p[i]);
      } else {
        out += static_cast<char>(p[i]);
      }
      ++i;
    }
    if (i < n) ++i;  // the terminator
  }
  if (used) *used = i;
  return out;
}

}  // namespace

std::string Mp3Source::readId3Text(const uint32_t at, const uint32_t size, const size_t max) {
  if (size < 2) return "";
  std::string raw(std::min<size_t>(size, max), '\0');
  if (!file_->seekSet(at) ||
      file_->read(reinterpret_cast<uint8_t*>(&raw[0]), raw.size()) != static_cast<int>(raw.size()))
    return "";
  const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
  return decodeId3(p[0], p + 1, raw.size() - 1);
}

void Mp3Source::parseId3(uint32_t at, const uint32_t end, const uint8_t version) {
  const bool v22 = version == 2;
  const uint32_t headerBytes = v22 ? 6 : 10;
  struct Field {
    const char* v23;
    const char* v22;
    std::string* out;
    size_t max;
  };
  const Field fields[] = {
      {"TIT2", "TT2", &tags_.title, 400},    {"TALB", "TAL", &tags_.album, 400},
      {"TPE1", "TP1", &tags_.artist, 400},   {"TPE2", "TP2", &tags_.albumArtist, 400},
      {"TCOM", "TCM", &tags_.composer, 400}, {"TYER", "TYE", &tags_.year, 40},
      {"TDRC", "", &tags_.year, 40},         {"TCON", "TCO", &tags_.genre, 200},
  };
  constexpr size_t MAX_CHAPTERS = 1000;
  uint8_t head[10];
  while (at + headerBytes <= end) {
    if (!file_->seekSet(at) || file_->read(head, headerBytes) != static_cast<int>(headerBytes)) return;
    if (head[0] == 0) return;  // padding
    char id[5] = {};
    std::memcpy(id, head, v22 ? 3 : 4);
    uint32_t size;
    if (v22) {
      size = (static_cast<uint32_t>(head[3]) << 16) | (head[4] << 8) | head[5];
    } else if (version == 4) {
      size = syncsafe(head + 4);
    } else {
      size = be32(head + 4);
    }
    const uint32_t payload = at + headerBytes;
    if (size == 0 || payload + size > end) return;
    uint32_t data = payload, dataSize = size;
    if (!v22) {
      const uint8_t flags = head[9];
      // v2.4: compressed (0x08) or encrypted (0x04) frames are skipped; a data length indicator
      // (0x01) puts 4 bytes in front of the data.
      if (version == 4 && (flags & 0x0C)) {
        at = payload + size;
        continue;
      }
      if (version == 3 && (flags & 0xC0)) {  // v2.3 compressed / encrypted
        at = payload + size;
        continue;
      }
      if (version == 4 && (flags & 0x01) && dataSize > 4) {
        data += 4;
        dataSize -= 4;
      }
    }

    for (const Field& field : fields) {
      const char* want = v22 ? field.v22 : field.v23;
      if (want[0] && std::strcmp(id, want) == 0 && field.out->empty())
        *field.out = readId3Text(data, dataSize, field.max);
    }
    if (std::strcmp(id, v22 ? "COM" : "COMM") == 0 && tags_.description.empty() && dataSize > 4) {
      // Encoding, language (3), a short description (terminated), then the text.
      std::string raw(std::min<uint32_t>(dataSize, 2400), '\0');
      if (file_->seekSet(data) &&
          file_->read(reinterpret_cast<uint8_t*>(&raw[0]), raw.size()) == static_cast<int>(raw.size())) {
        const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
        size_t used = 0;
        decodeId3(p[0], p + 4, raw.size() - 4, &used);
        tags_.description = decodeId3(p[0], p + 4 + used, raw.size() - 4 - used);
      }
    } else if (std::strcmp(id, v22 ? "PIC" : "APIC") == 0 && dataSize > 4) {
      // v2.3/4: encoding, MIME type (terminated), picture type, description, image.
      // v2.2: encoding, a 3-letter format, picture type, description, image.
      uint8_t raw[300];
      const uint32_t got = std::min<uint32_t>(dataSize, sizeof(raw));
      if (file_->seekSet(data) && file_->read(raw, got) == static_cast<int>(got)) {
        size_t i = 1;
        bool png = false;
        if (v22) {
          png = got > 4 && (raw[1] == 'P' || raw[1] == 'p');
          i = 4;
        } else {
          const size_t start = i;
          while (i < got && raw[i] != 0) ++i;
          const std::string mime(reinterpret_cast<const char*>(raw + start), i - start);
          png = mime.find("png") != std::string::npos || mime.find("PNG") != std::string::npos;
          ++i;
        }
        if (i < got) {
          const uint8_t pictureType = raw[i++];
          size_t used = 0;
          decodeId3(raw[0], raw + i, got - i, &used);
          i += used;
          // The front cover (3) wins over any other picture.
          if (i < got && (coverLength_ == 0 || (pictureType == 3 && coverType_ != 3))) {
            coverOffset_ = data + i;
            coverLength_ = dataSize - static_cast<uint32_t>(i);
            coverPng_ = png;
            coverType_ = pictureType;
          }
        }
      }
    } else if (!v22 && std::strcmp(id, "CHAP") == 0 && chapters_.size() < MAX_CHAPTERS) {
      // Element id (terminated), start ms, end ms, start offset, end offset, then sub-frames (TIT2).
      std::string raw(std::min<uint32_t>(dataSize, 600), '\0');
      if (file_->seekSet(data) &&
          file_->read(reinterpret_cast<uint8_t*>(&raw[0]), raw.size()) == static_cast<int>(raw.size())) {
        const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
        size_t i = 0;
        while (i < raw.size() && p[i] != 0) ++i;
        ++i;
        if (i + 16 <= raw.size()) {
          AudioChapter chapter;
          chapter.startMs = be32(p + i);
          i += 16;
          while (i + 10 <= raw.size()) {
            const uint32_t subSize = version == 4 ? syncsafe(p + i + 4) : be32(p + i + 4);
            if (std::memcmp(p + i, "TIT2", 4) == 0 && subSize > 1 && i + 10 + subSize <= raw.size()) {
              chapter.title = decodeId3(p[i + 10], p + i + 11, subSize - 1);
              break;
            }
            if (subSize == 0) break;
            i += 10 + subSize;
          }
          chapters_.push_back(chapter);
        }
      }
    }
    at = payload + size;
  }
}

Mp3Source::FrameHeader Mp3Source::parseHeader(const uint8_t* b) {
  FrameHeader h;
  if (b[0] != 0xFF || (b[1] & 0xE0) != 0xE0) return h;
  const uint8_t version = (b[1] >> 3) & 3;  // 0: 2.5, 1: reserved, 2: 2, 3: 1
  const uint8_t layer = (b[1] >> 1) & 3;    // 1: layer III
  const uint8_t bitrateIndex = (b[2] >> 4) & 0xF;
  const uint8_t rateIndex = (b[2] >> 2) & 3;
  if (version == 1 || layer != 1 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return h;
  h.mpeg1 = version == 3;
  h.mono = ((b[3] >> 6) & 3) == 3;
  h.sampleRate = SAMPLE_RATE_MPEG1[rateIndex] >> (h.mpeg1 ? 0 : (version == 2 ? 1 : 2));
  h.bitrateKbps = h.mpeg1 ? BITRATE_MPEG1[bitrateIndex] : BITRATE_MPEG2[bitrateIndex];
  h.samplesPerFrame = h.mpeg1 ? 1152 : 576;
  const uint32_t padding = (b[2] >> 1) & 1;
  h.frameBytes = (h.samplesPerFrame / 8) * h.bitrateKbps * 1000 / h.sampleRate + padding;
  h.valid = h.frameBytes > 4;
  return h;
}

uint32_t Mp3Source::findFrame(uint32_t from, const uint32_t limit) {
  uint8_t* window = scanWindow_;  // on the heap: the caller may be deep on the main loop's 8 KB stack
  const uint32_t stop = std::min(dataEnd_, from + limit);
  while (from + 4 < stop) {
    file_->seekSet(from);
    const int got = file_->read(window, SCAN_WINDOW);
    if (got < 8) return 0;
    for (int i = 0; i + 4 <= got; ++i) {
      const FrameHeader h = parseHeader(window + i);
      if (!h.valid || (sampleRate_ && h.sampleRate != sampleRate_)) continue;
      // Confirm with the next header, so a stray 0xFFE in the data is not taken for a frame.
      uint8_t next[4];
      const uint32_t nextOffset = from + i + h.frameBytes;
      if (nextOffset + 4 > dataEnd_) return from + i;
      file_->seekSet(nextOffset);
      if (file_->read(next, 4) == 4) {
        const FrameHeader n = parseHeader(next);
        if (n.valid && n.sampleRate == h.sampleRate) return from + i;
      }
    }
    from += static_cast<uint32_t>(got) - 3;
  }
  return NOT_FOUND;
}

void Mp3Source::readVbrHeader(const FrameHeader& first) {
  uint8_t frame[200];
  file_->seekSet(dataStart_);
  const int got = file_->read(frame, sizeof(frame));
  const uint32_t sideInfo = first.mpeg1 ? (first.mono ? 17 : 32) : (first.mono ? 9 : 17);
  const uint32_t xing = 4 + sideInfo;
  if (got >= static_cast<int>(xing + 8) &&
      (std::memcmp(frame + xing, "Xing", 4) == 0 || std::memcmp(frame + xing, "Info", 4) == 0)) {
    const uint32_t flags = be32(frame + xing + 4);
    uint32_t at = xing + 8;
    if ((flags & 1) && got >= static_cast<int>(at + 4)) {
      vbrFrames_ = be32(frame + at);
      at += 4;
    }
    if ((flags & 2) && got >= static_cast<int>(at + 4)) {
      vbrBytes_ = be32(frame + at);
      at += 4;
    }
    if ((flags & 4) && got >= static_cast<int>(at + 100)) {
      std::memcpy(toc_, frame + at, sizeof(toc_));
      hasToc_ = true;
    }
    // The Xing frame is silent padding; start playback after it.
    dataStart_ += first.frameBytes;
    return;
  }
  if (got >= 4 + 32 + 18 && std::memcmp(frame + 36, "VBRI", 4) == 0) {
    vbrBytes_ = be32(frame + 36 + 10);
    vbrFrames_ = be32(frame + 36 + 14);
    dataStart_ += first.frameBytes;
  }
}

bool Mp3Source::open(std::unique_ptr<AudioFile> file) {
  file_ = std::move(file);
  if (!file_) {
    error_ = "cannot open file";
    return false;
  }
  dataEnd_ = static_cast<uint32_t>(file_->fileSize());

  uint8_t head[10];
  if (file_->read(head, sizeof(head)) == sizeof(head) && std::memcmp(head, "ID3", 3) == 0) {
    const uint32_t size = syncsafe(head + 6);
    dataStart_ = 10 + size + ((head[5] & 0x10) ? 10 : 0);
    const uint8_t version = head[3];
    // Tags written unsynchronised (flag 0x80) are rare and would need un-escaping: skipped.
    if (version >= 2 && version <= 4 && !(head[5] & 0x80)) {
      uint32_t from = 10;
      if (version >= 3 && (head[5] & 0x40)) {  // an extended header
        uint8_t ext[4];
        if (file_->seekSet(10) && file_->read(ext, 4) == 4) from += version == 4 ? syncsafe(ext) : be32(ext) + 4;
      }
      parseId3(from, 10 + size, version);
      std::sort(chapters_.begin(), chapters_.end(),
                [](const AudioChapter& a, const AudioChapter& b) { return a.startMs < b.startMs; });
    }
  }
  if (dataEnd_ > 128) {
    uint8_t tag[3];
    file_->seekSet(dataEnd_ - 128);
    if (file_->read(tag, 3) == 3 && std::memcmp(tag, "TAG", 3) == 0) dataEnd_ -= 128;
  }

  const uint32_t first = findFrame(dataStart_, SYNC_SEARCH_BYTES);
  if (first == NOT_FOUND) {
    error_ = "no MP3 frames found";
    return false;
  }
  uint8_t bytes[4] = {};
  file_->seekSet(first);
  file_->read(bytes, 4);
  const FrameHeader header = parseHeader(bytes);
  if (!header.valid) {
    error_ = "not an MP3 (layer III) file";
    return false;
  }
  dataStart_ = first;
  sampleRate_ = header.sampleRate;
  readVbrHeader(header);

  if (vbrFrames_ > 0) {
    durationMs_ =
        static_cast<uint32_t>(static_cast<uint64_t>(vbrFrames_) * header.samplesPerFrame * 1000 / header.sampleRate);
  } else {
    durationMs_ = static_cast<uint32_t>(static_cast<uint64_t>(dataEnd_ - dataStart_) * 8 / header.bitrateKbps);
  }
  position_ = dataStart_;
  file_->seekSet(position_);
  return true;
}

uint32_t Mp3Source::seek(const uint32_t ms) {
  if (ms == 0 || durationMs_ == 0) {
    position_ = dataStart_;
    file_->seekSet(position_);
    return 0;
  }
  const uint32_t target = std::min(ms, durationMs_);
  const double fraction = static_cast<double>(target) / durationMs_;
  const uint32_t span = dataEnd_ - dataStart_;
  uint32_t offset;
  if (hasToc_) {
    const double percent = fraction * 100.0;
    const int index = std::min(99, static_cast<int>(percent));
    const double a = toc_[index];
    const double b = index < 99 ? toc_[index + 1] : 256.0;
    const double tocValue = a + (b - a) * (percent - index);
    const uint32_t bytes = vbrBytes_ ? vbrBytes_ : span;
    offset = dataStart_ + static_cast<uint32_t>(tocValue / 256.0 * bytes);
  } else {
    offset = dataStart_ + static_cast<uint32_t>(fraction * span);
  }
  const uint32_t frame = findFrame(std::min(offset, dataEnd_), 64 * 1024);
  position_ = frame == NOT_FOUND ? dataEnd_ : frame;
  file_->seekSet(position_);
  return target;
}

size_t Mp3Source::read(uint8_t* out, const size_t max) {
  if (position_ >= dataEnd_) return 0;
  const size_t want = std::min<size_t>(max, dataEnd_ - position_);
  file_->seekSet(position_);
  const int got = file_->read(out, want);
  if (got <= 0) {
    position_ = dataEnd_;
    return 0;
  }
  position_ += static_cast<uint32_t>(got);
  return static_cast<size_t>(got);
}

#endif  // INX_HAS_AUDIO_MODULE
