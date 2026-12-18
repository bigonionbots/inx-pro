#pragma once

namespace SdIoMutex {

/** Serializes filesystem/SPI transactions across activity and cache tasks. */
void lock();
/** Attempts to acquire the filesystem/SPI lock without waiting. */
bool tryLock();
void unlock();

class Lock final {
 public:
  Lock() { lock(); }
  ~Lock() { unlock(); }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
};

}

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
namespace SdIoMutex {
// Caller holds Lock. After USB takes the card, old handles must stay
// unusable until restart even if the host has already disconnected.
bool rawAccess();
void disableFilesystem();

// Only around a synchronous handoff to a decoder that needs the card.
// Never release in the middle of an SdFat operation.
class DecoderWait final {
 public:
  DecoderWait();
  ~DecoderWait();
  DecoderWait(const DecoderWait&) = delete;
  DecoderWait& operator=(const DecoderWait&) = delete;

 private:
  unsigned depth = 0;
};
}
#endif
