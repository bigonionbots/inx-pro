/**
 * @file UsbFileTransferActivity.cpp
 * @brief Basic USB file-transfer screen.
 */

#include "UsbFileTransferActivity.h"
#include "util/SdIoMutex.h"

#include <Arduino.h>
#include <GfxRenderer.h>

#include <algorithm>

#include "activity/page/SubPage.h"
#include "activity/page/components/global/Button.h"
#include "activity/page/components/widget/BaseCarousel.h"
#include "platform/UsbSerialJtagHandoff.h"
#include "state/HomeTheme.h"
#include "state/SystemSetting.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"
#include "system/MappedInputManager.h"
#include "system/UiLayout.h"

namespace {
constexpr int kActionMargin = 20;
constexpr int kPanelGap = 15;
constexpr int kPanelButtonGap = 20;
constexpr int kCardPadding = 20;

#if FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_PICCO || FREEINK_DEVICE_STICKY || FREEINK_DEVICE_MURPHY_M4
constexpr int kIllustrationWidth = 400;
#if FREEINK_DEVICE_X4PRO
constexpr int kIllustrationHeight = 200;
#else
constexpr int kIllustrationHeight = 212;
#endif
#endif

bool contains(const ButtonBounds& bounds, const int x, const int y) {
  return x >= bounds.x && x < bounds.x + bounds.width && y >= bounds.y && y < bounds.y + bounds.height;
}

ButtonBounds usbActionButtonBounds(const GfxRenderer& renderer, const char* label) {
  const char* displayLabel = LanguageManager::translateText(label);
  const int width = Button::width(renderer, displayLabel, systemFontId());
  return {renderer.getScreenWidth() - kActionMargin - width,
          renderer.getScreenHeight() - kActionMargin - Button::height, width, Button::height};
}
}

#if FREEINK_DEVICE_X4PRO
#include "images/UsbTransferSetup.h"
#elif FREEINK_DEVICE_PICCO
#include "images/BooxUsbTransferSetup.h"
#elif FREEINK_DEVICE_STICKY || FREEINK_DEVICE_MURPHY_M4
#include "images/StickyMurphyUsbTransferSetup.h"
#endif

#if FREEINK_CAP_USB_MSC
#include <SDCardManager.h>
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
#include <BatteryMonitor.h>
#include <USB.h>
#include <esp32-hal-tinyusb.h>  // tud_disconnect(), tud_connect()
#endif

#include "system/UsbSessionTrace.h"
#if INX_HAS_AUDIO_MODULE
#include "abs/AbsDownloader.h"
#include "plex/MusicDownload.h"
#include "system/AudioPlayer.h"
#endif
#endif

#if FREEINK_CAP_USB_MSC
namespace {
/** The SD card as the host sees it, timing each read and write into UsbSessionTrace. */
class TimedBlockDevice final : public FsBlockDeviceInterface {
 public:
  void attach(FsBlockDeviceInterface* inner) { inner_ = inner; }
  void end() override { inner_->end(); }
  bool isBusy() override { return inner_->isBusy(); }
  Sector_t sectorCount() override { return inner_->sectorCount(); }
  bool syncDevice() override { return inner_->syncDevice(); }
  bool readSector(const Sector_t sector, uint8_t* dst) override {
    return timed(false, 1, [&] { return inner_->readSector(sector, dst); });
  }
  bool readSectors(const Sector_t sector, uint8_t* dst, const size_t ns) override {
    return timed(false, ns, [&] { return inner_->readSectors(sector, dst, ns); });
  }
  bool writeSector(const Sector_t sector, const uint8_t* src) override {
    return timed(true, 1, [&] { return inner_->writeSector(sector, src); });
  }
  bool writeSectors(const Sector_t sector, const uint8_t* src, const size_t ns) override {
    return timed(true, ns, [&] { return inner_->writeSectors(sector, src, ns); });
  }

 private:
  template <typename Op>
  static bool timed(const bool write, const size_t sectors, Op op) {
    UsbSessionTrace::operationStarted();
    const bool ok = op();
    UsbSessionTrace::operationFinished(write, static_cast<uint32_t>(sectors), ok);
    return ok;
  }
  FsBlockDeviceInterface* inner_ = nullptr;
};
TimedBlockDevice timedDevice;
}  // namespace
#endif

