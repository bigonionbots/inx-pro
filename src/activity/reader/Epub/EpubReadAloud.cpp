/**
 * @file EpubReadAloud.cpp
 * @brief Definitions for EpubReadAloud.
 */

#include "EpubReadAloud.h"

#if INX_HAS_AUDIO_MODULE

#include <Epub.h>
#include <Epub/Section.h>
#include <HardwareSerial.h>
#include <esp_heap_caps.h>

#include <algorithm>

#include "EpubActivity.h"
#include "audio/ReadAloudIndex.h"
#include "state/SystemSetting.h"
#include "system/AudioModule.h"
#include "system/AudioPlayer.h"
#include "system/FontManager.h"

namespace {

constexpr uint16_t UNKNOWN_PAGE = UINT16_MAX;
constexpr uint32_t POPUP_MS = 1200;
/** Underline thickness in pixels. */
constexpr int MARK_ROWS = 2;
/** A sentence whose end the book does not time (the last of an audio file) is taken to last this long. */
constexpr uint32_t UNTIMED_SENTENCE_MS = 4000;

}  // namespace

EpubReadAloud::EpubReadAloud() = default;
EpubReadAloud::~EpubReadAloud() = default;

bool EpubReadAloud::available(const EpubActivity& act) { return act.epub && act.epub->hasMediaOverlays(); }

bool EpubReadAloud::active(const EpubActivity& act) const {
  return act.epub && AudioPlayer::isReadAloud(act.epub->getPath());
}

void EpubReadAloud::showPopup(EpubActivity& act, const char* message) { act.readerPopup(message, POPUP_MS); }

bool EpubReadAloud::ensureIndex(EpubActivity& act) {
  if (index_ && index_->loaded()) return true;
  if (indexFailed_) return false;
  index_.reset(new ReadAloudIndex());
  int shown = -1;
  const bool ok = index_->load(*act.epub, [&act, &shown](const int percent) {
    // A few steps only: every redraw is a panel refresh.
    const int step = percent / 25;
    if (step == shown) return;
    shown = step;
    act.loadingProgressShow("Preparing read-aloud...", percent);
  });
  if (shown >= 0) act.updateRequired = true;  // the progress box covered the page
  if (!ok) {
    INX_SERIAL.printf("[%lu] [RAL] %s\n", millis(), index_->error().c_str());
    indexFailed_ = true;
  }
  return ok;
}

bool EpubReadAloud::ensurePages(EpubActivity& act) {
  if (!act.section || !index_ || !index_->loaded()) return false;
  const int spine = act.currentSpineIndex;
  if (spine == pagesSpine_ && act.section.get() == pagesSection_ && act.section->pageCount == pagesPageCount_) {
    return true;
  }
  pagesSpine_ = spine;
  pagesSection_ = act.section.get();
  pagesPageCount_ = act.section->pageCount;
  anchorsByHash_.clear();
  spineClips_.clear();
  sentence_.clear();
  sentenceClip_ = -1;
  for (CachedPage& cached : pageCache_) {
    cached.page = -1;
    cached.words.clear();
  }

  std::vector<Section::Anchor> anchors;
  if (!Section::loadAnchors(act.epub->getCachePath(), spine, anchors)) {
    INX_SERIAL.printf("[%lu] [RAL] No sentence pages for spine %d\n", millis(), spine);
  }
  anchorsByHash_.assign(anchors.begin(), anchors.end());
  std::vector<Section::Anchor>().swap(anchors);
  // By hash; an id that appears twice keeps its first place.
  std::stable_sort(anchorsByHash_.begin(), anchorsByHash_.end(),
                   [](const Section::Anchor& a, const Section::Anchor& b) { return a.hash < b.hash; });
  anchorsByHash_.erase(std::unique(anchorsByHash_.begin(), anchorsByHash_.end(),
                                   [](const Section::Anchor& a, const Section::Anchor& b) { return a.hash == b.hash; }),
                       anchorsByHash_.end());
  for (size_t i = 0; i < index_->clipCount(); ++i) {
    const ReadAloudIndex::Clip& clip = index_->clip(i);
    if (clip.spine != spine) continue;
    const Section::Anchor* anchor = findAnchor(clip.idHash);
    spineClips_.push_back(anchor ? SpineClip{static_cast<int>(i), anchor->page, anchor->element, anchor->word}
                                 : SpineClip{static_cast<int>(i), UNKNOWN_PAGE, 0, 0});
  }
  return true;
}

