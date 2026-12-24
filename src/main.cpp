/**
 * @file main.cpp
 * @brief Firmware entry point, globals, and activity bootstrap.
 */

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
#include <nvs.h>
#endif
#include <Arduino.h>

#include <atomic>
#include <esp_heap_caps.h>
#if FREEINK_CAP_BLE_HID_HOST
#include <BleKeyboardHost.h>
#endif
#include <GfxRenderer.h>
#include <ImageDisplayCache.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <SDCardManager.h>
#include <SPI.h>
#ifndef SIMULATOR
#include <esp_system.h>
#endif

#include <cstring>
#include <cstdlib>
#include <functional>
#include <new>
#include <string>
#include <tuple>
#include <type_traits>

#include "activity/network/CalibreConnectActivity.h"
#include "activity/network/HotspotActivity.h"
#include "activity/network/LocalNetworkActivity.h"
#include "activity/page/Library.h"
#include "activity/page/BookDetailsActivity.h"
#include "activity/page/Home.h"
#include "activity/page/HomeSubPage.h"
#include "activity/page/Search.h"
#include "activity/page/Settings.h"
#include "activity/page/Statistics.h"
#include "activity/page/HeatmapReport.h"
#include "activity/page/SyncActivity.h"
#include "activity/settings/StoreActivity.h"
#include "activity/settings/AppsActivity.h"
#include "activity/reader/ImageViewerActivity.h"
#include "activity/reader/ReaderActivity.h"
#include "activity/system/BootActivity.h"
#include "activity/system/SleepActivity.h"
#include "activity/util/KeyboardEntryActivity.h"
#include "network/DnsFallback.h"
#include "system/AudioBar.h"
#include "activity/util/FullScreenMessageActivity.h"
#include "DeviceRuntime.h"
#include "state/ReaderSetting.h"
#include "state/SystemSetting.h"
#if INX_HAS_AUDIO_MODULE
#include "abs/AbsClient.h"
#include "abs/AbsCovers.h"
#include "abs/AbsDownloader.h"
#include "abs/AbsMatch.h"
#include "abs/AbsQueue.h"
#include "abs/AbsWifi.h"
#include "activity/page/AudiobookDetailsActivity.h"
#include "system/ListeningLock.h"
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
void metalioWifiPreinit();
#endif
#include "activity/settings/AbsActivity.h"
#include "activity/settings/AudioPlayerActivity.h"
#include "activity/settings/PlexActivity.h"
#include "plex/PlexClient.h"
#if INX_HAS_PUZZLES
#include "activity/settings/GamesMenuActivity.h"
#if INX_HAS_GAMES
#include "games/GameBoyActivity.h"
#include "games/PanelScanTest.h"
#include "games/metalio/ControllerTest.h"
#include "games/metalio/GameModeMetalio.h"
#include "games/metalio/GameAudioStopActivity.h"
#endif
#include "activity/settings/PuzzleActivity.h"
#endif
#if INX_HAS_IF
#include "activity/settings/IfLibraryActivity.h"
#include "activity/settings/IfPlayActivity.h"
#include "activity/settings/IfdbActivity.h"
#endif
#include "activity/settings/ListeningStatsActivity.h"
#include "system/AudioLink.h"
#include "system/AudioModule.h"
#include "system/AudioPlayer.h"
#endif
#if FREEINK_CAP_USB_MSC
#include "activity/network/UsbFileTransferActivity.h"
#include "system/UsbSessionTrace.h"
#endif
#include "system/FontManager.h"
#include "system/Fonts.h"
#include "system/Frontlight.h"
#include "system/GlobalGestureHandler.h"
#include "system/MappedInputManager.h"
#include "system/ScreenComponents.h"
#include "util/Screenshot.h"
#if FREEINK_CAP_BLE_HID_HOST
#include "system/BleMapping.h"
#include "system/Bluetooth.h"
#endif
#include "system/PluginManager.h"
#include "util/LibraryIndexRefresh.h"
#include "util/SdIoMutex.h"
#include "util/StringUtils.h"

#ifdef SIMULATOR
extern HalDisplay display;
extern HalGPIO gpio;
#else
HalDisplay display;
HalGPIO gpio;
#endif
MappedInputManager input(gpio);
GfxRenderer renderer(display);
GfxRenderer& render = renderer;
GlobalGestureHandler globalGestureHandler(renderer);

Activity* currentActivity = nullptr;
bool sdCardAvailable = false;
bool activityLoopRunning = false;
std::function<void()> deferredActivitySwitch;

namespace {
bool isHomeActivity(const Activity* activity) {
  return activity && std::strcmp(activity->getName(), "Home") == 0;
}

#if INX_HAS_AUDIO_MODULE
/** Screens where the Audiobookshelf library refresh may run: none of them uses the network for its own work. */
bool isAbsSyncScreen(const Activity* activity) {
  // The screen actually shown: the OPDS browser, for one, is Apps > OPDS servers > browser.
  for (int depth = 0; activity && activity->activeChild() && depth < 8; ++depth) activity = activity->activeChild();
  if (!activity) return false;
  static constexpr const char* kScreens[] = {"Home", "Library", "BaseLibrary", "Apps", "AudioPlayer", "Audiobookshelf"};
  for (const char* name : kScreens) {
    if (std::strcmp(activity->getName(), name) == 0) return true;
  }
  return false;
}
#endif

bool isBookReaderActivity(const Activity* activity) {


  return activity && std::strcmp(activity->getName(), "Reader") == 0;
}

bool isSettingsActivity(const Activity* activity) {
  return activity && std::strcmp(activity->getName(), "Settings") == 0;
}
}

unsigned long t1 = 0;
unsigned long t2 = 0;

void waitForPowerRelease();
void enterDeepSleep();
void onGoToHome();
void openSearchFromCallback(std::function<void()> returnToCaller);
void onSelectBook(const std::string& path);
void onGoToStatistics();
void onGoToHeatmapReport(HomeTheme::HeatmapView view);
void openHomeSubPage(HomeSubPage::Section section);
void openBookDetails(const std::string& bookPath, const std::string& cachePath,
                     const std::string& libraryPath);
