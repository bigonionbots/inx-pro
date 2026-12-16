/**
 * @file IfdbActivity.cpp
 * @brief Games -> Stories -> Find stories: the Interactive Fiction Database on the reader.
 */
#include "IfdbActivity.h"

#if INX_HAS_IF

#include <GfxRenderer.h>

#include <algorithm>
#include <cstdio>

#include "abs/AbsWifi.h"
#include "abs/AbsWorker.h"
#include "activity/page/SubPage.h"
#include "activity/util/KeyboardEntryActivity.h"
#include "games/interactive/IfTitles.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"

extern void onPlayStory(const std::string& path, const std::string& title);

namespace {

constexpr int MARGIN = 20;
constexpr int GAP = 12;
constexpr int BUTTON_HEIGHT = 72;
constexpr int ROW_HEIGHT = 92;

struct ListEntry {
  const char* label;
  const char* subtitle;
  Ifdb::Sort sort;
  bool shortOnly;
};
constexpr ListEntry LISTS[] = {
    {"Top rated", "The best-loved Z-machine stories", Ifdb::Sort::TopRated, false},
    {"Most rated", "The most played and discussed", Ifdb::Sort::MostRated, false},
    {"Newest", "Recently released", Ifdb::Sort::Newest, false},
    {"Short", "Under an hour, highest rated first", Ifdb::Sort::TopRated, true},
    {"Surprise me", "A random selection", Ifdb::Sort::Random, false},
};
constexpr int LIST_COUNT = static_cast<int>(sizeof(LISTS) / sizeof(LISTS[0]));

/** "4.5 stars (436)" / "not rated yet". */
std::string ratingText(const Ifdb::Game& g) {
  if (g.ratings <= 0) return "not rated yet";
  char text[48];
  snprintf(text, sizeof(text), "%.1f stars (%d)", static_cast<double>(g.rating), g.ratings);
  return text;
}

std::string playTime(const int minutes) {
  if (minutes <= 0) return "";
  if (minutes < 60) return std::to_string(minutes) + " min";
  return std::to_string(minutes / 60) + " h" + (minutes % 60 ? " " + std::to_string(minutes % 60) + " min" : "");
}

}  // namespace

void IfdbActivity::onEnter() {
  Activity::onEnter();
  view = View::Lists;
  updateRequired = true;
}

void IfdbActivity::onExit() {
  if (keyboard) {
    keyboard->onExit();
    keyboard.reset();
  }
}

void IfdbActivity::runSearch(const bool append) {
  if (busy.load()) return;
  busy.store(true);
  jobDone.store(false);
  busyText = append ? "Loading more..." : "Searching IFDB...";
  jobAppend = append;
  jobNext = View::Results;
  message.clear();
  const std::string q = query;
  const Ifdb::Sort s = sort;
  const bool shortList = shortOnly;
  const int p = page;
  const bool posted = AbsWorker::post([this, q, s, shortList, p] {
    jobError.clear();
    AbsWifi::Use wifi(jobError);
    if (wifi.ok()) Ifdb::search(q, s, shortList, p, jobGames, jobError);
    jobDone.store(true);
  });
  if (!posted) {
    busy.store(false);
    message = "Busy: try again";
  }
  updateRequired = true;
}

void IfdbActivity::openGame(const int index) {
  if (busy.load() || index < 0 || index >= static_cast<int>(games.size())) return;
  busy.store(true);
  jobDone.store(false);
  busyText = "Loading " + games[index].title + "...";
  jobNext = View::Details;
  message.clear();
  const std::string tuid = games[index].tuid;
  if (!AbsWorker::post([this, tuid] {
        jobError.clear();
        AbsWifi::Use wifi(jobError);
        if (wifi.ok()) Ifdb::details(tuid, jobDetails, jobError);
        jobDone.store(true);
      })) {
    busy.store(false);
    message = "Busy: try again";
  }
  updateRequired = true;
}

void IfdbActivity::download(const int index) {
  if (busy.load() || index < 0 || index >= static_cast<int>(details.downloads.size())) return;
  busy.store(true);
  jobDone.store(false);
  busyText = "Downloading " + details.downloads[index].title + "...";
  jobNext = View::Downloaded;
  message.clear();
  const Ifdb::Download d = details.downloads[index];
  if (!AbsWorker::post([this, d] {
        jobError.clear();
        jobStory.clear();
        AbsWifi::Use wifi(jobError);
        if (wifi.ok()) Ifdb::fetch(d, jobStory, jobError);
        jobDone.store(true);
      })) {
    busy.store(false);
    message = "Busy: try again";
  }
  updateRequired = true;
}

