/**
 * @file IfPlayActivity.cpp
 * @brief Playing an interactive-fiction story: the story, the status line, and the command.
 */
#include "IfPlayActivity.h"

#if INX_HAS_IF

#include <GfxRenderer.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cctype>

#include "activity/page/SubPage.h"
#include "activity/util/KeyboardEntryActivity.h"
#include "games/interactive/IfEngine.h"
#if INX_HAS_AUDIO_MODULE
#include "system/AudioPlayer.h"
#endif
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

extern void onPlayStory(const std::string& path, const std::string& title);

namespace {

constexpr int MARGIN = 20;
constexpr int GAP = 8;
constexpr int BUTTON_HEIGHT = 64;
// The chosen system font (Settings), at these sizes; Libron when it lacks one.
int storyFont() { return systemFontIdForPointSize(14); }
int statusFont() { return systemFontIdForPointSize(12); }
int smallFont() { return systemFontIdForPointSize(10); }
/** The status line's width in characters, as the story is told (the grid window). */
constexpr int COLUMNS = 60;
constexpr int ROWS = 40;

struct Quick {
  const char* label;
  const char* command;
};
/** The compass, a 3x3 square with Wait in the middle, row by row. */
constexpr Quick COMPASS[] = {{"NW", "nw"}, {"N", "n"},   {"NE", "ne"}, {"W", "w"},  {"Wait", "wait"},
                             {"E", "e"},   {"SW", "sw"}, {"S", "s"},   {"SE", "se"}};
constexpr int COMPASS_COUNT = static_cast<int>(sizeof(COMPASS) / sizeof(COMPASS[0]));
/** Beside the compass, two to a row. */
constexpr Quick QUICK[] = {{"Look", "look"}, {"Inventory", "inventory"}, {"Again", "again"}, {"Undo", "undo"},
                           {"Up", "up"},     {"Down", "down"},           {"In", "in"},       {"Out", "out"}};
constexpr int QUICK_COUNT = static_cast<int>(sizeof(QUICK) / sizeof(QUICK[0]));
constexpr int CELL = 76;  // a compass button (square)
constexpr int COMPASS_SIDE = 3 * CELL + 2 * GAP;

EpdFontFamily::Style fontStyle(const IfScreen::Style style) {
  switch (style) {
    case IfScreen::Style::Emphasized:
      return EpdFontFamily::ITALIC;
    case IfScreen::Style::Bold:
    case IfScreen::Style::Header:
    case IfScreen::Style::Input:
      return EpdFontFamily::BOLD;
    default:
      return EpdFontFamily::REGULAR;
  }
}

/** A word as a command word: letters, digits and hyphens, lower case ("Lamp." -> "lamp"). */
std::string commandWord(const std::string& word) {
  std::string out;
  for (const char c : word) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '\'') {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    } else if (static_cast<unsigned char>(c) >= 0x80) {
      out.push_back(c);  // letters outside ASCII, as they are
    }
  }
  return out;
}

}  // namespace

std::string IfPlayActivity::autosaveName(const std::string& path) {
  // The story's own save: its file name without the folder and extension, "-autosave".
  std::string stem = path.substr(path.find_last_of('/') + 1);
  stem = stem.substr(0, stem.find_last_of('.'));
  return stem + "-autosave";
}

bool IfPlayActivity::hasAutosave() const {
  SdIoMutex::Lock lock;
  return SdMan.exists(("/games/if/saves/" + autosaveName(storyPath) + ".glksave").c_str());
}

void IfPlayActivity::onEnter() {
  Activity::onEnter();
  if (!IfEngine::story().empty()) {
    if (IfEngine::story() == storyPath) {
      // This story's engine still runs (the screen was left another way): carry on where it was.
      engineStarted = true;
      phase = Phase::Playing;
      wrappedVersion = 0;
      lines.clear();
    } else {
      otherOpen = true;  // one engine per boot: offer to go back to it, or to switch
    }
    updateRequired = true;
    return;
  }
  // The screen size goes on RemGlk's command line (-fixmetrics), so it reads no init event: one
  // sent anyway was read as the first input, of the wrong generation, and stopped the story.
  engineStarted = IfEngine::start(storyPath, title, COLUMNS, ROWS);
  updateRequired = true;
}

void IfPlayActivity::onExit() {
  if (keyboard) {
    keyboard->onExit();
    keyboard.reset();
  }
}

