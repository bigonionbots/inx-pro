#pragma once

/**
 * @file GameModeMetalio.h
 * @brief Metalio game mode: Game Boy / Color in a boot of its own that drives the panel directly.
 *
 * As on t5s3 (games/GameMode.h): launching a game records the ROM in RTC memory and restarts;
 * setup() sees the record before the SDK display starts and calls run(), which brings the panel up
 * through EPDiy and scans it continuously (ScanVideo.h). Leaving the game restarts into the normal
 * UI. The record is cleared as soon as run() starts, so a crash comes back to the normal UI.
 *
 * The normal UI's services (Wi-Fi, audio, fonts, the activity stack) are not running, so the
 * emulator has the CPU and internal RAM to itself, beside Bluetooth for gamepads (inx_gamepad.h),
 * which searches for a pad in pairing mode for the whole game. Rotate switches between portrait
 * (touch controls) and landscape (a gamepad only); a pad plays in either. The power button, Exit or
 * the pad's Home leave; Clean, or the pad's L, R, ZL or ZR, give a full clearing refresh.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

namespace GameModeMetalio {

/** A game launch is waiting for this boot. */
bool pending();

/** Restarts into a game: a .gb / .gbc ROM path on the SD card. */
[[noreturn]] void launch(const char* romPath);

/** Runs the pending game, then restarts into the normal UI. Call from setup() after gpio and SD. */
[[noreturn]] void run();

}  // namespace GameModeMetalio

#endif