void IfdbActivity::loop() {
  if (keyboard) {
    keyboard->loop();
    if (keyboardClosed) {
      keyboard->onExit();
      keyboard.reset();
      keyboardClosed = false;
      if (!keyboardText.empty()) {
        query = keyboardText;
        sort = Ifdb::Sort::TopRated;
        shortOnly = false;
        listTitle = "\"" + query + "\"";
        page = 1;
        runSearch(false);
      }
      updateRequired = true;
    }
    return;
  }

  // A job finished: take what it brought.
  if (busy.load() && jobDone.load()) {
    busy.store(false);
    if (!jobError.empty()) {
      message = jobError;
    } else if (jobNext == View::Results) {
      if (jobAppend) {
        games.insert(games.end(), jobGames.begin(), jobGames.end());
      } else {
        games = std::move(jobGames);
        firstRow = 0;
      }
      jobGames.clear();
      view = View::Results;
      if (games.empty()) message = "Nothing found";
    } else if (jobNext == View::Details) {
      details = std::move(jobDetails);
      detailLine = 0;
      view = View::Details;
    } else if (jobNext == View::Downloaded) {
      storyPath = jobStory;
      view = View::Downloaded;
      // The Stories list shows the game's name, not its file's.
      if (!storyPath.empty())
        IfTitles::record(storyPath.substr(storyPath.find_last_of('/') + 1), details.game.title, details.game.author);
    }
    updateRequired = true;
  }

  if (SubPage::closeInput(renderer, mappedInput, [this] { run(Action::Back, 0); })) return;
  if (mappedInput.hasTouch() && !busy.load()) {
    float nx = 0.0f;
    float ny = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      const int x = static_cast<int>(nx * renderer.getScreenWidth());
      const int y = static_cast<int>(ny * renderer.getScreenHeight());
      for (const Target& t : targets) {
        if (x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h) {
          run(t.action, t.index);
          break;
        }
      }
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) run(Action::PageUp, 0);
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) run(Action::PageDown, 0);
  if (updateRequired) {
    updateRequired = false;
    render();
  }
}

void IfdbActivity::run(const Action action, const int index) {
  switch (action) {
    case Action::List:
      if (index >= 0 && index < LIST_COUNT) {
        query.clear();
        sort = LISTS[index].sort;
        shortOnly = LISTS[index].shortOnly;
        listTitle = LISTS[index].label;
        page = 1;
        runSearch(false);
      }
      return;
    case Action::Search:
      keyboardText.clear();
      keyboard.reset(new KeyboardEntryActivity(
          renderer, mappedInput, "Search IFDB", query, 10, 80, false,
          [this](const std::string& text) {
            keyboardText = text;
            keyboardClosed = true;
          },
          [this] { keyboardClosed = true; }));
      keyboard->onEnter();
      return;
    case Action::OpenGame:
      openGame(index);
      return;
    case Action::Download:
      download(index);
      return;
    case Action::Play:
      if (!storyPath.empty()) onPlayStory(storyPath, details.game.title);
      return;
    case Action::MoreResults:
      ++page;
      runSearch(true);
      return;
    case Action::PageUp:
      if (view == View::Results) firstRow = std::max(0, firstRow - rowsShown);
      if (view == View::Details) detailLine = std::max(0, detailLine - detailLines);
      break;
    case Action::PageDown:
      if (view == View::Results && firstRow + rowsShown < static_cast<int>(games.size())) firstRow += rowsShown;
      if (view == View::Details) detailLine += detailLines;
      break;
    case Action::Back:
      if (busy.load()) return;  // a job cannot be stopped part-way
      message.clear();
      if (view == View::Lists) {
        onClose();
        return;
      }
      view = view == View::Details ? View::Results : view == View::Downloaded ? View::Details : View::Lists;
      break;
  }
  updateRequired = true;
}

void IfdbActivity::button(const int x, const int y, const int w, const int h, const char* label, const Action action,
                          const int index, const bool filled) {
  if (filled) {
    renderer.rectangle.fill(x, y, w, h, true, true);
  } else {
    renderer.rectangle.render(x, y, w, h, true, true);
  }
  const int font = systemFontId();
  const std::string text = renderer.text.truncate(font, label, w - 16);
  renderer.text.render(font, x + (w - renderer.text.getWidth(font, text.c_str())) / 2,
                       y + (h - renderer.text.getLineHeight(font)) / 2, text.c_str(), !filled);
  targets.push_back({x, y, w, h, action, index});
}

