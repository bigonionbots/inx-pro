#pragma once

/**
 * @file GameModeMetalio.h
 * @brief Metalio game mode: Game Boy / Color in a boot of its own that drives the panel directly.
 *
 * As on t5s3 (games/GameMode.h): launch() records the request in RTC memory and restarts; setup()
 * sees the record before the SDK display starts and calls run(), which brings the panel up through
 * EPDiy and scans it continuously (ScanVideo.h). Game mode has its own menu (GameMenu.h): the game
 * chooser, the starting orientation, the Bluetooth controllers, and Exit to reader, which restarts
 * into the normal UI. Leaving a game comes back to the menu. The record is cleared as soon as run()
 * starts, so a crash comes back to the normal UI.
 *
 * The normal UI's services (Wi-Fi, audio, fonts, the activity stack) are not running, so the
 * emulator has the CPU and internal RAM to itself, beside Bluetooth for gamepads (inx_gamepad.h),
 * which searches for a chosen pad (or any, if none is chosen) in pairing mode throughout. In a
 * game, Rotate switches between portrait (touch controls) and landscape (a gamepad only); a pad
 * plays in either. The power button, Menu or the pad's Home go back to the menu; Clean, or the
 * pad's L, R, ZL or ZR, give a full clearing refresh.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

namespace GameModeMetalio {

/** A game launch is waiting for this boot. */
bool pending();

/** Restarts into game mode: its menu, or straight into a game (a .gb / .gbc ROM path on the card). */
[[noreturn]] void launch(const char* romPath = nullptr);

/** Runs the pending game, then restarts into the normal UI. Call from setup() after gpio and SD. */
[[noreturn]] void run();

/**
 * At boot, after the saved light settings are applied: back from game mode, puts the frontlight as
 * it was when game mode was launched (game mode used the same). Once.
 */
void restoreLight();

}  // namespace GameModeMetalio

#endif
