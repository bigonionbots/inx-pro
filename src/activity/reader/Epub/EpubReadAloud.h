#pragma once

/**
 * @file EpubReadAloud.h
 * @brief Read-aloud in the EPUB reader: plays a media-overlay book's narration (Storyteller's
 *        "readaloud" EPUBs) and keeps the page on the sentence being read.
 *
 * Toggled by the "Read Aloud" reader action (a button, double tap or the quick actions popup,
 * which always offers it for such books). Starting plays from the first sentence on the page;
 * while it plays, the reader turns to whichever page the current sentence starts on, crossing
 * chapters as the narration does. Turning pages by hand (or jumping through the contents)
 * moves the narration to the first sentence of the new page; a page with no narration
 * (front matter, images) pauses it. Leaving the book stops it. The sentence being read is
 * underlined: the pixels under the underline are saved and put back when it moves, so only a
 * fast partial refresh is needed, not a page render.
 *
 * Where things come from: ReadAloudIndex (sentences -> audio times, from the book's SMIL files),
 * Section::loadAnchors() (sentences -> pages, recorded while the chapter is laid out) and
 * AudioPlayer (playback, reading the audio in place from the EPUB). All on the main loop.
 */

#if INX_HAS_AUDIO_MODULE

#include <Epub/PageWordIndex.h>
#include <Epub/PsramAllocator.h>
#include <Epub/Section.h>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

class EpubActivity;
class ReadAloudIndex;

class EpubReadAloud {
 public:
  EpubReadAloud();
  ~EpubReadAloud();

  /** True for books with media overlays: offer the action. */
  static bool available(const EpubActivity& act);
  /** True while this book's narration is open (playing or paused). */
  bool active(const EpubActivity& act) const;

  /** Starts the narration at the current page, or pauses / resumes it. */
  void toggle(EpubActivity& act);
  /**
   * Main-loop follow-up while the reader is idle: moves the page with the narration, or the
   * narration with a page the reader turned to. True if it changed the page (render next loop).
   */
  bool tick(EpubActivity& act);
  /** Leaving the book: stops the narration. */
  void exit(EpubActivity& act);

 private:
  bool ensureIndex(EpubActivity& act);
  /** Sentence -> page for the reader's current section; false until it is loaded. */
  bool ensurePages(EpubActivity& act);
  /** The page clip `index` starts on in the loaded section, -1 if unknown. */
  int pageOfClip(int index) const;
  /** The clip to play for a page of the loaded section: the first starting on it, else the one running into it. */
  int clipForPage(int page) const;
  void play(EpubActivity& act, int clip);
  void showPopup(EpubActivity& act, const char* message);

  std::unique_ptr<ReadAloudIndex> index_;
  bool indexFailed_ = false;

  int pagesSpine_ = -1;                 ///< spine item anchorsByHash_ belongs to
  const void* pagesSection_ = nullptr;  ///< the Section it was loaded for (rebuilt -> reload)
  int pagesPageCount_ = -1;             ///< and its page count (re-laid out -> reload)
  /** A clip of the loaded spine item and where its sentence starts (page UNKNOWN_PAGE if nowhere). */
  struct SpineClip {
    int clip;
    uint16_t page;
    uint16_t element;
    uint16_t word;
  };
  /**
   * Where each sentence id of the loaded section starts, sorted by hash, and that spine item's
   * clips in reading order. In PSRAM: internal RAM is what the USB headphones' transfers need.
   */
  std::vector<Section::Anchor, EpubPsramAllocator<Section::Anchor>> anchorsByHash_;
  std::vector<SpineClip, EpubPsramAllocator<SpineClip>> spineClips_;
  const Section::Anchor* findAnchor(uint32_t hash) const;

  /** An underline on screen and the pixels it covers, to put back when it moves. */
  struct Mark {
    int16_t x;
    int16_t y;
    int16_t width;
    std::vector<uint8_t, EpubPsramAllocator<uint8_t>> saved;  ///< MARK_ROWS packed 1-bit rows
  };
  /**
   * Underlines the sentence of `clip`, or only its word `word` (the Word setting), on the page,
   * moving the old underline; nothing if neither is on the page.
   */
  void highlight(EpubActivity& act, int clip, int word);
  /** The underlines for it on the current page, from sentence_. */
  std::vector<Mark> marksFor(EpubActivity& act, int word);
  /** Forgets the underline (the page was redrawn, or the narration ended: redraw it clean). */
  void dropMarks(EpubActivity& act, bool redraw);

  std::vector<Mark> marks_;
  int markClip_ = -1;
  int markWord_ = -1;
  int markSpine_ = -1;
  int markPage_ = -1;
  uint32_t markRender_ = 0;  ///< EpubActivity::pageRenderCount_ the marks were drawn on

  /**
   * The words of one sentence, on every page it covers, with where they are drawn when that page
   * is shown. The book times sentences, not words, so the word being read is estimated: the
   * sentence's time (from its start to the next sentence's) is spread over its words by their
   * drawn width. That word gives the page to show (a sentence that runs onto the next page turns
   * it when the reading gets there) and, with the Word setting, the underline.
   */
  struct SentenceWord {
    uint16_t page;
    int16_t x;
    int16_t y;
    int16_t width;
    int16_t height;
    uint32_t widthBefore;  ///< total width of the words before it in the sentence
  };
  /** Builds sentence_ for `clip` (page words from pageWords()). */
  void buildSentence(EpubActivity& act, int clip);

  /** A word of a laid-out page: where it starts in the page's elements, and where it is drawn. */
  struct PageWord {
    uint16_t element;
    uint16_t word;
    int16_t x;
    int16_t y;
    int16_t width;
    int16_t height;
  };
  /**
   * The words of a page of the loaded section, from the last few pages asked for, else loaded
   * from the section's cache and indexed. A book timed by the word asks for them several times a
   * second, so they are not loaded and laid out again for each word. Cleared with the section.
   */
  const std::vector<PageWord, EpubPsramAllocator<PageWord>>* pageWords(EpubActivity& act, int page);
  struct CachedPage {
    int page = -1;
    uint32_t lastUse = 0;
    std::vector<PageWord, EpubPsramAllocator<PageWord>> words;
  };
  static constexpr int CACHED_PAGES = 3;
  CachedPage pageCache_[CACHED_PAGES];
  uint32_t pageCacheClock_ = 0;
  /** The word of sentence_ being read at msInTrack, -1 if unknown. */
  int wordAt(uint32_t msInTrack) const;
  std::vector<SentenceWord, EpubPsramAllocator<SentenceWord>> sentence_;
  int sentenceClip_ = -1;
  uint32_t sentenceBeginMs_ = 0;
  uint32_t sentenceEndMs_ = 0;
  uint32_t sentenceWidth_ = 0;

  /** Where the reader was when tick() last looked, to tell the reader's page turns from ours. */
  int seenSpine_ = -1;
  int seenPage_ = -1;
  /** The sentence last jumped to: counts as current until playback reaches it (see tick()). */
  int heldClip_ = -1;
  /** A chapter change we made: go to this clip's page once that section is loaded. */
  int pendingClip_ = -1;
};

#endif  // INX_HAS_AUDIO_MODULE
