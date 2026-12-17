/**
 * @file MusicLibrary.cpp
 * @brief Music on the card and the recently played list.
 */
#include "MusicLibrary.h"

#if INX_HAS_AUDIO_MODULE

#include <ArduinoJson.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "audio/AudioSource.h"
#include "util/SdIoMutex.h"

namespace MusicLibrary {
namespace {

constexpr const char* RECENT_FILE = "/.system/music-recent.json";
constexpr size_t RECENT_MAX = 10;

/** Characters FAT does not take, and leading or trailing dots and spaces, out of a name. */
std::string safe(const std::string& name, const char* fallback) {
  std::string out;
  for (const char c : name) {
    if (std::strchr("\\/:*?\"<>|", c) || static_cast<unsigned char>(c) < 32) {
      out += '_';
    } else {
      out += c;
    }
  }
  while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
  while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
  if (out.size() > 80) out.resize(80);
  return out.empty() ? fallback : out;
}

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool readFile(const std::string& path, std::string& text) {
  FsFile file = SdMan.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  text.resize(file.fileSize());
  const bool ok = file.read(&text[0], text.size()) == static_cast<int>(text.size());
  file.close();
  return ok;
}

bool writeFile(const std::string& path, const std::string& text) {
  FsFile file = SdMan.open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  const bool ok = file.write(text.data(), text.size()) == text.size();
  file.close();
  return ok;
}

/** Whether `folder` holds audio files (the first few entries are enough to tell). */
bool hasAudio(FsFile& dir) {
  char name[256];
  for (FsFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    entry.getName(name, sizeof(name));
    const bool file = !entry.isDirectory();
    entry.close();
    if (file && name[0] != '.' && AudioSource::isAudioFile(name)) return true;
  }
  return false;
}

/** The album's title and artist: its .album.json, else its folder names. */
Album describe(const std::string& path, const std::string& parentName) {
  Album a;
  a.path = path;
  a.title = path.substr(path.find_last_of('/') + 1);
  a.artist = parentName;
  std::string text;
  if (readFile(path + "/" + SIDECAR, text)) {
    JsonDocument doc;
    if (deserializeJson(doc, text) == DeserializationError::Ok) {
      a.title = doc["title"] | a.title.c_str();
      a.artist = doc["artist"] | a.artist.c_str();
    }
  }
  return a;
}

}  // namespace

std::string folderFor(const std::string& artist, const std::string& album) {
  return std::string(ROOT) + "/" + safe(artist, "Unknown artist") + "/" + safe(album, "Unknown album");
}

std::string fileFor(const int number, const std::string& title, const std::string& extension) {
  char prefix[8];
  snprintf(prefix, sizeof(prefix), "%02d ", number);
  return prefix + safe(title, "Track") + "." + extension;
}

std::vector<Album> scan() {
  std::vector<Album> albums;
  SdIoMutex::Lock lock;
  FsFile root = SdMan.open(ROOT, O_RDONLY);
  if (!root || !root.isDirectory()) return albums;
  char name[256];
  std::vector<std::string> top;
  for (FsFile entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    entry.getName(name, sizeof(name));
    if (entry.isDirectory() && name[0] != '.') top.push_back(name);
    entry.close();
  }
  root.close();
  // /music/<Album> (files right in it), or /music/<Artist>/<Album>.
  for (const std::string& first : top) {
    const std::string firstPath = std::string(ROOT) + "/" + first;
    FsFile dir = SdMan.open(firstPath.c_str(), O_RDONLY);
    if (!dir) continue;
    if (hasAudio(dir)) {
      dir.close();
      albums.push_back(describe(firstPath, ""));
      continue;
    }
    dir.rewindDirectory();
    std::vector<std::string> inner;
    for (FsFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      entry.getName(name, sizeof(name));
      if (entry.isDirectory() && name[0] != '.') inner.push_back(name);
      entry.close();
    }
    dir.close();
    for (const std::string& second : inner) {
      const std::string path = firstPath + "/" + second;
      FsFile album = SdMan.open(path.c_str(), O_RDONLY);
      if (!album) continue;
      const bool audio = hasAudio(album);
      album.close();
      if (audio) albums.push_back(describe(path, first));
    }
  }
  std::sort(albums.begin(), albums.end(), [](const Album& a, const Album& b) {
    const std::string x = lower(a.artist);
    const std::string y = lower(b.artist);
    return x != y ? x < y : lower(a.title) < lower(b.title);
  });
  return albums;
}

bool downloaded(const std::string& folder, std::vector<Track>& tracks, bool* full, std::string* plexKey) {
  tracks.clear();
  if (full) *full = false;
  if (plexKey) plexKey->clear();
  std::string text;
  {
    SdIoMutex::Lock lock;
    if (!readFile(folder + "/" + SIDECAR, text)) return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok || !(doc["complete"] | false)) return false;
  if (full) *full = doc["full"] | true;  // the first downloads were whole albums and had no "full"
  if (plexKey) *plexKey = doc["plexKey"] | "";
  for (JsonObjectConst t : doc["tracks"].as<JsonArrayConst>()) {
    Track track;
    track.file = t["file"] | "";
    track.title = t["title"] | "";
    track.key = t["key"] | "";
    track.durationMs = t["ms"] | 0u;
    if (!track.file.empty()) tracks.push_back(track);
  }
  return !tracks.empty();
}

bool recordDownload(const std::string& folder, const std::string& title, const std::string& artist,
                    const std::vector<Track>& tracks, const bool full, const std::string& plexKey) {
  std::vector<Track> all = tracks;
  bool wasFull = false;
  if (!full) {
    std::vector<Track> existing;
    if (downloaded(folder, existing, &wasFull)) {
      for (const Track& t : existing) {
        const bool listed = std::any_of(all.begin(), all.end(), [&t](const Track& n) { return n.file == t.file; });
        if (!listed) all.push_back(t);
      }
    }
    std::sort(all.begin(), all.end(), [](const Track& a, const Track& b) { return a.file < b.file; });
  }
  JsonDocument doc;
  doc["title"] = title;
  doc["artist"] = artist;
  doc["complete"] = true;
  doc["full"] = full || wasFull;
  if (!plexKey.empty()) doc["plexKey"] = plexKey;
  JsonArray list = doc["tracks"].to<JsonArray>();
  for (const Track& t : all) {
    JsonObject o = list.add<JsonObject>();
    o["file"] = t.file;
    o["title"] = t.title;
    o["key"] = t.key;
    o["ms"] = t.durationMs;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  return writeFile(folder + "/" + SIDECAR, text);
}

std::string folderForPlex(const std::string& artist, const std::string& title, const std::string& plexKey) {
  const std::string base = folderFor(artist, title);
  std::vector<Track> listed;
  std::string there;
  // Free, or this album's already (or tracks of it, or files copied in with no key): the plain name.
  if (!downloaded(base, listed, nullptr, &there) || there.empty() || there == plexKey) return base;
  return base + " (" + plexKey + ")";
}

std::vector<Recent> recent() {
  std::vector<Recent> list;
  std::string text;
  {
    SdIoMutex::Lock lock;
    if (!readFile(RECENT_FILE, text)) return list;
  }
  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok) return list;
  for (JsonObjectConst o : doc.as<JsonArrayConst>()) {
    Recent r;
    r.kind = static_cast<Recent::Kind>(o["kind"] | 0);
    r.key = o["key"] | "";
    r.title = o["title"] | "";
    r.subtitle = o["subtitle"] | "";
    r.thumb = o["thumb"] | "";
    if (!r.key.empty()) list.push_back(r);
  }
  return list;
}

void played(const Recent& entry) {
  std::vector<Recent> list = recent();
  list.erase(std::remove_if(list.begin(), list.end(),
                            [&entry](const Recent& r) { return r.kind == entry.kind && r.key == entry.key; }),
             list.end());
  list.insert(list.begin(), entry);
  if (list.size() > RECENT_MAX) list.resize(RECENT_MAX);
  JsonDocument doc;
  JsonArray array = doc.to<JsonArray>();
  for (const Recent& r : list) {
    JsonObject o = array.add<JsonObject>();
    o["kind"] = static_cast<int>(r.kind);
    o["key"] = r.key;
    o["title"] = r.title;
    o["subtitle"] = r.subtitle;
    o["thumb"] = r.thumb;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  SdMan.mkdir("/.system");
  writeFile(RECENT_FILE, text);
}

}  // namespace MusicLibrary

#endif  // INX_HAS_AUDIO_MODULE
