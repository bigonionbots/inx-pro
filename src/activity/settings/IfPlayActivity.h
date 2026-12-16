#pragma once

/**
 * @file IfPlayActivity.h
 * @brief Playing an interactive-fiction story (Games -> Stories): the story text, the status line,
 *        and a command made by tapping words, quick buttons, the compass or the keyboard.
 */

#if INX_HAS_IF

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "activity/Activity.h"
#include "games/interactive/IfEngine.h"
#include "games/interactive/IfScreen.h"

/**
 * The story runs on IfEngine; this draws what it says (IfScreen) and sends the player's input.
 * - The story fills the screen above the command area, page by page: a new turn opens at its first
 *   paragraph, and Up/Down (or the arrows) page through the text.
 * - A command is built by tapping words in the story, the quick buttons (look, inventory, ...), the
 *   compass, or typed on the keyboard; Send sends it.
 * - The story's own save is restored when it opens (when there is one), and Back saves it, then
 *   restarts the reader into the Stories list (an engine cannot be stopped and its memory freed).
 * - The game's own SAVE and RESTORE ask for a name on the keyboard.
 */
class IfPlayActivity final : public Activity {
 public:
  /** `storyPath` on the card, e.g. "/games/if/advent.z5"; `title` for the header. */
  IfPlayActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string storyPath, std::string title,
                 std::function<void()> onClose)
      : Activity("Story", renderer, mappedInput),
        storyPath(std::move(storyPath)),
        title(std::move(title)),
        onClose(std::move(onClose)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return phase == Phase::Leaving; }
  /** No system swipes: a stray one (the panel reports phantom edge touches) left the story unsaved. */
  bool allowGlobalGestures() override { return false; }

 private:
  enum class Action : uint8_t {
    Word,      ///< index into words: add it to the command
    Quick,     ///< index into the quick commands: send it
    Compass,   ///< index into the compass: send the direction
    Keyboard,  ///< type the command
    Erase,     ///< take the last word off the command
    Send,      ///< send the command
    Continue,  ///< a key press the story waits for
    PageUp,
    PageDown,
    Leave,
    ReturnToOpen,  ///< another story is open: back to it
    SwitchStory,   ///< another story is open: save it, then restart into this one
  };
  enum class Phase : uint8_t {
    Starting,   ///< engine started, waiting for its first prompt
    Restoring,  ///< sent RESTORE for the story's own save
    Playing,
    Leaving,  ///< sent SAVE for the story's own save; restarts once it is written
  };

  struct Target {
    int x, y, w, h;
    Action action;
    int index;
  };
  struct Line {
    size_t paragraph;                                            ///< which story paragraph it wraps
    std::vector<std::pair<std::string, IfScreen::Style>> words;  ///< words with their style
  };

  const std::string storyPath;
  const std::string title;
  const std::function<void()> onClose;
  IfScreen& screen = IfEngine::screen();  ///< kept by the engine, so the game survives leaving this screen
  bool otherOpen = false;                 ///< another story's engine runs (one per boot)
  Phase phase = Phase::Starting;
  bool engineStarted = false;
  std::string command;
  std::vector<std::string> words;  ///< tappable words on the page, by Target index
  std::vector<Target> targets;
  std::vector<Line> lines;  ///< the story wrapped to the screen (rebuilt when it changes)
  uint32_t wrappedVersion = 0;
  size_t topLine = 0;     ///< first line on the page
  bool openAtEnd = true;  ///< opening (and restoring): show the last page, not the whole story from its start
  int pageLines = 1;
  uint32_t renderedVersion = UINT32_MAX;
  bool updateRequired = true;
  std::unique_ptr<Activity> keyboard;
  bool keyboardClosed = false;
  std::string keyboardText;
  bool keyboardForFile = false;
  unsigned long leaveStartedMs = 0;

  /** The story's own save, by its file: "advent-autosave". */
  static std::string autosaveName(const std::string& path);
  bool hasAutosave() const;
  void finishLeaving();
  void handleUpdate();
  void sendCommand(const std::string& text);
  void openKeyboard(const std::string& prompt, const std::string& initial, bool forFile);
  void leave();
  void wrapStory(int width);
  void run(Action action, int index);
  void render();
  int renderStatus(int y);
  void renderStory(int top, int bottom);
  void renderControls(int top);
  void button(int x, int y, int w, int h, const char* label, Action action, int index, bool filled = false);
};

#endif  // INX_HAS_IF
