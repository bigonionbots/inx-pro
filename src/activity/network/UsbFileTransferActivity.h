#pragma once

/**
 * @file UsbFileTransferActivity.h
 * @brief Basic USB file-transfer screen.
 */

#include <functional>

#include <BoardConfig.h>

#include "activity/Activity.h"

#if FREEINK_CAP_USB_MSC
#include <UsbMassStorage.h>
#endif

class UsbFileTransferActivity final : public Activity {
 public:
  UsbFileTransferActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                          const std::function<void()>& onBack)
      : Activity("USB", renderer, mappedInput), onBack(onBack) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override;

  /** The SD card is the host's (a session is up): main-loop services that read or write it pause. */
  static bool storageInUse() { return storageInUse_; }

 private:
  enum class State { Preparing, WaitingForHost, Connected, Accessed, Disconnecting, Error };

  const std::function<void()> onBack;
  State state = State::Preparing;

#if FREEINK_CAP_USB_MSC
  freeink::UsbMassStorage usb;
  bool storageDetached = false;
  bool usbSessionStarted = false;
  bool restartRequested = false;
  /** The host dropped the drive, and when. A host that re-enumerates, or a USB/IP link rebinding
   *  the port, unmounts it for a moment: the session ends only if it stays gone. */
  bool hostGone = false;
  unsigned long disconnectedSinceMs = 0;
  /** Cable presence from the charger (Metalio: TinyUSB cannot see the cable go, see loop()). */
  bool cablePowerSeen = false;
  uint8_t cableAbsentChecks = 0;
  unsigned long cableCheckedMs = 0;
  uint32_t lastLoopMs = 0;  ///< for the session trace's main-loop stall
  static constexpr unsigned long kReconnectGraceMs = 5000;
#endif

  static inline bool storageInUse_ = false;

  void render() const;
  void finishAndGoBack();
  void requestDisconnect();
};
