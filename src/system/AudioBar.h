#pragma once

/**
 * @file AudioBar.h
 * @brief The audio bar: a persistent strip of playback controls at the bottom of every screen while
 *        an audiobook or album is loaded in the player (playing or paused).
 *
 * It lives in the renderer's bottom reserve (GfxRenderer::setBottomReserve): screens lay out above it
 * without knowing it is there, and the renderer paints it before each frame goes out. Its controls:
 * the cover (opens the player), previous chapter or track, back 10 s, play/pause, forward 30 s, next,
 * and a menu button (opens the player). Not on the player itself, nor on full-screen screens
 * (sleep, boot, image viewer, full-screen messages, USB file transfer).
 */

#include <functional>

class Activity;
class GfxRenderer;
class MappedInputManager;

namespace AudioBar {

/** Installs the painter. openPlayer: shows the player (the cover and the menu button). Main loop. */
void begin(GfxRenderer& renderer, std::function<void()> openPlayer);

/** Before a screen is entered: keeps the bar's rows for it, or gives them back. Main loop. */
void beforeEnter(const Activity* next);

/** A tap on the bar: runs its control and returns true (the screen does not see it). Main loop. */
bool handleInput(const MappedInputManager& input);

/** Redraws the bar's rows when what it shows changes (play/pause, the cover). Main loop. */
void service();

}  // namespace AudioBar
