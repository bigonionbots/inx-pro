#pragma once

/**
 * @file TimeStretch.h
 * @brief Playback speed without a pitch change, for decoded stereo PCM (WSOLA).
 *
 * The output is made of short slices of the input (SEQUENCE_MS), each overlapping the last by
 * OVERLAP_MS and cross-faded into it; between slices the input moves on by speed x what was output,
 * so the audio plays faster or slower but each slice keeps its pitch. Where the next slice starts is
 * searched for within SEEK_MS, at the offset whose start best matches the end of the last
 * (correlation), so the joins fall on matching waveforms rather than making clicks. That is the
 * method SoundTouch uses; this is an own, small one for speech at e-reader rates.
 *
 * At 1.0 the audio passes through untouched. Buffers come from the caller's allocator (PSRAM).
 */

#include <cstddef>
#include <cstdint>

class TimeStretch {
 public:
  static constexpr float MIN_SPEED = 0.5f;
  static constexpr float MAX_SPEED = 3.0f;

  TimeStretch() = default;
  ~TimeStretch();
  TimeStretch(const TimeStretch&) = delete;
  TimeStretch& operator=(const TimeStretch&) = delete;

  /** For stereo frames at `rate`, taking up to `maxInFrames` per process(). */
  bool configure(uint32_t rate, size_t maxInFrames, void* (*allocate)(size_t), void (*release)(void*));
  uint32_t rate() const { return rate_; }
  /** The speed for what is processed next (clamped to MIN_SPEED..MAX_SPEED). */
  void setSpeed(float speed);
  float speed() const { return speed_; }
  /** Drops what it holds (a seek: the audio before it must not play). */
  void reset();
  /** The most frames process() can return for `inFrames` more. */
  size_t maxOutput(size_t inFrames) const;
  /**
   * Takes `frames` interleaved stereo frames, and writes the stretched audio ready so far to `out`
   * (at most maxOutput(frames) frames); returns the frames written.
   */
  size_t process(const int16_t* in, size_t frames, int16_t* out);
  /** Input held for the next slices, in milliseconds of the book. */
  uint32_t heldMs() const;

 private:
  static constexpr uint32_t SEQUENCE_MS = 40;
  static constexpr uint32_t OVERLAP_MS = 8;
  static constexpr uint32_t SEEK_MS = 15;

  /** The offset in [0, seek_) where the input best continues the held tail (mid_). */
  size_t bestOffset() const;
  /** Frames the next slice needs at the current speed. */
  size_t needed() const;
  void freeBuffers();

  void* (*allocate_)(size_t) = nullptr;
  void (*release_)(void*) = nullptr;
  uint32_t rate_ = 0;
  size_t sequence_ = 0;
  size_t overlap_ = 0;
  size_t seek_ = 0;
  float speed_ = 1.0f;
  int16_t* in_ = nullptr;  ///< stereo frames waiting
  size_t inCapacity_ = 0;
  size_t inLen_ = 0;
  int16_t* mid_ = nullptr;  ///< the last slice's tail, cross-faded into the next
  bool haveMid_ = false;
  double skipFraction_ = 0.0;
};
