/**
 * @file OpdsBookBrowserActivity.cpp
 * @brief Definitions for OpdsBookBrowserActivity.
 */

#include "OpdsBookBrowserActivity.h"

#include <Epub.h>
#include <SDCardManager.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HardwareSerial.h>
#include <OpdsStream.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cstdio>
#include <string>

#include "activity/network/WifiSelectionActivity.h"
#include "activity/page/SubPage.h"
#include "activity/page/components/global/Button.h"
#include "activity/settings/SettingsListLayout.h"
#include "network/HttpDownloader.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "system/ScreenComponents.h"
#include "util/LibraryIndexRefresh.h"
#include "util/StringUtils.h"
#include "util/UrlUtils.h"

namespace {
constexpr uint32_t kDisplayTaskStack = 8192;
constexpr int SKIP_PAGE_MS = 700;
constexpr int kListItemHeight = SettingsListLayout::kRowHeight;
constexpr int kDividerInset = SettingsListLayout::kDividerInset;
constexpr int kBodyTop = FREEINK_DEVICE_X4PRO ? 80 : 75;

int pageItemCount(const GfxRenderer& renderer) {
  return std::max(1, (renderer.getScreenHeight() - kBodyTop) / kListItemHeight);
}

ButtonBounds retryButtonBounds(const GfxRenderer& renderer) {
  const int width = Button::width(renderer, "Retry", systemFontId());
  return {renderer.getScreenWidth() - width - 20, renderer.getScreenHeight() - Button::height - 20, width,
          Button::height};
}

bool contains(const ButtonBounds& bounds, const int x, const int y) {
  return x >= bounds.x && x < bounds.x + bounds.width && y >= bounds.y && y < bounds.y + bounds.height;
}

/** Where the download screen's lines go, spaced by the system font's line height. */
struct DownloadLayout {
  int headingY;
  int titleY;
  int barY;
  int speedY;
  int buttonY;
};
constexpr int kDownloadBarHeight = 20;

DownloadLayout downloadLayout(const GfxRenderer& renderer) {
  const int lineHeight = renderer.text.getLineHeight(systemFontId());
  const int gap = std::max(12, lineHeight / 2);
  DownloadLayout l{};
  l.headingY = renderer.getScreenHeight() / 2 - 2 * lineHeight - gap;
  l.titleY = l.headingY + lineHeight + gap / 2;
  l.barY = l.titleY + lineHeight + gap;
  // drawProgressBar() writes the percentage 15 px under the bar: the speed line goes below that.
  l.speedY = l.barY + kDownloadBarHeight + 15 + lineHeight + gap / 2;
  l.buttonY = l.speedY + lineHeight + gap;
  return l;
}

ButtonBounds cancelButtonBounds(const GfxRenderer& renderer) {
  const int width = Button::width(renderer, "Cancel", systemFontId());
  return {(renderer.getScreenWidth() - width) / 2, downloadLayout(renderer).buttonY, width, Button::height};
}

/** "850 KB" / "12.3 MB". */
std::string formatBytes(const size_t bytes) {
  char text[24];
  if (bytes < 1024 * 1024) {
    snprintf(text, sizeof(text), "%u KB", static_cast<unsigned>(bytes / 1024));
  } else {
    snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  return text;
}
}

/** Static trampoline that dispatches to the instance's displayTaskLoop. */
void OpdsBookBrowserActivity::taskTrampoline(void* param) {
  auto* self = static_cast<OpdsBookBrowserActivity*>(param);
  self->displayTaskLoop();
}

/** Starts the display task and checks WiFi connectivity before loading the feed. */
void OpdsBookBrowserActivity::onEnter() {
  ActivityWithSubactivity::onEnter();

  renderingMutex = xSemaphoreCreateMutex();
  state = BrowserState::CHECK_WIFI;
  entries.clear();
  navigationHistory.clear();
  currentPath = "";
  selectorIndex = 0;
  errorMessage.clear();
  statusMessage = "Checking WiFi...";
  updateRequired = true;

  const bool wifiAlreadyConnected =
      WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0);
  if (!wifiAlreadyConnected) {
    checkAndConnectWifi();
  }

