/**
 * @file AudioBookmarks.cpp
 * @brief Audiobook bookmarks, saved on the card and kept in step with Audiobookshelf.
 */
#include "AudioBookmarks.h"

#if INX_HAS_AUDIO_MODULE

#include <ArduinoJson.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cmath>
#include <ctime>

#include "util/SdIoMutex.h"

namespace AudioBookmarks {
namespace {

constexpr const char* FILE_PATH = "/.system/audio_bookmarks.json";

/** One book's bookmarks and the deletions the server has not taken yet. */
struct Book {
  std::vector<Mark> marks;
  std::vector<double> deleted;
};

bool sameTime(const double a, const double b) { return std::fabs(a - b) < 0.0005; }

JsonDocument loadAll() {
  JsonDocument doc;
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(FILE_PATH, O_RDONLY);
  if (!file) return doc;
  std::string text;
  char chunk[256];
  for (int n; (n = file.read(chunk, sizeof(chunk))) > 0;) text.append(chunk, static_cast<size_t>(n));
  file.close();
  if (deserializeJson(doc, text) != DeserializationError::Ok) doc.clear();
  return doc;
}

Book load(const std::string& key) {
  const JsonDocument doc = loadAll();
  Book book;
  JsonObjectConst entry = doc[key];
  for (JsonObjectConst m : entry["m"].as<JsonArrayConst>()) {
    Mark mark;
    mark.timeSeconds = m["t"] | 0.0;
    mark.title = m["n"] | "";
    mark.createdAtMs = m["c"] | static_cast<uint64_t>(0);
    mark.pending = static_cast<Pending>(m["p"] | 0);
    book.marks.push_back(std::move(mark));
  }
  for (JsonVariantConst d : entry["d"].as<JsonArrayConst>()) book.deleted.push_back(d.as<double>());
  return book;
}

void save(const std::string& key, Book& book) {
  std::sort(book.marks.begin(), book.marks.end(),
            [](const Mark& a, const Mark& b) { return a.timeSeconds < b.timeSeconds; });
  JsonDocument doc = loadAll();
  if (book.marks.empty() && book.deleted.empty()) {
    doc.remove(key);
  } else {
    JsonObject entry = doc[key].to<JsonObject>();
    JsonArray marks = entry["m"].to<JsonArray>();
    for (const Mark& mark : book.marks) {
      JsonObject m = marks.add<JsonObject>();
      m["t"] = mark.timeSeconds;
      m["n"] = mark.title;
      if (mark.createdAtMs) m["c"] = mark.createdAtMs;
      if (mark.pending != Pending::None) m["p"] = static_cast<int>(mark.pending);
    }
    if (!book.deleted.empty()) {
      JsonArray deleted = entry["d"].to<JsonArray>();
      for (const double d : book.deleted) deleted.add(d);
    }
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(FILE_PATH, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  file.write(text.data(), text.size());
  file.close();
}

/** Now in Unix ms, or 0 while the clock is not set. */
uint64_t nowMs() {
  const time_t now = time(nullptr);
  return now > 1600000000 ? static_cast<uint64_t>(now) * 1000 : 0;
}

}  // namespace

std::vector<Mark> list(const std::string& key) {
  Book book = load(key);
  std::sort(book.marks.begin(), book.marks.end(),
            [](const Mark& a, const Mark& b) { return a.timeSeconds < b.timeSeconds; });
  return book.marks;
}

double add(const std::string& key, const uint32_t ms, const std::string& title, const bool server) {
  Book book = load(key);
  const double seconds = static_cast<double>(ms / 1000);
  // Made again after deleting it: the delete need not reach the server, the create replaces it.
  book.deleted.erase(std::remove_if(book.deleted.begin(), book.deleted.end(),
                                    [seconds](const double d) { return sameTime(d, seconds); }),
                     book.deleted.end());
  const auto at = std::find_if(book.marks.begin(), book.marks.end(),
                               [seconds](const Mark& m) { return sameTime(m.timeSeconds, seconds); });
  if (at != book.marks.end()) {
    at->title = title;
    if (server && at->pending == Pending::None) at->pending = Pending::Rename;
  } else {
    Mark mark;
    mark.timeSeconds = seconds;
    mark.title = title;
    mark.createdAtMs = nowMs();
    mark.pending = server ? Pending::Create : Pending::None;
    book.marks.push_back(std::move(mark));
  }
  save(key, book);
  return seconds;
}

void rename(const std::string& key, const double timeSeconds, const std::string& title, const bool server) {
  Book book = load(key);
  for (Mark& mark : book.marks) {
    if (!sameTime(mark.timeSeconds, timeSeconds)) continue;
    mark.title = title;
    if (server && mark.pending == Pending::None) mark.pending = Pending::Rename;
  }
  save(key, book);
}

void remove(const std::string& key, const double timeSeconds, const bool server) {
  Book book = load(key);
  bool wasOnServer = false;
  book.marks.erase(std::remove_if(book.marks.begin(), book.marks.end(),
                                  [&](const Mark& m) {
                                    if (!sameTime(m.timeSeconds, timeSeconds)) return false;
                                    wasOnServer = m.pending != Pending::Create;
                                    return true;
                                  }),
                   book.marks.end());
  // One the server never had needs no delete sent.
  if (server && wasOnServer) book.deleted.push_back(timeSeconds);
  save(key, book);
}

Changes pending(const std::string& key) {
  const Book book = load(key);
  Changes changes;
  for (const Mark& mark : book.marks) {
    if (mark.pending == Pending::None) continue;
    Abs::Bookmark b;
    b.timeSeconds = mark.timeSeconds;
    b.title = mark.title;
    b.createdAtMs = mark.createdAtMs;
    (mark.pending == Pending::Create ? changes.creates : changes.renames).push_back(std::move(b));
  }
  changes.deletes = book.deleted;
  return changes;
}

void applySync(const std::string& key, const Changes& sent, const std::vector<Abs::Bookmark>& server) {
  Book book = load(key);
  for (const double d : sent.deletes) {
    book.deleted.erase(
        std::remove_if(book.deleted.begin(), book.deleted.end(), [d](const double x) { return sameTime(x, d); }),
        book.deleted.end());
  }
  // Sent: no longer pending, unless its title changed again while the sync ran.
  const auto settle = [&book](const std::vector<Abs::Bookmark>& done) {
    for (const Abs::Bookmark& b : done) {
      for (Mark& mark : book.marks) {
        if (sameTime(mark.timeSeconds, b.timeSeconds) && mark.title == b.title) mark.pending = Pending::None;
      }
    }
  };
  settle(sent.creates);
  settle(sent.renames);

  // The server's list, with what is still pending here on top.
  std::vector<Mark> merged;
  for (const Abs::Bookmark& b : server) {
    const bool deletedHere = std::any_of(book.deleted.begin(), book.deleted.end(),
                                         [&b](const double d) { return sameTime(d, b.timeSeconds); });
    if (deletedHere) continue;
    Mark mark;
    mark.timeSeconds = b.timeSeconds;
    mark.title = b.title;
    mark.createdAtMs = b.createdAtMs;
    merged.push_back(std::move(mark));
  }
  for (const Mark& local : book.marks) {
    if (local.pending == Pending::None) continue;
    const auto at = std::find_if(merged.begin(), merged.end(),
                                 [&local](const Mark& m) { return sameTime(m.timeSeconds, local.timeSeconds); });
    if (at != merged.end()) {
      *at = local;
    } else {
      merged.push_back(local);
    }
  }
  book.marks = std::move(merged);
  save(key, book);
}

}  // namespace AudioBookmarks

#endif  // INX_HAS_AUDIO_MODULE
