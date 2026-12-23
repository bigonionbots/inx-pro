#if FREEINK_CAP_BLE_HID_HOST

#include "BluetoothActivity.h"

#include <BleKeyboardHost.h>
#include <GfxRenderer.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

#include "activity/page/SubPage.h"
#include "activity/page/components/global/Toggle.h"
#include "activity/settings/SettingsListLayout.h"
#include "images/LibraryFilterRight.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"
#include "system/MappedInputManager.h"
#include "system/BleMapping.h"
#include "system/Bluetooth.h"
#if INX_HAS_AUDIO_MODULE && INX_AUDIO_OUTPUT_BH1098
#include "system/metalio/MetalioHeadphones.h"
#define INX_BT_HEADPHONES 1
#else
#define INX_BT_HEADPHONES 0
#endif

namespace {
constexpr int kSideMargin = 20;
constexpr int kRightInset = 24;
constexpr int kCaretWidth = 32;
constexpr int kCaretHeight = 30;
constexpr int kRowHeight = SettingsListLayout::kRowHeight;
constexpr uint32_t kScanDurationMs = 10000;
constexpr uint32_t kLearnDurationMs = 15000;

constexpr ble_mapping::Action kMapActions[] = {ble_mapping::Action::NextPage, ble_mapping::Action::PreviousPage};

void drawRow(GfxRenderer& renderer, const int y, const char* label, const char* value, const bool hasCaret,
             const bool disabled = false, const bool divider = true) {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  const int textY = y + (kRowHeight - lineHeight) / 2;
  const int caretX = width - kRightInset - kCaretWidth;
  const int valueRight = hasCaret ? caretX - 12 : width - kRightInset;
  const char* translatedLabel = LanguageManager::translateText(label ? label : "");
  const char* translatedValue = LanguageManager::translateText(value ? value : "");
  const int valueWidth = translatedValue && translatedValue[0] != '\0' ? renderer.text.getWidth(font, translatedValue) : 0;
  const int labelMaxWidth = valueWidth > 0 ? valueRight - kSideMargin - valueWidth - 18 : valueRight - kSideMargin;
  const std::string labelText = renderer.text.truncate(font, translatedLabel ? translatedLabel : "", labelMaxWidth);

  if (disabled) {
    renderer.text.renderGray(font, kSideMargin, textY, labelText.c_str(), true, EpdFontFamily::REGULAR);
  } else {
    renderer.text.render(font, kSideMargin, textY, labelText.c_str(), true, EpdFontFamily::REGULAR);
  }
  if (valueWidth > 0) {
    if (disabled) {
      renderer.text.renderGray(font, valueRight - valueWidth, textY, translatedValue, true, EpdFontFamily::REGULAR);
    } else {
      renderer.text.render(font, valueRight - valueWidth, textY, translatedValue, true, EpdFontFamily::REGULAR);
    }
  }
  if (hasCaret) {
    renderer.bitmap.icon(LibraryFilterRight, caretX, y + (kRowHeight - kCaretHeight) / 2,
                         kCaretWidth, kCaretHeight);
  }
  if (divider) {
    renderer.line.render(SettingsListLayout::kDividerInset, y + kRowHeight - 1,
                         width - SettingsListLayout::kDividerInset, y + kRowHeight - 1, true,
                         LineRender::Style::Dotted);
  }
}

void drawToggleRow(GfxRenderer& renderer, const int y, const char* label, const bool enabled) {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  const int textY = y + (kRowHeight - lineHeight) / 2;
  renderer.text.render(font, kSideMargin, textY, LanguageManager::translateText(label ? label : ""), true,
                       EpdFontFamily::REGULAR);
  Toggle::render(renderer, width - kRightInset, y, kRowHeight, enabled);
  renderer.line.render(SettingsListLayout::kDividerInset, y + kRowHeight - 1,
                       width - SettingsListLayout::kDividerInset, y + kRowHeight - 1, true,
                       LineRender::Style::Dotted);
}

const char* connectionState() {
  if (!bluetoothEnabled()) return "Off";
  if (!BleHid.isRunning()) return "Unavailable";
  if (BleHid.isConnected()) return "Connected";
  if (BleHid.isConnecting()) return "Connecting...";
  if (BleHid.isScanning()) return "Scanning...";
  return "Not connected";
}

const char* connectedFriendlyName(const char* addr) {
  if (!addr || !BleHid.isConnected() || std::strcmp(addr, BleHid.connectedAddr()) != 0) return nullptr;
  const char* name = BleHid.connectedName();
  if (!name || name[0] == '\0' || std::strcmp(name, addr) == 0) return nullptr;
  return name;
}

const char* pairedDisplayName(const freeink::PairedHidDevice& peer) {
  if (const char* name = connectedFriendlyName(peer.addr)) return name;
  if (peer.name[0] != '\0' && std::strcmp(peer.name, peer.addr) != 0) return peer.name;
  return "BLE device";
}

const char* discoveredDisplayName(const freeink::DiscoveredDevice& device) {
  if (const char* name = connectedFriendlyName(device.addr)) return name;
  if (device.hasName && device.name[0] != '\0') return device.name;
  return "BLE device";
}

}