  xTaskCreateWithCaps(&OpdsBookBrowserActivity::taskTrampoline, "OpdsBookBrowserTask", kDisplayTaskStack, this, 1,
                      &displayTaskHandle, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

  if (wifiAlreadyConnected) {
    checkAndConnectWifi();
  }
}

/** Stops the display task and clears loaded catalog data. */
void OpdsBookBrowserActivity::onExit() {
  ActivityWithSubactivity::onExit();

  WiFi.mode(WIFI_OFF);

  xSemaphoreTake(renderingMutex, portMAX_DELAY);
  if (displayTaskHandle) {
    vTaskDeleteWithCaps(displayTaskHandle);
    displayTaskHandle = nullptr;
  }
  vSemaphoreDelete(renderingMutex);
  renderingMutex = nullptr;
  entries.clear();
  navigationHistory.clear();
}

/** Handles input for browsing the catalog and downloading books. */
void OpdsBookBrowserActivity::loop() {
  // Leaving after downloads: the library update ran (the main loop held this screen meanwhile).
  if (leaveAfterUpdate) {
    if (LibraryIndexRefresh::isRunning()) return;
    leaveAfterUpdate = false;
    onGoToHome();
    return;
  }

  if (state == BrowserState::WIFI_SELECTION) {
    ActivityWithSubactivity::loop();
    return;
  }

  if (SubPage::closeInput(renderer, mappedInput, [this] { leave(); })) return;

  if (state == BrowserState::ERROR) {
    if (mappedInput.hasTouch()) {
      float tapNx = 0.0f;
      float tapNy = 0.0f;
      if (mappedInput.wasTouchTapInScreen(renderer, tapNx, tapNy)) {
        const int tapX = static_cast<int>(tapNx * renderer.getScreenWidth());
        const int tapY = static_cast<int>(tapNy * renderer.getScreenHeight());
        if (contains(retryButtonBounds(renderer), tapX, tapY)) {
          state = BrowserState::LOADING;
          statusMessage = "Loading...";
          updateRequired = true;
          fetchFeed(currentPath);
        }
        return;
      }
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
        INX_SERIAL.printf("[%lu] [OPDS] Retry: WiFi connected, retrying fetch\n", millis());
        state = BrowserState::LOADING;
        statusMessage = "Loading...";
        updateRequired = true;
        fetchFeed(currentPath);
      } else {
        INX_SERIAL.printf("[%lu] [OPDS] Retry: WiFi not connected, launching selection\n", millis());
        launchWifiSelection();
      }
    } else if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      navigateBack();
    }
    return;
  }

  if (state == BrowserState::CHECK_WIFI) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      leave();
    }
    return;
  }

  if (state == BrowserState::LOADING) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      navigateBack();
    }
    return;
  }

  if (state == BrowserState::DOWNLOADING) {
    return;
  }

  if (state == BrowserState::BROWSING) {
    if (mappedInput.hasTouch()) {
      float tapNx = 0.0f;
      float tapNy = 0.0f;
      if (mappedInput.wasTouchTapInScreen(renderer, tapNx, tapNy)) {
        const int tapY = static_cast<int>(tapNy * renderer.getScreenHeight());
        const int itemsPerPage = pageItemCount(renderer);
        const int pageStartIndex = selectorIndex / itemsPerPage * itemsPerPage;
        const int visibleIndex = (tapY - kBodyTop) / kListItemHeight;
        const int tappedIndex = pageStartIndex + visibleIndex;
        if (tapY >= kBodyTop && visibleIndex >= 0 && visibleIndex < itemsPerPage &&
            tappedIndex >= 0 && tappedIndex < static_cast<int>(entries.size())) {
          selectorIndex = tappedIndex;
          const auto& entry = entries[static_cast<size_t>(tappedIndex)];
          if (entry.type == OpdsEntryType::BOOK) {
            downloadBook(entry);
          } else {
            navigateToEntry(entry);
          }
        }
        return;
      }
    }
    const bool prevReleased = mappedInput.wasReleased(MappedInputManager::Button::Up) ||
                              mappedInput.wasReleased(MappedInputManager::Button::Left);
    const bool nextReleased = mappedInput.wasReleased(MappedInputManager::Button::Down) ||
                              mappedInput.wasReleased(MappedInputManager::Button::Right);
    const bool skipPage = mappedInput.getHeldTime() > SKIP_PAGE_MS;

    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (!entries.empty()) {
        const auto& entry = entries[selectorIndex];
        if (entry.type == OpdsEntryType::BOOK) {
          downloadBook(entry);
        } else {
          navigateToEntry(entry);
        }
      }
    } else if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      navigateBack();
    } else if (prevReleased && !entries.empty()) {
      if (skipPage) {
        const int itemsPerPage = pageItemCount(renderer);
        selectorIndex = ((selectorIndex / itemsPerPage - 1) * itemsPerPage + entries.size()) % entries.size();
      } else {
        selectorIndex = (selectorIndex + entries.size() - 1) % entries.size();
      }
      updateRequired = true;
    } else if (nextReleased && !entries.empty()) {
      if (skipPage) {
        const int itemsPerPage = pageItemCount(renderer);
        selectorIndex = ((selectorIndex / itemsPerPage + 1) * itemsPerPage) % entries.size();
      } else {
        selectorIndex = (selectorIndex + 1) % entries.size();
      }
      updateRequired = true;
    }
  }
}

