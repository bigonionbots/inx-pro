#include "SdIoMutex.h"

#if defined(ARDUINO_ARCH_ESP32)

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {
StaticSemaphore_t gStorage;
SemaphoreHandle_t mutex() {
  static SemaphoreHandle_t const handle = xSemaphoreCreateRecursiveMutexStatic(&gStorage);
  return handle;
}
}

namespace SdIoMutex {
void lock() {
  while (xSemaphoreTakeRecursive(mutex(), portMAX_DELAY) != pdTRUE) {}
}

bool tryLock() { return xSemaphoreTakeRecursive(mutex(), 0) == pdTRUE; }

void unlock() { xSemaphoreGiveRecursive(mutex()); }

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
DecoderWait::DecoderWait() {
  while (xSemaphoreGetMutexHolder(mutex()) == xTaskGetCurrentTaskHandle()) {
    ++depth;
    unlock();
  }
}

DecoderWait::~DecoderWait() {
  while (depth) {
    lock();
    --depth;
  }
}
#endif
}

#else

namespace SdIoMutex {
void lock() {}
bool tryLock() { return true; }
void unlock() {}
}

#endif

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
namespace SdIoMutex {
static bool raw = false;
bool rawAccess() { return raw; }
void disableFilesystem() { raw = true; }
}
#endif
