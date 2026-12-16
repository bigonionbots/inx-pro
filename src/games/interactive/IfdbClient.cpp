/**
 * @file IfdbClient.cpp
 * @brief The Interactive Fiction Database (ifdb.org): search, details, and downloading a story.
 */
#include "IfdbClient.h"

#if INX_HAS_IF

#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <ZipFile.h>

#include <cctype>
#include <cmath>
#include <cstring>

#include "activity/settings/IfLibraryActivity.h"
#include "network/HttpDownloader.h"
#include "util/SdIoMutex.h"

namespace Ifdb {
namespace {

constexpr const char* BASE = "https://ifdb.org";
constexpr const char* FORMAT_FILTER = "format:*z-code*";

std::string urlEncode(const std::string& text) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '*' || c == ':') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('+');
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    }
  }
  return out;
}

bool get(const std::string& url, JsonDocument& doc, std::string& error) {
  std::string body;
  if (!HttpDownloader::fetchUrl(url, body, "", "")) {
    error = "Could not reach ifdb.org";
    return false;
  }
  if (deserializeJson(doc, body) != DeserializationError::Ok) {
    error = "Unexpected reply from ifdb.org";
    return false;
  }
  if (doc["error"].is<const char*>()) {
    error = doc["error"].as<std::string>();
    return false;
  }
  return true;
}

/** "<i>Rain</i> falls.<br>It&#39;s late.<p>Run." -> "Rain falls.\nIt's late.\nRun." */
std::string plainText(const std::string& html) {
  std::string out;
  for (size_t i = 0; i < html.size();) {
    if (html[i] == '<') {
      const size_t end = html.find('>', i);
      if (end == std::string::npos) break;
      std::string tag = html.substr(i + 1, end - i - 1);
      for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (tag.rfind("br", 0) == 0 || tag == "p" || tag == "/p" || tag.rfind("p ", 0) == 0 || tag == "li") {
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
      }
      i = end + 1;
      continue;
    }
    if (html[i] == '&') {
      const size_t end = html.find(';', i);
      if (end != std::string::npos && end - i <= 8) {
        const std::string entity = html.substr(i + 1, end - i - 1);
        std::string text;
        if (entity == "amp") text = "&";
        if (entity == "lt") text = "<";
        if (entity == "gt") text = ">";
        if (entity == "quot") text = "\"";
        if (entity == "apos" || entity == "#39") text = "'";
        if (entity == "nbsp") text = " ";
        if (entity == "mdash" || entity == "#8212") text = "\xE2\x80\x94";
        if (entity == "ndash" || entity == "#8211") text = "\xE2\x80\x93";
        if (entity == "hellip" || entity == "#8230") text = "\xE2\x80\xA6";
        if (!text.empty()) {
          out += text;
          i = end + 1;
          continue;
        }
      }
    }
    out.push_back(html[i] == '\r' ? ' ' : html[i]);
    ++i;
  }
  return out;
}

void readGame(JsonObjectConst g, Game& game) {
  game.tuid = g["tuid"] | "";
  game.title = g["title"] | "";
  game.author = g["author"] | "";
  const char* published = g["published"]["machine"] | "";
  game.year = std::strlen(published) >= 4 ? std::string(published, 4) : "";
  game.rating = g["starRating"] | 0.0f;
  game.ratings = g["numRatings"] | 0;
  game.minutes = g["playTimeInMinutes"] | 0;
}

bool playable(const std::string& format) { return format == "zcode" || format == "blorb/zcode"; }

std::string fileNameOf(const std::string& url) {
  std::string name = url.substr(url.find_last_of('/') + 1);
  name = name.substr(0, name.find_first_of("?#"));
  std::string safe;
  for (const char c : name) {
    safe.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' ? c : '_');
  }
  return safe;
}

}  // namespace

bool search(const std::string& query, const Sort sort, const bool shortOnly, const int page, std::vector<Game>& out,
            std::string& error) {
  out.clear();
  std::string terms = FORMAT_FILTER;
  terms += " downloadable:yes";
  if (shortOnly) terms += " playtime:-1h";
  if (sort == Sort::TopRated && query.empty()) terms += " #ratings:10-";  // a few ratings, not one 5-star
  if (!query.empty()) terms = query + " " + terms;
  const char* order = sort == Sort::TopRated    ? "ratu"
                      : sort == Sort::MostRated ? "rcu"
                      : sort == Sort::Newest    ? "new"
                                                : "rand";
  std::string url = std::string(BASE) + "/search?json&game&searchfor=" + urlEncode(terms) + "&sortby=" + order;
  if (page > 1) url += "&pg=" + std::to_string(page);
  JsonDocument doc;
  if (!get(url, doc, error)) return false;
  for (JsonObjectConst g : doc["games"].as<JsonArrayConst>()) {
    Game game;
    readGame(g, game);
    if (!game.tuid.empty()) out.push_back(std::move(game));
  }
  return true;
}