void openDictionaryLookupKeyboard();
void openDictionaryLookup(const std::string& word);
void openDictionaryLookupFromDetails(const std::string& word, const std::string& bookPath,
                                     const std::string& cachePath, std::function<void()> returnToCaller);
void onGoToFileTransfer();
void onGoToSettings();
void onGoToStore();
void onGoToApps();
void onGoToLibrary(const std::string& path = "/");
void onGoToPluginLibrary();
void setupDisplayAndFonts();
void onNetworkModeSelected(NetworkMode mode);
void openReaderFromCallback(const std::string& path, std::function<void()> returnToCaller);
void openReaderFromCallback(const std::string& path, std::function<void()> returnToCaller, int spineIndex,
                            int pageNumber);
bool handleGlobalPowerRefresh();

namespace {
constexpr unsigned long kPowerDownRestartHoldMs = 2000;
constexpr unsigned long kPowerLongPressMs = 400;

const char* buttonName(const uint8_t button) {
  static constexpr const char* kNames[] = {"Back", "Confirm", "Left", "Right", "Up", "Down", "Power"};
  return button < (sizeof(kNames) / sizeof(kNames[0])) ? kNames[button] : "Unknown";
}

void logButtonEdges() {
  for (uint8_t button = HalGPIO::BTN_BACK; button <= HalGPIO::BTN_POWER; ++button) {
    if (gpio.wasPressed(button)) {
      INX_SERIAL.printf("[INPUT][BUTTON] %s(index=%u) pressed\n", buttonName(button), button);
    }
    if (gpio.wasReleased(button)) {
      INX_SERIAL.printf("[INPUT][BUTTON] %s(index=%u) released held_ms=%lu\n", buttonName(button), button,
                        gpio.getHeldTime());
    }
  }
}

#if FREEINK_CAP_BLE_HID_HOST
bool pollBluetoothInput() {
  if (!bluetoothEnabled()) return false;
  BleHid.poll();





  constexpr unsigned long kPageTurnDebounceMs = 250;
  static uint8_t lastRoutedAction = 0;
  static unsigned long lastRoutedAtMs = 0;
  const auto routePageTurn = [&](const ble_mapping::Action action, const uint32_t code, const char* source) {
    const unsigned long now = millis();
    const uint8_t actionValue = static_cast<uint8_t>(action);
    if (lastRoutedAction == actionValue && now - lastRoutedAtMs < kPageTurnDebounceMs) {
      INX_SERIAL.printf("[BLE] suppress duplicate action=%s code=%06lX source=%s age=%lu ms\n",
                        action == ble_mapping::Action::NextPage ? "NEXT" : "PREVIOUS",
                        static_cast<unsigned long>(code), source, now - lastRoutedAtMs);
      return false;
    }
    lastRoutedAction = actionValue;
    lastRoutedAtMs = now;
    input.injectButtonEdge(action == ble_mapping::Action::NextPage ? MappedInputManager::Button::PageForward
                                                                    : MappedInputManager::Button::PageBack);
    return true;
  };

  static int lastBleState = -1;
  const int bleState = (BleHid.isRunning() ? 1 : 0) | (BleHid.isConnecting() ? 2 : 0) |
                       (BleHid.isConnected() ? 4 : 0) | (BleHid.isScanning() ? 8 : 0);
  if (bleState != lastBleState) {
    lastBleState = bleState;
    INX_SERIAL.printf("[BLE] state running=%d connecting=%d connected=%d scanning=%d addr=%s name=%s\n",
                      BleHid.isRunning() ? 1 : 0, BleHid.isConnecting() ? 1 : 0, BleHid.isConnected() ? 1 : 0,
                      BleHid.isScanning() ? 1 : 0, BleHid.connectedAddr(), BleHid.connectedName());
  }

  if (!isBookReaderActivity(currentActivity)) {
    static const char* lastIgnoredActivity = nullptr;
    const char* activityName = currentActivity ? currentActivity->getName() : "(none)";
    if (activityName != lastIgnoredActivity) {
      lastIgnoredActivity = activityName;
      INX_SERIAL.printf("[BLE] input target activity=%s (page turns disabled here)\n", activityName);
    }
    if (!ble_mapping::learningActive()) {
      freeink::RawButtonEvent raw;
      while (BleHid.popRawButton(raw)) {
        INX_SERIAL.printf("[BLE] nonreader raw pressed=%d rest=%d code=%06lX report=%u byte=%u value=%02X key=%02X mods=%02X\n",
                          raw.pressed ? 1 : 0, raw.wasRest ? 1 : 0, static_cast<unsigned long>(raw.code()),
                          raw.reportId, raw.byteIndex, raw.value, raw.keycode, raw.mods);
      }
      freeink::KeyEvent key;
      while (BleHid.popKey(key)) {
        INX_SERIAL.printf("[BLE] nonreader key pressed=%d key=%02X mods=%02X special=%u ch=%02X\n",
                          key.pressed ? 1 : 0, key.keycode, key.mods, static_cast<unsigned>(key.special),
                          static_cast<unsigned char>(key.ch));
      }
    }
    return false;
  }

  bool pageTurn = false;
  bool sawRawPress = false;
  freeink::RawButtonEvent event;
  while (BleHid.popRawButton(event)) {
    if (!event.pressed || event.wasRest) continue;
    sawRawPress = true;
    INX_SERIAL.printf("[BLE] raw press code=%06lX report=%u byte=%u value=%02X key=%02X mods=%02X\n",
                      static_cast<unsigned long>(event.code()), event.reportId, event.byteIndex, event.value,
                      event.keycode, event.mods);

    ble_mapping::Action action = ble_mapping::lookup(BleHid.connectedAddr(), event.code());
    if (action == ble_mapping::Action::None && event.mods == 0) {

      switch (event.keycode) {
        case 0x4F:
        case 0x51:
        case 0x4E:
        case 0x28:
        case 0x2C:
          action = ble_mapping::Action::NextPage;
          break;
        case 0x50:
        case 0x52:
        case 0x4B:
        case 0x2A:
          action = ble_mapping::Action::PreviousPage;
          break;
        default:
          break;
      }
    }

    if (action == ble_mapping::Action::NextPage) {
      INX_SERIAL.printf("[BLE] route code=%06lX action=NEXT inject=PageForward activity=%s\n",
                        static_cast<unsigned long>(event.code()), currentActivity ? currentActivity->getName() : "(none)");
      pageTurn = routePageTurn(action, event.code(), "raw") || pageTurn;
    } else if (action == ble_mapping::Action::PreviousPage) {
      INX_SERIAL.printf("[BLE] route code=%06lX action=PREVIOUS inject=PageBack activity=%s\n",
                        static_cast<unsigned long>(event.code()), currentActivity ? currentActivity->getName() : "(none)");
      pageTurn = routePageTurn(action, event.code(), "raw") || pageTurn;
    } else {
      INX_SERIAL.printf("[BLE] route code=%06lX action=NONE activity=%s\n",
                        static_cast<unsigned long>(event.code()), currentActivity ? currentActivity->getName() : "(none)");
    }
  }




  freeink::KeyEvent key;
  while (BleHid.popKey(key)) {
    INX_SERIAL.printf("[BLE] key pressed=%d key=%02X mods=%02X special=%u ch=%02X\n", key.pressed ? 1 : 0,
                      key.keycode, key.mods, static_cast<unsigned>(key.special),
                      static_cast<unsigned char>(key.ch));
    if (sawRawPress || !key.pressed || key.mods != 0) continue;
    if (key.special == freeink::SpecialKey::Right || key.special == freeink::SpecialKey::Down ||
        key.special == freeink::SpecialKey::PageDown || key.special == freeink::SpecialKey::Enter || key.ch == ' ') {
      const uint32_t code = 0x80000000UL | static_cast<uint32_t>(key.keycode) |
                            (static_cast<uint32_t>(key.mods) << 8) |
                            (static_cast<uint32_t>(key.special) << 16);
      pageTurn = routePageTurn(ble_mapping::Action::NextPage, code, "decoded") || pageTurn;
    } else if (key.special == freeink::SpecialKey::Left || key.special == freeink::SpecialKey::Up ||
               key.special == freeink::SpecialKey::PageUp || key.special == freeink::SpecialKey::Backspace) {
      const uint32_t code = 0x80000000UL | static_cast<uint32_t>(key.keycode) |
                            (static_cast<uint32_t>(key.mods) << 8) |
                            (static_cast<uint32_t>(key.special) << 16);
      pageTurn = routePageTurn(ble_mapping::Action::PreviousPage, code, "decoded") || pageTurn;
    }
  }
  return pageTurn;
}

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
/** Whether a page-turner remote is saved (BleKeyboardHost's bond list, NVS "freeink-hid"), without starting BLE. */
bool hasSavedBleRemote() {
  nvs_handle_t handle;
  if (nvs_open("freeink-hid", NVS_READONLY, &handle) != ESP_OK) return false;  // never paired
  uint8_t count = 0;
  const bool saved = nvs_get_u8(handle, "n", &count) == ESP_OK && count > 0;
  nvs_close(handle);
  return saved;
}
#endif

void startBluetoothAfterFirstFrame(Activity* activityBeforeLoop) {
  static bool startupAttempted = false;
  if (startupAttempted || activityBeforeLoop == nullptr) return;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Page-turner BLE takes ~50 KB of the S31's internal RAM and cannot be stopped again (the
  // controller asserts on deinit), which leaves Wi-Fi too little to stream an audiobook. It starts
  // with the first book read, where a remote turns pages, not at boot. Headphones use the audio
  // chip's own Bluetooth and do not need it.
  if (!isBookReaderActivity(activityBeforeLoop)) return;
  // Only for a remote that has been paired: with none saved, the stack would take its RAM to wait for
  // nothing (and failed for want of it). Pairing in Settings > Bluetooth starts it as before.
  startupAttempted = true;
  if (!hasSavedBleRemote()) {
    INX_SERIAL.printf("[BLE] no page-turner remote paired: Bluetooth not started\n");
    return;
  }
#else
  if (!isHomeActivity(activityBeforeLoop) && !isBookReaderActivity(activityBeforeLoop)) return;
#endif

  startupAttempted = true;
  startBluetooth();
}
#endif

}

