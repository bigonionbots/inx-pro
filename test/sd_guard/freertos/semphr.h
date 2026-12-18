#pragma once
#include "FreeRTOS.h"

inline auto xTaskGetCurrentTaskHandle() { return std::this_thread::get_id(); }
inline auto xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t* storage) { return storage; }
inline auto xSemaphoreGetMutexHolder(SemaphoreHandle_t s) { return s->owner.load(); }
inline bool xSemaphoreTakeRecursive(SemaphoreHandle_t s, int wait) {
  if (wait == portMAX_DELAY) s->mutex.lock();
  else if (!s->mutex.try_lock()) return false;
  s->owner = xTaskGetCurrentTaskHandle();
  ++s->depth;
  return true;
}
inline void xSemaphoreGiveRecursive(SemaphoreHandle_t s) {
  if (--s->depth == 0) s->owner = std::thread::id{};
  s->mutex.unlock();
}
