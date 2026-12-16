/**
 * @file IfLibraryActivity.cpp
 * @brief Games -> Stories: the interactive-fiction stories on the card, to play one.
 */
#include "IfLibraryActivity.h"

#if INX_HAS_IF

#include <GfxRenderer.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cctype>

#include "abs/AbsWifi.h"
#include "abs/AbsWorker.h"
#include "activity/page/SubPage.h"
#include "games/interactive/IfTitles.h"
#include "games/interactive/IfdbClient.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

extern void onPlayStory(const std::string& path, const std::string& title);
extern void onGoToIfdb();

namespace {
constexpr int MARGIN = 20;
constexpr int GAP = 12;
constexpr int ROW_HEIGHT = 84;
constexpr int BUTTON_HEIGHT = 72;

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

/** "lost_pig-1.z8" -> "Lost pig 1". */
std::string titleFrom(const std::string& file) {
  std::string t = file.substr(0, file.find_last_of('.'));
  for (char& c : t) {
    if (c == '_' || c == '-') c = ' ';
  }
  if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
  return t;
}
}  // namespace

bool IfLibraryActivity::isStoryFile(const std::string& name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || name[0] == '.') return false;
  const std::string ext = lower(name.substr(dot + 1));
  return (ext.size() == 2 && ext[0] == 'z' && ext[1] >= '1' && ext[1] <= '8') || ext == "zblorb" || ext == "zlb";
}

void IfLibraryActivity::scan() {
  stories.clear();
  {
    SdIoMutex::Lock lock;
    SdMan.mkdir(FOLDER);
    FsFile dir = SdMan.open(FOLDER, O_RDONLY);
    if (!dir) return;
    FsFile entry;
    char name[128];
    while (entry.openNext(&dir, O_RDONLY)) {
      if (!entry.isDir()) {
        entry.getName(name, sizeof(name));
        if (isStoryFile(name)) stories.push_back({name, titleFrom(name), ""});
      }
      entry.close();
    }
    dir.close();
  }
  // The games' names where known; the rest are looked up (once: a miss is recorded too).
  const std::map<std::string, IfTitles::Entry> titles = IfTitles::load();
  std::vector<std::string> unknown;
  for (Story& s : stories) {
    const auto known = titles.find(s.file);
    if (known == titles.end()) {
      unknown.push_back(s.file);
    } else if (!known->second.title.empty()) {
      s.title = known->second.title;
      s.author = known->second.author;
    }
  }
  std::sort(stories.begin(), stories.end(),
            [](const Story& a, const Story& b) { return lower(a.title) < lower(b.title); });
  if (!unknown.empty() && !lookingUp) startLookup(unknown);
}

void IfLibraryActivity::startLookup(const std::vector<std::string>& files) {
  auto done = std::make_shared<std::atomic<bool>>(false);
  auto found = std::make_shared<std::vector<Found>>();
  // The worker keeps its own references and records each title itself: leaving the list while it
  // runs is safe, and loses nothing.
  if (!AbsWorker::post([files, done, found] {
        bool asked = false;  // Wi-Fi only once something needs IFDB
        std::string error;
        std::unique_ptr<AbsWifi::Use> wifi;
        for (const std::string& file : files) {
          IfTitles::Entry entry;
          std::vector<std::string> ifids;
          if (IfTitles::identify(std::string(FOLDER) + "/" + file, entry, ifids)) {
            IfTitles::record(file, entry.title, entry.author);
            found->push_back({file, entry.title, entry.author});
            continue;
          }
          if (ifids.empty()) {
            IfTitles::record(file, "", "");  // not a story IFDB could name
            found->push_back({file, "", ""});
            continue;
          }
          if (!asked) {
            asked = true;
            wifi.reset(new AbsWifi::Use(error));
          }
          if (!wifi->ok()) break;  // no network: try again next time
          bool reached = true;
          Ifdb::Game game;
          for (const std::string& ifid : ifids) {
            if (Ifdb::lookup(ifid, game, error)) break;
            if (!error.empty()) {
              reached = false;
              break;
            }
          }
          if (!reached) break;
          IfTitles::record(file, game.title, game.author);  // "" when IFDB does not know it: not asked again
          found->push_back({file, game.title, game.author});
        }
        done->store(true);
      })) {
    return;
  }
  lookupDone = done;
  lookupFound = found;
  lookingUp = true;
}

