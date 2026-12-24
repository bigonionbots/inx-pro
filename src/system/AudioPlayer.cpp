/**
 * @file AudioPlayer.cpp
 * @brief Definitions for the audiobook player.
 */

#include "AudioPlayer.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>

#include "AudioLink.h"
#include "AudioModule.h"
#include "AudioOutput.h"
#include "ListeningLog.h"
#include "UsbAudioSink.h"
#if INX_AUDIO_OUTPUT_BH1098
#include "system/metalio/MetalioHeadphones.h"
#endif
#include "abs/AbsClient.h"
#include "abs/AbsCovers.h"
#include "abs/AbsLocal.h"
#include "abs/AbsWifi.h"
#include "audio/AudioSource.h"
#include "audio/AudiobookIndex.h"
#include "audio/HttpAudioFile.h"
#include "audio/LiveHttpFile.h"
#include "audio/Mp3StreamSource.h"
#include "audio/TimeStretch.h"
#include "plex/MusicLibrary.h"
#include "plex/PlexClient.h"
#include "util/SdIoMutex.h"

namespace AudioPlayer {

namespace {

using audiolink::PlayState;
using audiolink::Type;

constexpr const char* PROGRESS_FILE = "/.system/audio_progress.txt";
constexpr size_t QUEUE_BYTES = 512 * 1024;
constexpr size_t DATA_CHUNK = audiolink::MAX_PAYLOAD - 1;  // AUDIO_DATA carries the stream id first
constexpr int REFILL_RECORDS_PER_SERVICE = 16;
constexpr uint32_t SAVE_INTERVAL_MS = 30000;
constexpr uint32_t MODULE_RETRY_MS = 5000;
constexpr uint32_t CONTROL_TIMEOUT_MS = 300;
constexpr uint32_t PREVIOUS_RESTARTS_TRACK_MS = 5000;
constexpr uint32_t STREAM_RETRY_MS = 5000;
/**
 * Progress pushes while playing an Audiobookshelf book: a streamed one every 15 s (Wi-Fi is on
 * anyway); a downloaded one every minute, but only while Wi-Fi happens to be on, so playback
 * never turns the radio on just for this (pause, track changes and stop still push, connecting
 * if need be).
 */
constexpr uint32_t REMOTE_PUSH_INTERVAL_MS = 15000;
constexpr uint32_t LOCAL_PUSH_INTERVAL_MS = 60000;
/** Resuming after a pause this long first asks the server: another device may have moved on. */
constexpr uint32_t RESUME_FETCH_AFTER_MS = 60000;
/**
 * A streamed book paused this long lets go of Wi-Fi (the stream stops; the position is kept), so a
 * forgotten pause does not keep the radio on. Play reconnects and restarts the stream there.
 */
constexpr uint32_t PAUSED_WIFI_OFF_MS = 3 * 60 * 1000;
constexpr const char* WIFI_PARKED_MESSAGE = "Wi-Fi off while paused";
/** How long resumeAfterScreen() keeps the Wi-Fi it was handed, for the stream to take over. */
constexpr uint32_t HANDED_WIFI_HOLD_MS = 20000;
// The feeder keeps Wi-Fi this long after its last stream ends, so a skip, a seek or the next
// chapter reuses the connection instead of turning the radio off and joining again.
constexpr uint32_t FEED_WIFI_LINGER_MS = 20000;
/** While streaming, a log line this often on how the stream keeps up (see logStreamHealth()). */
constexpr uint32_t STREAM_HEALTH_LOG_MS = 20000;
constexpr const char* WIFI_RECONNECTING_MESSAGE = "Reconnecting Wi-Fi...";
constexpr uint32_t SYNC_TOLERANCE_MS = 2000;
constexpr const char* ABS_KEY_PREFIX = "abs:";
constexpr const char* READ_ALOUD_KEY_PREFIX = "readaloud:";

// ---------------------------------------------------------------------------------------------
// Queue between service() (producer, main loop) and the sender task (consumer).

enum class RecordKind : uint8_t { Start, Data, End };

struct RecordHeader {
  RecordKind kind;
  uint8_t streamId;
  uint16_t length;
};

struct Record {
  RecordHeader header;
  uint32_t generation;
  uint8_t data[audiolink::MAX_PAYLOAD];
};

class FeedQueue {
 public:
  bool begin() {
    buffer_ = static_cast<uint8_t*>(heap_caps_malloc(QUEUE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    lock_ = xSemaphoreCreateMutex();
    return buffer_ && lock_;
  }

  /**
   * Appends a record. With a generation, a queue cleared since then drops it silently: the
   * network feeder checks for that only between reads, and clear() can land in between.
   */
  bool push(const RecordKind kind, const uint8_t streamId, const uint8_t* data, const uint16_t length,
            const uint32_t generation = UINT32_MAX) {
    const RecordHeader header{kind, streamId, length};
    xSemaphoreTake(lock_, portMAX_DELAY);
    if (generation != UINT32_MAX && generation != generation_) {
      xSemaphoreGive(lock_);
      return true;
    }
    const bool fits = QUEUE_BYTES - used_ >= sizeof(header) + length;
    if (fits) {
      write(reinterpret_cast<const uint8_t*>(&header), sizeof(header));
      write(data, length);
    }
    xSemaphoreGive(lock_);
    return fits;
  }

  bool pop(Record& out) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    const bool any = used_ >= sizeof(RecordHeader);
    if (any) {
      read(reinterpret_cast<uint8_t*>(&out.header), sizeof(out.header));
      read(out.data, out.header.length);
      out.generation = generation_;
    }
    xSemaphoreGive(lock_);
    return any;
  }

  /** Drops everything queued; records already popped are recognised as stale by their generation. */
  void clear() {
    xSemaphoreTake(lock_, portMAX_DELAY);
    head_ = tail_ = used_ = 0;
    ++generation_;
    xSemaphoreGive(lock_);
  }

  size_t freeBytes() const { return QUEUE_BYTES - used_; }
  size_t usedBytes() const { return used_; }
  uint32_t generation() const { return generation_; }

 private:
  void write(const uint8_t* data, size_t length) {
    while (length > 0) {
      const size_t run = std::min(length, QUEUE_BYTES - head_);
      std::memcpy(buffer_ + head_, data, run);
      head_ = (head_ + run) % QUEUE_BYTES;
      data += run;
      length -= run;
      used_ += run;
    }
  }

  void read(uint8_t* out, size_t length) {
    while (length > 0) {
      const size_t run = std::min(length, QUEUE_BYTES - tail_);
      std::memcpy(out, buffer_ + tail_, run);
      tail_ = (tail_ + run) % QUEUE_BYTES;
      out += run;
      length -= run;
      used_ -= run;
    }
  }

  uint8_t* buffer_ = nullptr;
  SemaphoreHandle_t lock_ = nullptr;
  size_t head_ = 0;
  size_t tail_ = 0;
  std::atomic<size_t> used_{0};
  std::atomic<uint32_t> generation_{0};
};

FeedQueue queue;

void senderTask(void*) {
  static Record record;
  for (;;) {
    if (!queue.pop(record)) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    while (record.generation == queue.generation()) {
      bool sent = false;
      switch (record.header.kind) {
        case RecordKind::Start: {
          audiolink::StreamStartPayload start{};
          start.streamId = record.header.streamId;
          start.codec = record.data[0];
          std::memcpy(&start.startMs, record.data + 1, sizeof(start.startMs));
          sent = AudioOutput::send(Type::StreamStart, &start, sizeof(start), 200);
          break;
        }
        case RecordKind::Data:
          sent = AudioOutput::sendAudio(record.header.streamId, record.data, record.header.length, 200);
          break;
        case RecordKind::End:
          sent = AudioOutput::send(Type::StreamEnd, &record.header.streamId, 1, 200);
          break;
      }
      if (sent) break;
      // Module away: hold the record. A new session restarts the stream, which clears the queue.
      if (!AudioOutput::ready()) vTaskDelay(pdMS_TO_TICKS(50));
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Network feeder: streams Audiobookshelf tracks over HTTP into the queue. It never touches the SD
// card, so unlike the SD path it can run on its own task.

struct FeedJob {
  std::string url;
  std::string name;
  uint32_t startMs = 0;
  uint8_t streamId = 0;
  uint32_t generation = 0;
  uint32_t durationMs = 0;  ///< the track's, when known: paces the download by its bitrate
};

enum class FeedState : uint8_t { Idle, Running, Ended, Failed };

SemaphoreHandle_t feedLock = nullptr;  // pendingJob, jobPending, activeFile, feedError
TaskHandle_t feedTask = nullptr;
FeedJob pendingJob;
bool jobPending = false;
HttpAudioFile* activeFile = nullptr;
LiveHttpFile* activeLive = nullptr;  // a converted stream being read (runLiveFeedJob())
std::string feedError;
std::atomic<uint8_t> feedStreamId{0};
std::atomic<FeedState> feedState{FeedState::Idle};
std::atomic<uint32_t> feedStartMs{0};
std::atomic<bool> feedStartKnown{false};

class FeedGuard {
 public:
  FeedGuard() { xSemaphoreTake(feedLock, portMAX_DELAY); }
  ~FeedGuard() { xSemaphoreGive(feedLock); }
  FeedGuard(const FeedGuard&) = delete;
  FeedGuard& operator=(const FeedGuard&) = delete;
};

bool jobStale(const FeedJob& job) {
  if (queue.generation() != job.generation) return true;
  FeedGuard guard;
  return jobPending;
}

void setActiveFile(HttpAudioFile* file) {
  FeedGuard guard;
  activeFile = file;
}

std::atomic<uint32_t> feedBytes{0};  // bytes the feeder queued, all streams (stream health log)

// The last job's source and file (feeder task only), reused when the next job is the same track.
std::unique_ptr<AudioSource> keptSource;
HttpAudioFile* keptFile = nullptr;  // owned by keptSource
std::string keptUrl;

uint8_t feedChunk[DATA_CHUNK];  // the feeder task's read buffer (both job kinds; one runs at a time)

/**
 * A stream the server converts as it sends it (Plex's data saver, FLAC): no length, no ranges, so
 * LiveHttpFile and Mp3StreamSource read it straight through. Its URL carries where to start
 * ("{offset}", in whole seconds): a seek is a new request. Nothing is kept for the next job.
 */
void runLiveFeedJob(const FeedJob& job, const size_t mark) {
  auto fail = [](const std::string& why) {
    {
      FeedGuard guard;
      feedError = why;
    }
    feedState = FeedState::Failed;
  };
  keptSource.reset();
  keptFile = nullptr;
  const uint32_t startSec = job.startMs / 1000;
  std::string url = job.url;
  url.replace(mark, 8, std::to_string(startSec));
  const uint32_t t0 = millis();
  auto file = std::make_unique<LiveHttpFile>(url);
  LiveHttpFile* raw = file.get();
  {
    FeedGuard guard;
    activeLive = raw;
  }
  const auto done = [] {
    FeedGuard guard;
    activeLive = nullptr;
  };
  std::string error;
  if (!raw->open(error)) {
    done();
    return fail(error);
  }
  Mp3StreamSource source(startSec * 1000, job.durationMs);
  if (!source.open(std::move(file))) {
    done();
    return fail(source.error());
  }
  if (jobStale(job)) {
    done();
    return;
  }
  const uint32_t actual = startSec * 1000;
  AudioModule::logf("Feed: converted stream at %lu s, first bytes in %lu ms", static_cast<unsigned long>(startSec),
                    static_cast<unsigned long>(millis() - t0));
  feedStartMs = actual;
  feedStartKnown = true;
  uint8_t start[5];
  start[0] = static_cast<uint8_t>(source.codec());
  std::memcpy(start + 1, &actual, sizeof(actual));
  queue.push(RecordKind::Start, job.streamId, start, sizeof(start), job.generation);
  for (;;) {
    if (jobStale(job)) break;
    if (queue.freeBytes() < sizeof(RecordHeader) + DATA_CHUNK + 16) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    const size_t n = source.read(feedChunk, sizeof(feedChunk));
    if (n == 0) {
      if (raw->failed()) {
        fail(raw->lastError());
      } else if (!raw->cancelled()) {
        queue.push(RecordKind::End, job.streamId, nullptr, 0, job.generation);
        feedState = FeedState::Ended;
      }
      break;
    }
    queue.push(RecordKind::Data, job.streamId, feedChunk, static_cast<uint16_t>(n), job.generation);
    feedBytes += n;
  }
  done();
}

void runFeedJob(const FeedJob& job, bool& holdsWifi) {
  feedStreamId = job.streamId;
  feedStartKnown = false;
  feedState = FeedState::Running;
  auto fail = [](const std::string& why) {
    {
      FeedGuard guard;
      feedError = why;
    }
    feedState = FeedState::Failed;
  };

  std::string error;
  const uint32_t t0 = millis();
  if (holdsWifi && !AbsWifi::connected()) {
    // The network dropped under the hold: give it back so acquire() joins again.
    AbsWifi::release();
    holdsWifi = false;
  }
  if (!holdsWifi) {
    if (!AbsWifi::acquire(error)) return fail(error);
    holdsWifi = true;
  }
  const uint32_t tWifi = millis();
  const size_t liveMark = job.url.find("{offset}");
  if (liveMark != std::string::npos) return runLiveFeedJob(job, liveMark);
  // The same track again (a skip, a seek): reuse the parsed source and its cached blocks, rather
  // than read the header and the MP4 tables over new connections, which took 15-20 s.
  std::unique_ptr<AudioSource> trackSource;
  HttpAudioFile* raw = nullptr;
  const bool reused = keptSource && keptUrl == job.url;
  if (reused) {
    trackSource = std::move(keptSource);
    raw = keptFile;
    raw->resume();
    setActiveFile(raw);
  } else {
    keptSource.reset();
    keptFile = nullptr;
    // A full URL (Plex: its token in the query) goes as it is, without the Audiobookshelf login.
    const bool absolute = job.url.rfind("http", 0) == 0;
    auto file = std::make_unique<HttpAudioFile>(absolute ? job.url : Abs::url(job.url), !absolute);
    raw = file.get();
    setActiveFile(raw);
    if (!raw->open(error)) {
      setActiveFile(nullptr);
      return fail(error);
    }
    raw->paceFor(job.durationMs);
    trackSource = AudioSource::forName(job.name);
    if (!trackSource || !trackSource->open(std::move(file))) {
      setActiveFile(nullptr);
      return fail(trackSource ? trackSource->error() : "unsupported file type");
    }
  }
  const uint32_t tOpen = millis();
  // Kept for the next job unless a read failed on the network (not merely cancelled).
  auto keep = [&] {
    if (raw->failed() && !raw->cancelled()) return;
    raw->disconnect();
    keptSource = std::move(trackSource);
    keptFile = raw;
    keptUrl = job.url;
  };
  const uint32_t actual = trackSource->seek(job.startMs);
  if (jobStale(job)) {
    setActiveFile(nullptr);
    keep();
    return;
  }
  // Where a stream's start goes; the module starts playing once its first audio arrives.
  AudioModule::logf("Feed: at %lu s; Wi-Fi %lu ms, %s %lu ms, seek %lu ms", static_cast<unsigned long>(actual / 1000),
                    static_cast<unsigned long>(tWifi - t0), reused ? "same file" : "open + header",
                    static_cast<unsigned long>(tOpen - tWifi), static_cast<unsigned long>(millis() - tOpen));
  feedStartMs = actual;
  feedStartKnown = true;
  uint8_t start[5];
  start[0] = static_cast<uint8_t>(trackSource->codec());
  std::memcpy(start + 1, &actual, sizeof(actual));
  queue.push(RecordKind::Start, job.streamId, start, sizeof(start), job.generation);

  for (;;) {
    if (jobStale(job)) break;
    if (queue.freeBytes() < sizeof(RecordHeader) + DATA_CHUNK + 16) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    const size_t n = trackSource->read(feedChunk, sizeof(feedChunk));
    if (n == 0) {
      if (raw->failed()) {
        fail(raw->lastError());
      } else {
        queue.push(RecordKind::End, job.streamId, nullptr, 0, job.generation);
        feedState = FeedState::Ended;
      }
      break;
    }
    queue.push(RecordKind::Data, job.streamId, feedChunk, static_cast<uint16_t>(n), job.generation);
    feedBytes += n;
  }
  setActiveFile(nullptr);
  keep();
}

void feedTaskMain(void*) {
  bool holdsWifi = false;  // across jobs, until FEED_WIFI_LINGER_MS pass without one
  for (;;) {
    const uint32_t woken = ulTaskNotifyTake(pdTRUE, holdsWifi ? pdMS_TO_TICKS(FEED_WIFI_LINGER_MS) : portMAX_DELAY);
    if (woken == 0 && holdsWifi) {
      AbsWifi::release();
      holdsWifi = false;
      continue;
    }
    for (;;) {
      FeedJob job;
      {
        FeedGuard guard;
        if (!jobPending) break;
        job = pendingJob;
        jobPending = false;
      }
      runFeedJob(job, holdsWifi);
    }
  }
}

void ensureNetworkTasks();  // below, once the sync task is declared

void postFeedJob(const FeedJob& job) {
  {
    FeedGuard guard;
    pendingJob = job;
    jobPending = true;
    if (activeFile) activeFile->cancel();
    if (activeLive) activeLive->cancel();
  }
  ensureNetworkTasks();
  if (feedTask) xTaskNotifyGive(feedTask);
}

void cancelFeed() {
  FeedGuard guard;
  jobPending = false;
  if (activeFile) activeFile->cancel();
  if (activeLive) activeLive->cancel();
}

// ---------------------------------------------------------------------------------------------
// Progress sync with Audiobookshelf, on its own task (network only); results go back to the
// main loop through syncResult.

struct SyncRequest {
  bool push = false;
  bool onlyIfConnected = false;  ///< skip it when Wi-Fi is off rather than turn it on
  std::string itemId;
  uint32_t bookMs = 0;
  uint32_t durationMs = 0;
  bool finished = false;
  uint64_t syncedUpdateMs = 0;                 ///< a push: the server's lastUpdate at our last sync
  std::vector<ListeningLog::Upload> sessions;  ///< a push: listening sessions to upload with it
};

struct SyncResult {
  bool valid = false;
  bool push = false;
  bool ok = false;
  std::string itemId;
  std::string error;
  Abs::Progress progress;
  uint32_t pushedBookMs = 0;
  std::vector<std::pair<std::string, uint32_t>> uploaded;  ///< sessions the server took (id, listened ms)
};

SemaphoreHandle_t syncLock = nullptr;
TaskHandle_t syncTask = nullptr;
// One pending push and one pending fetch (a newer one replaces its kind): a fetch queued behind
// the closing push of the previous book must not be lost, nor a push behind a fetch. Pushes go
// first. Results queue up for the main loop, so none overwrites another before it is seen.
SyncRequest pendingPush;
SyncRequest pendingFetch;
bool pushPending = false;
bool fetchPending = false;
std::deque<SyncResult> syncResults;

/** A book's bookmark changes to send, then its list to read (AudioBookmarks). */
struct MarksRequest {
  std::string itemId;
  std::string key;
  AudioBookmarks::Changes changes;
};
struct MarksResult {
  bool ok = false;
  std::string key;
  AudioBookmarks::Changes sent;  ///< what the server took
  std::vector<Abs::Bookmark> server;
  std::string error;
};
MarksRequest pendingMarks;
bool marksPending = false;
std::deque<MarksResult> marksResults;

void runMarks(const MarksRequest& request) {
  MarksResult result;
  result.key = request.key;
  AbsWifi::Use wifi(result.error);
  if (wifi.ok()) {
    const Abs::KeepConnection keep;
    std::string error;
    for (const Abs::Bookmark& b : request.changes.creates) {
      if (Abs::createBookmark(request.itemId, b.timeSeconds, b.title, error)) result.sent.creates.push_back(b);
    }
    for (const Abs::Bookmark& b : request.changes.renames) {
      if (Abs::renameBookmark(request.itemId, b.timeSeconds, b.title, error)) result.sent.renames.push_back(b);
    }
    for (const double t : request.changes.deletes) {
      if (Abs::deleteBookmark(request.itemId, t, error)) result.sent.deletes.push_back(t);
    }
    result.ok = Abs::bookmarks(request.itemId, result.server, result.error);
    if (result.error.empty()) result.error = error;
  }
  xSemaphoreTake(syncLock, portMAX_DELAY);
  marksResults.push_back(std::move(result));
  while (marksResults.size() > 4) marksResults.pop_front();
  xSemaphoreGive(syncLock);
}

void syncTaskMain(void*) {
  // The lastUpdate our own last push left (sync task only), so a push queued behind it is not
  // mistaken for another device's change.
  std::string ownPushItemId;
  uint64_t ownPushUpdateMs = 0;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // One Wi-Fi session for the whole queue: closing a book queues the position, the listening
    // sessions and the bookmarks, and each joining Wi-Fi on its own meant five joins of ~5 s in a
    // row. Off again once the queue is empty (a lingering Wi-Fi was switched off under KOReader sync).
    std::optional<AbsWifi::Use> session;
    std::string sessionError;
    for (;;) {
      SyncRequest request;
      MarksRequest marks;
      bool isMarks = false;
      xSemaphoreTake(syncLock, portMAX_DELAY);
      const bool any = pushPending || fetchPending || marksPending;
      if (pushPending) {
        request = std::move(pendingPush);
        pushPending = false;
      } else if (fetchPending) {
        request = std::move(pendingFetch);
        fetchPending = false;
      } else if (marksPending) {
        marks = std::move(pendingMarks);
        marksPending = false;
        isMarks = true;
      }
      xSemaphoreGive(syncLock);
      if (!any) break;
      // A job that only runs on a connection already up (onlyIfConnected) does not start Wi-Fi.
      if (!session && (isMarks || !request.onlyIfConnected)) session.emplace(sessionError);
      if (isMarks) {
        runMarks(marks);
        continue;
      }

      SyncResult result;
      result.valid = true;
      result.push = request.push;
      result.itemId = request.itemId;
      result.pushedBookMs = request.bookMs;
      if (request.onlyIfConnected && !AbsWifi::connected()) continue;
      AbsWifi::Use wifi(result.error);
      if (wifi.ok()) {
        const Abs::KeepConnection keep;  // the check, the save and the read-back on one connection
        result.ok = Abs::progress(request.itemId, result.progress, result.error);
        // A push never overwrites a position another device moved on to since our last sync (or
        // our own last push): it may have been queued before the main loop saw that position.
        // Reported as a fetch instead, so applySyncResult() adopts it.
        const Abs::Progress& server = result.progress;
        const bool movedElsewhere = server.exists && server.lastUpdateMs != request.syncedUpdateMs &&
                                    !(request.itemId == ownPushItemId && server.lastUpdateMs == ownPushUpdateMs) &&
                                    server.currentMs > request.bookMs + SYNC_TOLERANCE_MS;
        // Listening sessions (the server's listening stats). Not this book's when another device
        // moved it on: a session carries our position, which the server would apply.
        if (result.ok && request.push) {
          for (const ListeningLog::Upload& upload : request.sessions) {
            if (movedElsewhere && upload.itemId == request.itemId) continue;
            std::string ignored;
            if (Abs::syncLocalSession(upload.body, ignored)) {
              result.uploaded.emplace_back(upload.id, upload.listenedMs);
            } else {
              AudioModule::logf("Sync: listening session not sent: %s", ignored.c_str());
            }
          }
        }
        if (result.ok && request.push && movedElsewhere) {
          result.push = false;
          AudioModule::logf("Sync: not pushing %lu s, the server is at %lu s",
                            static_cast<unsigned long>(request.bookMs / 1000),
                            static_cast<unsigned long>(server.currentMs / 1000));
        } else if (result.ok && request.push) {
          result.ok =
              Abs::updateProgress(request.itemId, request.bookMs, request.durationMs, request.finished, result.error);
          // Read it back: its lastUpdate is what "in sync" means from now on.
          if (result.ok) result.ok = Abs::progress(request.itemId, result.progress, result.error);
          if (result.ok) {
            ownPushItemId = request.itemId;
            ownPushUpdateMs = result.progress.lastUpdateMs;
          }
        }
      }
      xSemaphoreTake(syncLock, portMAX_DELAY);
      syncResults.push_back(std::move(result));
      while (syncResults.size() > 4) syncResults.pop_front();
      xSemaphoreGive(syncLock);
    }
  }
}

/**
 * The feeder and the sync task, created the first time an Audiobookshelf book needs them. Their
 * stacks (deep, for TLS) are in PSRAM: in internal RAM their 22 KB, taken as streaming started,
 * left the TLS connections 4 KB and Wi-Fi unable to start again. AbsWifi runs the Wi-Fi steps that
 * touch flash for them on its own internal-stack task. PSRAM-stack tasks must not exit; these never do.
 *
 * Both run on core 1. A TLS handshake is seconds of number crunching (slower with the stack in
 * PSRAM), and on core 0 next to the e-paper update task it kept core 0's idle task from running
 * for 5 s: the task watchdog, which watches only that idle task, rebooted the T5 (core dump:
 * abs_sync in ecdsa_verify).
 */
void ensureNetworkTasks() {
  constexpr UBaseType_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  // Tried again at the next request if it fails; said, as a sync that never runs is otherwise silent.
  if (!feedTask &&
      xTaskCreatePinnedToCoreWithCaps(feedTaskMain, "audio_feed", 12288, nullptr, 2, &feedTask, 1, caps) != pdPASS) {
    feedTask = nullptr;
    AudioModule::logf("Player: could not start the network task (internal RAM %u free)",
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  }
  if (!syncTask &&
      xTaskCreatePinnedToCoreWithCaps(syncTaskMain, "abs_sync", 10240, nullptr, 1, &syncTask, 1, caps) != pdPASS) {
    syncTask = nullptr;
    AudioModule::logf("Sync: could not start the sync task (internal RAM %u free)",
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  }
}

void postSync(const SyncRequest& request) {
  ensureNetworkTasks();
  if (!syncTask) return;
  xSemaphoreTake(syncLock, portMAX_DELAY);
  if (request.push) {
    pendingPush = request;
    pushPending = true;
  } else {
    pendingFetch = request;
    fetchPending = true;
  }
  xSemaphoreGive(syncLock);
  xTaskNotifyGive(syncTask);
}

void postMarks(const MarksRequest& request) {
  ensureNetworkTasks();
  if (!syncTask) return;
  xSemaphoreTake(syncLock, portMAX_DELAY);
  pendingMarks = request;
  marksPending = true;
  xSemaphoreGive(syncLock);
  xTaskNotifyGive(syncTask);
}

SyncResult takeSyncResult() {
  SyncResult result;
  xSemaphoreTake(syncLock, portMAX_DELAY);
  if (!syncResults.empty()) {
    result = std::move(syncResults.front());
    syncResults.pop_front();
  }
  xSemaphoreGive(syncLock);
  return result;
}

// ---------------------------------------------------------------------------------------------
// Player state (main loop only).

struct TrackInfo {
  std::string path;  ///< on the SD card, empty when streamed
  std::string url;   ///< server-relative, streamed tracks only
  std::string name;  ///< file name, picks the reader
  uint32_t startOffsetMs = 0;
  uint32_t durationMs = 0;
  /** Read-aloud books: the track is these bytes of the EPUB (book.path; 0: the whole file at `path`). */
  uint64_t offset = 0;
  uint64_t length = 0;
};

struct Progress {
  int track = 0;
  uint32_t ms = 0;
  bool dirty = false;           ///< listened since the last successful sync
  uint64_t syncedUpdateMs = 0;  ///< the server's lastUpdate at the last sync
};

bool isOpen = false;
bool paused = false;
bool finished = false;
bool remote = false;
bool readAloud = false;  // the open book is a read-aloud EPUB's narration (openReadAloud())
bool music = false;      // the open "book" is music from Plex (openPlex()): no recent list, no server sync
uint8_t repeatMode = 0;  // music: 0 off, 1 the album or playlist, 2 the track (kept from album to album)
// A streamed track's first seconds came slower than they played (a remote server warming up), so
// it stuttered: music waits, held paused, for PREBUFFER_BYTES (2-6 s at 128-320 kbit/s) or at most
// PREBUFFER_MAX_MS, then plays. Not audiobooks: at their bitrate it would delay every seek.
constexpr uint32_t PREBUFFER_BYTES = 96 * 1024;
constexpr uint32_t PREBUFFER_MAX_MS = 6000;
bool prebuffering = false;
uint32_t prebufferFrom = 0;  // feedBytes when it began
uint32_t prebufferStartMs = 0;
Book book;
std::string progressKey;
std::vector<TrackInfo> tracks;
std::vector<AudioChapter> bookChapters;  // in the whole book; empty when the book has none
std::string coverPath;                   // see View::coverPath
uint32_t pausedAtMs = 0;                 // when the current pause began
bool handedWifi = false;                 // resumeAfterScreen() holds an AbsWifi user
uint32_t handedWifiAtMs = 0;             // since then
bool wifiParked = false;                 // streamed book paused long enough to stop the stream
std::string bookAuthor;                  // for the recent list ("" when unknown)
int track = 0;
std::unique_ptr<AudioSource> source;  // SD tracks only; streamed tracks live on the feeder task
uint32_t trackDurationMs = 0;

uint8_t streamId = 0;
bool streamActive = false;
bool endQueued = false;
uint32_t streamStartMs = 0;
uint32_t positionMs = 0;
uint32_t session = 0;
uint32_t lastSaveMs = 0;
uint32_t lastModuleTryMs = 0;
uint32_t retryStreamAtMs = 0;
std::string message;

uint32_t listenedMs = 0;    // heard since the last flushListening()
uint32_t listenTickMs = 0;  // when service() last counted it (0: not playing)

bool syncDirty = false;
uint64_t syncedUpdateMs = 0;
uint32_t lastPushedBookMs = 0;
uint32_t lastPushMs = 0;

std::string baseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot > 0) name.erase(dot);
  return name;
}

using AudiobookIndex::folderCover;
using AudiobookIndex::naturalLess;
/** A folder book's tracks in play order. Caller holds SdIoMutex. */
std::vector<std::string> listAudioFiles(const std::string& folder) { return AudiobookIndex::audioFiles(folder); }

constexpr const char* LOCAL_COVERS = "/.system/cache/audio-covers";
constexpr const char* SPEED_FILE = "/.system/audio_speed.json";

float bookSpeed = 1.0f;     // the open book's
bool openPaused = false;    // the book being opened waits paused (open(..., true)); startBook() reads it
bool speedPending = false;  // changed while paused: the stream restarts on resume

// The sleep timer.
bool sleepTimed = false;  // counts down sleepLeftMs of playing
uint32_t sleepLeftMs = 0;
uint32_t sleepTickMs = 0;      // last countdown step (0: not playing)
bool sleepChapterEnd = false;  // pauses when this chapter (or track) is left
int sleepChapter = -1;
int sleepTrack = -1;

/** The speeds per book (by progress key) and the last one used. Holds SdIoMutex. */
JsonDocument loadSpeeds() {
  JsonDocument doc;
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(SPEED_FILE, O_RDONLY);
  if (file) {
    deserializeJson(doc, file);
    file.close();
  }
  return doc;
}

/** The book's speed: its own, else the last one used, else 1.0. */
float speedFor(const std::string& key) {
  const JsonDocument doc = loadSpeeds();
  const float own = doc["books"][key] | 0.0f;
  if (own > 0.0f) return own;
  const float last = doc["last"] | 1.0f;
  return last > 0.0f ? last : 1.0f;
}

void saveSpeed(const std::string& key, const float speed) {
  JsonDocument doc = loadSpeeds();
  doc["last"] = speed;
  doc["books"][key] = speed;
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(SPEED_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  file.write(text.data(), text.size());
  file.close();
}
constexpr const char* RECENT_FILE = "/.system/audio_recent.json";
constexpr size_t RECENT_MAX = 8;

std::vector<RecentAudiobook> loadRecent() {
  std::vector<RecentAudiobook> out;
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(RECENT_FILE, O_RDONLY);
  if (!file) return out;
  std::string text;
  char chunk[256];
  for (int n; (n = file.read(chunk, sizeof(chunk))) > 0;) text.append(chunk, static_cast<size_t>(n));
  file.close();
  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok) return out;
  for (JsonObject r : doc.as<JsonArray>()) {
    RecentAudiobook entry;
    entry.itemId = r["id"] | "";
    entry.path = AudiobookIndex::canonicalPath(r["path"] | "");  // saved under /Audiobooks
    entry.folder = r["folder"] | false;
    entry.title = r["title"] | "";
    entry.author = r["author"] | "";
    entry.coverPath = r["cover"] | "";
    entry.positionMs = r["positionMs"] | 0u;
    entry.durationMs = r["durationMs"] | 0u;
    // Entries written before local books were listed are streamed books: cover by item id.
    if (entry.coverPath.empty() && !entry.itemId.empty()) entry.coverPath = AbsCovers::path(entry.itemId);
    if (!entry.itemId.empty() || !entry.path.empty()) out.push_back(entry);
  }
  return out;
}

void saveRecent(const std::vector<RecentAudiobook>& recent) {
  JsonDocument doc;
  for (const RecentAudiobook& r : recent) {
    JsonObject o = doc.add<JsonObject>();
    if (!r.itemId.empty()) o["id"] = r.itemId;
    if (!r.path.empty()) {
      o["path"] = r.path;
      o["folder"] = r.folder;
    }
    o["title"] = r.title;
    o["author"] = r.author;
    if (!r.coverPath.empty()) o["cover"] = r.coverPath;
    o["positionMs"] = r.positionMs;
    o["durationMs"] = r.durationMs;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock lock;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(RECENT_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  file.write(text.data(), text.size());
  file.close();
}

bool sameRecent(const RecentAudiobook& a, const RecentAudiobook& b) {
  return a.itemId.empty() && b.itemId.empty() ? a.path == b.path : a.itemId == b.itemId;
}

/** The book to the front of the recent list, with its position now. */
void noteRecent(RecentAudiobook entry) {
  std::vector<RecentAudiobook> recent = loadRecent();
  for (auto it = recent.begin(); it != recent.end(); ++it) {
    if (!sameRecent(*it, entry)) continue;
    // Streaming a book that was also downloaded: keep where the download is.
    if (entry.path.empty()) {
      entry.path = it->path;
      entry.folder = it->folder;
    }
    if (entry.coverPath.empty()) entry.coverPath = it->coverPath;
    if (entry.author.empty()) entry.author = it->author;
    recent.erase(it);
    break;
  }
  recent.insert(recent.begin(), entry);
  if (recent.size() > RECENT_MAX) recent.resize(RECENT_MAX);
  saveRecent(recent);
}

/**
 * Copies cover art embedded in an audio file into the cache once (named by a hash of the file's
 * path), so the screen draws a small file rather than seeking into a large one. Holds SdIoMutex.
 */
/** Where an audio file's embedded cover is cached (named by a hash of the file's path). */
std::string embeddedCoverPath(const std::string& audioPath, const bool png) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : audioPath) hash = (hash ^ c) * 16777619u;
  char name[48];
  snprintf(name, sizeof(name), "%s/%08x.%s", LOCAL_COVERS, static_cast<unsigned>(hash), png ? "png" : "jpg");
  return name;
}

std::string cacheEmbeddedCover(const std::string& audioPath, const uint64_t offset, const uint32_t length,
                               const bool png) {
  const std::string cached = embeddedCoverPath(audioPath, png);
  const char* name = cached.c_str();
  SdIoMutex::Lock lock;
  if (SdMan.exists(name)) return name;
  SdMan.mkdir("/.system/cache");
  SdMan.mkdir(LOCAL_COVERS);
  FsFile in = SdMan.open(audioPath.c_str(), O_RDONLY);
  const std::string temporary = std::string(name) + ".tmp";
  FsFile out = SdMan.open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  bool ok = in && out && in.seekSet(offset);
  uint8_t buffer[2048];
  for (uint32_t left = length; ok && left > 0;) {
    const int n = in.read(buffer, std::min<uint32_t>(left, sizeof(buffer)));
    ok = n > 0 && out.write(buffer, static_cast<size_t>(n)) == static_cast<size_t>(n);
    left -= n > 0 ? static_cast<uint32_t>(n) : left;
  }
  if (in) in.close();
  if (out) out.close();
  if (ok) ok = SdMan.rename(temporary.c_str(), name);
  if (!ok) SdMan.remove(temporary.c_str());
  return ok ? name : "";
}

bool isAbsBook() { return !book.absItemId.empty(); }

uint32_t bookMs() {
  return track < static_cast<int>(tracks.size()) ? tracks[track].startOffsetMs + positionMs : positionMs;
}

uint32_t bookDurationMs() {
  if (tracks.empty()) return 0;
  return tracks.back().startOffsetMs + tracks.back().durationMs;
}

/** The open book as a recent-list entry, with its position now. */
RecentAudiobook currentRecent() {
  RecentAudiobook r;
  r.itemId = book.absItemId;
  if (!remote) {
    r.path = book.path;
    r.folder = book.folder;
  }
  r.title = book.title;
  r.author = bookAuthor;
  r.coverPath = coverPath;
  r.positionMs = bookMs();
  r.durationMs = bookDurationMs();
  if (!isAbsBook() && tracks.size() > 1) {
    // A folder of files: no offsets from a server. Sum the track lengths, once all are known.
    uint32_t before = 0;
    uint32_t total = 0;
    bool known = true;
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
      if (tracks[i].durationMs == 0) known = false;
      if (i < track) before += tracks[i].durationMs;
      total += tracks[i].durationMs;
    }
    r.positionMs = before + positionMs;
    r.durationMs = known ? total : 0;
  }
  return r;
}

// Progress file, one line per book: "<track>\t<ms>\t<dirty>\t<synced>\t<key>". Lines from the first
// version have only "<track>\t<ms>\t<key>".
std::vector<std::pair<std::string, Progress>> loadAllProgress() {
  std::vector<std::pair<std::string, Progress>> entries;
  FsFile file = SdMan.open(PROGRESS_FILE, O_RDONLY);
  if (!file) return entries;
  std::string line;
  auto flush = [&]() {
    std::vector<std::string> fields;
    size_t at = 0;
    for (int i = 0; i < 4; ++i) {
      const size_t tab = line.find('\t', at);
      if (tab == std::string::npos) break;
      fields.push_back(line.substr(at, tab - at));
      at = tab + 1;
    }
    if (fields.size() >= 2) {
      Progress p;
      p.track = std::atoi(fields[0].c_str());
      p.ms = static_cast<uint32_t>(std::strtoul(fields[1].c_str(), nullptr, 10));
      std::string key;
      if (fields.size() == 4) {
        p.dirty = fields[2] == "1";
        p.syncedUpdateMs = std::strtoull(fields[3].c_str(), nullptr, 10);
        key = line.substr(at);
      } else {
        // Old line: everything after the second tab is the path.
        key = line.substr(fields[0].size() + fields[1].size() + 2);
      }
      entries.emplace_back(AudiobookIndex::canonicalPath(key), p);  // keys saved under /Audiobooks
    }
    line.clear();
  };
  char chunk[256];
  int got;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) {
    for (int i = 0; i < got; ++i) {
      if (chunk[i] == '\n') {
        flush();
      } else if (chunk[i] != '\r') {
        line += chunk[i];
      }
    }
  }
  flush();
  file.close();
  return entries;
}

/** Hands the time heard since the last call to the listening log (stats, server sessions). */
/** The open book as the listening log knows it. */
ListeningLog::BookInfo currentBookInfo() {
  const RecentAudiobook r = currentRecent();
  ListeningLog::BookInfo info;
  info.key = r.itemId.empty() ? r.path : r.itemId;
  info.itemId = r.itemId;
  info.title = r.title;
  info.author = r.author;
  info.positionMs = r.positionMs;
  info.durationMs = r.durationMs;
  return info;
}

void flushListening() {
  if (!isOpen || listenedMs == 0) return;
  ListeningLog::record(currentBookInfo(), listenedMs);
  listenedMs = 0;
}

/** Counts listening: time the module plays our stream (main loop, every service()). */
void countListening() {
  const AudioLink::ModuleStatus module = AudioOutput::status();
  const bool playing = isOpen && !paused && streamActive && module.valid && module.status.streamId == streamId &&
                       static_cast<PlayState>(module.status.playState) == PlayState::Playing;
  if (!playing) {
    listenTickMs = 0;
    return;
  }
  const uint32_t now = millis();
  // A stalled loop still counts (the module kept playing), up to a bound.
  if (listenTickMs != 0) listenedMs += std::min<uint32_t>(now - listenTickMs, 30000);
  listenTickMs = now;
}

void saveProgress() {
  if (!isOpen) return;
  flushListening();
  // The recent list (Audiobooks page, Home widget) keeps the book's place. A read-aloud book is an
  // EPUB: the reader keeps its place, and the Audiobooks page could not open it.
  if (!readAloud && !music) noteRecent(currentRecent());
  if (isAbsBook()) {
    const uint32_t now = bookMs();
    const uint32_t moved = now > lastPushedBookMs ? now - lastPushedBookMs : lastPushedBookMs - now;
    if (moved > SYNC_TOLERANCE_MS) syncDirty = true;
  }
  SdIoMutex::Lock lock;
  auto entries = loadAllProgress();
  const Progress now{track, positionMs, syncDirty, syncedUpdateMs};
  bool found = false;
  for (auto& entry : entries) {
    if (entry.first == progressKey) {
      entry.second = now;
      found = true;
    }
  }
  if (!found) entries.emplace_back(progressKey, now);
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(PROGRESS_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  for (const auto& entry : entries) {
    char prefix[64];
    const int n = snprintf(prefix, sizeof(prefix), "%d\t%lu\t%d\t%llu\t", entry.second.track,
                           static_cast<unsigned long>(entry.second.ms), entry.second.dirty ? 1 : 0,
                           static_cast<unsigned long long>(entry.second.syncedUpdateMs));
    file.write(prefix, n);
    file.write(entry.first.data(), entry.first.size());
    file.write("\n", 1);
  }
  file.close();
  lastSaveMs = millis();
}

void requestPush(const bool onlyIfConnected = false) {
  if (!isAbsBook() || !Abs::signedIn()) return;
  SyncRequest request;
  request.push = true;
  request.onlyIfConnected = onlyIfConnected;
  request.itemId = book.absItemId;
  request.bookMs = finished ? bookDurationMs() : bookMs();
  request.durationMs = bookDurationMs();
  request.finished = finished;
  request.syncedUpdateMs = syncedUpdateMs;
  flushListening();  // so the sessions carry the time up to now
  request.sessions = ListeningLog::pendingUploads();
  postSync(request);
  lastPushMs = millis();
}

/** Reads the server's position (adopted by applySyncResult() if it moved on elsewhere). */
void requestMarksSync();  // below

void requestFetch() {
  if (!isAbsBook() || !Abs::signedIn()) return;
  SyncRequest fetch;
  fetch.itemId = book.absItemId;
  postSync(fetch);
  requestMarksSync();  // the bookmarks too, whenever the position is read
}

void sendControl(const Type type, const void* payload = nullptr, const size_t length = 0) {
  if (AudioOutput::ready()) AudioOutput::send(type, payload, length, CONTROL_TIMEOUT_MS);
}

void stopStream() {
  prebuffering = false;
  queue.clear();
  if (remote) cancelFeed();
  if (streamActive) sendControl(Type::StreamStop, &streamId, 1);
  streamActive = false;
  endQueued = false;
  retryStreamAtMs = 0;
}

bool openTrack(const int index) {
  source.reset();
  if (index < 0 || index >= static_cast<int>(tracks.size())) return false;
  track = index;
  if (remote) {
    // The feeder opens streamed tracks; the duration comes from the server.
    trackDurationMs = tracks[index].durationMs;
    return true;
  }
  const TrackInfo& info = tracks[index];
  const uint32_t openStartMs = millis();
  auto next = AudioSource::forName(info.name);
  if (!next) {
    message = "Unsupported file: " + baseName(info.name);
    return false;
  }
  SdIoMutex::Lock lock;
  // A read-aloud book's tracks are all in its EPUB (book.path, kept once rather than per track).
  if (!next->open(info.length ? AudioFile::openSdRange(readAloud ? book.path : info.path, info.offset, info.length)
                              : AudioFile::openSd(info.path))) {
    message = baseName(info.name) + ": " + next->error();
    AudioModule::logf("Player: %s", message.c_str());
    return false;
  }
  trackDurationMs = next->durationMs() ? next->durationMs() : info.durationMs;
  // A local book's offsets and durations are known only once its files are opened.
  if (tracks[index].durationMs == 0) tracks[index].durationMs = trackDurationMs;
  // A single .m4b has its chapters inside: used unless the server's are known (downloads made
  // before chapters were saved have none, and the file's are the same ones).
  if (tracks.size() == 1 && bookChapters.empty()) bookChapters = next->chapters();
  // Cover art in the file, when the book has no other cover yet.
  uint64_t coverOffset = 0;
  uint32_t coverLength = 0;
  bool coverPng = false;
  if (coverPath.empty() && !readAloud && next->embeddedCover(coverOffset, coverLength, coverPng)) {
    coverPath = cacheEmbeddedCover(info.path, coverOffset, coverLength, coverPng);
  }
  source = std::move(next);
  AudioModule::logf("Player: track %d/%d opened in %lu ms", index + 1, static_cast<int>(tracks.size()),
                    static_cast<unsigned long>(millis() - openStartMs));
  return true;
}

/** Starts a new stream at ms in the current track. The module drops anything of the old one. */
void startStream(uint32_t ms) {
  stopStream();
  if (!remote && !source) return;
  if (wifiParked) {
    // Any restart (play, a seek, a chapter) ends the Wi-Fi pause; only playing waits on Wi-Fi.
    wifiParked = false;
    message = paused ? "" : WIFI_RECONNECTING_MESSAGE;
  }
  if (paused) pausedAtMs = millis();  // a seek while paused starts the wait again
  if (trackDurationMs && ms >= trackDurationMs) ms = trackDurationMs > 1000 ? trackDurationMs - 1000 : 0;
  streamId = static_cast<uint8_t>(streamId + 1);
  finished = false;
  if (remote) {
    AudioModule::logf("Player: stream from %lu s", static_cast<unsigned long>(ms / 1000));
    FeedJob job;
    job.url = tracks[track].url;
    job.name = tracks[track].name;
    job.startMs = ms;
    job.durationMs = tracks[track].durationMs;
    job.streamId = streamId;
    job.generation = queue.generation();
    postFeedJob(job);
  } else {
    {
      SdIoMutex::Lock lock;
      ms = source->seek(ms);
    }
    uint8_t start[5];
    start[0] = static_cast<uint8_t>(source->codec());
    std::memcpy(start + 1, &ms, sizeof(ms));
    queue.push(RecordKind::Start, streamId, start, sizeof(start));
  }
  streamStartMs = ms;
  positionMs = ms;
  streamActive = true;
  prebuffering = remote && music;
  if (prebuffering) {
    prebufferFrom = feedBytes.load();
    prebufferStartMs = millis();
  }
  sendControl(paused || prebuffering ? Type::Pause : Type::Resume);
}

/** Music's head start (see PREBUFFER_BYTES): plays once enough has come, or the wait is over. */
void servicePrebuffer() {
  if (!prebuffering) return;
  // The feed's end or failure counts once it is this stream's (the last track's may linger).
  const FeedState state = feedState;
  const bool feedOver = feedStreamId == streamId && (state == FeedState::Ended || state == FeedState::Failed);
  const bool enough = feedBytes.load() - prebufferFrom >= PREBUFFER_BYTES ||
                      millis() - prebufferStartMs >= PREBUFFER_MAX_MS || feedOver || !streamActive;
  if (!enough) return;
  prebuffering = false;
  if (streamActive && !paused) sendControl(Type::Resume);
  AudioModule::logf("Player: playing after %lu ms, %lu KB ahead",
                    static_cast<unsigned long>(millis() - prebufferStartMs),
                    static_cast<unsigned long>((feedBytes.load() - prebufferFrom) / 1024));
}

/** The chapter playing at ms in the book, -1 before the first (or without chapters). */
int chapterAt(const uint32_t ms) {
  int found = -1;
  for (int i = 0; i < static_cast<int>(bookChapters.size()); ++i) {
    if (bookChapters[i].startMs <= ms) found = i;
  }
  return found;
}

/** Where chapter c ends: the next one's start, or the end of the book (0 if unknown). */
uint32_t chapterEndMs(const int c) {
  if (c + 1 < static_cast<int>(bookChapters.size())) return bookChapters[c + 1].startMs;
  return bookDurationMs();
}

/** Jumps to a position in the whole book (tracks with offsets: Audiobookshelf books, single files). */
void seekBook(const uint32_t ms) {
  int target = 0;
  for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
    if (tracks[i].startOffsetMs <= ms) target = i;
  }
  if (target != track && !openTrack(target)) return;
  startStream(ms - tracks[target].startOffsetMs);
}

}  // namespace

void wakeModule() {
  if (millis() - lastModuleTryMs < MODULE_RETRY_MS && lastModuleTryMs != 0) return;
  lastModuleTryMs = millis();
  // Link first, then power: the bridge enumerates once VBUS comes up (see AudioModule).
  if (!AudioModule::isLinkEnabled()) AudioModule::setLinkEnabled(true);
  if (!AudioModule::isPowerOn()) {
    const auto snapshot = AudioModule::snapshot();
    if (!snapshot.externalVbus) AudioModule::setPower(true);
  }
}

namespace {

void refill() {
  if (remote || !streamActive || endQueued || !source) return;
  static uint8_t chunk[DATA_CHUNK];
  SdIoMutex::Lock lock;
  for (int i = 0; i < REFILL_RECORDS_PER_SERVICE; ++i) {
    if (queue.freeBytes() < sizeof(RecordHeader) + DATA_CHUNK + 16) return;
    const size_t n = source->read(chunk, sizeof(chunk));
    if (n == 0) {
      queue.push(RecordKind::End, streamId, nullptr, 0);
      endQueued = true;
      return;
    }
    queue.push(RecordKind::Data, streamId, chunk, static_cast<uint16_t>(n));
  }
}

/** Picks up what the network feeder did for the current stream. */
void updateFromFeeder() {
  if (!remote || !streamActive || feedStreamId != streamId) return;
  if (feedStartKnown) {
    feedStartKnown = false;
    streamStartMs = feedStartMs;
  }
  const FeedState state = feedState;
  if (state == FeedState::Ended) endQueued = true;
  if (state == FeedState::Failed && retryStreamAtMs == 0) {
    {
      FeedGuard guard;
      message = "Network: " + feedError + ", retrying";
    }
    AudioModule::logf("Player: %s", message.c_str());
    retryStreamAtMs = millis() + STREAM_RETRY_MS;
  }
}

void finishTrack() {
  // Music on repeat: the same track again, or the album from its first track after the last.
  if (music && repeatMode == 2) {
    startStream(0);
    return;
  }
  if (music && repeatMode == 1 && track + 1 >= static_cast<int>(tracks.size()) && openTrack(0)) {
    startStream(0);
    saveProgress();
    return;
  }
  if (track + 1 < static_cast<int>(tracks.size()) && openTrack(track + 1)) {
    startStream(0);
    saveProgress();
    requestPush();
    return;
  }
  streamActive = false;
  finished = true;
  positionMs = trackDurationMs;
  saveProgress();
  if (!readAloud) ListeningLog::finished(currentBookInfo());  // a read-aloud EPUB is the reader's
  requestPush();
}

void updateFromModule() {
  const AudioLink::ModuleStatus module = AudioOutput::status();
  if (!module.valid || !streamActive || module.status.streamId != streamId) return;
  const auto state = static_cast<PlayState>(module.status.playState);
  if (state == PlayState::Idle) return;
  positionMs = streamStartMs + module.status.playedMs;
  if (trackDurationMs && positionMs > trackDurationMs) positionMs = trackDurationMs;
  if (state == PlayState::Playing && message == WIFI_RECONNECTING_MESSAGE) message.clear();  // back
  if (state == PlayState::Finished && endQueued) finishTrack();
}

/**
 * Reconciles with the server, without trusting either clock: the server changed if its lastUpdate
 * moved since our last sync, and we changed if we listened since then (syncDirty). Only the server
 * changed: adopt it. Only we changed: push. Both: the further position wins.
 */
uint32_t marksVersion = 0;

/** The open book's bookmarks go to its Audiobookshelf item (not an episode's: the server can't). */
bool marksOnServer() { return isOpen && !readAloud && isAbsBook() && !Abs::isEpisode(book.absItemId); }

/** Sends the open book's bookmark changes and reads its list back. */
void requestMarksSync() {
  if (!marksOnServer() || !Abs::signedIn()) return;
  MarksRequest request;
  request.itemId = book.absItemId;
  request.key = progressKey;
  request.changes = AudioBookmarks::pending(progressKey);
  postMarks(request);
}

void applyMarksResult() {
  MarksResult result;
  xSemaphoreTake(syncLock, portMAX_DELAY);
  const bool any = !marksResults.empty();
  if (any) {
    result = std::move(marksResults.front());
    marksResults.pop_front();
  }
  xSemaphoreGive(syncLock);
  if (!any) return;
  if (!result.ok) {
    AudioModule::logf("Bookmarks: sync failed: %s", result.error.c_str());
    return;
  }
  AudioBookmarks::applySync(result.key, result.sent, result.server);
  ++marksVersion;
  AudioModule::logf("Bookmarks: synced, %u on the server, sent %u new, %u renamed, %u deleted",
                    static_cast<unsigned>(result.server.size()), static_cast<unsigned>(result.sent.creates.size()),
                    static_cast<unsigned>(result.sent.renames.size()),
                    static_cast<unsigned>(result.sent.deletes.size()));
}

void applySyncResult() {
  const SyncResult result = takeSyncResult();
  if (!result.valid) return;
  for (const auto& upload : result.uploaded) ListeningLog::uploaded(upload.first, upload.second);
  if (!result.uploaded.empty()) {
    AudioModule::logf("Sync: %u listening session%s sent", static_cast<unsigned>(result.uploaded.size()),
                      result.uploaded.size() == 1 ? "" : "s");
  }
  if (!isOpen || result.itemId != book.absItemId) return;
  if (!result.push) {
    AudioModule::logf(
        "Sync: %s, server %s at %lu s, here %lu s%s", result.ok ? "fetched" : "fetch failed",
        result.progress.exists ? (result.progress.lastUpdateMs != syncedUpdateMs ? "changed" : "same") : "none",
        static_cast<unsigned long>(result.progress.currentMs / 1000), static_cast<unsigned long>(bookMs() / 1000),
        syncDirty ? " (listened)" : "");
  }
  if (!result.ok) {
    AudioModule::logf("Sync: %s", result.error.c_str());
    return;
  }
  const Abs::Progress& server = result.progress;
  if (result.push) {
    // Bookmark changes a missed sync left behind go up with the position.
    if (marksOnServer() && !AudioBookmarks::pending(progressKey).empty()) requestMarksSync();
    syncedUpdateMs = server.lastUpdateMs;
    lastPushedBookMs = result.pushedBookMs;
    const uint32_t now = bookMs();
    const uint32_t moved = now > lastPushedBookMs ? now - lastPushedBookMs : lastPushedBookMs - now;
    syncDirty = moved > SYNC_TOLERANCE_MS;
    saveProgress();
    return;
  }
  if (!server.exists) {
    if (bookMs() > 0) requestPush();
    return;
  }
  const bool serverChanged = server.lastUpdateMs != syncedUpdateMs;
  if (!serverChanged) {
    if (syncDirty) requestPush();
    return;
  }
  if (!syncDirty || server.currentMs > bookMs()) {
    const uint32_t local = bookMs();
    const uint32_t gap = server.currentMs > local ? server.currentMs - local : local - server.currentMs;
    syncedUpdateMs = server.lastUpdateMs;
    lastPushedBookMs = server.currentMs;
    syncDirty = false;
    if (gap > SYNC_TOLERANCE_MS) {
      seekBook(server.currentMs);  // quietly: the log says so
      AudioModule::logf("Sync: moved to %lu s from the server", static_cast<unsigned long>(server.currentMs / 1000));
    }
    saveProgress();
  } else {
    requestPush();
  }
}

/**
 * Common tail of open(), openRemote() and openReadAloud(): saved position (or `start`), playback,
 * first sync.
 */
bool startBook(const Progress* start = nullptr) {
  // The book's playback speed, before its stream starts.
  bookSpeed = readAloud ? 1.0f : speedFor(progressKey);
  speedPending = false;
  UsbAudioSink::setSpeed(bookSpeed);
  Progress saved;
  if (start) {
    saved = *start;
  } else {
    SdIoMutex::Lock lock;
    const auto entries = loadAllProgress();
    const auto match =
        std::find_if(entries.begin(), entries.end(), [](const auto& entry) { return entry.first == progressKey; });
    if (match != entries.end()) saved = match->second;
  }
  if (saved.track < 0 || saved.track >= static_cast<int>(tracks.size())) saved = {};
  if (!openTrack(saved.track)) return false;
  isOpen = true;
  paused = openPaused;
  finished = false;
  positionMs = saved.ms;
  syncDirty = saved.dirty;
  syncedUpdateMs = saved.syncedUpdateMs;
  lastPushedBookMs = syncDirty ? 0 : bookMs();
  lastPushMs = millis();  // the first periodic push comes an interval after the opening fetch
  lastModuleTryMs = 0;
  wakeModule();
  session = AudioOutput::sessionCounter();
  if (paused) {
    // Opened paused: no stream until play, which starts one here (as after a Wi-Fi pause).
    pausedAtMs = millis();
    wifiParked = true;
  } else if (AudioOutput::ready()) {
    startStream(saved.ms);
  }
  requestFetch();  // and the bookmarks
  ++marksVersion;
  AudioModule::logf("Player: %s%s, track %d/%d at %lu s", book.title.c_str(), remote ? " (streaming)" : "", track + 1,
                    static_cast<int>(tracks.size()), static_cast<unsigned long>(saved.ms / 1000));
  return true;
}

}  // namespace

void begin() {
  if (!queue.begin()) {
    AudioModule::logf("Player: out of memory");
    return;
  }
  feedLock = xSemaphoreCreateMutex();
  syncLock = xSemaphoreCreateMutex();
  // The sender only moves the queue to the link (no flash, no Wi-Fi): its stack can be in PSRAM,
  // leaving internal RAM to the Wi-Fi driver (it failed to start in the reader: "Expected to init
  // 4 rx buffer"). A PSRAM-stack task must not exit, and this one never does.
  xTaskCreatePinnedToCoreWithCaps(senderTask, "audio_send", 6144, nullptr, 3, nullptr, tskNO_AFFINITY,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  // USB headphones: the module's work done here when an adapter is plugged in instead.
  UsbAudioSink::begin();
  // The feeder and the sync task start on first use (ensureNetworkTasks()).
}

std::vector<Book> listBooks() {
  std::vector<Book> books;
  for (const AudiobookIndex::Book& b : AudiobookIndex::books()) {
    Book found{b.path, b.title, b.folder, b.absItemId, b.author, b.coverPath, b.durationMs};
    // A podcast episode: its podcast first, so episodes sort together and say what they are.
    if (!b.absItemId.empty() && Abs::isEpisode(b.absItemId) && !b.author.empty())
      found.title = b.author + " - " + b.title;
    books.push_back(found);
  }
  return books;
}

std::vector<RecentAudiobook> recentAudiobooks() { return loadRecent(); }

bool openRecent(const RecentAudiobook& recent, const bool startPaused) {
  if (recent.path.empty()) return false;
  {
    SdIoMutex::Lock lock;
    if (!SdMan.exists(recent.path.c_str())) return false;
  }
  Book b;
  b.path = recent.path;
  b.title = recent.title;
  b.folder = recent.folder;
  return open(b, startPaused);
}

std::string coverFor(const Book& b) {
  if (!b.coverPath.empty()) return b.coverPath;
  if (!b.absItemId.empty() && AbsCovers::cached(b.absItemId)) return AbsCovers::path(b.absItemId);
  if (b.folder) return folderCover(b.path);
  SdIoMutex::Lock lock;
  for (const bool png : {false, true}) {
    const std::string cached = embeddedCoverPath(b.path, png);
    if (SdMan.exists(cached.c_str())) return cached;
  }
  return "";
}

bool open(const Book& next, const bool startPaused) {
  struct PausedFlag {
    explicit PausedFlag(const bool on) { openPaused = on; }
    ~PausedFlag() { openPaused = false; }
  } pausedFlag(startPaused);
  stop();
  wifiParked = false;
  message.clear();
  book = next;
  remote = false;
  readAloud = false;
  music = false;
  tracks.clear();
  bookChapters.clear();
  coverPath.clear();
  AbsLocal::BookMeta meta;
  if (AbsLocal::read(next.path, meta) && meta.complete) {
    // Downloaded from Audiobookshelf, or linked to it (a folder's .abs.json, a file's sidecar): the
    // track order and offsets it records, and progress sync.
    book.absItemId = meta.itemId;
    std::transform(meta.tracks.begin(), meta.tracks.end(), std::back_inserter(tracks), [&next](const Abs::Track& t) {
      const std::string path = next.folder ? next.path + "/" + t.filename : next.path;
      return TrackInfo{path, "", t.filename, t.startOffsetMs, t.durationMs};
    });
    bookChapters = meta.chapters;
    bookAuthor = meta.author;
  } else {
    book.absItemId.clear();
    bookAuthor.clear();
    // The index knows the book's tracks, their durations and its chapters up front (a folder's
    // chapters are its tracks), and what its tags call it.
    AudiobookIndex::Book indexed;
    AudiobookIndex::Details details;
    if (AudiobookIndex::find(next.path, indexed) && AudiobookIndex::details(indexed, details) &&
        !details.tracks.empty()) {
      for (const AudiobookIndex::Track& t : details.tracks) {
        tracks.push_back(TrackInfo{t.path, "", t.path, t.startMs, t.durationMs});
      }
      if (next.folder) bookChapters = details.chapters;  // a single file's own chapters load as it opens
      if (!indexed.title.empty()) book.title = indexed.title;
      bookAuthor = indexed.author;
      coverPath = indexed.coverPath;
    } else {
      std::vector<std::string> files;
      {
        SdIoMutex::Lock lock;
        files = next.folder ? listAudioFiles(next.path) : std::vector<std::string>{next.path};
      }
      std::transform(files.begin(), files.end(), std::back_inserter(tracks),
                     [](const std::string& file) { return TrackInfo{file, "", file, 0, 0}; });
    }
  }
  if (tracks.empty()) {
    message = "No audio files";
    return false;
  }
  // The cover: the server's (cached, or fetched now if online) for an Audiobookshelf book, else an
  // image in the book's folder; a single file's embedded art is picked up when it opens.
  if (isAbsBook() && AbsCovers::cached(book.absItemId)) {
    coverPath = AbsCovers::path(book.absItemId);
  } else {
    if (isAbsBook()) AbsCovers::request({book.absItemId});
    if (next.folder && coverPath.empty()) coverPath = folderCover(next.path);
  }
  // Downloaded and streamed copies of one Audiobookshelf book share their progress.
  book.path = AudiobookIndex::canonicalPath(book.path);
  progressKey = isAbsBook() ? ABS_KEY_PREFIX + book.absItemId : book.path;
  const bool started = startBook();  // opens the first track, which may have embedded art
  // Last resort for an Audiobookshelf book: the server's cover, shown once it has been fetched.
  if (coverPath.empty() && isAbsBook()) coverPath = AbsCovers::path(book.absItemId);
  if (started) noteRecent(currentRecent());
  return started;
}

bool openRemote(const Abs::ItemDetail& item) {
  stop();
  wifiParked = false;
  message.clear();
  book = Book{};
  book.title = item.title;
  book.absItemId = item.id;
  remote = true;
  readAloud = false;
  music = false;
  tracks.clear();
  std::transform(item.tracks.begin(), item.tracks.end(), std::back_inserter(tracks), [](const Abs::Track& t) {
    return TrackInfo{"", t.contentUrl, t.filename, t.startOffsetMs, t.durationMs};
  });
  bookChapters = item.chapters;
  bookAuthor = item.author;
  // The server's cover: cached, or fetched now (the screen shows it once it is on the card).
  coverPath = AbsCovers::path(item.id);
  if (!AbsCovers::cached(item.id)) AbsCovers::request({item.id});
  if (tracks.empty()) {
    message = "No audio tracks";
    return false;
  }
  progressKey = ABS_KEY_PREFIX + item.id;
  const bool started = startBook();
  if (started) noteRecent(currentRecent());
  return started;
}

bool openPlex(const std::string& key, const std::string& title, const std::string& artist,
              const std::vector<Plex::Track>& list, const int first, const std::string& cover) {
  stop();
  wifiParked = false;
  message.clear();
  book = Book{};
  book.title = title;
  remote = true;
  readAloud = false;
  tracks.clear();
  bookChapters.clear();
  // The playable tracks, one after another; each is a chapter (the track list on Now Playing).
  int start = 0;
  uint32_t offset = 0;
  for (int i = 0; i < static_cast<int>(list.size()); ++i) {
    const Plex::Track& t = list[i];
    if (!t.playable()) continue;
    if (i == first) start = static_cast<int>(tracks.size());
    tracks.push_back(TrackInfo{"", Plex::streamUrl(t), t.fileName(), offset, t.durationMs});
    bookChapters.push_back(AudioChapter{offset, t.title});
    offset += t.durationMs;
  }
  bookAuthor = artist;
  coverPath = cover;
  if (tracks.empty()) {
    message = "No playable tracks";
    return false;
  }
  music = true;
  progressKey = "plex:" + key;
  if (first < 0) return startBook();  // where it was left
  Progress from;
  from.track = start;
  return startBook(&from);
}

bool openMusicFolder(const std::string& folder, const std::string& title, const std::string& artist, const int first) {
  stop();
  wifiParked = false;
  message.clear();
  book = Book{};
  book.path = folder;
  book.folder = true;
  book.title = title;
  remote = false;
  readAloud = false;
  tracks.clear();
  bookChapters.clear();
  // A Plex download lists its tracks with their lengths: a track list from the start. Files
  // copied in play in name order; their lengths are known as each opens.
  std::vector<MusicLibrary::Track> listed;
  if (MusicLibrary::downloaded(folder, listed)) {
    uint32_t offset = 0;
    for (const MusicLibrary::Track& t : listed) {
      const std::string path = folder + "/" + t.file;
      tracks.push_back(TrackInfo{path, "", path, offset, t.durationMs});
      bookChapters.push_back(AudioChapter{offset, t.title});
      offset += t.durationMs;
    }
  } else {
    std::vector<std::string> files;
    {
      SdIoMutex::Lock lock;
      files = listAudioFiles(folder);
    }
    for (const std::string& file : files) tracks.push_back(TrackInfo{file, "", file, 0, 0});
  }
  bookAuthor = artist;
  coverPath = folderCover(folder);
  if (tracks.empty()) {
    message = "No audio files";
    return false;
  }
  music = true;
  progressKey = "music:" + folder;
  if (first < 0) return startBook();
  Progress from;
  from.track = std::min(first, static_cast<int>(tracks.size()) - 1);
  return startBook(&from);
}

bool openReadAloud(const std::string& epubPath, const std::string& title, const std::vector<ReadAloudTrack>& files,
                   const int startTrack, const uint32_t startMs) {
  stop();
  wifiParked = false;
  message.clear();
  book = Book{};
  book.path = epubPath;
  book.title = title;
  remote = false;
  readAloud = true;
  tracks.clear();
  bookChapters.clear();
  coverPath.clear();
  bookAuthor.clear();
  for (const ReadAloudTrack& file : files) {
    TrackInfo info{"", "", file.name, 0, 0};  // the EPUB is book.path; short names need no heap
    info.offset = file.offset;
    info.length = file.size;
    tracks.push_back(std::move(info));
  }
  if (tracks.empty()) {
    message = "No narration";
    readAloud = false;
    music = false;
    return false;
  }
  progressKey = std::string(READ_ALOUD_KEY_PREFIX) + epubPath;
  Progress start;
  start.track = startTrack;
  start.ms = startMs;
  const bool started = startBook(&start);
  if (!started) readAloud = false;
  return started;
}

bool isReadAloud(const std::string& epubPath) { return isOpen && readAloud && book.path == epubPath; }

void seekTrack(const int index, const uint32_t ms) {
  if (!isOpen || remote || index < 0 || index >= static_cast<int>(tracks.size())) return;
  if (index != track && !openTrack(index)) return;
  startStream(ms);
  saveProgress();
}

void stop() {
  if (!isOpen) return;
  saveProgress();
  ListeningLog::endSession();  // the next book (or this one again) starts a new session
  requestPush();
  stopStream();
  source.reset();
  isOpen = false;
  remote = false;
  readAloud = false;
  music = false;
}

void togglePause() {
  if (!isOpen) return;
  if (finished) {
    // Play again from the start of the book.
    if (openTrack(0)) startStream(0);
    paused = false;
    sendControl(Type::Resume);
    return;
  }
  paused = !paused;
  // Back after a while: the book may have been listened to on another device meanwhile.
  if (!paused && millis() - pausedAtMs >= RESUME_FETCH_AFTER_MS) requestFetch();
  if (!paused && (wifiParked || speedPending)) {
    // The stream was stopped to let Wi-Fi go, or the speed changed while paused (what is buffered
    // was made at the old one): start it again where it was.
    speedPending = false;
    startStream(positionMs);
    return;
  }
  if (paused || !prebuffering) sendControl(paused ? Type::Pause : Type::Resume);  // else it plays once ready
  if (paused) {
    pausedAtMs = millis();
    saveProgress();
    requestPush();
  }
}

bool suspendForScreen() {
  if (!isOpen || finished) return false;
  const bool wasPlaying = !paused;
  if (wasPlaying) togglePause();
  // Also a stream that is retrying (not active): no retries, and no Wi-Fi use, under the screen.
  if (remote && !wifiParked) {
    stopStream();
    wifiParked = true;
    message = WIFI_PARKED_MESSAGE;
  }
  AudioModule::logf("Player: suspended for a screen%s", wasPlaying ? " (was playing)" : "");
  return wasPlaying;
}

void resumeAfterScreen(const bool wasPlaying, const bool wifiHeld) {
  const bool resume = wasPlaying && isOpen && paused && !finished;
  if (resume) togglePause();
  if (wifiHeld) {
    if (resume && remote) {
      if (handedWifi) AbsWifi::release();  // one hand-over at a time
      handedWifi = true;
      handedWifiAtMs = millis();
    } else {
      AbsWifi::release();
    }
  }
}

void skip(const int32_t deltaMs) {
  if (!isOpen || (!source && !remote)) return;
  const int64_t target = static_cast<int64_t>(positionMs) + deltaMs;
  if (target < 0 && deltaMs < 0 && track > 0 && positionMs < PREVIOUS_RESTARTS_TRACK_MS) {
    previousTrack();
    return;
  }
  if (trackDurationMs && target >= trackDurationMs && track + 1 < static_cast<int>(tracks.size())) {
    nextTrack();
    return;
  }
  startStream(static_cast<uint32_t>(std::max<int64_t>(0, target)));
}

void cycleRepeat() { repeatMode = static_cast<uint8_t>((repeatMode + 1) % 3); }

void nextTrack() {
  if (!isOpen || track + 1 >= static_cast<int>(tracks.size())) return;
  if (openTrack(track + 1)) startStream(0);
  saveProgress();
  requestPush();
}

void previousTrack() {
  if (!isOpen) return;
  if (positionMs > PREVIOUS_RESTARTS_TRACK_MS || track == 0) {
    startStream(0);
    return;
  }
  if (openTrack(track - 1)) startStream(0);
  saveProgress();
  requestPush();
}

void seekChapter(const int index) {
  if (!isOpen || index < 0 || index >= static_cast<int>(bookChapters.size())) return;
  if (finished) {
    finished = false;
    paused = false;
    sendControl(Type::Resume);
  }
  seekBook(bookChapters[index].startMs);
  saveProgress();
  requestPush();
}

void nextChapter() {
  if (!isOpen || bookChapters.empty()) return;
  seekChapter(chapterAt(bookMs()) + 1);
}

void previousChapter() {
  if (!isOpen || bookChapters.empty()) return;
  const uint32_t now = bookMs();
  const int c = chapterAt(now);
  if (c < 0) {
    seekBook(0);
  } else if (now - bookChapters[c].startMs > PREVIOUS_RESTARTS_TRACK_MS || c == 0) {
    seekChapter(c);  // into the chapter: back to its start
  } else {
    seekChapter(c - 1);
  }
}

std::vector<AudioChapter> chapters() { return bookChapters; }

void setVolume(const uint8_t percent) {
  const uint8_t value = std::min<uint8_t>(percent, 100);
  sendControl(Type::SetVolume, &value, 1);
}

std::vector<AudioBookmarks::Mark> bookmarks() {
  if (!isOpen || readAloud) return {};
  return AudioBookmarks::list(progressKey);
}

double addBookmark() {
  if (!isOpen || readAloud) return 0.0;
  const uint32_t at = bookMs();
  const int c = chapterAt(at);
  std::string title = c >= 0 ? bookChapters[c].title : "";
  if (title.empty()) title = c >= 0 ? "Chapter " + std::to_string(c + 1) : "Bookmark";
  const double t = AudioBookmarks::add(progressKey, at, title, marksOnServer());
  ++marksVersion;
  requestMarksSync();
  AudioModule::logf("Bookmarks: added at %lu s", static_cast<unsigned long>(at / 1000));
  return t;
}

void renameBookmark(const double timeSeconds, const std::string& title) {
  if (!isOpen || readAloud || title.empty()) return;
  AudioBookmarks::rename(progressKey, timeSeconds, title, marksOnServer());
  ++marksVersion;
  requestMarksSync();
}

void removeBookmark(const double timeSeconds) {
  if (!isOpen || readAloud) return;
  AudioBookmarks::remove(progressKey, timeSeconds, marksOnServer());
  ++marksVersion;
  requestMarksSync();
}

void seekBookmark(const double timeSeconds) {
  if (!isOpen || readAloud) return;
  if (finished) {
    finished = false;
    paused = false;
    sendControl(Type::Resume);
  }
  const uint32_t duration = bookDurationMs();
  uint32_t ms = static_cast<uint32_t>(timeSeconds * 1000.0 + 0.5);
  if (duration > 1000 && ms >= duration) ms = duration - 1000;
  seekBook(ms);
  saveProgress();
  requestPush();
}

void setSpeed(const float speed) {
  if (!isOpen || readAloud) return;
  const float clamped = std::max(TimeStretch::MIN_SPEED, std::min(TimeStretch::MAX_SPEED, speed));
  if (clamped == bookSpeed) return;
  bookSpeed = clamped;
  UsbAudioSink::setSpeed(clamped);
  saveSpeed(progressKey, clamped);
  AudioModule::logf("Player: speed %.2fx", static_cast<double>(clamped));
  // The output holds seconds made at the old speed: start again from what has been heard.
  if (streamActive && !paused && !finished) {
    startStream(positionMs);
  } else {
    speedPending = streamActive;
  }
}

void setSleepTimer(const uint32_t minutes) {
  sleepChapterEnd = false;
  sleepTimed = minutes > 0 && isOpen;
  sleepLeftMs = minutes * 60000u;
  sleepTickMs = 0;
  if (sleepTimed) AudioModule::logf("Player: sleep timer, %lu min", static_cast<unsigned long>(minutes));
}

void sleepAtChapterEnd() {
  if (!isOpen) return;
  sleepTimed = false;
  sleepChapterEnd = true;
  sleepChapter = bookChapters.empty() ? -1 : chapterAt(bookMs());
  sleepTrack = track;
  AudioModule::logf("Player: sleep timer, end of the chapter");
}

void adjustSleepTimer(const int32_t minutes) {
  if (!sleepTimed) return;
  const int64_t left = static_cast<int64_t>(sleepLeftMs) + static_cast<int64_t>(minutes) * 60000;
  if (left <= 0) {
    sleepTimed = false;
    return;
  }
  sleepLeftMs = static_cast<uint32_t>(std::min<int64_t>(left, 24ll * 3600 * 1000));
}

void selectOutput(const audiolink::Output output) {
  const uint8_t value = static_cast<uint8_t>(output);
  sendControl(Type::SetOutput, &value, 1);
}

void btScan(const bool start) {
  if (start) AudioLink::clearBtDevices();
  const uint8_t value = start ? 1 : 0;
  sendControl(Type::BtScan, &value, 1);
}

void btConnect(const uint8_t address[6]) { sendControl(Type::BtConnect, address, 6); }

void btForget() { sendControl(Type::BtForget); }

View view() {
  View v;
  v.open = isOpen;
  v.paused = paused;
  v.finished = finished;
  v.remote = remote;
  v.music = isOpen && music;
  v.repeat = repeatMode;
  v.waitingForModule = isOpen && !AudioOutput::ready();
  v.title = book.title;
  v.trackName = isOpen && track < static_cast<int>(tracks.size()) ? baseName(tracks[track].name) : "";
  v.track = track;
  v.trackCount = static_cast<int>(tracks.size());
  v.positionMs = positionMs;
  v.durationMs = trackDurationMs;
  v.bookPositionMs = isOpen ? bookMs() : 0;
  v.bookDurationMs = isOpen ? bookDurationMs() : 0;
  if (isOpen && !bookChapters.empty()) {
    const uint32_t now = bookMs();
    const int c = std::max(0, chapterAt(now));
    v.chapter = c;
    v.chapterCount = static_cast<int>(bookChapters.size());
    v.chapterTitle = bookChapters[c].title;
    v.chapterPositionMs = now > bookChapters[c].startMs ? now - bookChapters[c].startMs : 0;
    const uint32_t end = chapterEndMs(c);
    v.chapterDurationMs = end > bookChapters[c].startMs ? end - bookChapters[c].startMs : 0;
  }
  v.queuedBytes = static_cast<uint32_t>(queue.usedBytes());
  v.message = message;
  v.coverPath = isOpen ? coverPath : "";
  v.speed = bookSpeed;
  v.sleepActive = sleepTimed || sleepChapterEnd;
  v.sleepAtChapterEnd = sleepChapterEnd;
  v.sleepRemainingMs = sleepTimed ? sleepLeftMs : 0;
  v.speedAvailable = isOpen && !readAloud && AudioOutput::headphones();
  v.bookmarksAvailable = isOpen && !readAloud && !music;
  v.bookmarksVersion = marksVersion;
  const AudioLink::ModuleStatus module = AudioOutput::status();
  if (module.valid) {
    v.moduleState = static_cast<PlayState>(module.status.playState);
    v.btState = static_cast<audiolink::BtState>(module.status.btState);
    v.output = static_cast<audiolink::Output>(module.status.output);
    v.volume = module.status.volume;
  }
  return v;
}

bool keepAwake() { return isOpen && !paused && !finished; }

namespace {

/**
 * One log line on a playing stream every STREAM_HEALTH_LOG_MS: how fast it arrives, what is
 * buffered on each side, the module's underruns (what stutters), and how many connections and
 * single-block fetches it took (each a TLS handshake). Tells a slow network from a slow link.
 */
void logStreamHealth() {
  static uint32_t lastMs = 0;
  static uint32_t lastBytes = 0;
  static HttpAudioFile::Stats last{};
  static AudioLink::Counters lastLink{};
  const uint32_t now = millis();
  if (!remote || paused || !streamActive) {
    lastMs = 0;
    return;
  }
  const HttpAudioFile::Stats stats = HttpAudioFile::stats();
  const uint32_t bytes = feedBytes.load();
  const AudioLink::Counters link = AudioLink::counters();
  if (lastMs != 0 && now - lastMs >= STREAM_HEALTH_LOG_MS) {
    const AudioLink::ModuleStatus module = AudioOutput::status();
    AudioModule::logf(
        "Stream: %lu KB/s in, queue %u KB; module %lu KB + %u ms, %u underruns, %u decode errors, %lu KB heap; "
        "%lu opens, %lu drops, %lu block fetches; internal %u KB block, %u KB free (min %u); "
        "link %lu resends, %lu write errors, %lu bad frames",
        static_cast<unsigned long>((bytes - lastBytes) / (now - lastMs)),
        static_cast<unsigned>(queue.usedBytes() / 1024),
        static_cast<unsigned long>(module.valid ? module.status.rxBuffered / 1024 : 0),
        module.valid ? module.status.pcmBufferedMs : 0, module.valid ? module.status.underruns : 0,
        module.valid ? module.status.decodeErrors : 0,
        static_cast<unsigned long>(module.valid ? module.status.freeHeap / 1024 : 0),
        static_cast<unsigned long>(stats.streamOpens - last.streamOpens),
        static_cast<unsigned long>(stats.streamDrops - last.streamDrops),
        static_cast<unsigned long>(stats.rangeFetches - last.rangeFetches),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
        static_cast<unsigned long>(link.resends - lastLink.resends),
        static_cast<unsigned long>(link.writeErrors - lastLink.writeErrors),
        static_cast<unsigned long>(link.badFrames - lastLink.badFrames));
  } else if (lastMs != 0) {
    return;
  }
  lastMs = now;
  lastBytes = bytes;
  last = stats;
  lastLink = link;
}

}  // namespace

/** The sleep timer's countdown and end-of-chapter check (main loop). */
void serviceSleepTimer() {
  if (!sleepTimed && !sleepChapterEnd) return;
  if (!isOpen || finished) {
    sleepTimed = sleepChapterEnd = false;
    return;
  }
  bool due = false;
  if (sleepTimed) {
    const uint32_t now = millis();
    if (paused || !streamActive) {
      sleepTickMs = 0;
    } else {
      if (sleepTickMs != 0) sleepLeftMs -= std::min(sleepLeftMs, now - sleepTickMs);
      sleepTickMs = now;
      due = sleepLeftMs == 0;
    }
  }
  if (sleepChapterEnd && !paused) {
    due = due || (bookChapters.empty() ? track != sleepTrack : chapterAt(bookMs()) != sleepChapter);
  }
  if (!due) return;
  sleepTimed = sleepChapterEnd = false;
  if (!paused) togglePause();
  message = "Paused by the sleep timer";
  AudioModule::logf("Player: sleep timer, paused");
}

void service() {
  UsbAudioSink::service();
  serviceSleepTimer();
#if INX_AUDIO_OUTPUT_BH1098
  if (MetalioHeadphones::takeLost() && isOpen && !paused && !finished) {
    AudioModule::logf("Player: headphones disconnected, paused");
    togglePause();
  }
  // A chip that does not answer even after a reset: say so rather than play nothing.
  if (MetalioHeadphones::chipFailed() && message.empty()) {
    message = "Audio chip not responding: turn the device off and on";
  }
  // The headphones' play and pause buttons.
  const MetalioHeadphones::MediaKey key = MetalioHeadphones::takeMediaKey();
  if (key != MetalioHeadphones::MediaKey::None && isOpen && !finished) {
    const bool wantPaused = key == MetalioHeadphones::MediaKey::Pause;
    AudioModule::logf("Player: headphones asked to %s", wantPaused ? "pause" : "play");
    if (paused != wantPaused) togglePause();
  }
#endif
  if (!isOpen) return;
  if (!paused && !finished) wakeModule();

  const uint32_t now = AudioOutput::sessionCounter();
  if (now != session && AudioOutput::ready()) {
    // New session: the module (re)connected or rebooted and knows nothing of our stream.
    session = now;
    if (!finished && !wifiParked) startStream(positionMs);
  }
  if (remote && paused && streamActive && !wifiParked && millis() - pausedAtMs >= PAUSED_WIFI_OFF_MS) {
    // Paused a while: stop the stream, which ends the feeder's hold on Wi-Fi once its linger passes (off unless another
    // user has it). The position stays; togglePause() restarts from it.
    saveProgress();
    stopStream();
    wifiParked = true;
    message = WIFI_PARKED_MESSAGE;
    AudioModule::logf("Player: paused %lu min, Wi-Fi released", static_cast<unsigned long>(PAUSED_WIFI_OFF_MS / 60000));
  }
  if (retryStreamAtMs != 0 && static_cast<int32_t>(millis() - retryStreamAtMs) >= 0) startStream(positionMs);
  // The Wi-Fi hold resumeAfterScreen() took over: the resumed stream holds its own by now.
  logStreamHealth();
  if (handedWifi && millis() - handedWifiAtMs >= HANDED_WIFI_HOLD_MS) {
    handedWifi = false;
    AbsWifi::release();
  }

  updateFromFeeder();
  updateFromModule();
  countListening();
  refill();
  servicePrebuffer();
  applySyncResult();
  applyMarksResult();
  if (!paused && streamActive && millis() - lastSaveMs >= SAVE_INTERVAL_MS) saveProgress();
  if (isAbsBook() && !paused && streamActive &&
      millis() - lastPushMs >= (remote ? REMOTE_PUSH_INTERVAL_MS : LOCAL_PUSH_INTERVAL_MS)) {
    if (remote) {
      requestPush();
    } else if (AbsWifi::connected()) {
      requestPush(true);
    }
  }
}

void shutdown() {
  if (!isOpen) return;
  saveProgress();
  stopStream();
}

namespace {
constexpr uint32_t RESUME_MAGIC = 0x5E5A0B00;
RTC_NOINIT_ATTR uint32_t resumeMagic;  // survives esp_restart(), not a power cut
RTC_NOINIT_ATTR uint8_t resumeFolder;
RTC_NOINIT_ATTR uint8_t resumePaused;
RTC_NOINIT_ATTR char resumePath[256];
RTC_NOINIT_ATTR char resumeTitle[128];
}  // namespace

void prepareRestart() {
  resumeMagic = 0;
  if (!isOpen) return;
  const bool onCard = !remote && !readAloud && !music && !book.path.empty() && book.path.size() < sizeof(resumePath);
  const bool wasPaused = paused || finished;
  AudioModule::logf("Player: restarting, %s", onCard ? (wasPaused ? "reopens paused" : "plays on after") : "stopped");
  if (onCard) {
    snprintf(resumePath, sizeof(resumePath), "%s", book.path.c_str());
    snprintf(resumeTitle, sizeof(resumeTitle), "%s", book.title.c_str());
    resumeFolder = book.folder ? 1 : 0;
    resumePaused = wasPaused ? 1 : 0;
  }
  stop();
  AudioModule::shutdown();  // the output stops now, not when the sender gets to it (or never)
  if (onCard) resumeMagic = RESUME_MAGIC;
}

void resumeAfterRestart() {
  if (resumeMagic != RESUME_MAGIC) return;
  resumeMagic = 0;
  resumePath[sizeof(resumePath) - 1] = '\0';
  resumeTitle[sizeof(resumeTitle) - 1] = '\0';
  RecentAudiobook recent;
  recent.path = resumePath;
  recent.title = resumeTitle;
  recent.folder = resumeFolder != 0;
  const bool ok = openRecent(recent, resumePaused != 0);
  AudioModule::logf("Player: after the restart, %s %s", ok ? "reopened" : "could not reopen", resumeTitle);
}

}  // namespace AudioPlayer

#endif  // INX_HAS_AUDIO_MODULE
