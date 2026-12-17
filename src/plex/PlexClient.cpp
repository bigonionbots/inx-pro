/**
 * @file PlexClient.cpp
 * @brief Music from a Plex Media Server.
 */
#include "PlexClient.h"

#if INX_HAS_AUDIO_MODULE

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_mac.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <utility>

#include "network/HttpDownloader.h"
#include "util/SdIoMutex.h"

namespace Plex {
namespace {

constexpr const char* SETTINGS_FILE = "/.system/plex.json";
constexpr const char* PLEX_TV = "https://plex.tv";
constexpr const char* PRODUCT = "Inx Pro";
constexpr int TIMEOUT_MS = 20000;
constexpr int PROBE_TIMEOUT_MS = 5000;  // a server address that does not answer: the next one
constexpr size_t MAX_BODY = 2 * 1024 * 1024;

std::mutex lock;
std::string clientId;  // this reader, to plex.tv: made from its MAC, kept in the file
std::string accountToken;
std::string account;       // the account's user name, shown on the screen
std::string server;        // its name
std::string serverUri;     // the address that answered, "https://...plex.direct:32400"
std::string serverToken;   // the server's access token (the account's for an owned server)
std::string musicSection;  // the first music library's key, looked up once
bool dataSaving = true;    // stream every track converted small (see dataSaver())

using Headers = std::vector<std::pair<std::string, std::string>>;

struct Response {
  int status = 0;
  std::string body;
  bool overflow = false;
};

esp_err_t collect(esp_http_client_event_t* event) {
  auto* response = static_cast<Response*>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_DATA && response) {
    if (response->body.size() + event->data_len > MAX_BODY) {
      response->overflow = true;
    } else {
      response->body.append(static_cast<const char*>(event->data), event->data_len);
    }
  }
  return ESP_OK;
}

std::string encode(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

std::string id() {
  std::lock_guard<std::mutex> guard(lock);
  return clientId;
}

/** One request; the identification headers plex.tv and the server ask every client for. */
bool request(const esp_http_client_method_t method, const std::string& url, const std::string& token,
             Response& response, std::string& error, const int timeoutMs = TIMEOUT_MS) {
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.method = method;
  config.event_handler = collect;
  config.user_data = &response;
  config.timeout_ms = timeoutMs;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.buffer_size = 4096;
  config.buffer_size_tx = 2048;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    error = "HTTP client init failed";
    return false;
  }
  const std::string device = id();
  esp_http_client_set_header(client, "Accept", "application/json");
  esp_http_client_set_header(client, "User-Agent", "inx-pro/" INX_VERSION);
  esp_http_client_set_header(client, "X-Plex-Product", PRODUCT);
  esp_http_client_set_header(client, "X-Plex-Version", INX_VERSION);
  esp_http_client_set_header(client, "X-Plex-Client-Identifier", device.c_str());
  esp_http_client_set_header(client, "X-Plex-Device-Name", "Inx Pro reader");
  esp_http_client_set_header(client, "X-Plex-Platform", "ESP32");
  if (!token.empty()) esp_http_client_set_header(client, "X-Plex-Token", token.c_str());
  const esp_err_t err = esp_http_client_perform(client);
  response.status = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);
  if (err != ESP_OK) {
    error = std::string("Could not reach ") + (url.rfind(PLEX_TV, 0) == 0 ? "plex.tv" : "the Plex server") + " (" +
            esp_err_to_name(err) + ")";
    return false;
  }
  if (response.overflow) {
    error = "Reply too large";
    return false;
  }
  if (response.status == 401) {
    error = "Plex refused the sign-in: sign in again";
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    error = "Plex answered " + std::to_string(response.status);
    return false;
  }
  return true;
}

bool getJson(const std::string& url, const std::string& token, JsonDocument& doc, std::string& error) {
  Response response;
  if (!request(HTTP_METHOD_GET, url, token, response, error)) return false;
  if (deserializeJson(doc, response.body) != DeserializationError::Ok) {
    error = "Unexpected reply from Plex";
    return false;
  }
  return true;
}

