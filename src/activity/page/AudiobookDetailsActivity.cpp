/**
 * @file AudiobookDetailsActivity.cpp
 * @brief Definitions for AudiobookDetailsActivity (see AudiobookDetailsActivity.h).
 */

#include "AudiobookDetailsActivity.h"

#if INX_HAS_AUDIO_MODULE

#include <GfxRenderer.h>
#include <ImageRender.h>

#include <algorithm>
#include <cstdio>

#include "components/global/Button.h"
#include "images/LibraryFilterLeft.h"
#include "images/LibraryFilterRight.h"
#include "system/AudioPlayer.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"
#include "system/MappedInputManager.h"

extern void onGoToAudiobooksFrom(const std::function<void()>& onBack);
extern void onGoToLibrary(const std::string& path);

namespace {

constexpr int kSideMargin = 20;
constexpr int kTop = 80;
constexpr int kBottomMargin = 20;
constexpr int kColumnGap = 30;
constexpr int kCaretSize = 30;

/** "12 h 5 min", "45 min", "0 min". */
std::string durationText(const uint32_t ms) {
  const uint32_t minutes = (ms + 30000) / 60000;
  char text[32];
  if (minutes >= 60) {
    snprintf(text, sizeof(text), "%lu h %lu min", static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  } else {
    snprintf(text, sizeof(text), "%lu min", static_cast<unsigned long>(minutes));
  }
  return text;
}

/** "1:02:03" or "2:03" from the start of the book. */
std::string clockText(const uint32_t ms) {
  const uint32_t s = ms / 1000;
  char text[24];
  if (s >= 3600) {
    snprintf(text, sizeof(text), "%lu:%02lu:%02lu", static_cast<unsigned long>(s / 3600),
             static_cast<unsigned long>(s / 60 % 60), static_cast<unsigned long>(s % 60));
  } else {
    snprintf(text, sizeof(text), "%lu:%02lu", static_cast<unsigned long>(s / 60), static_cast<unsigned long>(s % 60));
  }
  return text;
}

/**
 * Draws `text` word-wrapped in `maxWidth`, at most `maxLines` lines (the last cut with "..." if
 * more is left); returns the y below it.
 */
int wrapped(const GfxRenderer& renderer, const int font, const int x, int y, const int maxWidth, const int maxLines,
            const std::string& text, const EpdFontFamily::Style style = EpdFontFamily::REGULAR) {
  const int lineHeight = renderer.text.getLineHeight(font);
  int lines = 0;
  std::string line;
  size_t at = 0;
  while (at < text.size() && lines < maxLines) {
    const size_t space = text.find_first_of(" \n", at);
    const std::string word = text.substr(at, space == std::string::npos ? std::string::npos : space - at);
    const bool newline = space != std::string::npos && text[space] == '\n';
    at = space == std::string::npos ? text.size() : space + 1;
    const std::string candidate = line.empty() ? word : line + " " + word;
    const bool fits = renderer.text.getWidth(font, candidate.c_str(), style) <= maxWidth;
    if (!fits && !line.empty()) {
      const bool last = lines + 1 == maxLines;
      renderer.text.render(
          font, x, y,
          last ? renderer.text.truncate(font, (line + " " + word + "...").c_str(), maxWidth, style).c_str()
               : line.c_str(),
          true, style);
      y += lineHeight;
      ++lines;
      line = word;
    } else {
      line = candidate;
    }
    if (newline && !line.empty() && lines < maxLines) {
      renderer.text.render(font, x, y, renderer.text.truncate(font, line.c_str(), maxWidth, style).c_str(), true,
                           style);
      y += lineHeight;
      ++lines;
      line.clear();
    }
  }
  if (!line.empty() && lines < maxLines) {
    renderer.text.render(font, x, y, renderer.text.truncate(font, line.c_str(), maxWidth, style).c_str(), true, style);
    y += lineHeight;
  }
  return y;
}

}  // namespace

AudiobookDetailsActivity::AudiobookDetailsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                   std::string bookPath, std::function<void()> onClose)
    : SubPage("Audiobook", renderer, mappedInput, onClose),
      bookPath_(std::move(bookPath)),
      close_(std::move(onClose)) {}

