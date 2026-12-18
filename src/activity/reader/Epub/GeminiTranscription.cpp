#include "GeminiTranscription.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "state/NetworkCredential.h"
#include "util/SdIoMutex.h"

extern "C" esp_err_t esp_crt_bundle_attach(void* conf);

namespace GeminiTranscription {
namespace {

constexpr char kSettingsPath[] = "/.system/transcription.json";
constexpr size_t kMaxResponse = 32768;
constexpr char kKeyPath[] = "/.system/gemini_api_key.txt";
constexpr char kUploadUrl[] = "https://generativelanguage.googleapis.com/upload/v1beta/files";
constexpr char kGenerateBase[] = "https://generativelanguage.googleapis.com/v1beta/";
constexpr char kModel[] = "models/gemini-3.5-flash-lite";
constexpr char kMimeType[] = "audio/wav";
constexpr char kPrompt[] =
    "Generate a verbatim transcript of the speech in this audio. Respond with transcript text "
    "only. Do not add commentary or formatting.";
constexpr uint32_t kTaskStackWords = 16384;
constexpr size_t kIoBufferSize = 4096;

struct HttpResponse {
  int status = 0;
  std::string body;
  std::string uploadUrl;
  std::string error;
};

struct Job {
  std::string wavPath;
};

std::mutex gMutex;
bool gRunning = false;
Result gResult;

std::string trim(std::string value) {
  const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
  value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
  value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
  return value;
}

std::string readApiKey() {
  SdIoMutex::Lock sd;
  FsFile file;
  if (!SdMan.openFileForRead("GEMINI", kKeyPath, file)) return {};
  std::string value;
  char buffer[128];
  while (true) {
    const int read = file.read(buffer, sizeof(buffer));
    if (read <= 0) break;
    value.append(buffer, static_cast<size_t>(read));
    if (value.size() > 512) break;
  }
  file.close();
  return trim(value);
}

esp_err_t httpEvent(esp_http_client_event_t* event) {
  if (!event) return ESP_FAIL;
  auto* response = static_cast<HttpResponse*>(event->user_data);
  if (!response) return ESP_OK;
  if (event->event_id == HTTP_EVENT_ON_DATA && event->data && event->data_len > 0) {
    if (response->body.size() + event->data_len > kMaxResponse) {
      response->error = "Response too large";
      return ESP_FAIL;
    }
    response->body.append(static_cast<const char*>(event->data), static_cast<size_t>(event->data_len));
  } else if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value &&
             strcasecmp(event->header_key, "x-goog-upload-url") == 0) {
    response->uploadUrl = event->header_value;
  }
  return ESP_OK;
}

void readResponse(esp_http_client_handle_t client, HttpResponse& response) {
  char buffer[512];
  while (true) {
    const int read = esp_http_client_read(client, buffer, sizeof(buffer));
    if (read == 0) break;
    if (read < 0 || response.body.size() + read > kMaxResponse) {
      response.error = read < 0 ? "Incomplete response" : "Response too large";
      return;
    }
    response.body.append(buffer, static_cast<size_t>(read));
  }
}

bool checkHttp(const HttpResponse& response, const char* operation, std::string& error) {
  if (!response.error.empty()) {
    error = response.error;
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    error = std::string(operation) + " failed (HTTP " + std::to_string(response.status) + ")";
    if (!response.body.empty()) error += ": " + response.body.substr(0, 180);
    return false;
  }
  return true;
}

HttpResponse beginUpload(const std::string& apiKey, size_t bytes) {
  HttpResponse response;
  esp_http_client_config_t config = {};
  config.url = kUploadUrl;
  config.method = HTTP_METHOD_POST;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.keep_alive_enable = false;
  config.buffer_size = 2048;
  config.buffer_size_tx = 1024;
  config.timeout_ms = 30000;
  config.event_handler = httpEvent;
  config.user_data = &response;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    response.error = "Could not initialize Gemini upload";
    return response;
  }
  char length[32];
  snprintf(length, sizeof(length), "%u", static_cast<unsigned>(bytes));
  esp_http_client_set_header(client, "x-goog-api-key", apiKey.c_str());
  esp_http_client_set_header(client, "X-Goog-Upload-Protocol", "resumable");
  esp_http_client_set_header(client, "X-Goog-Upload-Command", "start");
  esp_http_client_set_header(client, "X-Goog-Upload-Header-Content-Length", length);
  esp_http_client_set_header(client, "X-Goog-Upload-Header-Content-Type", kMimeType);
  esp_http_client_set_header(client, "Content-Type", "application/json");
  const char metadata[] = "{\"file\":{\"display_name\":\"STICKY_HIGHLIGHT_NOTE\"}}";
  esp_http_client_set_post_field(client, metadata, sizeof(metadata) - 1);
  const esp_err_t err = esp_http_client_perform(client);
  response.status = esp_http_client_get_status_code(client);
  if (err != ESP_OK) response.error = esp_err_to_name(err);
  esp_http_client_cleanup(client);
  return response;
}