/** The server's address and token, or false when none was found yet. */
bool serverAccess(std::string& uri, std::string& token, std::string& error) {
  std::lock_guard<std::mutex> guard(lock);
  uri = serverUri;
  token = serverToken;
  if (uri.empty()) {
    error = "No Plex server yet";
    return false;
  }
  return true;
}

void save() {
  JsonDocument doc;
  {
    std::lock_guard<std::mutex> guard(lock);
    doc["clientId"] = clientId;
    doc["token"] = accountToken;
    doc["account"] = account;
    doc["server"] = server;
    doc["serverUri"] = serverUri;
    doc["serverToken"] = serverToken;
    doc["dataSaver"] = dataSaving;
  }
  std::string text;
  serializeJson(doc, text);
  SdIoMutex::Lock sd;
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(SETTINGS_FILE, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return;
  file.write(text.data(), text.size());
  file.close();
}

/** "Artist · 1998". */
std::string joined(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  return a + " · " + b;
}

Track trackFrom(JsonObjectConst m) {
  Track t;
  t.key = m["ratingKey"] | "";
  t.title = m["title"] | "";
  const char* trackArtist = m["originalTitle"] | "";
  t.artist = *trackArtist ? trackArtist : (m["grandparentTitle"] | "");
  t.album = m["parentTitle"] | "";
  t.albumArtist = m["grandparentTitle"] | "";
  t.albumKey = m["parentRatingKey"] | "";
  t.number = m["index"] | 0;
  t.thumb = m["parentThumb"] | (m["thumb"] | "");
  t.durationMs = m["duration"] | 0u;
  JsonObjectConst media = m["Media"][0];
  t.container = media["container"] | "";
  JsonObjectConst part = media["Part"][0];
  t.partKey = part["key"] | "";
  t.size = part["size"] | 0ull;
  return t;
}

}  // namespace

bool Track::playable() const { return !partKey.empty(); }  // what the player cannot decode, the server converts

bool Track::decodable() const {
  return container == "mp3" || container == "mp4" || container == "m4a" || container == "m4b";
}

std::string Track::fileName() const { return key + (container == "mp3" || !decodable() ? ".mp3" : ".m4a"); }

bool Track::converted() const { return dataSaver() || !decodable(); }