void AudiobookDetailsActivity::onEnter() {
  SubPage::onEnter();
  page_ = kInfoPage;
  chapterScroll_ = 0;
  loaded_ = false;
  updateRequired = true;
  renderPage();
}

void AudiobookDetailsActivity::load() {
  loaded_ = true;
  found_ = AudiobookIndex::find(bookPath_, book_);
  if (!found_) return;
  AudiobookIndex::details(book_, details_);
  absItemId_.clear();
  linkedByUser_ = false;
  AbsMatch::linkOf(book_, absItemId_, linkedByUser_);
  positionMs_ = 0;
  for (const AudioPlayer::RecentAudiobook& recent : AudioPlayer::recentAudiobooks()) {
    if (AudiobookIndex::canonicalPath(recent.path) == book_.path) {
      positionMs_ = recent.positionMs;
      break;
    }
  }
}

void AudiobookDetailsActivity::play(const int chapter) {
  AudioPlayer::Book book;
  book.path = book_.path;
  book.title = book_.title;
  book.folder = book_.folder;
  book.absItemId = book_.absItemId;
  book.author = book_.author;
  book.coverPath = book_.coverPath;
  book.durationMs = book_.durationMs;
  if (AudioPlayer::open(book) && chapter >= 0) AudioPlayer::seekChapter(chapter);
  onGoToAudiobooksFrom([] { onGoToLibrary("/"); });
}

int AudiobookDetailsActivity::visibleChapterRows() const {
  const int bottom = renderer.getScreenHeight() - kBottomMargin - kCaretSize - 10;
  return std::max(1, (bottom - kTop) / std::max(1, chapterRowHeight_));
}

void AudiobookDetailsActivity::loop() {
  if (closeInput(true, false)) return;
  if (!loaded_) {
    load();
    updateRequired = true;
  }

  const auto movePage = [this](const int direction) {
    if (page_ == kLinkPage) {  // back from the candidates
      page_ = kInfoPage;
      updateRequired = true;
      return;
    }
    const int next = std::max(kInfoPage, std::min(kChaptersPage, page_ + direction));
    if (next != page_ && !(next == kChaptersPage && details_.chapters.empty())) {
      page_ = next;
      updateRequired = true;
    }
  };
  const auto scroll = [this](const int rows) {
    const int maxScroll = std::max(0, static_cast<int>(details_.chapters.size()) - visibleChapterRows());
    chapterScroll_ = std::max(0, std::min(maxScroll, chapterScroll_ + rows));
    updateRequired = true;
  };

  if (mappedInput.hasTouch()) {
    if (mappedInput.wasTouchSwipeLeft()) {
      movePage(1);
    } else if (mappedInput.wasTouchSwipeRight()) {
      movePage(-1);
    } else if (page_ == kChaptersPage && mappedInput.wasTouchSwipeUp()) {
      scroll(visibleChapterRows());
    } else if (page_ == kChaptersPage && mappedInput.wasTouchSwipeDown()) {
      scroll(-visibleChapterRows());
    } else {
      float tapX = 0.0f;
      float tapY = 0.0f;
      if (mappedInput.wasTouchTapInScreen(renderer, tapX, tapY)) {
        const int x = static_cast<int>(tapX * renderer.getScreenWidth());
        const int y = static_cast<int>(tapY * renderer.getScreenHeight());
        const int caretY = renderer.getScreenHeight() - kBottomMargin - kCaretSize;
        if (y >= caretY - 10 && x < kSideMargin + kCaretSize + 20) {
          movePage(-1);
        } else if (y >= caretY - 10 && x >= renderer.getScreenWidth() - kSideMargin - kCaretSize - 20) {
          movePage(1);
        } else if (page_ == kInfoPage && found_ && x >= playX_ && x < playX_ + playW_ && y >= playY_ &&
                   y < playY_ + playH_) {
          play(-1);
          return;
        } else if (page_ == kInfoPage && found_ && linkW_ > 0 && x >= linkX_ && x < linkX_ + linkW_ && y >= linkY_ &&
                   y < linkY_ + linkH_) {
          linkButton();
        } else if (page_ == kLinkPage && y >= chapterTop_) {
          const int row = (y - chapterTop_) / std::max(1, chapterRowHeight_);
          const int index = candidateScroll_ + row;
          if (row >= 0 && index < static_cast<int>(candidates_.size()) &&
              AbsMatch::link(book_, candidates_[static_cast<size_t>(index)])) {
            AudiobookIndex::books(true);  // read it again as linked (the server's title, author)
            load();
            page_ = kInfoPage;
            updateRequired = true;
          }
        } else if (page_ == kChaptersPage && y >= chapterTop_) {
          const int row = (y - chapterTop_) / std::max(1, chapterRowHeight_);
          const int index = chapterScroll_ + row;
          if (row < chapterRows_ && index < static_cast<int>(details_.chapters.size())) {
            play(index);
            return;
          }
        }
      }
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Left)) {
    movePage(-1);
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    movePage(1);
  } else if (page_ == kChaptersPage && mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    scroll(1);
  } else if (page_ == kChaptersPage && mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    scroll(-1);
  } else if (page_ == kInfoPage && found_ && mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    play(-1);
    return;
  }

  renderPage();
}