template <typename T>
auto storeSwitchArgument(T&& value) {
  using Value = std::remove_cv_t<std::remove_reference_t<T>>;
  if constexpr (std::is_same_v<Value, GfxRenderer> || std::is_same_v<Value, MappedInputManager>) {
    return std::ref(value);
  } else {
    return std::decay_t<T>(std::forward<T>(value));
  }
}

template <typename T>
decltype(auto) useSwitchArgument(T&& value) {
  return std::forward<T>(value);
}

template <typename T>
T& useSwitchArgument(std::reference_wrapper<T> value) {
  return value.get();
}

/**
 * @brief Switches the current activity using standard heap allocation.
 *
 * A navigation callback can run from inside a child activity's loop. In that
 * case the current activity must remain alive until that loop returns; deleting
 * it inline makes its parent loop continue through freed memory.
 */
template <typename T, typename... Args>
void switchTo(Args&&... args) {
  if (activityLoopRunning) {
    auto stored = std::make_tuple(storeSwitchArgument(std::forward<Args>(args))...);
    deferredActivitySwitch = [stored = std::move(stored)]() mutable {
      std::apply(
          [](auto&&... values) {
            switchTo<T>(useSwitchArgument(std::forward<decltype(values)>(values))...);
          },
          std::move(stored));
    };
    return;
  }

  ScreenComponents::resetPageHeaderBackButton();
  DeviceRuntime::beforeActivitySwitch(display, renderer, input);
  if (currentActivity) {
    currentActivity->onExit();
#ifdef SIMULATOR



#else
    delete currentActivity;
#endif
    currentActivity = nullptr;
  }







  input.discardPendingButtonEdges();
  input.discardPendingTouchTap();
  input.discardPendingSwipe();
  input.ignoreCurrentTouch();

  currentActivity = new T(std::forward<Args>(args)...);
#ifdef SIMULATOR
  INX_SERIAL.printf("[%lu] [SIM] Activity: %s\n", millis(), currentActivity->getName());
#endif
  // The audio bar keeps its rows (or gives them back) before the screen lays out its first frame.
  AudioBar::beforeEnter(currentActivity);
  currentActivity->onEnter();
}

