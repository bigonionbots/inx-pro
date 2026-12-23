/**
 * @file WifiInitMetalio.cpp
 * @brief Wi-Fi's start on the Metalio, made to fit its internal RAM.
 *
 * The S31's internal RAM is short: the audio output keeps its I2S DMA buffers, and page-turner BLE
 * takes ~50 KB once started (and cannot be stopped). With too little left, joining failed (reason 4,
 * association expired) and streams could not connect. Every start goes through esp_wifi_init()
 * (Arduino's WiFi.mode()), wrapped at link time (-Wl,--wrap=esp_wifi_init): while BLE runs, the
 * static receive buffers it reserves in internal RAM go from 8 to 4 (~6.5 KB). It also logs the
 * driver's reason when the station drops, with the RAM left. (The Metalio build no longer has
 * page-turner BLE, so the trim does not apply there now; game mode's Bluetooth runs without Wi-Fi.)
 *
 * The driver stays resident once started. Arduino tears it down whenever Wi-Fi goes off
 * (esp_wifi_deinit(), and both default netifs destroyed) and builds it again at the next start; on
 * this IDF each cycle kept internal RAM back and split what was left (99 KB free, 74 KB largest block
 * -> 76 KB / 29 KB after one sync; 50 KB / 15 KB after an hour), until Wi-Fi could not start at all.
 * So esp_wifi_deinit() does nothing (Arduino has already stopped the radio with esp_wifi_stop()),
 * a second esp_wifi_init() succeeds without re-initialising, and the default netifs are made once
 * and kept. metalioWifiPreinit() starts and stops Wi-Fi once at boot, so that memory is taken while
 * internal RAM is still in one piece.
 */

#if FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <WiFi.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_wifi.h>

#include "system/Bluetooth.h"

extern "C" {

esp_err_t __real_esp_wifi_init(const wifi_init_config_t* config);
esp_netif_t* __real_esp_netif_create_default_wifi_sta();
esp_netif_t* __real_esp_netif_create_default_wifi_ap();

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

/** Logs hotspot clients joining, leaving and getting an address, with the RAM left. */
void onApEvent(void*, esp_event_base_t base, int32_t id, void*) {
  const char* what = base == IP_EVENT                       ? "client got an IP"
                     : id == WIFI_EVENT_AP_STACONNECTED    ? "client joined"
                     : id == WIFI_EVENT_AP_STADISCONNECTED ? "client left"
                                                           : "event";
  INX_SERIAL.printf("[%lu] [WIFI][AP] %s: internal RAM %u free (largest %u)\n", millis(), what,
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}
}  // namespace

namespace {
bool driverInitialised = false;
esp_netif_t* staNetif = nullptr;
esp_netif_t* apNetif = nullptr;
}  // namespace

esp_err_t __wrap_esp_wifi_deinit() { return ESP_OK; }  // resident: see the file comment

esp_netif_t* __wrap_esp_netif_create_default_wifi_sta() {
  if (!staNetif) staNetif = __real_esp_netif_create_default_wifi_sta();
  return staNetif;
}

esp_netif_t* __wrap_esp_netif_create_default_wifi_ap() {
  if (!apNetif) apNetif = __real_esp_netif_create_default_wifi_ap();
  return apNetif;
}

void __wrap_esp_netif_destroy_default_wifi(void*) {}  // kept for the next start

esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t* config) {
  if (driverInitialised) return ESP_OK;
  static bool handlerAdded = false;
  if (!handlerAdded) {
    handlerAdded =
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, onDisconnected, nullptr) == ESP_OK;
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, onApEvent, nullptr);
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, onApEvent, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, onApEvent, nullptr);
  }
  INX_SERIAL.printf("[%lu] [WIFI] init: internal RAM %u free (largest %u, DMA %u)\n", millis(),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)));
  esp_err_t result;
  if (!config || !bluetoothRunning()) {
    result = __real_esp_wifi_init(config);
  } else {
    wifi_init_config_t trimmed = *config;
    if (trimmed.static_rx_buf_num > 4) trimmed.static_rx_buf_num = 4;
    result = __real_esp_wifi_init(&trimmed);
  }
  driverInitialised = result == ESP_OK;
  return result;
}

}  // extern "C"

void metalioWifiPreinit() {
  WiFi.mode(WIFI_STA);
  WiFi.mode(WIFI_OFF);
  INX_SERIAL.printf("[%lu] [WIFI] driver resident: internal RAM %u free (largest %u)\n", millis(),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}

#endif
