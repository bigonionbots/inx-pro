#pragma once
/**
 * @file MetalioMicrophone.h
 * @brief Exclusive capture on the Metalio Plus audio chip.
 */
#include <cstddef>
#include <cstdint>

namespace UsbAudioOut {
class MetalioMicrophone {
 public:
  bool begin(uint32_t sampleRate);
  int read(int16_t* samples, size_t count, uint32_t timeoutMs);
  void end();
  /** Why begin() failed, for the user. */
  const char* lastError() const { return error_; }

 private:
  const char* error_ = nullptr;
};
}  // namespace UsbAudioOut