void AudiobookDetailsActivity::linkButton() {
  if (!absItemId_.empty()) {
    if (linkedByUser_ && AbsMatch::unlink(book_)) {
      AudiobookIndex::books(true);
      load();
      updateRequired = true;
    }
    return;
  }
  candidates_ = AbsMatch::candidates(book_);
  candidateScroll_ = 0;
  page_ = kLinkPage;
  updateRequired = true;
}

void AudiobookDetailsActivity::content() {
  if (!found_) {
    renderer.text.centered(systemFontId(), renderer.getScreenHeight() / 2,
                           LanguageManager::translateText("This audiobook is no longer on the card"), true);
    return;
  }
  if (page_ == kInfoPage) {
    renderInfo();
  } else if (page_ == kChaptersPage) {
    renderChapters();
  } else {
    renderCandidates();
  }
  const int caretY = renderer.getScreenHeight() - kBottomMargin - kCaretSize;
  if (page_ != kInfoPage) renderer.bitmap.icon(LibraryFilterLeft, kSideMargin, caretY, kCaretSize, kCaretSize);
  if (page_ == kInfoPage && !details_.chapters.empty()) {
    renderer.bitmap.icon(LibraryFilterRight, renderer.getScreenWidth() - kSideMargin - kCaretSize, caretY, kCaretSize,
                         kCaretSize);
  }
}

