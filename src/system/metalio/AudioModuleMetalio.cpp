/**
 * @file AudioModuleMetalio.cpp
 * @brief AudioModule on the Metalio E-Ink4-Plus: no external module, only its log.
 *
 * The T5 S3's AudioModule powers an external module and runs a USB link to it. The Metalio plays
 * through its own audio chip (I2sAudioOutMetalio.cpp), so there is nothing to power or link:
 * those calls succeed and change nothing. The log is the same as on the T5 (the last lines for
 * the screen, a 64 KB history in PSRAM, saveLog() to /audio-log.txt), so AudioPlayer and the
 * Audiobookshelf code log as they do there.
 */

#include "system/AudioModule.h"

#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

#include "util/SdIoMutex.h"

namespace AudioModule {

namespace {

constexpr size_t LOG_LINES = 24;
constexpr size_t LOG_HISTORY_BYTES = 64 * 1024;

std::mutex logMutex;
std::deque<std::string> logLines;
char* logHistory = nullptr;
size_t logHistoryHead = 0;
bool logHistoryWrapped = false;
std::atomic<uint32_t> changes{0};

void appendHistory(const char* text, const size_t length) {
  if (!logHistory) {
    logHistory = static_cast<char*>(heap_caps_malloc(LOG_HISTORY_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!logHistory) return;
  }
  for (size_t i = 0; i < length; ++i) {
    logHistory[logHistoryHead++] = text[i];
    if (logHistoryHead == LOG_HISTORY_BYTES) {
      logHistoryHead = 0;
      logHistoryWrapped = true;
    }
  }
}

}  // namespace

void begin(bool) { UsbAudioOut::install(); }  // the chip comes up in the background
void service() {}
void shutdown() { UsbAudioOut::streamStop(); }

PowerResult setPower(bool) { return PowerResult::Ok; }
bool isPowerOn() { return true; }
bool setLinkEnabled(bool) { return true; }
bool isLinkEnabled() { return true; }
LinkTestResult runLinkTest() { return {}; }

Snapshot snapshot() {
  Snapshot out;
  out.powerOn = true;
  out.linkOn = true;
  return out;
}

const char* powerResultText(const PowerResult result) { return result == PowerResult::Ok ? "OK" : "Unavailable"; }

void logf(const char* format, ...) {
  char text[320];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);

  const uint32_t seconds = millis() / 1000;
  char line[336];
  snprintf(line, sizeof(line), "%02lu:%02lu %s", static_cast<unsigned long>(seconds / 60 % 100),
           static_cast<unsigned long>(seconds % 60), text);
  INX_SERIAL.printf("[AUDIO] %s\n", line);
  const uint32_t ms = millis();
  char stamped[352];
  const int stampedLength =
      snprintf(stamped, sizeof(stamped), "%lu:%02lu:%02lu.%03lu %s\n", static_cast<unsigned long>(ms / 3600000),
               static_cast<unsigned long>(ms / 60000 % 60), static_cast<unsigned long>(ms / 1000 % 60),
               static_cast<unsigned long>(ms % 1000), text);
  {
    std::lock_guard<std::mutex> guard(logMutex);
    logLines.emplace_back(line);
    while (logLines.size() > LOG_LINES) logLines.pop_front();
    if (stampedLength > 0) appendHistory(stamped, std::min(static_cast<size_t>(stampedLength), sizeof(stamped) - 1));
  }
  ++changes;
}

std::vector<std::string> recentLog(const size_t maxLines) {
  std::lock_guard<std::mutex> guard(logMutex);
  const size_t count = std::min(maxLines, logLines.size());
  return std::vector<std::string>(logLines.end() - static_cast<std::ptrdiff_t>(count), logLines.end());
}

bool saveLog() {
  std::string text;
  {
    std::lock_guard<std::mutex> guard(logMutex);
    if (logHistory) {
      if (logHistoryWrapped) {
        text.assign(logHistory + logHistoryHead, LOG_HISTORY_BYTES - logHistoryHead);
        const size_t firstLine = text.find('\n');
        text.erase(0, firstLine == std::string::npos ? text.size() : firstLine + 1);
      }
      text.append(logHistory, logHistoryHead);
    }
  }
  char header[96];
  const int headerLength = snprintf(header, sizeof(header), "Inx Pro %s audio log, saved at uptime %lu s\n\n",
                                    INX_VERSION, static_cast<unsigned long>(millis() / 1000));
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  bool ok = file.write(header, headerLength) == static_cast<size_t>(headerLength);
  ok = ok && file.write(text.data(), text.size()) == text.size();
  file.close();
  return ok;
}

uint32_t changeCounter() { return changes.load(); }

}  // namespace AudioModule

#endif  // INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
