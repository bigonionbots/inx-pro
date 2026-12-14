/**
 * @file UsbSessionTrace.cpp
 * @brief Definitions for UsbSessionTrace.
 */

#include "UsbSessionTrace.h"

#if FREEINK_CAP_USB_MSC

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_attr.h>
#include <esp_system.h>

#include <cstdio>
#include <string>

namespace UsbSessionTrace {

namespace {

constexpr uint32_t MAGIC = 0x55534255;  // "USBU": the layout with the loop gap
constexpr uint32_t MAX_EVENTS = 48;
constexpr const char* FILE_PATH = "/usb-trace.txt";

struct Entry {
  uint32_t ms;  ///< since the session started
  uint8_t event;
};

struct Trace {
  uint32_t magic;
  uint32_t count;     ///< events recorded (only the first MAX_EVENTS are kept)
  uint32_t startMs;   ///< millis() at Start
  uint32_t accesses;  ///< Accessed events, which are not all kept
  uint32_t saved;     ///< written to the card already (by an earlier boot)
  // The host's SD operations (from the USB task).
  uint32_t reads;
  uint32_t writes;
  uint32_t sectorsRead;
  uint32_t sectorsWritten;
  uint32_t failures;
  uint32_t slowestMs;
  uint32_t slowestWasWrite;
  uint32_t inOperation;  ///< one is running now
  uint32_t operationStartMs;
  uint32_t lastOperationEndMs;
  uint32_t runningAtDropMs;  ///< how long the running one had taken when the host dropped (0: none ran)
  uint32_t idleAtDropMs;     ///< else how long since the last one ended
  uint32_t longestLoopGapMs;  ///< the main loop's longest stall on the screen
  uint32_t longestLoopGapAtMs;
  Entry entries[MAX_EVENTS];
};

RTC_NOINIT_ATTR Trace trace;

const char* name(const uint8_t event) {
  switch (static_cast<Event>(event)) {
    case Event::Start:
      return "start";
    case Event::Waiting:
      return "waiting for host";
    case Event::Connected:
      return "host mounted";
    case Event::Accessed:
      return "host access";
    case Event::HostDropped:
      return "host dropped it";
    case Event::HostBack:
      return "host back";
    case Event::GraceExpired:
      return "gone 5 s: ending";
    case Event::Ejected:
      return "ejected";
    case Event::Cancelled:
      return "cancelled on device";
    case Event::IoError:
      return "SD I/O error";
    case Event::Exit:
      return "screen closed";
    case Event::Unplugged:
      return "cable unplugged";
    case Event::BusMounted:
      return "bus: mounted";
    case Event::BusUnmounted:
      return "bus: unmounted";
    case Event::BusSuspended:
      return "bus: suspended";
    case Event::BusResumed:
      return "bus: resumed";
    case Event::PowerAbsent:
      return "charger: no cable power";
  }
  return "?";
}

}  // namespace

void record(const Event event) {
  if (event == Event::Start) {
    trace.magic = MAGIC;
    trace.count = 0;
    trace.accesses = 0;
    trace.saved = 0;
    trace.reads = trace.writes = trace.sectorsRead = trace.sectorsWritten = trace.failures = 0;
    trace.slowestMs = trace.slowestWasWrite = trace.inOperation = 0;
    trace.operationStartMs = trace.lastOperationEndMs = 0;
    trace.runningAtDropMs = trace.idleAtDropMs = 0;
    trace.longestLoopGapMs = trace.longestLoopGapAtMs = 0;
    trace.startMs = millis();
  }
  if (trace.magic != MAGIC) return;
  if (event == Event::Accessed && ++trace.accesses > 1) return;  // the first access is enough
  if (event == Event::HostDropped) {
    const uint32_t now = millis();
    trace.runningAtDropMs = trace.inOperation ? now - trace.operationStartMs : 0;
    trace.idleAtDropMs = trace.inOperation ? 0 : now - trace.lastOperationEndMs;
  }
  if (trace.count < MAX_EVENTS)
    trace.entries[trace.count] = Entry{millis() - trace.startMs, static_cast<uint8_t>(event)};
  ++trace.count;
}

void loopGap(const uint32_t gapMs) {
  if (trace.magic != MAGIC || gapMs <= trace.longestLoopGapMs) return;
  trace.longestLoopGapMs = gapMs;
  trace.longestLoopGapAtMs = millis() - trace.startMs;
}

void operationStarted() {
  if (trace.magic != MAGIC) return;
  trace.operationStartMs = millis();
  trace.inOperation = 1;
}

void operationFinished(const bool write, const uint32_t sectors, const bool ok) {
  if (trace.magic != MAGIC) return;
  const uint32_t now = millis();
  const uint32_t took = now - trace.operationStartMs;
  trace.inOperation = 0;
  trace.lastOperationEndMs = now;
  if (write) {
    ++trace.writes;
    trace.sectorsWritten += sectors;
  } else {
    ++trace.reads;
    trace.sectorsRead += sectors;
  }
  if (!ok) ++trace.failures;
  if (took > trace.slowestMs) {
    trace.slowestMs = took;
    trace.slowestWasWrite = write ? 1 : 0;
  }
}

void reportPrevious() {
  if (trace.magic != MAGIC) return;
  char line[96];
  std::string text;
  snprintf(line, sizeof(line), "last USB transfer session (this boot's reset reason %d), %lu events, %lu accesses\n",
           static_cast<int>(esp_reset_reason()), static_cast<unsigned long>(trace.count),
           static_cast<unsigned long>(trace.accesses));
  text += line;
  const uint32_t kept = trace.count < MAX_EVENTS ? trace.count : MAX_EVENTS;
  for (uint32_t i = 0; i < kept; ++i) {
    snprintf(line, sizeof(line), "  %8lu ms  %s\n", static_cast<unsigned long>(trace.entries[i].ms),
             name(trace.entries[i].event));
    text += line;
  }
  snprintf(line, sizeof(line), "SD: %lu reads (%lu KB), %lu writes (%lu KB), %lu failed, slowest %lu ms (%s)\n",
           static_cast<unsigned long>(trace.reads), static_cast<unsigned long>(trace.sectorsRead / 2),
           static_cast<unsigned long>(trace.writes), static_cast<unsigned long>(trace.sectorsWritten / 2),
           static_cast<unsigned long>(trace.failures), static_cast<unsigned long>(trace.slowestMs),
           trace.slowestWasWrite ? "write" : "read");
  text += line;
  if (trace.runningAtDropMs) {
    snprintf(line, sizeof(line), "at the drop: an SD operation had been running %lu ms\n",
             static_cast<unsigned long>(trace.runningAtDropMs));
    text += line;
  } else if (trace.idleAtDropMs) {
    snprintf(line, sizeof(line), "at the drop: no SD operation running; the last ended %lu ms before\n",
             static_cast<unsigned long>(trace.idleAtDropMs));
    text += line;
  }
  if (trace.longestLoopGapMs) {
    snprintf(line, sizeof(line), "longest main-loop stall: %lu ms, ending at %lu ms\n",
             static_cast<unsigned long>(trace.longestLoopGapMs), static_cast<unsigned long>(trace.longestLoopGapAtMs));
    text += line;
  }
  INX_SERIAL.printf("[USBTRACE] %s", text.c_str());
  // The device is usually still on the host's USB after a session, with nobody on the console:
  // keep it on the card too (once), and in memory until the next session.
  if (!trace.saved && SdMan.ready()) {
    FsFile file = SdMan.open(FILE_PATH, O_WRONLY | O_CREAT | O_TRUNC);
    if (file) {
      file.write(text.data(), text.size());
      file.close();
      trace.saved = 1;
    }
  }
}

}  // namespace UsbSessionTrace

#endif  // FREEINK_CAP_USB_MSC
