#pragma once

/**
 * @file IfLibraryActivity.h
 * @brief Games -> Stories: the interactive-fiction stories on the card (/games/if), to play one.
 */

#if INX_HAS_IF

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "activity/Activity.h"

class IfLibraryActivity final : public Activity {
 public:
  IfLibraryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onClose)
      : Activity("Stories", renderer, mappedInput), onClose(std::move(onClose)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;

  /** The folder the stories are kept in, and the story files it lists (Z-machine). */
  static constexpr const char* FOLDER = "/games/if";
  static bool isStoryFile(const std::string& name);

 private:
  struct Story {
    std::string file;   ///< name in FOLDER
    std::string title;  ///< the game's name (IfTitles), else from the file name
    std::string author;  ///< "" when unknown
  };
  /** What a background lookup found for a file: its title, or "" when IFDB does not know it. */
  struct Found {
    std::string file;
    std::string title;
    std::string author;
  };
  struct Target {
    int x, y, w, h;
    int index;  ///< into stories; -1 Previous, -2 Next, -3 Find stories
  };

  const std::function<void()> onClose;
  std::vector<Story> stories;
  std::vector<Target> targets;
  int first = 0;
  int rows = 1;
  bool updateRequired = true;

  // Titles not yet known are looked up on a worker (the file, then IFDB); taken in loop().
  std::shared_ptr<std::atomic<bool>> lookupDone;
  std::shared_ptr<std::vector<Found>> lookupFound;
  bool lookingUp = false;
  void startLookup(const std::vector<std::string>& files);
  void takeLookup();

  void scan();
  void render();
};

#endif  // INX_HAS_IF
