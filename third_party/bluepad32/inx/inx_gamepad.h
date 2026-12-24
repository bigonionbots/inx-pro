/**
 * @file inx_gamepad.h
 * @brief Bluetooth gamepads (Classic and LE) for Inx's game mode, on Bluepad32 and BTstack.
 *
 * Only the game-mode boot starts this: the controller then runs dual mode on the patched S31
 * framework (esp_bt_controller_set_classic_host). It cannot be stopped again before a restart.
 * Nothing here touches BTstack or Bluepad32 types, so callers need only this header.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Buttons, by position (an Xbox pad's A is SOUTH, a Nintendo pad's A is EAST). */
enum {
  INX_PAD_UP = 1u << 0,
  INX_PAD_DOWN = 1u << 1,
  INX_PAD_LEFT = 1u << 2,
  INX_PAD_RIGHT = 1u << 3,
  INX_PAD_SOUTH = 1u << 4,
  INX_PAD_EAST = 1u << 5,
  INX_PAD_WEST = 1u << 6,
  INX_PAD_NORTH = 1u << 7,
  INX_PAD_L = 1u << 8,
  INX_PAD_R = 1u << 9,
  INX_PAD_ZL = 1u << 10,
  INX_PAD_ZR = 1u << 11,
  INX_PAD_SELECT = 1u << 12,
  INX_PAD_START = 1u << 13,
  INX_PAD_SYSTEM = 1u << 14,
  INX_PAD_CAPTURE = 1u << 15,
};

typedef enum {
  INX_PAD_STATE_OFF = 0,
  INX_PAD_STATE_STARTING,   ///< controller and host coming up
  INX_PAD_STATE_SEARCHING,  ///< up; looking for a gamepad in pairing mode, and accepting bonded ones
  INX_PAD_STATE_CONNECTED,  ///< a gamepad is connected and ready
} inx_pad_state_t;

/**
 * Starts Bluetooth and the host on its own task (pinned to @p core). Returns false if the task
 * could not be made. Call once; later calls do nothing and return true.
 */
bool inx_gamepad_start(int core, unsigned priority);

/**
 * Bluetooth LE gamepads (searched and connected beside Classic ones) on or off. Read as Bluetooth
 * starts: call before inx_gamepad_start(). Kept by Bluepad32 in NVS ("ble_enabled"), written only
 * when it changes.
 */
void inx_gamepad_set_le(bool on);

inx_pad_state_t inx_gamepad_state(void);

/** INX_PAD_* bits held now. The left stick also sets the d-pad bits. */
uint32_t inx_gamepad_buttons(void);

/** Counts reports from the gamepad (changes the caller can watch for). */
uint32_t inx_gamepad_report_count(void);

/** Name of the connected gamepad (or the last one), "" if none. */
void inx_gamepad_name(char* out, size_t size);

/** Forgets every bonded gamepad (from any task). */
void inx_gamepad_forget_all(void);

/** Most controllers inx_gamepad_set_allowed() takes. */
#define INX_PAD_MAX_ALLOWED 4

/**
 * Only these controllers (Bluetooth addresses) may connect; none (count 0) lets any gamepad in
 * pairing mode connect. Call from any task, before or after inx_gamepad_start().
 */
void inx_gamepad_set_allowed(const uint8_t (*addresses)[6], size_t count);

/** A controller seen in pairing mode while choosing. */
typedef struct {
  uint8_t address[6];
  char name[40];
  uint16_t device_class;  ///< Bluetooth class of device (0x2504 joystick, 0x2508 gamepad)
} inx_pad_found_t;

/**
 * Choosing: while on, gamepads in pairing mode are listed (inx_gamepad_found) and not connected,
 * and the search runs even with a pad connected. Turning it on clears the list.
 */
void inx_gamepad_choose(bool on);

/** Copies up to max controllers found while choosing; returns how many there are. */
size_t inx_gamepad_found(inx_pad_found_t* out, size_t max);

/** Address of the connected gamepad (or the last one); false if none has connected. */
bool inx_gamepad_address(uint8_t out[6]);

#ifdef __cplusplus
}
#endif