void begin() {
  std::string text;
  {
    SdIoMutex::Lock sd;
    FsFile file = SdMan.open(SETTINGS_FILE, O_RDONLY);
    if (file) {
      text.resize(file.fileSize());
      if (file.read(&text[0], text.size()) != static_cast<int>(text.size())) text.clear();
      file.close();
    }
  }
  JsonDocument doc;
  if (!text.empty()) deserializeJson(doc, text);
  bool fresh = false;
  {
    std::lock_guard<std::mutex> guard(lock);
    clientId = doc["clientId"] | "";
    accountToken = doc["token"] | "";
    account = doc["account"] | "";
    server = doc["server"] | "";
    serverUri = doc["serverUri"] | "";
    serverToken = doc["serverToken"] | "";
    dataSaving = doc["dataSaver"] | true;
    if (clientId.empty()) {
      // Stable for this reader: plex.tv lists it once under the account's devices.
      uint8_t mac[6] = {};
      esp_efuse_mac_get_default(mac);
      char made[32];
      snprintf(made, sizeof(made), "inxpro-%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
      clientId = made;
      fresh = true;
    }
  }
  if (fresh) save();
}

bool signedIn() {
  std::lock_guard<std::mutex> guard(lock);
  return !accountToken.empty();
}

bool hasServer() {
  std::lock_guard<std::mutex> guard(lock);
  return !serverUri.empty();
}

std::string serverName() {
  std::lock_guard<std::mutex> guard(lock);
  return server;
}

std::string accountName() {
  std::lock_guard<std::mutex> guard(lock);
  return account;
}

void signOut() {
  {
    std::lock_guard<std::mutex> guard(lock);
    accountToken.clear();
    account.clear();
    server.clear();
    serverUri.clear();
    serverToken.clear();
    musicSection.clear();
  }
  save();
}

bool startLink(Link& link, std::string& error) {
  JsonDocument doc;
  Response response;
  if (!request(HTTP_METHOD_POST, std::string(PLEX_TV) + "/api/v2/pins?strong=false", "", response, error)) return false;
  if (deserializeJson(doc, response.body) != DeserializationError::Ok) {
    error = "Unexpected reply from plex.tv";
    return false;
  }
  link.id = doc["id"] | 0ull;
  link.code = doc["code"] | "";
  if (link.id == 0 || link.code.empty()) {
    error = "plex.tv gave no code";
    return false;
  }
  return true;
}

LinkState checkLink(const Link& link, std::string& error) {
  JsonDocument doc;
  Response response;
  if (!request(HTTP_METHOD_GET, std::string(PLEX_TV) + "/api/v2/pins/" + std::to_string(link.id), "", response,
               error)) {
    return response.status == 404 ? LinkState::Expired : LinkState::Failed;
  }
  if (deserializeJson(doc, response.body) != DeserializationError::Ok) {
    error = "Unexpected reply from plex.tv";
    return LinkState::Failed;
  }
  const char* token = doc["authToken"] | "";
  if (!*token) return (doc["expiresIn"] | 1) <= 0 ? LinkState::Expired : LinkState::Waiting;
  {
    std::lock_guard<std::mutex> guard(lock);
    accountToken = token;
  }
  // The account's name, for the screen.
  JsonDocument user;
  std::string ignored;
  if (getJson(std::string(PLEX_TV) + "/api/v2/user", token, user, ignored)) {
    std::lock_guard<std::mutex> guard(lock);
    account = user["username"] | (user["title"] | "");
  }
  save();
  return LinkState::Linked;
}

bool findServer(std::string& error) {
  std::string token;
  {
    std::lock_guard<std::mutex> guard(lock);
    token = accountToken;
  }
  if (token.empty()) {
    error = "Not signed in";
    return false;
  }
  JsonDocument doc;
  if (!getJson(std::string(PLEX_TV) + "/api/v2/resources?includeHttps=1&includeRelay=1", token, doc, error)) {
    return false;
  }
  bool sawServer = false;
  // Owned servers first, then shared ones.
  for (const bool wantOwned : {true, false}) {
    for (JsonObjectConst r : doc.as<JsonArrayConst>()) {
      const std::string provides = r["provides"] | "";
      if (provides.find("server") == std::string::npos) continue;
      if ((r["owned"] | false) != wantOwned) continue;
      sawServer = true;
      const std::string name = r["name"] | "Plex";
      const std::string access = r["accessToken"] | token.c_str();
      // Its addresses: on the same network first, then over the internet, the relay last.
      for (const int pass : {0, 1, 2}) {
        for (JsonObjectConst c : r["connections"].as<JsonArrayConst>()) {
          const bool local = c["local"] | false;
          const bool relay = c["relay"] | false;
          if ((pass == 0 && !(local && !relay)) || (pass == 1 && (local || relay)) || (pass == 2 && !relay)) continue;
          const std::string uri = c["uri"] | "";
          if (uri.empty()) continue;
          Response probe;
          std::string why;
          if (!request(HTTP_METHOD_GET, uri + "/identity", access, probe, why, PROBE_TIMEOUT_MS)) {
            INX_SERIAL.printf("[PLEX] %s: %s\n", name.c_str(), why.c_str());
            continue;
          }
          INX_SERIAL.printf("[PLEX] server %s at %s%s\n", name.c_str(), local ? "a local address" : "a remote address",
                            relay ? " (relay)" : "");
          {
            std::lock_guard<std::mutex> guard(lock);
            server = name;
            serverUri = uri;
            serverToken = access;
            musicSection.clear();
          }
          save();
          return true;
        }
      }
    }
  }
  error = sawServer ? "The Plex server did not answer" : "No Plex server on this account";
  return false;
}

bool list(const Browse what, const int start, const int count, std::vector<Item>& out, int& total, std::string& error,
          const std::string& query) {
  out.clear();
  total = 0;
  std::string uri;
  std::string token;
  if (!serverAccess(uri, token, error)) return false;
  // Plex's "title=" filter matches titles containing the text, in any case.
  const std::string filter = query.empty() ? "" : "&title=" + encode(query);
  const std::string page =
      "X-Plex-Container-Start=" + std::to_string(start) + "&X-Plex-Container-Size=" + std::to_string(count) + filter;
  std::string url;
  if (what == Browse::Playlists) {
    url = uri + "/playlists?playlistType=audio&" + page;
  } else {
    std::string section;
    {
      std::lock_guard<std::mutex> guard(lock);
      section = musicSection;
    }
    if (section.empty()) {
      JsonDocument sections;
      if (!getJson(uri + "/library/sections", token, sections, error)) return false;
      for (JsonObjectConst d : sections["MediaContainer"]["Directory"].as<JsonArrayConst>()) {
        if (std::string(d["type"] | "") == "artist") {
          section = d["key"] | "";
          break;
        }
      }
      if (section.empty()) {
        error = "No music library on this server";
        return false;
      }
      std::lock_guard<std::mutex> guard(lock);
      musicSection = section;
    }
    url = uri + "/library/sections/" + section + "/all?type=" + (what == Browse::Albums ? "9" : "8") +
          "&sort=titleSort&" + page;
  }
  JsonDocument doc;
  if (!getJson(url, token, doc, error)) return false;
  JsonObjectConst container = doc["MediaContainer"];
  total = container["totalSize"] | (container["size"] | 0);
  for (JsonObjectConst m : container["Metadata"].as<JsonArrayConst>()) {
    Item item;
    item.key = m["ratingKey"] | "";
    item.title = m["title"] | "";
    item.thumb = m["thumb"] | (m["composite"] | "");
    item.durationMs = m["duration"] | 0u;
    if (what == Browse::Albums) {
      const int year = m["year"] | 0;
      item.subtitle = joined(m["parentTitle"] | "", year ? std::to_string(year) : "");
    } else if (what == Browse::Playlists) {
      item.subtitle = std::to_string(m["leafCount"] | 0) + " tracks";
    }
    out.push_back(std::move(item));
  }
  if (what == Browse::Playlists && !query.empty()) {
    // The playlist list may not take the filter: applied here too (there are few playlists).
    const auto lower = [](std::string t) {
      for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return t;
    };
    const std::string want = lower(query);
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const Item& i) { return lower(i.title).find(want) == std::string::npos; }),
              out.end());
    total = static_cast<int>(out.size());
  }
  return true;
}