/** @brief Navigates to the new empty Home page. */
void onGoToHome() {
  switchTo<Home>(render, input);
}

void openSearchFromCallback(std::function<void()> returnToCaller) {
  switchTo<Search>(render, input, std::move(returnToCaller));
}

bool isExportedNoteImage(const std::string& path) {
  constexpr const char* root = "/Bookmarks & Annotations";
  const size_t rootLen = strlen(root);
  const bool inRoot = path.compare(0, rootLen, root) == 0 && (path.size() == rootLen || path[rootLen] == '/');
  return inRoot && (StringUtils::checkFileExtension(path, ".bmp") || StringUtils::checkFileExtension(path, ".jpg") ||
                    StringUtils::checkFileExtension(path, ".jpeg") || StringUtils::checkFileExtension(path, ".png"));
}

/**
 * @brief Opens the reader activity and returns to the library when closed.
 */
void openReaderFromCallback(const std::string& path, std::function<void()> returnToCaller) {
  openReaderFromCallback(path, std::move(returnToCaller), -1, -1);
}

void openReaderFromCallback(const std::string& path, std::function<void()> returnToCaller, const int spineIndex,
                            const int pageNumber) {
  const std::string pathCopy = path;
  INX_SERIAL.printf("[%lu] [READER-OPEN] request path=%s spine=%d page=%d\n", millis(), pathCopy.c_str(), spineIndex,
                    pageNumber);
  if (isExportedNoteImage(pathCopy)) {
    switchTo<ImageViewerActivity>(render, input, pathCopy, std::move(returnToCaller));
    return;
  }
  switchTo<ReaderActivity>(render, input, pathCopy,
                           [returnToCaller](const std::string&) {
                             if (returnToCaller) returnToCaller();
                           },
                           spineIndex, pageNumber);
}

/**
 * @brief Callback wrapper for selecting a book to read.
 */
void onSelectBook(const std::string& path) {
  openReaderFromCallback(path, [] { onGoToHome(); });
}

/**
 * @brief Navigates to the statistics activity.
 */
void onGoToStatistics() {
  if (SETTINGS.disableStatistics != 0) return;
  switchTo<Statistics>(render, input, [] { onGoToHome(); });
}

void onGoToHeatmapReport(const HomeTheme::HeatmapView view) {
  switchTo<HeatmapReport>(render, input, view, [] { onGoToHome(); });
}

#if INX_HAS_AUDIO_MODULE
void onGoToAudiobooksFrom(const std::function<void()>& onBack);
void onGoToAudiobooks();
void onOpenMusicDownloads();
void onGoToMusic() {
  // Back from Now Playing returns here.
  switchTo<PlexActivity>(
      render, input, [] { onGoToHome(); }, [] { onGoToAudiobooksFrom([] { onGoToMusic(); }); },
      [] { onOpenMusicDownloads(); });
}

/** The download queue (audiobooks and Plex music), opened from Music: back returns there. */
void onOpenMusicDownloads() {
  switchTo<AbsActivity>(render, input, [] { onGoToMusic(); }, [] { onGoToAudiobooks(); }, "", true);
}
#endif

#if INX_HAS_PUZZLES
/** The Games menu (Apps): each puzzle opens from it and comes back to it. */
void onGoToGames() {
  switchTo<GamesMenuActivity>(render, input, [] { onGoToHome(); });
}

#if INX_HAS_GAMES
/** Games -> Game Boy: the ROMs in /Games; back returns to Games. */
void onGoToGameBoy() {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Game mode restarts into its own loop, which does not run the player: an audiobook or music that
  // is loaded (playing or paused) stops first, once the user says so.
  const AudioPlayer::View audio = AudioPlayer::view();
  if (audio.open) {
    switchTo<GameAudioStopActivity>(
        render, input, audio.title,
        [] {
          AudioPlayer::stop();  // saves the place
          GameModeMetalio::launch();
        },
        [] { onGoToGames(); });
    return;
  }
  GameModeMetalio::launch();  // restarts into game mode, which has its own menu and game chooser
#else
  switchTo<GameBoyActivity>(render, input, [] { onGoToGames(); });
#endif
}
#endif

#if INX_HAS_IF
/** Games -> Stories: interactive fiction on the card. */
void onGoToStories() {
  switchTo<IfLibraryActivity>(render, input, [] { onGoToGames(); });
}

/** Stories -> Find stories: the Interactive Fiction Database. */
void onGoToIfdb() {
  switchTo<IfdbActivity>(render, input, [] { onGoToStories(); });
}

/** A story: leaving it restarts the reader into Stories (IfEngine), so onClose is not reached. */
void onPlayStory(const std::string& path, const std::string& title) {
  switchTo<IfPlayActivity>(render, input, path, title, [] { onGoToStories(); });
}
#endif

/** A puzzle from the collection (PuzzleGames.h); back returns to the Games menu. */
void onGoToPuzzle(const PuzzleGame& game) {
  switchTo<PuzzleActivity>(render, input, game, [] { onGoToGames(); });
}
#endif

#if INX_HAS_AUDIO_MODULE
void onGoToAudiobooks() {
  switchTo<AudioPlayerActivity>(render, input, [] { onGoToHome(); });
}

/** An audiobook's details (Library > Audiobooks, long-press); back returns to the Library. */
void onGoToAudiobookDetails(const std::string& path) {
  switchTo<AudiobookDetailsActivity>(render, input, path, [] { onGoToLibrary("/"); });
}

