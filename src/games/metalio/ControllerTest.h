#pragma once

/**
 * @file ControllerTest.h
 * @brief Metalio experiment: does a Bluetooth game controller speak BLE HID, and what does it send?
 *
 * Page-turner BLE (BleKeyboardHost) cannot start once the normal UI is up: its controller init
 * runs out of internal RAM. launch() records the request in RTC memory and restarts; setup() calls
 * run() once the display is up but before Wi-Fi and audio take their RAM. It starts NimBLE itself,
 * scans for 12 s logging every advertiser ([PADTEST]), connects to the likeliest game controller
 * (gamepad appearance, HID service, or a controller-like name), pairs, logs its services and HID
 * report map, and logs every input report for 40 s while the buttons are pressed. The results are
 * also saved to /.system/controllertest.log and printed on the next boot. Then it restarts.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

class GfxRenderer;
class HalGPIO;

namespace ControllerTest {

/** A test is waiting for this boot. */
bool pending();

/** Restarts into the test. */
[[noreturn]] void launch();

/** Logs the results file the last test left on the card, if any. */
void printPreviousResults();

/** Runs the pending test, then restarts. Call from setup() after the display, before Wi-Fi. */
[[noreturn]] void run(GfxRenderer& renderer, HalGPIO& gpio);

}  // namespace ControllerTest

#endif
