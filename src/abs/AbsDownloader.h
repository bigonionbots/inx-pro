#pragma once

/**
 * @file AbsDownloader.h
 * @brief Downloads an Audiobookshelf book into /Audiobooks for offline playback. Resumable.
 *
 * A network task reads the tracks through HttpAudioFile into a few PSRAM buffers; service() on
 * the main loop writes them to the card, because SD access from another task would race the
 * reader (see AudioPlayer.h). AbsQueue drives it: it calls service() every main loop (so a
 * download runs in the background, whatever screen is open), starts the next queued book and
 * pauses one when the charger goes. pause() stops it, and start() again continues from the bytes
 * already on the card.
 */

#if INX_HAS_AUDIO_MODULE

#include <cstdint>
#include <string>

#include "AbsClient.h"

namespace AbsDownloader {

struct Status {
  bool active = false;  ///< network task running or buffers still being written
  bool done = false;
  bool failed = false;
  std::string error;
  std::string itemId;
  std::string title;
  uint64_t doneBytes = 0;
  uint64_t totalBytes = 0;
  int track = 0;  ///< 0-based, the one being written
  int trackCount = 0;
  uint32_t bytesPerSecond = 0;
};

/**
 * Allocates the buffers and creates the network task, once. Call at boot (AbsQueue::begin()),
 * while memory is plentiful; start() tries again if that failed. Main loop.
 */
bool begin(std::string& error);
/** Starts or resumes. Main loop. */
bool start(const Abs::ItemDetail& item, std::string& error);
/** Stops (the task ends after its current chunk); what is on the card stays. Main loop. */
void pause();
/** Writes downloaded chunks to the card. Main loop, while the download screen is open. */
void service();
/**
 * A tap or button press, from the main loop: card writes wait until the device has been left alone
 * for a moment, so the screen gets the card while it is being used. Any task.
 */
void noteUserInput();
/** Main loop, before USB detaches the volume. Flush the open file's directory entry too. */
bool syncForUsb();
Status status();

/** status().active without copying the rest (the header icon checks it every loop). Any task. */
bool active();

}  // namespace AbsDownloader

#endif  // INX_HAS_AUDIO_MODULE
