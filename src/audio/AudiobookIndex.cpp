/**
 * @file AudiobookIndex.cpp
 * @brief Definitions for AudiobookIndex (see AudiobookIndex.h).
 */

#include "AudiobookIndex.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>

#include "AudioSource.h"
#include "abs/AbsCovers.h"
#include "abs/AbsLocal.h"
#include "abs/AbsMatch.h"
#include "util/SdIoMutex.h"

namespace AudiobookIndex {
namespace {

constexpr const char* CACHE_DIRECTORY = "/.metadata/audio";
constexpr const char* INDEX_FILE = "/.metadata/audio/index.json";
/** Bumped when the index or details layout changes: older caches are read again from the files. */
constexpr int CACHE_VERSION = 4;  // 4: sizeBytes

std::vector<Book> cached;
bool cacheLoaded = false;

std::string lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
  return text;
}

std::string baseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0) name.erase(dot);
  return name;
}

bool isImageName(const std::string& name, const bool preferredOnly) {
  const std::string low = lower(name);
  const size_t dot = low.rfind('.');
  if (dot == std::string::npos || low[0] == '.') return false;
  const std::string ext = low.substr(dot + 1);
  if (ext != "jpg" && ext != "jpeg" && ext != "png") return false;
  const std::string stem = low.substr(0, dot);
  return !preferredOnly || stem == "cover" || stem == "folder" || stem == "front";
}

uint32_t fnv32(const uint32_t hash, const void* data, const size_t length) {
  uint32_t h = hash;
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < length; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}

/** Folds a file's size and modification time into `hash`, its size into `total`. Caller holds SdIoMutex. */
uint32_t stampFile(const uint32_t hash, const std::string& path, uint64_t& total) {
  FsFile file = SdMan.open(path.c_str(), O_RDONLY);
  if (!file) return hash;
  const uint64_t size = file.fileSize();
  total += size;
  uint16_t date = 0, time = 0;
  file.getModifyDateTime(&date, &time);
  file.close();
  uint32_t h = fnv32(hash, &size, sizeof(size));
  h = fnv32(h, &date, sizeof(date));
  return fnv32(h, &time, sizeof(time));
}

std::string detailsPath(const std::string& id) { return std::string(CACHE_DIRECTORY) + "/" + id + ".json"; }

/** Copies the cover art embedded at offset/length of `audioPath` to the cache. Caller holds SdIoMutex. */
std::string extractCover(const std::string& id, const std::string& audioPath, const uint64_t offset,
                         const uint32_t length, const bool png) {
  const std::string target = std::string(CACHE_DIRECTORY) + "/" + id + (png ? ".cover.png" : ".cover.jpg");
  if (SdMan.exists(target.c_str())) return target;
  FsFile in = SdMan.open(audioPath.c_str(), O_RDONLY);
  const std::string temporary = target + ".tmp";
  FsFile out = SdMan.open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  bool ok = in && out && in.seekSet(offset);
  static uint8_t buffer[2048];  // main loop only; off its small stack
  for (uint32_t left = length; ok && left > 0;) {
    const int n = in.read(buffer, std::min<uint32_t>(left, sizeof(buffer)));
    ok = n > 0 && out.write(buffer, static_cast<size_t>(n)) == static_cast<size_t>(n);
    left -= n > 0 ? static_cast<uint32_t>(n) : left;
  }
  if (in) in.close();
  if (out) out.close();
  if (ok) ok = SdMan.rename(temporary.c_str(), target.c_str());
  if (!ok) SdMan.remove(temporary.c_str());
  return ok ? target : "";
}

std::unique_ptr<AudioSource> openSource(const std::string& path) {
  std::unique_ptr<AudioSource> source = AudioSource::forName(path);
  if (!source || !source->open(AudioFile::openSd(path))) return nullptr;
  return source;
}

void saveDetails(const std::string& id, const Details& details) {
  JsonDocument doc;
  doc["v"] = CACHE_VERSION;
  doc["description"] = details.description;
  JsonArray tracks = doc["tracks"].to<JsonArray>();
  for (const Track& t : details.tracks) {
    JsonObject o = tracks.add<JsonObject>();
    o["path"] = t.path;
    o["title"] = t.title;
    o["startMs"] = t.startMs;
    o["durationMs"] = t.durationMs;
  }
  JsonArray chapters = doc["chapters"].to<JsonArray>();
  for (const AudioChapter& c : details.chapters) {
    JsonObject o = chapters.add<JsonObject>();
    o["startMs"] = c.startMs;
    o["title"] = c.title;
  }
  FsFile file = SdMan.open(detailsPath(id).c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  serializeJson(doc, file);
  file.close();
}

bool loadDetails(const std::string& id, Details& out) {
  FsFile file = SdMan.open(detailsPath(id).c_str(), O_RDONLY);
  if (!file) return false;
  JsonDocument doc;
  const DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error || (doc["v"] | 0) != CACHE_VERSION) return false;
  out.description = doc["description"] | "";
  for (JsonObject o : doc["tracks"].as<JsonArray>()) {
    out.tracks.push_back(Track{o["path"] | "", o["title"] | "", o["startMs"] | 0u, o["durationMs"] | 0u});
  }
  for (JsonObject o : doc["chapters"].as<JsonArray>()) {
    AudioChapter chapter;
    chapter.startMs = o["startMs"] | 0u;
    chapter.title = o["title"] | "";
    out.chapters.push_back(chapter);
  }
  return true;
}

