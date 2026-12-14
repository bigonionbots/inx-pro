/**
 * @file Listening.cpp
 * @brief Definitions for the audiobook Home widgets (see Listening.h).
 */

#include "Listening.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <ImageRender.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "WidgetRender.h"
#include "system/Fonts.h"
#include "system/LanguageManager.h"

#if INX_HAS_AUDIO_MODULE
#include "system/AudioPlayer.h"
#include "system/ListeningLog.h"
#endif

namespace {

constexpr int kPadding = 12;
constexpr int kGap = 14;
constexpr int kBarHeight = 6;
constexpr int kButtonSize = 64;

uint32_t mix(uint32_t hash, const std::string& text) {
  for (const unsigned char c : text) hash = (hash ^ c) * 16777619u;
  return hash;
}

uint32_t mix(uint32_t hash, const uint32_t value) {
  for (int i = 0; i < 4; ++i) hash = (hash ^ ((value >> (i * 8)) & 0xFF)) * 16777619u;
  return hash;
}

/** A square cover: the image cropped to the square, else a framed box with the title. */
void drawCover(GfxRenderer& renderer, const std::string& path, const std::string& title, const int x, const int y,
               const int side, const int font) {
  if (!path.empty()) {
    ImageRender::Options options;
    options.cropToFill = true;
    if (ImageRender::create(renderer, path).render(x, y, side, side, options)) {
      renderer.rectangle.render(x, y, side, side, true);
      return;
    }
  }
  widget::support::drawPlaceholder(renderer, title, x, y, side, side, font, true);
}

void drawBar(const GfxRenderer& renderer, const int x, const int y, const int width, const float progress) {
  if (width <= 0) return;
  renderer.rectangle.fill(x, y, width, kBarHeight, false);
  renderer.rectangle.render(x, y, width, kBarHeight, true);
  const float p = std::max(0.0f, std::min(1.0f, progress));
  renderer.rectangle.fill(x, y, static_cast<int>(width * p + 0.5f), kBarHeight, true);
}

/** A round button with a play triangle or pause bars. */
void drawPlayPause(const GfxRenderer& renderer, const int x, const int y, const int size, const bool showPlay) {
  const int r = size / 2;
  renderer.circle.render(x + r, y + r, r, true);
  renderer.circle.render(x + r, y + r, r - 3, false);
  const int inner = size * 2 / 5;
  const int top = y + (size - inner) / 2;
  if (showPlay) {
    const int left = x + (size - inner) / 2 + inner / 8;
    for (int row = 0; row < inner; ++row) {
      const int fromCentre = row < inner / 2 ? row : inner - 1 - row;
      const int length = inner * (2 * fromCentre + 1) / inner;
      renderer.line.render(left, top + row, left + length, top + row, true);
    }
  } else {
    const int bar = std::max(3, inner / 3);
    const int left = x + (size - inner) / 2;
    renderer.rectangle.fill(left, top, bar, inner, true);
    renderer.rectangle.fill(left + inner - bar, top, bar, inner, true);
  }
}

/** "4 h 12 min left", "12 min left". */
std::string leftText(const uint32_t positionMs, const uint32_t durationMs) {
  if (durationMs == 0 || positionMs >= durationMs) return "";
  const uint32_t minutes = (durationMs - positionMs + 30000) / 60000;
  char text[32];
  if (minutes >= 60) {
    snprintf(text, sizeof(text), "%lu h %lu min left", static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  } else {
    snprintf(text, sizeof(text), "%lu min left", static_cast<unsigned long>(minutes));
  }
  return text;
}

struct Item {
  std::string title;
  std::string author;
  std::string cover;
  uint32_t positionMs = 0;
  uint32_t durationMs = 0;
};

std::vector<Item> recentItems(const bool sample) {
  std::vector<Item> items;
  if (sample) {
    items.push_back({"Audiobook", "", "", 1, 3});
    items.push_back({"Audiobook", "", "", 2, 3});
    items.push_back({"Audiobook", "", "", 0, 3});
    items.push_back({"Audiobook", "", "", 1, 2});
    return items;
  }
#if INX_HAS_AUDIO_MODULE
  for (const AudioPlayer::RecentAudiobook& r : AudioPlayer::recentAudiobooks()) {
    items.push_back({r.title, r.author, r.coverPath, r.positionMs, r.durationMs});
  }
#endif
  return items;
}

/** Recently Listened's row: the cover size, how many fit, and where the row starts. */
struct Row {
  int side = 0;
  int count = 0;
  int startX = 0;
  int coverY = 0;
};

Row rowFor(const GfxRenderer& renderer, const int x, const int y, const int width, const int height,
           const int available) {
  const int headingHeight = renderer.text.getLineHeight(systemFontIdForPointSize(12)) + 8;
  const int titleHeight = renderer.text.getLineHeight(systemFontIdForPointSize(10)) + 4;
  Row row;
  row.coverY = y + kPadding + headingHeight;
  row.side = std::max(40, height - kPadding * 2 - headingHeight - titleHeight - kBarHeight - 6);
  row.side = std::min(row.side, width - kPadding * 2);
  row.count = std::min(available, std::max(1, (width - kPadding * 2 + kGap) / (row.side + kGap)));
  const int used = row.count * row.side + (row.count - 1) * kGap;
  row.startX = x + kPadding + std::max(0, (width - kPadding * 2 - used) / 2);
  return row;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Recently Listened

void RecentlyListened::render(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, false);
}

void RecentlyListened::preview(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, true);
}

void RecentlyListened::draw(const int x, const int y, const int width, const int height, const bool sample) const {
  const int headingFont = systemFontIdForPointSize(12);
  const int titleFont = systemFontIdForPointSize(10);
  renderer_.text.render(headingFont, x + kPadding, y + kPadding, LanguageManager::translateText("Recently Listened"),
                        true, EpdFontFamily::BOLD);
  const std::vector<Item> items = recentItems(sample);
  uint32_t key = 2166136261u;
  for (const Item& item : items) key = mix(mix(key, item.title), item.positionMs / 60000);
  renderedKey_ = key;
  if (items.empty()) {
    shown_ = 0;
#if INX_HAS_AUDIO_MODULE
    const char* note = "No audiobooks listened to yet";
#else
    const char* note = "Audiobooks need the audio module";
#endif
    renderer_.text.render(titleFont, x + kPadding, y + kPadding * 2 + renderer_.text.getLineHeight(headingFont),
                          LanguageManager::translateText(note), true);
    return;
  }
  const Row row = rowFor(renderer_, x, y, width, height, static_cast<int>(items.size()));
  shown_ = row.count;
  for (int i = 0; i < row.count; ++i) {
    const Item& item = items[static_cast<size_t>(i)];
    const int cx = row.startX + i * (row.side + kGap);
    drawCover(renderer_, item.cover, item.title, cx, row.coverY, row.side, titleFont);
    const int textY = row.coverY + row.side + 4;
    renderer_.text.render(titleFont, cx, textY,
                          renderer_.text.truncate(titleFont, item.title.c_str(), row.side).c_str(), true);
    const float progress = item.durationMs ? static_cast<float>(item.positionMs) / item.durationMs : 0.0f;
    drawBar(renderer_, cx, textY + renderer_.text.getLineHeight(titleFont) + 2, row.side, progress);
  }
}

int RecentlyListened::hitTest(const int tapX, const int tapY, const int areaX, const int areaY, const int areaWidth,
                              const int areaHeight) const {
  if (shown_ <= 0 || tapX < areaX || tapX >= areaX + areaWidth || tapY < areaY || tapY >= areaY + areaHeight) {
    return -1;
  }
  const Row row = rowFor(renderer_, areaX, areaY, areaWidth, areaHeight, shown_);
  for (int i = 0; i < row.count; ++i) {
    const int cx = row.startX + i * (row.side + kGap);
    if (tapX >= cx && tapX < cx + row.side && tapY >= row.coverY && tapY < areaY + areaHeight) return i;
  }
  return -1;
}

bool RecentlyListened::needsRefresh() const {
#if INX_HAS_AUDIO_MODULE
  // The recent list is a file on the card: look at most every 15 s.
  if (millis() - checkedMs_ < 15000) return false;
  checkedMs_ = millis();
  uint32_t key = 2166136261u;
  for (const Item& item : recentItems(false)) key = mix(mix(key, item.title), item.positionMs / 60000);
  return key != renderedKey_;
#else
  return false;
#endif
}

// ---------------------------------------------------------------------------------------------
// Now Playing

namespace {

/** What Now Playing shows: the open book, else the last one listened to. */
struct Shown {
  bool any = false;
  bool open = false;
  bool paused = true;
  std::string title;
  std::string line;  ///< the chapter, or "Continue listening"
  std::string cover;
  uint32_t positionMs = 0;
  uint32_t durationMs = 0;
};

Shown shownNow(const bool sample) {
  Shown s;
  if (sample) {
    s = {true, true, false, "Audiobook", "Chapter 3", "", 2, 5};
    return s;
  }
#if INX_HAS_AUDIO_MODULE
  const AudioPlayer::View v = AudioPlayer::view();
  if (v.open) {
    s.any = true;
    s.open = true;
    s.paused = v.paused || v.finished;
    s.title = v.title;
    s.line = !v.chapterTitle.empty() ? v.chapterTitle : v.trackName;
    s.cover = v.coverPath;
    s.positionMs = v.bookPositionMs;
    s.durationMs = v.bookDurationMs;
    return s;
  }
  const std::vector<AudioPlayer::RecentAudiobook> recent = AudioPlayer::recentAudiobooks();
  if (!recent.empty()) {
    s.any = true;
    s.title = recent.front().title;
    s.line = "Continue listening";
    s.cover = recent.front().coverPath;
    s.positionMs = recent.front().positionMs;
    s.durationMs = recent.front().durationMs;
  }
#endif
  return s;
}

uint32_t keyFor(const Shown& s) {
  uint32_t key = mix(mix(2166136261u, s.title), s.line);
  key = mix(key, (s.open ? 1u : 0u) | (s.paused ? 2u : 0u));
  return mix(key, s.positionMs / 60000);
}

/** Where the button is: right of the text, vertically centred. */
void buttonAt(const int x, const int y, const int width, const int height, int& bx, int& by) {
  bx = x + width - kPadding - kButtonSize;
  by = y + (height - kButtonSize) / 2;
}

}  // namespace

void NowPlaying::render(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, false);
}