void IfPlayActivity::openKeyboard(const std::string& prompt, const std::string& initial, const bool forFile) {
  keyboardForFile = forFile;
  keyboardText.clear();
  keyboard.reset(new KeyboardEntryActivity(
      renderer, mappedInput, prompt, initial, 10, forFile ? 40 : 120, false,
      [this](const std::string& text) {
        keyboardText = text;
        keyboardClosed = true;
      },
      [this] {
        keyboardText.clear();
        keyboardClosed = true;
      }));
  keyboard->onEnter();
}

void IfPlayActivity::sendCommand(const std::string& text) {
  const std::string event = screen.lineEvent(text);
  if (event.empty()) return;
  IfEngine::send(event);  // RemGlk echoes the command after the prompt itself
  command.clear();
}

void IfPlayActivity::finishLeaving() {
#if INX_HAS_AUDIO_MODULE
  AudioPlayer::prepareRestart();  // a book playing stops cleanly here and plays on after the restart
#endif
  if (otherOpen) IfEngine::restartIntoStory(storyPath, title);  // switching: into the one asked for
  IfEngine::restartIntoStories();
}

void IfPlayActivity::leave() {
  // Save the story first when it waits for a command; otherwise (a key press, a prompt) just go.
  if (screen.waiting() == IfScreen::Input::Line && phase == Phase::Playing) {
    phase = Phase::Leaving;
    leaveStartedMs = millis();
    sendCommand("save");
    updateRequired = true;
    return;
  }
  finishLeaving();
}

void IfPlayActivity::handleUpdate() {
  // The story's own save: restored when the story first asks for a command, written when leaving.
  if (screen.waiting() == IfScreen::Input::FilePrompt && (phase == Phase::Restoring || phase == Phase::Leaving)) {
    IfEngine::send(screen.fileEvent(autosaveName(IfEngine::story())));  // the running story's
    return;
  }
  if (screen.waiting() == IfScreen::Input::Line) {
    if (phase == Phase::Starting) {
      if (hasAutosave()) {
        phase = Phase::Restoring;
        sendCommand("restore");
        return;
      }
      phase = Phase::Playing;
    } else if (phase == Phase::Restoring) {
      phase = Phase::Playing;
    } else if (phase == Phase::Leaving) {
      finishLeaving();  // saved (or the game declined): either way, go
    }
  }
  // The game's own SAVE or RESTORE: a name on the keyboard.
  if (screen.waiting() == IfScreen::Input::FilePrompt && phase == Phase::Playing && !keyboard) {
    openKeyboard(screen.fileForWriting() ? "Save as" : "Restore which save?", "save1", true);
  }
  // A new turn: read from its first paragraph.
  size_t line = 0;
  for (; line < lines.size(); ++line) {
    if (lines[line].paragraph >= screen.newFrom()) break;
  }
  topLine = line;  // fixed up once the story is wrapped (render)
  updateRequired = true;
}

void IfPlayActivity::loop() {
  if (keyboard) {
    keyboard->loop();
    if (keyboardClosed) {
      keyboard->onExit();
      keyboard.reset();
      keyboardClosed = false;
      if (keyboardForFile) {
        IfEngine::send(screen.fileEvent(keyboardText));  // "" cancels the save or restore
      } else if (!keyboardText.empty()) {
        sendCommand(keyboardText);
      }
      updateRequired = true;
    }
    return;
  }

  std::string json;
  while (IfEngine::takeUpdate(json)) {
    if (screen.apply(json)) {
      INX_SERIAL.printf("[%lu] [IF] update: %u bytes, %u paragraphs, waiting %d%s%s\n", millis(),
                        static_cast<unsigned>(json.size()), static_cast<unsigned>(screen.story().size()),
                        static_cast<int>(screen.waiting()),
                        screen.error().empty() ? "" : ", error: ", screen.error().c_str());
      handleUpdate();
    }
  }
  // A save that never comes (a story without SAVE) must not keep the reader here.
  if (phase == Phase::Leaving && millis() - leaveStartedMs > 8000) finishLeaving();

  if (SubPage::closeInput(renderer, mappedInput, [this] {
        if (otherOpen && phase != Phase::Leaving) {
          onClose();  // nothing of this story started
        } else {
          leave();
        }
      })) {
    return;
  }
  if (mappedInput.hasTouch()) {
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
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    run(screen.waiting() == IfScreen::Input::Char ? Action::Continue : Action::Send, 0);
  }

  if (updateRequired || screen.version() != renderedVersion) {
    updateRequired = false;
    render();
  }
}

