/**
 * @file IfEngine.cpp
 * @brief A Z-machine story running on its own task: Bocfel on RemGlk, exchanging JSON with the reader.
 */
#include "IfEngine.h"

#if INX_HAS_IF

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "util/SdVfs.h"

extern "C" int remglk_main(int argc, char* argv[]);  // RemGlk's main.c, renamed (RemglkMain.c)

// Bocfel's global constructors, taken out of boot by scripts/if_bocfel_objects.py (they ran before
// PSRAM existed, and its patch table ran internal RAM out); run when the first story starts.
#define BOCFEL_INITIALISERS(X) \
  X(memory) X(meta) X(options) X(patches) X(random) X(screen) X(sound) X(stack) X(stash) X(unicode) X(zterp)
#define DECLARE_INITIALISER(file) extern "C" void inx_bocfel_init_##file();
BOCFEL_INITIALISERS(DECLARE_INITIALISER)

namespace IfEngine {
namespace {

// Bocfel recurses through the Z-machine's routines, and its patch table is built on this stack.
constexpr uint32_t STACK_BYTES = 128 * 1024;
constexpr const char* SAVE_DIR = "/sd/games/if/saves";

TaskHandle_t task = nullptr;
std::atomic<bool> finished{false};
SemaphoreHandle_t lock = nullptr;  // the queues below
std::deque<std::string> updates;   // complete JSON objects from the engine
std::string pending;               // the one being written
int depth = 0;                     // of { }, outside strings
bool inString = false;
bool escaped = false;
std::string input;                       // events for the engine, read a character at a time
SemaphoreHandle_t inputReady = nullptr;  // given when `input` gains text

std::vector<std::string> args;  // the engine's argv (kept for its lifetime)
std::string runningStory;       // the story start() began
std::string runningTitle;
IfScreen model;  // what the story shows, kept across the story screen being left and opened again

}  // namespace

void park();

namespace {

/** stdout of the engine task: splits what RemGlk prints into whole JSON objects. */
int writeOut(void*, const char* data, int size) {
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < size; ++i) {
    const char c = data[i];
    if (depth == 0 && c != '{') continue;  // blank lines between updates
    pending.push_back(c);
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }
    if (c == '"') {
      inString = true;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}' && --depth == 0) {
      updates.push_back(std::move(pending));
      pending.clear();
    }
  }
  xSemaphoreGive(lock);
  return size;
}

/** stdin of the engine task: blocks until the reader sends something. */
int readIn(void*, char* buffer, int size) {
  for (;;) {
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!input.empty()) {
      const int n = std::min<int>(size, static_cast<int>(input.size()));
      std::memcpy(buffer, input.data(), n);
      input.erase(0, n);
      xSemaphoreGive(lock);
      return n;
    }
    xSemaphoreGive(lock);
    xSemaphoreTake(inputReady, portMAX_DELAY);
  }
}

void taskMain(void*) {
  // Bocfel's global constructors, here on the engine's own (PSRAM) stack: the patch table's builds
  // large lists on the stack, which overflowed the main loop's 8 KB.
#define CALL_INITIALISER(file) inx_bocfel_init_##file();
  BOCFEL_INITIALISERS(CALL_INITIALISER)
  // This task's own standard streams (newlib keeps them per task): the engine's channel to us.
  stdout = funopen(nullptr, nullptr, writeOut, nullptr, nullptr);
  stdin = funopen(nullptr, readIn, nullptr, nullptr, nullptr);
  setvbuf(stdout, nullptr, _IOFBF, 4096);
  std::vector<char*> argv;
  for (std::string& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  remglk_main(static_cast<int>(argv.size()) - 1, argv.data());
  park();  // remglk_main() normally ends in exit(), which parks the task already (__wrap_exit)
}

}  // namespace

bool start(const std::string& storyPath, const std::string& title, const int columns, const int rows) {
  if (task) return false;  // one story per boot
  if (!SdVfs::mount()) return false;
  lock = xSemaphoreCreateMutex();
  inputReady = xSemaphoreCreateBinary();
  if (!lock || !inputReady) return false;
  mkdir(SAVE_DIR, 0777);  // through SdVfs; fails harmlessly when it exists
  runningStory = storyPath;
  runningTitle = title;
  args = {"bocfel",
          "-fixmetrics",
          "yes",
          "-width",
          std::to_string(columns),
          "-height",
          std::to_string(rows),
          "-filedir",
          SAVE_DIR,
          "-onlyfiledir",
          "yes",
          std::string(SdVfs::MOUNT) + storyPath};
  finished.store(false);
  return xTaskCreatePinnedToCoreWithCaps(taskMain, "if_engine", STACK_BYTES, nullptr, 1, &task, 1,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

namespace {
constexpr uint32_t RETURN_MAGIC = 0x1F5707E5;
constexpr uint32_t OPEN_MAGIC = 0x0BE57047;
RTC_NOINIT_ATTR uint32_t returnToStories;  // survives esp_restart(), not a power cut
RTC_NOINIT_ATTR uint32_t openMagic;
RTC_NOINIT_ATTR char openPath[160];
RTC_NOINIT_ATTR char openTitle[96];
}  // namespace

const std::string& story() { return runningStory; }

const std::string& storyTitle() { return runningTitle; }

IfScreen& screen() { return model; }

void restartIntoStory(const std::string& storyPath, const std::string& title) {
  snprintf(openPath, sizeof(openPath), "%s", storyPath.c_str());
  snprintf(openTitle, sizeof(openTitle), "%s", title.c_str());
  openMagic = OPEN_MAGIC;
  esp_restart();
}

bool takeStoryToOpen(std::string& storyPath, std::string& title) {
  const bool set = openMagic == OPEN_MAGIC;
  openMagic = 0;
  if (!set) return false;
  openPath[sizeof(openPath) - 1] = '\0';
  openTitle[sizeof(openTitle) - 1] = '\0';
  storyPath = openPath;
  title = openTitle;
  return !storyPath.empty();
}

void restartIntoStories() {
  returnToStories = RETURN_MAGIC;
  esp_restart();
}

bool takeReturnToStories() {
  const bool set = returnToStories == RETURN_MAGIC;
  returnToStories = 0;
  return set;
}

bool running() { return task != nullptr && !finished.load(); }

bool isEngineTask() { return task != nullptr && xTaskGetCurrentTaskHandle() == task; }

void park() {
  finished.store(true);
  for (;;) vTaskSuspend(nullptr);  // a task with its stack in PSRAM must not return or be deleted
}

bool ended() { return finished.load(); }

bool takeUpdate(std::string& json) {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  const bool any = !updates.empty();
  if (any) {
    json = std::move(updates.front());
    updates.pop_front();
  }
  xSemaphoreGive(lock);
  return any;
}

void send(const std::string& json) {
  if (!lock) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  input += json;
  input += '\n';
  xSemaphoreGive(lock);
  xSemaphoreGive(inputReady);
}

}  // namespace IfEngine

/**
 * RemGlk ends a game (and reports a fatal error) with exit(). On the engine task that only ends the
 * engine: it is parked, and ended() turns true. Anywhere else it is the C library's (the link wraps
 * exit: -Wl,--wrap=exit).
 */
extern "C" void __real_exit(int code);
extern "C" void __wrap_exit(int code) {
  if (IfEngine::isEngineTask()) {
    fflush(stdout);  // the last update (a fatal error's message among them)
    IfEngine::park();
  }
  __real_exit(code);
}

#endif  // INX_HAS_IF