void BluetoothActivity::onEnter() {
  Activity::onEnter();
  ble_mapping::setLearningActive(false);
#if !FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (bluetoothEnabled()) startBluetooth();
#endif
  // The Metalio starts page-turner BLE only for its remote rows (Scan, Devices): once up it cannot be
  // stopped, and its RAM is what Wi-Fi needs to stream an audiobook (main.cpp).
  view_ = View::Menu;
  learningAction_ = -1;
  detailAddr_[0] = '\0';
  detailName_[0] = '\0';
  renderedSignature_ = 0;
  render();
}

void BluetoothActivity::onExit() {
  ble_mapping::setLearningActive(false);
  if (BleHid.isScanning()) BleHid.stopScan();
  scanPending_ = false;
#if INX_BT_HEADPHONES
  if (headphonesScanning_) MetalioHeadphones::scan(false);
  headphonesScanning_ = false;
#endif
  Activity::onExit();
}

uint32_t BluetoothActivity::signature() const {
  const uint32_t state = (bluetoothEnabled() ? 8u : 0u) | (scanPending_ ? 16u : 0u) | (scanStartFailed_ ? 32u : 0u) |
                         (BleHid.isConnected() ? 1u : BleHid.isConnecting() ? 2u : BleHid.isScanning() ? 4u : 0u);
  uint32_t view = 0;
  if (view_ == View::Devices) view = 1;
  if (view_ == View::Device) view = 2;
  if (view_ == View::Scan) view = 3;
  if (view_ == View::Mapping) view = 4;
#if INX_BT_HEADPHONES
  if (view_ == View::Headphones) view = 5;
  // The headphones' state, route and found count change what the menu and their page show.
  const uint32_t headphones = static_cast<uint32_t>(MetalioHeadphones::state()) * 31u +
                              static_cast<uint32_t>(MetalioHeadphones::output()) * 7u +
                              static_cast<uint32_t>(MetalioHeadphones::devices().size()) * 131u +
                              static_cast<uint32_t>(MetalioHeadphones::rememberedLabel().size()) * 1009u;
#else
  const uint32_t headphones = 0;
#endif
  return (state | static_cast<uint32_t>(BleHid.deviceCount()) << 8 | static_cast<uint32_t>(BleHid.pairedCount()) << 16 |
          view << 24 | static_cast<uint32_t>(learningAction_ + 1) << 28) ^
         headphones;
}

bool BluetoothActivity::detailIsConnected() const {
  return detailAddr_[0] != '\0' && BleHid.isConnected() &&
         std::strcmp(BleHid.connectedAddr(), detailAddr_) == 0;
}