void NowPlaying::preview(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, true);
}

void NowPlaying::draw(const int x, const int y, const int width, const int height, const bool sample) const {
  const Shown s = shownNow(sample);
  renderedKey_ = keyFor(s);
  const int titleFont = systemFontIdForPointSize(14);
  const int font = systemFontIdForPointSize(10);
  if (!s.any) {
    renderer_.text.render(font, x + kPadding, y + kPadding, LanguageManager::translateText("No audiobook playing"),
                          true);
    return;
  }
  const int side = std::max(40, std::min(height - kPadding * 2, width / 3));
  const int coverX = x + kPadding;
  const int coverY = y + (height - side) / 2;
  drawCover(renderer_, s.cover, s.title, coverX, coverY, side, font);

  int bx = 0, by = 0;
  buttonAt(x, y, width, height, bx, by);
  const int textX = coverX + side + kGap;
  const int textWidth = std::max(20, bx - kGap - textX);
  const int titleHeight = renderer_.text.getLineHeight(titleFont);
  const int lineHeight = renderer_.text.getLineHeight(font);
  const int block = titleHeight + 4 + lineHeight + 8 + kBarHeight + 4 + lineHeight;
  int ty = y + std::max(kPadding, (height - block) / 2);
  renderer_.text.render(titleFont, textX, ty, renderer_.text.truncate(titleFont, s.title.c_str(), textWidth).c_str(),
                        true, EpdFontFamily::BOLD);
  ty += titleHeight + 4;
  renderer_.text.render(
      font, textX, ty, renderer_.text.truncate(font, LanguageManager::translateText(s.line.c_str()), textWidth).c_str(),
      true);
  ty += lineHeight + 8;
  drawBar(renderer_, textX, ty, textWidth, s.durationMs ? static_cast<float>(s.positionMs) / s.durationMs : 0.0f);
  ty += kBarHeight + 4;
  const std::string left = leftText(s.positionMs, s.durationMs);
  if (!left.empty()) renderer_.text.render(font, textX, ty, left.c_str(), true);
  drawPlayPause(renderer_, bx, by, kButtonSize, !s.open || s.paused);
}

