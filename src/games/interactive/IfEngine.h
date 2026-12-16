/**
 * @file IfEngine.h
 * @brief A Z-machine story running on its own task: Bocfel (the interpreter) on RemGlk (its Glk
 *        library), exchanging JSON with the reader.
 */
#pragma once

#if INX_HAS_IF

#include <string>

/**
 * RemGlk describes the game's screen as JSON updates (windows, styled text, the status line, what
 * input it wants) and reads the player's input as JSON events; the reader draws the one and sends
 * the other (IfPlayActivity). The engine runs on a task with its stack in PSRAM; its stdin and
 * stdout are that task's own, connected here, and its files are on the card through SdVfs.
 *
 * One story per boot: an engine cannot be stopped and its memory given back, so leaving a story
 * restarts the reader (the game is saved first). A story that ends (or a fatal error) parks the
 * task; ended() says so.
 */
namespace IfEngine {

/**
 * Starts `storyPath` (on the card, e.g. "/games/if/advent.z5") with a status line `columns`
 * characters wide. Saves go to /games/if/saves. False if it could not start.
 */
bool start(const std::string& storyPath, int columns, int rows);
bool running();
/** The story ended or failed (the engine no longer answers). */
bool ended();

/** True on the engine's own task (its exit() is caught there). */
bool isEngineTask();
/** Ends the engine task for good (it is suspended, never deleted). Engine task only. */
[[noreturn]] void park();

/** Restarts the reader into the Stories list (leaving a story frees its engine this way). */
[[noreturn]] void restartIntoStories();
/** At boot: true once after restartIntoStories() (the boot screen opens Stories). */
bool takeReturnToStories();

/** The next complete update from the engine, if one has come (any task). */
bool takeUpdate(std::string& json);
/** An input event for the engine (one JSON object). */
void send(const std::string& json);

}  // namespace IfEngine

#endif  // INX_HAS_IF