/** The player (its open book's Now Playing), and where back goes from it. */
void onGoToAudiobooksFrom(const std::function<void()>& onBack) { switchTo<AudioPlayerActivity>(render, input, onBack); }

/** Audiobook listening stats, from the Audiobooks page; back returns to that page. */
void onGoToListeningStats() {
  switchTo<ListeningStatsActivity>(render, input,
                                   [] { switchTo<AudioPlayerActivity>(render, input, [] { onGoToHome(); }, true); });
}

/** The listening stats from the Home Listening Stats widget; back returns Home. */
void onGoToListeningStatsFromHome() {
  switchTo<ListeningStatsActivity>(render, input, [] { onGoToHome(); });
}

/** The listening stats from the Statistics page (its Listening entry); back returns there. */
void onGoToListeningStatsFromStatistics() {
  switchTo<ListeningStatsActivity>(render, input, [] { onGoToStatistics(); });
}

/** The T5's Audio module page; there is no module here, so the player stays. */
void onGoToAudioModule() { onGoToAudiobooks(); }

void onGoToAudiobookshelf() {
  switchTo<AbsActivity>(render, input, [] { onGoToAudiobooks(); }, [] { onGoToAudiobooks(); });
}

/** Opens the Audiobookshelf download queue (the Audiobooks page). */
void onOpenAbsDownloads() {
  switchTo<AbsActivity>(render, input, [] { onGoToAudiobooks(); }, [] { onGoToAudiobooks(); }, "", true);
}

/** Opens Audiobookshelf on a recently streamed book and plays it (the Audiobooks page). */
void onResumeAudiobookshelf(const std::string& itemId) {
  switchTo<AbsActivity>(render, input, [] { onGoToAudiobooks(); }, [] { onGoToAudiobooks(); }, itemId);
}
#endif

void openHomeSubPage(const HomeSubPage::Section section) {
  switchTo<HomeSubPage>(render, input, section, [] { onGoToHome(); });
}

void openHomeBookDetails(const std::string& bookPath, const std::string& cachePath) {
  switchTo<BookDetailsActivity>(render, input, bookPath, cachePath, [] { onGoToHome(); });
}

void openBookDetails(const std::string& bookPath, const std::string& cachePath,
                     const std::string& libraryPath) {
  switchTo<BookDetailsActivity>(render, input, bookPath, cachePath,
                                [libraryPath] { onGoToLibrary(libraryPath); });
}

void openDictionaryLookup(const std::string& word) {
  switchTo<HomeSubPage>(render, input, HomeSubPage::Section::Dictionary, [] { onGoToHome(); }, word);
}

void openDictionaryLookupFromDetails(const std::string& word, const std::string& bookPath,
                                     const std::string& cachePath, std::function<void()> returnToCaller) {
  switchTo<HomeSubPage>(
      render, input, HomeSubPage::Section::Dictionary,
      [bookPath, cachePath, returnToCaller] {
        switchTo<BookDetailsActivity>(render, input, bookPath, cachePath, returnToCaller);
      },
      word);
}

void openDictionaryLookupKeyboard() {
  switchTo<KeyboardEntryActivity>(
      render, input, "Look up", "", 10, 64, false,
      [](const std::string& word) {
        if (word.empty()) {
          openHomeSubPage(HomeSubPage::Section::Dictionary);
        } else {
          openDictionaryLookup(word);
        }
      },
      [] { openHomeSubPage(HomeSubPage::Section::Dictionary); });
}

/**
 * @brief Handles network mode selection and navigates to appropriate activity.
 */
void onNetworkModeSelected(NetworkMode mode) {
  switch (mode) {
    case NetworkMode::JOIN_NETWORK:
      switchTo<LocalNetworkActivity>(render, input, onGoToFileTransfer);
      break;
    case NetworkMode::CONNECT_CALIBRE:
      switchTo<CalibreConnectActivity>(render, input, onGoToFileTransfer);
      break;
    case NetworkMode::CREATE_HOTSPOT:
      switchTo<HotspotActivity>(render, input, onGoToFileTransfer);
      break;
  }
}

/**
 * @brief Navigates to the file transfer/sync activity.
 */
void onGoToFileTransfer() {
  INX_SERIAL.printf("[NAV] Device Management\n");
  switchTo<SyncActivity>(render, input, onNetworkModeSelected);
}

/**
 * @brief Navigates to the settings activity.
 */
void onGoToSettings() {
  INX_SERIAL.printf("[NAV] Settings\n");
  switchTo<Settings>(render, input);
}

/** @brief Opens the Home drawer's software store page. */
void onGoToStore() {
  switchTo<StoreActivity>(render, input, [] { onGoToHome(); });
}

/** @brief Opens the application shortcuts page. */
void onGoToApps() {
  switchTo<AppsActivity>(render, input, [] { onGoToHome(); });
}

/**
 * @brief Navigates to the library activity.
 */
void onGoToLibrary(const std::string& path) {
  INX_SERIAL.printf("[NAV] Library path=%s\n", path.c_str());
  switchTo<Library>(render, input, path);
}

void onGoToPluginLibrary() {
  PluginManager::LibraryMenuLink link;
  if (!PluginManager::findLibraryMenuPlugin(link)) {
    onGoToLibrary("/");
    return;
  }
  switchTo<Library>(render, input, "/", std::move(link));
}

void waitForPowerRelease() {
  constexpr uint8_t kWakeDebounceSamples = 3;
  bool powerPressed = false;
  for (uint8_t sample = 0; sample < kWakeDebounceSamples; ++sample) {
    gpio.update();
    powerPressed = gpio.isPressed(HalGPIO::BTN_POWER);
    if (powerPressed) break;
    delay(10);
  }

  while (powerPressed) {
    delay(10);
    gpio.update();
    powerPressed = gpio.isPressed(HalGPIO::BTN_POWER);
  }
}

