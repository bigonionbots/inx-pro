/**
 * @file AbsClient.cpp
 * @brief Definitions for the Audiobookshelf API client.
 */

#include "AbsClient.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_tls_errors.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/error.h>
#include <mbedtls/platform.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <deque>
#include <string_view>
#include <utility>

#include "AbsIndex.h"
#include "util/SdIoMutex.h"

namespace Abs {

namespace {

constexpr const char* SETTINGS_FILE = "/.system/audiobookshelf.json";
constexpr size_t MAX_RESPONSE_BYTES = 2 * 1024 * 1024;
constexpr int HTTP_TIMEOUT_MS = 20000;

SemaphoreHandle_t lock = nullptr;         // the fields below
SemaphoreHandle_t refreshLock = nullptr;  // one refresh at a time: refresh tokens rotate
std::string server;
std::string user;
std::string accessToken;
std::string refreshToken;
/**
 * The password, kept so the reader can sign in again by itself when the server refuses the
 * refresh token (a rotation lost to a restart or sleep, or the token expired). Saved to the card
 * XOR-masked like the Wi-Fi passwords (NetworkCredential): not readable at a glance, not encryption.
 */
std::string password;
bool dirty = false;

std::atomic<int> inFlight{0};  // requests under way (prepareForSleep waits for them)

/**
 * Sign-in history, kept on the card (AUTH_LOG) so it is there even when no serial log was read:
 * loads, saves, refreshes with the server's answer, re-sign-ins. Any task adds; the main loop
 * (service()) writes. Never tokens or the password.
 */
constexpr const char* AUTH_LOG = "/.system/abs-auth.log";
constexpr size_t AUTH_LOG_MAX = 16 * 1024;
SemaphoreHandle_t eventsLock = nullptr;
std::deque<std::string> authEvents;

void authEvent(const char* format, ...) {
  char text[160];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  INX_SERIAL.printf("[ABS] auth: %s\n", text);
  char stamp[40];
  const time_t now = time(nullptr);
  if (now > 1600000000) {
    struct tm local;
    localtime_r(&now, &local);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
  } else {
    snprintf(stamp, sizeof(stamp), "boot+%lus", static_cast<unsigned long>(millis() / 1000));
  }
  if (!eventsLock) return;
  xSemaphoreTake(eventsLock, portMAX_DELAY);
  authEvents.push_back(std::string(stamp) + " " + text);
  while (authEvents.size() > 32) authEvents.pop_front();
  xSemaphoreGive(eventsLock);
}

/** Main loop: appends the queued events to AUTH_LOG (the previous one kept as .old when full). */
void flushAuthEvents() {
  if (!eventsLock) return;
  std::deque<std::string> events;
  xSemaphoreTake(eventsLock, portMAX_DELAY);
  events.swap(authEvents);
  xSemaphoreGive(eventsLock);
  if (events.empty()) return;
  SdIoMutex::Lock sdLock;
  SdMan.mkdir("/.system");
  {
    FsFile existing = SdMan.open(AUTH_LOG, O_RDONLY);
    const size_t size = existing ? existing.size() : 0;
    if (existing) existing.close();
    if (size > AUTH_LOG_MAX) {
      const std::string old = std::string(AUTH_LOG) + ".old";
      SdMan.remove(old.c_str());
      SdMan.rename(AUTH_LOG, old.c_str());
    }
  }
  FsFile file = SdMan.open(AUTH_LOG, O_WRONLY | O_CREAT | O_APPEND);
  if (!file) return;
  for (const std::string& line : events) {
    file.write(line.data(), line.size());
    file.write("\n", 1);
  }
  file.close();
}

constexpr uint8_t PASSWORD_MASK[] = {0x41, 0x62, 0x73, 0x49, 0x6E, 0x78, 0x50, 0x72, 0x6F, 0x4B};

std::string maskPassword(const std::string& plain) {
  static const char* hex = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < plain.size(); ++i) {
    const uint8_t b = static_cast<uint8_t>(plain[i]) ^ PASSWORD_MASK[i % sizeof(PASSWORD_MASK)];
    out.push_back(hex[b >> 4]);
    out.push_back(hex[b & 15]);
  }
  return out;
}

std::string unmaskPassword(const std::string& masked) {
  const auto nibble = [](const char c) -> int {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
  };
  std::string out;
  for (size_t i = 0; i + 1 < masked.size(); i += 2) {
    const int hi = nibble(masked[i]);
    const int lo = nibble(masked[i + 1]);
    if (hi < 0 || lo < 0) return "";
    out.push_back(static_cast<char>((hi << 4 | lo) ^ PASSWORD_MASK[(i / 2) % sizeof(PASSWORD_MASK)]));
  }
  return out;
}

TaskHandle_t keepTask = nullptr;                // the task whose connection stays open
esp_http_client_handle_t keptClient = nullptr;  // its client (that task only)

class Guard {
 public:
  explicit Guard(SemaphoreHandle_t mutex) : mutex_(mutex) { xSemaphoreTake(mutex_, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(mutex_); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  SemaphoreHandle_t mutex_;
};

struct Response {
  int status = 0;
  std::string body;
  bool overflow = false;
};

esp_err_t collectBody(esp_http_client_event_t* event) {
  auto* response = static_cast<Response*>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_DATA && response) {
    if (response->body.size() + event->data_len > MAX_RESPONSE_BYTES) {
      response->overflow = true;
    } else {
      response->body.append(static_cast<const char*>(event->data), event->data_len);
    }
  }
  return ESP_OK;
}

using Headers = std::vector<std::pair<std::string, std::string>>;

/** "host:port" of a URL, for error messages. */
std::string hostOf(const std::string& url) {
  const size_t start = url.find("://");
  const size_t from = start == std::string::npos ? 0 : start + 3;
  const size_t end = url.find('/', from);
  return url.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

/**
 * Says why a request could not reach the server. esp_http_client reports every such failure as
 * ESP_ERR_HTTP_CONNECT; the cause is in esp-tls's last error: `tlsErr` (ESP_ERR_ESP_TLS_*, what
 * failed), `mbedtlsCode` (mbedTLS's own error, negative) and `certFlags` (certificate checks).
 * The commonest mistake: an address typed without a scheme gets https://, but Audiobookshelf
 * itself serves plain HTTP (port 13378 by default).
 */
std::string connectError(const esp_err_t err, const esp_err_t tlsErr, const int mbedtlsCode, const int certFlags,
                         const std::string& url) {
  const std::string host = hostOf(url);
  const bool https = url.rfind("https://", 0) == 0;
  switch (tlsErr) {
    case ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME: {
      // Say which DNS server was asked: a name that only your own DNS knows (a local override)
      // needs the network to hand that server out, which is what the T5 uses.
      const std::string name = host.substr(0, host.find(':'));
      const bool mdns = name.size() > 6 && name.compare(name.size() - 6, 6, ".local") == 0;
      return "Server name not found: " + name + " (asked DNS " + WiFi.dnsIP(0).toString().c_str() + ", T5 at " +
             WiFi.localIP().toString().c_str() + ")." +
             (mdns ? " Names ending in .local do not work here; use its IP address." : "");
    }
    case ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST:
    case ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT:
      return "Could not reach " + host + ". Check the address and port, and that the T5 is on the same network.";
    default:
      break;
  }
  if (https && certFlags != 0) {
    return "The server's certificate is not trusted (self-signed?). Use a certificate from a public CA, or "
           "http://" +
           host + " on your own network.";
  }
  // The details, so an unusual failure can be told apart (out of memory, a TLS version or cipher
  // the server refuses, the server closing the connection).
  char detail[160];
  char mbedtlsText[80] = "";
  if (mbedtlsCode != 0) mbedtls_strerror(mbedtlsCode, mbedtlsText, sizeof(mbedtlsText));
  std::snprintf(detail, sizeof(detail), " (%s, esp-tls 0x%x, mbedTLS -0x%04x %s; %u KB internal RAM free)",
                esp_err_to_name(err), static_cast<unsigned>(tlsErr), static_cast<unsigned>(-mbedtlsCode), mbedtlsText,
                static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024));
  if (https && mbedtlsCode != 0) return "Secure connection to " + host + " failed" + detail;
  return "Could not connect to " + host + detail;
}

bool perform(const esp_http_client_method_t method, const std::string& url, const Headers& headers,
             const std::string& body, Response& response, std::string& error) {
  struct Counted {
    Counted() { ++inFlight; }
    ~Counted() { --inFlight; }
  } counted;
  // The task that keeps its connection (KeepConnection) reuses one client; a request on a
  // connection the server or a Wi-Fi drop closed meanwhile fails, and goes again on a new one.
  const bool keep = keepTask && xTaskGetCurrentTaskHandle() == keepTask;
  esp_err_t err = ESP_OK;
  esp_err_t tlsErr = ESP_OK;
  int mbedtlsCode = 0;
  int certFlags = 0;
  for (int attempt = 0; attempt < 2; ++attempt) {
    response = Response{};
    esp_http_client_handle_t client = keep ? keptClient : nullptr;
    const bool reused = client != nullptr;
    if (reused) {
      esp_http_client_set_url(client, url.c_str());
      esp_http_client_set_method(client, method);
      esp_http_client_set_user_data(client, &response);
    } else {
      esp_http_client_config_t config = {};
      config.url = url.c_str();
      config.method = method;
      config.event_handler = collectBody;
      config.user_data = &response;
      config.timeout_ms = HTTP_TIMEOUT_MS;
      config.crt_bundle_attach = esp_crt_bundle_attach;
      config.buffer_size = Abs::HTTP_RX_BUFFER;
      config.buffer_size_tx = Abs::HTTP_TX_BUFFER;
      client = esp_http_client_init(&config);
      if (!client) {
        error = "HTTP client init failed";
        return false;
      }
      if (keep) keptClient = client;
    }
    esp_http_client_set_header(client, "User-Agent", "inx-pro/" INX_VERSION);
    esp_http_client_set_header(client, "Accept", "application/json");
    for (const auto& header : headers) esp_http_client_set_header(client, header.first.c_str(), header.second.c_str());
    if (!body.empty()) {
      esp_http_client_set_header(client, "Content-Type", "application/json");
      esp_http_client_set_post_field(client, body.data(), static_cast<int>(body.size()));
    } else if (reused) {
      esp_http_client_delete_header(client, "Content-Type");
      esp_http_client_set_post_field(client, nullptr, 0);
    }
    err = esp_http_client_perform(client);
    response.status = esp_http_client_get_status_code(client);
    // ESP-IDF 5 answers a 401 whose WWW-Authenticate is not Basic/Digest (Audiobookshelf's bearer
    // tokens) with ESP_ERR_NOT_SUPPORTED, not ESP_OK: it is a reply, so api() can refresh the token.
    if (err == ESP_ERR_NOT_SUPPORTED && response.status == 401) err = ESP_OK;
    tlsErr = err != ESP_OK ? esp_http_client_get_and_clear_last_tls_error(client, &mbedtlsCode, &certFlags) : ESP_OK;
    // The body pointer is the caller's; do not leave it (or `response`) in a kept client.
    esp_http_client_set_post_field(client, nullptr, 0);
    esp_http_client_set_user_data(client, nullptr);
    if (!keep || err != ESP_OK) {
      esp_http_client_cleanup(client);
      if (keep) keptClient = nullptr;
    }
    if (err == ESP_OK || !reused) break;
  }
  if (err != ESP_OK) {
    const bool reached = tlsErr == ESP_OK && mbedtlsCode == 0 && certFlags == 0 && err != ESP_ERR_HTTP_CONNECT;
    error = reached ? std::string("Network error: ") + esp_err_to_name(err)
                    : connectError(err, tlsErr, mbedtlsCode, certFlags, url);
    INX_SERIAL.printf("[ABS] %s: %s\n", url.c_str(), error.c_str());
    return false;
  }
  if (response.overflow) {
    error = "Response too large";
    return false;
  }
  return true;
}

std::string bearer(const std::string& token) { return token.empty() ? "" : "Bearer " + token; }

/** Reads accessToken/refreshToken (or the legacy token) out of a /login or /auth/refresh reply. */
bool takeTokens(const std::string& body, std::string& error) {
  JsonDocument filter;
  filter["user"]["accessToken"] = true;
  filter["user"]["refreshToken"] = true;
  filter["user"]["token"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  const char* access = doc["user"]["accessToken"] | "";
  const char* refresh = doc["user"]["refreshToken"] | "";
  const char* legacy = doc["user"]["token"] | "";
  Guard guard(lock);
  accessToken = access[0] ? access : legacy;
  // A refresh reply without a new refresh token keeps the old one (servers older than 2.26).
  if (refresh[0]) refreshToken = refresh;
  if (!refresh[0] && !access[0]) refreshToken.clear();
  dirty = true;
  if (accessToken.empty()) {
    error = "The server did not return a token";
    return false;
  }
  return true;
}

/** Authenticated request with one refresh-and-retry on 401. */
bool api(const esp_http_client_method_t method, const std::string& path, const std::string& body, Response& response,
         std::string& error) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    response = Response{};
    std::string auth = authorization();
    if (auth.empty()) {
      error = "Not signed in";
      return false;
    }
    if (!perform(method, url(path), {{"Authorization", auth}}, body, response, error)) return false;
    if (response.status == 401 && attempt == 0) {
      if (!refreshAccess()) {
        error = "Session expired: sign in again";
        return false;
      }
      continue;
    }
    break;
  }
  if (response.status < 200 || response.status >= 300) {
    error = "Server returned HTTP " + std::to_string(response.status);
    return false;
  }
  return true;
}

std::string normalizeServer(std::string value) {
  while (!value.empty() && (value.back() == '/' || value.back() == ' ')) value.pop_back();
  while (!value.empty() && value.front() == ' ') value.erase(value.begin());
  if (!value.empty() && value.find("://") == std::string::npos) value = "https://" + value;
  return value;
}

void loadSettings() {
  SdIoMutex::Lock sdLock;
  FsFile file = SdMan.open(SETTINGS_FILE, O_RDONLY);
  if (!file) {
    authEvent("no settings file: not signed in");
    return;
  }
  std::string text;
  char chunk[256];
  int got;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) text.append(chunk, got);
  file.close();
  JsonDocument doc;
  if (deserializeJson(doc, text) != DeserializationError::Ok) {
    authEvent("settings file unreadable (%u bytes)", static_cast<unsigned>(text.size()));
    return;
  }
  Guard guard(lock);
  server = doc["server"] | "";
  user = doc["username"] | "";
  refreshToken = doc["refreshToken"] | "";
  accessToken = doc["accessToken"] | "";
  password = unmaskPassword(doc["passwordMasked"] | "");
  // Whether there are tokens, never the tokens.
  authEvent("loaded: refresh token %s, access token %s, password %s", refreshToken.empty() ? "none" : "yes",
            accessToken.empty() ? "none" : "yes", password.empty() ? "none" : "kept");
}

