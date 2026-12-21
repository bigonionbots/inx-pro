/**
 * @file AudioPlayerActivity.cpp
 * @brief Definitions for AudioPlayerActivity.
 */

#include "AudioPlayerActivity.h"

#if INX_HAS_AUDIO_MODULE

#include <GfxRenderer.h>
#include <ImageRender.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "abs/AbsCovers.h"
#include "abs/AbsQueue.h"
#include "activity/page/SubPage.h"
#include "activity/util/KeyboardEntryActivity.h"
#include "images/PlayerBookmark.h"
#include "images/PlayerChapters.h"
#include "images/PlayerForward30.h"
#include "images/PlayerHeadphones.h"
#include "images/PlayerLock.h"
#include "images/PlayerMore.h"
#include "images/PlayerRepeat.h"
#include "images/PlayerRepeatOn.h"
#include "images/PlayerRepeatOneOn.h"
#include "images/PlayerReplay10.h"
#include "images/PlayerSkipNext.h"
#include "images/PlayerSkipPrevious.h"
#include "images/PlayerSleep.h"
#include "images/PlayerSpeaker.h"
#include "system/AudioLink.h"
#include "system/AudioOutput.h"
#include "system/Fonts.h"
#include "system/ListeningLock.h"
#if INX_AUDIO_OUTPUT_BH1098
#include "system/metalio/MetalioHeadphones.h"
#endif
#include "system/MappedInputManager.h"
#include "system/ScreenComponents.h"
#include "system/UiLayout.h"
#include "system/UsbAudioSink.h"
#include "util/SdIoMutex.h"

extern void onGoToAudiobookshelf();
extern void onResumeAudiobookshelf(const std::string& itemId);
extern void onOpenAbsDownloads();
extern void onGoToAudioModule();
extern void onGoToListeningStats();

namespace {

/** Music's repeat button: off, the album or playlist (on), the track (one, on). */
const uint8_t* repeatIcon(const uint8_t mode) {
  return mode == 2 ? PlayerRepeatOneOn : mode == 1 ? PlayerRepeatOn : PlayerRepeat;
}

constexpr int MARGIN = 20;
constexpr int ROW_HEIGHT = UiLayout::LIST_ITEM_HEIGHT;
constexpr int BUTTON_HEIGHT = 76;
constexpr int GAP = 12;
constexpr int VOLUME_STEP = 10;
constexpr int32_t SKIP_MS = 30000;
/** The Audiobooks page: rows with a cover, and how many recently streamed books it shows. */
constexpr int COVER_ROW_HEIGHT = 84;
/** The playback speeds offered (the speed picker). */
constexpr float SPEEDS[] = {0.8f, 1.0f, 1.1f, 1.2f, 1.25f, 1.5f, 1.75f, 2.0f};
/** The sleep timer's lengths in minutes (0: the end of the chapter). */
constexpr int SLEEP_MINUTES[] = {5, 10, 15, 30, 45, 60, 90, 0};
constexpr int SLEEP_STEP_MINUTES = 5;
/** A bookmark's row: its title and time, Rename and Delete. */
constexpr int MARK_ROW_HEIGHT = 96;
constexpr int MARK_BUTTON_WIDTH = 128;
constexpr int MARK_BUTTON_HEIGHT = 60;
constexpr int COVER_INSET = 6;
constexpr size_t RECENT_SHOWN = 3;
constexpr unsigned long POSITION_REDRAW_MS = 10000;
constexpr unsigned long MIN_REDRAW_MS = 1000;

/** "1x", "1.25x". */
std::string speedText(const float speed) {
  char text[16];
  snprintf(text, sizeof(text), "%gx", static_cast<double>(speed));
  return text;
}

std::string formatTime(const uint32_t ms) {
  const uint32_t total = ms / 1000;
  char text[16];
  if (total >= 3600) {
    snprintf(text, sizeof(text), "%lu:%02lu:%02lu", static_cast<unsigned long>(total / 3600),
             static_cast<unsigned long>(total / 60 % 60), static_cast<unsigned long>(total % 60));
  } else {
    snprintf(text, sizeof(text), "%lu:%02lu", static_cast<unsigned long>(total / 60),
             static_cast<unsigned long>(total % 60));
  }
  return text;
}

const char* outputName(const audiolink::Output output) {
  switch (output) {
    case audiolink::Output::Bluetooth:
      return "Bluetooth";
    case audiolink::Output::I2s:
#if INX_AUDIO_OUTPUT_BH1098
      return "Speaker";
#else
      return "Wired";
#endif
    case audiolink::Output::Null:
      return "Test (silent)";
  }
  if (output == UsbAudioSink::USB_HEADPHONES) return "USB headphones";
  return "?";
}

const char* btStateName(const audiolink::BtState state) {
  switch (state) {
    case audiolink::BtState::Off:
      return "off";
    case audiolink::BtState::Idle:
      return "not connected";
    case audiolink::BtState::Scanning:
      return "scanning";
    case audiolink::BtState::Connecting:
      return "connecting";
    case audiolink::BtState::Connected:
      return "connected";
  }
  return "?";
}

const char* moduleStateName(const AudioPlayer::View& v) {
  if (v.waitingForModule) return "Waiting for the audio module or USB headphones...";
  if (v.finished) return "Finished";
  if (v.paused) return "Paused";
  switch (v.moduleState) {
    case audiolink::PlayState::Buffering:
      return v.output == audiolink::Output::Bluetooth && v.btState != audiolink::BtState::Connected
                 ? "Waiting for headphones..."
                 : "Buffering...";
    case audiolink::PlayState::Playing:
    case audiolink::PlayState::Draining:
      return "Playing";
    case audiolink::PlayState::Paused:
      return "Paused";
    default:
      return "";
  }
}

std::string formatAddress(const uint8_t* a) {
  char text[20];
  snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
  return text;
}

}  // namespace

void AudioPlayerActivity::onEnter() {
  showView(AudioPlayer::view().open && !startOnBooks ? View::NowPlaying : View::Books);
}

void AudioPlayerActivity::onExit() {
  if (keyboard) {
    keyboard->onExit();
    keyboard.reset();
  }
  if (scanning) AudioPlayer::btScan(false);
  scanning = false;
}

void AudioPlayerActivity::showView(const View next) {
  if (view == View::Output && next != View::Output && scanning) {
    AudioPlayer::btScan(false);
    scanning = false;
  }
  view = next;
  if (view == View::Books) {
    books = AudioPlayer::listBooks();
    recent = AudioPlayer::recentAudiobooks();
    if (recent.size() > RECENT_SHOWN) recent.resize(RECENT_SHOWN);
    // Covers once per visit: finding a folder's image reads its directory.
    bookCovers.clear();
    for (const AudioPlayer::Book& b : books) bookCovers.push_back(AudioPlayer::coverFor(b));
    booksFirst = 0;
  }
  if (view == View::Output) AudioPlayer::wakeModule();
  if (view == View::Bookmarks) {
    loadMarks();
    marksFirst = 0;
  }
  armedDelete = -1;
  updateRequired = true;
}

void AudioPlayerActivity::loadMarks() {
  markList = AudioPlayer::bookmarks();
  markListVersion = AudioPlayer::view().bookmarksVersion;
  marksFirst = std::max(0, std::min(marksFirst, static_cast<int>(markList.size()) - 1));
}

