/**
 * @file LiveHttpFile.cpp
 * @brief AudioFile over one plain HTTP GET, read straight through.
 */
#include "LiveHttpFile.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>

#include <algorithm>

namespace {
constexpr int TIMEOUT_MS = 15000;
}  // namespace

LiveHttpFile::LiveHttpFile(std::string url) : url_(std::move(url)) {}

LiveHttpFile::~LiveHttpFile() {
  if (!client_) return;
  esp_http_client_close(client_);
  esp_http_client_cleanup(client_);
}

bool LiveHttpFile::open(std::string& error) {
  esp_http_client_config_t config = {};
  config.url = url_.c_str();
  config.timeout_ms = TIMEOUT_MS;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.buffer_size = 8192;
  config.buffer_size_tx = 4096;  // the URL carries the conversion's settings: long
  client_ = esp_http_client_init(&config);
  if (!client_) {
    error = "HTTP client init failed";
    return false;
  }
  esp_http_client_set_header(client_, "User-Agent", "inx-pro/" INX_VERSION);
  if (esp_http_client_open(client_, 0) != ESP_OK) {
    error = "Could not reach the server";
    return false;
  }
  esp_http_client_fetch_headers(client_);
  const int status = esp_http_client_get_status_code(client_);
  if (status != 200) {
    error = "The server answered " + std::to_string(status);
    return false;
  }
  return true;
}

bool LiveHttpFile::seekSet(const uint64_t position) {
  if (position < position_) return false;  // only forward
  uint8_t scratch[512];
  while (position_ < position) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof(scratch), position - position_));
    if (read(scratch, want) <= 0) return false;
  }
  return true;
}

int LiveHttpFile::read(void* buffer, const size_t length) {
  if (!client_ || ended_ || cancelled_ || length == 0) return 0;
  size_t got = 0;
  while (got < length && !cancelled_) {
    const int n = esp_http_client_read(client_, static_cast<char*>(buffer) + got, static_cast<int>(length - got));
    if (n > 0) {
      got += static_cast<size_t>(n);
      continue;
    }
    if (n == 0 && esp_http_client_is_complete_data_received(client_)) {
      ended_ = true;
    } else if (!cancelled_) {
      failed_ = true;
      lastError_ = "The stream broke off";
      ended_ = true;
    }
    break;
  }
  position_ += got;
  return static_cast<int>(got);
}

#endif  // INX_HAS_AUDIO_MODULE
