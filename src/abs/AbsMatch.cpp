/**
 * @file AbsMatch.cpp
 * @brief Definitions for AbsMatch (see AbsMatch.h).
 */

#include "AbsMatch.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>

#include "AbsClient.h"
#include "AbsIndex.h"
#include "AbsLibrary.h"
#include "AbsLocal.h"
#include "AbsWifi.h"
#include "AbsWorker.h"
#include "system/AudioModule.h"
#include "system/AudioPlayer.h"

namespace AbsMatch {
namespace {

/** The library copies are fetched again at most this often while Wi-Fi is up. */
constexpr uint32_t REFRESH_MS = 6ul * 60 * 60 * 1000;
/** After a refresh that failed (Wi-Fi went, the server was away), it is tried again this soon. */
constexpr uint32_t RETRY_MS = 10ul * 60 * 1000;
/** A duration this close (or within 1%) counts as the same book among the candidates. */
constexpr uint32_t DURATION_SLACK_SEC = 120;

struct Library {
  std::string id;
  std::unique_ptr<AbsIndex> index;
};
std::vector<Library> libraries;
bool loaded = false;

void load() {
  if (loaded) return;
  loaded = true;
  libraries.clear();
  std::vector<Abs::Library> list;
  if (!AbsLibrary::loadLibraries(list)) return;
  for (const Abs::Library& library : list) {
    if (library.podcasts) continue;
    auto index = std::make_unique<AbsIndex>();
    if (AbsLibrary::loadIndex(library.id, *index) && !index->empty()) {
      libraries.push_back({library.id, std::move(index)});
    }
  }
}

Candidate candidateOf(const AbsIndex& index, const uint32_t i) {
  const AbsIndex::Book& b = index.book(i);
  Candidate c;
  c.itemId = std::string(index.text(b.id));
  c.title = std::string(index.text(b.title));
  c.author = std::string(index.text(b.author));
  c.durationSec = b.durationSec;
  c.sizeBytes = b.sizeBytes;
  return c;
}

/** The title's words for a search: letters and digits, the first few that say something. */
std::string searchWords(const std::string& title, const size_t maxWords) {
  static const char* skip[] = {"the", "a", "an", "of", "and", "book", "part", "vol", "volume"};
  std::string out, word;
  size_t words = 0;
  const auto flush = [&] {
    if (word.size() < 2) {
      word.clear();
      return;
    }
    for (const char* s : skip) {
      if (word == s) {
        word.clear();
        return;
      }
    }
    if (words < maxWords) {
      if (!out.empty()) out += ' ';
      out += word;
      ++words;
    }
    word.clear();
  };
  for (const unsigned char c : title) {
    if (std::isalnum(c)) {
      word += static_cast<char>(std::tolower(c));
    } else {
      flush();
    }
  }
  flush();
  return out;
}

// The refresh, between the worker and the main loop.
std::atomic<bool> refreshing{false};
std::atomic<bool> refreshed{false};
bool everRefreshed = false;
uint32_t lastRefreshMs = 0;
uint32_t refreshWaitMs = REFRESH_MS;  // after the last attempt: REFRESH_MS, or RETRY_MS if it failed
struct Fetched {
  std::vector<Abs::Library> list;
  std::vector<std::pair<std::string, std::unique_ptr<AbsIndex>>> indexes;
};
std::shared_ptr<Fetched> fetched;

}  // namespace

bool haveLibrary() {
  load();
  return !libraries.empty();
}

bool exactMatch(const uint64_t sizeBytes, Candidate& out) {
  if (sizeBytes == 0) return false;
  load();
  int found = 0;
  for (const Library& library : libraries) {
    for (size_t i = 0; i < library.index->size(); ++i) {
      if (library.index->book(static_cast<uint32_t>(i)).sizeBytes != sizeBytes) continue;
      if (++found > 1) return false;  // two of the same size: not sure enough to link alone
      out = candidateOf(*library.index, static_cast<uint32_t>(i));
      out.exactSize = true;
    }
  }
  return found == 1;
}

std::vector<Candidate> candidates(const AudiobookIndex::Book& book, const size_t max) {
  load();
  std::vector<Candidate> out;
  const uint32_t durationSec = book.durationMs / 1000;
  const auto add = [&](const AbsIndex& index, const uint32_t i) {
    Candidate c = candidateOf(index, i);
    c.exactSize = book.sizeBytes != 0 && c.sizeBytes == book.sizeBytes;
    for (const Candidate& known : out) {
      if (known.itemId == c.itemId) return;
    }
    out.push_back(c);
  };
  for (const Library& library : libraries) {
    // Exact sizes first, whatever their titles.
    if (book.sizeBytes != 0) {
      for (size_t i = 0; i < library.index->size(); ++i) {
        if (library.index->book(static_cast<uint32_t>(i)).sizeBytes == book.sizeBytes) {
          add(*library.index, static_cast<uint32_t>(i));
        }
      }
    }
    // Then by title: all the words, else fewer.
    for (size_t words = 4; words >= 1; --words) {
      const std::string query = searchWords(book.title, words);
      if (query.empty()) break;
      const auto hits = library.index->search(query);
      for (const uint32_t i : hits) add(*library.index, i);
      if (!hits.empty()) break;
    }
  }
  const auto gap = [durationSec](const Candidate& c) {
    return c.durationSec > durationSec ? c.durationSec - durationSec : durationSec - c.durationSec;
  };
  std::stable_sort(out.begin(), out.end(), [&](const Candidate& a, const Candidate& b) {
    if (a.exactSize != b.exactSize) return a.exactSize;
    return gap(a) < gap(b);
  });
  // A far duration is not the same book, unless the size says it is.
  const uint32_t slack = std::max<uint32_t>(DURATION_SLACK_SEC, durationSec / 100);
  if (durationSec > 0) {
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const Candidate& c) { return !c.exactSize && c.durationSec && gap(c) > slack * 10; }),
              out.end());
  }
  if (out.size() > max) out.resize(max);
  return out;
}