void AudioPlayerActivity::loop() {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (ListeningLock::takeUnlocked()) updateRequired = true;  // the still screen goes
#endif
  // Renaming a bookmark: the keyboard has the screen until it closes.
  if (keyboard) {
    keyboard->loop();
    if (keyboardClosed) {
      keyboard->onExit();
      keyboard.reset();
      keyboardClosed = false;
      if (!renameTitle.empty()) AudioPlayer::renameBookmark(renameTime, renameTitle);
      loadMarks();
      updateRequired = true;
    }
    return;
  }
  const auto close = [this] {
    if (view != View::NowPlaying && AudioPlayer::view().open) {
      showView(View::NowPlaying);
    } else {
      onClose();
    }
  };
  if (SubPage::closeInput(renderer, mappedInput, close)) return;

  if (mappedInput.hasTouch()) {
    float nx = 0.0f;
    float ny = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      const int x = static_cast<int>(nx * renderer.getScreenWidth());
      const int y = static_cast<int>(ny * renderer.getScreenHeight());
      const auto hit = std::find_if(targets.begin(), targets.end(), [x, y](const Target& t) {
        return x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h;
      });
      if (hit != targets.end()) {
        run(hit->action, hit->index);
        return;
      }
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    run(Action::PlayPause, 0);
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    run(view == View::Books       ? Action::BooksPageUp
        : view == View::Chapters  ? Action::ChaptersPageUp
        : view == View::Bookmarks ? Action::BookmarksPageUp
                                  : Action::VolumeUp,
        0);
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    run(view == View::Books       ? Action::BooksPageDown
        : view == View::Chapters  ? Action::ChaptersPageDown
        : view == View::Bookmarks ? Action::BookmarksPageDown
                                  : Action::VolumeDown,
        0);
    return;
  }

  const unsigned long now = millis();
  const AudioPlayer::View v = AudioPlayer::view();
  const std::string key = stateKey();
  const bool stateChanged = key != renderedState && now - lastRenderMs >= MIN_REDRAW_MS;
  const bool positionStale =
      view == View::NowPlaying && v.positionMs / 1000 != renderedSecond && now - lastRenderMs >= POSITION_REDRAW_MS;
  if (ScreenComponents::wifiIconStale() && now - lastRenderMs >= MIN_REDRAW_MS) updateRequired = true;
  if (view == View::Bookmarks && v.bookmarksVersion != markListVersion) {
    loadMarks();
    updateRequired = true;
  }
  if (updateRequired || stateChanged || positionStale) {
    updateRequired = false;
    render();
  }
}

std::string AudioPlayerActivity::stateKey() const {
  const AudioPlayer::View v = AudioPlayer::view();
  char key[200];
  // The cover counter: a fetched cover appears without waiting for the next position redraw.
  snprintf(key, sizeof(key), "%d%d%d%d|%u|%u|%u|%u|%d|%d|%zu|%lu|%s|%s", v.open, v.paused, v.finished,
           v.waitingForModule, static_cast<unsigned>(v.moduleState), static_cast<unsigned>(v.btState),
           static_cast<unsigned>(v.output), v.volume, v.track, v.chapter,
           view == View::Output ? AudioLink::btDevices().size() : 0,
           static_cast<unsigned long>(AbsCovers::changeCounter()), v.coverPath.c_str(), v.message.c_str());
  return key;
}

void AudioPlayerActivity::run(const Action action, const int index) {
  const AudioPlayer::View v = AudioPlayer::view();
  switch (action) {
    case Action::Back10:
      AudioPlayer::skip(-10000);
      break;
    case Action::ShowSpeed:
      showView(View::Speed);
      return;
    case Action::PickSpeed:
      if (index >= 0 && index < static_cast<int>(sizeof(SPEEDS) / sizeof(SPEEDS[0])))
        AudioPlayer::setSpeed(SPEEDS[index]);
      showView(View::NowPlaying);
      return;
    case Action::ShowSleep:
      showView(View::Sleep);
      return;
    case Action::PickSleep:
      if (index > 0) {
        AudioPlayer::setSleepTimer(static_cast<uint32_t>(index));
      } else {
        AudioPlayer::sleepAtChapterEnd();
      }
      showView(View::NowPlaying);
      return;
    case Action::SleepLess:
      AudioPlayer::adjustSleepTimer(-SLEEP_STEP_MINUTES);
      break;
    case Action::SleepMore:
      AudioPlayer::adjustSleepTimer(SLEEP_STEP_MINUTES);
      break;
    case Action::SleepCancel:
      AudioPlayer::setSleepTimer(0);
      showView(View::NowPlaying);
      return;
    case Action::ShowMenu:
      showView(View::Menu);
      return;
    case Action::Lock:
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
      renderLocked();
      ListeningLock::lock();
#endif
      return;
    case Action::CycleRepeat:
      AudioPlayer::cycleRepeat();
      updateRequired = true;
      return;
    case Action::ShowBookmarks:
      showView(View::Bookmarks);
      return;
    case Action::AddBookmark: {
      const double t = AudioPlayer::addBookmark();
      loadMarks();
      // Show the page the new one is on.
      for (int i = 0; i < static_cast<int>(markList.size()); ++i) {
        if (std::fabs(markList[i].timeSeconds - t) < 0.0005) marksFirst = i / bookmarkRows() * bookmarkRows();
      }
      armedDelete = -1;
      break;
    }
    case Action::OpenBookmark:
      if (index >= 0 && index < static_cast<int>(markList.size())) {
        AudioPlayer::seekBookmark(markList[index].timeSeconds);
        showView(View::NowPlaying);
        return;
      }
      break;
    case Action::RenameBookmark:
      if (index >= 0 && index < static_cast<int>(markList.size())) {
        renameTime = markList[index].timeSeconds;
        renameTitle.clear();
        armedDelete = -1;
        keyboard.reset(new KeyboardEntryActivity(
            renderer, mappedInput, "Bookmark title", markList[index].title, 10, 120, false,
            [this](const std::string& text) {
              renameTitle = text;
              keyboardClosed = true;
            },
            [this] { keyboardClosed = true; }));
        keyboard->onEnter();
        return;
      }
      break;
    case Action::DeleteBookmark:
      if (index >= 0 && index < static_cast<int>(markList.size())) {
        if (armedDelete == index) {
          AudioPlayer::removeBookmark(markList[index].timeSeconds);
          armedDelete = -1;
          loadMarks();
        } else {
          armedDelete = index;
        }
      }
      break;
    case Action::BookmarksPageUp:
    case Action::BookmarksPageDown: {
      const int rows = bookmarkRows();
      marksFirst += action == Action::BookmarksPageDown ? rows : -rows;
      marksFirst = std::max(0, std::min(marksFirst, std::max(0, static_cast<int>(markList.size()) - 1)));
      armedDelete = -1;
      break;
    }
    case Action::PlayPause:
      if (v.open) {
        AudioPlayer::togglePause();
      } else {
        showView(View::Books);
      }
      break;
    case Action::Back30:
      AudioPlayer::skip(-SKIP_MS);
      break;
    case Action::Forward30:
      AudioPlayer::skip(SKIP_MS);
      break;
    case Action::PreviousTrack:
      AudioPlayer::previousTrack();
      break;
    case Action::NextTrack:
      AudioPlayer::nextTrack();
      break;
    case Action::PreviousChapter:
      AudioPlayer::previousChapter();
      break;
    case Action::NextChapter:
      AudioPlayer::nextChapter();
      break;
    case Action::ShowChapters:
      chapterList = AudioPlayer::chapters();
      // Open on the page with the chapter playing.
      chaptersFirst = v.chapter >= 0 ? v.chapter / listRows() * listRows() : 0;
      showView(View::Chapters);
      return;
    case Action::OpenChapter:
      AudioPlayer::seekChapter(index);
      showView(View::NowPlaying);
      return;
    case Action::ChaptersPageUp:
    case Action::ChaptersPageDown: {
      const int rows = listRows();
      chaptersFirst += action == Action::ChaptersPageDown ? rows : -rows;
      chaptersFirst = std::max(0, std::min(chaptersFirst, std::max(0, static_cast<int>(chapterList.size()) - 1)));
      break;
    }
    case Action::VolumeDown:
      AudioPlayer::setVolume(static_cast<uint8_t>(std::max(0, v.volume - VOLUME_STEP)));
      break;
    case Action::VolumeUp:
      AudioPlayer::setVolume(static_cast<uint8_t>(std::min(100, v.volume + VOLUME_STEP)));
      break;
    case Action::ShowBooks:
      showView(View::Books);
      return;
    case Action::ShowOutput:
      showView(View::Output);
      return;
    case Action::ShowStats:
      onGoToListeningStats();
      return;
    case Action::CloseBook:
      AudioPlayer::stop();
      showView(View::Books);
      return;
    case Action::ShowAudioModule:
      onGoToAudioModule();
      return;
    case Action::ShowAudiobookshelf:
      onGoToAudiobookshelf();
      return;
    case Action::OpenBook:
      if (index >= 0 && index < static_cast<int>(books.size())) {
        AudioPlayer::open(books[index]);
        showView(View::NowPlaying);
        return;
      }
      break;
    case Action::ShowDownloads:
      onOpenAbsDownloads();
      return;
    case Action::ResumeRecent:
      if (index >= 0 && index < static_cast<int>(recent.size())) {
        // On the card: play it here. Else fetch it from Audiobookshelf and stream it.
        if (AudioPlayer::openRecent(recent[index])) {
          showView(View::NowPlaying);
        } else if (!recent[index].itemId.empty()) {
          onResumeAudiobookshelf(recent[index].itemId);
        }
        return;
      }
      break;
    case Action::BooksPageUp:
    case Action::BooksPageDown: {
      const int rows = bookRows(contentTop);
      booksFirst += action == Action::BooksPageDown ? rows : -rows;
      booksFirst = std::max(0, std::min(booksFirst, std::max(0, static_cast<int>(books.size()) - 1)));
      break;
    }
    case Action::UseBluetooth:
      AudioPlayer::selectOutput(audiolink::Output::Bluetooth);
      break;
    case Action::UseWired:
      AudioPlayer::selectOutput(audiolink::Output::I2s);
      break;
    case Action::UseTest:
      AudioPlayer::selectOutput(audiolink::Output::Null);
      break;
    case Action::ToggleScan:
      scanning = !scanning;
      AudioPlayer::btScan(scanning);
      break;
    case Action::Forget:
      AudioPlayer::btForget();
      break;
    case Action::ResetAudioChip:
#if INX_AUDIO_OUTPUT_BH1098
      MetalioHeadphones::requestChipReset();
#endif
      break;
    case Action::Connect: {
      const auto devices = AudioLink::btDevices();
      if (index >= 0 && index < static_cast<int>(devices.size())) {
        if (scanning) AudioPlayer::btScan(false);
        scanning = false;
        AudioPlayer::btConnect(devices[index].address);
      }
      break;
    }
    case Action::None:
      break;
  }
  updateRequired = true;
}