/** Background task loop that renders the screen when an update is required. */
void OpdsBookBrowserActivity::displayTaskLoop() {
  while (true) {
    if (subActivity) {
      vTaskDelay(10 / portTICK_PERIOD_MS);
      continue;
    }

    if (updateRequired) {
      updateRequired = false;
      xSemaphoreTake(renderingMutex, portMAX_DELAY);
      render();
      xSemaphoreGive(renderingMutex);
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

/** Renders the current browser state (loading, error, catalog list, etc). */
void OpdsBookBrowserActivity::render() const {
  renderer.syncWriteBufferFromActive();
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  const int bodyTop = SubPage::header(renderer, "OPDS Browser");

  if (state == BrowserState::CHECK_WIFI) {
    renderer.text.centered(systemFontId(), pageHeight / 2, statusMessage.c_str());
    const auto labels = mappedInput.mapLabels("« Back", "", "", "");
    renderer.displayBuffer();
    return;
  }

  if (state == BrowserState::LOADING) {
    renderer.text.centered(systemFontId(), pageHeight / 2, statusMessage.c_str());
    const auto labels = mappedInput.mapLabels("« Back", "", "", "");
    renderer.displayBuffer();
    return;
  }

  if (state == BrowserState::ERROR) {
    renderer.text.centered(systemFontId(), pageHeight / 2 - 20, "Error:");
    renderer.text.centered(systemFontId(), pageHeight / 2 + 10, errorMessage.c_str());
    Button::render(renderer, retryButtonBounds(renderer), "Retry", true, systemFontId());
    const auto labels = mappedInput.mapLabels("« Back", "Retry", "", "");
    renderer.displayBuffer();
    return;
  }

  if (state == BrowserState::DOWNLOADING) {
    const DownloadLayout layout = downloadLayout(renderer);
    renderer.text.centered(systemFontId(), layout.headingY, "Downloading...");
    const std::string title = renderer.text.truncate(systemFontId(), statusMessage.c_str(), pageWidth - 60);
    renderer.text.centered(systemFontId(), layout.titleY, title.c_str());
    if (downloadTotal > 0) {
      const int barWidth = pageWidth - 100;
      constexpr int barX = 50;
      ScreenComponents::drawProgressBar(renderer, barX, layout.barY, barWidth, kDownloadBarHeight, downloadProgress,
                                        downloadTotal);
    }
    // Speed (over the last second) and how much has arrived.
    std::string speedLine;
    if (downloadCancel) {
      speedLine = "Cancelling...";
    } else {
      if (downloadBytesPerSecond > 0) speedLine = formatBytes(downloadBytesPerSecond) + "/s   \xC2\xB7   ";
      speedLine += formatBytes(downloadProgress);
      if (downloadTotal > 0) speedLine += " of " + formatBytes(downloadTotal);
    }
    renderer.text.centered(systemFontId(), layout.speedY, speedLine.c_str());
    if (!downloadCancel) Button::render(renderer, cancelButtonBounds(renderer), "Cancel", false, systemFontId());
    renderer.displayBuffer();
    return;
  }

  const auto labels = mappedInput.mapLabels("« Back", "Select", "", "");

  if (entries.empty()) {
    renderer.text.centered(systemFontId(), bodyTop + (pageHeight - bodyTop - 80) / 2,
                           "No entries found");
    renderer.displayBuffer();
    return;
  }

  const int itemsPerPage = pageItemCount(renderer);
  const auto pageStartIndex = selectorIndex / itemsPerPage * itemsPerPage;

  for (size_t i = pageStartIndex; i < entries.size() && i < static_cast<size_t>(pageStartIndex + itemsPerPage); i++) {
    const auto& entry = entries[i];
    const int visibleIndex = static_cast<int>(i - pageStartIndex);
    const int itemY = bodyTop + visibleIndex * kListItemHeight;

    std::string displayText;
    if (entry.type == OpdsEntryType::NAVIGATION) {
      displayText = entry.title;
    } else {
      displayText = entry.title;
      if (!entry.author.empty()) {
        displayText += " - " + entry.author;
      }
    }

    // The selected row in ink, as in the other lists: Up/Down move it a row at a time, and without it
    // only crossing to another page changed the screen (release 1.3.1 lost it).
    const bool isSelected = i == static_cast<size_t>(selectorIndex);
    if (isSelected) {
      renderer.rectangle.fill(0, itemY, pageWidth, kListItemHeight, static_cast<int>(GfxRenderer::FillTone::Ink));
    }
    auto item = renderer.text.truncate(systemFontId(), displayText.c_str(), renderer.getScreenWidth() - 40);
    const int textY = itemY + (kListItemHeight - renderer.text.getLineHeight(systemFontId())) / 2;
    renderer.text.render(systemFontId(), 20, textY, item.c_str(), !isSelected);
    const bool hasNextVisibleItem = i + 1 < entries.size() &&
                                    i + 1 < static_cast<size_t>(pageStartIndex + itemsPerPage);
    if (hasNextVisibleItem) {
      renderer.line.render(kDividerInset, itemY + kListItemHeight - 1, pageWidth - kDividerInset,
                           itemY + kListItemHeight - 1, true, LineRender::Style::Dotted);
    }
  }

  renderer.displayBuffer();
}

/** Fetches and parses the OPDS feed at the given path. */
void OpdsBookBrowserActivity::fetchFeed(const std::string& path) {
  if (serverUrl.empty()) {
    state = BrowserState::ERROR;
    errorMessage = "No server URL configured";
    updateRequired = true;
    return;
  }

  std::string fullUrl = UrlUtils::buildUrl(serverUrl, path);
  INX_SERIAL.printf("[%lu] [OPDS] Fetching: %s\n", millis(), fullUrl.c_str());

  OpdsParser parser;

  {
    OpdsParserStream stream{parser};
    if (!HttpDownloader::fetchUrl(fullUrl, stream, serverUsername, serverPassword)) {
      state = BrowserState::ERROR;
      errorMessage = "Failed to fetch feed";
      INX_SERIAL.printf("[%lu] [OPDS] Fetch failed for URL: %s\n", millis(), fullUrl.c_str());
      updateRequired = true;
      return;
    }
  }

  if (!parser) {
    state = BrowserState::ERROR;
    errorMessage = "Failed to parse feed";
    updateRequired = true;
    return;
  }

  entries = std::move(parser).getEntries();
  INX_SERIAL.printf("[%lu] [OPDS] Found %d entries\n", millis(), entries.size());
  selectorIndex = 0;

  if (entries.empty()) {
    state = BrowserState::ERROR;
    errorMessage = "No entries found";
    updateRequired = true;
    return;
  }

  state = BrowserState::BROWSING;
  updateRequired = true;
}

/** Navigates into a catalog or book entry. */
void OpdsBookBrowserActivity::navigateToEntry(const OpdsEntry& entry) {
  navigationHistory.push_back(currentPath);
  currentPath = entry.href;

  state = BrowserState::LOADING;
  statusMessage = "Loading...";
  entries.clear();
  selectorIndex = 0;
  updateRequired = true;

  fetchFeed(currentPath);
}

void OpdsBookBrowserActivity::leave() {
  if (downloadedBooks == 0 || LibraryIndexRefresh::isRunning()) {
    onGoToHome();
    return;
  }
  // New books on the card: add them to the library index and to the Authors/Series/... indexes the
  // Metadata task built, and make their thumbnails, before going (that used to take a manual refresh
  // and the Metadata task).
  INX_SERIAL.printf("[%lu] [OPDS] %d book(s) downloaded: updating the library\n", millis(), downloadedBooks);
  downloadedBooks = 0;
  leaveAfterUpdate = true;
  // Leaving turns Wi-Fi off anyway; doing it now frees the internal RAM the update's task stack needs.
  WiFi.mode(WIFI_OFF);
  LibraryIndexRefresh::start(renderer, this, "Updating library",
                             LibraryIndexRefresh::EXTRA_METADATA | LibraryIndexRefresh::EXTRA_THUMBNAILS);
}

/** Navigates back to the previous catalog entry, or exits if at the root. */
void OpdsBookBrowserActivity::navigateBack() {
  if (navigationHistory.empty()) {
    leave();
  } else {
    currentPath = navigationHistory.back();
    navigationHistory.pop_back();

    state = BrowserState::LOADING;
    statusMessage = "Loading...";
    entries.clear();
    selectorIndex = 0;
    updateRequired = true;

    fetchFeed(currentPath);
  }
}

/** Downloads the given book entry to the SD card. */
void OpdsBookBrowserActivity::downloadBook(const OpdsEntry& book) {
  state = BrowserState::DOWNLOADING;
  statusMessage = book.title;
  downloadProgress = 0;
  downloadTotal = 0;
  downloadCancel = false;
  downloadBytesPerSecond = 0;
  speedSampleBytes = 0;
  speedSampleMs = millis();
  shownPercent = -1;
  updateRequired = true;

  std::string downloadUrl = UrlUtils::buildUrl(serverUrl, book.href);

  std::string baseName = book.title;
  if (!book.author.empty()) {
    baseName += " - " + book.author;
  }
  // Downloads go in the books folder, made if missing (the card root if it can't be).
  std::string folder = kDownloadFolder;
  if (!SdMan.exists(kDownloadFolder) && !SdMan.mkdir(kDownloadFolder)) {
    INX_SERIAL.printf("[%lu] [OPDS] Could not create %s: saving to the card root\n", millis(), kDownloadFolder);
    folder.clear();
  }
  std::string filename = folder + "/" + StringUtils::sanitizeFilename(baseName) + ".epub";

  INX_SERIAL.printf("[%lu] [OPDS] Downloading: %s -> %s\n", millis(), downloadUrl.c_str(), filename.c_str());

  const auto result = HttpDownloader::downloadToFile(
      downloadUrl, filename, serverUsername, serverPassword,
      [this](const size_t downloaded, const size_t total) {
        downloadProgress = downloaded;
        downloadTotal = total;
        // Redraw when the percentage or the speed changes, not for every 4 KB read.
        const unsigned long now = millis();
        if (now - speedSampleMs >= 1000) {
          downloadBytesPerSecond =
              static_cast<uint32_t>((downloaded - speedSampleBytes) * 1000ULL / (now - speedSampleMs));
          speedSampleBytes = downloaded;
          speedSampleMs = now;
          updateRequired = true;
        }
        const int percent = total > 0 ? static_cast<int>(downloaded * 100ULL / total) : -1;
        if (percent != shownPercent) {
          shownPercent = percent;
          updateRequired = true;
        }
        pollDownloadCancel();
      },
      &downloadCancel);

  if (result == HttpDownloader::OK) {
    INX_SERIAL.printf("[%lu] [OPDS] Download complete: %s\n", millis(), filename.c_str());

    // A book downloaded again must not open with the old copy's cached layout (the reader keeps
    // the cache under /.metadata, as for web uploads).
    Epub epub(filename, "/.metadata");
    epub.clearCache();
    INX_SERIAL.printf("[%lu] [OPDS] Cleared cache for: %s\n", millis(), filename.c_str());
    ++downloadedBooks;

    state = BrowserState::BROWSING;
    updateRequired = true;
  } else if (result == HttpDownloader::ABORTED) {
    INX_SERIAL.printf("[%lu] [OPDS] Download cancelled: %s\n", millis(), filename.c_str());
    state = BrowserState::BROWSING;  // the partial file is gone; back to the list
    updateRequired = true;
  } else {
    state = BrowserState::ERROR;
    errorMessage = "Download failed";
    updateRequired = true;
  }
}

void OpdsBookBrowserActivity::pollDownloadCancel() {
  const unsigned long now = millis();
  if (downloadCancel || now - lastInputPollMs < 30) return;
  lastInputPollMs = now;
  // The download holds the main loop, which would read the input: read it here.
  gpio.update();
  bool cancel = mappedInput.wasReleased(MappedInputManager::Button::Back);
  if (!cancel && mappedInput.hasTouch()) {
    float tapNx = 0.0f;
    float tapNy = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, tapNx, tapNy)) {
      const int x = static_cast<int>(tapNx * renderer.getScreenWidth());
      const int y = static_cast<int>(tapNy * renderer.getScreenHeight());
      cancel = contains(cancelButtonBounds(renderer), x, y);
    }
  }
  if (cancel) {
    downloadCancel = true;
    updateRequired = true;
  }
}

/** Checks WiFi status and either fetches the feed or launches WiFi selection. */
void OpdsBookBrowserActivity::checkAndConnectWifi() {
  if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
    state = BrowserState::LOADING;
    statusMessage = "Loading...";
    updateRequired = true;
    fetchFeed(currentPath);
    return;
  }

  launchWifiSelection();
}

/** Enters the WiFi selection subactivity. */
void OpdsBookBrowserActivity::launchWifiSelection() {
  xSemaphoreTake(renderingMutex, portMAX_DELAY);
  state = BrowserState::WIFI_SELECTION;
  updateRequired = false;
  enterNewActivity(new WifiSelectionActivity(renderer, mappedInput,
                                             [this](const bool connected) { onWifiSelectionComplete(connected); }));
  xSemaphoreGive(renderingMutex);
}

/** Handles completion of the WiFi selection subactivity. */
void OpdsBookBrowserActivity::onWifiSelectionComplete(const bool connected) {
  exitActivity();

  if (connected) {
    INX_SERIAL.printf("[%lu] [OPDS] WiFi connected via selection, fetching feed\n", millis());
    state = BrowserState::LOADING;
    statusMessage = "Loading...";
    updateRequired = true;
    fetchFeed(currentPath);
  } else {
    INX_SERIAL.printf("[%lu] [OPDS] WiFi selection cancelled/failed\n", millis());

    WiFi.disconnect();
    WiFi.mode(WIFI_OFF);
    state = BrowserState::ERROR;
    errorMessage = "WiFi connection failed";
    updateRequired = true;
  }
}
