#pragma once
#include <atomic>
#include <mutex>
#include <thread>

constexpr int pdTRUE = 1;
constexpr int portMAX_DELAY = -1;
struct StaticSemaphore_t {
  std::recursive_mutex mutex;
  std::atomic<std::thread::id> owner{};
  unsigned depth = 0;
};
using SemaphoreHandle_t = StaticSemaphore_t*;
