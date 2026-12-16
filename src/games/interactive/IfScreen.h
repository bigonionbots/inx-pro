/**
 * @file IfScreen.h
 * @brief What a story shows and asks for, built from RemGlk's JSON updates (IfEngine).
 */
#pragma once

#if INX_HAS_IF

#include <cstdint>
#include <string>
#include <vector>

/**
 * RemGlk speaks the GlkOte protocol: each update says which windows exist, what text they gained
 * (a text-grid window, the status line, by rows; a text-buffer window, the story, by paragraphs
 * with styled runs), and what input the game waits for. This keeps the result: the status rows,
 * the story so far (the last MAX_PARAGRAPHS paragraphs), and the pending input, and makes the
 * events that answer it.
 */
class IfScreen {
 public:
  enum class Style : uint8_t { Normal, Emphasized, Bold, Header, Input, Fixed };

  struct Run {
    Style style = Style::Normal;
    std::string text;
  };
  using Paragraph = std::vector<Run>;

  enum class Input : uint8_t { None, Line, Char, FilePrompt };

  /** Applies one update (a JSON object from IfEngine). False if it was not one. */
  bool apply(const std::string& json);

  const std::vector<std::string>& status() const { return statusRows; }
  const std::vector<Paragraph>& story() const { return paragraphs; }
  /** Index of the first paragraph that came with the latest update (where to start reading). */
  size_t newFrom() const { return firstNew; }
  /** Grows with every change, for the screen to know when to redraw. */
  uint32_t version() const { return changes; }

  Input waiting() const { return input; }
  /** For a file prompt: the game is saving (true) or restoring (false). */
  bool fileForWriting() const { return fileWrite; }
  /** A fatal error RemGlk reported (the story cannot go on), or "". */
  const std::string& error() const { return fatal; }

  /** The answer to the pending input, as an event for IfEngine::send(); "" if none is pending. */
  std::string lineEvent(const std::string& text) const;
  std::string charEvent(const std::string& key) const;
  /** A file name for the prompt (no folder, no extension); "" cancels the save or restore. */
  std::string fileEvent(const std::string& name) const;
  /** The start-up message: the screen's size in characters. */
  static std::string initEvent(int columns, int rows);

 private:
  static constexpr size_t MAX_PARAGRAPHS = 400;

  int gridWindow = -1;
  int bufferWindow = -1;
  std::vector<std::string> statusRows;
  std::vector<Paragraph> paragraphs;
  size_t firstNew = 0;
  uint32_t changes = 0;
  Input input = Input::None;
  int inputWindow = -1;
  int generation = 0;
  bool fileWrite = false;
  std::string fatal;
};

#endif  // INX_HAS_IF