bool albumsOf(const std::string& artistKey, std::vector<Item>& out, std::string& error) {
  out.clear();
  std::string uri;
  std::string token;
  if (!serverAccess(uri, token, error)) return false;
  JsonDocument doc;
  if (!getJson(uri + "/library/metadata/" + encode(artistKey) + "/children", token, doc, error)) return false;
  for (JsonObjectConst m : doc["MediaContainer"]["Metadata"].as<JsonArrayConst>()) {
    Item item;
    item.key = m["ratingKey"] | "";
    item.title = m["title"] | "";
    item.thumb = m["thumb"] | "";
    const int year = m["year"] | 0;
    item.subtitle = year ? std::to_string(year) : "";
    out.push_back(std::move(item));
  }
  return true;
}

bool tracksOf(const std::string& key, const bool playlist, std::vector<Track>& out, std::string& error) {
  out.clear();
  std::string uri;
  std::string token;
  if (!serverAccess(uri, token, error)) return false;
  JsonDocument doc;
  const std::string path =
      playlist ? "/playlists/" + encode(key) + "/items" : "/library/metadata/" + encode(key) + "/children";
  if (!getJson(uri + path, token, doc, error)) return false;
  for (JsonObjectConst m : doc["MediaContainer"]["Metadata"].as<JsonArrayConst>()) out.push_back(trackFrom(m));
  return true;
}

