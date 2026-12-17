/**
 * @file AbsQueue.cpp
 * @brief Definitions for the Audiobookshelf download queue.
 */

#include "AbsQueue.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HalGPIO.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>

#include "AbsClient.h"
#include "AbsDownloader.h"
#include "AbsLocal.h"
#include "AbsWifi.h"
#include "plex/MusicDownload.h"
#include "plex/MusicLibrary.h"
#include "plex/PlexClient.h"
#include "state/SystemSetting.h"
#include "system/AudioModule.h"
#include "system/Bq25896.h"
#include "util/SdIoMutex.h"

namespace AbsQueue {

namespace {

constexpr const char* QUEUE_FILE = "/.system/abs_queue.json";
constexpr uint32_t CHARGER_POLL_MS = 5000;
/** A failed book (no Wi-Fi, server down) is tried again after this. */
constexpr uint32_t RETRY_AFTER_MS = 10 * 60 * 1000;
constexpr uint32_t FETCH_STACK = 12288;  // TLS

std::vector<Entry> queue;
std::vector<uint32_t> failedAt;  // parallel to queue: when it failed (0 = not failed)
uint32_t changes = 0;
bool onCharger = false;
uint32_t lastChargerPoll = 0;
std::string activeId;  // the book the downloader is on, started by the queue

// Details fetch: the main loop asks (fetchId, then notifies the task), the task answers.
TaskHandle_t fetchTask = nullptr;
std::string fetchId;                 // main loop writes before notifying; the task reads
std::atomic<bool> fetching{false};   // a fetch is in flight
std::atomic<bool> fetchDone{false};  // its result is ready
Abs::ItemDetail fetchedDetail;       // written by the task before fetchDone
std::string fetchError;              // ditto
std::atomic<bool> wifiHeld{false};   // the queue's share of Wi-Fi, from the fetch to the download's end
bool heldOff = false;                // holdOff(): start nothing new
bool suspended = false;              // suspendForScreen(): another screen has the radio

// A Plex entry's plan, made by the fetch task from the server's track list.
struct PlexPlan {
  std::string folder;  // set on the main loop, from folderArtist/folderTitle (it reads the card)
  std::string folderArtist;
  std::string folderTitle;
  std::string albumKey;  // the album or playlist the files belong to
  std::string title;
  std::string artist;
  std::vector<MusicDownload::File> files;
  std::vector<MusicLibrary::Track> tracks;
  bool full = true;
};
PlexPlan fetchedPlex;    // written by the task before fetchDone
std::string fetchTitle;  // the entry's title, for a playlist's folder

constexpr int PLEX_COVER_PX = 600;

bool isPlex(const std::string& id) { return id.rfind("plex:", 0) == 0; }

/** Plex entry: "plex:album:<key>" -> "album" and the key. */
void plexParts(const std::string& id, std::string& kind, std::string& key) {
  const size_t colon = id.find(':', 5);
  kind = id.substr(5, colon == std::string::npos ? std::string::npos : colon - 5);
  key = colon == std::string::npos ? "" : id.substr(colon + 1);
}

/** The files and folder for a Plex album, playlist or track. Fetch task (network only). */
bool planPlex(const std::string& id, const std::string& title, PlexPlan& plan, std::string& error) {
  std::string kind;
  std::string key;
  plexParts(id, kind, key);
  std::vector<Plex::Track> list;
  if (kind == "track") {
    Plex::Track t;
    if (!Plex::track(key, t, error)) return false;
    list.push_back(t);
  } else if (!Plex::tracksOf(key, kind == "playlist", list, error)) {
    return false;
  }
  if (list.empty()) {
    error = "No tracks";
    return false;
  }
  const Plex::Track& first = list[0];
  const std::string albumArtist = first.albumArtist.empty() ? first.artist : first.albumArtist;
  if (kind == "playlist") {
    plan.folderArtist = "Playlists";
    plan.folderTitle = title;
    plan.title = title;
    plan.artist = "Playlist";
    plan.albumKey = key;
  } else {
    plan.folderArtist = albumArtist;
    plan.folderTitle = first.album;
    plan.title = first.album;
    plan.artist = albumArtist;
    plan.albumKey = kind == "track" ? first.albumKey : key;
  }
  plan.full = kind != "track";
  for (int i = 0; i < static_cast<int>(list.size()); ++i) {
    const Plex::Track& t = list[i];
    if (!t.playable()) continue;
    // An album's (or a single track's) files by their place on the album, a playlist's by its order.
    const int number = kind == "playlist" ? i + 1 : (t.number ? t.number : i + 1);
    // As it is if the player decodes it (no length otherwise: the converter's MP3 is made as it goes).
    const char* extension = t.decodable() && t.container != "mp3" ? "m4a" : "mp3";
    const std::string name = MusicLibrary::fileFor(number, t.title, extension);
    plan.files.push_back({Plex::downloadUrl(t), name, t.decodable() ? t.size : 0});
    plan.tracks.push_back({name, t.title, t.key, t.durationMs});
  }
  if (plan.files.empty()) {
    error = "No tracks to download";
    return false;
  }
  if (!first.thumb.empty()) plan.files.push_back({Plex::pictureUrl(first.thumb, PLEX_COVER_PX), "cover.jpg", 0});
  return true;
}

/** The running download, of either kind: stop it (what is on the card stays). */
void stopDownload(const std::string& id) {
  if (isPlex(id)) {
    MusicDownload::cancel();
  } else {
    AbsDownloader::pause();
  }
}

bool anyDownloadActive() { return AbsDownloader::active() || MusicDownload::status().active; }

void changed() { ++changes; }

void save() {
  JsonDocument doc;
  for (const Entry& e : queue) {
    JsonObject o = doc.add<JsonObject>();
    o["id"] = e.itemId;
    o["title"] = e.title;
    o["author"] = e.author;
    // Not `now`: it lasted across reboots and started books at boot whatever the auto-resume
    // setting said. After a reboot only the setting (or Start now again) starts a download.
    if (e.paused) o["paused"] = true;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(QUEUE_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  file.write(text.data(), text.size());
  file.close();
}

int find(const std::string& id) {
  for (size_t i = 0; i < queue.size(); ++i) {
    if (queue[i].itemId == id) return static_cast<int>(i);
  }
  return -1;
}

void releaseWifi() {
  if (wifiHeld.exchange(false)) AbsWifi::release();
}

void fetchMain(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    std::string error;
    Abs::ItemDetail detail;
    // Hold Wi-Fi from here until the download ends (releaseWifi(), main loop), so it is not
    // dropped between fetching the details and the downloader connecting.
    if (!wifiHeld && AbsWifi::acquire(error)) wifiHeld = true;
    PlexPlan plan;
    if (wifiHeld && isPlex(fetchId)) {
      planPlex(fetchId, fetchTitle, plan, error);
    } else if (wifiHeld) {
      Abs::item(fetchId, detail, error);
    }
    fetchedPlex = std::move(plan);
    fetchedDetail = std::move(detail);
    fetchError = error;
    fetchDone = true;
    fetching = false;
  }
}

bool readCharger() {
#if INX_AUDIO_OUTPUT_BH1098
  return gpio.isUsbConnected();  // the Metalio's charger reports USB input; no BQ25896
#else
  if (!Bq25896::present()) return false;
  Bq25896::Status status;
  return Bq25896::readStatus(status) && Bq25896::externalVbusPresent(status);
#endif
}

/**
 * Books not started with Start now may download: on a charger, unless "Auto-resume downloads when
 * charging" is off (they then wait in the queue until started by hand).
 */
bool chargerDownloadsAllowed() { return onCharger && SETTINGS.autoResumeDownloadsOnCharge; }

void markFailed(const int i, const std::string& error) {
  queue[i].state = State::Failed;
  queue[i].error = error;
  failedAt[i] = millis();
  changed();
}

/** Starts fetching the details of the first book allowed to run now. */
void startNext() {
  if (heldOff || suspended || !activeId.empty() || fetching || fetchDone || anyDownloadActive()) return;
  const uint32_t now = millis();
  for (size_t i = 0; i < queue.size(); ++i) {
    Entry& e = queue[i];
    if (!(e.now || chargerDownloadsAllowed())) continue;
    if (e.state == State::Failed) {
      if (now - failedAt[i] < RETRY_AFTER_MS) continue;
      e.state = State::Waiting;
    }
    if (e.state != State::Waiting) continue;
    if (!fetchTask && xTaskCreatePinnedToCoreWithCaps(fetchMain, "abs_queue", FETCH_STACK, nullptr, 1, &fetchTask,
                                                      tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
      fetchTask = nullptr;
      return;
    }
    e.state = State::Starting;
    e.error.clear();
    fetchId = e.itemId;
    fetchTitle = e.title;
    fetching = true;
    changed();
    xTaskNotifyGive(fetchTask);
    return;
  }
}

}  // namespace

void begin() {
  queue.clear();
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(QUEUE_FILE, O_RDONLY);
  if (file) {
    std::string text;
    char chunk[256];
    for (int n; (n = file.read(chunk, sizeof(chunk))) > 0;) text.append(chunk, static_cast<size_t>(n));
    file.close();
    JsonDocument doc;
    if (deserializeJson(doc, text) == DeserializationError::Ok) {
      for (JsonObject o : doc.as<JsonArray>()) {
        Entry e;
        e.itemId = o["id"] | "";
        e.title = o["title"] | "";
        e.author = o["author"] | "";
        e.paused = o["paused"] | false;
        if (e.paused) e.state = State::Paused;
        if (!e.itemId.empty()) queue.push_back(e);
      }
    }
  }
  failedAt.assign(queue.size(), 0);
  std::string error;
  AbsDownloader::begin(error);  // its task and buffers, now, while memory is plentiful
  AbsWifi::prepare();           // the saved networks, for downloads before the screen is opened
}

void retryFailed() {
  const uint32_t now = millis();
  for (size_t i = 0; i < queue.size(); ++i) {
    if (queue[i].state == State::Failed) failedAt[i] = now - RETRY_AFTER_MS;
  }
}

void holdOff(const bool hold) { heldOff = hold; }

void suspendForScreen() {
  suspended = true;
  if (activeId.empty()) return;
  const int i = find(activeId);
  AudioModule::logf("Downloads: paused for the hotspot");
  stopDownload(activeId);  // resumes from what is on the card
  if (i >= 0) queue[i].state = State::Waiting;
  activeId.clear();
  releaseWifi();
  changed();
}

void resumeAfterScreen() {
  if (!suspended) return;
  suspended = false;
  retryFailed();  // a fetch refused the radio meanwhile: not 10 minutes from now
}

void service() {
  AbsDownloader::service();  // writes downloaded buffers to the card, whatever screen is open
  MusicDownload::service();  // the same for a Plex download

  const uint32_t now = millis();
  if (now - lastChargerPoll >= CHARGER_POLL_MS || lastChargerPoll == 0) {
    lastChargerPoll = now;
    const bool was = onCharger;
    onCharger = readCharger();
    if (was != onCharger) changed();
    if (chargerDownloadsAllowed() && !was) retryFailed();  // plugged in: failed books try again now
  }

  // The details came back: start the download (or note why not).
  if (fetchDone.exchange(false)) {
    const int i = find(fetchId);
    if (i < 0) {
      releaseWifi();  // removed meanwhile
    } else if (queue[i].paused) {
      releaseWifi();  // paused while its details were on the way
    } else if (suspended) {
      releaseWifi();  // the radio was taken meanwhile: wait for it (resumeAfterScreen())
      queue[i].state = State::Waiting;
      changed();
    } else if (!fetchError.empty()) {
      releaseWifi();
      markFailed(i, fetchError);
    } else if (isPlex(fetchId)) {
      std::string error;
      PlexPlan& p = fetchedPlex;
      // Its folder: by name, unless another album of the same name is there (main loop: the card).
      p.folder = MusicLibrary::folderForPlex(p.folderArtist, p.folderTitle, p.albumKey);
      if (MusicDownload::start(fetchId, p.title, p.artist, p.folder, p.files, p.tracks, p.full, p.albumKey, error)) {
        queue[i].state = State::Downloading;
        activeId = queue[i].itemId;
        changed();
      } else {
        releaseWifi();
        markFailed(i, error);
      }
    } else {
      std::string error;
      if (AbsDownloader::start(fetchedDetail, error)) {
        queue[i].state = State::Downloading;
        activeId = queue[i].itemId;
        changed();
      } else {
        releaseWifi();
        markFailed(i, error);
      }
    }
    fetchedDetail = Abs::ItemDetail{};
    fetchedPlex = PlexPlan{};
  }

  // The running download: finished, failed, or no longer allowed (charger gone).
  if (!activeId.empty()) {
    // Either downloader's state, alike: finished, failed, still going.
    bool mine = false;
    bool done = false;
    bool failed = false;
    bool active = false;
    std::string error;
    if (isPlex(activeId)) {
      const MusicDownload::Status m = MusicDownload::status();
      mine = m.key == activeId;
      done = m.done;
      active = m.active;
      failed = !m.active && !m.done && !m.error.empty() && m.error != "Cancelled";
      error = m.error;
    } else {
      const AbsDownloader::Status s = AbsDownloader::status();
      mine = s.itemId == activeId;
      done = s.done;
      failed = s.failed;
      active = s.active;
      error = s.error;
    }
    const int i = find(activeId);
    if (i < 0) {
      activeId.clear();
      releaseWifi();
    } else if (mine && done && !active) {
      queue.erase(queue.begin() + i);  // complete: on the device now
      failedAt.erase(failedAt.begin() + i);
      activeId.clear();
      releaseWifi();
      save();
      changed();
    } else if (mine && failed) {
      activeId.clear();
      releaseWifi();
      markFailed(i, error);
    } else if (!active) {
      queue[i].state = State::Waiting;  // stopped from elsewhere
      activeId.clear();
      releaseWifi();
      changed();
    } else if (!(queue[i].now || chargerDownloadsAllowed())) {
      stopDownload(activeId);  // off the charger (or auto-resume turned off): wait for it again
      queue[i].state = State::Waiting;
      activeId.clear();
      releaseWifi();
      changed();
    }
  }

  startNext();
}

bool keepAwake() {
  if (!onCharger) return false;
  if (!activeId.empty() || fetching) return true;
  // Waiting books keep it awake only if they would start (auto-resume off: Start now books only).
  return std::any_of(queue.begin(), queue.end(), [](const Entry& e) {
    return e.state == State::Waiting && (e.now || SETTINGS.autoResumeDownloadsOnCharge);
  });
}

void shutdown() {
  if (!activeId.empty()) stopDownload(activeId);
}

std::vector<Entry> entries() { return queue; }

bool contains(const std::string& itemId) { return find(itemId) >= 0; }

void add(const std::string& itemId, const std::string& title, const std::string& author, const bool now) {
  const int i = find(itemId);
  if (i >= 0) {
    if (now && !queue[i].now) {
      queue[i].now = true;
      save();
      changed();
    }
    return;
  }
  Entry e;
  e.itemId = itemId;
  e.title = title;
  e.author = author;
  e.now = now;
  queue.push_back(e);
  failedAt.push_back(0);
  save();
  changed();
}

void remove(const std::string& itemId) {
  const int i = find(itemId);
  if (i < 0) return;
  if (activeId == itemId) {
    stopDownload(itemId);
    activeId.clear();
    releaseWifi();
  }
  queue.erase(queue.begin() + i);
  failedAt.erase(failedAt.begin() + i);
  // What it had downloaded so far goes too (a complete copy is not the queue's to delete). A Plex
  // download's finished tracks stay: playable, and skipped if it is queued again.
  AbsLocal::BookMeta meta;
  if (!isPlex(itemId) && AbsLocal::find(itemId, meta) && !meta.complete) AbsLocal::remove(meta);
  save();
  changed();
}

void move(const std::string& itemId, const int delta) {
  const int i = find(itemId);
  const int j = i + delta;
  if (i < 0 || j < 0 || j >= static_cast<int>(queue.size())) return;
  std::swap(queue[i], queue[j]);
  std::swap(failedAt[i], failedAt[j]);
  save();
  changed();
}

void startNow(const std::string& itemId) {
  const int i = find(itemId);
  if (i < 0) return;
  Entry e = queue[i];
  const uint32_t failed = failedAt[i];
  queue.erase(queue.begin() + i);
  failedAt.erase(failedAt.begin() + i);
  e.now = true;
  e.paused = false;
  if (e.state == State::Failed || e.state == State::Paused) e.state = State::Waiting;  // at once
  queue.insert(queue.begin(), e);
  failedAt.insert(failedAt.begin(), e.state == State::Failed ? failed : 0);
  save();
  changed();
}

void pause(const std::string& itemId) {
  const int i = find(itemId);
  if (i < 0) return;
  if (activeId == itemId) {
    stopDownload(itemId);  // resumes from what is on the card
    activeId.clear();
    releaseWifi();
  }
  // A fetch of its details in flight: service() drops the result (the entry is paused).
  queue[i].now = false;
  queue[i].paused = true;
  queue[i].state = State::Paused;
  queue[i].error.clear();
  failedAt[i] = 0;
  save();
  changed();
}

Progress progress(const std::string& itemId) {
  Progress p;
  if (isPlex(itemId)) {
    const MusicDownload::Status m = MusicDownload::status();
    if (m.key != itemId || !m.active) return p;
    p.known = true;
    p.doneBytes = m.doneBytes;
    p.totalBytes = m.totalBytes;
    p.bytesPerSecond = m.bytesPerSecond;
    return p;
  }
  const AbsDownloader::Status s = AbsDownloader::status();
  if (s.itemId != itemId || !s.active) return p;
  p.known = true;
  p.doneBytes = s.doneBytes;
  p.totalBytes = s.totalBytes;
  p.bytesPerSecond = s.bytesPerSecond;
  return p;
}

bool charging() { return onCharger; }

uint32_t changeCounter() { return changes; }

}  // namespace AbsQueue

#endif  // INX_HAS_AUDIO_MODULE