void saveSettings() {
  JsonDocument doc;
  {
    Guard guard(lock);
    doc["server"] = server;
    doc["username"] = user;
    doc["refreshToken"] = refreshToken;
    doc["accessToken"] = accessToken;
    if (!password.empty()) doc["passwordMasked"] = maskPassword(password);
    dirty = false;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock sdLock;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(SETTINGS_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) {
    authEvent("could not save the settings file");
    return;
  }
  const size_t wrote = file.write(text.data(), text.size());
  file.close();
  authEvent("saved (%s): refresh token %s", wrote == text.size() ? "ok" : "short write",
            doc["refreshToken"].as<std::string>().empty() ? "none" : "yes");
}

}  // namespace

std::string describeConnectFailure(const int err, const int tlsErr, const int mbedtlsCode, const int certFlags,
                                   const std::string& url) {
  return connectError(err, tlsErr, mbedtlsCode, certFlags, url);
}

/**
 * mbedTLS's allocations, PSRAM first. The prebuilt framework allocates them in internal RAM
 * (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC), and an HTTPS handshake needs a 16 KB record buffer plus
 * its working memory, ~40-50 KB; with the reader running, the largest internal block was 30 KB,
 * so every HTTPS request failed with "SSL - Memory allocation failed". This is what the
 * framework's own CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC does, with internal RAM as the fallback.
 */
