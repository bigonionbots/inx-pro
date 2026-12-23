#include "Bluetooth.h"

#include <esp_heap_caps.h>

#if FREEINK_CAP_BLE_HID_HOST

#include <Arduino.h>
#include <BleKeyboardHost.h>
#include <SDCardManager.h>
#include <Serialization.h>

#include <atomic>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {
constexpr char kPreferencesFile[] = "/.system/bluetooth.bin";
constexpr uint8_t kPreferencesVersion = 1;

std::atomic<bool> startInFlight{false};
std::atomic<bool> stopRequested{false};
std::atomic<bool> preferenceLoaded{false};
std::atomic<bool> bluetoothEnabledState{false};

void loadPreference() {
  bool enabled = false;
  FsFile file;
  if (SdMan.openFileForRead("CPS", kPreferencesFile, file)) {
    uint8_t version = 0;
    uint8_t storedValue = 0;
    serialization::readPod(file, version);
    serialization::readPod(file, storedValue);
    file.close();
    if (version == kPreferencesVersion && storedValue <= 1) enabled = storedValue != 0;
  }
  bluetoothEnabledState.store(enabled, std::memory_order_release);
  preferenceLoaded.store(true, std::memory_order_release);
}

void ensurePreferenceLoaded() {
  if (!preferenceLoaded.load(std::memory_order_acquire)) loadPreference();
}

void startTaskEntry(void*) {
  if (!stopRequested.load(std::memory_order_acquire)) {
    const size_t internalBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const bool started = BleHid.begin("Inx Reader");
    INX_SERIAL.printf("[BLE] begin result=%d running=%d addr=%s internal RAM %u -> %u free (largest %u)\n",
                      started ? 1 : 0, BleHid.isRunning() ? 1 : 0, BleHid.connectedAddr(),
                      static_cast<unsigned>(internalBefore),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                      static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  }
  startInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}
}

bool bluetoothEnabled() {
  ensurePreferenceLoaded();
  return bluetoothEnabledState.load(std::memory_order_acquire);
}

bool setBluetoothEnabled(const bool enabled) {
  ensurePreferenceLoaded();
  bluetoothEnabledState.store(enabled, std::memory_order_release);

  FsFile file;
  SdMan.mkdir("/.system");
  if (!SdMan.openFileForWrite("CPS", kPreferencesFile, file)) return false;
  serialization::writePod(file, kPreferencesVersion);
  serialization::writePod(file, static_cast<uint8_t>(enabled ? 1 : 0));
  file.close();
  return true;
}

bool bluetoothRunning() { return BleHid.isRunning(); }

bool bluetoothStarting() { return startInFlight.load(std::memory_order_acquire); }

void startBluetooth() {
  if (!bluetoothEnabled()) return;
  stopRequested.store(false, std::memory_order_release);
  if (BleHid.isRunning() || BleHid.isStopping() || startInFlight.exchange(true)) return;
  if (xTaskCreate(startTaskEntry, "ble-start", 3072, nullptr, 2, nullptr) != pdPASS) {
    startInFlight.store(false, std::memory_order_release);
  }
}

void stopBluetooth() {
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // The S31's controller asserts when it is deinitialised (btdm_osal_elem_mempool_deinit on
  // framework 61.04.00-RC1), so the stack stays up: only the remote is let go.
  if (BleHid.isConnected() || BleHid.isConnecting()) BleHid.disconnect();
  if (BleHid.isScanning()) BleHid.stopScan();
  INX_SERIAL.printf("[BLE] stop: remote released, stack kept (Metalio)\n");
  return;
#endif
  stopRequested.store(true, std::memory_order_release);
  const uint32_t startedAt = millis();
  while (startInFlight.load(std::memory_order_acquire) && millis() - startedAt < 2000) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (BleHid.isRunning() || BleHid.isStopping()) BleHid.end(2000);
}

#else

bool bluetoothEnabled() { return false; }
bool setBluetoothEnabled(bool) { return false; }
bool bluetoothRunning() { return false; }
bool bluetoothStarting() { return false; }
void startBluetooth() {}
void stopBluetooth() {}

#endif
