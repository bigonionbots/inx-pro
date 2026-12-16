#pragma once

/**
 * @file IfdbActivity.h
 * @brief Games -> Stories -> Find stories: browse and search the Interactive Fiction Database,
 *        read about a game, and download its Z-machine story to the card.
 */

#if INX_HAS_IF

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "activity/Activity.h"
#include "games/interactive/IfdbClient.h"

class IfdbActivity final : public Activity {
 public:
  IfdbActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onClose)
      : Activity("Find stories", renderer, mappedInput), onClose(std::move(onClose)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return busy.load(); }

 private:
  enum class View : uint8_t { Lists, Results, Details, Downloaded };
  enum class Action : uint8_t {
    List,      ///< index: a Lists entry
    Search,    ///< the keyboard
    OpenGame,  ///< index into games
    Download,  ///< index into details.downloads
    Play,      ///< the downloaded story
    PageUp,
    PageDown,
    MoreResults,  ///< the next page from IFDB
    Back,
  };
  struct Target {
    int x, y, w, h;
    Action action;
    int index;
  };

  const std::function<void()> onClose;
  View view = View::Lists;
  std::vector<Target> targets;
  bool updateRequired = true;

  // The current list: which one, and what came back.
  std::string query;
  Ifdb::Sort sort = Ifdb::Sort::TopRated;
  bool shortOnly = false;
  std::string listTitle;
  int page = 1;
  std::vector<Ifdb::Game> games;
  int firstRow = 0;
  int rowsShown = 1;
  Ifdb::Details details;
  int detailLine = 0;  ///< first description line on the page
  int detailLines = 1;
  std::string storyPath;  ///< the last download

  // A job on the worker: busy while it runs; its result is taken in loop().
  std::atomic<bool> busy{false};
  std::atomic<bool> jobDone{false};
  std::string busyText;
  std::string jobError;
  std::vector<Ifdb::Game> jobGames;
  Ifdb::Details jobDetails;
  std::string jobStory;
  View jobNext = View::Lists;
  bool jobAppend = false;
  std::string message;  ///< an error to show, or ""

  std::unique_ptr<Activity> keyboard;
  bool keyboardClosed = false;
  std::string keyboardText;

  void runSearch(bool append);
  void openGame(int index);
  void download(int index);
  void run(Action action, int index);
  void render();
  void renderLists(int y);
  void renderResults(int y);
  void renderDetails(int y);
  void renderDownloaded(int y);
  void button(int x, int y, int w, int h, const char* label, Action action, int index = 0, bool filled = false);
  int paragraph(int font, int x, int y, int width, const std::string& text, int maxBottom);
};

#endif  // INX_HAS_IF