void AudioPlayerActivity::button(const int x, const int y, const int w, const int h, const char* label,
                                 const Action action, const int index, const bool filled) {
  if (filled) {
    renderer.rectangle.fill(x, y, w, h, true, true);
  } else {
    renderer.rectangle.render(x, y, w, h, true, true);
  }
  const int font = systemFontId();
  const std::string text = renderer.text.truncate(font, label, w - 16);
  const int textW = renderer.text.getWidth(font, text.c_str());
  const int textY = y + (h - renderer.text.getLineHeight(font)) / 2;
  renderer.text.render(font, x + (w - textW) / 2, textY, text.c_str(), !filled);
  targets.push_back({x, y, w, h, action, index});
}

void AudioPlayerActivity::iconButton(const uint8_t* icon, const int cx, const int cy, const Action action,
                                     const int index, const int hit, const int size) {
  constexpr int ICON = 48;  // the bitmaps' size (scripts/make_player_icons.py)
  if (size == ICON) {
    renderer.bitmap.icon(icon, cx - ICON / 2, cy - ICON / 2, ICON, ICON);
  } else {
    renderer.bitmap.iconScaled(icon, cx - size / 2, cy - size / 2, ICON, ICON, size, size);
  }
  targets.push_back({cx - hit / 2, cy - hit / 2, hit, hit, action, index});
}

void AudioPlayerActivity::playButton(const int cx, const int cy, const int radius, const bool showPlay) {
  renderer.circle.render(cx, cy, radius, true);
  const int inner = radius;  // the glyph's height
  const int top = cy - inner / 2;
  if (showPlay) {
    const int left = cx - inner / 3;
    for (int row = 0; row < inner; ++row) {
      const int fromEdge = row < inner / 2 ? row : inner - 1 - row;
      const int length = inner * (2 * fromEdge + 1) / inner;
      renderer.line.render(left, top + row, left + length, top + row, false);
    }
  } else {
    const int bar = std::max(4, inner / 4);
    const int gap = inner / 4;
    renderer.rectangle.fill(cx - gap / 2 - bar, top, bar, inner, false);
    renderer.rectangle.fill(cx + gap / 2, top, bar, inner, false);
  }
  targets.push_back({cx - radius, cy - radius, 2 * radius, 2 * radius, Action::PlayPause, 0});
}

void AudioPlayerActivity::render() {
  ScreenComponents::forgetWifiShown();
  targets.clear();
  renderer.clearScreen();
  const char* title = view == View::Books       ? "Audiobooks"
                      : view == View::Output    ? "Audio Output"
                      : view == View::Chapters  ? (AudioPlayer::view().music ? "Tracks" : "Chapters")
                      : view == View::Speed     ? "Playback Speed"
                      : view == View::Sleep     ? "Sleep Timer"
                      : view == View::Menu      ? "Audiobooks"
                      : view == View::Bookmarks ? "Bookmarks"
                                                : "Now Playing";
  const int top = SubPage::header(renderer, title) + 16;
  contentTop = top;
  switch (view) {
    case View::NowPlaying:
      renderNowPlaying(top);
      break;
    case View::Books:
      renderBooks(top);
      break;
    case View::Output:
      renderOutput(top);
      break;
    case View::Speed:
      renderSpeed(top);
      break;
    case View::Sleep:
      renderSleep(top);
      break;
    case View::Menu:
      renderMenu(top);
      break;
    case View::Bookmarks:
      renderBookmarks(top);
      break;
    case View::Chapters:
      renderChapters(top);
      break;
  }
  renderer.displayBuffer();
  lastRenderMs = millis();
  renderedSecond = AudioPlayer::view().positionMs / 1000;
  renderedState = stateKey();
}