void UsbFileTransferActivity::onEnter() {
  Activity::onEnter();

  state = State::Preparing;
  render();

#if FREEINK_CAP_USB_MSC
#if INX_HAS_AUDIO_MODULE
  AudioPlayer::stop();  // it reads the card, which is about to be the host's
#endif
  UsbSessionTrace::record(UsbSessionTrace::Event::Start);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Drain any in-flight filesystem operation, flush the volume, then
  // reject even already-open FsFile handles before admitting USB I/O.
  auto* const rawBlockDevice = []() -> FsBlockDeviceInterface* {
    SdIoMutex::Lock lock;
#if INX_HAS_AUDIO_MODULE
    // The volume flush cannot publish file sizes held in open writer handles.
    if (!AbsDownloader::syncForUsb() || !MusicDownload::syncForUsb()) return nullptr;
#endif
    auto* device = SdMan.detachFilesystemForRawAccess();
    if (device) SdIoMutex::disableFilesystem();
    return device;
  }();
#else
  auto* const rawBlockDevice = SdMan.detachFilesystemForRawAccess();
#endif
  if (rawBlockDevice) {
    storageDetached = true;
    storageInUse_ = true;
    timedDevice.attach(rawBlockDevice);
  }
  if (!rawBlockDevice || !usb.begin(&timedDevice)) {
#if !FREEINK_DEVICE_METALIO_EINK4_PLUS
    if (storageDetached) SdMan.begin();
    storageDetached = false;
    storageInUse_ = false;
#endif
    state = State::Error;
    render();
    return;
  }

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // A clean attach, as the vendor firmware does: UsbMassStorage::begin() switched the USB-C port to
  // the OTG controller and started it in the same moment, so the host saw the serial device go and
  // the drive come mid-transition (Windows took ~30 s to mount it, and the link then stalled).
  // Detach, let the analog switch settle, attach again.
  tud_disconnect();
  delay(250);
  delay(100);
  tud_connect();
#endif
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // The bus as TinyUSB sees it, into the session trace (once; the handler stays registered).
  static bool busEventsHooked = false;
  if (!busEventsHooked) {
    busEventsHooked = true;
    USB.onEvent([](void*, esp_event_base_t, const int32_t id, void*) {
      switch (id) {
        case ARDUINO_USB_STARTED_EVENT:
          UsbSessionTrace::record(UsbSessionTrace::Event::BusMounted);
          break;
        case ARDUINO_USB_STOPPED_EVENT:
          UsbSessionTrace::record(UsbSessionTrace::Event::BusUnmounted);
          break;
        case ARDUINO_USB_SUSPEND_EVENT:
          UsbSessionTrace::record(UsbSessionTrace::Event::BusSuspended);
          break;
        case ARDUINO_USB_RESUME_EVENT:
          UsbSessionTrace::record(UsbSessionTrace::Event::BusResumed);
          break;
        default:
          break;
      }
    });
  }
#endif
  usbSessionStarted = true;
  state = State::WaitingForHost;
#else
  state = State::Error;
#endif

  render();
}

void UsbFileTransferActivity::onExit() {
#if FREEINK_CAP_USB_MSC
  if (usbSessionStarted) UsbSessionTrace::record(UsbSessionTrace::Event::Exit);
  if (usb.active()) usb.end();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Remount at boot even if USB initialization failed after detach.
  const bool restart = storageDetached;
#else
  const bool restart = usbSessionStarted;
  if (storageDetached) {
    SdMan.begin();
    storageDetached = false;
  }
  storageInUse_ = false;
#endif
  if (restart && !restartRequested) {
    restartRequested = true;
    handoffUsbOtgToSerialJtag();
    delay(20);
    esp_restart();
    return;
  }
#endif
  Activity::onExit();
}

void UsbFileTransferActivity::loop() {
#if FREEINK_CAP_USB_MSC



  const bool hostOwnsStorage = state == State::Connected || state == State::Accessed;
  if (!hostOwnsStorage && SubPage::closeInput(renderer, mappedInput, onBack)) return;
#else
  if (SubPage::closeInput(renderer, mappedInput, onBack)) return;
#endif

#if FREEINK_CAP_USB_MSC
#if FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_PICCO || FREEINK_DEVICE_STICKY || FREEINK_DEVICE_MURPHY_M4 || \
    FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (usbSessionStarted && state != State::Disconnecting && mappedInput.hasTouch()) {
    float tapX = 0.0f;
    float tapY = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, tapX, tapY)) {
      const char* actionLabel = state == State::WaitingForHost ? "Cancel" : "Disconnect";
      const ButtonBounds disconnectButton = usbActionButtonBounds(renderer, actionLabel);
      const int x = static_cast<int>(tapX * renderer.getScreenWidth());
      const int y = static_cast<int>(tapY * renderer.getScreenHeight());
      if (contains(disconnectButton, x, y)) {
        requestDisconnect();
        return;
      }
      mappedInput.restoreTouchTapInScreen(renderer, tapX, tapY);
    }
  }
