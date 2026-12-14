#pragma once

#include "system/MappedInputManager.h"

class GfxRenderer;

namespace navigation {

class LightDrawer;

/** Returns the single light drawer shared by all activities. */
LightDrawer& globalLightDrawer(GfxRenderer& renderer);

/**
 * The pull-down drawer: Light (front light, dark mode), and Sound while an audiobook is open
 * (volume, play/pause, the player).
 */
class LightDrawer {
 public:
  /** OpenPlayer: the drawer closed and the audiobook player should open (the Sound section). */
  enum class Action { None, Adjusted, Opened, Closed, DarkModeChanged, LightChanged, OpenPlayer };

  explicit LightDrawer(GfxRenderer& renderer);

  bool isOpen() const { return open; }
  bool isSliderDragging() const { return sliderDragging; }
  /** Restores the page frame for a drawer-only render, if one was captured. */
  bool restoreStoredFrameForRender() const;
  void render() const;
  Action handleInput(MappedInputManager& input, bool allowOpen = true) const;
  Action handleTap(int tapX, int tapY) const;

 private:
  GfxRenderer& drawerRenderer;
  mutable bool open = false;
  mutable bool sliderDragging = false;
  mutable bool sliderDragChanged = false;
  mutable uint8_t sliderControl = 0;  ///< 0 brightness, 1 colour temperature, 2 volume
  /** The Sound section (INX_HAS_AUDIO_MODULE): shown while an audiobook is open, fixed while open. */
  mutable bool soundSection = false;

  /** Whole-page frame held while the drawer is open, so its overlay can render without repainting the page. */
  mutable bool drawerFrameStored = false;
  mutable bool frameRestorePending = false;
  mutable bool sliderRepaintPending = false;

  /** Sets the dragged slider's value (sliderControl); false if it was already that. */
  bool setSliderValue(int value) const;
  void refreshAfterSliderChange() const;
  void storeDrawerFrame() const;
  void releaseDrawerFrame() const;
  void renderSliderRowLive() const;
};

}