void AudioPlayerActivity::renderNowPlaying(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int titleFont = systemFontIdForPointSize(18);
  const int smallFont = systemFontIdForPointSize(10);

  if (!v.open) {
    renderer.text.render(font, MARGIN, y, "Nothing playing.");
    y += renderer.text.getLineHeight(font) + 2 * GAP;
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Choose a book", Action::ShowBooks);
    y += BUTTON_HEIGHT + GAP;
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Audio output", Action::ShowOutput);
    y += BUTTON_HEIGHT + GAP;
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Audio module", Action::ShowAudioModule);
    return;
  }

  if (renderer.getScreenHeight() > width) {
    renderNowPlayingPortrait(y);
    return;
  }
  // As the Audiobookshelf app, on its side: the cover large on the left; on the right the book and
  // its chapter, the chapter's and the book's progress, the transport, and a row of controls.
  const int height = renderer.getScreenHeight();
  const int available = height - y - MARGIN;
  const int side = std::max(120, std::min(available, width * 2 / 5));
  {
    bool drawn = false;
    if (!v.coverPath.empty()) {
      bool onCard = false;
      {
        SdIoMutex::Lock lock;
        onCard = SdMan.exists(v.coverPath.c_str());
      }
      if (onCard) {
        ImageRender::Options options;
        options.cropToFill = true;
        drawn = ImageRender::create(renderer, v.coverPath).render(MARGIN, y, side, side, options);
      }
    }
    if (drawn) {
      renderer.rectangle.render(MARGIN, y, side, side, true);
    } else {
      renderer.rectangle.dotted(MARGIN, y, side, side, true);  // none, or still being fetched
    }
  }
  const int x = MARGIN + side + 32;
  const int columnW = width - x - MARGIN;
  const int lineHeight = renderer.text.getLineHeight(font);
  const int smallLine = renderer.text.getLineHeight(smallFont);

  // The menu (books, Audiobookshelf, stats, output) at the column's top right; the title beside it.
  // Music has none of those: no menu.
  if (!v.music) iconButton(PlayerMore, width - MARGIN - 24, y + 24, Action::ShowMenu, 0, 64);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  iconButton(PlayerLock, width - MARGIN - 24 - 64, y + 24, Action::Lock, 0, 64);
#endif
  const int titleW = columnW - (FREEINK_DEVICE_METALIO_EINK4_PLUS ? 120 : 56);
  std::string first;
  std::string rest = v.title;
  for (size_t at = 0; at <= v.title.size();) {
    const size_t space = v.title.find(' ', at);
    const size_t end = space == std::string::npos ? v.title.size() : space;
    const std::string candidate = v.title.substr(0, end);
    if (renderer.text.getWidth(titleFont, candidate.c_str(), EpdFontFamily::BOLD) > titleW) break;
    first = candidate;
    rest = end < v.title.size() ? v.title.substr(end + 1) : "";
    if (space == std::string::npos) break;
    at = space + 1;
  }
  if (first.empty()) {
    first = renderer.text.truncate(titleFont, v.title.c_str(), titleW, EpdFontFamily::BOLD);
    rest.clear();
  }
  int ty = y;
  renderer.text.render(titleFont, x, ty, first.c_str(), true, EpdFontFamily::BOLD);
  ty += renderer.text.getLineHeight(titleFont);
  if (!rest.empty()) {
    renderer.text.render(titleFont, x, ty,
                         renderer.text.truncate(titleFont, rest.c_str(), titleW, EpdFontFamily::BOLD).c_str(), true,
                         EpdFontFamily::BOLD);
    ty += renderer.text.getLineHeight(titleFont);
  }
  ty += 6;
  const bool chaptered = v.chapter >= 0;
  std::string chapterLine;
  if (chaptered) {
    chapterLine = v.chapterTitle.empty() ? "Chapter " + std::to_string(v.chapter + 1) : v.chapterTitle;
  } else if (v.trackCount > 1) {
    chapterLine = "Track " + std::to_string(v.track + 1) + " of " + std::to_string(v.trackCount);
  }
  if (!chapterLine.empty()) {
    renderer.text.render(font, x, ty, renderer.text.truncate(font, chapterLine.c_str(), columnW).c_str());
    ty += lineHeight;
  }

  // From the bottom up: the controls row, the transport, then the two progress bars above them.
  const int controlsCy = height - MARGIN - 36;
  const int playRadius = 46;
  const int transportCy = controlsCy - 36 - 24 - playRadius;
  int by = transportCy - playRadius - 24 - 2 * (smallLine + 16);
  by = std::max(by, ty + 8);
  const auto bar = [&](const uint32_t at, const uint32_t total, const int thickness) {
    renderer.rectangle.fill(x, by, columnW, thickness, static_cast<int>(GfxRenderer::FillTone::Gray), true);
    if (total) {
      const int filled = static_cast<int>(static_cast<uint64_t>(columnW) * std::min(at, total) / total);
      if (filled > 0) renderer.rectangle.fill(x, by, filled, thickness, true);
    }
    by += thickness + 4;
    // Elapsed on the left, what is left on the right (in real time, at the playback speed).
    const std::string elapsed = formatTime(at);
    const uint32_t leftMs = total > at ? static_cast<uint32_t>((total - at) / std::max(0.1f, v.speed)) : 0;
    const std::string left = "-" + formatTime(leftMs);
    renderer.text.render(smallFont, x, by, elapsed.c_str());
    renderer.text.render(smallFont, x + columnW - renderer.text.getWidth(smallFont, left.c_str()), by, left.c_str());
    by += smallLine + 12;
  };
  const uint32_t partAt = chaptered ? v.chapterPositionMs : v.positionMs;
  const uint32_t partLength = chaptered ? v.chapterDurationMs : v.durationMs;
  bar(partAt, partLength, 8);
  if (!v.music && (chaptered || v.trackCount > 1) && v.bookDurationMs) bar(v.bookPositionMs, v.bookDurationMs, 4);

  // The transport: previous chapter, back 10 s, play/pause, forward 30 s, next chapter.
  const int slot = columnW / 5;
  const auto slotX = [&](const int i) { return x + slot * i + slot / 2; };
  iconButton(PlayerSkipPrevious, slotX(0), transportCy, chaptered ? Action::PreviousChapter : Action::PreviousTrack);
  iconButton(PlayerReplay10, slotX(1), transportCy, Action::Back10);
  playButton(slotX(2), transportCy, playRadius, v.finished || v.paused);
  iconButton(PlayerForward30, slotX(3), transportCy, Action::Forward30);
  iconButton(PlayerSkipNext, slotX(4), transportCy, chaptered ? Action::NextChapter : Action::NextTrack);

  // The controls: speed, sleep timer, chapters, output.
  const int controls = 5;
  const int controlSlot = columnW / controls;
  const auto controlX = [&](const int i) { return x + controlSlot * i + controlSlot / 2; };
  const auto textControl = [&](const int i, const std::string& label, const Action action, const bool bold) {
    const int w = renderer.text.getWidth(font, label.c_str(), bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.text.render(font, controlX(i) - w / 2, controlsCy - lineHeight / 2, label.c_str(), true,
                         bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    targets.push_back({controlX(i) - controlSlot / 2, controlsCy - 40, controlSlot, 80, action, 0});
  };
  if (v.speedAvailable) {
    textControl(0, speedText(v.speed), Action::ShowSpeed, v.speed != 1.0f);
  }
  if (v.sleepActive) {
    // Running: what is left instead of the moon, as the app shows it.
    textControl(1, v.sleepAtChapterEnd ? std::string("End ch.") : formatTime(v.sleepRemainingMs), Action::ShowSleep,
                true);
  } else {
    iconButton(PlayerSleep, controlX(1), controlsCy, Action::ShowSleep, 0, 80);
  }
  if (v.bookmarksAvailable) iconButton(PlayerBookmark, controlX(2), controlsCy, Action::ShowBookmarks, 0, 80);
  if (v.music) iconButton(repeatIcon(v.repeat), controlX(2), controlsCy, Action::CycleRepeat, 0, 80);
  if (chaptered) iconButton(PlayerChapters, controlX(3), controlsCy, Action::ShowChapters, 0, 80);
  iconButton(v.output == audiolink::Output::Bluetooth ? PlayerHeadphones : PlayerSpeaker, controlX(4), controlsCy,
             Action::ShowOutput, 0, 80);

  // Whatever is wrong or under way (waiting for headphones, a network error), under the cover.
  std::string status = v.message;
  const char* state = moduleStateName(v);
  if (status.empty() && state && *state && std::strcmp(state, "Playing") != 0 && std::strcmp(state, "Paused") != 0) {
    status = state;
  }
  if (!status.empty() && y + side + 8 + smallLine <= height) {
    renderer.text.render(smallFont, MARGIN, y + side + 4,
                         renderer.text.truncate(smallFont, status.c_str(), side).c_str());
  }
}

void AudioPlayerActivity::renderNowPlayingPortrait(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int titleFont = systemFontIdForPointSize(18);
  const int chapterFont = systemFontIdForPointSize(14);
  const int smallFont = systemFontIdForPointSize(12);
  const int titleLine = renderer.text.getLineHeight(titleFont);
  const int chapterLine = renderer.text.getLineHeight(chapterFont);
  const int smallLine = renderer.text.getLineHeight(smallFont);
  const bool chaptered = v.chapter >= 0;
  // Music: the song's own timeline only (not the album's as well).
  const bool twoBars = !v.music && (chaptered || v.trackCount > 1) && v.bookDurationMs;

  // What goes under the cover, from the bottom up, so the cover gets the rest.
  constexpr int TRANSPORT_ICON = 76;
  constexpr int PLAY_RADIUS = 66;
  constexpr int CONTROL_ICON = 60;
  const int controlsH = 96;
  const int transportH = 2 * PLAY_RADIUS + 24;
  const int barH = 8 + 4 + smallLine + 14;
  const int barsH = barH * (twoBars ? 2 : 1);
  const int textH = 2 * titleLine + chapterLine + 24;
  const int below = textH + barsH + transportH + controlsH + 16;
  const int side = std::max(160, std::min(inner, height - y - MARGIN - below));

  // The cover, centred.
  const int coverX = (width - side) / 2;
  {
    bool drawn = false;
    if (!v.coverPath.empty()) {
      bool onCard = false;
      {
        SdIoMutex::Lock lock;
        onCard = SdMan.exists(v.coverPath.c_str());
      }
      if (onCard) {
        ImageRender::Options options;
        options.cropToFill = true;
        drawn = ImageRender::create(renderer, v.coverPath).render(coverX, y, side, side, options);
      }
    }
    if (drawn) {
      renderer.rectangle.render(coverX, y, side, side, true);
    } else {
      renderer.rectangle.dotted(coverX, y, side, side, true);
    }
  }
  // The menu at the cover's top right, over a white square so it shows on any cover.
  {
    const int mx = coverX + side - 36;
    const int my = y + 36;
    if (!v.music) {  // music has no book menu (books, Audiobookshelf)
      renderer.rectangle.fill(mx - 28, my - 28, 56, 56, false, true);
      iconButton(PlayerMore, mx, my, Action::ShowMenu, 0, 72);
    }
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    // Listening mode at its top left.
    const int lx = coverX + 36;
    renderer.rectangle.fill(lx - 28, my - 28, 56, 56, false, true);
    iconButton(PlayerLock, lx, my, Action::Lock, 0, 72);
#endif
  }
  y += side + 14;

  // The title (up to two lines) and the chapter, centred.
  const auto centred = [&](const int f, const std::string& text, const EpdFontFamily::Style style) {
    const std::string shown = renderer.text.truncate(f, text.c_str(), inner, style);
    renderer.text.render(f, (width - renderer.text.getWidth(f, shown.c_str(), style)) / 2, y, shown.c_str(), true,
                         style);
  };
  std::string first;
  std::string rest = v.title;
  for (size_t at = 0; at <= v.title.size();) {
    const size_t space = v.title.find(' ', at);
    const size_t end = space == std::string::npos ? v.title.size() : space;
    const std::string candidate = v.title.substr(0, end);
    if (renderer.text.getWidth(titleFont, candidate.c_str(), EpdFontFamily::BOLD) > inner) break;
    first = candidate;
    rest = end < v.title.size() ? v.title.substr(end + 1) : "";
    if (space == std::string::npos) break;
    at = space + 1;
  }
  if (first.empty()) {
    first = v.title;
    rest.clear();
  }
  centred(titleFont, first, EpdFontFamily::BOLD);
  y += titleLine;
  if (!rest.empty()) {
    centred(titleFont, rest, EpdFontFamily::BOLD);
    y += titleLine;
  }
  std::string chapterText;
  if (chaptered) {
    chapterText = v.chapterTitle.empty() ? "Chapter " + std::to_string(v.chapter + 1) : v.chapterTitle;
  } else if (v.trackCount > 1) {
    chapterText = "Track " + std::to_string(v.track + 1) + " of " + std::to_string(v.trackCount);
  }
  y += 4;
  if (!chapterText.empty()) {
    centred(chapterFont, chapterText, EpdFontFamily::REGULAR);
    y += chapterLine;
  }
  // Whatever is wrong or under way (waiting for headphones, a network error).
  std::string status = v.message;
  const char* state = moduleStateName(v);
  if (status.empty() && state && *state && std::strcmp(state, "Playing") != 0 && std::strcmp(state, "Paused") != 0) {
    status = state;
  }
  y += 12;

  // The chapter's and the book's progress, full width: elapsed, and what is left at the speed.
  const int barsTop = height - MARGIN - controlsH - transportH - barsH;
  y = std::max(y, barsTop);
  if (!status.empty()) {
    renderer.text.render(systemFontIdForPointSize(10), MARGIN,
                         y - renderer.text.getLineHeight(systemFontIdForPointSize(10)) - 4,
                         renderer.text.truncate(systemFontIdForPointSize(10), status.c_str(), inner).c_str());
  }
  const auto bar = [&](const uint32_t at, const uint32_t total, const int thickness) {
    renderer.rectangle.fill(MARGIN, y, inner, thickness, static_cast<int>(GfxRenderer::FillTone::Gray), true);
    if (total) {
      const int filled = static_cast<int>(static_cast<uint64_t>(inner) * std::min(at, total) / total);
      if (filled > 0) renderer.rectangle.fill(MARGIN, y, filled, thickness, true);
    }
    y += thickness + 4;
    const std::string elapsed = formatTime(at);
    const uint32_t leftMs = total > at ? static_cast<uint32_t>((total - at) / std::max(0.1f, v.speed)) : 0;
    const std::string left = "-" + formatTime(leftMs);
    renderer.text.render(smallFont, MARGIN, y, elapsed.c_str());
    renderer.text.render(smallFont, MARGIN + inner - renderer.text.getWidth(smallFont, left.c_str()), y, left.c_str());
    y += smallLine + 14;
  };
  bar(chaptered ? v.chapterPositionMs : v.positionMs, chaptered ? v.chapterDurationMs : v.durationMs, 8);
  if (twoBars) bar(v.bookPositionMs, v.bookDurationMs, 4);

  // The transport, large: previous chapter, back 10 s, play/pause, forward 30 s, next chapter.
  const int transportCy = y + 12 + PLAY_RADIUS;
  const int slot = inner / 5;
  const auto slotX = [&](const int i) { return MARGIN + slot * i + slot / 2; };
  iconButton(PlayerSkipPrevious, slotX(0), transportCy, chaptered ? Action::PreviousChapter : Action::PreviousTrack, 0,
             slot, TRANSPORT_ICON);
  iconButton(PlayerReplay10, slotX(1), transportCy, Action::Back10, 0, slot, TRANSPORT_ICON);
  playButton(slotX(2), transportCy, PLAY_RADIUS, v.finished || v.paused);
  iconButton(PlayerForward30, slotX(3), transportCy, Action::Forward30, 0, slot, TRANSPORT_ICON);
  iconButton(PlayerSkipNext, slotX(4), transportCy, chaptered ? Action::NextChapter : Action::NextTrack, 0, slot,
             TRANSPORT_ICON);

  // The controls: speed, sleep timer, chapters, output.
  const int controlsCy = height - MARGIN - controlsH / 2;
  const int controlSlot = inner / 5;
  const auto controlX = [&](const int i) { return MARGIN + controlSlot * i + controlSlot / 2; };
  const int controlFont = systemFontIdForPointSize(16);
  const auto textControl = [&](const int i, const std::string& label, const Action action) {
    const int w = renderer.text.getWidth(controlFont, label.c_str(), EpdFontFamily::BOLD);
    renderer.text.render(controlFont, controlX(i) - w / 2, controlsCy - renderer.text.getLineHeight(controlFont) / 2,
                         label.c_str(), true, EpdFontFamily::BOLD);
    targets.push_back({controlX(i) - controlSlot / 2, controlsCy - controlsH / 2, controlSlot, controlsH, action, 0});
  };
  if (v.speedAvailable) textControl(0, speedText(v.speed), Action::ShowSpeed);
  if (v.sleepActive) {
    textControl(1, v.sleepAtChapterEnd ? std::string("End ch.") : formatTime(v.sleepRemainingMs), Action::ShowSleep);
  } else {
    iconButton(PlayerSleep, controlX(1), controlsCy, Action::ShowSleep, 0, controlSlot, CONTROL_ICON);
  }
  if (chaptered)
    iconButton(PlayerChapters, controlX(3), controlsCy, Action::ShowChapters, 0, controlSlot, CONTROL_ICON);
  if (v.bookmarksAvailable) {
    iconButton(PlayerBookmark, controlX(2), controlsCy, Action::ShowBookmarks, 0, controlSlot, CONTROL_ICON);
  }
  // Music has no bookmarks: repeat in their place (off, the album or playlist, the track).
  if (v.music)
    iconButton(repeatIcon(v.repeat), controlX(2), controlsCy, Action::CycleRepeat, 0, controlSlot, CONTROL_ICON);
  iconButton(v.output == audiolink::Output::Bluetooth ? PlayerHeadphones : PlayerSpeaker, controlX(4), controlsCy,
             Action::ShowOutput, 0, controlSlot, CONTROL_ICON);
  (void)font;
}

void AudioPlayerActivity::renderSpeed(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  constexpr int count = static_cast<int>(sizeof(SPEEDS) / sizeof(SPEEDS[0]));
  constexpr int columns = 4;
  const int w = (inner - (columns - 1) * GAP) / columns;
  for (int i = 0; i < count; ++i) {
    const int bx = MARGIN + (i % columns) * (w + GAP);
    const int bY = y + (i / columns) * (BUTTON_HEIGHT + GAP);
    button(bx, bY, w, BUTTON_HEIGHT, speedText(SPEEDS[i]).c_str(), Action::PickSpeed, i,
           std::fabs(SPEEDS[i] - v.speed) < 0.001f);
  }
  y += ((count + columns - 1) / columns) * (BUTTON_HEIGHT + GAP) + GAP;
  renderer.text.render(systemFontIdForPointSize(10), MARGIN, y,
                       "The voice keeps its pitch. Each book remembers its own speed.");
}

void AudioPlayerActivity::renderSleep(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  if (v.sleepActive) {
    // Running: what is left, and -/+, and cancel.
    const std::string left =
        v.sleepAtChapterEnd ? "Pausing at the end of this chapter" : "Pausing in " + formatTime(v.sleepRemainingMs);
    renderer.text.render(font, MARGIN, y, left.c_str(), true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(font) + GAP;
    const int third = (inner - 2 * GAP) / 3;
    if (!v.sleepAtChapterEnd) {
      button(MARGIN, y, third, BUTTON_HEIGHT, "- 5 min", Action::SleepLess);
      button(MARGIN + third + GAP, y, third, BUTTON_HEIGHT, "+ 5 min", Action::SleepMore);
    }
    button(MARGIN + 2 * (third + GAP), y, third, BUTTON_HEIGHT, "Cancel timer", Action::SleepCancel);
    y += BUTTON_HEIGHT + 2 * GAP;
  }
  constexpr int count = static_cast<int>(sizeof(SLEEP_MINUTES) / sizeof(SLEEP_MINUTES[0]));
  constexpr int columns = 4;
  const int w = (inner - (columns - 1) * GAP) / columns;
  for (int i = 0; i < count; ++i) {
    const int minutes = SLEEP_MINUTES[i];
    const std::string label = minutes ? std::to_string(minutes) + " min" : std::string("End of chapter");
    button(MARGIN + (i % columns) * (w + GAP), y + (i / columns) * (BUTTON_HEIGHT + GAP), w, BUTTON_HEIGHT,
           label.c_str(), Action::PickSleep, minutes);
  }
}

void AudioPlayerActivity::renderLocked() {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int inner = width - 2 * MARGIN;
  const int titleFont = systemFontIdForPointSize(18);
  const int textFont = systemFontIdForPointSize(14);
  const int smallFont = systemFontIdForPointSize(12);
  targets.clear();
  renderer.clearScreen();
  const auto centred = [&](const int f, int y, const std::string& text, const EpdFontFamily::Style style) {
    const std::string shown = renderer.text.truncate(f, text.c_str(), inner, style);
    renderer.text.render(f, (width - renderer.text.getWidth(f, shown.c_str(), style)) / 2, y, shown.c_str(), true,
                         style);
    return y + renderer.text.getLineHeight(f);
  };

  // What is playing: the cover and the book, as they were when it locked (nothing updates).
  int y = MARGIN + 24;
  y = centred(titleFont, y, "Listening", EpdFontFamily::BOLD) + 24;
  const int side = std::min(inner, height / 2 - 40);
  drawCover(v.coverPath, (width - side) / 2, y, side);
  y += side + 24;
  y = centred(titleFont, y, v.title, EpdFontFamily::BOLD);
  if (v.chapter >= 0 && !v.chapterTitle.empty()) y = centred(textFont, y + 4, v.chapterTitle, EpdFontFamily::REGULAR);

  // How to get out, at the bottom.
  constexpr int ICON = 48;
  const int lineH = renderer.text.getLineHeight(smallFont);
  int by = height - MARGIN - 4 * lineH - ICON - 24;
  renderer.bitmap.icon(PlayerLock, (width - ICON) / 2, by, ICON, ICON);
  by += ICON + 16;
  by = centred(textFont, by, "Screen and buttons locked", EpdFontFamily::BOLD);
  by = centred(smallFont, by + 4, "To unlock: hold volume down and the AI button", EpdFontFamily::REGULAR);
  by = centred(smallFont, by, "together for a second.", EpdFontFamily::REGULAR);
  centred(smallFont, by + 8, "Headphone buttons still play and pause.", EpdFontFamily::REGULAR);
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}

int AudioPlayerActivity::bookmarkRows() const {
  // Under the Add button, above the pager.
  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  return std::max(1, (pagerTop - (contentTop + BUTTON_HEIGHT + 2 * GAP)) / MARK_ROW_HEIGHT);
}

void AudioPlayerActivity::renderBookmarks(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(12);
  const std::string add = "Add bookmark at " + formatTime(v.bookPositionMs);
  button(MARGIN, y, inner, BUTTON_HEIGHT, add.c_str(), Action::AddBookmark, 0, true);
  y += BUTTON_HEIGHT + 2 * GAP;

  const int count = static_cast<int>(markList.size());
  if (count == 0) {
    paragraph(font, MARGIN, y, inner,
              "No bookmarks in this book yet. Add one to come back to this place; on an Audiobookshelf book it "
              "shows in the app too.");
    return;
  }
  const int rows = bookmarkRows();
  const int buttonsW = 2 * MARK_BUTTON_WIDTH + GAP;
  for (int i = 0; i < rows && marksFirst + i < count; ++i) {
    const int m = marksFirst + i;
    const AudioBookmarks::Mark& mark = markList[m];
    const int rowY = y + i * MARK_ROW_HEIGHT;
    const int textW = inner - buttonsW - GAP;
    const int lineH = renderer.text.getLineHeight(font);
    const int smallH = renderer.text.getLineHeight(smallFont);
    const int textTop = rowY + (MARK_ROW_HEIGHT - lineH - smallH - 4) / 2;
    const std::string title = mark.title.empty() ? std::string("Bookmark") : mark.title;
    renderer.text.render(font, MARGIN, textTop, renderer.text.truncate(font, title.c_str(), textW).c_str(), true,
                         EpdFontFamily::BOLD);
    std::string when = formatTime(mark.ms());
    if (mark.pending != AudioBookmarks::Pending::None) when += "  (not synced yet)";
    renderer.text.render(smallFont, MARGIN, textTop + lineH + 4, when.c_str());
    targets.push_back({0, rowY, MARGIN + textW, MARK_ROW_HEIGHT, Action::OpenBookmark, m});
    const int bY = rowY + (MARK_ROW_HEIGHT - MARK_BUTTON_HEIGHT) / 2;
    const int bX = MARGIN + inner - buttonsW;
    button(bX, bY, MARK_BUTTON_WIDTH, MARK_BUTTON_HEIGHT, "Rename", Action::RenameBookmark, m);
    button(bX + MARK_BUTTON_WIDTH + GAP, bY, MARK_BUTTON_WIDTH, MARK_BUTTON_HEIGHT,
           armedDelete == m ? "Sure?" : "Delete", Action::DeleteBookmark, m, armedDelete == m);
    renderer.line.render(0, rowY + MARK_ROW_HEIGHT - 1, width, rowY + MARK_ROW_HEIGHT - 1, true,
                         LineRender::Style::Dotted);
  }
  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  const int pagerW = (inner - GAP) / 2;
  if (marksFirst > 0) button(MARGIN, pagerTop, pagerW, BUTTON_HEIGHT, "Previous", Action::BookmarksPageUp);
  if (marksFirst + rows < count) {
    button(MARGIN + pagerW + GAP, pagerTop, pagerW, BUTTON_HEIGHT, "Next", Action::BookmarksPageDown);
  }
}

void AudioPlayerActivity::renderMenu(int y) {
  const int inner = renderer.getScreenWidth() - 2 * MARGIN;
  const auto row = [&](const char* label, const Action action) {
    button(MARGIN, y, inner, BUTTON_HEIGHT, label, action);
    y += BUTTON_HEIGHT + GAP;
  };
  row("Books on the card", Action::ShowBooks);
  row("Audiobookshelf", Action::ShowAudiobookshelf);
  row("Listening stats", Action::ShowStats);
  row("Audio output", Action::ShowOutput);
  // Unloads the book or album: until then the audio bar stays on every other screen.
  if (AudioPlayer::view().open) row(AudioPlayer::view().music ? "Close album" : "Close book", Action::CloseBook);
#if !INX_AUDIO_OUTPUT_BH1098
  row("Audio module", Action::ShowAudioModule);
#endif
}

/** Rows of a list view (Chapters): the same count paging and rendering use. */
int AudioPlayerActivity::listRows() const {
  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  return std::max(1, (pagerTop - contentTop) / ROW_HEIGHT);
}

void AudioPlayerActivity::renderChapters(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  const AudioPlayer::View v = AudioPlayer::view();
  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  const int rows = listRows();
  const int count = static_cast<int>(chapterList.size());
  for (int i = 0; i < rows && chaptersFirst + i < count; ++i) {
    const int c = chaptersFirst + i;
    const AudioChapter& chapter = chapterList[c];
    const int rowY = y + i * ROW_HEIGHT;
    const bool current = c == v.chapter;
    // Start time on the right; the title gets the rest of the row.
    const std::string start = formatTime(chapter.startMs);
    const int startW = renderer.text.getWidth(smallFont, start.c_str());
    std::string label =
        (current ? "> " : "") + (chapter.title.empty() ? "Chapter " + std::to_string(c + 1) : chapter.title);
    label = renderer.text.truncate(font, label.c_str(), inner - startW - GAP);
    renderer.text.render(font, MARGIN, rowY + (ROW_HEIGHT - renderer.text.getLineHeight(font)) / 2, label.c_str(), true,
                         current ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.text.render(smallFont, MARGIN + inner - startW,
                         rowY + (ROW_HEIGHT - renderer.text.getLineHeight(smallFont)) / 2, start.c_str());
    renderer.line.render(0, rowY + ROW_HEIGHT - 1, width, rowY + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, rowY, width, ROW_HEIGHT, Action::OpenChapter, c});
  }
  const int pagerW = (inner - GAP) / 2;
  if (chaptersFirst > 0) button(MARGIN, pagerTop, pagerW, BUTTON_HEIGHT, "Previous", Action::ChaptersPageUp);
  if (chaptersFirst + rows < count) {
    button(MARGIN + pagerW + GAP, pagerTop, pagerW, BUTTON_HEIGHT, "Next", Action::ChaptersPageDown);
  }
}

void AudioPlayerActivity::drawCover(const std::string& path, const int x, const int y, const int size) {
  bool onCard = false;
  if (!path.empty()) {
    SdIoMutex::Lock lock;
    onCard = SdMan.exists(path.c_str());
  }
  if (onCard) {
    ImageRender::Options options;
    options.cropToFill = true;
    if (ImageRender::create(renderer, path).render(x, y, size, size, options)) return;
  }
  renderer.rectangle.dotted(x, y, size, size, true);
}

/** Device books shown per page: what fits under the Audiobookshelf button and recent streams. */
int AudioPlayerActivity::bookRows(const int top) const {
  const int labelH = 40;
  int used = BUTTON_HEIGHT + 2 * GAP;
  if (!recent.empty()) used += labelH + static_cast<int>(recent.size()) * COVER_ROW_HEIGHT + GAP;
  used += labelH;
  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  return std::max(1, (pagerTop - top - used) / COVER_ROW_HEIGHT);
}

void AudioPlayerActivity::renderBooks(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  const int top = y;

  // Audiobookshelf, its download queue (with how many books are in it), and listening stats.
  const int third = (inner - 2 * GAP) / 3;
  button(MARGIN, y, third, BUTTON_HEIGHT, "Audiobookshelf", Action::ShowAudiobookshelf);
  const size_t queued = AbsQueue::entries().size();
  const std::string downloads = queued ? "Downloads (" + std::to_string(queued) + ")" : "Downloads";
  button(MARGIN + third + GAP, y, third, BUTTON_HEIGHT, downloads.c_str(), Action::ShowDownloads);
  button(MARGIN + 2 * (third + GAP), y, inner - 2 * (third + GAP), BUTTON_HEIGHT, "Stats", Action::ShowStats);
  y += BUTTON_HEIGHT + 2 * GAP;

  const auto label = [&](const char* text) {
    renderer.text.render(smallFont, MARGIN, y + 8, text, true, EpdFontFamily::BOLD);
    y += 40;
  };
  const int cover = COVER_ROW_HEIGHT - 2 * COVER_INSET;
  const int textX = MARGIN + cover + GAP;
  const int textW = inner - cover - GAP;
  const auto bookRow = [&](const std::string& coverPath, const std::string& title, const std::string& info,
                           const bool current, const Action action, const int index) {
    drawCover(coverPath, MARGIN, y + COVER_INSET, cover);
    renderer.text.render(font, textX, y + 10,
                         renderer.text.truncate(font, ((current ? "> " : "") + title).c_str(), textW).c_str(), true,
                         EpdFontFamily::BOLD);
    if (!info.empty()) {
      renderer.text.render(smallFont, textX, y + 16 + renderer.text.getLineHeight(font),
                           renderer.text.truncate(smallFont, info.c_str(), textW).c_str());
    }
    renderer.line.render(0, y + COVER_ROW_HEIGHT - 1, width, y + COVER_ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, y, width, COVER_ROW_HEIGHT, action, index});
    y += COVER_ROW_HEIGHT;
  };
  const AudioPlayer::View v = AudioPlayer::view();

  if (!recent.empty()) {
    label("RECENT");
    for (size_t i = 0; i < recent.size(); ++i) {
      const AudioPlayer::RecentAudiobook& r = recent[i];
      std::string info;
      if (r.durationMs) info = std::to_string(static_cast<int>(100ull * r.positionMs / r.durationMs)) + "%";
      if (!r.author.empty()) info += (info.empty() ? "" : "  -  ") + r.author;
      if (r.path.empty()) info += info.empty() ? "Streams" : "  -  streams";
      bookRow(r.coverPath, r.title, info, v.open && v.title == r.title, Action::ResumeRecent, static_cast<int>(i));
    }
    y += GAP;
  }

  label("ON THIS DEVICE");
  if (books.empty()) {
    renderer.text.render(font, MARGIN, y, "No audiobooks on the device.");
    y += renderer.text.getLineHeight(font) + GAP;
    renderer.text.render(smallFont, MARGIN, y, "Download them from Audiobookshelf, or copy them to");
    y += renderer.text.getLineHeight(smallFont) + 4;
    renderer.text.render(smallFont, MARGIN, y, "/audiobooks: one .m4b/.m4a/.mp3 file or folder per book.");
    return;
  }
  const int rows = bookRows(top);
  for (int i = 0; i < rows && booksFirst + i < static_cast<int>(books.size()); ++i) {
    const int n = booksFirst + i;
    const AudioPlayer::Book& book = books[n];
    const bool current = v.open && !v.remote && book.title == v.title;
    bookRow(n < static_cast<int>(bookCovers.size()) ? bookCovers[n] : "", book.title,
            book.absItemId.empty() ? "" : "From Audiobookshelf", current, Action::OpenBook, n);
  }

  const int pagerTop = renderer.getScreenHeight() - BUTTON_HEIGHT - 2 * GAP;
  const int pagerW = (inner - GAP) / 2;
  if (booksFirst > 0) button(MARGIN, pagerTop, pagerW, BUTTON_HEIGHT, "Previous", Action::BooksPageUp);
  if (booksFirst + rows < static_cast<int>(books.size())) {
    button(MARGIN + pagerW + GAP, pagerTop, pagerW, BUTTON_HEIGHT, "Next", Action::BooksPageDown);
  }
}

int AudioPlayerActivity::paragraph(const int fontId, const int x, int y, const int maxWidth, const std::string& text) {
  const int lineHeight = renderer.text.getLineHeight(fontId);
  std::string line;
  const auto flush = [&] {
    renderer.text.render(fontId, x, y, renderer.text.truncate(fontId, line.c_str(), maxWidth).c_str());
    y += lineHeight;
    line.clear();
  };
  for (size_t at = 0; at < text.size();) {
    const size_t space = text.find(' ', at);
    const std::string word = text.substr(at, space == std::string::npos ? std::string::npos : space - at);
    at = space == std::string::npos ? text.size() : space + 1;
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (!line.empty() && renderer.text.getWidth(fontId, candidate.c_str()) > maxWidth) {
      flush();
      line = word;
    } else {
      line = candidate;
    }
  }
  if (!line.empty()) flush();
  return y;
}

void AudioPlayerActivity::renderOutput(int y) {
  const AudioPlayer::View v = AudioPlayer::view();
#if INX_AUDIO_OUTPUT_BH1098
  const AudioLink::ModuleStatus module = AudioOutput::status();  // the board's audio chip
#else
  const AudioLink::ModuleStatus module = AudioLink::status();
#endif
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);

  if (v.output == UsbAudioSink::USB_HEADPHONES) {
    y = paragraph(font, MARGIN, y, inner, "USB headphones") + GAP;
    paragraph(smallFont, MARGIN, y, inner,
              "The book plays through the USB audio adapter on the USB-C port. Unplug it and plug in the audio "
              "module for Bluetooth or its wired output.");
    return;
  }
  if (!module.valid) {
    y = paragraph(font, MARGIN, y, inner, "Waiting for the audio module...") + GAP;
    paragraph(smallFont, MARGIN, y, inner,
              "Plug it, or a USB audio adapter for wired headphones, into the USB-C port.");
    return;
  }

  const Action actions[3] = {Action::UseBluetooth, Action::UseWired, Action::UseTest};
  const audiolink::Output outputs[3] = {audiolink::Output::Bluetooth, audiolink::Output::I2s, audiolink::Output::Null};
#if INX_AUDIO_OUTPUT_BH1098
  const char* labels[3] = {"Bluetooth headphones", "Speaker", ""};
  constexpr int outputCount = 2;
#else
  const char* labels[3] = {"Bluetooth headphones", "Wired (DAC on the module)", "Test (no sound)"};
  constexpr int outputCount = 3;
#endif
  for (int i = 0; i < outputCount; ++i) {
    button(MARGIN, y, inner, BUTTON_HEIGHT, labels[i], actions[i], 0, v.output == outputs[i]);
    y += BUTTON_HEIGHT + GAP;
  }
#if INX_AUDIO_OUTPUT_BH1098
  // Pairing lives with the page turners, in Settings -> Bluetooth -> Headphones.
  y += GAP;
  const std::string headphones = std::string("Headphones: ") + btStateName(v.btState);
  y = paragraph(smallFont, MARGIN, y, inner, headphones) + GAP;
  y = paragraph(smallFont, MARGIN, y, inner,
                "Pair headphones in Settings > Bluetooth > Headphones. Paired headphones connect when a book plays; "
                "if they do not come within 10 seconds, the book plays on the speaker.") +
      2 * GAP;
  // The chip can get stuck (no sound, or garbled sound) and restarting the reader does not reset it.
  button(MARGIN, y, inner, BUTTON_HEIGHT, "Reset audio chip", Action::ResetAudioChip);
  y += BUTTON_HEIGHT + GAP;
  paragraph(smallFont, MARGIN, y, inner,
            "For no sound or garbled sound: switches the audio chip off and on, then reconnects the headphones.");
  return;
#endif
  if (v.output != audiolink::Output::Bluetooth) return;

  y += GAP;
  const bool remembered = module.status.btAddress[0] | module.status.btAddress[1] | module.status.btAddress[2] |
                          module.status.btAddress[3] | module.status.btAddress[4] | module.status.btAddress[5];
  std::string state = std::string("Headphones: ") + btStateName(v.btState);
  if (remembered) state += " (" + formatAddress(module.status.btAddress) + ")";
  y = paragraph(smallFont, MARGIN, y, inner, state) + GAP;

  const int halfW = (inner - GAP) / 2;
  button(MARGIN, y, halfW, BUTTON_HEIGHT, scanning ? "Stop scan" : "Scan", Action::ToggleScan, 0, scanning);
  if (remembered) button(MARGIN + halfW + GAP, y, halfW, BUTTON_HEIGHT, "Forget", Action::Forget);
  y += BUTTON_HEIGHT + GAP;

  if (scanning) {
    y = paragraph(smallFont, MARGIN, y, inner, "Put the headphones in pairing mode, then tap them below.") + GAP;
  }

  const auto devices = AudioLink::btDevices();
  const int bottom = renderer.getScreenHeight() - GAP;
  for (size_t i = 0; i < devices.size() && y + ROW_HEIGHT <= bottom; ++i) {
    char line[80];
    snprintf(line, sizeof(line), "%s  (%d dBm)", devices[i].name.empty() ? "(no name)" : devices[i].name.c_str(),
             devices[i].rssi);
    renderer.text.render(font, MARGIN, y + (ROW_HEIGHT - renderer.text.getLineHeight(font)) / 2,
                         renderer.text.truncate(font, line, inner).c_str());
    renderer.line.render(0, y + ROW_HEIGHT - 1, width, y + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, y, width, ROW_HEIGHT, Action::Connect, static_cast<int>(i)});
    y += ROW_HEIGHT;
  }
}

#endif  // INX_HAS_AUDIO_MODULE