/**
 * Reads a book from its files: tags, durations, chapters, cover. `files` are its tracks in play
 * order (one for a single-file book). Caller holds SdIoMutex.
 */
void readBook(Book& book, const std::vector<std::string>& files, Details& details) {
  AudioTags tags;
  uint32_t at = 0;
  bool tracksHaveChapters = false;
  for (size_t i = 0; i < files.size(); ++i) {
    Track track;
    track.path = files[i];
    track.startMs = at;
    std::unique_ptr<AudioSource> source = openSource(files[i]);
    if (source) {
      const AudioTags& t = source->tags();
      if (i == 0) {
        tags = t;
        uint64_t offset = 0;
        uint32_t length = 0;
        bool png = false;
        if (book.coverPath.empty() && source->embeddedCover(offset, length, png)) {
          book.coverPath = extractCover(book.id, files[i], offset, length, png);
        }
      }
      track.durationMs = source->durationMs();
      track.title = t.title;
      // The file's own chapters, in the whole book.
      for (const AudioChapter& c : source->chapters()) {
        AudioChapter chapter = c;
        chapter.startMs += at;
        details.chapters.push_back(chapter);
        tracksHaveChapters = true;
      }
    }
    if (track.title.empty()) track.title = baseName(files[i]);
    at += track.durationMs;
    details.tracks.push_back(track);
  }
  // A folder whose files have no chapters: one per track.
  if (!tracksHaveChapters && files.size() > 1) {
    for (const Track& t : details.tracks) {
      AudioChapter chapter;
      chapter.startMs = t.startMs;
      chapter.title = t.title;
      details.chapters.push_back(chapter);
    }
  }
  book.title = tags.bookTitle();
  if (book.title.empty()) book.title = baseName(book.path);
  book.author = tags.author();
  book.narrator = tags.reader();
  book.year = tags.year;
  book.genre = tags.genre;
  details.description = tags.description;
  book.durationMs = at;
  book.trackCount = static_cast<uint16_t>(std::min<size_t>(files.size(), UINT16_MAX));
}

void saveIndex() {
  JsonDocument doc;
  doc["v"] = CACHE_VERSION;
  JsonArray list = doc["books"].to<JsonArray>();
  for (const Book& b : cached) {
    JsonObject o = list.add<JsonObject>();
    o["id"] = b.id;
    o["path"] = b.path;
    o["folder"] = b.folder;
    o["title"] = b.title;
    if (!b.author.empty()) o["author"] = b.author;
    if (!b.narrator.empty()) o["narrator"] = b.narrator;
    if (!b.year.empty()) o["year"] = b.year;
    if (!b.genre.empty()) o["genre"] = b.genre;
    if (!b.coverPath.empty()) o["cover"] = b.coverPath;
    if (!b.absItemId.empty()) o["abs"] = b.absItemId;
    o["durationMs"] = b.durationMs;
    o["size"] = b.sizeBytes;
    o["tracks"] = b.trackCount;
    o["chapters"] = b.chapterCount;
    o["stamp"] = b.stamp;
  }
  SdMan.mkdir("/.metadata");
  SdMan.mkdir(CACHE_DIRECTORY);
  FsFile file = SdMan.open(INDEX_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  serializeJson(doc, file);
  file.close();
}

void loadIndex() {
  cacheLoaded = true;
  cached.clear();
  FsFile file = SdMan.open(INDEX_FILE, O_RDONLY);
  if (!file) return;
  JsonDocument doc;
  const DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error || (doc["v"] | 0) != CACHE_VERSION) return;
  for (JsonObject o : doc["books"].as<JsonArray>()) {
    Book b;
    b.id = o["id"] | "";
    b.path = o["path"] | "";
    b.folder = o["folder"] | false;
    b.title = o["title"] | "";
    b.author = o["author"] | "";
    b.narrator = o["narrator"] | "";
    b.year = o["year"] | "";
    b.genre = o["genre"] | "";
    b.coverPath = o["cover"] | "";
    b.absItemId = o["abs"] | "";
    b.durationMs = o["durationMs"] | 0u;
    b.sizeBytes = o["size"] | 0ull;
    b.trackCount = o["tracks"] | 0;
    b.chapterCount = o["chapters"] | 0;
    b.stamp = o["stamp"] | 0u;
    if (!b.id.empty() && !b.path.empty()) cached.push_back(b);
  }
}

