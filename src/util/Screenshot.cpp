/**
 * @file Screenshot.cpp
 * @brief What the screen shows, as a 1-bit BMP.
 */
#include "Screenshot.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <SDCardManager.h>

#include <cstring>
#include <ctime>
#include <vector>

#include "util/SdIoMutex.h"

namespace Screenshot {
namespace {

constexpr uint32_t HEADER_SIZE = 14 + 40 + 8;  // file header, info header, two palette entries

uint32_t rowBytes(const int width) { return ((static_cast<uint32_t>(width) + 31) / 32) * 4; }

void put16(uint8_t* p, const uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void put32(uint8_t* p, const uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

}  // namespace

uint32_t size(const GfxRenderer& renderer) {
  return HEADER_SIZE + rowBytes(renderer.getScreenWidth()) * static_cast<uint32_t>(renderer.getScreenHeight());
}

bool write(const GfxRenderer& renderer, const std::function<bool(const uint8_t*, size_t)>& sink) {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const uint32_t stride = rowBytes(width);

  uint8_t header[HEADER_SIZE] = {};
  header[0] = 'B';
  header[1] = 'M';
  put32(header + 2, size(renderer));
  put32(header + 10, HEADER_SIZE);  // where the pixels start
  put32(header + 14, 40);           // BITMAPINFOHEADER
  put32(header + 18, static_cast<uint32_t>(width));
  put32(header + 22, static_cast<uint32_t>(height));  // positive: rows bottom-up
  put16(header + 26, 1);                              // planes
  put16(header + 28, 1);                              // bits per pixel
  put32(header + 34, stride * static_cast<uint32_t>(height));
  put32(header + 38, 2835);  // 72 dpi
  put32(header + 42, 2835);
  put32(header + 46, 2);  // palette: 0 white, 1 black (a set bit is ink, as readPackedRow1bpp gives)
  std::memset(header + 54, 0xFF, 3);
  // header + 58..61: black, already zero
  if (!sink(header, sizeof(header))) return false;

  std::vector<uint8_t> row(stride);
  for (int y = height - 1; y >= 0; --y) {
    std::fill(row.begin(), row.end(), 0);
    renderer.readPackedRow1bpp(0, y, width, row.data());
    if (!sink(row.data(), row.size())) return false;
  }
  return true;
}

bool save(const GfxRenderer& renderer, std::string& path, const std::string& stamp) {
  char name[48];
  const time_t now = time(nullptr);
  if (!stamp.empty()) {
    snprintf(name, sizeof(name), "/screenshots/shot-%s.bmp", stamp.c_str());
  } else if (now > 1600000000) {
    struct tm local;
    localtime_r(&now, &local);
    strftime(name, sizeof(name), "/screenshots/shot-%Y%m%d-%H%M%S.bmp", &local);
  } else {
    snprintf(name, sizeof(name), "/screenshots/shot-%lu.bmp", static_cast<unsigned long>(millis()));
  }
  path = name;
  SdIoMutex::Lock lock;
  SdMan.mkdir("/screenshots");
  FsFile file;
  if (!SdMan.openFileForWrite("SHOT", path.c_str(), file)) return false;
  const bool ok =
      write(renderer, [&file](const uint8_t* data, const size_t length) { return file.write(data, length) == length; });
  file.close();
  if (!ok) SdMan.remove(path.c_str());
  return ok;
}

}  // namespace Screenshot