bool lookup(const std::string& ifid, Game& game, std::string& error) {
  game = Game{};
  error.clear();
  std::string body;
  if (!HttpDownloader::fetchUrl(std::string(BASE) + "/viewgame?json&ifid=" + urlEncode(ifid), body, "", "")) {
    error = "Could not reach ifdb.org";
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, body) != DeserializationError::Ok) {
    error = "Unexpected reply from ifdb.org";
    return false;
  }
  if (doc["errorCode"].is<const char*>()) {
    if (std::strcmp(doc["errorCode"] | "", "notFound") != 0) error = doc["errorMessage"] | "ifdb.org error";
    return false;
  }
  JsonObjectConst bib = doc["bibliographic"];
  game.title = bib["title"] | "";
  game.author = bib["author"] | "";
  return !game.title.empty();
}

bool details(const std::string& tuid, Details& out, std::string& error) {
  out = Details{};
  JsonDocument doc;
  if (!get(std::string(BASE) + "/viewgame?json&id=" + urlEncode(tuid), doc, error)) return false;
  JsonObjectConst bib = doc["bibliographic"];
  JsonObjectConst info = doc["ifdb"];
  out.game.tuid = tuid;
  out.game.title = bib["title"] | "";
  out.game.author = bib["author"] | "";
  const char* first = bib["firstpublished"] | "";
  out.game.year = std::strlen(first) >= 4 ? std::string(first, 4) : "";
  out.game.rating = info["starRating"] | 0.0f;
  out.game.ratings = info["ratingCountTot"] | 0;
  out.game.minutes = info["playTimeInMinutes"] | 0;
  out.genre = bib["genre"] | "";
  out.description = plainText(bib["description"] | "");
  for (JsonObjectConst tag : info["tags"].as<JsonArrayConst>()) {
    if (out.tags.size() >= 12) break;
    out.tags.push_back(tag["name"] | "");
  }
  for (JsonObjectConst link : info["downloads"]["links"].as<JsonArrayConst>()) {
    const std::string format = link["format"] | "";
    const bool isGame = link["isGame"] | false;
    Download d{link["url"] | "", link["title"] | "", format};
    if (d.url.empty()) continue;
    if (playable(format)) {
      out.downloads.push_back(std::move(d));
    } else if (isGame && format == "zip") {
      out.downloads.push_back(std::move(d));  // an archive: checked for a story once fetched
    } else if (isGame) {
      out.otherFormats = true;
    }
  }
  return true;
}

bool fetch(const Download& download, std::string& storyPath, std::string& error) {
  const std::string folder = IfLibraryActivity::FOLDER;
  const std::string name = fileNameOf(download.url);
  if (name.empty()) {
    error = "That download has no file name";
    return false;
  }
  SdIoMutex::Lock lock;  // HttpDownloader and the zip reader write the card
  SdMan.mkdir(folder.c_str());
  const bool archive = download.format == "zip" || name.size() > 4 && name.substr(name.size() - 4) == ".zip";
  const std::string target = folder + "/" + (archive ? ".download.zip" : name);
  if (HttpDownloader::downloadToFile(download.url, target, "", "") != HttpDownloader::OK) {
    error = "The download failed";
    return false;
  }
  if (!archive) {
    if (!IfLibraryActivity::isStoryFile(name)) {
      SdMan.remove(target.c_str());
      error = "That file is not a Z-machine story";
      return false;
    }
    storyPath = target;
    return true;
  }
  // An archive: keep its story files, by their own names, and drop the rest.
  ZipFile zip(target);
  storyPath.clear();
  if (zip.open() && zip.loadAllFileStatSlims()) {
    for (size_t i = 0; i < zip.entryCount(); ++i) {
      const char* entry = zip.fileNameAt(i);
      if (!entry) continue;
      const std::string entryName = std::string(entry).substr(std::string(entry).find_last_of('/') + 1);
      if (!IfLibraryActivity::isStoryFile(entryName)) continue;
      const std::string out = folder + "/" + fileNameOf(entryName);
      FsFile file;
      if (!SdMan.openFileForWrite("IFDB", out.c_str(), file)) continue;
      const bool ok = zip.readFileToStream(entry, file, 4096);
      file.close();
      if (ok && storyPath.empty()) storyPath = out;
      if (!ok) SdMan.remove(out.c_str());
    }
    zip.close();
  }
  SdMan.remove(target.c_str());
  if (storyPath.empty()) {
    error = "No Z-machine story in that archive";
    return false;
  }
  return true;
}

}  // namespace Ifdb

#endif  // INX_HAS_IF