void enterDeepSleep() {
#if FREEINK_CAP_BLE_HID_HOST
  stopBluetooth();
#endif
#if INX_HAS_AUDIO_MODULE
  Abs::prepareForSleep();
  AudioPlayer::shutdown();
  AbsQueue::shutdown();
  AudioModule::shutdown();
#endif
  switchTo<SleepActivity>(render, input);
  display.deepSleep();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  {
    SdIoMutex::Lock lock;
    SdMan.shutdown();
    SdIoMutex::disableFilesystem();
  }
#else
  SdMan.shutdown();
#endif
  DeviceRuntime::startDeepSleep(gpio);
}

void setupDisplayAndFonts() {
  display.begin();
  render.begin();
  FontManager::initialize(render);
}

void syncStickyPowerButtonMode() {
#if FREEINK_DEVICE_STICKY
  static int8_t lastPowerAction = -1;
  const bool emitPowerOnShortPress = SETTINGS.shortPwrBtn != SystemSetting::SHORT_PWRBTN::IGNORE;
  const int8_t mode = emitPowerOnShortPress ? 1 : 0;
  if (mode != lastPowerAction) {
    InputManager::setSharedConfirmPowerShortPressEmitsPower(emitPowerOnShortPress);
    lastPowerAction = mode;
  }
#endif
}

bool handleGlobalPowerRefresh() {
  if (!currentActivity || !currentActivity->allowGlobalPowerRefresh()) {
    return false;
  }
  const bool readerPowerAction = currentActivity->handlesReaderPowerButton() &&
                                 READER_SETTINGS.btnPowerShortAction != SystemSetting::BTN_ACTION_NONE;
  if (readerPowerAction) {
    return false;
  }
  if (SETTINGS.shortPwrBtn != SystemSetting::SHORT_PWRBTN::PAGE_REFRESH) {
    return false;
  }
  if (!input.wasReleased(MappedInputManager::Button::Power)) {
    return false;
  }

  DeviceRuntime::refreshAfterPowerButton(display, renderer);
  return true;
}

/**
 * @brief Set up application.
 */
#if INX_LOOP_STALL_REPORT
#include <esp_memory_utils.h>
#include <esp_system.h>
extern TaskHandle_t loopTaskHandle;
namespace {
std::atomic<uint32_t> gLoopBeatMs{0};

/** Internal RAM after each startup step, printed later (the USB log is not connected yet at boot). */
struct BootRam {
  const char* step;
  uint32_t ms, freeBytes, largest;
};
BootRam gBootRam[16];
int gBootRamCount = 0;
void markBootRam(const char* step) {
  if (gBootRamCount >= 16) return;
  gBootRam[gBootRamCount++] = {step, millis(),
                               static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                               static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))};
}
void printBootRam() {
  INX_SERIAL.printf("[STALL] boot internal RAM (reset reason %d):\n", static_cast<int>(esp_reset_reason()));
  uint32_t previous = 0;
  for (int i = 0; i < gBootRamCount; ++i) {
    const BootRam& r = gBootRam[i];
    INX_SERIAL.printf("[STALL]   %6lu ms %-14s free %6lu (%+6ld) largest %6lu\n", static_cast<unsigned long>(r.ms), r.step,
                      static_cast<unsigned long>(r.freeBytes),
                      i ? static_cast<long>(r.freeBytes) - static_cast<long>(previous) : 0L,
                      static_cast<unsigned long>(r.largest));
    previous = r.freeBytes;
  }
}

/**
 * Diagnostic: when loop() has not come round for 10 s, prints (every 10 s while it lasts) where the
 * loop task is: its saved PC and return address, and every code address on its stack (decode with
 * addr2line against firmware.elf). A changing PC means it spins; a fixed one that it waits.
 */
void loopStallTask(void*) {
  uint32_t lastReport = 0;
  bool bootRamPrinted = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(2000));
    const uint32_t now = millis();
    if (!bootRamPrinted && now > 20000) {
      bootRamPrinted = true;
      markBootRam("20 s");
      printBootRam();
    }
    const uint32_t beat = gLoopBeatMs.load();
    if (!beat || now - beat < 10000 || now - lastReport < 10000 || !loopTaskHandle) continue;
    lastReport = now;
    const auto* top = *reinterpret_cast<uint32_t* const*>(loopTaskHandle);  // TCB: pxTopOfStack first
    const auto* stackLow = reinterpret_cast<const uint32_t*>(pxTaskGetStackStart(loopTaskHandle));
    const uint32_t* stackHigh = stackLow + CONFIG_ARDUINO_LOOP_STACK_SIZE / 4;
    INX_SERIAL.printf("[%lu] [STALL] loop stopped %lu ms: state=%d pc=0x%08lx ra=0x%08lx internal=%u largest=%u\n",
                      now, static_cast<unsigned long>(now - beat), static_cast<int>(eTaskGetState(loopTaskHandle)),
                      static_cast<unsigned long>(top[0]), static_cast<unsigned long>(top[1]),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    INX_SERIAL.print("[STALL] stack:");
    int printed = 0;
    for (const uint32_t* p = top; p >= stackLow && p < stackHigh && printed < 64; ++p) {
      if (esp_ptr_executable(reinterpret_cast<const void*>(*p))) {
        INX_SERIAL.printf(" %08lx", static_cast<unsigned long>(*p));
        ++printed;
      }
    }
    INX_SERIAL.println();
  }
}

void startLoopStallReport() {
  xTaskCreatePinnedToCore(loopStallTask, "loop_stall", 3072, nullptr, 5, nullptr, 0);
}
}  // namespace
#endif

#if INX_LOOP_STALL_REPORT
#define MARK_BOOT_RAM(step) markBootRam(step)
#else
#define MARK_BOOT_RAM(step)
#endif