void IfPlayActivity::run(const Action action, const int index) {
  if (phase == Phase::Leaving) return;
  if (otherOpen && action != Action::ReturnToOpen && action != Action::SwitchStory) return;
  switch (action) {
    case Action::Word:
      if (index >= 0 && index < static_cast<int>(words.size())) {
        if (!command.empty()) command += ' ';
        command += words[index];
      }
      break;
    case Action::Quick:
      if (index >= 0 && index < QUICK_COUNT) sendCommand(QUICK[index].command);
      break;
    case Action::Compass:
      if (index >= 0 && index < COMPASS_COUNT) sendCommand(COMPASS[index].command);
      break;
    case Action::Keyboard:
      openKeyboard("Command", command, false);
      return;
    case Action::Erase: {
      const size_t space = command.find_last_of(' ');
      command = space == std::string::npos ? std::string() : command.substr(0, space);
      break;
    }
    case Action::Send:
      if (!command.empty()) sendCommand(command);
      break;
    case Action::Continue:
      IfEngine::send(screen.charEvent(" "));
      break;
    case Action::PageUp:
      topLine = topLine > static_cast<size_t>(pageLines) ? topLine - pageLines : 0;
      break;
    case Action::PageDown:
      if (topLine + pageLines < lines.size()) topLine += pageLines;
      break;
    case Action::Leave:
      leave();
      return;
    case Action::ReturnToOpen:
      onPlayStory(IfEngine::story(), IfEngine::storyTitle());
      return;
    case Action::SwitchStory:
      phase = Phase::Playing;  // the open story is the one playing; leave() saves it, then switches
      leave();
      return;
  }
  updateRequired = true;
}

void IfPlayActivity::wrapStory(const int width) {
  lines.clear();
  const int space = renderer.text.getWidth(storyFont(), " ");
  const auto& story = screen.story();
  for (size_t p = 0; p < story.size(); ++p) {
    Line line{p, {}};
    int used = 0;
    for (const IfScreen::Run& run : story[p]) {
      const EpdFontFamily::Style style = fontStyle(run.style);
      size_t at = 0;
      while (at <= run.text.size()) {
        const size_t end = run.text.find(' ', at);
        const std::string word = run.text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!word.empty()) {
          const int w = renderer.text.getWidth(storyFont(), word.c_str(), style);
          if (used > 0 && used + space + w > width) {
            lines.push_back(std::move(line));
            line = Line{p, {}};
            used = 0;
          }
          used += (used > 0 ? space : 0) + w;
          line.words.emplace_back(word, run.style);
        }
        if (end == std::string::npos) break;
        at = end + 1;
      }
    }
    lines.push_back(std::move(line));  // an empty paragraph is a blank line
  }
  wrappedVersion = screen.version();
}

void IfPlayActivity::button(const int x, const int y, const int w, const int h, const char* label, const Action action,
                            const int index, const bool filled) {
  if (filled) {
    renderer.rectangle.fill(x, y, w, h, true, true);
  } else {
    renderer.rectangle.render(x, y, w, h, true, true);
  }
  const int font = smallFont();
  const std::string text = renderer.text.truncate(font, label, w - 8);
  renderer.text.render(font, x + (w - renderer.text.getWidth(font, text.c_str())) / 2,
                       y + (h - renderer.text.getLineHeight(font)) / 2, text.c_str(), !filled);
  targets.push_back({x, y, w, h, action, index});
}