void AudiobookDetailsActivity::renderInfo() {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int bottom = height - kBottomMargin - kCaretSize - 10;

  // The cover: square, as audiobook art is.
  const int side = std::min(width * 2 / 5, bottom - kTop);
  if (!book_.coverPath.empty()) {
    ImageRender::Options options;
    options.cropToFill = true;
    if (!ImageRender::create(renderer, book_.coverPath).render(kSideMargin, kTop, side, side, options)) {
      renderer.rectangle.render(kSideMargin, kTop, side, side, true);
    }
  } else {
    renderer.rectangle.render(kSideMargin, kTop, side, side, true);
  }

  const int x = kSideMargin + side + kColumnGap;
  const int columnWidth = width - x - kSideMargin;
  const int titleFont = systemFontIdForPointSize(16);
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(12);
  int y = kTop;
  y = wrapped(renderer, titleFont, x, y, columnWidth, 2, book_.title, EpdFontFamily::BOLD) + 4;
  if (!book_.author.empty()) y = wrapped(renderer, font, x, y, columnWidth, 1, book_.author) + 2;
  if (!book_.narrator.empty()) {
    y = wrapped(renderer, smallFont, x, y, columnWidth, 1,
                std::string(LanguageManager::translateText("Narrated by")) + " " + book_.narrator) +
        2;
  }
  y += 10;

  // Facts: one line each.
  std::string facts;
  if (book_.durationMs > 0) facts += durationText(book_.durationMs);
  if (!details_.chapters.empty()) {
    char chapters[32];
    snprintf(chapters, sizeof(chapters), "%u chapters", static_cast<unsigned>(details_.chapters.size()));
    facts += (facts.empty() ? "" : "  |  ") + std::string(chapters);
  }
  if (!book_.year.empty()) facts += (facts.empty() ? "" : "  |  ") + book_.year.substr(0, 4);
  if (!book_.genre.empty()) facts += (facts.empty() ? "" : "  |  ") + book_.genre;
  if (!facts.empty()) y = wrapped(renderer, smallFont, x, y, columnWidth, 2, facts) + 4;

  std::string progress;
  if (positionMs_ == 0) {
    progress = "Not started";
  } else if (book_.durationMs > 0 && positionMs_ + 60000 >= book_.durationMs) {
    progress = "Finished";
  } else if (book_.durationMs > 0) {
    char text[64];
    snprintf(text, sizeof(text), "%u%% listened, %s left",
             static_cast<unsigned>(100ull * positionMs_ / book_.durationMs),
             durationText(book_.durationMs - positionMs_).c_str());
    progress = text;
  } else {
    progress = "At " + clockText(positionMs_);
  }
  y = wrapped(renderer, smallFont, x, y, columnWidth, 1, progress, EpdFontFamily::BOLD) + 14;

  // Play, then the description in what is left.
  const char* label = positionMs_ > 0 ? "Continue" : "Play";
  const char* shown = LanguageManager::translateText(label);
  playW_ = Button::width(renderer, shown, font);
  playH_ = Button::height;
  playX_ = x;
  playY_ = y;
  Button::render(renderer, {playX_, playY_, playW_, playH_}, shown, true, font);
  // Its Audiobookshelf link: Unlink for one made here, Link for a book that has none.
  linkW_ = 0;
  const char* linkLabel = absItemId_.empty() ? "Link to Audiobookshelf" : (linkedByUser_ ? "Unlink" : nullptr);
  if (linkLabel) {
    const char* linkShown = LanguageManager::translateText(linkLabel);
    linkW_ = Button::width(renderer, linkShown, font);
    linkH_ = Button::height;
    linkX_ = playX_ + playW_ + 16;
    linkY_ = playY_;
    if (linkX_ + linkW_ <= width - kSideMargin) {
      Button::render(renderer, {linkX_, linkY_, linkW_, linkH_}, linkShown, false, font);
    } else {
      linkW_ = 0;
    }
  }
  y += playH_ + 10;
  const char* status = absItemId_.empty() ? "Not linked to Audiobookshelf: its place stays on this device"
                       : linkedByUser_    ? "Linked to Audiobookshelf: its place and listening sync"
                                          : "Downloaded from Audiobookshelf: its place and listening sync";
  y = wrapped(renderer, smallFont, x, y, columnWidth, 2, LanguageManager::translateText(status)) + 10;

  if (!details_.description.empty()) {
    const int lineHeight = renderer.text.getLineHeight(smallFont);
    const int lines = std::max(0, (bottom - y) / std::max(1, lineHeight));
    if (lines > 0) wrapped(renderer, smallFont, x, y, columnWidth, lines, details_.description);
  }
}