#endif

  if (!usb.active()) return;
  {
    const uint32_t now = millis();
    if (lastLoopMs != 0) UsbSessionTrace::loopGap(now - lastLoopMs);
    lastLoopMs = now;
  }

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // The S31's USB has no VBUS sensing, so TinyUSB never sees the cable go: the bus only goes
  // quiet (suspended, as an idle host leaves it) and the drive stays "mounted". The charger does
  // see the cable's power. The session ends only when the charger says the power is gone (a failed
  // read says nothing: it once ended sessions with the computer still attached) and the bus is
  // quiet too, for 1.5 s.
  if (millis() - cableCheckedMs >= 500) {
    cableCheckedMs = millis();
    static const BatteryMonitor charger;
    bool known = false;
    const bool power = charger.isExternalPowerPresent(&known);
    const auto busState = usb.state();
    const bool busQuiet = usb.hostSuspended() || busState == freeink::UsbMassStorageState::Disconnected ||
                          busState == freeink::UsbMassStorageState::WaitingForHost;
    if (known && power) {
      cablePowerSeen = true;
      cableAbsentChecks = 0;
    } else if (known && !power && busQuiet && cablePowerSeen) {
      if (cableAbsentChecks == 0) UsbSessionTrace::record(UsbSessionTrace::Event::PowerAbsent);
      if (++cableAbsentChecks >= 3) {
        UsbSessionTrace::record(UsbSessionTrace::Event::Unplugged);
        finishAndGoBack();
        return;
      }
    } else {
      cableAbsentChecks = 0;
    }
  }
#endif

  const auto usbState = usb.state();
  if (usbState != freeink::UsbMassStorageState::Disconnected && hostGone) {
    hostGone = false;
    UsbSessionTrace::record(UsbSessionTrace::Event::HostBack);
  }
  State nextState = state;
  switch (usbState) {
    case freeink::UsbMassStorageState::WaitingForHost:
      nextState = State::WaitingForHost;
      break;
    case freeink::UsbMassStorageState::Connected:
      nextState = State::Connected;
      break;
    case freeink::UsbMassStorageState::Accessed:
      nextState = State::Accessed;
      break;
    case freeink::UsbMassStorageState::Disconnected:
      // Give the host a moment to mount it again before ending the session (and restarting).
      if (!hostGone) {
        hostGone = true;
        disconnectedSinceMs = millis();
        UsbSessionTrace::record(UsbSessionTrace::Event::HostDropped);
      }
      if (millis() - disconnectedSinceMs < kReconnectGraceMs) {
        nextState = State::WaitingForHost;
        break;
      }
      UsbSessionTrace::record(UsbSessionTrace::Event::GraceExpired);
      finishAndGoBack();
      return;
    case freeink::UsbMassStorageState::Ejected:
      UsbSessionTrace::record(UsbSessionTrace::Event::Ejected);
      finishAndGoBack();
      return;
    case freeink::UsbMassStorageState::IoError:
      nextState = State::Error;
      break;
    case freeink::UsbMassStorageState::Idle:
      return;
  }

  if (nextState != state) {
    using Ev = UsbSessionTrace::Event;
    UsbSessionTrace::record(nextState == State::Connected  ? Ev::Connected
                            : nextState == State::Accessed ? Ev::Accessed
                            : nextState == State::Error    ? Ev::IoError
                                                           : Ev::Waiting);
    // Connected and Accessed look the same: no redraw, as a refresh runs the panel driver at top
    // priority on both cores for up to 1.4 s, in the middle of the host's transfer.
    const bool looksSame = (state == State::Connected || state == State::Accessed) &&
                           (nextState == State::Connected || nextState == State::Accessed);
    state = nextState;
    if (!looksSame) render();
  }
#endif
}

bool UsbFileTransferActivity::preventAutoSleep() {
#if FREEINK_CAP_USB_MSC
  return state == State::Connected || state == State::Accessed;
#else
  return false;
#endif
}