bool writeAll(esp_http_client_handle_t client, const char* data, size_t size) {
  while (size) {
    const int sent = esp_http_client_write(client, data, size);
    if (sent <= 0) return false;
    data += sent;
    size -= sent;
  }
  return true;
}

// Both providers stream directly from SD. Only Gemini uses a resumable upload session.
HttpResponse uploadFile(const std::string& apiKey, const std::string& url, const std::string& path,
                        const std::string& model = {}) {
  HttpResponse response;
  const bool local = !model.empty();
  std::string prefix, suffix;
  const char* boundary = "inxVoiceNote2df3548c72a9";
  if (local) {
    prefix =
        std::string("--") + boundary + "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n" + model + "\r\n--" +
        boundary +
        "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"note.wav\"\r\nContent-Type: audio/wav\r\n\r\n";
    suffix = std::string("\r\n--") + boundary + "--\r\n";
  }
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.method = HTTP_METHOD_POST;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.disable_auto_redirect = true;
  config.buffer_size = 2048;
  config.buffer_size_tx = 1024;
  config.timeout_ms = local ? 120000 : 60000;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    response.error = "Could not initialize audio upload";
    return response;
  }
  if (local) {
    const std::string type = std::string("multipart/form-data; boundary=") + boundary;
    esp_http_client_set_header(client, "Content-Type", type.c_str());
  } else {
    esp_http_client_set_header(client, "x-goog-api-key", apiKey.c_str());
    esp_http_client_set_header(client, "X-Goog-Upload-Offset", "0");
    esp_http_client_set_header(client, "X-Goog-Upload-Command", "upload, finalize");
  }
  const std::unique_ptr<char[]> buffer(new (std::nothrow) char[kIoBufferSize]);
  FsFile file;
  size_t remaining = 0;
  {
    SdIoMutex::Lock sd;
    if (SdMan.openFileForRead("VOICE", path.c_str(), file)) remaining = file.size();
  }
  if (!buffer || !remaining || remaining > 32 * 1024 * 1024) {
    response.error = !buffer ? "Out of memory" : "Invalid audio file";
  } else if (esp_http_client_open(client, prefix.size() + remaining + suffix.size()) != ESP_OK) {
    response.error = local ? "Cannot reach Ollama" : "Cannot reach Gemini";
  } else {
    bool ok = writeAll(client, prefix.data(), prefix.size());
    while (ok && remaining) {
      int n;
      {
        SdIoMutex::Lock sd;
        n = file.read(buffer.get(), std::min(remaining, kIoBufferSize));
      }
      ok = n > 0 && writeAll(client, buffer.get(), n);
      if (ok) remaining -= n;
      vTaskDelay(1);
    }
    if (!ok || !writeAll(client, suffix.data(), suffix.size())) {
      response.error = "Could not stream audio";
    } else if (esp_http_client_fetch_headers(client) < 0) {
      response.error = "No transcription server response";
    } else {
      response.status = esp_http_client_get_status_code(client);
      readResponse(client, response);
    }
    esp_http_client_close(client);
  }
  {
    SdIoMutex::Lock sd;
    if (file) file.close();
  }
  esp_http_client_cleanup(client);
  return response;
}

HttpResponse generateTranscript(const std::string& apiKey, const std::string& fileUri) {
  HttpResponse response;
  const std::string url = std::string(kGenerateBase) + kModel + ":generateContent";
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.method = HTTP_METHOD_POST;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.keep_alive_enable = false;
  config.buffer_size = 2048;
  config.buffer_size_tx = 1024;
  config.timeout_ms = 60000;
  config.event_handler = httpEvent;
  config.user_data = &response;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    response.error = "Could not initialize Gemini transcription";
    return response;
  }
  JsonDocument document;
  JsonArray contents = document["contents"].to<JsonArray>();
  JsonObject content = contents.add<JsonObject>();
  JsonArray parts = content["parts"].to<JsonArray>();
  JsonObject prompt = parts.add<JsonObject>();
  prompt["text"] = kPrompt;
  JsonObject audio = parts.add<JsonObject>();
  JsonObject fileData = audio["fileData"].to<JsonObject>();
  fileData["mimeType"] = kMimeType;
  fileData["fileUri"] = fileUri;
  std::string body;
  serializeJson(document, body);
  esp_http_client_set_header(client, "x-goog-api-key", apiKey.c_str());
  esp_http_client_set_header(client, "Content-Type", "application/json");
  esp_http_client_set_header(client, "Accept", "application/json");
  esp_http_client_set_post_field(client, body.c_str(), static_cast<int>(body.size()));
  const esp_err_t err = esp_http_client_perform(client);
  response.status = esp_http_client_get_status_code(client);
  if (err != ESP_OK) response.error = esp_err_to_name(err);
  esp_http_client_cleanup(client);
  return response;
}

