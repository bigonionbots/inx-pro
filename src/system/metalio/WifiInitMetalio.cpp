/**
 * @file WifiInitMetalio.cpp
 * @brief Wi-Fi's start on the Metalio, made to fit its internal RAM.
 *
 * The S31's internal RAM is short: the audio output keeps its I2S DMA buffers, and page-turner BLE
 * takes ~50 KB once started (and cannot be stopped). With too little left, joining failed (reason 4,
 * association expired) and streams could not connect. Every start goes through esp_wifi_init()
 * (Arduino's WiFi.mode()), wrapped at link time (-Wl,--wrap=esp_wifi_init): while BLE runs, the
 * static receive buffers it reserves in internal RAM go from 8 to 4 (~6.5 KB). It also logs the
 * driver's reason when the station drops, with the RAM left.
 */

#if FREEINK_DEVICE_METALIO_EINK4_PLUS && FREEINK_CAP_BLE_HID_HOST

#include <Arduino.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>

#include "system/Bluetooth.h"

extern "C" {

esp_err_t __real_esp_wifi_init(const wifi_init_config_t* config);

namespace {
/** Logs why the station dropped or failed to join (the driver's reason code) and the RAM left. */
void onDisconnected(void*, esp_event_base_t, int32_t, void* data) {
  const auto* event = static_cast<const wifi_event_sta_disconnected_t*>(data);
  INX_SERIAL.printf("[%lu] [WIFI] disconnected: reason %u, rssi %d, internal RAM %u free (largest %u, DMA %u)\n",
                    millis(), event ? event->reason : 0, event ? event->rssi : 0,
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)));
}
}  // namespace

esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t* config) {
  static bool handlerAdded = false;
  if (!handlerAdded) {
    handlerAdded =
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, onDisconnected, nullptr) == ESP_OK;
  }
  INX_SERIAL.printf("[%lu] [WIFI] init: internal RAM %u free (largest %u, DMA %u)\n", millis(),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)));
  if (!config || !bluetoothRunning()) return __real_esp_wifi_init(config);
  wifi_init_config_t trimmed = *config;
  if (trimmed.static_rx_buf_num > 4) trimmed.static_rx_buf_num = 4;
  return __real_esp_wifi_init(&trimmed);
}

}  // extern "C"

#endif