static void* tlsCalloc(const size_t count, const size_t size) {
  void* p = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void tlsFree(void* p) { heap_caps_free(p); }

KeepConnection::KeepConnection() { keepTask = xTaskGetCurrentTaskHandle(); }

KeepConnection::~KeepConnection() {
  keepTask = nullptr;
  if (keptClient) esp_http_client_cleanup(keptClient);
  keptClient = nullptr;
}

void begin() {
  // Before any TLS session exists: they must be freed by the allocator that made them.
  static bool tlsInPsram = false;
  if (!tlsInPsram) tlsInPsram = mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree) == 0;
  if (!lock) lock = xSemaphoreCreateMutex();
  if (!refreshLock) refreshLock = xSemaphoreCreateMutex();
  if (!eventsLock) eventsLock = xSemaphoreCreateMutex();
  loadSettings();
}

void service() {
  bool save = false;
  {
    Guard guard(lock);
    save = dirty;
  }
  if (save) saveSettings();
  flushAuthEvents();
}

void prepareForSleep() {
  // A request under way may be the refresh that rotates the token: let it finish, then save.
  const uint32_t start = millis();
  while (inFlight.load() > 0 && millis() - start < 4000) vTaskDelay(pdMS_TO_TICKS(50));
  if (inFlight.load() > 0) authEvent("going to sleep with a request still under way");
  service();
}