bool link(const AudiobookIndex::Book& book, const Candidate& candidate) {
  AudiobookIndex::Details details;
  if (!AudiobookIndex::details(book, details) || details.tracks.empty()) return false;
  AbsLocal::BookMeta meta;
  meta.folder = book.path;
  meta.itemId = candidate.itemId;
  meta.title = candidate.title;
  meta.author = candidate.author;
  meta.durationMs = book.durationMs;
  meta.complete = true;
  meta.linked = true;
  int index = 1;
  for (const AudiobookIndex::Track& t : details.tracks) {
    Abs::Track track;
    track.index = index++;
    // The file's name: in the folder, or (a single-file book) the file itself.
    const size_t slash = t.path.find_last_of('/');
    track.filename = t.path.substr(slash + 1);
    track.startOffsetMs = t.startMs;
    track.durationMs = t.durationMs;
    meta.tracks.push_back(track);
  }
  meta.chapters = details.chapters;
  if (!AbsLocal::write(meta)) return false;
  AudiobookIndex::invalidate(book.id);
  AudioModule::logf("Audiobooks: linked \"%s\" to Audiobookshelf item %s (%s)", book.title.c_str(),
                    candidate.itemId.c_str(), candidate.exactSize ? "same size" : "chosen");
  return true;
}

bool unlink(const AudiobookIndex::Book& book) {
  AbsLocal::BookMeta meta;
  if (!AbsLocal::read(book.path, meta) || !meta.linked) return false;
  if (!AbsLocal::remove(meta)) return false;  // linked: removes only the sidecar
  AudiobookIndex::invalidate(book.id);
  AudioModule::logf("Audiobooks: unlinked \"%s\"", book.title.c_str());
  return true;
}

bool linkOf(const AudiobookIndex::Book& book, std::string& itemId, bool& linkedByUser) {
  AbsLocal::BookMeta meta;
  if (!AbsLocal::read(book.path, meta)) return false;
  itemId = meta.itemId;
  linkedByUser = meta.linked;
  return true;
}

void service(const bool idleScreen) {
  if (!idleScreen) return;
  // A finished fetch: save the copies (SD, here), match against them, link what now matches.
  if (refreshed.exchange(false)) {
    const std::shared_ptr<Fetched> result = fetched;
    fetched.reset();
    // Saved only whole: a fetch cut short must not replace the copies there are.
    const bool complete = result && !result->list.empty() && !result->indexes.empty();
    refreshWaitMs = complete ? REFRESH_MS : RETRY_MS;
    if (complete) {
      AbsLibrary::saveLibraries(result->list);
      for (const auto& entry : result->indexes) AbsLibrary::saveIndex(entry.first, *entry.second);
      loaded = false;
      AudioModule::logf("Audiobooks: Audiobookshelf library copy refreshed (%u libraries)",
                        static_cast<unsigned>(result->indexes.size()));
      AudiobookIndex::linkMatches();
    }
  }
  if (refreshing.load() || !Abs::signedIn() || !AbsWifi::connected()) return;
  if (everRefreshed && millis() - lastRefreshMs < refreshWaitMs) return;
  // Not while something streams: the refresh's pages compete with the audio for a slow connection
  // (music from Plex stuttered while one ran). It runs once the player stops or plays from the card.
  {
    const AudioPlayer::View player = AudioPlayer::view();
    if (player.open && player.remote && !player.paused) return;
  }
  everRefreshed = true;
  lastRefreshMs = millis();
  refreshing = true;
  // On the worker (network only, no SD); the result comes back through `fetched`.
  const bool posted = AbsWorker::post([] {
    auto result = std::make_shared<Fetched>();
    std::string error;
    {
      // Keep Wi-Fi up for the whole fetch: the player turns it off once its own sync is done.
      AbsWifi::Use wifi(error);
      if (wifi.ok() && Abs::libraries(result->list, error)) {
        for (const Abs::Library& library : result->list) {
          if (library.podcasts) continue;
          auto index = std::make_unique<AbsIndex>();
          if (!Abs::libraryIndex(library.id, *index, error)) {
            result->indexes.clear();  // all or nothing
            break;
          }
          result->indexes.emplace_back(library.id, std::move(index));
        }
      }
    }
    if (!error.empty()) INX_SERIAL.printf("[%lu] [ABSMATCH] library refresh: %s\n", millis(), error.c_str());
    fetched = result;
    refreshing = false;
    refreshed = true;
  });
  if (!posted) refreshing = false;
}

}  // namespace AbsMatch

#endif  // INX_HAS_AUDIO_MODULE