int IfdbActivity::paragraph(const int font, const int x, int y, const int width, const std::string& text,
                            const int maxBottom) {
  const int lineH = renderer.text.getLineHeight(font);
  std::string line;
  const auto flush = [&] {
    if (y + lineH <= maxBottom) renderer.text.render(font, x, y, line.c_str());
    y += lineH;
    line.clear();
  };
  for (size_t at = 0; at <= text.size();) {
    const size_t space = text.find(' ', at);
    const std::string word = text.substr(at, space == std::string::npos ? std::string::npos : space - at);
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (!line.empty() && renderer.text.getWidth(font, candidate.c_str()) > width) {
      flush();
      line = word;
    } else {
      line = candidate;
    }
    if (space == std::string::npos) break;
    at = space + 1;
  }
  if (!line.empty()) flush();
  return y;
}

void IfdbActivity::render() {
  targets.clear();
  renderer.clearScreen();
  const char* title = view == View::Lists ? "Find stories" : view == View::Results ? "IFDB" : "Story";
  int y = SubPage::header(renderer, title) + 16;
  if (busy.load()) {
    renderer.text.render(systemFontId(), MARGIN, y, busyText.c_str(), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }
  if (!message.empty()) {
    renderer.text.render(
        systemFontIdForPointSize(12), MARGIN, y,
        renderer.text.truncate(systemFontIdForPointSize(12), message.c_str(), renderer.getScreenWidth() - 2 * MARGIN)
            .c_str(),
        true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(systemFontIdForPointSize(12)) + GAP;
  }
  switch (view) {
    case View::Lists:
      renderLists(y);
      break;
    case View::Results:
      renderResults(y);
      break;
    case View::Details:
      renderDetails(y);
      break;
    case View::Downloaded:
      renderDownloaded(y);
      break;
  }
  renderer.displayBuffer();
}

void IfdbActivity::renderLists(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  button(MARGIN, y, inner, BUTTON_HEIGHT, "Search IFDB...", Action::Search, 0, true);
  y += BUTTON_HEIGHT + 2 * GAP;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  for (int i = 0; i < LIST_COUNT; ++i) {
    renderer.text.render(font, MARGIN, y + 14, LISTS[i].label, true, EpdFontFamily::BOLD);
    renderer.text.render(smallFont, MARGIN, y + 20 + renderer.text.getLineHeight(font), LISTS[i].subtitle);
    renderer.line.render(0, y + ROW_HEIGHT - 1, width, y + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, y, width, ROW_HEIGHT, Action::List, i});
    y += ROW_HEIGHT;
  }
  y += GAP;
  paragraph(smallFont, MARGIN, y, inner,
            "Stories from the Interactive Fiction Database (ifdb.org) that have a Z-machine file, downloaded "
            "from the IF Archive into /games/if.",
            renderer.getScreenHeight());
}

void IfdbActivity::renderResults(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  renderer.text.render(systemFontIdForPointSize(12), MARGIN, y, listTitle.c_str(), true, EpdFontFamily::BOLD);
  y += renderer.text.getLineHeight(systemFontIdForPointSize(12)) + 6;
  const int pagerTop = renderer.getScreenHeight() - MARGIN - BUTTON_HEIGHT;
  rowsShown = std::max(1, (pagerTop - GAP - y) / ROW_HEIGHT);
  const int count = static_cast<int>(games.size());
  for (int i = firstRow; i < count && i < firstRow + rowsShown; ++i) {
    const Ifdb::Game& g = games[i];
    const int rowY = y + (i - firstRow) * ROW_HEIGHT;
    renderer.text.render(font, MARGIN, rowY + 8, renderer.text.truncate(font, g.title.c_str(), inner).c_str(), true,
                         EpdFontFamily::BOLD);
    std::string meta = g.author;
    if (!g.year.empty()) meta += " (" + g.year + ")";
    renderer.text.render(smallFont, MARGIN, rowY + 12 + renderer.text.getLineHeight(font),
                         renderer.text.truncate(smallFont, meta.c_str(), inner).c_str());
    std::string second = ratingText(g);
    const std::string time = playTime(g.minutes);
    if (!time.empty()) second += "  -  " + time;
    renderer.text.render(smallFont, MARGIN,
                         rowY + 14 + renderer.text.getLineHeight(font) + renderer.text.getLineHeight(smallFont),
                         second.c_str());
    renderer.line.render(0, rowY + ROW_HEIGHT - 1, width, rowY + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, rowY, width, ROW_HEIGHT, Action::OpenGame, i});
  }
  const int pagerW = (inner - 2 * GAP) / 3;
  if (firstRow > 0) button(MARGIN, pagerTop, pagerW, BUTTON_HEIGHT, "Previous", Action::PageUp);
  if (firstRow + rowsShown < count) {
    button(MARGIN + pagerW + GAP, pagerTop, pagerW, BUTTON_HEIGHT, "Next", Action::PageDown);
  } else if (count > 0 && count % 100 == 0) {
    button(MARGIN + pagerW + GAP, pagerTop, pagerW, BUTTON_HEIGHT, "More", Action::MoreResults);  // IFDB pages
  }
}