int IfPlayActivity::renderStatus(int y) {
  // The grid is fixed-width; in a proportional font its columns are lost, so each row is split at
  // its wide gaps: the first part on the left, the last on the right ("Kitchen ... Score: 5").
  const int width = renderer.getScreenWidth();
  const int lineH = renderer.text.getLineHeight(statusFont());
  bool any = false;
  for (const std::string& row : screen.status()) {
    std::string text = row;
    while (!text.empty() && text.back() == ' ') text.pop_back();
    size_t start = text.find_first_not_of(' ');
    if (start == std::string::npos) continue;
    text = text.substr(start);
    any = true;
    const size_t gap = text.find("   ");
    std::string left = gap == std::string::npos ? text : text.substr(0, gap);
    std::string right;
    if (gap != std::string::npos) {
      right = text.substr(text.find_first_not_of(' ', gap));
    }
    renderer.text.render(statusFont(), MARGIN, y, left.c_str(), true, EpdFontFamily::BOLD);
    if (!right.empty()) {
      right = renderer.text.truncate(statusFont(), right.c_str(), width / 2);
      renderer.text.render(statusFont(), width - MARGIN - renderer.text.getWidth(statusFont(), right.c_str()), y,
                           right.c_str());
    }
    y += lineH;
  }
  if (any) {
    renderer.line.render(MARGIN, y + 2, width - MARGIN, y + 2, true);
    y += 8;
  }
  return y;
}

void IfPlayActivity::renderStory(const int top, const int bottom) {
  const int width = renderer.getScreenWidth() - 2 * MARGIN;
  if (wrappedVersion != screen.version() || lines.empty()) {
    wrapStory(width);
    // After a new turn, topLine was set by paragraph; when the whole turn fits, show the page
    // that ends with it (earlier text above it, for context).
    size_t firstNew = lines.size();
    for (size_t i = 0; i < lines.size(); ++i) {
      if (lines[i].paragraph >= screen.newFrom()) {
        firstNew = i;
        break;
      }
    }
    // Opening or restoring a story brings all of it as new: start at its end (Up pages back).
    topLine = openAtEnd ? lines.size() : firstNew;
    if (phase == Phase::Playing) openAtEnd = false;
  }
  const int lineH = renderer.text.getLineHeight(storyFont());
  // A story longer than the page gives up a strip at the bottom to Up and More (they had covered
  // text at the right edge).
  constexpr int PAGER_H = 44;
  int textBottom = bottom;
  pageLines = std::max(1, (textBottom - top) / lineH);
  const bool paging = lines.size() > static_cast<size_t>(pageLines);
  if (paging) {
    textBottom = bottom - PAGER_H - GAP;
    pageLines = std::max(1, (textBottom - top) / lineH);
  }
  if (topLine >= lines.size() || lines.size() - topLine <= static_cast<size_t>(pageLines)) {
    topLine = lines.size() > static_cast<size_t>(pageLines) ? lines.size() - pageLines : 0;
  }
  const int space = renderer.text.getWidth(storyFont(), " ");
  int y = top;
  for (size_t i = topLine; i < lines.size() && i < topLine + pageLines; ++i) {
    int x = MARGIN;
    for (const auto& [word, style] : lines[i].words) {
      const EpdFontFamily::Style s = fontStyle(style);
      const int w = renderer.text.getWidth(storyFont(), word.c_str(), s);
      renderer.text.render(storyFont(), x, y, word.c_str(), true, s);
      const std::string asCommand = commandWord(word);
      if (!asCommand.empty() && style != IfScreen::Style::Input) {
        targets.push_back({x - 2, y, w + 4, lineH, Action::Word, static_cast<int>(words.size())});
        words.push_back(asCommand);
      }
      x += w + space;
    }
    y += lineH;
  }
  if (paging) {
    const int pagerY = bottom - PAGER_H;
    if (topLine > 0) button(MARGIN, pagerY, 120, PAGER_H, "Up", Action::PageUp, 0);
    if (topLine + pageLines < lines.size()) {
      button(renderer.getScreenWidth() - MARGIN - 120, pagerY, 120, PAGER_H, "More", Action::PageDown, 0, true);
    }
  }
}