const char* BluetoothActivity::detailTitle() const {
  if (const char* name = connectedFriendlyName(detailAddr_)) return name;
  if (detailName_[0] != '\0' && std::strcmp(detailName_, detailAddr_) != 0) return detailName_;
  return "BLE device";
}

void BluetoothActivity::render() {
  renderer.clearScreen();
  const char* title = "Bluetooth";
  if (view_ == View::Devices) title = "Devices";
  if (view_ == View::Device) title = detailTitle();
  if (view_ == View::Scan) title = "Scan for remote";
  if (view_ == View::Mapping) title = "Map buttons";
  if (view_ == View::Headphones) title = "Headphones";
  const int bodyTop = SubPage::header(renderer, title);
  const int font = systemFontId();
  int y = bodyTop;

  if (view_ == View::Menu) {
    drawToggleRow(renderer, y, bluetoothEnabled() ? "Disable" : "Enable", bluetoothEnabled());
    y += kRowHeight;
    drawRow(renderer, y, "Scan", "", true, !bluetoothEnabled());
    y += kRowHeight;
    char count[12] = {};
    if (BleHid.pairedCount() == 0) {
      std::snprintf(count, sizeof(count), "None");
    } else {
      std::snprintf(count, sizeof(count), "%u", static_cast<unsigned>(BleHid.pairedCount()));
    }
    drawRow(renderer, y, "Devices", count, true, false, false);
#if INX_BT_HEADPHONES
    y += kRowHeight;
    const std::string label = MetalioHeadphones::rememberedLabel();
    drawRow(renderer, y, "Headphones",
            MetalioHeadphones::state() == audiolink::BtState::Connected ? "Connected"
            : label.empty()                                             ? "None"
                                                                        : label.c_str(),
            true);
#endif
  } else if (view_ == View::Headphones) {
    renderHeadphones(y);
  } else if (view_ == View::Devices) {
    const uint8_t paired = BleHid.pairedCount();
    if (paired == 0) {
      drawRow(renderer, y, "No paired remotes", "", false);
    } else {
      for (uint8_t i = 0; i < paired; ++i) {
        const auto& peer = BleHid.paired(i);
        const char* label = pairedDisplayName(peer);
        const char* value = std::strcmp(peer.addr, BleHid.connectedAddr()) == 0 ? "Connected" : "";
        drawRow(renderer, y, label, value, true);
        y += kRowHeight;
      }
    }
  } else if (view_ == View::Device) {
    drawRow(renderer, y, "Status", connectionState(), true);
    y += kRowHeight;
    drawRow(renderer, y, "Map buttons", "", true);
  } else if (view_ == View::Mapping) {
    for (size_t i = 0; i < std::size(kMapActions); ++i) {
      char value[24] = {};
      uint32_t code = 0;
      if (ble_mapping::find(BleHid.connectedAddr(), kMapActions[i], code)) {
        ble_mapping::formatCode(value, sizeof(value), code);
      } else {
        std::snprintf(value, sizeof(value), "Not set");
      }
      if (learningAction_ == static_cast<int>(i)) {
        std::snprintf(value, sizeof(value), "Press remote button");
      }
      drawRow(renderer, y, ble_mapping::actionName(kMapActions[i]), value, false);
      y += kRowHeight;
    }
  } else {
    drawRow(renderer, y, BleHid.isScanning() || scanPending_ ? "Stop scan" : "Scan again", "", true);
    y += kRowHeight;
    const uint8_t found = BleHid.deviceCount();
    if (scanPending_) {
      drawRow(renderer, y, "Starting Bluetooth...", "", false);
    } else if (scanStartFailed_) {
      drawRow(renderer, y, "Bluetooth did not start", "", false);
    } else if (found == 0) {
      drawRow(renderer, y, BleHid.isScanning() ? "Looking for HID remotes..." : "No remotes found", "", false);
    } else {
      for (uint8_t i = 0; i < found; ++i) {
        const auto& device = BleHid.device(i);
        char value[16] = {};
        std::snprintf(value, sizeof(value), "%d dBm", device.rssi);
        drawRow(renderer, y, discoveredDisplayName(device), value, true);
        y += kRowHeight;
      }
    }
  }

  mappedInput.mapLabels("\xC2\xAB Back", "", "", "");
  renderer.displayBuffer();
  renderedSignature_ = signature();
}

