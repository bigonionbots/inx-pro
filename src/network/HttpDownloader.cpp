/**
 * @file HttpDownloader.cpp
 * @brief Definitions for HttpDownloader.
 */

#include "HttpDownloader.h"

#include <HardwareSerial.h>
#include <StreamString.h>
#include <base64.h>

#include <cstring>
#include <memory>
#include <new>
#include <string>

#include "state/SystemSetting.h"
#include "util/UrlUtils.h"

#ifdef SIMULATOR

/** Fetch content from a URL into a stream using the given basic-auth credentials (simulator stub, always fails). */
bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent, const std::string& username,
                              const std::string& password) {
  (void)url;
  (void)outContent;
  (void)username;
  (void)password;
  INX_SERIAL.printf("[%lu] [HTTP] Simulator does not support HTTP requests\n", millis());
  return false;
}

#else

#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern "C" {
extern esp_err_t esp_crt_bundle_attach(void* conf);
}

namespace {
constexpr int kMaxRedirects = 5;
constexpr int kReadChunk = 4096;
constexpr unsigned long kYieldEveryMs = 100;  // the task watchdog's limit is seconds; a tick per 100 ms costs ~1%
}  // namespace

struct FetchCtx {
  Stream* stream;
};

/** esp_http_client event handler that writes received body data to a FetchCtx's stream. */
static esp_err_t fetchEventHandler(esp_http_client_event_t* event) {
  if (event->event_id == HTTP_EVENT_ON_DATA && event->data && event->data_len > 0) {
    auto* ctx = static_cast<FetchCtx*>(event->user_data);
    if (ctx && ctx->stream) {
      ctx->stream->write(static_cast<const uint8_t*>(event->data), event->data_len);
    }
  }
  return ESP_OK;
}

/** Perform a blocking HTTPS GET of url and stream the response body through fetchCtx, using optional basic auth. */
static bool doFetch(const std::string& url, FetchCtx* fetchCtx, const std::string& username,
                    const std::string& password) {
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.event_handler = fetchEventHandler;
  cfg.user_data = fetchCtx;
  cfg.timeout_ms = 15000;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.keep_alive_enable = false;
  cfg.buffer_size = 2048;
  cfg.buffer_size_tx = 1024;

  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    INX_SERIAL.printf("[%lu] [HTTP] Failed to init HTTP client\n", millis());
    return false;
  }

  esp_http_client_set_header(client, "User-Agent", "CrossPoint-ESP32-" INX_VERSION);

  if (!username.empty() && !password.empty()) {
    std::string credentials = username + ":" + password;
    String encoded = base64::encode(credentials.c_str());
    esp_http_client_set_header(client, "Authorization", ("Basic " + encoded).c_str());
  }

  esp_err_t err = esp_http_client_perform(client);
  if (err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [HTTP] perform failed: %s\n", millis(), esp_err_to_name(err));
    esp_http_client_cleanup(client);
    return false;
  }

  int status = esp_http_client_get_status_code(client);
  if (status != 200) {
    INX_SERIAL.printf("[%lu] [HTTP] Server returned HTTP %d\n", millis(), status);
    esp_http_client_cleanup(client);
    return false;
  }

  esp_http_client_cleanup(client);
  return true;
}

/** Fetch content from a URL into a stream using the given basic-auth credentials. */
bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent, const std::string& username,
                              const std::string& password) {
  INX_SERIAL.printf("[%lu] [HTTP] Fetching: %s\n", millis(), url.c_str());
  FetchCtx ctx = {&outContent};
  return doFetch(url, &ctx, username, password);
}

#endif

/** Fetch content from a URL into a stream, using the configured OPDS credentials. */
bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent) {
  std::string user = SETTINGS.opdsUsername;
  std::string pass = SETTINGS.opdsPassword;
  return fetchUrl(url, outContent, user, pass);
}

/** Fetch text content from a URL, using the configured OPDS credentials. */
bool HttpDownloader::fetchUrl(const std::string& url, std::string& outContent) {
  std::string user = SETTINGS.opdsUsername;
  std::string pass = SETTINGS.opdsPassword;
  return fetchUrl(url, outContent, user, pass);
}

/** Fetch text content from a URL using the given basic-auth credentials. */
bool HttpDownloader::fetchUrl(const std::string& url, std::string& outContent, const std::string& username,
                              const std::string& password) {
  StreamString stream;
  if (!fetchUrl(url, stream, username, password)) {
    return false;
  }
  outContent = stream.c_str();
  return true;
}

/** Download a file to the SD card, using the configured OPDS credentials. */
HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             ProgressCallback progress) {
  std::string user = SETTINGS.opdsUsername;
  std::string pass = SETTINGS.opdsPassword;
  return downloadToFile(url, destPath, user, pass, progress);
}