void setup() {
  DeviceRuntime::earlyBoot();
  t1 = millis();
  gpio.begin();
  DeviceRuntime::initialize(gpio);

  sdCardAvailable = SdMan.begin();
  DnsFallback::begin();  // public DNS behind the network's (phone hotspots that do not answer)
#if FREEINK_CAP_USB_MSC
  UsbSessionTrace::reportPrevious();
#endif

  MARK_BOOT_RAM("sd+gpio");
#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Game mode and the panel scan experiment own the panel themselves, so they run before the SDK
  // display starts.
  if (GameModeMetalio::pending()) GameModeMetalio::run();
  if (PanelScanTest::pending()) PanelScanTest::run();
  if (sdCardAvailable) PanelScanTest::printPreviousResults();
#endif
  setupDisplayAndFonts();
  MARK_BOOT_RAM("display+fonts");
#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS
  // The controller experiment needs the display, and the internal RAM Wi-Fi and audio take below.
  if (ControllerTest::pending()) ControllerTest::run(renderer, gpio);
  if (sdCardAvailable) ControllerTest::printPreviousResults();
#endif

#if INX_HAS_AUDIO_MODULE
  // malloc() keeps blocks under 4 KB (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) in internal RAM. A long
  // audiobook scatters strings, chapter lists and MP4 tables through it, which left the Wi-Fi driver
  // without DMA blocks on the T5. From 256 bytes up, PSRAM first.
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // On the Metalio from 32 bytes: a chapter's layout makes thousands of small objects (words, lines),
  // which took ~20 KB of DMA-capable internal RAM as a book opened and left Wi-Fi (KOReader sync)
  // unable to connect. What must be internal (drivers, DMA, FreeRTOS) asks for it explicitly.
  heap_caps_malloc_extmem_enable(32);
#else
  heap_caps_malloc_extmem_enable(256);
#endif
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // The Wi-Fi driver, once and early, while internal RAM is in one piece (WifiInitMetalio.cpp).
  metalioWifiPreinit();
  MARK_BOOT_RAM("wifi preinit");
#endif
  AudioModule::begin();
  MARK_BOOT_RAM("AudioModule");
  AudioLink::begin();
  MARK_BOOT_RAM("AudioLink");
  AudioPlayer::begin();
  MARK_BOOT_RAM("AudioPlayer");
  Abs::begin();
  MARK_BOOT_RAM("Abs");
  Plex::begin();
  MARK_BOOT_RAM("Plex");
  AbsQueue::begin();
  MARK_BOOT_RAM("AbsQueue");
  AbsWifi::prepare();
  MARK_BOOT_RAM("AbsWifi");
#endif

  switch (gpio.getWakeupReason()) {
    case HalGPIO::WakeupReason::AfterUSBPower:
      display.deepSleep();
      SdMan.shutdown();
      gpio.startDeepSleep();
      break;
    default:
      break;
  }

#if INX_HAS_AUDIO_MODULE
  AudioBar::begin(renderer, [] { onGoToAudiobooks(); });
#endif
  switchTo<BootActivity>(render, input);
  MARK_BOOT_RAM("BootActivity");
  waitForPowerRelease();
#if INX_LOOP_STALL_REPORT
  startLoopStallReport();
#endif
}

/**
 * @brief All activity loop.
 */
