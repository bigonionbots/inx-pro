/**
 * @file inx_gamepad.c
 * @brief Bluepad32 "custom platform" for Inx: gamepad state kept in atomics for the game loop.
 */
#include "inx_gamepad.h"

#include <btstack_port_esp32.h>
#include <btstack_run_loop.h>
#include <hci_dump.h>
#include <hci_dump_embedded_stdout.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <uni.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static atomic_uint s_state = INX_PAD_STATE_OFF;
static atomic_uint s_buttons;
static atomic_uint s_reports;
static atomic_bool s_started;
static char s_name[48];  // written on the BTstack task, read by others: a short tear is harmless
static uint8_t s_address[6];
static atomic_bool s_have_address;

// Allowed controllers: written by any task with the count at 0 first, read on the BTstack task.
static uint8_t s_allowed[INX_PAD_MAX_ALLOWED][6];
static atomic_uint s_allowed_count;

// Choosing: the BTstack task appends (entry first, then the count), others read.
#define INX_PAD_MAX_FOUND 8
static atomic_bool s_choosing;
static inx_pad_found_t s_found[INX_PAD_MAX_FOUND];
static atomic_uint s_found_count;
static bd_addr_t s_last_ignored;

/** Internal RAM now, for game mode's budget (an LE pad took far more than a Classic one). */
static void log_ram(const char* step) {
  printf("[inx pad] %s: internal RAM %u free (largest %u, DMA %u)\n", step,
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
}

static bool pad_allowed(const bd_addr_t addr) {
  const unsigned count = atomic_load(&s_allowed_count);
  if (count == 0) return true;
  for (unsigned i = 0; i < count && i < INX_PAD_MAX_ALLOWED; ++i) {
    if (memcmp(s_allowed[i], addr, 6) == 0) return true;
  }
  return false;
}

/** Choosing: adds a controller to the found list, or fills in its name. */
static void pad_note_found(const bd_addr_t addr, const char* name, const uint16_t cod) {
  const unsigned count = atomic_load(&s_found_count);
  for (unsigned i = 0; i < count; ++i) {
    if (memcmp(s_found[i].address, addr, 6) != 0) continue;
    if (s_found[i].name[0] == 0 && name && name[0]) strncpy(s_found[i].name, name, sizeof(s_found[i].name) - 1);
    return;
  }
  if (count >= INX_PAD_MAX_FOUND) return;
  inx_pad_found_t* entry = &s_found[count];
  memset(entry, 0, sizeof(*entry));
  memcpy(entry->address, addr, 6);
  if (name) strncpy(entry->name, name, sizeof(entry->name) - 1);
  entry->device_class = cod;
  atomic_store(&s_found_count, count + 1);
  printf("[inx pad] choosing: found %s '%s' (class 0x%04x)\n", bd_addr_to_str(addr), name ? name : "", cod);
}

/** Analog sticks run -512..511; past this they count as the d-pad. */
#define INX_STICK_THRESHOLD 192

static void pad_init(int argc, const char** argv) {
  (void)argc;
  (void)argv;
}

static void pad_on_init_complete(void) {
  printf("[inx pad] Bluetooth up, searching\n");
  atomic_store(&s_state, INX_PAD_STATE_SEARCHING);
  uni_bt_start_scanning_and_autoconnect_unsafe();
  uni_bt_allow_incoming_connections(true);
  // No pairing or encryption on the gamepad's link (security mode 2, level 0). The S31's BR/EDR
  // controller (esp32s31-bt-lib cc027ec) accepts Set Connection Encryption after pairing but never
  // reports Encryption Change, so an encrypted HID channel never opens. Pads that do not insist on
  // encryption (the abxylute M4 in HID mode; most pads, per Bluepad32) connect without it.
  gap_set_security_mode(GAP_SECURITY_MODE_2);
  gap_set_security_level(LEVEL_0);
}

/** While a found gamepad connects, inquiry pauses (one radio, and the S31 controller was slow to
 * finish a connection with inquiry running); it resumes if the pad has not connected by then. */
#define INX_CONNECT_PAUSE_MS 30000
static btstack_timer_source_t s_resume_timer;
static bool s_search_paused;

static void resume_search(btstack_timer_source_t* ts) {
  (void)ts;
  s_search_paused = false;
  if (atomic_load(&s_state) == INX_PAD_STATE_CONNECTED) return;
  printf("[inx pad] not connected in %d s, searching again\n", INX_CONNECT_PAUSE_MS / 1000);
  uni_bt_start_scanning_and_autoconnect_unsafe();
}

static void pause_search(void) {
  if (s_search_paused) return;
  s_search_paused = true;
  printf("[inx pad] pausing search while it connects\n");
  uni_bt_stop_scanning_unsafe();
  btstack_run_loop_set_timer_handler(&s_resume_timer, resume_search);
  btstack_run_loop_set_timer(&s_resume_timer, INX_CONNECT_PAUSE_MS);
  btstack_run_loop_add_timer(&s_resume_timer);
}

static uni_error_t pad_on_device_discovered(bd_addr_t addr, const char* name, uint16_t cod, uint8_t rssi) {
  // Only peripherals (keyboards, mice, gamepads): the S31 has no inquiry filter (uni_bt_setup.c).
  if ((cod & UNI_BT_COD_MAJOR_MASK) != UNI_BT_COD_MAJOR_PERIPHERAL) {
    if (memcmp(s_last_ignored, addr, 6) != 0) {  // once per device in a row: inquiry repeats
      memcpy(s_last_ignored, addr, 6);
      printf("[inx pad] ignoring %s '%s': class 0x%04x is not a peripheral\n", bd_addr_to_str(addr), name ? name : "",
             cod);
    }
    return UNI_ERROR_IGNORE_DEVICE;
  }
  // A keyboard alone is not a gamepad (some pads report keyboard plus gamepad; those pass).
  if ((cod & UNI_BT_COD_MINOR_MASK) == UNI_BT_COD_MINOR_KEYBOARD) {
    printf("[inx pad] ignoring keyboard\n");
    return UNI_ERROR_IGNORE_DEVICE;
  }
  if (atomic_load(&s_choosing)) {
    pad_note_found(addr, name, cod);
    return UNI_ERROR_IGNORE_DEVICE;
  }
  if (!pad_allowed(addr)) {
    if (memcmp(s_last_ignored, addr, 6) != 0) {
      memcpy(s_last_ignored, addr, 6);
      printf("[inx pad] ignoring %s '%s': not a chosen controller\n", bd_addr_to_str(addr), name ? name : "");
    }
    return UNI_ERROR_IGNORE_DEVICE;
  }
  printf("[inx pad] found %s '%s' (class 0x%04x)\n", bd_addr_to_str(addr), name ? name : "", cod);
  log_ram("found");
  pause_search();
  return UNI_ERROR_SUCCESS;
}

static void pad_on_device_connected(uni_hid_device_t* d) {
  printf("[inx pad] connected %s\n", bd_addr_to_str(d->conn.btaddr));
  log_ram("connected");
}

static void pad_on_device_disconnected(uni_hid_device_t* d) {
  printf("[inx pad] disconnected '%s'\n", d->name);
  atomic_store(&s_buttons, 0);
  atomic_store(&s_state, INX_PAD_STATE_SEARCHING);
  uni_bt_start_scanning_and_autoconnect_unsafe();
}

static uni_error_t pad_on_device_ready(uni_hid_device_t* d) {
  if (!pad_allowed(d->conn.btaddr)) {  // one that connected to us by itself
    printf("[inx pad] refusing %s '%s': not a chosen controller\n", bd_addr_to_str(d->conn.btaddr), d->name);
    return UNI_ERROR_IGNORE_DEVICE;
  }
  memcpy(s_address, d->conn.btaddr, 6);
  atomic_store(&s_have_address, true);
  strncpy(s_name, d->name, sizeof(s_name) - 1);
  s_name[sizeof(s_name) - 1] = 0;
  printf("[inx pad] ready '%s' (type %d)\n", d->name, d->controller_type);
  log_ram("ready");
  atomic_store(&s_state, INX_PAD_STATE_CONNECTED);
  // One gamepad is enough; stop inquiry so it does not take radio time from the reports.
  if (!atomic_load(&s_choosing)) uni_bt_stop_scanning_unsafe();
  return UNI_ERROR_SUCCESS;
}

static void pad_on_controller_data(uni_hid_device_t* d, uni_controller_t* ctl) {
  (void)d;
  if (ctl->klass != UNI_CONTROLLER_CLASS_GAMEPAD) return;
  const uni_gamepad_t* gp = &ctl->gamepad;
  uint32_t b = 0;
  if (gp->dpad & DPAD_UP) b |= INX_PAD_UP;
  if (gp->dpad & DPAD_DOWN) b |= INX_PAD_DOWN;
  if (gp->dpad & DPAD_LEFT) b |= INX_PAD_LEFT;
  if (gp->dpad & DPAD_RIGHT) b |= INX_PAD_RIGHT;
  if (gp->axis_y < -INX_STICK_THRESHOLD) b |= INX_PAD_UP;
  if (gp->axis_y > INX_STICK_THRESHOLD) b |= INX_PAD_DOWN;
  if (gp->axis_x < -INX_STICK_THRESHOLD) b |= INX_PAD_LEFT;
  if (gp->axis_x > INX_STICK_THRESHOLD) b |= INX_PAD_RIGHT;
  if (gp->buttons & BUTTON_A) b |= INX_PAD_SOUTH;
  if (gp->buttons & BUTTON_B) b |= INX_PAD_EAST;
  if (gp->buttons & BUTTON_X) b |= INX_PAD_WEST;
  if (gp->buttons & BUTTON_Y) b |= INX_PAD_NORTH;
  if (gp->buttons & BUTTON_SHOULDER_L) b |= INX_PAD_L;
  if (gp->buttons & BUTTON_SHOULDER_R) b |= INX_PAD_R;
  if (gp->buttons & BUTTON_TRIGGER_L) b |= INX_PAD_ZL;
  if (gp->buttons & BUTTON_TRIGGER_R) b |= INX_PAD_ZR;
  if (gp->misc_buttons & MISC_BUTTON_SELECT) b |= INX_PAD_SELECT;
  if (gp->misc_buttons & MISC_BUTTON_START) b |= INX_PAD_START;
  if (gp->misc_buttons & MISC_BUTTON_SYSTEM) b |= INX_PAD_SYSTEM;
  if (gp->misc_buttons & MISC_BUTTON_CAPTURE) b |= INX_PAD_CAPTURE;
  atomic_store(&s_buttons, b);
  atomic_fetch_add(&s_reports, 1);
}

static const uni_property_t* pad_get_property(uni_property_idx_t idx) {
  (void)idx;
  return NULL;
}

static void pad_on_oob_event(uni_platform_oob_event_t event, void* data) {
  (void)event;
  (void)data;
}

static struct uni_platform s_platform = {
    .name = "inx",
    .init = pad_init,
    .on_init_complete = pad_on_init_complete,
    .on_device_discovered = pad_on_device_discovered,
    .on_device_connected = pad_on_device_connected,
    .on_device_disconnected = pad_on_device_disconnected,
    .on_device_ready = pad_on_device_ready,
    .on_controller_data = pad_on_controller_data,
    .get_property = pad_get_property,
    .on_oob_event = pad_on_oob_event,
};

static void pad_task(void* arg) {
  (void)arg;
  // BTstack's log_error lines on the console; packets stay out of it.
  hci_dump_init(hci_dump_embedded_stdout_get_instance());
  hci_dump_enable_packet_log(false);
  btstack_init();
  uni_platform_set_custom(&s_platform);
  uni_init(0, NULL);
  btstack_run_loop_execute();  // does not return
  vTaskDelete(NULL);
}

void inx_gamepad_set_le(bool on) {
  if (uni_bt_le_is_enabled() != on) uni_bt_le_set_enabled(on);
  printf("[inx pad] LE gamepads %s\n", on ? "on" : "off");
}

bool inx_gamepad_start(int core, unsigned priority) {
  if (atomic_exchange(&s_started, true)) return true;
  printf("[inx pad] start (state %u)\n", atomic_load(&s_state));
  atomic_store(&s_state, INX_PAD_STATE_STARTING);
  // Internal stack: the host writes bonds to NVS (flash), which a PSRAM stack cannot do.
  if (xTaskCreatePinnedToCore(pad_task, "btstack", 8192, NULL, priority, NULL, core) != pdPASS) {
    atomic_store(&s_state, INX_PAD_STATE_OFF);
    atomic_store(&s_started, false);
    return false;
  }
  return true;
}

inx_pad_state_t inx_gamepad_state(void) { return (inx_pad_state_t)atomic_load(&s_state); }

uint32_t inx_gamepad_buttons(void) { return atomic_load(&s_buttons); }

uint32_t inx_gamepad_report_count(void) { return atomic_load(&s_reports); }

void inx_gamepad_name(char* out, size_t size) {
  if (!out || size == 0) return;
  strncpy(out, s_name, size - 1);
  out[size - 1] = 0;
}

void inx_gamepad_set_allowed(const uint8_t (*addresses)[6], size_t count) {
  if (count > INX_PAD_MAX_ALLOWED) count = INX_PAD_MAX_ALLOWED;
  atomic_store(&s_allowed_count, 0);
  for (size_t i = 0; i < count; ++i) memcpy(s_allowed[i], addresses[i], 6);
  memset(s_last_ignored, 0, sizeof(s_last_ignored));
  atomic_store(&s_allowed_count, (unsigned)count);
}

void inx_gamepad_choose(bool on) {
  printf("[inx pad] choosing %s\n", on ? "on: searching for any controller" : "off");
  if (on) atomic_store(&s_found_count, 0);
  atomic_store(&s_choosing, on);
  if (atomic_load(&s_state) == INX_PAD_STATE_OFF) return;
  // With a pad connected the search was stopped; choosing needs it (the BTstack task runs it).
  if (on) {
    uni_bt_start_scanning_and_autoconnect_safe();
  } else if (atomic_load(&s_state) == INX_PAD_STATE_CONNECTED) {
    uni_bt_stop_scanning_safe();
  }
}

size_t inx_gamepad_found(inx_pad_found_t* out, size_t max) {
  const unsigned count = atomic_load(&s_found_count);
  for (unsigned i = 0; i < count && i < max; ++i) out[i] = s_found[i];
  return count;
}

bool inx_gamepad_address(uint8_t out[6]) {
  if (!atomic_load(&s_have_address)) return false;
  memcpy(out, s_address, 6);
  return true;
}

void inx_gamepad_forget_all(void) {
  if (atomic_load(&s_state) != INX_PAD_STATE_OFF) uni_bt_del_keys_safe();
}