void IfLibraryActivity::takeLookup() {
  if (!lookingUp || !lookupDone->load()) return;
  lookingUp = false;
  for (const Found& f : *lookupFound) {
    INX_SERIAL.printf("[IF] title: %s -> %s\n", f.file.c_str(), f.title.empty() ? "(unknown)" : f.title.c_str());
  }
  if (!lookupFound->empty()) {
    const int keep = first;
    lookingUp = true;  // the rescan must not start another lookup for what this one could not reach
    scan();
    lookingUp = false;
    first = std::min(keep, std::max(0, static_cast<int>(stories.size()) - 1));
    updateRequired = true;
  }
}

void IfLibraryActivity::onEnter() {
  Activity::onEnter();
  scan();
  first = 0;
  updateRequired = true;
}

void IfLibraryActivity::onExit() {
  // A lookup still running carries on (it records each title as it finds it); not taken here.
  lookingUp = false;
  Activity::onExit();
}

void IfLibraryActivity::loop() {
  takeLookup();
  if (SubPage::closeInput(renderer, mappedInput, onClose)) return;
  if (mappedInput.hasTouch()) {
    float nx = 0.0f;
    float ny = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      const int x = static_cast<int>(nx * renderer.getScreenWidth());
      const int y = static_cast<int>(ny * renderer.getScreenHeight());
      for (const Target& t : targets) {
        if (x < t.x || x >= t.x + t.w || y < t.y || y >= t.y + t.h) continue;
        if (t.index >= 0) {
          const Story& s = stories[t.index];
          onPlayStory(std::string(FOLDER) + "/" + s.file, s.title);
          return;
        }
        if (t.index == -3) {
          onGoToIfdb();
          return;
        }
        if (t.index == -1) first = std::max(0, first - rows);
        if (t.index == -2 && first + rows < static_cast<int>(stories.size())) first += rows;
        updateRequired = true;
        break;
      }
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    first = std::max(0, first - rows);
    updateRequired = true;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Down) && first + rows < static_cast<int>(stories.size())) {
    first += rows;
    updateRequired = true;
  }
  if (updateRequired) {
    updateRequired = false;
    render();
  }
}

void IfLibraryActivity::render() {
  targets.clear();
  renderer.clearScreen();
  int y = SubPage::header(renderer, "Stories") + 16;
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  // Find stories (IFDB) at the top.
  renderer.rectangle.fill(MARGIN, y, inner, BUTTON_HEIGHT, true, true);
  const char* find = "Find stories (IFDB)";
  renderer.text.render(font, MARGIN + (inner - renderer.text.getWidth(font, find)) / 2,
                       y + (BUTTON_HEIGHT - renderer.text.getLineHeight(font)) / 2, find, false);
  targets.push_back({MARGIN, y, inner, BUTTON_HEIGHT, -3});
  y += BUTTON_HEIGHT + GAP;
  if (stories.empty()) {
    renderer.text.render(font, MARGIN, y, "No stories on the card yet.", true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(font) + GAP;
    renderer.text.render(smallFont, MARGIN, y, "Find one above, or put Z-machine stories (.z5, .z8) in /games/if.");
    renderer.displayBuffer();
    return;
  }
  const int pagerTop = renderer.getScreenHeight() - MARGIN - BUTTON_HEIGHT;
  rows = std::max(1, (pagerTop - GAP - y) / ROW_HEIGHT);
  const int count = static_cast<int>(stories.size());
  for (int i = first; i < count && i < first + rows; ++i) {
    const int rowY = y + (i - first) * ROW_HEIGHT;
    renderer.text.render(font, MARGIN, rowY + 10, renderer.text.truncate(font, stories[i].title.c_str(), inner).c_str(),
                         true, EpdFontFamily::BOLD);
    const std::string under = stories[i].author.empty() ? stories[i].file : stories[i].author + " · " + stories[i].file;
    renderer.text.render(smallFont, MARGIN, rowY + 14 + renderer.text.getLineHeight(font),
                         renderer.text.truncate(smallFont, under.c_str(), inner).c_str());
    renderer.line.render(0, rowY + ROW_HEIGHT - 1, width, rowY + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, rowY, width, ROW_HEIGHT, i});
  }
  const int pagerW = (inner - GAP) / 2;
  const auto pager = [&](const int x, const char* label, const int index) {
    renderer.rectangle.render(x, pagerTop, pagerW, BUTTON_HEIGHT, true, true);
    renderer.text.render(font, x + (pagerW - renderer.text.getWidth(font, label)) / 2,
                         pagerTop + (BUTTON_HEIGHT - renderer.text.getLineHeight(font)) / 2, label);
    targets.push_back({x, pagerTop, pagerW, BUTTON_HEIGHT, index});
  };
  if (first > 0) pager(MARGIN, "Previous", -1);
  if (first + rows < count) pager(MARGIN + pagerW + GAP, "Next", -2);
  renderer.displayBuffer();
}

#endif  // INX_HAS_IF