NowPlaying::Hit NowPlaying::hitTest(const int tapX, const int tapY, const int areaX, const int areaY,
                                    const int areaWidth, const int areaHeight) const {
  if (tapX < areaX || tapX >= areaX + areaWidth || tapY < areaY || tapY >= areaY + areaHeight) return Hit::None;
#if INX_HAS_AUDIO_MODULE
  int bx = 0, by = 0;
  buttonAt(areaX, areaY, areaWidth, areaHeight, bx, by);
  constexpr int slop = 12;
  if (tapX >= bx - slop && tapX < bx + kButtonSize + slop && tapY >= by - slop && tapY < by + kButtonSize + slop) {
    return Hit::PlayPause;
  }
  return Hit::Open;
#else
  return Hit::None;
#endif
}

bool NowPlaying::needsRefresh() const {
#if INX_HAS_AUDIO_MODULE
  // An open book is in memory; with none open the recent list is read from the card, so then at most
  // every 15 s.
  if (!AudioPlayer::view().open && millis() - checkedMs_ < 15000) return false;
  checkedMs_ = millis();
  return keyFor(shownNow(false)) != renderedKey_;
#else
  return false;
#endif
}

// ---------------------------------------------------------------------------------------------
// Listening Stats

namespace {

int64_t dayNumberOf(const uint32_t dateKey) {
  int year = static_cast<int>(dateKey / 10000);
  const unsigned month = dateKey / 100 % 100;
  const unsigned day = dateKey % 100;
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
  const unsigned dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(dayOfEra) - 719468;
}

struct Week {
  uint32_t perDay[7] = {};  // oldest first, today last
  uint32_t today = 0;
  uint64_t week = 0;
  uint32_t streak = 0;
};

Week weekNow(const bool sample) {
  Week w;
  if (sample) {
    const uint32_t demo[7] = {1200, 0, 2400, 1800, 600, 3000, 900};
    for (int i = 0; i < 7; ++i) {
      w.perDay[i] = demo[i];
      w.week += demo[i];
    }
    w.today = 900;
    w.streak = 5;
    return w;
  }
#if INX_HAS_AUDIO_MODULE
  const uint32_t todayKey = ListeningLog::todayKey();
  if (todayKey == 0) return w;
  const int64_t today = dayNumberOf(todayKey);
  const ListeningLog::Stats stats = ListeningLog::stats();
  for (const ListeningLog::DayTotal& d : stats.days) {
    const int64_t back = today - dayNumberOf(d.dateKey);
    if (back < 0 || back >= 7) continue;
    w.perDay[6 - back] = d.seconds;
    w.week += d.seconds;
    if (back == 0) w.today = d.seconds;
  }
  int64_t expect = today;
  for (auto it = stats.days.rbegin(); it != stats.days.rend(); ++it) {
    if (it->seconds == 0) continue;
    const int64_t day = dayNumberOf(it->dateKey);
    if (day > expect) continue;
    if (w.streak == 0 && day == today - 1) expect = day;
    if (day != expect) break;
    ++w.streak;
    --expect;
  }
#endif
  return w;
}

std::string minutesText(const uint64_t seconds) {
  const uint64_t minutes = seconds / 60;
  char text[24];
  if (minutes < 60) {
    snprintf(text, sizeof(text), "%lu min", static_cast<unsigned long>(minutes));
  } else {
    snprintf(text, sizeof(text), "%lu h %lu min", static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  }
  return text;
}

uint32_t keyFor(const Week& w) {
  uint32_t key = 2166136261u;
  for (const uint32_t s : w.perDay) key = mix(key, s / 60);
  return mix(key, w.streak);
}

}  // namespace

void ListeningStatsTile::render(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, false);
}