void setResult(const Result& result) {
  std::lock_guard<std::mutex> lock(gMutex);
  gResult = result;
  gResult.finished = true;
  gRunning = false;
  INX_SERIAL.printf("[%lu] [VOICE] finished success=%d error=%s transcript=%u\n", millis(), result.success ? 1 : 0,
                    result.error.empty() ? "none" : result.error.c_str(),
                    static_cast<unsigned>(result.transcript.size()));
}

bool ensureWifi(std::string& error) {
  if (WiFi.status() == WL_CONNECTED) return true;
  if (!WIFI_STORE.loadFromFile()) {
    error = "No saved Wi-Fi network";
    return false;
  }
  const auto& credentials = WIFI_STORE.getCredentials();
  if (credentials.empty()) {
    error = "No saved Wi-Fi network";
    return false;
  }
  WiFi.mode(WIFI_STA);
  for (const auto& credential : credentials) {
    if (credential.ssid.empty()) continue;
    WiFi.begin(credential.ssid.c_str(), credential.password.c_str());
    const unsigned long started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 15000UL) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
    if (WiFi.status() == WL_CONNECTED) return true;
    WiFi.disconnect(false);
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  error = "Wi-Fi connection failed";
  return false;
}

Result transcribe(const Job& job) {
  Result result;
  Settings settings;
  if (!loadSettings(settings)) {
    result.error = "Check transcription settings";
    return result;
  }
  if (settings.provider == "ollama") {
    if (!ensureWifi(result.error)) return result;
    const auto response = uploadFile({}, settings.server + "/v1/audio/transcriptions", job.wavPath, settings.model);
    if (!checkHttp(response, "Ollama", result.error)) return result;
    JsonDocument doc;
    if (deserializeJson(doc, response.body) || !doc["text"].is<const char*>()) {
      result.error = "Invalid Ollama response";
      return result;
    }
    result.transcript = trim(doc["text"].as<const char*>());
    result.success = !result.transcript.empty();
    if (!result.success) result.error = "Ollama returned no speech";
    return result;
  }
  const std::string apiKey = readApiKey();
  if (apiKey.empty()) {
    result.error = "Gemini API key is not configured";
    return result;
  }
  std::string wifiError;
  if (!ensureWifi(wifiError)) {
    result.error = wifiError;
    return result;
  }
  IPAddress resolved;
  if (WiFi.hostByName("generativelanguage.googleapis.com", resolved) != 1) {
    result.error = "DNS failed for Gemini; Wi-Fi has no internet";
    INX_SERIAL.printf("[%lu] [GEMINI] DNS failed status=%d ip=%s\n", millis(), WiFi.status(),
                      WiFi.localIP().toString().c_str());
    return result;
  }
  INX_SERIAL.printf("[%lu] [GEMINI] network ready ssid=%s ip=%s dns=%s\n", millis(),
                    WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), resolved.toString().c_str());
  size_t bytes;
  {
    SdIoMutex::Lock sd;
    FsFile file;
    if (!SdMan.openFileForRead("GEMINI", job.wavPath.c_str(), file)) {
      result.error = "Could not open recorded audio";
      return result;
    }
    bytes = file.size();
    file.close();
  }
  std::string error;
  const HttpResponse startResponse = beginUpload(apiKey, bytes);
  if (!checkHttp(startResponse, "Gemini upload start", error) || startResponse.uploadUrl.empty()) {
    result.error = startResponse.uploadUrl.empty() && error.empty() ? "Gemini did not return an upload URL" : error;
    return result;
  }
  const HttpResponse uploadResponse = uploadFile(apiKey, startResponse.uploadUrl, job.wavPath);
  if (!checkHttp(uploadResponse, "Gemini audio upload", error)) {
    result.error = error;
    return result;
  }
  JsonDocument uploadDoc;
  if (deserializeJson(uploadDoc, uploadResponse.body) != DeserializationError::Ok) {
    result.error = "Gemini returned invalid upload data";
    return result;
  }
  const char* fileUri = uploadDoc["file"]["uri"] | "";
  if (!fileUri || !*fileUri) {
    result.error = "Gemini upload did not return a file URI";
    return result;
  }
  const HttpResponse transcriptResponse = generateTranscript(apiKey, fileUri);
  if (!checkHttp(transcriptResponse, "Gemini transcription", error)) {
    result.error = error;
    return result;
  }
  JsonDocument transcriptDoc;
  if (deserializeJson(transcriptDoc, transcriptResponse.body) != DeserializationError::Ok) {
    result.error = "Gemini returned invalid transcription data";
    return result;
  }
  const char* text = transcriptDoc["candidates"][0]["content"]["parts"][0]["text"] | "";
  if (!text || !*text) {
    result.error = "Gemini returned an empty transcript";
    return result;
  }
  result.success = true;
  result.transcript = text;
  return result;
}