const Book* cachedById(const std::string& id) {
  for (const Book& b : cached) {
    if (b.id == id) return &b;
  }
  return nullptr;
}

}  // namespace

std::string canonicalPath(const std::string& path) {
  const size_t n = std::strlen(DIRECTORY);
  if (path.size() >= n && lower(path.substr(0, n)) == DIRECTORY && (path.size() == n || path[n] == '/')) {
    return std::string(DIRECTORY) + path.substr(n);
  }
  return path;
}

std::string idFor(const std::string& path) {
  const std::string key = lower(canonicalPath(path));
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char c : key) hash = (hash ^ c) * 1099511628211ULL;
  char text[17];
  snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
  return text;
}

bool naturalLess(const std::string& a, const std::string& b) {
  size_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    if (std::isdigit(static_cast<unsigned char>(a[i])) && std::isdigit(static_cast<unsigned char>(b[j]))) {
      size_t ei = i, ej = j;
      while (ei < a.size() && std::isdigit(static_cast<unsigned char>(a[ei]))) ++ei;
      while (ej < b.size() && std::isdigit(static_cast<unsigned char>(b[ej]))) ++ej;
      const std::string na = a.substr(i, ei - i), nb = b.substr(j, ej - j);
      const size_t za = na.find_first_not_of('0'), zb = nb.find_first_not_of('0');
      const std::string ta = za == std::string::npos ? "0" : na.substr(za);
      const std::string tb = zb == std::string::npos ? "0" : nb.substr(zb);
      if (ta.size() != tb.size()) return ta.size() < tb.size();
      if (ta != tb) return ta < tb;
      i = ei;
      j = ej;
      continue;
    }
    const int ca = std::tolower(static_cast<unsigned char>(a[i]));
    const int cb = std::tolower(static_cast<unsigned char>(b[j]));
    if (ca != cb) return ca < cb;
    ++i;
    ++j;
  }
  return i == a.size() && j < b.size();
}

std::vector<std::string> audioFiles(const std::string& folder) {
  std::vector<std::string> files;
  FsFile dir = SdMan.open(folder.c_str(), O_RDONLY);
  if (!dir || !dir.isDirectory()) return files;
  char name[256];
  for (;;) {
    FsFile entry = dir.openNextFile();
    if (!entry) break;
    entry.getName(name, sizeof(name));
    const bool isFile = !entry.isDirectory();
    entry.close();
    if (isFile && name[0] != '.' && AudioSource::isAudioFile(name)) files.push_back(folder + "/" + name);
  }
  dir.close();
  std::sort(files.begin(), files.end(), naturalLess);
  return files;
}

std::string folderCover(const std::string& folder) {
  SdIoMutex::Lock lock;
  FsFile dir = SdMan.open(folder.c_str(), O_RDONLY);
  if (!dir || !dir.isDirectory()) return "";
  std::string first;
  std::string preferred;
  char name[128];
  for (FsFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    entry.getName(name, sizeof(name));
    const bool file = !entry.isDirectory();
    entry.close();
    if (!file || !isImageName(name, false)) continue;
    if (first.empty()) first = name;
    if (isImageName(name, true)) {
      preferred = name;
      break;
    }
  }
  dir.close();
  const std::string chosen = preferred.empty() ? first : preferred;
  return chosen.empty() ? "" : folder + "/" + chosen;
}

namespace {
void scan();
/** Links the unlinked books whose size is exactly a server book's; how many it linked. */
int linkExact() {
  int linked = 0;
  const std::vector<Book> snapshot = cached;  // link() invalidates entries of `cached`
  for (const Book& book : snapshot) {
    if (!book.absItemId.empty() || book.sizeBytes == 0) continue;
    AbsMatch::Candidate match;
    if (AbsMatch::exactMatch(book.sizeBytes, match) && AbsMatch::link(book, match)) ++linked;
  }
  return linked;
}
}  // namespace

void invalidate(const std::string& id) {
  SdIoMutex::Lock lock;
  if (!cacheLoaded) loadIndex();
  for (Book& b : cached) {
    if (b.id == id) b.stamp = 0;
  }
  saveIndex();
}

