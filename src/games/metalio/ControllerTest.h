#pragma once

/**
 * @file ControllerTest.h
 * @brief Metalio experiment: pair a Bluetooth game controller (Classic or LE) and show its buttons.
 *
 * Bluetooth cannot start once the normal UI is up (the controller runs out of internal RAM), and
 * only a game-mode boot asks the controller for Bluetooth Classic. launch() records the request in
 * RTC memory and restarts; setup() calls run() once the display is up but before Wi-Fi and audio
 * take their RAM. It starts Bluepad32 on BTstack (third_party/bluepad32, inx_gamepad.h), searches
 * for 60 s for a controller in pairing mode (or a bonded one), then logs every button change for
 * 40 s ([PADTEST]). The results are also saved to /.system/controllertest.log and printed on the
 * next boot. Then it restarts.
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