bool track(const std::string& key, Track& out, std::string& error) {
  std::string uri;
  std::string token;
  if (!serverAccess(uri, token, error)) return false;
  JsonDocument doc;
  if (!getJson(uri + "/library/metadata/" + encode(key), token, doc, error)) return false;
  JsonObjectConst m = doc["MediaContainer"]["Metadata"][0];
  if (m.isNull()) {
    error = "Track not found on the server";
    return false;
  }
  out = trackFrom(m);
  return true;
}

namespace {
/**
 * The server's converter, for a track: MP3 at about 64 kbit/s and 32 kHz (80-110 kbit/s as it
 * varies), which the reader's 16 kHz output does not lose anything of. Plex takes these limits
 * from a client profile it knows ("Chrome"); for a "Generic" client it ignored them. `offset`:
 * the start, in seconds, or "{offset}" for the player to fill in.
 */
std::string convertUrl(const Track& track, const std::string& offset) {
  static uint32_t sessions = 0;
  const std::string profile =
      "add-transcode-target(type=musicProfile&context=streaming&protocol=http&container=mp3&audioCodec=mp3)"
      "+add-limitation(scope=musicCodec&scopeName=mp3&type=upperBound&name=audio.bitrate&value=64)"
      "+add-limitation(scope=musicCodec&scopeName=mp3&type=upperBound&name=audio.samplingRate&value=32000)";
  std::lock_guard<std::mutex> guard(lock);
  return serverUri + "/music/:/transcode/universal/start.mp3?path=" + encode("/library/metadata/" + track.key) +
         "&mediaIndex=0&partIndex=0&protocol=http&directPlay=0&directStream=0&directStreamAudio=0" +
         "&maxAudioBitrate=64&offset=" + offset + "&session=inx-" + clientId + "-" + std::to_string(++sessions) +
         "&X-Plex-Platform=Chrome&X-Plex-Product=" + encode(PRODUCT) + "&X-Plex-Client-Identifier=" + encode(clientId) +
         "&X-Plex-Client-Profile-Extra=" + encode(profile) + "&X-Plex-Token=" + encode(serverToken);
}
}  // namespace

std::string streamUrl(const Track& track) {
  if (track.converted()) return convertUrl(track, "{offset}");
  std::lock_guard<std::mutex> guard(lock);
  return serverUri + track.partKey + "?X-Plex-Token=" + encode(serverToken);
}

std::string downloadUrl(const Track& track) {
  if (!track.decodable()) return convertUrl(track, "0");
  std::lock_guard<std::mutex> guard(lock);
  return serverUri + track.partKey + "?X-Plex-Token=" + encode(serverToken);
}

bool dataSaver() {
  std::lock_guard<std::mutex> guard(lock);
  return dataSaving;
}

void setDataSaver(const bool on) {
  {
    std::lock_guard<std::mutex> guard(lock);
    dataSaving = on;
  }
  save();
}

std::string pictureUrl(const std::string& thumb, const int size) {
  std::lock_guard<std::mutex> guard(lock);
  const std::string px = std::to_string(size);
  return serverUri + "/photo/:/transcode?width=" + px + "&height=" + px + "&minSize=1&upscale=1&format=jpeg" +
         "&url=" + encode(thumb) + "&X-Plex-Token=" + encode(serverToken);
}

bool fetchPicture(const std::string& thumb, const int size, const std::string& path, std::string& error) {
  if (!hasServer()) {
    error = "No Plex server yet";
    return false;
  }
  const std::string url = pictureUrl(thumb, size);
  SdIoMutex::Lock sd;
  SdMan.mkdir("/.system/cache");
  SdMan.mkdir("/.system/cache/plex");
  if (HttpDownloader::downloadToFile(url, path, "", "") != HttpDownloader::OK) {
    SdMan.remove(path.c_str());
    error = "Picture download failed";
    return false;
  }
  return true;
}

}  // namespace Plex

#endif  // INX_HAS_AUDIO_MODULE