void IfdbActivity::renderDetails(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  const Ifdb::Game& g = details.game;
  y = paragraph(systemFontIdForPointSize(16), MARGIN, y, inner, g.title, renderer.getScreenHeight());
  std::string meta = g.author;
  if (!g.year.empty()) meta += ", " + g.year;
  y = paragraph(font, MARGIN, y + 2, inner, meta, renderer.getScreenHeight());
  std::string facts = ratingText(g);
  const std::string time = playTime(g.minutes);
  if (!time.empty()) facts += "  -  " + time;
  if (!details.genre.empty()) facts += "  -  " + details.genre;
  y = paragraph(smallFont, MARGIN, y + 4, inner, facts, renderer.getScreenHeight()) + GAP;

  // Downloads at the bottom; the description pages in between.
  const int nDownloads = std::min<int>(3, static_cast<int>(details.downloads.size()));
  const int buttonsTop = renderer.getScreenHeight() - MARGIN - std::max(1, nDownloads) * (BUTTON_HEIGHT + GAP);
  if (details.downloads.empty()) {
    paragraph(smallFont, MARGIN, buttonsTop, inner,
              details.otherFormats ? "Its files are for other systems (Glulx, TADS, ...): not playable here yet."
                                   : "No downloadable Z-machine file.",
              renderer.getScreenHeight());
  }
  for (int i = 0; i < nDownloads; ++i) {
    const std::string label = "Download " + details.downloads[i].title;
    button(MARGIN, buttonsTop + i * (BUTTON_HEIGHT + GAP), inner, BUTTON_HEIGHT, label.c_str(), Action::Download, i,
           i == 0);
  }

  // The description, wrapped, from detailLine; tags after it.
  std::string text = details.description;
  if (!details.tags.empty()) {
    text += "\nTags: ";
    for (size_t i = 0; i < details.tags.size(); ++i) text += (i ? ", " : "") + details.tags[i];
  }
  const int bodyFont = systemFontIdForPointSize(12);
  const int lineH = renderer.text.getLineHeight(bodyFont);
  const int bottom = buttonsTop - GAP;
  // Wrap everything once, then show the page from detailLine.
  std::vector<std::string> lines;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t nl = text.find('\n', start);
    const std::string para = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    std::string line;
    for (size_t at = 0; at <= para.size();) {
      const size_t space = para.find(' ', at);
      const std::string word = para.substr(at, space == std::string::npos ? std::string::npos : space - at);
      const std::string candidate = line.empty() ? word : line + " " + word;
      if (!line.empty() && renderer.text.getWidth(bodyFont, candidate.c_str()) > inner) {
        lines.push_back(line);
        line = word;
      } else {
        line = candidate;
      }
      if (space == std::string::npos) break;
      at = space + 1;
    }
    lines.push_back(line);
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
  // A description longer than the space gives up a strip to Up and More (they had covered text).
  constexpr int PAGER_H = 44;
  detailLines = std::max(1, (bottom - y) / lineH);
  const bool paging = static_cast<int>(lines.size()) > detailLines;
  if (paging) detailLines = std::max(1, (bottom - PAGER_H - GAP - y) / lineH);
  detailLine = std::min(detailLine, std::max(0, static_cast<int>(lines.size()) - detailLines));
  for (int i = detailLine; i < static_cast<int>(lines.size()) && i < detailLine + detailLines; ++i) {
    renderer.text.render(bodyFont, MARGIN, y, lines[i].c_str());
    y += lineH;
  }
  if (paging) {
    const int pagerY = bottom - PAGER_H;
    if (detailLine > 0) button(MARGIN, pagerY, 120, PAGER_H, "Up", Action::PageUp, 0);
    if (detailLine + detailLines < static_cast<int>(lines.size())) {
      button(width - MARGIN - 120, pagerY, 120, PAGER_H, "More", Action::PageDown, 0);
    }
  }
}

void IfdbActivity::renderDownloaded(int y) {
  const int inner = renderer.getScreenWidth() - 2 * MARGIN;
  const int font = systemFontId();
  y = paragraph(font, MARGIN, y, inner, details.game.title + " is on the card.", renderer.getScreenHeight()) + GAP;
  paragraph(systemFontIdForPointSize(10), MARGIN, y, inner, storyPath, renderer.getScreenHeight());
  y += 40;
  button(MARGIN, y, inner, BUTTON_HEIGHT, "Play now", Action::Play, 0, true);
  y += BUTTON_HEIGHT + GAP;
  button(MARGIN, y, inner, BUTTON_HEIGHT, "Back to the story", Action::Back, 0);
}

#endif  // INX_HAS_IF