void IfPlayActivity::renderControls(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const IfScreen::Input waiting = screen.waiting();
  renderer.line.render(MARGIN, y, width - MARGIN, y, true);
  y += GAP;

  if (phase == Phase::Leaving) {
    renderer.text.render(storyFont(), MARGIN, y + 8, "Saving the story...");
    return;
  }
  if (!screen.error().empty()) {
    renderer.text.render(smallFont(), MARGIN, y,
                         renderer.text.truncate(smallFont(), screen.error().c_str(), inner).c_str());
    button(MARGIN, y + 30, inner, BUTTON_HEIGHT, "Leave the story", Action::Leave, 0, true);
    return;
  }
  if (waiting == IfScreen::Input::Char) {
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Continue", Action::Continue, 0, true);
    return;
  }
  if (waiting != IfScreen::Input::Line) {
    renderer.text.render(smallFont(), MARGIN, y + 8, engineStarted ? "..." : "The story could not start.");
    return;
  }

  // The command: what was tapped or typed, with Erase, Keyboard and Send.
  const int sendW = 110;
  const int smallW = 90;
  const int boxW = inner - sendW - 2 * smallW - 3 * GAP;
  renderer.rectangle.render(MARGIN, y, boxW, BUTTON_HEIGHT, true, true);
  const std::string shown = command.empty() ? std::string("Tap words, or type") : "> " + command;
  renderer.text.render(storyFont(), MARGIN + 10, y + (BUTTON_HEIGHT - renderer.text.getLineHeight(storyFont())) / 2,
                       renderer.text.truncate(storyFont(), shown.c_str(), boxW - 20).c_str(), true,
                       command.empty() ? EpdFontFamily::ITALIC : EpdFontFamily::BOLD);
  targets.push_back({MARGIN, y, boxW, BUTTON_HEIGHT, Action::Keyboard, 0});
  int x = MARGIN + boxW + GAP;
  button(x, y, smallW, BUTTON_HEIGHT, "Erase", Action::Erase, 0);
  x += smallW + GAP;
  button(x, y, smallW, BUTTON_HEIGHT, "Type", Action::Keyboard, 0);
  x += smallW + GAP;
  button(x, y, sendW, BUTTON_HEIGHT, "Send", Action::Send, 0, !command.empty());
  y += BUTTON_HEIGHT + GAP;

  // The compass, square, on the left; the other commands beside it, two to a row.
  for (int i = 0; i < COMPASS_COUNT; ++i) {
    button(MARGIN + (i % 3) * (CELL + GAP), y + (i / 3) * (CELL + GAP), CELL, CELL, COMPASS[i].label, Action::Compass,
           i, i == 4);
  }
  const int sideX = MARGIN + COMPASS_SIDE + 2 * GAP;
  const int sideW = (MARGIN + inner - sideX - GAP) / 2;
  constexpr int sideRows = (QUICK_COUNT + 1) / 2;
  const int sideH = (COMPASS_SIDE - (sideRows - 1) * GAP) / sideRows;
  for (int i = 0; i < QUICK_COUNT; ++i) {
    button(sideX + (i % 2) * (sideW + GAP), y + (i / 2) * (sideH + GAP), sideW, sideH, QUICK[i].label, Action::Quick,
           i);
  }
}

void IfPlayActivity::render() {
  targets.clear();
  words.clear();
  renderer.clearScreen();
  int y = SubPage::header(renderer, title.c_str()) + 6;
  if (otherOpen && phase != Phase::Leaving) {
    // One story's engine per boot: the open one first.
    const int inner = renderer.getScreenWidth() - 2 * MARGIN;
    const std::string open = IfEngine::storyTitle() + " is still open.";
    renderer.text.render(storyFont(), MARGIN, y + 20, renderer.text.truncate(storyFont(), open.c_str(), inner).c_str(),
                         true, EpdFontFamily::BOLD);
    y += 20 + renderer.text.getLineHeight(storyFont()) + 3 * GAP;
    button(MARGIN, y, inner, BUTTON_HEIGHT, ("Return to " + IfEngine::storyTitle()).c_str(), Action::ReturnToOpen, 0);
    y += BUTTON_HEIGHT + 2 * GAP;
    button(MARGIN, y, inner, BUTTON_HEIGHT, ("Save it and open " + title).c_str(), Action::SwitchStory, 0, true);
    y += BUTTON_HEIGHT + 2 * GAP;
    renderer.text.render(smallFont(), MARGIN, y, "Switching restarts the reader: one story runs at a time.");
    renderer.displayBuffer();
    renderedVersion = screen.version();
    return;
  }
  y = renderStatus(y);
  // The command area at the bottom: command row, quick row, two compass rows.
  const int controlsH = BUTTON_HEIGHT + COMPASS_SIDE + 2 * GAP + 4;
  const int controlsTop = renderer.getScreenHeight() - MARGIN - controlsH;
  renderStory(y + 4, controlsTop - 6);
  renderControls(controlsTop);
  renderer.displayBuffer();
  renderedVersion = screen.version();
}

#endif  // INX_HAS_IF
