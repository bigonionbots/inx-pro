/**
 * @file BootActivity.cpp
 * @brief Definitions for BootActivity.
 */

#include "BootActivity.h"

#include <GfxRenderer.h>
#include <SDCardManager.h>

#include <functional>

#include "KOReaderCredentialStore.h"
#include "images/CorgiWhite.h"
#include "state/OpdsServerStore.h"
#include "state/RecentBooks.h"
#include "state/ReaderSetting.h"
#include "state/Session.h"
#include "state/SystemSetting.h"
#include "system/LanguageManager.h"
#if INX_HAS_FRONTLIGHT || FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_MURPHY_M4 || FREEINK_DEVICE_PICCO
#include "system/Frontlight.h"
#include "system/FrontlightPreferences.h"
#endif

extern void onGoToHome();
#if INX_HAS_IF
#include "games/interactive/IfEngine.h"
extern void onGoToStories();
extern void onPlayStory(const std::string& path, const std::string& title);
#endif
#if INX_HAS_AUDIO_MODULE
#include "system/AudioPlayer.h"
#endif
#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS
#include "games/metalio/GameModeMetalio.h"
#endif
extern void openReaderFromCallback(const std::string& path, std::function<void()> returnToCaller);
extern bool sdCardAvailable;
extern HalDisplay display;
extern HalGPIO gpio;
extern MappedInputManager mappedInputManager;
extern GfxRenderer renderer;
extern Activity* currentActivity;

BootActivity::BootActivity(GfxRenderer& renderer, MappedInputManager& inputManager)
    : Activity("BootActivity", renderer, inputManager) {}

/**
 * @brief Initializes the boot activity when it becomes active.
 */
void BootActivity::onEnter() {
  Activity::onEnter();

  if (sdCardAvailable) {
    SETTINGS.loadFromFile();
    LanguageManager::initialize();
    renderer.setDarkMode(SETTINGS.darkMode != 0);
    READER_SETTINGS.loadFromFile();
    OPDS_STORE.loadOrMigrate({"Default", SETTINGS.opdsServerUrl, SETTINGS.opdsUsername, SETTINGS.opdsPassword});
#if INX_HAS_FRONTLIGHT || FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_MURPHY_M4 || FREEINK_DEVICE_PICCO
    frontlight_preferences::Settings lightSettings;
    if (frontlight_preferences::load(lightSettings)) {
      frontlight.setColorTemperature(lightSettings.warmPercent);
      frontlight.setBrightness(lightSettings.brightness);
      if (lightSettings.enabled == 0) frontlight.off();
    }
#endif
#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS
    GameModeMetalio::restoreLight();  // back from game mode: the light as it was before it
#endif
  }

  APP_STATE.loadFromFile();
  RECENT_BOOKS.loadFromFile();

  if (SdMan.ready() && SdMan.exists(KOReaderCredentialStore::SYSTEM_SETTINGS_PATH)) {
    (void)KOREADER_STORE.loadFromFile();
  }

  bootComplete = true;
}

/**
 * @brief Main update loop for the boot activity.
 */
void BootActivity::loop() {
  if (bootComplete) {
#if INX_HAS_AUDIO_MODULE
    AudioPlayer::resumeAfterRestart();  // a book that was playing before a story's restart
#endif
#if INX_HAS_IF
    // Back from a story (leaving one restarts the reader): to the Stories list.
    if (IfEngine::takeReturnToStories()) {
      onGoToStories();
      return;
    }
    std::string storyPath;
    std::string storyTitle;
    if (IfEngine::takeStoryToOpen(storyPath, storyTitle)) {  // switching stories restarts into the next
      onPlayStory(storyPath, storyTitle);
      return;
    }
#endif
    if (SETTINGS.bootSetting == SystemSetting::RECENT_PAGE && !APP_STATE.lastRead.empty()) {
      openReaderFromCallback(APP_STATE.lastRead, [] { onGoToHome(); });
      return;
    }
    onGoToHome();
    return;
  }
}
