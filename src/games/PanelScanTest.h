#pragma once

/**
 * @file PanelScanTest.h
 * @brief Metalio experiment: how fast EPDiy can scan the panel, for a t5s3-style game mode.
 *
 * t5s3's game mode restarts into a boot that drives the panel itself and scans it continuously.
 * Whether that is worth building here depends on how long one scan of this panel takes. launch()
 * records the request in RTC memory and restarts; setup() calls run() before the SDK display
 * starts, which brings the panel up through EPDiy directly, times scans that drive no pixel
 * (whole panel, row windows, skipped rows), drives a box dark and light again to show the panel
 * answers, logs the results ([SCANTEST]) and restarts into the normal UI.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

namespace PanelScanTest {

/** A test is waiting for this boot. */
bool pending();

/** Restarts into the test. */
[[noreturn]] void launch();

/** Logs the results file the last test left on the card, if any. */
void printPreviousResults();

/** Runs the pending test, then restarts. Call from setup() before the SDK display starts. */
[[noreturn]] void run();

}  // namespace PanelScanTest

#endif