void UsbFileTransferActivity::render() const {
  renderer.clearScreen();

  const int contentTop = SubPage::header(renderer, "File Transfer", "Usb");
  const int screenHeight = renderer.getScreenHeight();
  const int centerY = contentTop + (screenHeight - contentTop) / 2;

  const char* message = "Preparing USB transfer...";
  const char* detail = "";
  switch (state) {
    case State::Preparing:
      break;
    case State::WaitingForHost:
      message = "Not connected";
      break;
    case State::Connected:
    case State::Accessed:
      message = "Device connected";
      detail = "Transfer files from your computer";
      break;
    case State::Disconnecting:
      message = "Disconnecting device";
      break;
    case State::Error:
      message = "Could not start USB transfer";
      detail = "Press Back to return";
      break;
  }

#if FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_PICCO || FREEINK_DEVICE_STICKY || FREEINK_DEVICE_MURPHY_M4
#if FREEINK_CAP_USB_MSC
  const bool showDisconnectButton = usbSessionStarted && state != State::Disconnecting;
#else
  constexpr bool showDisconnectButton = false;
#endif
  const int screenWidth = renderer.getScreenWidth();
  const int illustrationX = (screenWidth - kIllustrationWidth) / 2;
  const int illustrationY = contentTop;
#if FREEINK_DEVICE_X4PRO
  renderer.bitmap.icon(UsbTransferSetup, illustrationX, illustrationY, kIllustrationWidth, kIllustrationHeight);
#elif FREEINK_DEVICE_PICCO
  renderer.bitmap.icon(BooxUsbTransferSetup, illustrationX, illustrationY, kIllustrationWidth, kIllustrationHeight);
#else
  renderer.bitmap.icon(StickyMurphyUsbTransferSetup, illustrationX, illustrationY, kIllustrationWidth,
                       kIllustrationHeight);
#endif

  const char* status = message;
  if (state == State::Connected || state == State::Accessed) status = "USB transfer connected";
  const char* translatedMessage = LanguageManager::translateText(message);
  const char* translatedDetail = LanguageManager::translateText(detail);
  const char* translatedStatus = LanguageManager::translateText(status);
  const int panelY = illustrationY + kIllustrationHeight + kPanelGap;
  const char* actionLabel = state == State::WaitingForHost ? "Cancel" : "Disconnect";
  const char* displayActionLabel = LanguageManager::translateText(actionLabel);
  const ButtonBounds disconnectButton = usbActionButtonBounds(renderer, actionLabel);
  const int panelBottom = showDisconnectButton
                              ? disconnectButton.y - kPanelButtonGap
                              : screenHeight - kActionMargin;
  const int panelHeight = std::max(1, panelBottom - panelY);
  for (int py = panelY; py < panelBottom; py += 2) {
    const int offset = ((py - panelY) & 2) != 0 ? 0 : 1;
    for (int px = offset; px < screenWidth; px += 2) renderer.drawPixel(px, py, true);
  }

  const int cardX = kCardPadding;
  const int cardY = panelY + kCardPadding;
  const int cardWidth = screenWidth - 2 * kCardPadding;
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  const int instructionFont = systemFontIdForPointSize(12);
  const int instructionLine = renderer.text.getLineHeight(instructionFont);
  const int tagFont = systemFontIdForPointSize(12);
  const int tagLine = renderer.text.getLineHeight(tagFont);
  const int tagHeight = tagLine + 8;
  int contentHeight = UiLayout::LIST_ITEM_HEIGHT;
  if (state == State::WaitingForHost) {
    contentHeight = 2 * kCardPadding + tagHeight + 10 + 3 * instructionLine + 8;
  } else if (state == State::Connected || state == State::Accessed) {
    contentHeight = 2 * kCardPadding + std::max(lineHeight, tagHeight);
  }
  const int cardHeight = std::max(1, std::min(contentHeight, panelHeight - 2 * kCardPadding));
  const bool rounded = SETTINGS.bitmapRoundedCorners != 0;
  BaseCarousel::renderShadow(renderer, cardX + 4, cardY + 4, cardWidth, cardHeight,
                             HomeTheme::CarouselShadowStyle::Gray);
  renderer.rectangle.fill(cardX, cardY, cardWidth, cardHeight, false, rounded);
  renderer.rectangle.render(cardX, cardY, cardWidth, cardHeight, true, rounded);

  if (state == State::WaitingForHost) {
    const char* notConnected = LanguageManager::translateText("Not connected");
    const int tagWidth = renderer.text.getWidth(tagFont, notConnected, EpdFontFamily::BOLD) + 24;
    const int tagX = cardX + cardWidth - kCardPadding - tagWidth;
    const int tagY = cardY + kCardPadding;
    renderer.rectangle.fill(tagX, tagY, tagWidth, tagLine + 8, true);
    renderer.text.render(tagFont, tagX + 12, tagY + 4, notConnected, false, EpdFontFamily::BOLD);

    const int instructionY = tagY + tagLine + 10;
    renderer.text.render(instructionFont, cardX + kCardPadding, instructionY,
                         LanguageManager::translateText("Instruction"), true,
                         EpdFontFamily::BOLD);
    renderer.text.render(instructionFont, cardX + kCardPadding, instructionY + instructionLine + 4,
                         LanguageManager::translateText("1. Connect cable to device."), true, EpdFontFamily::REGULAR);
    renderer.text.render(instructionFont, cardX + kCardPadding,
                         instructionY + 2 * instructionLine + 8,
                         LanguageManager::translateText("2. Connect the device to your PC."), true,
                         EpdFontFamily::REGULAR);
  } else if (state == State::Connected || state == State::Accessed) {
    const int connectedTagWidth = renderer.text.getWidth(tagFont, "Connected", EpdFontFamily::BOLD) + 24;
    const int connectedTagX = cardX + cardWidth - kCardPadding - connectedTagWidth;
    const int connectedTagY = cardY + kCardPadding;
    renderer.rectangle.fill(connectedTagX, connectedTagY, connectedTagWidth, tagHeight, true);
    renderer.text.render(tagFont, connectedTagX + 12,
                         connectedTagY + (tagHeight - tagLine) / 2,
                         "Connected", false, EpdFontFamily::BOLD);

    const int progressY = connectedTagY + (tagHeight - lineHeight) / 2;
    renderer.text.render(font, cardX + kCardPadding, progressY, LanguageManager::translateText("Transfer data"), true,
                         EpdFontFamily::REGULAR);
  } else {
    const int messageY = detail[0] == '\0'
                             ? cardY + (cardHeight - lineHeight) / 2
                             : cardY + (cardHeight - 2 * lineHeight - 4) / 2;
    renderer.text.centered(font, messageY, translatedStatus, true);
    if (detail[0] != '\0') renderer.text.centered(font, messageY + lineHeight + 4, translatedDetail, true);
  }
  if (showDisconnectButton) {
    Button::render(renderer, disconnectButton, displayActionLabel, true, font);
  }
#else
  const char* translatedMessage = LanguageManager::translateText(message);
  const char* translatedDetail = LanguageManager::translateText(detail);
  renderer.text.centered(systemFontId(), centerY - 24, translatedMessage, true);
  if (detail[0] != '\0') renderer.text.centered(systemFontId(), centerY + 10, translatedDetail, true);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS && FREEINK_CAP_USB_MSC
  // A button to end the session from the device (Cancel before a host mounts it).
  const int hintY = screenHeight - kActionMargin - Button::height - 30;
  if (usbSessionStarted && state != State::Disconnecting) {
    const char* actionLabel = state == State::WaitingForHost ? "Cancel" : "Disconnect";
    Button::render(renderer, usbActionButtonBounds(renderer, actionLabel), LanguageManager::translateText(actionLabel),
                   true, systemFontId());
  }
#else
  const int hintY = screenHeight - 30;
#endif
  renderer.text.centered(systemFontIdForPointSize(8), hintY,
                         LanguageManager::translateText(state == State::Connected || state == State::Accessed
                                                            ? "Eject the drive before unplugging"
                                                            : "Swipe up or press Back to cancel"),
                         true);
#endif
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

void UsbFileTransferActivity::requestDisconnect() {
#if FREEINK_CAP_USB_MSC
  if (!usbSessionStarted || state == State::Disconnecting) return;

  UsbSessionTrace::record(UsbSessionTrace::Event::Cancelled);
  state = State::Disconnecting;
  render();


  delay(100);
  usb.disconnectHost();
  finishAndGoBack();
#endif
}

void UsbFileTransferActivity::finishAndGoBack() {
  if (onBack) onBack();
}