const Section::Anchor* EpubReadAloud::findAnchor(const uint32_t hash) const {
  const auto found =
      std::lower_bound(anchorsByHash_.begin(), anchorsByHash_.end(), hash,
                       [](const Section::Anchor& entry, const uint32_t key) { return entry.hash < key; });
  return found != anchorsByHash_.end() && found->hash == hash ? &*found : nullptr;
}

int EpubReadAloud::pageOfClip(const int index) const {
  if (!index_ || index < 0 || static_cast<size_t>(index) >= index_->clipCount()) return -1;
  const ReadAloudIndex::Clip& clip = index_->clip(index);
  if (clip.spine != pagesSpine_) return -1;
  const Section::Anchor* anchor = findAnchor(clip.idHash);
  return anchor ? anchor->page : -1;
}

int EpubReadAloud::clipForPage(const int page) const {
  int runningInto = -1;
  for (const SpineClip& entry : spineClips_) {
    if (entry.page == UNKNOWN_PAGE) continue;
    if (entry.page == page) return entry.clip;
    if (entry.page < page) runningInto = entry.clip;
  }
  return runningInto;
}

void EpubReadAloud::play(EpubActivity& act, const int clip) {
  const ReadAloudIndex::Clip& c = index_->clip(static_cast<size_t>(clip));
  heldClip_ = clip;
  const std::string& path = act.epub->getPath();
  if (AudioPlayer::isReadAloud(path)) {
    AudioPlayer::seekTrack(c.track, c.beginMs);
    return;
  }
  std::vector<AudioPlayer::ReadAloudTrack> tracks;
  tracks.reserve(index_->tracks().size());
  for (const ReadAloudIndex::Track& track : index_->tracks()) {
    // The file name only picks the reader: the base name ("00001-00002.mp4") is short enough to
    // need no heap of its own.
    const size_t slash = track.href.find_last_of('/');
    tracks.push_back(AudioPlayer::ReadAloudTrack{
        std::string(slash == EpubPsramString::npos ? track.href.c_str() : track.href.c_str() + slash + 1), track.offset,
        track.size});
  }
  AudioModule::logf("Read aloud: chapter %d, %u sentences; RAM: internal %u bytes free, largest block %u",
                    static_cast<int>(c.spine), static_cast<unsigned>(spineClips_.size()),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  if (!AudioPlayer::openReadAloud(path, act.epub->getTitle(), tracks, c.track, c.beginMs)) {
    const std::string message = AudioPlayer::view().message;
    showPopup(act, message.empty() ? "Could not play the narration" : message.c_str());
    return;
  }
  showPopup(act, "Read aloud");
}

void EpubReadAloud::toggle(EpubActivity& act) {
  if (!available(act)) {
    showPopup(act, "This book has no narration");
    return;
  }
  if (!ensureIndex(act)) {
    showPopup(act, index_ ? index_->error().c_str() : "No narration");
    return;
  }
  if (active(act)) {
    const AudioPlayer::View view = AudioPlayer::view();
    AudioPlayer::togglePause();
    showPopup(act, view.paused || view.finished ? "Read aloud" : "Read aloud paused");
    return;
  }
  if (!ensurePages(act)) return;
  const int spine = act.currentSpineIndex;
  const int page = act.section->currentPage;
  int clip = clipForPage(page);
  if (clip < 0) {
    // A page before the narration starts (a title page): the next narrated sentence.
    for (const SpineClip& entry : spineClips_) {
      if (entry.page != UNKNOWN_PAGE && entry.page > page) {
        clip = entry.clip;
        break;
      }
    }
  }
  if (clip < 0) {
    // Nothing narrated in this chapter: the first sentence of the next one that is.
    int bestSpine = INT32_MAX;
    for (size_t i = 0; i < index_->clipCount(); ++i) {
      const int s = index_->clip(i).spine;
      if (s > spine && s < bestSpine) {
        bestSpine = s;
        clip = static_cast<int>(i);
      }
    }
  }
  if (clip < 0) {
    showPopup(act, "No narration after this page");
    return;
  }
  seenSpine_ = spine;
  seenPage_ = page;
  pendingClip_ = -1;
  play(act, clip);
}

bool EpubReadAloud::tick(EpubActivity& act) {
  if (!act.epub || !AudioPlayer::isReadAloud(act.epub->getPath())) {
    if (!marks_.empty()) dropMarks(act, true);  // stopped elsewhere (the player screen)
    seenSpine_ = -1;
    seenPage_ = -1;
    pendingClip_ = -1;
    return false;
  }
  if (!act.section || !ensurePages(act)) return false;  // a chapter is loading
  const int spine = act.currentSpineIndex;
  const int page = act.section->currentPage;
  const AudioPlayer::View view = AudioPlayer::view();

  if (pendingClip_ >= 0) {
    // We changed chapters with the narration: now that it is laid out, go to the sentence.
    const int clip = pendingClip_;
    pendingClip_ = -1;
    seenSpine_ = spine;
    seenPage_ = page;
    if (index_->clip(static_cast<size_t>(clip)).spine == spine) {
      const int target = pageOfClip(clip);
      if (target >= 0 && target != page && target < act.section->pageCount) {
        act.endPageTimer();
        act.invalidatePreparedPage();
        act.section->currentPage = target;
        seenPage_ = target;
        act.startPageTimer();
        act.updateRequired = true;
        return true;
      }
    }
    return false;
  }

  if (spine != seenSpine_ || page != seenPage_) {
    // The reader turned the page (or jumped): the narration follows it.
    seenSpine_ = spine;
    seenPage_ = page;
    const int clip = clipForPage(page);
    if (clip < 0) {
      if (!view.paused) AudioPlayer::togglePause();
      return false;
    }
    const ReadAloudIndex::Clip& c = index_->clip(static_cast<size_t>(clip));
    heldClip_ = clip;
    AudioPlayer::seekTrack(c.track, c.beginMs);
    return false;
  }

  if (view.finished || !view.open) return false;
  int clip = index_->clipAt(view.track, view.positionMs);
  if (heldClip_ >= 0) {
    // After a jump to a sentence: the stream starts on the audio frame at or just before it,
    // which is still the previous sentence. Stay on the target until playback reaches it.
    if (clip < heldClip_ && clip >= 0 &&
        index_->clip(static_cast<size_t>(clip)).track == index_->clip(static_cast<size_t>(heldClip_)).track) {
      clip = heldClip_;
    } else {
      heldClip_ = -1;
    }
  }
  if (clip < 0) return false;
  const ReadAloudIndex::Clip& c = index_->clip(static_cast<size_t>(clip));
  if (view.paused) {
    // Paused: the page stays put, with the sentence it stopped in still marked.
    if (c.spine == spine) {
      if (clip != sentenceClip_) buildSentence(act, clip);
      highlight(act, clip, wordAt(view.positionMs));
    }
    return false;
  }
  if (c.spine != spine) {
    // The narration went on into another chapter.
    act.endPageTimer();
    act.invalidatePreparedPage();
    act.currentSpineIndex = c.spine;
    act.nextPageNumber = 0;
    act.section.reset();
    act.updateRequired = true;
    pendingClip_ = clip;
    seenSpine_ = c.spine;
    seenPage_ = 0;
    return true;
  }
  if (clip != sentenceClip_) buildSentence(act, clip);
  const int word = wordAt(view.positionMs);
  // The page of the word being read: a sentence that runs onto the next page turns it on the way.
  const int target = word >= 0 ? sentence_[static_cast<size_t>(word)].page : pageOfClip(clip);
  if (target < 0 || target == page || target >= act.section->pageCount) {
    highlight(act, clip, word);
    return false;
  }
  act.endPageTimer();
  act.invalidatePreparedPage();
  act.section->currentPage = target;
  seenPage_ = target;
  act.startPageTimer();
  act.updateRequired = true;
  return true;
}

void EpubReadAloud::dropMarks(EpubActivity& act, const bool redraw) {
  if (redraw && !marks_.empty()) act.updateRequired = true;
  marks_.clear();
  markClip_ = -1;
  markWord_ = -1;
}

void EpubReadAloud::buildSentence(EpubActivity& act, const int clip) {
  sentence_.clear();
  sentenceClip_ = clip;
  sentenceWidth_ = 0;
  // The sentence runs from its first word to the next sentence's first word.
  size_t at = 0;
  while (at < spineClips_.size() && spineClips_[at].clip != clip) ++at;
  if (at == spineClips_.size() || spineClips_[at].page == UNKNOWN_PAGE) return;
  const SpineClip& start = spineClips_[at];
  const SpineClip* end = nullptr;
  for (size_t i = at + 1; i < spineClips_.size() && !end; ++i) {
    if (spineClips_[i].page != UNKNOWN_PAGE) end = &spineClips_[i];
  }
  const ReadAloudIndex::Clip& c = index_->clip(static_cast<size_t>(clip));
  sentenceBeginMs_ = c.beginMs;
  sentenceEndMs_ = c.beginMs + UNTIMED_SENTENCE_MS;
  if (static_cast<size_t>(clip) + 1 < index_->clipCount()) {
    const ReadAloudIndex::Clip& next = index_->clip(static_cast<size_t>(clip) + 1);
    if (next.track == c.track && next.beginMs > c.beginMs) sentenceEndMs_ = next.beginMs;
  }

  const int lastPage = std::min<int>(end ? end->page : start.page, act.section->pageCount - 1);
  auto before = [](const PageWord& w, const SpineClip& s) {
    return w.element != s.element ? w.element < s.element : w.word < s.word;
  };
  for (int page = start.page; page <= lastPage; ++page) {
    const auto* words = pageWords(act, page);
    if (!words) break;
    for (const PageWord& w : *words) {
      if (page == start.page && before(w, start)) continue;
      if (end && page == end->page && !before(w, *end)) break;
      sentence_.push_back(SentenceWord{static_cast<uint16_t>(page), w.x, w.y, w.width, w.height, sentenceWidth_});
      sentenceWidth_ += static_cast<uint32_t>(w.width);
    }
  }
}

const std::vector<EpubReadAloud::PageWord, EpubPsramAllocator<EpubReadAloud::PageWord>>* EpubReadAloud::pageWords(
    EpubActivity& act, const int page) {
  ++pageCacheClock_;
  CachedPage* slot = &pageCache_[0];
  for (CachedPage& cached : pageCache_) {
    if (cached.page == page) {
      cached.lastUse = pageCacheClock_;
      return &cached.words;
    }
    if (cached.page < 0 || cached.lastUse < slot->lastUse) slot = &cached;  // free, else least recently used
  }
  const std::unique_ptr<Page> pageObj = Section::loadCachedPage(act.epub->getCachePath(), act.currentSpineIndex, page);
  if (!pageObj) return nullptr;
  const ViewportInfo info = act.calculateViewport();
  const int fontId = act.bookSettings.getReaderFontId();
  std::vector<PageWordHit> hits;
  buildPageWordIndex(*pageObj, act.renderer, fontId, FontManager::getNextFont(fontId), info.totalMarginLeft,
                     info.totalMarginTop, hits, nullptr, true);
  slot->words.clear();
  slot->words.reserve(hits.size());
  for (const PageWordHit& w : hits) {
    if (w.screenW <= 0) continue;
    slot->words.push_back(PageWord{static_cast<uint16_t>(w.elementIndex), static_cast<uint16_t>(w.wordIndexInElement),
                                   static_cast<int16_t>(w.screenX), static_cast<int16_t>(w.screenY),
                                   static_cast<int16_t>(w.screenW), static_cast<int16_t>(w.screenH)});
  }
  slot->page = page;
  slot->lastUse = pageCacheClock_;
  return &slot->words;
}

int EpubReadAloud::wordAt(const uint32_t msInTrack) const {
  if (sentence_.empty() || sentenceWidth_ == 0) return -1;
  if (msInTrack <= sentenceBeginMs_) return 0;
  if (msInTrack >= sentenceEndMs_) return static_cast<int>(sentence_.size()) - 1;
  const uint64_t reached =
      static_cast<uint64_t>(msInTrack - sentenceBeginMs_) * sentenceWidth_ / (sentenceEndMs_ - sentenceBeginMs_);
  // The last word whose start has been reached.
  const auto it = std::upper_bound(sentence_.begin(), sentence_.end(), reached,
                                   [](const uint64_t value, const SentenceWord& w) { return value < w.widthBefore; });
  return static_cast<int>(it - sentence_.begin()) - 1;
}

std::vector<EpubReadAloud::Mark> EpubReadAloud::marksFor(EpubActivity& act, const int word) {
  std::vector<Mark> marks;
  const int page = act.section->currentPage;
  const int screenHeight = act.renderer.getScreenHeight();
  auto add = [&](const int left, const int right, const int y) {
    if (right > left && y >= 0 && y + MARK_ROWS <= screenHeight) {
      marks.push_back(
          Mark{static_cast<int16_t>(left), static_cast<int16_t>(y), static_cast<int16_t>(right - left), {}});
    }
  };
  if (SETTINGS.readAloudUnderline == SystemSetting::READ_ALOUD_UNDERLINE_WORD) {
    if (word < 0) return marks;
    const SentenceWord& w = sentence_[static_cast<size_t>(word)];
    if (w.page == page) add(w.x, w.x + w.width, w.y + w.height - MARK_ROWS - 1);
    return marks;
  }
  // One underline per line of the sentence on this page, along the bottom of the line box.
  for (size_t first = 0; first < sentence_.size();) {
    if (sentence_[first].page != page) {
      ++first;
      continue;
    }
    const int lineY = sentence_[first].y;
    int left = sentence_[first].x;
    int right = left + sentence_[first].width;
    int lineHeight = sentence_[first].height;
    size_t last = first + 1;
    for (; last < sentence_.size() && sentence_[last].page == page && sentence_[last].y == lineY; ++last) {
      left = std::min<int>(left, sentence_[last].x);
      right = std::max<int>(right, sentence_[last].x + sentence_[last].width);
      lineHeight = std::max<int>(lineHeight, sentence_[last].height);
    }
    add(left, right, lineY + lineHeight - MARK_ROWS - 1);
    first = last;
  }
  return marks;
}

void EpubReadAloud::highlight(EpubActivity& act, const int clip, int word) {
  if (SETTINGS.readAloudUnderline == SystemSetting::READ_ALOUD_UNDERLINE_OFF) {
    if (!marks_.empty()) dropMarks(act, true);
    return;
  }
  if (SETTINGS.readAloudUnderline != SystemSetting::READ_ALOUD_UNDERLINE_WORD) word = -1;  // one key per sentence
  // Never under a popup, a render that is due, or a refresh still running.
  if (act.updateRequired || act.readerPopupExpiresAt_ != 0 || act.renderer.isRefreshBusy()) return;
  const int spine = act.currentSpineIndex;
  const int page = act.section->currentPage;
  if (act.pageRenderCount_ != markRender_ || spine != markSpine_ || page != markPage_) {
    // A new render: whatever was underlined is gone with it.
    dropMarks(act, false);
    markRender_ = act.pageRenderCount_;
    markSpine_ = spine;
    markPage_ = page;
  }
  if (clip == markClip_ && word == markWord_) return;
  markClip_ = clip;
  markWord_ = word;
  std::vector<Mark> next = marksFor(act, word);
  if (next.empty() && marks_.empty()) return;

  GfxRenderer& renderer = act.renderer;
  // Drawing goes over the frame on the panel; the reader's prepared next page (in the other buffer) is lost.
  act.invalidatePreparedPage();
  renderer.syncWriteBufferFromActive();
  // The saved rows are raw panel bits; image rendering stops the dark-mode inversion on the way back.
  const bool wasImageRendering = renderer.isImageRendering();
  renderer.setImageRendering(true);
  for (const Mark& mark : marks_) {
    const size_t stride = (static_cast<size_t>(mark.width) + 7) / 8;
    for (int row = 0; row < MARK_ROWS; ++row) {
      renderer.drawPackedRow1bpp(mark.x, mark.y + row, mark.width, mark.saved.data() + row * stride);
    }
  }
  renderer.setImageRendering(wasImageRendering);
  for (Mark& mark : next) {
    const size_t stride = (static_cast<size_t>(mark.width) + 7) / 8;
    mark.saved.assign(stride * MARK_ROWS, 0xFF);
    for (int row = 0; row < MARK_ROWS; ++row) {
      renderer.readPackedRow1bpp(mark.x, mark.y + row, mark.width, mark.saved.data() + row * stride);
      renderer.line.render(mark.x, mark.y + row, mark.x + mark.width - 1, mark.y + row, true);
    }
  }
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  marks_ = std::move(next);
}

void EpubReadAloud::exit(EpubActivity& act) {
  if (active(act)) AudioPlayer::stop();
  dropMarks(act, false);
  heldClip_ = -1;
  seenSpine_ = -1;
  seenPage_ = -1;
  pendingClip_ = -1;
}

#endif  // INX_HAS_AUDIO_MODULE