namespace {
#if INX_BT_HEADPHONES
const char* headphonesStateName(const audiolink::BtState state) {
  switch (state) {
    case audiolink::BtState::Off:
      return "Speaker in use";
    case audiolink::BtState::Idle:
      return "Not connected";
    case audiolink::BtState::Scanning:
      return "Scanning";
    case audiolink::BtState::Connecting:
      return "Connecting";
    case audiolink::BtState::Connected:
      return "Connected";
  }
  return "";
}
#endif
}  // namespace

/**
 * Rows: play on headphones (toggle), the remembered headphones and their state, scan, forget,
 * then the headphones found. The audio chip owns them (MetalioHeadphones.h), not the BLE stack.
 */
void BluetoothActivity::renderHeadphones(int y) {
#if INX_BT_HEADPHONES
  const bool onHeadphones = MetalioHeadphones::output() == audiolink::Output::Bluetooth;
  drawToggleRow(renderer, y, "Play audio on headphones", onHeadphones);
  y += kRowHeight;
  const std::string label = MetalioHeadphones::rememberedLabel();
  drawRow(renderer, y, label.empty() ? "No headphones paired" : label.c_str(),
          headphonesStateName(MetalioHeadphones::state()), false);
  y += kRowHeight;
  drawRow(renderer, y, headphonesScanning_ ? "Stop scan" : "Scan for headphones", "", true);
  y += kRowHeight;
  drawRow(renderer, y, "Forget headphones", "", false, label.empty());
  y += kRowHeight;
  if (headphonesScanning_) {
    const auto found = MetalioHeadphones::devices();
    if (found.empty()) {
      drawRow(renderer, y,
              MetalioHeadphones::state() == audiolink::BtState::Scanning ? "Put the headphones in pairing mode..."
                                                                         : "No headphones found",
              "", false);
    }
    const int bottom = renderer.getScreenHeight() - kRowHeight;
    for (size_t i = 0; i < found.size() && y <= bottom; ++i) {
      drawRow(renderer, y, found[i].name.empty() ? "(no name)" : found[i].name.c_str(), "Connect", true);
      y += kRowHeight;
    }
  }
#else
  (void)y;
#endif
}

void BluetoothActivity::handleHeadphonesTap(const int row) {
#if INX_BT_HEADPHONES
  if (row == 0) {
    const bool onHeadphones = MetalioHeadphones::output() == audiolink::Output::Bluetooth;
    MetalioHeadphones::selectOutput(onHeadphones ? audiolink::Output::I2s : audiolink::Output::Bluetooth);
  } else if (row == 2) {
    headphonesScanning_ = !headphonesScanning_;
    MetalioHeadphones::scan(headphonesScanning_);
  } else if (row == 3) {
    if (!MetalioHeadphones::rememberedLabel().empty()) MetalioHeadphones::forget();
  } else if (row >= 4 && headphonesScanning_) {
    const auto found = MetalioHeadphones::devices();
    const int index = row - 4;
    if (index < static_cast<int>(found.size())) {
      headphonesScanning_ = false;
      MetalioHeadphones::connect(found[index].address);
    }
  }
  render();
#else
  (void)row;
#endif
}

void BluetoothActivity::startScan() {
  if (!bluetoothEnabled()) return;
  view_ = View::Scan;
  scanStartFailed_ = false;
  if (!BleHid.isRunning()) {
    // The Metalio starts the stack only on demand, in the background: show the scan page now and
    // start the scan from loop() once the stack is up, rather than leave the tap with no answer.
    startBluetooth();
    scanPending_ = true;
    render();
    return;
  }
  scanPending_ = false;
  BleHid.startScan(kScanDurationMs);
  render();
}

