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
  /** Underlines the sentence of `clip` on the page (moving the old underline), if it is there. */
  void highlight(EpubActivity& act, int clip);
  /** The underlines for `clip` on the current page, from words_. */
  std::vector<Mark> marksFor(EpubActivity& act, int clip);
  /** Forgets the underline (the page was redrawn, or the narration ended: redraw it clean). */
  void dropMarks(EpubActivity& act, bool redraw);

  std::vector<Mark> marks_;
  int markClip_ = -1;
  int markSpine_ = -1;
  int markPage_ = -1;
  uint32_t markRender_ = 0;         ///< EpubActivity::pageRenderCount_ the marks were drawn on
  std::vector<PageWordHit> words_;  ///< the current page's words (built for the first underline)

  /** Where the reader was when tick() last looked, to tell the reader's page turns from ours. */
  int seenSpine_ = -1;
  int seenPage_ = -1;
  /** The sentence last jumped to: counts as current until playback reaches it (see tick()). */
  int heldClip_ = -1;
  /** A chapter change we made: go to this clip's page once that section is loaded. */
  int pendingClip_ = -1;
};

#endif  // INX_HAS_AUDIO_MODULE
