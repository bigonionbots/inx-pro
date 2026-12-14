/**
 * @file TimeStretch.cpp
 * @brief Definitions for TimeStretch (see TimeStretch.h).
 */

#include "TimeStretch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

TimeStretch::~TimeStretch() { freeBuffers(); }

void TimeStretch::freeBuffers() {
  if (release_) {
    if (in_) release_(in_);
    if (mid_) release_(mid_);
  }
  in_ = mid_ = nullptr;
  inCapacity_ = inLen_ = 0;
}

bool TimeStretch::configure(const uint32_t rate, const size_t maxInFrames, void* (*allocate)(size_t),
                            void (*release)(void*)) {
  freeBuffers();
  allocate_ = allocate;
  release_ = release;
  rate_ = rate;
  sequence_ = rate * SEQUENCE_MS / 1000;
  overlap_ = rate * OVERLAP_MS / 1000;
  seek_ = rate * SEEK_MS / 1000;
  // What waits: one call's input on top of what a slice needs at the slowest... and fastest speed.
  inCapacity_ = maxInFrames + seek_ + static_cast<size_t>(sequence_ * MAX_SPEED) + 16;
  in_ = static_cast<int16_t*>(allocate(inCapacity_ * 2 * sizeof(int16_t)));
  mid_ = static_cast<int16_t*>(allocate(overlap_ * 2 * sizeof(int16_t)));
  if (!in_ || !mid_) {
    freeBuffers();
    rate_ = 0;
    return false;
  }
  reset();
  return true;
}

void TimeStretch::setSpeed(const float speed) { speed_ = std::max(MIN_SPEED, std::min(MAX_SPEED, speed)); }

void TimeStretch::reset() {
  inLen_ = 0;
  haveMid_ = false;
  skipFraction_ = 0.0;
}

size_t TimeStretch::needed() const {
  const size_t skip = static_cast<size_t>(std::ceil((sequence_ - overlap_) * speed_)) + 1;
  return std::max(seek_ + sequence_, skip);
}

size_t TimeStretch::maxOutput(const size_t inFrames) const {
  if (sequence_ == 0) return inFrames;
  // One slice (sequence - overlap) per (sequence - overlap) x speed of input, with what is held.
  const size_t total = inLen_ + inFrames;
  const double slices = static_cast<double>(total) / ((sequence_ - overlap_) * speed_) + 2;
  return std::max(total + overlap_, static_cast<size_t>(slices * (sequence_ - overlap_)) + overlap_);
}

uint32_t TimeStretch::heldMs() const {
  return rate_ ? static_cast<uint32_t>((inLen_ + (haveMid_ ? overlap_ : 0)) * 1000ull / rate_) : 0;
}

size_t TimeStretch::bestOffset() const {
  // Correlation of the held tail with each candidate start, on mono (L+R), every other frame, and
  // normalised by the candidate's energy so loud passages do not win by loudness alone.
  double best = -1e30;
  size_t bestAt = 0;
  for (size_t offset = 0; offset < seek_; offset += 2) {
    double correlation = 0.0;
    double energy = 1.0;
    for (size_t i = 0; i < overlap_; i += 2) {
      const int a = mid_[2 * i] + mid_[2 * i + 1];
      const int b = in_[2 * (offset + i)] + in_[2 * (offset + i) + 1];
      correlation += static_cast<double>(a) * b;
      energy += static_cast<double>(b) * b;
    }
    const double score = correlation / std::sqrt(energy);
    if (score > best) {
      best = score;
      bestAt = offset;
    }
  }
  return bestAt;
}

size_t TimeStretch::process(const int16_t* in, const size_t frames, int16_t* out) {
  if (!in_ || rate_ == 0) return 0;
  // At 1.0 with nothing held, the audio passes through.
  if (speed_ == 1.0f && inLen_ == 0 && !haveMid_) {
    std::memcpy(out, in, frames * 2 * sizeof(int16_t));
    return frames;
  }
  size_t written = 0;
  if (speed_ == 1.0f) {
    // Back to 1.0: what is held goes out as it is (the tail cross-faded already), then the input.
    if (haveMid_) {
      std::memcpy(out, mid_, overlap_ * 2 * sizeof(int16_t));
      written += overlap_;
      haveMid_ = false;
    }
    std::memcpy(out + 2 * written, in_, inLen_ * 2 * sizeof(int16_t));
    written += inLen_;
    inLen_ = 0;
    std::memcpy(out + 2 * written, in, frames * 2 * sizeof(int16_t));
    return written + frames;
  }

  const size_t take = std::min(frames, inCapacity_ - inLen_);
  std::memcpy(in_ + 2 * inLen_, in, take * 2 * sizeof(int16_t));
  inLen_ += take;

  while (inLen_ >= needed()) {
    const size_t offset = haveMid_ ? bestOffset() : 0;
    const int16_t* slice = in_ + 2 * offset;
    // The overlap: the last slice's tail fading out under this one's start.
    if (haveMid_) {
      for (size_t i = 0; i < overlap_; ++i) {
        const int32_t fadeIn = static_cast<int32_t>(i);
        const int32_t fadeOut = static_cast<int32_t>(overlap_ - i);
        for (int c = 0; c < 2; ++c) {
          out[2 * (written + i) + c] = static_cast<int16_t>((mid_[2 * i + c] * fadeOut + slice[2 * i + c] * fadeIn) /
                                                            static_cast<int32_t>(overlap_));
        }
      }
    } else {
      std::memcpy(out + 2 * written, slice, overlap_ * 2 * sizeof(int16_t));
    }
    written += overlap_;
    // The middle as it is, and the end kept to fade into the next slice.
    const size_t middle = sequence_ - 2 * overlap_;
    std::memcpy(out + 2 * written, slice + 2 * overlap_, middle * 2 * sizeof(int16_t));
    written += middle;
    std::memcpy(mid_, slice + 2 * (sequence_ - overlap_), overlap_ * 2 * sizeof(int16_t));
    haveMid_ = true;
    // On through the input by speed x what came out.
    const double advance = (sequence_ - overlap_) * static_cast<double>(speed_) + skipFraction_;
    const size_t skip = std::min(inLen_, static_cast<size_t>(advance));
    skipFraction_ = advance - static_cast<double>(skip);
    std::memmove(in_, in_ + 2 * skip, (inLen_ - skip) * 2 * sizeof(int16_t));
    inLen_ -= skip;
  }
  // Input that did not fit (a call larger than configured): passed on as it is, not lost.
  if (take < frames) {
    std::memcpy(out + 2 * written, in + 2 * take, (frames - take) * 2 * sizeof(int16_t));
    written += frames - take;
  }
  return written;
}