void linkMatches() {
  SdIoMutex::Lock lock;
  if (!cacheLoaded) loadIndex();
  if (linkExact() > 0) scan();
}

std::vector<Book> books(const bool refresh) {
  SdIoMutex::Lock lock;
  if (!cacheLoaded) loadIndex();
  if (!refresh) return cached;
  scan();
  if (linkExact() > 0) scan();  // read the newly linked ones again (server title, author)
  return cached;
}

namespace {
void scan() {
  std::vector<Book> found;
  bool changed = false;
  FsFile dir = SdMan.open(DIRECTORY, O_RDONLY);
  if (dir && dir.isDirectory()) {
    std::vector<std::pair<std::string, bool>> entries;
    char name[256];
    for (FsFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      entry.getName(name, sizeof(name));
      const bool isDirectory = entry.isDirectory();
      entry.close();
      if (name[0] == '.') continue;
      if (isDirectory || AudioSource::isAudioFile(name)) entries.emplace_back(name, isDirectory);
    }
    dir.close();

    for (const auto& entry : entries) {
      Book book;
      book.path = std::string(DIRECTORY) + "/" + entry.first;
      book.folder = entry.second;
      book.id = idFor(book.path);
      std::vector<std::string> files;
      AbsLocal::BookMeta abs;
      bool fromAbs = false;
      // A download, or a book linked to the server: a folder's .abs.json, a file's sidecar.
      fromAbs = AbsLocal::read(book.path, abs);
      if (book.folder) {
        if (fromAbs && !abs.complete) continue;  // still downloading
        files = audioFiles(book.path);
        if (files.empty()) continue;
      } else {
        files.push_back(book.path);
      }
      uint32_t stamp = 2166136261u;
      for (const std::string& f : files) stamp = stampFile(stamp, f, book.sizeBytes);
      book.stamp = stamp;

      const Book* known = cachedById(book.id);
      if (known && known->stamp == stamp && known->path == book.path) {
        found.push_back(*known);
        found.back().sizeBytes = book.sizeBytes;
        continue;
      }
      // New or changed: read it.
      changed = true;
      INX_SERIAL.printf("[%lu] [AUDIOBOOKS] reading %s (%u files)\n", millis(), book.path.c_str(),
                        static_cast<unsigned>(files.size()));
      SdMan.mkdir("/.metadata");
      SdMan.mkdir(CACHE_DIRECTORY);
      // A cover extracted for the old files would be stale.
      SdMan.remove((std::string(CACHE_DIRECTORY) + "/" + book.id + ".cover.jpg").c_str());
      SdMan.remove((std::string(CACHE_DIRECTORY) + "/" + book.id + ".cover.png").c_str());
      if (book.folder) book.coverPath = folderCover(book.path);
      Details details;
      readBook(book, files, details);
      if (fromAbs) {
        book.absItemId = abs.itemId;
        if (!abs.title.empty()) book.title = abs.title;
        if (!abs.author.empty()) book.author = abs.author;
        if (!abs.chapters.empty()) details.chapters = abs.chapters;
        if (book.durationMs == 0) book.durationMs = abs.durationMs;
        const std::string absCover = AbsCovers::path(abs.itemId);
        if (SdMan.exists(absCover.c_str())) book.coverPath = absCover;
      }
      book.chapterCount = static_cast<uint16_t>(std::min<size_t>(details.chapters.size(), UINT16_MAX));
      saveDetails(book.id, details);
      found.push_back(book);
    }
  }
  if (found.size() != cached.size()) changed = true;
  std::sort(found.begin(), found.end(), [](const Book& a, const Book& b) { return naturalLess(a.title, b.title); });
  cached = std::move(found);
  if (changed) saveIndex();
}
}  // namespace

bool find(const std::string& idOrPath, Book& out) {
  SdIoMutex::Lock lock;
  if (!cacheLoaded) loadIndex();
  const std::string id = idOrPath.find('/') == std::string::npos ? idOrPath : idFor(idOrPath);
  const Book* book = cachedById(id);
  if (!book) return false;
  out = *book;
  return true;
}

bool details(const Book& book, Details& out) {
  SdIoMutex::Lock lock;
  out = Details{};
  if (loadDetails(book.id, out)) return true;
  std::vector<std::string> files = book.folder ? audioFiles(book.path) : std::vector<std::string>{book.path};
  if (files.empty()) return false;
  Book copy = book;
  readBook(copy, files, out);
  SdMan.mkdir("/.metadata");
  SdMan.mkdir(CACHE_DIRECTORY);
  saveDetails(book.id, out);
  return true;
}

}  // namespace AudiobookIndex

#endif  // INX_HAS_AUDIO_MODULE