void worker(void* raw) {
  // FreeRTOS task deletion does not unwind the C++ stack.
  {
    std::unique_ptr<Job> job(static_cast<Job*>(raw));
    setResult(transcribe(*job));
  }
  vTaskDelete(nullptr);
}
}

bool validSettings(const Settings& settings) {
  if (settings.server.size() > 255 || settings.model.size() > 128) return false;
  if (settings.provider == "gemini") return true;
  const auto& url = settings.server;
  const auto& model = settings.model;
  const size_t start = url.starts_with("http://") ? 7 : url.starts_with("https://") ? 8 : 0;
  if (settings.provider != "ollama" || !start || url.size() <= start || model.empty() || model.ends_with(":cloud") ||
      model.ends_with("-cloud"))
    return false;
  const auto colon = url.find(':', start);
  const auto host = url.substr(start, colon - start);
  if (host.empty() ||
      host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
    return false;
  if (colon != std::string::npos) {
    const auto port = url.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos ||
        atoi(port.c_str()) < 1 || atoi(port.c_str()) > 65535)
      return false;
  }
  return std::all_of(model.begin(), model.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == ':' || c == '/';
  });
}

bool loadSettings(Settings& settings) {
  SdIoMutex::Lock sd;
  settings = {};
  if (!SdMan.exists(kSettingsPath) && !SdMan.exists("/.system/transcription.json.bak")) return true;
  char data[1024];
  JsonDocument doc;
  if (!SdMan.readFileToBuffer(kSettingsPath, data, sizeof(data)) || deserializeJson(doc, data)) return false;
  settings.provider = doc["provider"] | "";
  settings.server = doc["server"] | "";
  settings.model = doc["model"] | "";
  return validSettings(settings);
}

bool saveSettings(const Settings& settings) {
  if (!validSettings(settings)) return false;
  JsonDocument doc;
  doc["provider"] = settings.provider;
  doc["server"] = settings.server;
  doc["model"] = settings.model;
  String json;
  serializeJson(doc, json);
  SdIoMutex::Lock sd;
  return SdMan.ensureDirectoryExists("/.system") && SdMan.writeFile(kSettingsPath, json);
}

bool start(const std::string& wavPath) {
  std::lock_guard<std::mutex> lock(gMutex);
  if (gRunning || wavPath.empty()) return false;
  auto* job = new (std::nothrow) Job{wavPath};
  if (!job) return false;
  gRunning = true;
  gResult = {};
  TaskHandle_t handle = nullptr;
  if (xTaskCreatePinnedToCore(worker, "voice_note", kTaskStackWords, job, 1, &handle, 1) != pdPASS) {
    delete job;
    gRunning = false;
    return false;
  }
  return true;
}

Result poll() {
  std::lock_guard<std::mutex> lock(gMutex);
  return std::exchange(gResult, Result{});
}

bool configured() { return !readApiKey().empty(); }

bool saveApiKey(const std::string& apiKey) {
  const std::string value = trim(apiKey);
  if (value.empty()) return clearApiKey();
  SdIoMutex::Lock sd;
  SdMan.mkdir("/.system");
  FsFile file;
  if (!SdMan.openFileForWrite("GEMINI", kKeyPath, file)) return false;
  const size_t written = file.write(value.data(), value.size());
  file.close();
  return written == value.size();
}

bool clearApiKey() {
  SdIoMutex::Lock sd;
  if (!SdMan.exists(kKeyPath)) return true;
  return SdMan.remove(kKeyPath);
}

std::string apiKeyLast4() {
  const std::string key = readApiKey();
  return key.size() > 4 ? key.substr(key.size() - 4) : std::string();
}

}
