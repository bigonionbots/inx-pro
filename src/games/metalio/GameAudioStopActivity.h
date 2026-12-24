#pragma once

/**
 * @file GameAudioStopActivity.h
 * @brief Asks before game mode stops the audiobook or music that is loaded (Metalio).
 *
 * Game mode restarts the device into its own loop, which does not run the player, so whatever is
 * loaded (playing or paused) has to stop first. This screen says so: "Stop and play" saves the
 * place, stops the player and starts game mode; Cancel (or Back) goes back.
 */

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <functional>
#include <string>

#include "activity/Activity.h"

class GameAudioStopActivity final : public Activity {
 public:
  GameAudioStopActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string what,
                        std::function<void()> onStop, std::function<void()> onCancel)
      : Activity("GameAudioStop", renderer, mappedInput),
        what_(std::move(what)),
        onStop_(std::move(onStop)),
        onCancel_(std::move(onCancel)) {}

  void onEnter() override;
  void loop() override;

 private:
  void render() const;

  std::string what_;  // the book or album, for the message
  std::function<void()> onStop_;
  std::function<void()> onCancel_;
};

#endif