void loop() {
#if INX_LOOP_STALL_REPORT
  gLoopBeatMs.store(millis());
#endif
  syncStickyPowerButtonMode();
  gpio.update();
  logButtonEdges();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Volume up, then AI: a screenshot to /screenshots (AI + volume down is listening mode's unlock).
  // The AI press is kept from the screen (in the player it would play or pause); pressed first, it
  // has already done its job there.
  {
    static bool shotHeld = false;
    const bool volumeUp = gpio.isPressed(HalGPIO::BTN_UP) && gpio.pressedVolumeKey() == HalGPIO::VolumeKey::Up;
    if (volumeUp && gpio.isAiButtonPressed()) {
      if (!shotHeld) {
        shotHeld = true;
        gpio.suppressUntilRelease(HalGPIO::BTN_CONFIRM);
        std::string path;
        std::string stamp;  // from the battery-backed clock: the system time is only set once synced
        HalGPIO::DateTime clock;
        const bool clockRead = gpio.readDateTime(clock);
        if (!clockRead || clock.year < 2024) {
          INX_SERIAL.printf("[SHOT] clock %s (year %u): named by uptime; set it in Settings > Clock > Sync\n",
                            clockRead ? "not set" : "unreadable", clock.year);
        } else {
          char text[20];
          snprintf(text, sizeof(text), "%04u%02u%02u-%02u%02u%02u", clock.year, clock.month, clock.day, clock.hour,
                   clock.minute, clock.second);
          stamp = text;
        }
        const bool saved = Screenshot::save(renderer, path, stamp);
        INX_SERIAL.printf("[%lu] [SHOT] %s %s\n", millis(), saved ? "saved" : "failed", path.c_str());
        if (saved) {
          // A full-panel flash says it is taken: the screen redrawn as it was, through black.
          renderer.syncWriteBufferFromActive();
          display.displayBuffer(HalDisplay::FULL_REFRESH);
        }
      }
    } else {
      shotHeld = false;
    }
  }
#endif
#if FREEINK_CAP_BLE_HID_HOST
  const bool bleActivity = pollBluetoothInput();
#else
  constexpr bool bleActivity = false;
#endif
#if FREEINK_DEVICE_X4PRO
#ifndef SIMULATOR
  if (gpio.wasHomeKeyDoubleTapped()) {
    switch (SETTINGS.x4proHomeDoubleTap) {
      case SystemSetting::X4PRO_HOME_DOUBLE_TAP_PAGE_REFRESH:
        INX_SERIAL.printf("[%lu] [INPUT][HOME] X4 Pro double tap -> Page Refresh\n", millis());
        DeviceRuntime::refreshAfterPowerButton(display, renderer);
        break;
      case SystemSetting::X4PRO_HOME_DOUBLE_TAP_TOGGLE_LIGHT:
        INX_SERIAL.printf("[%lu] [INPUT][HOME] X4 Pro double tap -> Toggle Light\n", millis());
        frontlight_ui::toggle();
        frontlight_ui::persist();
        break;
      case SystemSetting::X4PRO_HOME_DOUBLE_TAP_NONE:
      default:
        break;
    }
    delay(10);
    return;
  }
#endif
  if (SETTINGS.x4proHomeButton == SystemSetting::X4PRO_HOME_BUTTON_HOME &&
      gpio.touchSwipe() == HalGPIO::TouchSwipe::None && gpio.wasHomeKeyTapped()) {
    INX_SERIAL.printf("[%lu] [INPUT][HOME] X4 Pro Home button -> Home\n", millis());
    onGoToHome();
    delay(10);
    return;
  }
#endif
  const bool powerHeld = gpio.isPressed(HalGPIO::BTN_POWER);
  const bool downHeld = gpio.isPressed(HalGPIO::BTN_DOWN);
  static bool powerDownComboTracking = false;
  static unsigned long powerDownComboStartedAt = 0;

  const bool powerDownComboHeld = powerHeld && downHeld;
  if (powerDownComboHeld) {
    if (!powerDownComboTracking) {
      powerDownComboTracking = true;
      powerDownComboStartedAt = millis();
      INX_SERIAL.println("[MAIN] power+down restart chord started");
    }
    if (millis() - powerDownComboStartedAt >= kPowerDownRestartHoldMs) {
      INX_SERIAL.println("[MAIN] power+down restart chord triggered");
#ifndef SIMULATOR
      esp_restart();
#else
      powerDownComboTracking = false;
#endif
      return;
    }
    delay(10);
    return;
  }
  powerDownComboTracking = false;

#if INX_HAS_AUDIO_MODULE && FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Listening mode: the screen stays as drawn, and presses in a pocket are not activity.
  const bool listeningLocked = ListeningLock::active();
#else
  constexpr bool listeningLocked = false;
#endif
  if (!listeningLocked) {
    LibraryIndexRefresh::render(renderer);
    LibraryIndexRefresh::finish(renderer, currentActivity);
  }
  static unsigned long lastActivityTime = millis();

  const bool inputActivity =
      !listeningLocked && (bleActivity || gpio.wasAnyPressed() || gpio.wasAnyReleased() || gpio.wasTouchActivity());
#if INX_HAS_AUDIO_MODULE
  if (inputActivity) AbsDownloader::noteUserInput();  // its card writes give way while in use
#if FREEINK_CAP_USB_MSC
  // A USB File Transfer session owns the SD card: the audio services, which read and write it, wait.
  if (!UsbFileTransferActivity::storageInUse()) {
#else
  {
#endif
    AudioModule::service();
    AudioPlayer::service();
    Abs::service();
    AbsCovers::service();
    AbsQueue::service();  // queued downloads run in the background, on the charger
    // The library copy kept current while Wi-Fi is up, on idle screens only; books on the card linked.
    AbsMatch::service(isAbsSyncScreen(currentActivity));
  }
  // An audiobook keeps playing in the background while reading; queued downloads on the charger.
  const bool audioAwake = AudioPlayer::keepAwake() || AbsQueue::keepAwake();
#else
  constexpr bool audioAwake = false;
#endif
  if (inputActivity || audioAwake || (currentActivity && currentActivity->preventAutoSleep())) {
    lastActivityTime = millis();
  }

  if (SETTINGS.sleepTimeout != SystemSetting::SLEEP_NEVER &&
      millis() - lastActivityTime >= SETTINGS.getSleepTimeoutMs()) {
    enterDeepSleep();
    return;
  }

#if INX_HAS_AUDIO_MODULE && FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (listeningLocked) {
    ListeningLock::service(gpio);  // only the unlock chord; nothing else sees input
    delay(20);
    return;
  }
#endif

  const bool readerPowerAction = currentActivity && currentActivity->handlesReaderPowerButton() &&
                                 READER_SETTINGS.btnPowerShortAction != SystemSetting::BTN_ACTION_NONE;
  const unsigned long powerSleepThreshold = readerPowerAction ? kPowerLongPressMs : SETTINGS.getPowerButtonDuration();
  if (powerHeld && gpio.getHeldTime() > powerSleepThreshold) {
    enterDeepSleep();
    return;
  }

  if (handleGlobalPowerRefresh()) {
    delay(10);
    return;
  }

  if (LibraryIndexRefresh::isRunning()) {
    delay(10);
    return;
  }



  const bool allowGlobalExitGesture = !isHomeActivity(currentActivity) && !isBookReaderActivity(currentActivity) &&
                                      !isSettingsActivity(currentActivity);

  const bool globalGestures = !currentActivity || currentActivity->allowGlobalGestures();
  if (globalGestures && globalGestureHandler.handleInput(
                            input, allowGlobalExitGesture, !isBookReaderActivity(currentActivity),
                            [] { input.injectButtonEdge(MappedInputManager::Button::Back); }, [] { onGoToHome(); })) {
    delay(10);
    return;
  }
#if INX_HAS_AUDIO_MODULE
  // The audio bar: its taps never reach the screen; its rows follow play/pause and the cover.
  if (AudioBar::handleInput(input)) {
    delay(10);
    return;
  }
  AudioBar::service();
#endif

  if (currentActivity) {
    Activity* activityBeforeLoop = currentActivity;
    if (ScreenComponents::pageHeaderBackButtonVisible()) {
      input.consumeHeaderBackTap(renderer);
    }
    activityLoopRunning = true;
    currentActivity->loop();
    activityLoopRunning = false;
#if FREEINK_CAP_BLE_HID_HOST
    startBluetoothAfterFirstFrame(activityBeforeLoop);
#endif
  }



  DeviceRuntime::poll(gpio, display, renderer, enterDeepSleep);

#if FREEINK_DEVICE_MURPHY_M4
  display.serviceIdle();
#elif FREEINK_DEVICE_PICCO
  display.serviceIdle();
#endif

  if (deferredActivitySwitch) {
    auto action = std::move(deferredActivitySwitch);
    deferredActivitySwitch = nullptr;
    action();
    return;
  }

#if FREEINK_CAP_USB_MSC
  if (!inputActivity && !UsbFileTransferActivity::storageInUse()) {
#else
  if (!inputActivity) {
#endif
    ImageDisplayCache::flushDeferredWrites();
  }

  if (currentActivity && currentActivity->skipLoopDelay()) {
    delay(1);
  } else {
    delay(10);
  }
}