bool configured() {
  Guard guard(lock);
  return !server.empty() && !user.empty();
}

bool signedIn() {
  Guard guard(lock);
  return !refreshToken.empty() || !accessToken.empty();
}

std::string serverUrl() {
  Guard guard(lock);
  return server;
}

std::string username() {
  Guard guard(lock);
  return user;
}

namespace {
/** POST /login; `status` is the server's answer (0 when it did not answer). */
bool login(const std::string& base, const std::string& userName, const std::string& secret, int& status,
           std::string& error) {
  status = 0;
  JsonDocument request;
  request["username"] = userName;
  request["password"] = secret;
  std::string body;
  serializeJson(request, body);
  Response response;
  if (!perform(HTTP_METHOD_POST, base + "/login", {{"x-return-tokens", "true"}}, body, response, error)) return false;
  status = response.status;
  if (response.status == 401) {
    error = "Wrong username or password";
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    error = "Server returned HTTP " + std::to_string(response.status);
    return false;
  }
  return takeTokens(response.body, error);
}
}  // namespace

bool signIn(const std::string& serverInput, const std::string& userInput, const std::string& secret,
            std::string& error) {
  const std::string base = normalizeServer(serverInput);
  if (base.empty() || userInput.empty()) {
    error = "Server and username are required";
    return false;
  }
  int status = 0;
  if (!login(base, userInput, secret, status, error)) {
    authEvent("sign-in failed: %s", error.c_str());
    return false;
  }
  {
    Guard guard(lock);
    server = base;
    user = userInput;
    password = secret;
    dirty = true;
  }
  authEvent("signed in");
  return true;
}

void signOut() {
  std::string refresh;
  {
    Guard guard(lock);
    refresh = refreshToken;
  }
  if (!refresh.empty()) {
    Response response;
    std::string ignored;
    perform(HTTP_METHOD_POST, url("/logout"), {{"x-refresh-token", refresh}}, "", response, ignored);
  }
  Guard guard(lock);
  accessToken.clear();
  refreshToken.clear();
  password.clear();
  dirty = true;
  authEvent("signed out (by the user)");
}

std::string url(const std::string& path) {
  Guard guard(lock);
  return server + path;
}

std::string authorization() {
  Guard guard(lock);
  return bearer(accessToken);
}

bool refreshAccess() {
  // Refresh tokens rotate, so two tasks refreshing at once would invalidate each other. The
  // second one in sees the token already changed and only retries.
  const std::string before = authorization();
  Guard serial(refreshLock);
  if (authorization() != before) return true;
  std::string refresh;
  std::string base;
  std::string userName;
  std::string secret;
  {
    Guard guard(lock);
    refresh = refreshToken;
    base = server;
    userName = user;
    secret = password;
  }
  std::string error;
  if (!refresh.empty()) {
    Response response;
    if (!perform(HTTP_METHOD_POST, base + "/auth/refresh", {{"x-refresh-token", refresh}}, "", response, error)) {
      authEvent("refresh not sent: %s", error.c_str());
      return false;  // no answer: the tokens may still be good
    }
    if (response.status >= 200 && response.status < 300) {
      if (takeTokens(response.body, error)) {
        authEvent("refreshed");
        return true;
      }
      authEvent("refresh reply without a token");
    } else {
      // The server's reason ("Invalid refresh token", "Refresh token expired", ...).
      authEvent("refresh refused: HTTP %d %.80s", response.status, response.body.c_str());
      if (response.status != 401) return false;  // trouble at the server, not the token
    }
  }
  // The refresh token is gone or refused: sign in again with the kept password, when there is one.
  if (!secret.empty() && !base.empty() && !userName.empty()) {
    int status = 0;
    if (login(base, userName, secret, status, error)) {
      authEvent("signed in again with the kept password");
      return true;
    }
    if (status == 0) {
      authEvent("signing in again failed: %s", error.c_str());
      return false;  // no answer: try again later
    }
    authEvent("the kept password was refused: %s", error.c_str());
    Guard guard(lock);
    password.clear();
  }
  Guard guard(lock);
  accessToken.clear();
  refreshToken.clear();
  dirty = true;
  authEvent("signed out: the server refused the sign-in");
  return false;
}

