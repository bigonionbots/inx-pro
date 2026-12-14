/**
 * @file NimbleMemPsram.cpp
 * @brief The Metalio's NimBLE host allocations in PSRAM.
 *
 * The S31's prebuilt framework allocates the NimBLE host's memory (mbuf pools, GATT and bond
 * tables) from internal RAM. With page-turner remotes, Wi-Fi and audio together that left Wi-Fi
 * and the I2S DMA without memory (Wi-Fi saw 9 KB free). The other boards put the host in PSRAM
 * (scripts/nimble_psram.h, a build setting there); here the framework's allocator is wrapped at
 * link time instead (-Wl,--wrap=nimble_mem_*): PSRAM first, internal RAM if PSRAM is short. The
 * controller allocates through its own calls and stays in internal RAM, as it must.
 */

#if FREEINK_DEVICE_METALIO_EINK4_PLUS && FREEINK_CAP_BLE_HID_HOST

#include <esp_heap_caps.h>

#include <cstddef>

namespace {
constexpr uint32_t PSRAM = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr uint32_t INTERNAL = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
}  // namespace

extern "C" {

void* __wrap_nimble_mem_malloc(const size_t size) {
  void* p = heap_caps_malloc(size, PSRAM);
  return p ? p : heap_caps_malloc(size, INTERNAL);
}

void* __wrap_nimble_mem_calloc(const size_t count, const size_t size) {
  void* p = heap_caps_calloc(count, size, PSRAM);
  return p ? p : heap_caps_calloc(count, size, INTERNAL);
}

void* __wrap_nimble_mem_realloc(void* ptr, const size_t size) {
  void* p = heap_caps_realloc(ptr, size, PSRAM);
  return p ? p : heap_caps_realloc(ptr, size, INTERNAL);
}

void __wrap_nimble_mem_free(void* ptr) { heap_caps_free(ptr); }

}  // extern "C"

#endif
