#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "activity/page/Page.h"

/** Main page for the shortcuts previously exposed by Home's hamburger drawer. */
class AppsActivity final : public UiPage {
 public:
  Activity* activeChild() const override { return subActivity_.get(); }
  AppsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onBack)
      : UiPage("Apps", renderer, mappedInput), onBack_(std::move(onBack)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  const char* name() const override { return "Apps"; }

 protected:
  void content() override;
  bool back() override;

 private:
  static constexpr int kRowHeight = 100;
  static constexpr int kCompactRowHeight = 92;
#if INX_HAS_AUDIO_MODULE
  static constexpr int kAudioRows = 2;  // Audiobooks, Music
#else
  static constexpr int kAudioRows = 0;
#endif
#if INX_HAS_PUZZLES
  static constexpr int kGameRows = 1;  // Games
#else
  static constexpr int kGameRows = 0;
#endif
  static constexpr int kMenuItemCount = 7 + kAudioRows + kGameRows;

  std::function<void()> onBack_;
  std::unique_ptr<Activity> subActivity_;
  int selectedIndex_ = 0;
  bool subActivityFinished_ = false;

  static int bodyTop();
  int rowHeight() const;
  int visibleItemCount() const;
  int itemIndex(int visibleIndex) const;
  void enterChild(Activity* activity);
  void openSelected();
};
