#pragma once

/**
 * @file AudiobookDetailsActivity.h
 * @brief An audiobook's details (Library > Audiobooks, long-press): its cover, what its tags say,
 * how far it has been listened to, and its chapters.
 *
 * Two pages, swiped left and right: Info (cover, title, author, narrator, duration, progress,
 * year, genre, description, Play, and its Audiobookshelf link) and Chapters (tap one to play from
 * it). Link to Audiobookshelf opens a third: the server books it may be (AbsMatch), tap one to link.
 */

#if INX_HAS_AUDIO_MODULE

#include <functional>
#include <string>
#include <vector>

#include "SubPage.h"
#include "abs/AbsMatch.h"
#include "audio/AudiobookIndex.h"

class AudiobookDetailsActivity final : public SubPage {
 public:
  AudiobookDetailsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                           std::function<void()> onClose);

  const char* name() const override { return "Audiobook"; }
  void onEnter() override;
  void loop() override;

 protected:
  void content() override;

 private:
  static constexpr int kInfoPage = 0;
  static constexpr int kChaptersPage = 1;
  static constexpr int kLinkPage = 2;  ///< Audiobookshelf books to link it to (from the Link button)

  std::string bookPath_;
  std::function<void()> close_;
  AudiobookIndex::Book book_;
  AudiobookIndex::Details details_;
  bool loaded_ = false;
  bool found_ = false;
  uint32_t positionMs_ = 0;  ///< where it was left, from the recent list (0: not started)
  int page_ = kInfoPage;
  int chapterScroll_ = 0;
  // Its Audiobookshelf link (a download's or one made here), and the books to link it to.
  std::string absItemId_;
  bool linkedByUser_ = false;
  std::vector<AbsMatch::Candidate> candidates_;
  int candidateScroll_ = 0;
  // Hit areas, set when drawn.
  int playX_ = 0, playY_ = 0, playW_ = 0, playH_ = 0;
  int linkX_ = 0, linkY_ = 0, linkW_ = 0, linkH_ = 0;  ///< Link to Audiobookshelf / Unlink
  int chapterTop_ = 0;
  int chapterRowHeight_ = 1;
  int chapterRows_ = 0;

  void load();
  void renderInfo();
  void renderChapters();
  void renderCandidates();
  /** The Link / Unlink button. */
  void linkButton();
  int visibleChapterRows() const;
  /** Opens the book in the player (at its saved place, or at `chapter` if >= 0). */
  void play(int chapter);
};

#endif  // INX_HAS_AUDIO_MODULE