bool libraries(std::vector<Library>& out, std::string& error) {
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/libraries", "", response, error)) return false;
  JsonDocument filter;
  filter["libraries"][0]["id"] = true;
  filter["libraries"][0]["name"] = true;
  filter["libraries"][0]["mediaType"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  out.clear();
  for (JsonObject library : doc["libraries"].as<JsonArray>()) {
    const std::string type = library["mediaType"] | "book";
    if (type != "book" && type != "podcast") continue;
    out.push_back({library["id"] | "", library["name"] | "", type == "podcast"});
  }
  return true;
}

/** A mediaProgress entry's id: the item's, or for an episode the combined one (isEpisode()). */
static std::string progressId(JsonObject p) {
  std::string id = p["libraryItemId"] | "";
  const char* episode = p["episodeId"] | "";
  if (*episode) id += std::string("/") + episode;
  return id;
}

/** The user's progress for the markers in a list of books: one request for all of them. */
static void addProgress(std::vector<ItemSummary*> books) {
  Response me;
  std::string ignored;
  if (books.empty() || !api(HTTP_METHOD_GET, "/api/me", "", me, ignored)) return;
  JsonDocument meFilter;
  JsonObject progressFilter = meFilter["mediaProgress"][0].to<JsonObject>();
  progressFilter["libraryItemId"] = true;
  progressFilter["episodeId"] = true;
  progressFilter["progress"] = true;
  progressFilter["isFinished"] = true;
  JsonDocument meDoc;
  if (deserializeJson(meDoc, me.body, DeserializationOption::Filter(meFilter)) != DeserializationError::Ok) return;
  for (JsonObject p : meDoc["mediaProgress"].as<JsonArray>()) {
    const std::string id = progressId(p);
    for (ItemSummary* item : books) {
      if (item->id != id) continue;
      item->progress = p["progress"] | 0.0f;
      item->finished = p["isFinished"] | false;
    }
  }
}

static void addProgress(std::vector<ItemSummary>& books) {
  std::vector<ItemSummary*> all;
  for (ItemSummary& item : books) all.push_back(&item);
  addProgress(all);
}

/** The filter fields summaryOf() reads. */
static void summaryFilter(JsonObject entry) {
  entry["id"] = true;
  entry["media"]["metadata"]["title"] = true;
  entry["media"]["metadata"]["authorName"] = true;  // books
  entry["media"]["metadata"]["author"] = true;      // podcasts
  entry["media"]["duration"] = true;
  entry["media"]["size"] = true;
  JsonObject episode = entry["recentEpisode"].to<JsonObject>();
  episode["id"] = true;
  episode["title"] = true;
  episode["duration"] = true;
  episode["audioFile"]["duration"] = true;
  episode["size"] = true;
  episode["audioFile"]["metadata"]["size"] = true;
}

/**
 * A minified library item (the items list and the shelves both send these): a book, a podcast,
 * or (an episode shelf's, with recentEpisode) one episode of a podcast.
 */
static ItemSummary summaryOf(JsonObject entry) {
  ItemSummary item;
  item.id = entry["id"] | "";
  JsonObject metadata = entry["media"]["metadata"];
  item.title = metadata["title"] | "";
  item.author = metadata["authorName"] | (metadata["author"] | "");
  item.durationSec = static_cast<uint32_t>(entry["media"]["duration"] | 0.0);
  item.sizeBytes = entry["media"]["size"] | 0ull;
  JsonObject episode = entry["recentEpisode"];
  const char* episodeId = episode["id"] | "";
  if (*episodeId) {
    item.id += std::string("/") + episodeId;
    item.author = item.title;  // the podcast's
    item.title = episode["title"] | "";
    item.durationSec = static_cast<uint32_t>(episode["duration"] | (episode["audioFile"]["duration"] | 0.0));
    item.sizeBytes = episode["size"] | (episode["audioFile"]["metadata"]["size"] | 0ull);
  }
  return item;
}

bool items(const std::string& libraryId, const int page, const int perPage, std::vector<ItemSummary>& out, int& total,
           std::string& error) {
  Response response;
  const std::string path = "/api/libraries/" + libraryId + "/items?limit=" + std::to_string(perPage) +
                           "&page=" + std::to_string(page) + "&sort=media.metadata.title&minified=1";
  if (!api(HTTP_METHOD_GET, path, "", response, error)) return false;
  JsonDocument filter;
  filter["total"] = true;
  summaryFilter(filter["results"][0].to<JsonObject>());
  JsonDocument doc;
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  total = doc["total"] | 0;
  out.clear();
  for (JsonObject entry : doc["results"].as<JsonArray>()) out.push_back(summaryOf(entry));

  addProgress(out);
  return true;
}

bool shelves(const std::string& libraryId, const int perShelf, std::vector<Shelf>& out, std::string& error) {
  Response response;
  const std::string path = "/api/libraries/" + libraryId + "/personalized?limit=" + std::to_string(perShelf);
  if (!api(HTTP_METHOD_GET, path, "", response, error)) return false;
  JsonDocument filter;
  JsonObject shelf = filter[0].to<JsonObject>();
  shelf["id"] = true;
  shelf["label"] = true;
  shelf["type"] = true;
  summaryFilter(shelf["entities"][0].to<JsonObject>());
  JsonDocument doc;
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  out.clear();
  for (JsonObject s : doc.as<JsonArray>()) {
    const std::string type = s["type"] | "";
    if (type != "book" && type != "podcast" && type != "episode") continue;
    Shelf next;
    next.id = s["id"] | "";
    next.label = s["label"] | "";
    for (JsonObject entry : s["entities"].as<JsonArray>()) next.items.push_back(summaryOf(entry));
    if (!next.items.empty()) out.push_back(std::move(next));
  }
  std::vector<ItemSummary*> all;
  for (Shelf& s : out) {
    for (ItemSummary& item : s.items) all.push_back(&item);
  }
  addProgress(all);
  return true;
}

/**
 * ArduinoJson keeps every string it parses as its own allocation; small ones land in internal RAM,
 * which a page of a large library would eat. This allocator puts them in PSRAM.
 */
class PsramJsonAllocator final : public ArduinoJson::Allocator {
 public:
  void* allocate(size_t size) override { return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
  void deallocate(void* pointer) override { heap_caps_free(pointer); }
  void* reallocate(void* pointer, size_t size) override {
    return heap_caps_realloc(pointer, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
};

bool libraryIndex(const std::string& libraryId, AbsIndex& out, std::string& error) {
  constexpr int PAGE = 100;
  static PsramJsonAllocator psram;

  // The user's progress first: one request, kept as (id, progress, finished) sorted by id.
  struct ProgressEntry {
    uint32_t id;  // offset in ids
    float progress;
    bool finished;
  };
  EpubPsramString ids;
  AbsIndex::PsramVector<ProgressEntry> progress;
  {
    Response me;
    if (!api(HTTP_METHOD_GET, "/api/me", "", me, error)) return false;
    JsonDocument filter(&psram);
    JsonObject p = filter["mediaProgress"][0].to<JsonObject>();
    p["libraryItemId"] = true;
    p["episodeId"] = true;  // an episode's progress is not its podcast's
    p["progress"] = true;
    p["isFinished"] = true;
    JsonDocument doc(&psram);
    if (deserializeJson(doc, me.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
      error = "Unexpected reply from the server";
      return false;
    }
    for (JsonObject entry : doc["mediaProgress"].as<JsonArray>()) {
      const char* id = entry["libraryItemId"] | "";
      if (!*id || *(entry["episodeId"] | "")) continue;
      progress.push_back({static_cast<uint32_t>(ids.size()), entry["progress"] | 0.0f, entry["isFinished"] | false});
      ids.append(id);
      ids.push_back('\0');
    }
  }
  const auto idOf = [&ids](const ProgressEntry& e) { return std::string_view(ids.c_str() + e.id); };
  std::sort(progress.begin(), progress.end(),
            [&](const ProgressEntry& a, const ProgressEntry& b) { return idOf(a) < idOf(b); });

  out.clear();
  int total = 0;
  for (int page = 0;; ++page) {
    Response response;
    const std::string path = "/api/libraries/" + libraryId + "/items?limit=" + std::to_string(PAGE) +
                             "&page=" + std::to_string(page) + "&sort=media.metadata.title&minified=1";
    if (!api(HTTP_METHOD_GET, path, "", response, error)) return false;
    JsonDocument filter(&psram);
    filter["total"] = true;
    JsonObject result = filter["results"][0].to<JsonObject>();
    result["id"] = true;
    result["media"]["metadata"]["title"] = true;
    result["media"]["metadata"]["titleIgnorePrefix"] = true;
    result["media"]["metadata"]["authorName"] = true;
    result["media"]["metadata"]["author"] = true;  // podcasts
    result["media"]["duration"] = true;
    result["media"]["size"] = true;
    JsonDocument doc(&psram);
    if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
      error = "Unexpected reply from the server";
      return false;
    }
    total = doc["total"] | 0;
    JsonArray results = doc["results"].as<JsonArray>();
    for (JsonObject entry : results) {
      const std::string_view id = entry["id"] | "";
      if (id.empty()) continue;
      float itemProgress = 0.0f;
      bool finished = false;
      const auto at = std::lower_bound(progress.begin(), progress.end(), id,
                                       [&](const ProgressEntry& e, std::string_view key) { return idOf(e) < key; });
      if (at != progress.end() && idOf(*at) == id) {
        itemProgress = at->progress;
        finished = at->finished;
      }
      JsonObject metadata = entry["media"]["metadata"];
      out.add(id, metadata["title"] | "", metadata["titleIgnorePrefix"] | "",
              metadata["authorName"] | (metadata["author"] | ""),
              static_cast<uint32_t>(entry["media"]["duration"] | 0.0), entry["media"]["size"] | 0ull, itemProgress,
              finished);
    }
    if (results.size() == 0 || static_cast<int>(out.size()) >= total) break;
  }
  out.finish();
  return true;
}

/** One episode as a book of one track (see item()). */
static bool episodeItem(const std::string& combinedId, ItemDetail& out, std::string& error) {
  static PsramJsonAllocator psram;
  const std::string itemId = itemOf(combinedId);
  const std::string episodeId = combinedId.substr(itemId.size() + 1);
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/items/" + itemId + "?expanded=1", "", response, error)) return false;
  JsonDocument filter(&psram);
  filter["media"]["metadata"]["title"] = true;
  filter["media"]["metadata"]["author"] = true;
  JsonObject episode = filter["media"]["episodes"][0].to<JsonObject>();
  episode["id"] = true;
  episode["title"] = true;
  episode["duration"] = true;
  episode["audioTrack"]["contentUrl"] = true;
  episode["audioTrack"]["duration"] = true;
  episode["audioTrack"]["metadata"]["filename"] = true;
  episode["audioTrack"]["metadata"]["size"] = true;
  episode["chapters"][0]["start"] = true;
  episode["chapters"][0]["title"] = true;
  JsonDocument doc(&psram);
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  for (JsonObject e : doc["media"]["episodes"].as<JsonArray>()) {
    if (episodeId != (e["id"] | "")) continue;
    out = ItemDetail{};
    out.id = combinedId;
    out.title = e["title"] | "";
    out.author = doc["media"]["metadata"]["title"] | "";  // the podcast
    JsonObject t = e["audioTrack"];
    Track track;
    track.index = 1;
    track.contentUrl = t["contentUrl"] | "";
    track.filename = t["metadata"]["filename"] | "";
    track.sizeBytes = t["metadata"]["size"] | 0ull;
    track.durationMs = static_cast<uint32_t>((t["duration"] | (e["duration"] | 0.0)) * 1000.0);
    out.durationMs = track.durationMs;
    if (!track.contentUrl.empty()) out.tracks.push_back(track);
    for (JsonObject c : e["chapters"].as<JsonArray>()) {
      out.chapters.push_back({static_cast<uint32_t>((c["start"] | 0.0) * 1000.0), c["title"] | ""});
    }
    if (out.tracks.empty()) {
      error = "This episode has no audio file on the server";
      return false;
    }
    return true;
  }
  error = "This episode is no longer on the server";
  return false;
}

bool podcast(const std::string& itemId, const size_t maxEpisodes, Podcast& out, std::string& error) {
  static PsramJsonAllocator psram;
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/items/" + itemId + "?expanded=1", "", response, error)) return false;
  JsonDocument filter(&psram);
  filter["media"]["metadata"]["title"] = true;
  filter["media"]["metadata"]["author"] = true;
  JsonObject episode = filter["media"]["episodes"][0].to<JsonObject>();
  episode["id"] = true;
  episode["title"] = true;
  episode["publishedAt"] = true;
  episode["duration"] = true;
  JsonDocument doc(&psram);
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  response = Response{};  // the reply can be large (descriptions); free it before the list is built
  out = Podcast{};
  out.id = itemId;
  out.title = doc["media"]["metadata"]["title"] | "";
  out.author = doc["media"]["metadata"]["author"] | "";

  // Newest first, then only the first maxEpisodes become strings (small allocations, internal RAM).
  JsonArray all = doc["media"]["episodes"].as<JsonArray>();
  out.episodeCount = static_cast<uint32_t>(all.size());
  std::vector<JsonObject> sorted;
  sorted.reserve(all.size());
  for (JsonObject e : all) sorted.push_back(e);
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](JsonObject a, JsonObject b) { return (a["publishedAt"] | 0ull) > (b["publishedAt"] | 0ull); });
  if (sorted.size() > maxEpisodes) sorted.resize(maxEpisodes);
  for (JsonObject e : sorted) {
    Episode next;
    next.id = e["id"] | "";
    next.title = e["title"] | "";
    next.publishedMs = e["publishedAt"] | 0ull;
    next.durationSec = static_cast<uint32_t>(e["duration"] | 0.0);
    if (!next.id.empty()) out.episodes.push_back(std::move(next));
  }

  // The user's progress in them, from /api/me (one request; best effort).
  Response me;
  std::string ignored;
  if (out.episodes.empty() || !api(HTTP_METHOD_GET, "/api/me", "", me, ignored)) return true;
  JsonDocument meFilter(&psram);
  JsonObject p = meFilter["mediaProgress"][0].to<JsonObject>();
  p["libraryItemId"] = true;
  p["episodeId"] = true;
  p["progress"] = true;
  p["isFinished"] = true;
  JsonDocument meDoc(&psram);
  if (deserializeJson(meDoc, me.body, DeserializationOption::Filter(meFilter)) != DeserializationError::Ok) return true;
  for (JsonObject entry : meDoc["mediaProgress"].as<JsonArray>()) {
    if (itemId != (entry["libraryItemId"] | "")) continue;
    const std::string episodeId = entry["episodeId"] | "";
    for (Episode& e : out.episodes) {
      if (e.id != episodeId) continue;
      e.progress = entry["progress"] | 0.0f;
      e.finished = entry["isFinished"] | false;
    }
  }
  return true;
}

bool item(const std::string& itemId, ItemDetail& out, std::string& error) {
  if (isEpisode(itemId)) return episodeItem(itemId, out, error);
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/items/" + itemId + "?expanded=1", "", response, error)) return false;
  JsonDocument filter;
  filter["id"] = true;
  filter["media"]["metadata"]["title"] = true;
  filter["media"]["metadata"]["authorName"] = true;
  filter["media"]["duration"] = true;
  JsonObject track = filter["media"]["tracks"][0].to<JsonObject>();
  track["index"] = true;
  track["startOffset"] = true;
  track["duration"] = true;
  track["contentUrl"] = true;
  track["metadata"]["filename"] = true;
  track["metadata"]["size"] = true;
  JsonObject chapter = filter["media"]["chapters"][0].to<JsonObject>();
  chapter["start"] = true;
  chapter["title"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  out = ItemDetail{};
  out.id = doc["id"] | itemId.c_str();
  out.title = doc["media"]["metadata"]["title"] | "";
  out.author = doc["media"]["metadata"]["authorName"] | "";
  out.durationMs = static_cast<uint32_t>((doc["media"]["duration"] | 0.0) * 1000.0);
  for (JsonObject t : doc["media"]["tracks"].as<JsonArray>()) {
    Track entry;
    entry.index = t["index"] | 0;
    entry.contentUrl = t["contentUrl"] | "";
    entry.filename = t["metadata"]["filename"] | "";
    entry.sizeBytes = t["metadata"]["size"] | 0ull;
    entry.startOffsetMs = static_cast<uint32_t>((t["startOffset"] | 0.0) * 1000.0);
    entry.durationMs = static_cast<uint32_t>((t["duration"] | 0.0) * 1000.0);
    out.tracks.push_back(entry);
  }
  for (JsonObject c : doc["media"]["chapters"].as<JsonArray>()) {
    out.chapters.push_back({static_cast<uint32_t>((c["start"] | 0.0) * 1000.0), c["title"] | ""});
  }
  if (out.tracks.empty()) {
    error = "This item has no audio tracks";
    return false;
  }
  return true;
}

bool progress(const std::string& itemId, Progress& out, std::string& error) {
  out = Progress{};
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/me/progress/" + itemId, "", response, error)) {
    // 404: never played on any device. Not an error.
    if (response.status == 404) {
      error.clear();
      return true;
    }
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, response.body) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  out.exists = true;
  out.currentMs = static_cast<uint32_t>((doc["currentTime"] | 0.0) * 1000.0);
  out.durationMs = static_cast<uint32_t>((doc["duration"] | 0.0) * 1000.0);
  out.finished = doc["isFinished"] | false;
  out.lastUpdateMs = doc["lastUpdate"] | 0ull;
  return true;
}

namespace {
/** A bookmark's time as the server wrote it: whole seconds without a fraction ("754", "754.5"). */
std::string bookmarkTime(const double seconds) {
  char text[32];
  snprintf(text, sizeof(text), "%.6g", seconds);
  return text;
}

bool sendBookmark(const esp_http_client_method_t method, const std::string& itemId, const double timeSeconds,
                  const std::string& title, std::string& error) {
  JsonDocument request;
  request["time"] = timeSeconds;
  request["title"] = title;
  std::string body;
  serializeJson(request, body);
  Response response;
  if (api(method, "/api/me/item/" + itemId + "/bookmark", body, response, error)) return true;
  if (method == HTTP_METHOD_PATCH && response.status == 404) {
    error.clear();
    return true;  // deleted elsewhere: nothing left to rename
  }
  return false;
}
}  // namespace

bool bookmarks(const std::string& itemId, std::vector<Bookmark>& out, std::string& error) {
  out.clear();
  static PsramJsonAllocator psram;
  Response me;
  if (!api(HTTP_METHOD_GET, "/api/me", "", me, error)) return false;
  JsonDocument filter(&psram);
  JsonObject b = filter["bookmarks"][0].to<JsonObject>();
  b["libraryItemId"] = true;
  b["time"] = true;
  b["title"] = true;
  b["createdAt"] = true;
  JsonDocument doc(&psram);
  if (deserializeJson(doc, me.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  for (JsonObject entry : doc["bookmarks"].as<JsonArray>()) {
    if (itemId != (entry["libraryItemId"] | "")) continue;
    Bookmark mark;
    mark.timeSeconds = entry["time"] | 0.0;
    mark.title = entry["title"] | "";
    mark.createdAtMs = entry["createdAt"] | static_cast<uint64_t>(0);
    out.push_back(std::move(mark));
  }
  std::sort(out.begin(), out.end(), [](const Bookmark& a, const Bookmark& c) { return a.timeSeconds < c.timeSeconds; });
  return true;
}

bool createBookmark(const std::string& itemId, const double timeSeconds, const std::string& title, std::string& error) {
  return sendBookmark(HTTP_METHOD_POST, itemId, timeSeconds, title, error);
}

bool renameBookmark(const std::string& itemId, const double timeSeconds, const std::string& title, std::string& error) {
  return sendBookmark(HTTP_METHOD_PATCH, itemId, timeSeconds, title, error);
}

bool deleteBookmark(const std::string& itemId, const double timeSeconds, std::string& error) {
  Response response;
  if (api(HTTP_METHOD_DELETE, "/api/me/item/" + itemId + "/bookmark/" + bookmarkTime(timeSeconds), "", response,
          error)) {
    return true;
  }
  if (response.status == 404) {
    error.clear();
    return true;  // already gone
  }
  return false;
}

bool updateProgress(const std::string& itemId, const uint32_t currentMs, const uint32_t durationMs, const bool finished,
                    std::string& error) {
  JsonDocument request;
  request["currentTime"] = currentMs / 1000.0;
  request["duration"] = durationMs / 1000.0;
  if (durationMs) request["progress"] = static_cast<double>(currentMs) / durationMs;
  request["isFinished"] = finished;
  std::string body;
  serializeJson(request, body);
  Response response;
  return api(HTTP_METHOD_PATCH, "/api/me/progress/" + itemId, body, response, error);
}

bool listeningStats(ListeningStats& out, std::string& error) {
  static PsramJsonAllocator psram;
  out = ListeningStats{};
  Response response;
  if (!api(HTTP_METHOD_GET, "/api/me/listening-stats", "", response, error)) return false;
  // The reply holds whole sessions (chapters, metadata): keep only what the screen shows.
  JsonDocument filter(&psram);
  filter["totalTime"] = true;
  filter["today"] = true;
  filter["days"]["*"] = true;
  JsonObject item = filter["items"]["*"].to<JsonObject>();
  item["timeListening"] = true;
  item["mediaMetadata"]["title"] = true;
  item["mediaMetadata"]["author"] = true;  // podcasts
  item["mediaMetadata"]["authors"][0]["name"] = true;
  JsonObject session = filter["recentSessions"][0].to<JsonObject>();
  session["displayTitle"] = true;
  session["displayAuthor"] = true;
  session["timeListening"] = true;
  session["date"] = true;
  session["deviceInfo"]["clientName"] = true;
  session["deviceInfo"]["deviceName"] = true;
  session["deviceInfo"]["model"] = true;
  session["deviceInfo"]["osName"] = true;
  session["deviceInfo"]["browserName"] = true;
  JsonDocument doc(&psram);
  if (deserializeJson(doc, response.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    error = "Unexpected reply from the server";
    return false;
  }
  response.body.clear();
  out.totalSeconds = static_cast<uint32_t>(doc["totalTime"] | 0.0);
  out.todaySeconds = static_cast<uint32_t>(doc["today"] | 0.0);
  for (JsonPair day : doc["days"].as<JsonObject>()) {
    out.days.push_back({day.key().c_str(), static_cast<uint32_t>(day.value() | 0.0)});
  }
  std::sort(out.days.begin(), out.days.end(), [](const ListeningStats::Day& a, const ListeningStats::Day& b) {
    return a.date < b.date;  // YYYY-MM-DD sorts as text
  });
  if (out.days.size() > 60) out.days.erase(out.days.begin(), out.days.end() - 60);
  for (JsonPair entry : doc["items"].as<JsonObject>()) {
    JsonObject value = entry.value().as<JsonObject>();
    ListeningStats::Book book;
    book.title = value["mediaMetadata"]["title"] | "";
    book.author = value["mediaMetadata"]["author"] | "";
    if (book.author.empty()) book.author = value["mediaMetadata"]["authors"][0]["name"] | "";
    book.seconds = static_cast<uint32_t>(value["timeListening"] | 0.0);
    if (book.seconds > 0) out.books.push_back(book);
  }
  std::sort(out.books.begin(), out.books.end(),
            [](const ListeningStats::Book& a, const ListeningStats::Book& b) { return a.seconds > b.seconds; });
  if (out.books.size() > 10) out.books.resize(10);
  for (JsonObject s : doc["recentSessions"].as<JsonArray>()) {
    ListeningStats::Session entry;
    entry.title = s["displayTitle"] | "";
    entry.author = s["displayAuthor"] | "";
    entry.date = s["date"] | "";
    entry.seconds = static_cast<uint32_t>(s["timeListening"] | 0.0);
    JsonObject device = s["deviceInfo"];
    for (const char* key : {"clientName", "deviceName", "model", "browserName", "osName"}) {
      entry.device = device[key] | "";
      if (!entry.device.empty()) break;
    }
    out.recent.push_back(entry);
  }
  return true;
}

bool syncLocalSession(const std::string& body, std::string& error) {
  Response response;
  return api(HTTP_METHOD_POST, "/api/session/local", body, response, error);
}

}  // namespace Abs

#endif  // INX_HAS_AUDIO_MODULE
