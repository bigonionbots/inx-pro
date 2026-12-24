/**
 * @file GameThumbs.cpp
 * @brief Definitions for GameThumbs (see the header).
 */

#include "GameThumbs.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>

namespace {
void* psramMalloc(const size_t bytes) { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
void* psramRealloc(void* p, const size_t bytes) {
  return heap_caps_realloc(p, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
}  // namespace

// A private stb_image (static functions, PNG, JPEG and BMP, buffers in PSRAM): the renderer's copy
// in lib/GfxRenderer is built for JPEG and GIF only.
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MALLOC(bytes) psramMalloc(bytes)
#define STBI_REALLOC(pointer, bytes) psramRealloc(pointer, bytes)
#define STBI_FREE(pointer) heap_caps_free(pointer)
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace GameThumbs {

namespace {

constexpr size_t kMaxFileBytes = 6u * 1024 * 1024;
// Bigger pictures take seconds to decode; a thumbnail needs few pixels.
constexpr long kMaxPixels = 2048L * 2048L;

struct Entry {
  int boxW = 0;
  int boxH = 0;
  bool missing = false;
  Thumb thumb;
};
std::map<std::string, Entry> gCache;

std::string keyFor(const std::string& romPath) { return romPath; }

uint8_t* readFile(const std::string& path, size_t* size) {
  FsFile file = SdMan.open(path.c_str(), O_RDONLY);
  if (!file) return nullptr;
  const size_t length = static_cast<size_t>(file.fileSize());
  if (length == 0 || length > kMaxFileBytes) {
    file.close();
    return nullptr;
  }
  auto* data = static_cast<uint8_t*>(psramMalloc(length));
  size_t done = 0;
  while (data && done < length) {
    const int got = file.read(data + done, std::min<size_t>(32 * 1024, length - done));
    if (got <= 0) break;
    done += static_cast<size_t>(got);
  }
  file.close();
  if (!data || done != length) {
    heap_caps_free(data);
    return nullptr;
  }
  *size = length;
  return data;
}

/** Grey (0 black .. 255 white) w x h scaled into the box, keeping its shape, then dithered. */
Thumb ditherToFit(const uint8_t* grey, const int w, const int h, const int boxW, const int boxH) {
  Thumb out;
  const float scale = std::min(static_cast<float>(boxW) / w, static_cast<float>(boxH) / h);
  out.width = std::max(1, static_cast<int>(w * scale));
  out.height = std::max(1, static_cast<int>(h * scale));
  out.rowBytes = (out.width + 7) / 8;
  // Area average when shrinking, nearest when growing; errors in 16.16 fixed point.
  auto* level = static_cast<int32_t*>(psramMalloc(sizeof(int32_t) * out.width * out.height));
  out.bits = static_cast<uint8_t*>(psramMalloc(static_cast<size_t>(out.rowBytes) * out.height));
  if (!level || !out.bits) {
    heap_caps_free(level);
    heap_caps_free(out.bits);
    return Thumb{};
  }
  std::memset(out.bits, 0, static_cast<size_t>(out.rowBytes) * out.height);
  for (int y = 0; y < out.height; ++y) {
    const int y0 = y * h / out.height;
    const int y1 = std::max(y0 + 1, (y + 1) * h / out.height);
    for (int x = 0; x < out.width; ++x) {
      const int x0 = x * w / out.width;
      const int x1 = std::max(x0 + 1, (x + 1) * w / out.width);
      uint32_t sum = 0;
      for (int sy = y0; sy < y1; ++sy) {
        for (int sx = x0; sx < x1; ++sx) sum += grey[static_cast<size_t>(sy) * w + sx];
      }
      level[y * out.width + x] = static_cast<int32_t>(sum / ((y1 - y0) * (x1 - x0))) << 8;
    }
  }
  // Floyd-Steinberg.
  for (int y = 0; y < out.height; ++y) {
    for (int x = 0; x < out.width; ++x) {
      const int32_t old = level[y * out.width + x];
      const bool black = old < (128 << 8);
      if (black) out.bits[y * out.rowBytes + x / 8] |= static_cast<uint8_t>(0x80 >> (x % 8));
      const int32_t error = old - (black ? 0 : (255 << 8));
      if (x + 1 < out.width) level[y * out.width + x + 1] += error * 7 / 16;
      if (y + 1 < out.height) {
        if (x > 0) level[(y + 1) * out.width + x - 1] += error * 3 / 16;
        level[(y + 1) * out.width + x] += error * 5 / 16;
        if (x + 1 < out.width) level[(y + 1) * out.width + x + 1] += error / 16;
      }
    }
  }
  heap_caps_free(level);
  return out;
}

Thumb decodeNow(const std::string& picture, const int boxW, const int boxH) {
  size_t size = 0;
  uint8_t* data = readFile(picture, &size);
  if (!data) return Thumb{};
  int w = 0;
  int h = 0;
  int channels = 0;
  Thumb out;
  if (stbi_info_from_memory(data, static_cast<int>(size), &w, &h, &channels) && w > 0 && h > 0 &&
      static_cast<long>(w) * h <= kMaxPixels) {
    uint8_t* grey = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &channels, 1);
    if (grey) {
      out = ditherToFit(grey, w, h, boxW, boxH);
      stbi_image_free(grey);
    }
  }
  heap_caps_free(data);
  if (!out.bits) INX_SERIAL.printf("[GAMEMODE] thumbnail %s would not decode\n", picture.c_str());
  return out;
}

// stb's PNG reader takes a 7.9 KB stack frame (its zlib decoder and Huffman tables, inlined into
// stbi__parse_png_file), more than game mode's whole 8 KB loop task stack: every PNG header read or
// decode ran the stack down into the heap below it (heap corruption, then a crash as a game started;
// the S31's stack guard did not catch it). So each picture is decoded on a short-lived task with
// room for it, while the caller waits. Its stack is in PSRAM: internal RAM in game mode goes to
// Bluetooth, the emulator and the audio chip, and may not have 16 KB in one piece. (The task only
// reads the card and decodes: nothing that needs an internal stack, such as a flash write.)
constexpr uint32_t kDecodeStackBytes = 16 * 1024;

struct DecodeJob {
  const std::string* picture;
  int boxW;
  int boxH;
  Thumb out;
  TaskHandle_t waiter;
};

void decodeTask(void* argument) {
  auto* job = static_cast<DecodeJob*>(argument);
  job->out = decodeNow(*job->picture, job->boxW, job->boxH);
  xTaskNotifyGive(job->waiter);  // the job lives on the waiter's stack: not touched after this
  vTaskSuspend(nullptr);         // the waiter deletes this task and frees its memory
}

Thumb decode(const std::string& picture, const int boxW, const int boxH) {
  auto* stack = static_cast<StackType_t*>(heap_caps_malloc(kDecodeStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  auto* tcb = static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  DecodeJob job{&picture, boxW, boxH, Thumb{}, xTaskGetCurrentTaskHandle()};
  // Same core and priority as the caller: the task cannot run while the caller deletes it.
  TaskHandle_t task = stack && tcb
                          ? xTaskCreateStaticPinnedToCore(decodeTask, "game_thumb", kDecodeStackBytes, &job,
                                                          uxTaskPriorityGet(nullptr), stack, tcb, xPortGetCoreID())
                          : nullptr;
  if (!task) {
    heap_caps_free(stack);
    heap_caps_free(tcb);
    INX_SERIAL.printf("[GAMEMODE] no memory to decode the thumbnail %s\n", picture.c_str());
    return Thumb{};
  }
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  vTaskDelete(task);  // static: nothing is left for the idle task to free
  heap_caps_free(stack);
  heap_caps_free(tcb);
  return job.out;
}

}  // namespace

std::string pathFor(const std::string& romPath) {
  const size_t dot = romPath.find_last_of('.');
  const size_t slash = romPath.find_last_of('/');
  const std::string base =
      dot != std::string::npos && (slash == std::string::npos || dot > slash) ? romPath.substr(0, dot) : romPath;
  // FAT and exFAT names ignore case, so ".PNG" is found too.
  for (const char* extension : {".png", ".jpg", ".jpeg", ".bmp"}) {
    const std::string candidate = base + extension;
    if (SdMan.exists(candidate.c_str())) return candidate;
  }
  return "";
}

bool ready(const std::string& romPath, const int boxW, const int boxH) {
  const auto it = gCache.find(keyFor(romPath));
  return it != gCache.end() && it->second.boxW == boxW && it->second.boxH == boxH;
}

const Thumb* get(const std::string& romPath, const int boxW, const int boxH) {
  Entry& entry = gCache[keyFor(romPath)];
  if (entry.boxW != boxW || entry.boxH != boxH) {
    heap_caps_free(entry.thumb.bits);
    entry = Entry{};
    entry.boxW = boxW;
    entry.boxH = boxH;
    const std::string picture = pathFor(romPath);
    if (picture.empty()) {
      entry.missing = true;
    } else {
      entry.thumb = decode(picture, boxW, boxH);
      entry.missing = entry.thumb.bits == nullptr;
    }
  }
  return entry.missing ? nullptr : &entry.thumb;
}

void clear() {
  for (auto& item : gCache) heap_caps_free(item.second.thumb.bits);
  gCache.clear();
}

}  // namespace GameThumbs

#endif
