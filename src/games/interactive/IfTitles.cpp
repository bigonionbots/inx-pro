/**
 * @file IfTitles.cpp
 * @brief Story titles for the Stories list.
 */
#include "IfTitles.h"

#if INX_HAS_IF

#include <SDCardManager.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "util/SdIoMutex.h"

namespace IfTitles {
namespace {

constexpr const char* FILE_PATH = "/games/if/.titles.tsv";

/** Tabs and line breaks would break the file: spaces instead. */
std::string clean(std::string s) {
  for (char& c : s) {
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  }
  return s;
}

uint32_t be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

/** The text of the first <tag>...</tag> in `xml`, its entities decoded; "" when absent. */
std::string element(const std::string& xml, const char* tag) {
  const std::string open = std::string("<") + tag + ">";
  const std::string close = std::string("</") + tag + ">";
  const size_t start = xml.find(open);
  if (start == std::string::npos) return "";
  const size_t from = start + open.size();
  const size_t end = xml.find(close, from);
  if (end == std::string::npos) return "";
  std::string raw = xml.substr(from, end - from);
  std::string out;
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] != '&') {
      out += raw[i];
      continue;
    }
    static const struct {
      const char* name;
      char c;
    } kEntities[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    bool matched = false;
    for (const auto& e : kEntities) {
      if (raw.compare(i, std::strlen(e.name), e.name) == 0) {
        out += e.c;
        i += std::strlen(e.name) - 1;
        matched = true;
        break;
      }
    }
    if (!matched) out += '&';
  }
  return out;
}

/** The Treaty of Babel's Z-code IFIDs from a story header (64 bytes): with and without checksum. */
void zcodeIfids(const uint8_t* h, std::vector<std::string>& ifids) {
  if (h[0] < 1 || h[0] > 8) return;
  char serial[7];
  for (int i = 0; i < 6; ++i) {
    const char c = static_cast<char>(h[0x12 + i]);
    serial[i] = std::isalnum(static_cast<unsigned char>(c)) ? c : '-';
  }
  serial[6] = '\0';
  const unsigned release = (static_cast<unsigned>(h[2]) << 8) | h[3];
  const unsigned checksum = (static_cast<unsigned>(h[0x1C]) << 8) | h[0x1D];
  char id[40];
  snprintf(id, sizeof(id), "ZCODE-%u-%s-%04X", release, serial, checksum);
  ifids.push_back(id);
  snprintf(id, sizeof(id), "ZCODE-%u-%s", release, serial);
  ifids.push_back(id);
}

/** An Inform UUID ("UUID://...//") anywhere in the file's first `length` bytes from `offset`. */
void uuidIfid(FsFile& file, const uint32_t offset, const uint32_t length, std::vector<std::string>& ifids) {
  constexpr size_t CHUNK = 4096;
  constexpr size_t KEEP = 48;  // the marker and its 36 characters, across a chunk boundary
  std::vector<char> scratch(CHUNK + KEEP);  // on the heap (PSRAM): not a static in internal RAM
  char* buffer = scratch.data();
  size_t carried = 0;
  uint32_t done = 0;
  file.seekSet(offset);
  while (done < length) {
    const size_t want = std::min<uint32_t>(CHUNK, length - done);
    const int got = file.read(buffer + carried, want);
    if (got <= 0) break;
    done += static_cast<uint32_t>(got);
    const size_t have = carried + static_cast<size_t>(got);
    for (size_t i = 0; i + 7 + 36 + 2 <= have; ++i) {
      if (std::memcmp(buffer + i, "UUID://", 7) != 0) continue;
      const char* id = buffer + i + 7;
      if (std::memcmp(id + 36, "//", 2) != 0) continue;
      ifids.insert(ifids.begin(), std::string(id, 36));  // the author's own: best
      return;
    }
    carried = std::min(have, KEEP);
    std::memmove(buffer, buffer + have - carried, carried);
  }
}

}  // namespace

std::map<std::string, Entry> load() {
  std::map<std::string, Entry> titles;
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(FILE_PATH, O_RDONLY);
  if (!file) return titles;
  std::string line;
  const auto take = [&titles](const std::string& l) {
    const size_t a = l.find('\t');
    if (a == std::string::npos) return;
    const size_t b = l.find('\t', a + 1);
    Entry e;
    e.title = l.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
    if (b != std::string::npos) e.author = l.substr(b + 1);
    titles[l.substr(0, a)] = e;
  };
  int c;
  while ((c = file.read()) >= 0) {
    if (c == '\n') {
      take(line);
      line.clear();
    } else if (c != '\r') {
      line += static_cast<char>(c);
    }
  }
  if (!line.empty()) take(line);
  file.close();
  return titles;
}

void record(const std::string& file, const std::string& title, const std::string& author) {
  std::map<std::string, Entry> titles = load();
  titles[file] = Entry{clean(title), clean(author)};
  SdIoMutex::Lock lock;
  FsFile out = SdMan.open(FILE_PATH, O_WRONLY | O_CREAT | O_TRUNC);
  if (!out) return;
  for (const auto& [name, e] : titles) {
    const std::string l = name + "\t" + e.title + "\t" + e.author + "\n";
    out.write(l.data(), l.size());
  }
  out.close();
}

bool identify(const std::string& path, Entry& out, std::vector<std::string>& ifids) {
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  uint8_t head[64] = {};
  if (file.read(head, sizeof(head)) != static_cast<int>(sizeof(head))) {
    file.close();
    return false;
  }
  uint32_t storyAt = 0;
  uint32_t storyLength = static_cast<uint32_t>(file.fileSize());
  if (std::memcmp(head, "FORM", 4) == 0 && std::memcmp(head + 8, "IFRS", 4) == 0) {
    // A Blorb: its metadata (IFmd, iFiction XML) may name the story; else its Z-code chunk.
    storyLength = 0;
    const uint32_t end = std::min<uint32_t>(8 + be32(head + 4), static_cast<uint32_t>(file.fileSize()));
    uint32_t at = 12;
    while (at + 8 <= end) {
      uint8_t chunk[8];
      file.seekSet(at);
      if (file.read(chunk, 8) != 8) break;
      const uint32_t length = be32(chunk + 4);
      if (std::memcmp(chunk, "IFmd", 4) == 0 && length < 64 * 1024) {
        std::string xml(length, '\0');
        if (file.read(&xml[0], length) == static_cast<int>(length)) {
          out.title = element(xml, "title");
          out.author = element(xml, "author");
          const std::string ifid = element(xml, "ifid");
          if (!ifid.empty()) ifids.insert(ifids.begin(), ifid);
        }
      } else if (std::memcmp(chunk, "ZCOD", 4) == 0) {
        storyAt = at + 8;
        storyLength = length;
      }
      at += 8 + length + (length & 1);
    }
    if (!out.title.empty()) {
      file.close();
      return true;
    }
    if (storyLength == 0) {
      file.close();
      return false;
    }
    file.seekSet(storyAt);
    if (file.read(head, sizeof(head)) != static_cast<int>(sizeof(head))) {
      file.close();
      return false;
    }
  }
  zcodeIfids(head, ifids);
  uuidIfid(file, storyAt, storyLength, ifids);
  file.close();
  return false;
}

}  // namespace IfTitles

#endif  // INX_HAS_IF