void ListeningStatsTile::preview(const int x, const int y, const int width, const int height) const {
  draw(x, y, width, height, true);
}

void ListeningStatsTile::draw(const int x, const int y, const int width, const int height, const bool sample) const {
  const Week w = weekNow(sample);
  renderedKey_ = keyFor(w);
  const int headingFont = systemFontIdForPointSize(12);
  const int valueFont = systemFontIdForPointSize(14);
  const int labelFont = systemFontIdForPointSize(10);
  renderer_.text.render(headingFont, x + kPadding, y + kPadding, LanguageManager::translateText("Listening"), true,
                        EpdFontFamily::BOLD);
  int ty = y + kPadding + renderer_.text.getLineHeight(headingFont) + 8;
  const struct {
    std::string value;
    const char* label;
  } figures[] = {{minutesText(w.today), "Today"},
                 {minutesText(w.week), "Last 7 days"},
                 {std::to_string(w.streak) + (w.streak == 1 ? " day" : " days"), "Streak"}};
  const int column = (width - kPadding * 2) / 3;
  for (int i = 0; i < 3; ++i) {
    const int fx = x + kPadding + i * column;
    renderer_.text.render(valueFont, fx, ty,
                          renderer_.text.truncate(valueFont, figures[i].value.c_str(), column - 6).c_str(), true,
                          EpdFontFamily::BOLD);
    renderer_.text.render(labelFont, fx, ty + renderer_.text.getLineHeight(valueFont) + 2,
                          LanguageManager::translateText(figures[i].label), true);
  }
  ty += renderer_.text.getLineHeight(valueFont) + renderer_.text.getLineHeight(labelFont) + 12;

  // A bar per day, the last 7; today at the right.
  const int chartHeight = y + height - kPadding - ty;
  if (chartHeight < 20) return;
  uint32_t most = 1;
  for (const uint32_t s : w.perDay) most = std::max(most, s);
  const int slot = (width - kPadding * 2) / 7;
  const int barWidth = std::max(4, slot - 10);
  const int baseY = ty + chartHeight;
  for (int i = 0; i < 7; ++i) {
    const int h = static_cast<int>(static_cast<uint64_t>(chartHeight) * w.perDay[i] / most);
    const int bx = x + kPadding + i * slot + (slot - barWidth) / 2;
    if (h > 0) renderer_.rectangle.fill(bx, baseY - h, barWidth, h, true);
  }
  renderer_.line.render(x + kPadding, baseY, x + width - kPadding, baseY, true);
}

bool ListeningStatsTile::hitTest(const int tapX, const int tapY, const int areaX, const int areaY, const int areaWidth,
                                 const int areaHeight) const {
#if INX_HAS_AUDIO_MODULE
  return tapX >= areaX && tapX < areaX + areaWidth && tapY >= areaY && tapY < areaY + areaHeight;
#else
  return false;
#endif
}

bool ListeningStatsTile::needsRefresh() const {
#if INX_HAS_AUDIO_MODULE
  if (millis() - checkedMs_ < 15000) return false;
  checkedMs_ = millis();
  return keyFor(weekNow(false)) != renderedKey_;
#else
  return false;
#endif
}

void nowPlayingToggle() {
#if INX_HAS_AUDIO_MODULE
  if (AudioPlayer::view().open) {
    AudioPlayer::togglePause();
    return;
  }
  const std::vector<AudioPlayer::RecentAudiobook> recent = AudioPlayer::recentAudiobooks();
  if (!recent.empty()) AudioPlayer::openRecent(recent.front());
#endif
}
