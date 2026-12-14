#pragma once

/**
 * @file UsbSessionTrace.h
 * @brief What happened in the last USB File Transfer session, kept across the restart that ends it.
 *
 * While the SD card is a USB drive the USB port is not the serial console (on the Metalio the port
 * is switched to the OTG controller), and the session ends with a restart, so a dropped transfer
 * leaves no log. The screen records its events here, in memory that survives a software restart,
 * and the next boot prints them and saves them to /usb-trace.txt (once). Lost on power-off.
 */

#include <cstdint>

namespace UsbSessionTrace {

enum class Event : uint8_t {
  Start = 1,     ///< the drive is offered to the host
  Waiting,       ///< no host yet
  Connected,     ///< the host mounted it
  Accessed,      ///< the host read or wrote it
  HostDropped,   ///< the host unmounted it (a reset, a cable pull)
  HostBack,      ///< it came back within the grace period
  GraceExpired,  ///< it did not: the session ends
  Ejected,       ///< the host ejected it
  Cancelled,     ///< the user ended it on the device
  IoError,       ///< an SD read or write failed
  Exit,          ///< the screen closed (the restart follows)
  Unplugged,     ///< the cable's power went (the charger saw it): the session ends
  BusMounted,    ///< TinyUSB: the host configured the device (tud_mount)
  BusUnmounted,  ///< TinyUSB: unmounted (a bus reset, or the cable)
  BusSuspended,  ///< TinyUSB: the host suspended the bus
  BusResumed,    ///< TinyUSB: the host resumed it
  PowerAbsent,   ///< the charger reported no cable power (the session may end on it)
};

/** The longest gap between the transfer screen's loops (a stalled main loop), recorded by the screen. */
void loopGap(uint32_t gapMs);

void record(Event event);

/** Around each SD read or write the host asks for (see TimedBlockDevice in UsbFileTransferActivity.cpp). */
void operationStarted();
void operationFinished(bool write, uint32_t sectors, bool ok);

/** At boot (after the SD card): prints the previous session's events, if any, and saves them once. */
void reportPrevious();

}  // namespace UsbSessionTrace