void BluetoothActivity::openDevices() {
  if (bluetoothEnabled()) startBluetooth();  // the paired list comes from the running stack
  view_ = View::Devices;
  render();
}

void BluetoothActivity::openDevice(const char* addr, const char* name) {
  std::snprintf(detailAddr_, sizeof(detailAddr_), "%s", addr ? addr : "");
  std::snprintf(detailName_, sizeof(detailName_), "%s", name ? name : "");
  if (detailAddr_[0] != '\0' && std::strcmp(detailAddr_, BleHid.connectedAddr()) != 0) {
    BleHid.connect(detailAddr_);
  }
  view_ = View::Device;
  render();
}

void BluetoothActivity::openPairedDevice(const int index) {
  if (index < 0 || index >= BleHid.pairedCount()) return;
  const auto& peer = BleHid.paired(static_cast<uint8_t>(index));
  openDevice(peer.addr, peer.name[0] ? peer.name : "");
}

void BluetoothActivity::openDiscoveredDevice(const int index) {
  if (index < 0 || index >= BleHid.deviceCount()) return;
  const auto& device = BleHid.device(static_cast<uint8_t>(index));
  openDevice(device.addr, device.hasName ? device.name : "");
  BleHid.releaseScanResults();
}

void BluetoothActivity::startLearning(const int actionIndex) {
  if (actionIndex < 0 || actionIndex >= static_cast<int>(std::size(kMapActions)) || !detailIsConnected()) return;
  freeink::RawButtonEvent event;
  while (BleHid.popRawButton(event)) {
  }
  learningAction_ = actionIndex;
  learningStartedAt_ = millis();
  ble_mapping::setLearningActive(true);
  render();
}

void BluetoothActivity::finishLearning() {
  learningAction_ = -1;
  ble_mapping::setLearningActive(false);
  render();
}

void BluetoothActivity::handleMappingInput() {
  if (learningAction_ < 0) return;

  freeink::RawButtonEvent event;
  while (BleHid.popRawButton(event)) {
    INX_SERIAL.printf("[BLE_MAP] raw pressed=%d rest=%d code=%06lX report=%u byte=%u value=%02X key=%02X mods=%02X\n",
                      event.pressed ? 1 : 0, event.wasRest ? 1 : 0, static_cast<unsigned long>(event.code()),
                      event.reportId, event.byteIndex, event.value, event.keycode, event.mods);
    if (!event.pressed || event.wasRest || event.code() == 0) continue;
    const bool saved = ble_mapping::learn(BleHid.connectedAddr(), event.code(), kMapActions[learningAction_]);
    INX_SERIAL.printf("[BLE_MAP] learn action=%s saved=%d addr=%s\n",
                      ble_mapping::actionName(kMapActions[learningAction_]), saved ? 1 : 0, BleHid.connectedAddr());
    if (saved) finishLearning();
    return;
  }

  freeink::KeyEvent key;
  while (BleHid.popKey(key)) {
    INX_SERIAL.printf("[BLE_MAP] key pressed=%d key=%02X mods=%02X special=%u ch=%02X\n", key.pressed ? 1 : 0,
                      key.keycode, key.mods, static_cast<unsigned>(key.special), static_cast<unsigned char>(key.ch));
    if (!key.pressed || key.mods != 0 || key.keycode == 0) continue;
    const uint32_t code = 0xFFFF00u | key.keycode;
    const bool saved = ble_mapping::learn(BleHid.connectedAddr(), code, kMapActions[learningAction_]);
    INX_SERIAL.printf("[BLE_MAP] learn decoded action=%s saved=%d code=%06lX addr=%s\n",
                      ble_mapping::actionName(kMapActions[learningAction_]), saved ? 1 : 0,
                      static_cast<unsigned long>(code), BleHid.connectedAddr());
    if (saved) finishLearning();
    return;
  }

  if (millis() - learningStartedAt_ >= kLearnDurationMs) finishLearning();
}

