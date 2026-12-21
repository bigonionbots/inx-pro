/**
 * @file MusicDownload.cpp
 * @brief Downloads a Plex album into /music.
 */
#include "MusicDownload.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "abs/AbsWifi.h"
#include "util/SdIoMutex.h"

namespace MusicDownload {
namespace {

constexpr int SLOTS = 4;
constexpr size_t SLOT_BYTES = 64 * 1024;
constexpr int RETRIES = 5;

struct Slot {
  uint8_t* data = nullptr;
  size_t length = 0;
  int file = 0;
  bool last = false;  ///< the file's final piece: close it after
};

Slot slots[SLOTS];
QueueHandle_t freeSlots = nullptr;
QueueHandle_t filledSlots = nullptr;
SemaphoreHandle_t lock = nullptr;
TaskHandle_t task = nullptr;

// The job (set on the main loop before the task is woken; read-only to the task while it runs).
std::string jobFolder;
std::string jobArtist;
std::vector<File> jobFiles;
std::vector<bool> jobSkip;  // already on the card
std::vector<MusicLibrary::Track> jobTracks;
bool jobFull = false;
std::string jobPlexKey;    // the album or playlist, recorded in .album.json
uint32_t speedFromMs = 0;  // main loop: bytesPerSecond over a few seconds
uint64_t speedFromBytes = 0;
volatile bool stopRequested = false;
volatile bool taskBusy = false;
volatile bool taskFailed = false;
std::string taskError;  // under lock

Status current;  // under lock

// Main loop: the file being written.
FsFile out;
int outFile = -1;
uint64_t outWritten = 0;  // bytes of it on the card

void setError(const std::string& e) {
  xSemaphoreTake(lock, portMAX_DELAY);
  taskError = e;
  xSemaphoreGive(lock);
}

/** Tells the writer to drop what it has of file `index` (it starts over): an empty, non-last piece. */
void restartFile(const int index) {
  int slotIndex;
  if (xQueueReceive(freeSlots, &slotIndex, portMAX_DELAY) != pdTRUE) return;
  slots[slotIndex].length = 0;
  slots[slotIndex].file = -1 - index;
  slots[slotIndex].last = false;
  xQueueSend(filledSlots, &slotIndex, portMAX_DELAY);
}

/**
 * One file into slots, start to end; false on failure (after retries) or stop. A dropped
 * connection carries on from where it stopped (Range), as AbsDownloader does. The length is the
 * server's (Content-Length / Content-Range), not the library's size: they can differ.
 */
bool fetch(const int index) {
  const File& f = jobFiles[index];
  uint64_t got = 0;       // bytes of this file handed to the writer
  uint64_t expected = 0;  // its full length, once a reply has said
  for (int attempt = 0; attempt < RETRIES && !stopRequested; ++attempt) {
    if (attempt) vTaskDelay(pdMS_TO_TICKS(2000 * attempt));
    esp_http_client_config_t config = {};
    config.url = f.url.c_str();
    config.timeout_ms = 20000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 8192;
    config.buffer_size_tx = 2048;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
      setError("HTTP client init failed");
      return false;
    }
    esp_http_client_set_header(client, "User-Agent", "inx-pro/" INX_VERSION);
    char range[40];
    if (got > 0) {
      snprintf(range, sizeof(range), "bytes=%llu-", static_cast<unsigned long long>(got));
      esp_http_client_set_header(client, "Range", range);
    }
    bool ok = false;
    const char* why = "could not connect";
    int status = 0;
    int64_t length = -1;
    const uint64_t from = got;
    if (esp_http_client_open(client, 0) == ESP_OK) {
      length = esp_http_client_fetch_headers(client);
      status = esp_http_client_get_status_code(client);
    }
    if (status == 200 && got > 0) {
      // The server ignored the range: the whole file again, so the writer starts it over.
      restartFile(index);
      got = 0;
    }
    if (status == 200 || status == 206) {
      if (length > 0) expected = got + static_cast<uint64_t>(length);
      why = "connection dropped";
      for (;;) {
        if (stopRequested) break;
        int slotIndex;
        if (xQueueReceive(freeSlots, &slotIndex, pdMS_TO_TICKS(200)) != pdTRUE) continue;
        Slot& s = slots[slotIndex];
        size_t n = 0;
        while (n < SLOT_BYTES) {
          const int r = esp_http_client_read(client, reinterpret_cast<char*>(s.data) + n, SLOT_BYTES - n);
          if (r <= 0) break;
          n += static_cast<size_t>(r);
        }
        got += n;
        const bool complete =
            expected ? got >= expected : n < SLOT_BYTES && esp_http_client_is_complete_data_received(client);
        if (n == 0 && !complete) {
          xQueueSend(freeSlots, &slotIndex, 0);
          break;
        }
        s.length = n;
        s.file = index;
        s.last = complete;
        xQueueSend(filledSlots, &slotIndex, portMAX_DELAY);
        if (complete) {
          ok = true;
          break;
        }
        if (n < SLOT_BYTES) break;  // ended early: carry on from here
      }
    } else {
      why = "refused";
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    INX_SERIAL.printf("[MUSICDL] %s: try %d from %llu: HTTP %d, length %lld, now %llu of %llu%s%s\n", f.name.c_str(),
                      attempt + 1, static_cast<unsigned long long>(from), status, static_cast<long long>(length),
                      static_cast<unsigned long long>(got), static_cast<unsigned long long>(expected), ok ? "" : ": ",
                      ok ? "" : why);
    if (ok) return true;
    if (status != 0 && status != 200 && status != 206 && status != 416) {
      setError("Plex answered " + std::to_string(status) + " for " + f.name);
      return false;  // refused (404, 401): retrying will not help
    }
  }
  if (!stopRequested) setError("Download failed: " + f.name);
  return false;
}

void taskMain(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    taskFailed = false;
    std::string error;
    {
      AbsWifi::Use wifi(error);
      if (!wifi.ok()) {
        setError(error.empty() ? "No Wi-Fi" : error);
        taskFailed = true;
      } else {
        for (int i = 0; i < static_cast<int>(jobFiles.size()) && !stopRequested; ++i) {
          if (jobSkip[i]) continue;
          xSemaphoreTake(lock, portMAX_DELAY);
          current.file = i;
          xSemaphoreGive(lock);
          if (!fetch(i)) {
            taskFailed = !stopRequested;
            break;
          }
        }
      }
    }
    taskBusy = false;
  }
}

bool ensureTask() {
  if (task) return true;
  lock = xSemaphoreCreateMutex();
  freeSlots = xQueueCreate(SLOTS, sizeof(int));
  filledSlots = xQueueCreate(SLOTS, sizeof(int));
  // The stack in PSRAM (internal RAM is for Wi-Fi and TLS); such a task must never exit.
  return lock && freeSlots && filledSlots &&
         xTaskCreatePinnedToCoreWithCaps(taskMain, "music_dl", 12288, nullptr, 2, &task, tskNO_AFFINITY,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void freeBuffers() {
  for (Slot& s : slots) {
    heap_caps_free(s.data);
    s.data = nullptr;
  }
}

void closeOut() {
  if (outFile >= 0) out.close();
  outFile = -1;
}

}  // namespace

bool start(const std::string& key, const std::string& title, const std::string& artist, const std::string& folder,
           const std::vector<File>& files, const std::vector<MusicLibrary::Track>& tracks, const bool full,
           const std::string& plexKey, std::string& error) {
  if (!ensureTask()) {
    error = "Cannot start the download";
    return false;
  }
  if (status().active) {
    error = "Another album is downloading";
    return false;
  }
  for (Slot& s : slots) {
    if (!s.data) s.data = static_cast<uint8_t*>(heap_caps_malloc(SLOT_BYTES, MALLOC_CAP_SPIRAM));
    if (!s.data) {
      freeBuffers();
      error = "Not enough memory to download";
      return false;
    }
  }
  xQueueReset(freeSlots);
  xQueueReset(filledSlots);
  for (int i = 0; i < SLOTS; ++i) xQueueSend(freeSlots, &i, 0);

  jobFolder = folder;
  jobArtist = artist;
  jobFiles = files;
  jobTracks = tracks;
  jobFull = full;
  jobPlexKey = plexKey;
  jobSkip.assign(files.size(), false);
  Status fresh;
  fresh.active = true;
  fresh.key = key;
  fresh.title = title;
  fresh.files = static_cast<int>(files.size());
  {
    SdIoMutex::Lock sd;
    // Make the folders, one level at a time.
    for (size_t at = 1; (at = folder.find('/', at)) != std::string::npos; ++at)
      SdMan.mkdir(folder.substr(0, at).c_str());
    SdMan.mkdir(folder.c_str());
    for (size_t i = 0; i < files.size(); ++i) {
      fresh.totalBytes += files[i].size;
      const std::string path = folder + "/" + files[i].name;
      FsFile have = SdMan.open(path.c_str(), O_RDONLY);
      if (have && files[i].size && have.fileSize() == files[i].size) {
        jobSkip[i] = true;
        fresh.doneBytes += files[i].size;
      }
      if (have) have.close();
    }
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  current = fresh;
  taskError.clear();
  xSemaphoreGive(lock);
  speedFromMs = millis();
  speedFromBytes = fresh.doneBytes;
  stopRequested = false;
  taskBusy = true;
  xTaskNotifyGive(task);
  INX_SERIAL.printf("[MUSICDL] %s: %u files into %s\n", title.c_str(), static_cast<unsigned>(files.size()),
                    folder.c_str());
  return true;
}

void cancel() { stopRequested = true; }

bool syncForUsb() { return outFile < 0 || out.sync(); }

void service() {
  if (!task) return;
  int slotIndex;
  while (xQueueReceive(filledSlots, &slotIndex, 0) == pdTRUE) {
    Slot& s = slots[slotIndex];
    {
      SdIoMutex::Lock sd;
      if (s.file < 0) {
        // Start that file over: the server sent it from the start again.
        const int index = -1 - s.file;
        if (outFile == index) closeOut();
        SdMan.remove((jobFolder + "/" + jobFiles[index].name + ".part").c_str());
      } else {
        const std::string path = jobFolder + "/" + jobFiles[s.file].name;
        if (outFile != s.file) {
          // Written as <name>.part, its whole size reserved in one run of clusters: a fragmented
          // file seeks slowly. FAT reports a reserved file at its full size, so only the finished
          // file gets the real name (start() skips files there at their full size).
          closeOut();
          const std::string part = path + ".part";
          SdMan.remove(part.c_str());
          out = SdMan.open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
          if (out) {
            outFile = s.file;
            outWritten = 0;
            if (jobFiles[s.file].size) out.preAllocate(jobFiles[s.file].size);
          }
        }
        if (outFile == s.file && s.length && out.write(s.data, s.length) == s.length) outWritten += s.length;
        if (s.last && outFile == s.file) {
          out.truncate(outWritten);  // what came, not what was reserved
          closeOut();
          SdMan.remove(path.c_str());
          SdMan.rename((path + ".part").c_str(), path.c_str());
        }
      }
    }
    if (s.file >= 0) {
      xSemaphoreTake(lock, portMAX_DELAY);
      current.doneBytes += s.length;
      const uint32_t elapsed = millis() - speedFromMs;
      if (elapsed >= 5000) {
        current.bytesPerSecond = static_cast<uint32_t>((current.doneBytes - speedFromBytes) * 1000 / elapsed);
        speedFromMs = millis();
        speedFromBytes = current.doneBytes;
      }
      xSemaphoreGive(lock);
    }
    xQueueSend(freeSlots, &slotIndex, 0);
  }
  // Finished (or stopped) once the task is idle and every piece is written.
  xSemaphoreTake(lock, portMAX_DELAY);
  const bool wasActive = current.active;
  xSemaphoreGive(lock);
  if (!wasActive || taskBusy || uxQueueMessagesWaiting(filledSlots) > 0) return;
  {
    SdIoMutex::Lock sd;
    closeOut();
  }
  const bool finished = !stopRequested && !taskFailed;
  if (finished) MusicLibrary::recordDownload(jobFolder, current.title, jobArtist, jobTracks, jobFull, jobPlexKey);
  freeBuffers();
  xSemaphoreTake(lock, portMAX_DELAY);
  current.active = false;
  current.done = finished;
  current.error = finished ? "" : (stopRequested ? "Cancelled" : taskError);
  INX_SERIAL.printf("[MUSICDL] %s: %s\n", current.title.c_str(), finished ? "done" : current.error.c_str());
  xSemaphoreGive(lock);
}

Status status() {
  if (!lock) return {};
  xSemaphoreTake(lock, portMAX_DELAY);
  Status copy = current;
  xSemaphoreGive(lock);
  return copy;
}

bool active() {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  const bool running = current.active;
  xSemaphoreGive(lock);
  return running;
}

}  // namespace MusicDownload

#endif  // INX_HAS_AUDIO_MODULE