void AudiobookDetailsActivity::renderCandidates() {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int smallFont = systemFontIdForPointSize(10);
  const int lineHeight = renderer.text.getLineHeight(font);
  const int smallLine = renderer.text.getLineHeight(smallFont);
  int y = kTop;
  renderer.text.render(font, kSideMargin, y, LanguageManager::translateText("Link to which Audiobookshelf book?"), true,
                       EpdFontFamily::BOLD);
  y += lineHeight + 12;
  if (candidates_.empty()) {
    const char* note = AbsMatch::haveLibrary()
                           ? "No Audiobookshelf book looks like this one."
                           : "The device has no copy of the Audiobookshelf library yet: open Audiobookshelf once "
                             "with Wi-Fi, or wait for Wi-Fi to be on a while.";
    wrapped(renderer, smallFont, kSideMargin, y, width - 2 * kSideMargin, 4, LanguageManager::translateText(note));
    return;
  }
  chapterRowHeight_ = lineHeight + smallLine + 22;
  chapterTop_ = y;
  const int bottom = renderer.getScreenHeight() - kBottomMargin - kCaretSize - 10;
  const int rows = std::max(1, (bottom - y) / chapterRowHeight_);
  for (int row = 0; row < rows; ++row) {
    const size_t index = static_cast<size_t>(candidateScroll_ + row);
    if (index >= candidates_.size()) break;
    const AbsMatch::Candidate& c = candidates_[index];
    const int ry = y + row * chapterRowHeight_;
    std::string right = durationText(c.durationSec * 1000ull);
    if (c.exactSize) right = std::string(LanguageManager::translateText("same file")) + "  " + right;
    const int rightW = renderer.text.getWidth(font, right.c_str());
    renderer.text.render(
        font, kSideMargin, ry + 8,
        renderer.text.truncate(font, c.title.c_str(), width - 3 * kSideMargin - rightW, EpdFontFamily::BOLD).c_str(),
        true, EpdFontFamily::BOLD);
    renderer.text.render(font, width - kSideMargin - rightW, ry + 8, right.c_str(), true,
                         c.exactSize ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.text.render(smallFont, kSideMargin, ry + 12 + lineHeight,
                         renderer.text.truncate(smallFont, c.author.c_str(), width - 2 * kSideMargin).c_str(), true);
    renderer.line.render(kSideMargin, ry + chapterRowHeight_ - 1, width - kSideMargin, ry + chapterRowHeight_ - 1, true,
                         LineRender::Style::Dotted);
  }
}

void AudiobookDetailsActivity::renderChapters() {
  const int width = renderer.getScreenWidth();
  const int font = systemFontId();
  const int lineHeight = renderer.text.getLineHeight(font);
  chapterRowHeight_ = lineHeight + 24;
  chapterTop_ = kTop;
  const int rows = visibleChapterRows();
  const int maxScroll = std::max(0, static_cast<int>(details_.chapters.size()) - rows);
  chapterScroll_ = std::min(chapterScroll_, maxScroll);
  chapterRows_ = 0;
  for (int row = 0; row < rows; ++row) {
    const size_t index = static_cast<size_t>(chapterScroll_ + row);
    if (index >= details_.chapters.size()) break;
    const AudioChapter& chapter = details_.chapters[index];
    const int y = chapterTop_ + row * chapterRowHeight_;
    const std::string time = clockText(chapter.startMs);
    const int timeWidth = renderer.text.getWidth(font, time.c_str());
    const std::string title =
        chapter.title.empty() ? std::string("Chapter ") + std::to_string(index + 1) : chapter.title;
    const bool current = positionMs_ > 0 && chapter.startMs <= positionMs_ &&
                         (index + 1 >= details_.chapters.size() || details_.chapters[index + 1].startMs > positionMs_);
    const int textY = y + (chapterRowHeight_ - lineHeight) / 2;
    renderer.text.render(font, kSideMargin, textY,
                         renderer.text
                             .truncate(font, title.c_str(), width - kSideMargin * 3 - timeWidth,
                                       current ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR)
                             .c_str(),
                         true, current ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.text.render(font, width - kSideMargin - timeWidth, textY, time.c_str(), true);
    renderer.line.render(kSideMargin, y + chapterRowHeight_ - 1, width - kSideMargin, y + chapterRowHeight_ - 1, true,
                         LineRender::Style::Dotted);
    ++chapterRows_;
  }
}

#endif  // INX_HAS_AUDIO_MODULE