bool BluetoothActivity::handleTouchInput() {
  const auto close = [this] {
    if (view_ == View::Mapping) {
      view_ = View::Device;
      learningAction_ = -1;
      ble_mapping::setLearningActive(false);
      render();
    } else if (view_ == View::Headphones) {
#if INX_BT_HEADPHONES
      if (headphonesScanning_) MetalioHeadphones::scan(false);
#endif
      headphonesScanning_ = false;
      view_ = View::Menu;
      render();
    } else if (view_ == View::Devices || view_ == View::Device || view_ == View::Scan) {
      if (view_ == View::Scan && BleHid.isScanning()) BleHid.stopScan();
      scanPending_ = false;
      view_ = view_ == View::Device ? View::Devices : View::Menu;
      render();
    } else {
      onBack_();
    }
  };
  if (SubPage::closeInput(renderer, mappedInput, close)) return true;
  if (!mappedInput.hasTouch()) return false;
  if (view_ == View::Mapping && learningAction_ >= 0) {
    handleMappingInput();
    return true;
  }

  float tapNx = 0.0f;
  float tapNy = 0.0f;
  if (!mappedInput.wasTouchTapInScreen(renderer, tapNx, tapNy)) return false;

  const int tapY = static_cast<int>(tapNy * renderer.getScreenHeight());
  const int bodyTop = navigation::Menu::topPadding + navigation::Menu::iconSize + 20;
  const int row = (tapY - bodyTop) / kRowHeight;
  if (tapY < bodyTop || row < 0) return true;

  if (view_ == View::Menu) {
    if (row == 0) {
      const bool enabled = !bluetoothEnabled();
      setBluetoothEnabled(enabled);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
      if (!enabled) stopBluetooth();  // started by Scan / Devices / a book, not by the switch
#else
      if (enabled) startBluetooth();
      else stopBluetooth();
#endif
      render();
    } else if (row == 1) {
      startScan();
    } else if (row == 2) {
      openDevices();
    } else if (row == 3 && INX_BT_HEADPHONES) {
      view_ = View::Headphones;
      render();
    }
    return true;
  }

  if (view_ == View::Headphones) {
    handleHeadphonesTap(row);
    return true;
  }

  if (view_ == View::Devices) {
    if (row >= 0 && row < BleHid.pairedCount()) openPairedDevice(row);
    return true;
  }

  if (view_ == View::Device) {
    if (row == 0) {
      if (BleHid.isConnected() || BleHid.isConnecting()) {
        BleHid.disconnect();
      } else if (detailAddr_[0] != '\0') {
        BleHid.connect(detailAddr_);
      }
      render();
    } else if (row == 1 && detailIsConnected()) {
      view_ = View::Mapping;
      learningAction_ = -1;
      ble_mapping::setLearningActive(false);
      render();
    }
    return true;
  }

  if (view_ == View::Mapping) {
    const int mappingFirstRowY = bodyTop;
    const int mappingRow = (tapY - mappingFirstRowY) / kRowHeight;
    if (tapY >= mappingFirstRowY && mappingRow >= 0 && mappingRow < static_cast<int>(std::size(kMapActions))) {
      startLearning(mappingRow);
    }
    return true;
  }

  if (row == 0) {
    if (scanPending_) scanPending_ = false;
    else if (BleHid.isScanning()) BleHid.stopScan();
    else startScan();
    render();
  } else {
    openDiscoveredDevice(row - 1);
  }
  return true;
}

void BluetoothActivity::loop() {
  if (scanPending_ && view_ == View::Scan) {
    if (BleHid.isRunning()) {
      scanPending_ = false;
      BleHid.startScan(kScanDurationMs);
    } else if (!bluetoothStarting()) {
      scanPending_ = false;  // the start task ended without a running stack
      scanStartFailed_ = true;
    }
  }
  if (handleTouchInput()) return;
  handleMappingInput();

  const uint32_t currentSignature = signature();
  if (currentSignature != renderedSignature_) render();
}

#endif
