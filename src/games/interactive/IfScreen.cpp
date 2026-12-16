/**
 * @file IfScreen.cpp
 * @brief What a story shows and asks for, built from RemGlk's JSON updates (IfEngine).
 */
#include "IfScreen.h"

#if INX_HAS_IF

#include <ArduinoJson.h>

#include <cstring>

namespace {

IfScreen::Style styleOf(const char* name) {
  if (!name) return IfScreen::Style::Normal;
  if (!std::strcmp(name, "emphasized") || !std::strcmp(name, "note")) return IfScreen::Style::Emphasized;
  if (!std::strcmp(name, "header") || !std::strcmp(name, "subheader")) return IfScreen::Style::Header;
  if (!std::strcmp(name, "alert") || !std::strcmp(name, "blockquote")) return IfScreen::Style::Bold;
  if (!std::strcmp(name, "input")) return IfScreen::Style::Input;
  if (!std::strcmp(name, "preformatted")) return IfScreen::Style::Fixed;
  return IfScreen::Style::Normal;
}

/** A run list in either form RemGlk uses: [{"style":..,"text":..}, ...] or ["style", "text", ...]. */
void readRuns(JsonArrayConst content, IfScreen::Paragraph& out) {
  for (size_t i = 0; i < content.size(); ++i) {
    JsonVariantConst item = content[i];
    if (item.is<JsonObjectConst>()) {
      const char* text = item["text"] | "";
      if (*text) out.push_back({styleOf(item["style"] | "normal"), text});
    } else if (item.is<const char*>() && i + 1 < content.size()) {
      const char* text = content[i + 1] | "";
      if (*text) out.push_back({styleOf(item.as<const char*>()), text});
      ++i;
    }
  }
}

std::string toJson(JsonDocument& doc) {
  std::string out;
  serializeJson(doc, out);
  return out;
}

}  // namespace

bool IfScreen::apply(const std::string& json) {
  JsonDocument doc;
  if (deserializeJson(doc, json) != DeserializationError::Ok) return false;
  const char* type = doc["type"] | "";
  if (!std::strcmp(type, "error")) {
    fatal = doc["message"] | "The story stopped.";
    input = Input::None;
    ++changes;
    return true;
  }
  if (std::strcmp(type, "update") != 0) return false;
  generation = doc["gen"] | generation;

  // Windows (only when they change): the grid is the status line, the buffer the story.
  if (doc["windows"].is<JsonArrayConst>()) {
    gridWindow = -1;
    bufferWindow = -1;
    for (JsonObjectConst w : doc["windows"].as<JsonArrayConst>()) {
      const char* kind = w["type"] | "";
      if (!std::strcmp(kind, "grid") && gridWindow < 0) {
        gridWindow = w["id"] | -1;
        statusRows.assign(static_cast<size_t>(w["gridheight"] | 0), std::string());
      } else if (!std::strcmp(kind, "buffer") && bufferWindow < 0) {
        bufferWindow = w["id"] | -1;
      }
    }
  }

  firstNew = paragraphs.size();
  for (JsonObjectConst c : doc["content"].as<JsonArrayConst>()) {
    const int id = c["id"] | -1;
    const bool clear = c["clear"] | false;
    if (id == gridWindow) {
      if (clear) {
        for (std::string& row : statusRows) row.clear();
      }
      for (JsonObjectConst line : c["lines"].as<JsonArrayConst>()) {
        const int row = line["line"] | -1;
        if (row < 0) continue;
        if (static_cast<size_t>(row) >= statusRows.size()) statusRows.resize(row + 1);
        Paragraph runs;
        readRuns(line["content"].as<JsonArrayConst>(), runs);
        std::string text;
        for (const Run& r : runs) text += r.text;
        statusRows[row] = text;
      }
    } else if (id == bufferWindow) {
      if (clear) {
        paragraphs.clear();
        firstNew = 0;
      }
      for (JsonObjectConst para : c["text"].as<JsonArrayConst>()) {
        Paragraph runs;
        readRuns(para["content"].as<JsonArrayConst>(), runs);
        const bool append = para["append"] | false;
        if (append && !paragraphs.empty()) {
          for (Run& r : runs) paragraphs.back().push_back(std::move(r));
        } else {
          paragraphs.push_back(std::move(runs));
        }
      }
    }
  }
  if (paragraphs.size() > MAX_PARAGRAPHS) {
    const size_t drop = paragraphs.size() - MAX_PARAGRAPHS;
    paragraphs.erase(paragraphs.begin(), paragraphs.begin() + drop);
    firstNew = firstNew > drop ? firstNew - drop : 0;
  }

  // What it waits for now. A file prompt (save, restore) comes as specialinput.
  input = Input::None;
  inputWindow = -1;
  if (doc["specialinput"].is<JsonObjectConst>()) {
    const char* mode = doc["specialinput"]["filemode"] | "read";
    fileWrite = std::strcmp(mode, "read") != 0;
    input = Input::FilePrompt;
  } else {
    for (JsonObjectConst in : doc["input"].as<JsonArrayConst>()) {
      const char* kind = in["type"] | "";
      inputWindow = in["id"] | -1;
      input = !std::strcmp(kind, "char") ? Input::Char : Input::Line;
      if (inputWindow == bufferWindow) break;  // the story's prompt over any other
    }
  }
  ++changes;
  return true;
}

std::string IfScreen::lineEvent(const std::string& text) const {
  if (input != Input::Line) return "";
  JsonDocument doc;
  doc["type"] = "line";
  doc["gen"] = generation;
  doc["window"] = inputWindow;
  doc["value"] = text;
  return toJson(doc);
}

std::string IfScreen::charEvent(const std::string& key) const {
  if (input != Input::Char) return "";
  JsonDocument doc;
  doc["type"] = "char";
  doc["gen"] = generation;
  doc["window"] = inputWindow;
  doc["value"] = key;
  return toJson(doc);
}

std::string IfScreen::fileEvent(const std::string& name) const {
  if (input != Input::FilePrompt) return "";
  JsonDocument doc;
  doc["type"] = "specialresponse";
  doc["gen"] = generation;
  doc["response"] = "fileref_prompt";
  if (name.empty()) {
    doc["value"] = nullptr;  // cancelled
  } else {
    doc["value"] = name;
  }
  return toJson(doc);
}

std::string IfScreen::initEvent(const int columns, const int rows) {
  JsonDocument doc;
  doc["type"] = "init";
  doc["gen"] = 0;
  doc["metrics"]["width"] = columns;
  doc["metrics"]["height"] = rows;
  return toJson(doc);
}

#endif  // INX_HAS_IF