/** Download a file to the SD card using the given basic-auth credentials. */
HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             const std::string& username, const std::string& password,
                                                             ProgressCallback progress, const volatile bool* cancel) {
  INX_SERIAL.printf("[%lu] [HTTP] Downloading: %s\n", millis(), url.c_str());
  INX_SERIAL.printf("[%lu] [HTTP] Destination: %s\n", millis(), destPath.c_str());

  if (SdMan.exists(destPath.c_str())) {
    SdMan.remove(destPath.c_str());
  }

  FsFile file;
  if (!SdMan.openFileForWrite("HTTP", destPath.c_str(), file)) {
    INX_SERIAL.printf("[%lu] [HTTP] Failed to open file for writing\n", millis());
    return FILE_ERROR;
  }

#ifdef SIMULATOR
  (void)username;
  (void)password;
  (void)progress;
  (void)cancel;
  file.close();
  INX_SERIAL.printf("[%lu] [HTTP] Simulator does not support HTTP downloads\n", millis());
  return HTTP_ERROR;

#else
  // The response is read in a loop here rather than through esp_http_client_perform(), so a
  // cancel stops the download between reads: perform() cannot be stopped part-way (its data
  // callback's return value is ignored). Callers hold the SD lock throughout, so the task
  // must get to return; killing it instead leaves the lock held for good.
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.timeout_ms = 15000;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.keep_alive_enable = false;
  cfg.buffer_size = 2048;
  cfg.buffer_size_tx = 1024;

  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    INX_SERIAL.printf("[%lu] [HTTP] Failed to init HTTP client\n", millis());
    file.close();
    SdMan.remove(destPath.c_str());
    return HTTP_ERROR;
  }

  esp_http_client_set_header(client, "User-Agent", "CrossPoint-ESP32-" INX_VERSION);

  if (!username.empty() && !password.empty()) {
    std::string credentials = username + ":" + password;
    String encoded = base64::encode(credentials.c_str());
    esp_http_client_set_header(client, "Authorization", ("Basic " + encoded).c_str());
  }

  const auto cancelled = [cancel]() { return cancel != nullptr && *cancel; };
  DownloadError result = OK;
  int status = 0;
  int64_t total = 0;
  for (int redirects = 0;; ++redirects) {
    if (cancelled()) {
      result = ABORTED;
      break;
    }
    const esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
      INX_SERIAL.printf("[%lu] [HTTP] open failed: %s\n", millis(), esp_err_to_name(err));
      result = HTTP_ERROR;
      break;
    }
    total = esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);
    const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    if (!redirect || redirects >= kMaxRedirects) break;
    esp_http_client_set_redirection(client);
    esp_http_client_close(client);
  }
  if (result == OK && status != 200) {
    INX_SERIAL.printf("[%lu] [HTTP] Download failed with HTTP %d\n", millis(), status);
    result = HTTP_ERROR;
  }

  size_t downloaded = 0;
  if (result == OK) {
    std::unique_ptr<char[]> buffer(new (std::nothrow) char[kReadChunk]);
    if (!buffer) result = HTTP_ERROR;
    unsigned long lastYieldMs = millis();
    while (result == OK) {
      if (cancelled()) {
        result = ABORTED;
        break;
      }
      const int got = esp_http_client_read(client, buffer.get(), kReadChunk);
      if (got < 0) {
        INX_SERIAL.printf("[%lu] [HTTP] read failed: %s\n", millis(),
                          got == -ESP_ERR_HTTP_EAGAIN ? "timed out" : esp_err_to_name(got));
        result = HTTP_ERROR;
        break;
      }
      if (got == 0) break;
      if (file.write(reinterpret_cast<const uint8_t*>(buffer.get()), got) != static_cast<size_t>(got)) {
        INX_SERIAL.printf("[%lu] [HTTP] SD write failed\n", millis());
        result = FILE_ERROR;
        break;
      }
      downloaded += static_cast<size_t>(got);
      if (progress && total > 0) progress(downloaded, static_cast<size_t>(total));
      // On a fast network every read returns at once and the loop never blocks: give the idle task its
      // turn, or the task watchdog resets the device (IDLE0 starved by loopTask during an OPDS download).
      if (millis() - lastYieldMs >= kYieldEveryMs) {
        vTaskDelay(1);
        lastYieldMs = millis();
      }
    }
  }
  if (result == OK && total > 0 && downloaded != static_cast<size_t>(total)) {
    INX_SERIAL.printf("[%lu] [HTTP] Size mismatch: got %zu, expected %lld\n", millis(), downloaded,
                      static_cast<long long>(total));
    result = HTTP_ERROR;
  }
  if (result == OK && total <= 0 && !esp_http_client_is_complete_data_received(client)) {
    INX_SERIAL.printf("[%lu] [HTTP] Download ended early after %zu bytes\n", millis(), downloaded);
    result = HTTP_ERROR;
  }

  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  file.close();
  if (result != OK) {
    SdMan.remove(destPath.c_str());
    if (result == ABORTED) INX_SERIAL.printf("[%lu] [HTTP] Download cancelled after %zu bytes\n", millis(), downloaded);
    return result;
  }
  INX_SERIAL.printf("[%lu] [HTTP] Downloaded %zu bytes\n", millis(), downloaded);
  return OK;
#endif
}
