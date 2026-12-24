/**
 * @file GameMenu.cpp
 * @brief Definitions for GameMenu (see the header).
 */

#include "GameMenu.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <SDCardManager.h>
#include <inx_gamepad.h>
#include <strings.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

#include "GameModeSettings.h"
#include "GameScreen.h"
#include "GameSound.h"
#include "GameThumbs.h"
#include "ScanVideo.h"
#include "system/TouchOrientation.h"

extern HalGPIO gpio;

namespace GameMenu {

namespace {

using GameScreen::Font;

constexpr const char* kRomDirectory = "/Games";
constexpr int kMargin = 24;
constexpr int kHeaderH = 96;
constexpr int kFooterH = 84;
constexpr int kButtonW = 150;
constexpr int kButtonH = 56;
constexpr int kRowH = 100;
constexpr int kListRowH = 72;
constexpr int kNameH = 36;
constexpr uint32_t kLoopMs = 20;

struct Box {
  int x, y, w, h;
  bool contains(const int px, const int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

/** Something on screen that can be chosen: by touch, or with the pad's selection and A. */
struct Item {
  Box box;
  int action;
  int value;
};

enum class Screen : uint8_t { Main, Games, Controllers };

enum Action : int {
  kPlay,
  kOrientation,
  kControllers,
  kExit,
  kBack,
  kToggleView,
  kPrevPage,
  kNextPage,
  kGame,       // value: ROM index
  kForgetPad,  // value: index in GameModeSettings::pads()
  kRememberConnected,
  kFindPads,
  kStopFinding,
  kChooseFound,  // value: index in the found list
  kSound,
  kVolumeDown,
  kVolumeUp,
};

/** The visible screen, less the rows and columns under the bezel. */
int usableW() { return GameScreen::width() - (GameScreen::landscape() ? 12 : 0); }
int usableH() { return GameScreen::height() - (GameScreen::landscape() ? 0 : 12); }

class Menu {
 public:
  std::string run();

 private:
  // Drawing
  void draw();
  void drawHeader(const char* title, bool back, const char* extra = nullptr);
  void drawButton(const Box& box, const char* label, bool selected);
  void drawRow(const Box& box, const char* label, const char* value, bool selected, bool enabled = true);
  void drawMain();
  void drawGames();
  void drawGameCell(int index, const Box& cell, bool selected);
  void drawControllers();
  void addItem(const Box& box, int action, int value = 0) { items_.push_back({box, action, value}); }

  // Games
  void scanRoms();
  int perPage() const;
  int columns() const { return GameScreen::landscape() ? 5 : 3; }
  int gridRows() const;
  Box thumbBox(const Box& cell) const;
  bool decodeOneThumb();

  // Input
  bool handle(const Item& item);  // true: leave run() with result_
  void move(int dx, int dy);
  void setScreen(Screen screen);
  uint32_t signature() const;
  void applyOrientation();

  Screen screen_ = Screen::Main;
  std::vector<Item> items_;
  int selected_ = 0;
  std::vector<std::string> roms_;
  int page_ = 0;
  bool choosing_ = false;
  std::vector<inx_pad_found_t> found_;
  uint32_t drawnSignature_ = 0;
  bool redraw_ = true;
  std::string result_;
};

std::string romPath(const std::string& name) { return std::string(kRomDirectory) + "/" + name; }

/** The ROM's name without its extension, for showing. */
std::string displayName(const std::string& file) {
  const size_t dot = file.find_last_of('.');
  return dot == std::string::npos ? file : file.substr(0, dot);
}

const char* padStateText() {
  switch (inx_gamepad_state()) {
    case INX_PAD_STATE_OFF:
      return "Bluetooth off";
    case INX_PAD_STATE_STARTING:
      return "Bluetooth starting";
    case INX_PAD_STATE_SEARCHING:
      return "Searching";
    case INX_PAD_STATE_CONNECTED:
      return "Connected";
  }
  return "";
}

void applyAllowedPads() { GameModeSettings::applyToGamepad(); }

// ---------------------------------------------------------------------------------------------

void Menu::scanRoms() {
  roms_.clear();
  FsFile dir = SdMan.open(kRomDirectory);
  if (!dir || !dir.isDirectory()) return;
  char name[256];
  for (FsFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
    if (!file.isDirectory()) {
      file.getName(name, sizeof(name));
      const char* dot = std::strrchr(name, '.');
      if (name[0] != '.' && dot && (strcasecmp(dot, ".gb") == 0 || strcasecmp(dot, ".gbc") == 0)) {
        roms_.emplace_back(name);
      }
    }
    file.close();
  }
  dir.close();
  std::sort(roms_.begin(), roms_.end(),
            [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
}

int Menu::gridRows() const {
  const int cellH = (GameScreen::landscape() ? 170 : 200) + kNameH + 20;
  return std::max(1, (usableH() - kHeaderH - kFooterH) / cellH);
}

int Menu::perPage() const {
  if (GameModeSettings::listView()) return std::max(1, (usableH() - kHeaderH - kFooterH) / kListRowH);
  return columns() * gridRows();
}

Box Menu::thumbBox(const Box& cell) const { return {cell.x + 8, cell.y + 8, cell.w - 16, cell.h - kNameH - 20}; }

// ---------------------------------------------------------------------------------------------
// Drawing

void Menu::drawButton(const Box& box, const char* label, const bool selected) {
  GameScreen::frameRect(box.x, box.y, box.w, box.h, selected ? 6 : 3);
  GameScreen::textCentered(Font::Small, box.x + box.w / 2, box.y + box.h / 2, label, box.w - 12);
}

void Menu::drawRow(const Box& box, const char* label, const char* value, const bool selected, const bool enabled) {
  if (selected) {
    GameScreen::frameRect(box.x, box.y, box.w, box.h, 5);
  } else {
    GameScreen::fillRect(box.x, box.y + box.h - 2, box.w, 2);
  }
  const int textY = box.y + (box.h - GameScreen::lineHeight(Font::Normal)) / 2;
  const int valueW = value && value[0] ? std::min(GameScreen::textWidth(Font::Normal, value), box.w / 2) : 0;
  GameScreen::text(Font::Normal, box.x + 16, textY, label, box.w - 48 - valueW, enabled);
  if (valueW > 0) GameScreen::text(Font::Normal, box.x + box.w - 16 - valueW, textY, value, valueW);
  if (!enabled) {  // greyed: a dotted line through the label
    for (int x = box.x + 16; x < box.x + box.w - 32 - valueW; x += 4) GameScreen::setPixel(x, box.y + box.h / 2);
  }
}

void Menu::drawHeader(const char* title, const bool back, const char* extra) {
  const int right = usableW() - kMargin;
  int titleRight = right;
  if (back) {
    const Box box{right - kButtonW, 20, kButtonW, kButtonH};
    addItem(box, kBack);
    titleRight = box.x - 16;
  }
  if (extra) {
    const Box box{titleRight - kButtonW, 20, kButtonW, kButtonH};
    addItem(box, kToggleView);
    titleRight = box.x - 16;
  }
  GameScreen::text(Font::Large, kMargin, (kHeaderH - GameScreen::lineHeight(Font::Large)) / 2, title,
                   titleRight - kMargin);
  GameScreen::fillRect(kMargin, kHeaderH - 6, usableW() - 2 * kMargin, 3);
}

void Menu::drawMain() {
  drawHeader("Game Boy", false);
  const int w = usableW() - 2 * kMargin;
  int y = kHeaderH + 16;
  // Five rows and the help lines fit the landscape screen at this height.
  constexpr int kMainRowH = 84;
  constexpr int kVolumeW = 110;
  char sound[64];
  if (GameModeSettings::sound() == GameModeSettings::Sound::Off) {
    std::snprintf(sound, sizeof(sound), "Off");
  } else {
    std::snprintf(sound, sizeof(sound), "%s, %d%%", GameSound::statusText(), GameModeSettings::volume());
  }
  char controllers[64];
  if (inx_gamepad_state() == INX_PAD_STATE_CONNECTED) {
    char name[48];
    inx_gamepad_name(name, sizeof(name));
    std::snprintf(controllers, sizeof(controllers), "%s", name[0] ? name : "Connected");
  } else {
    std::snprintf(controllers, sizeof(controllers), "%s", padStateText());
  }
  const struct {
    const char* label;
    const char* value;
    int action;
  } rows[] = {
      {"Play", roms_.empty() ? "No games" : "", kPlay},
      {"Starting orientation", GameModeSettings::startLandscape() ? "Landscape" : "Portrait", kOrientation},
      {"Sound", sound, kSound},
      {"Controllers", controllers, kControllers},
      {"Exit to reader", "", kExit},
  };
  int soundY = y;
  for (const auto& row : rows) {
    // The sound row leaves room on its right for the volume buttons.
    const bool soundRow = row.action == kSound;
    if (soundRow) soundY = y;
    const Box box{kMargin, y, soundRow ? w - 2 * (kVolumeW + 12) : w, kMainRowH};
    addItem(box, row.action);
    y += kMainRowH + 8;
  }
  const size_t volumeItem = items_.size();
  addItem({kMargin + w - 2 * kVolumeW - 12, soundY + 8, kVolumeW, kMainRowH - 16}, kVolumeDown);
  addItem({kMargin + w - kVolumeW, soundY + 8, kVolumeW, kMainRowH - 16}, kVolumeUp);
  // Rows drawn after the items exist, so the selection can be shown.
  for (size_t i = 0; i < std::size(rows); ++i) {
    drawRow(items_[i].box, rows[i].label, rows[i].value, static_cast<int>(i) == selected_);
  }
  drawButton(items_[volumeItem].box, "Vol -", static_cast<int>(volumeItem) == selected_);
  drawButton(items_[volumeItem + 1].box, "Vol +", static_cast<int>(volumeItem + 1) == selected_);
  y += 24;
  if (roms_.empty()) {
    GameScreen::text(Font::Small, kMargin, y, "Put .gb or .gbc ROMs in /Games on the card.", w);
    y += GameScreen::lineHeight(Font::Small) + 8;
  }
  GameScreen::text(Font::Small, kMargin, y, "Pad: d-pad, A choose, B back, L or R clean the screen.", w);
  y += GameScreen::lineHeight(Font::Small) + 4;
  GameScreen::text(Font::Small, kMargin, y, "Volume keys: game volume. Power button: back to the reader.", w);
}

void Menu::drawGameCell(const int index, const Box& cell, const bool selected) {
  const std::string name = displayName(roms_[index]);
  if (GameModeSettings::listView()) {
    drawRow(cell, name.c_str(), "", selected);
    return;
  }
  const Box thumb = thumbBox(cell);
  GameScreen::fillRect(cell.x, cell.y, cell.w, cell.h, false);
  if (selected) GameScreen::frameRect(cell.x, cell.y, cell.w, cell.h, 5);
  const std::string path = romPath(roms_[index]);
  const GameThumbs::Thumb* picture =
      GameThumbs::ready(path, thumb.w, thumb.h) ? GameThumbs::get(path, thumb.w, thumb.h) : nullptr;
  if (picture) {
    GameScreen::blit(thumb.x + (thumb.w - picture->width) / 2, thumb.y + (thumb.h - picture->height) / 2,
                     picture->width, picture->height, picture->bits, picture->rowBytes);
  } else {
    GameScreen::frameRect(thumb.x + 20, thumb.y + 10, thumb.w - 40, thumb.h - 20, 2);
    GameScreen::textCentered(Font::Small, thumb.x + thumb.w / 2, thumb.y + thumb.h / 2,
                             GameThumbs::ready(path, thumb.w, thumb.h) ? "No picture" : "...", thumb.w - 50);
  }
  GameScreen::textCentered(Font::Small, cell.x + cell.w / 2, cell.y + cell.h - kNameH / 2 - 8, name.c_str(),
                           cell.w - 12);
}

void Menu::drawGames() {
  drawHeader("Games", true, GameModeSettings::listView() ? "Grid" : "List");
  const int count = static_cast<int>(roms_.size());
  const int pageSize = perPage();
  const int pages = std::max(1, (count + pageSize - 1) / pageSize);
  page_ = std::min(page_, pages - 1);
  const int first = page_ * pageSize;
  const int top = kHeaderH + 8;
  const int w = usableW() - 2 * kMargin;
  if (count == 0) {
    GameScreen::text(Font::Normal, kMargin, top + 20, "No games: put .gb or .gbc ROMs in /Games.", w);
  }
  const int firstGameItem = static_cast<int>(items_.size());
  for (int i = first; i < std::min(count, first + pageSize); ++i) {
    const int slot = i - first;
    Box cell;
    if (GameModeSettings::listView()) {
      cell = {kMargin, top + slot * kListRowH, w, kListRowH};
    } else {
      const int cellW = w / columns();
      const int cellH = (usableH() - kHeaderH - kFooterH) / gridRows();
      cell = {kMargin + (slot % columns()) * cellW, top + (slot / columns()) * cellH, cellW, cellH};
    }
    addItem(cell, kGame, i);
  }
  // Footer: previous page, where we are, next page.
  const int footerY = usableH() - kFooterH + (kFooterH - kButtonH) / 2;
  if (pages > 1) {
    addItem({kMargin, footerY, kButtonW, kButtonH}, kPrevPage);
    addItem({usableW() - kMargin - kButtonW, footerY, kButtonW, kButtonH}, kNextPage);
    char where[32];
    std::snprintf(where, sizeof(where), "Page %d of %d", page_ + 1, pages);
    GameScreen::textCentered(Font::Small, usableW() / 2, footerY + kButtonH / 2, where);
  }
  for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
    const Item& item = items_[i];
    const bool selected = i == selected_;
    if (item.action == kGame) {
      drawGameCell(item.value, item.box, selected);
    } else if (item.action == kBack) {
      drawButton(item.box, "Back", selected);
    } else if (item.action == kToggleView) {
      drawButton(item.box, GameModeSettings::listView() ? "Grid" : "List", selected);
    } else if (item.action == kPrevPage) {
      drawButton(item.box, "Previous", selected);
    } else if (item.action == kNextPage) {
      drawButton(item.box, "Next", selected);
    }
  }
  (void)firstGameItem;
}

void Menu::drawControllers() {
  drawHeader("Controllers", true);
  const int w = usableW() - 2 * kMargin;
  int y = kHeaderH + 16;
  struct Row {
    std::string label;
    std::string value;
    int action;
    int value_;
  };
  std::vector<Row> rows;
  char name[48] = {};
  uint8_t address[6] = {};
  const bool connected = inx_gamepad_state() == INX_PAD_STATE_CONNECTED;
  if (connected) {
    inx_gamepad_name(name, sizeof(name));
    if (inx_gamepad_address(address) && !GameModeSettings::hasPad(address)) {
      rows.push_back({std::string("Remember ") + (name[0] ? name : "this controller"), "", kRememberConnected, 0});
    }
  }
  const auto& pads = GameModeSettings::pads();
  for (size_t i = 0; i < pads.size(); ++i) {
    const bool isConnected = connected && std::memcmp(address, pads[i].address, 6) == 0;
    rows.push_back({pads[i].name.empty() ? GameModeSettings::addressText(pads[i].address) : pads[i].name,
                    isConnected ? "Connected: forget" : "Forget", kForgetPad, static_cast<int>(i)});
  }
  if (choosing_) {
    rows.push_back({"Stop finding", "", kStopFinding, 0});
    for (size_t i = 0; i < found_.size(); ++i) {
      const std::string label = found_[i].name[0] ? found_[i].name : GameModeSettings::addressText(found_[i].address);
      rows.push_back({label, GameModeSettings::hasPad(found_[i].address) ? "Chosen" : "Choose", kChooseFound,
                      static_cast<int>(i)});
    }
  } else if (pads.size() < INX_PAD_MAX_ALLOWED) {
    rows.push_back({"Find controllers", "", kFindPads, 0});
  }

  const int first = static_cast<int>(items_.size());
  const int bottom = usableH() - 3 * GameScreen::lineHeight(Font::Small) - 24;
  for (const Row& row : rows) {
    if (y + kRowH > bottom) break;
    addItem({kMargin, y, w, kRowH - 10}, row.action, row.value_);
    y += kRowH;
  }
  for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
    if (items_[i].action == kBack) {
      drawButton(items_[i].box, "Back", i == selected_);
    } else if (i >= first) {
      const Row& row = rows[i - first];
      drawRow(items_[i].box, row.label.c_str(), row.value.c_str(), i == selected_);
    }
  }

  y = bottom + 8;
  const char* status = connected      ? "A controller is connected."
                       : choosing_    ? "Put a controller in pairing mode; choose it when it shows."
                       : pads.empty() ? "None chosen: any controller in pairing mode connects."
                                      : "Only the chosen controllers connect. Put one in pairing mode.";
  GameScreen::text(Font::Small, kMargin, y, status, w);
  y += GameScreen::lineHeight(Font::Small) + 4;
  GameScreen::text(Font::Small, kMargin, y, "abxylute M4: hold A + pair for its HID mode.", w);
}

void Menu::draw() {
  items_.clear();
  GameScreen::clear();
  switch (screen_) {
    case Screen::Main:
      drawMain();
      break;
    case Screen::Games:
      drawGames();
      break;
    case Screen::Controllers:
      drawControllers();
      break;
  }
  if (selected_ >= static_cast<int>(items_.size())) {  // the list got shorter: draw again with a valid one
    selected_ = std::max(0, static_cast<int>(items_.size()) - 1);
    items_.clear();
    GameScreen::clear();
    if (screen_ == Screen::Main) drawMain();
    if (screen_ == Screen::Games) drawGames();
    if (screen_ == Screen::Controllers) drawControllers();
  }
  GameScreen::markAll();
  drawnSignature_ = signature();
  redraw_ = false;
}

// ---------------------------------------------------------------------------------------------

/** Decodes the first visible thumbnail not yet decoded; true if one was (the screen needs it). */
bool Menu::decodeOneThumb() {
  if (screen_ != Screen::Games || GameModeSettings::listView()) return false;
  for (const Item& item : items_) {
    if (item.action != kGame) continue;
    const Box thumb = thumbBox(item.box);
    const std::string path = romPath(roms_[item.value]);
    if (GameThumbs::ready(path, thumb.w, thumb.h)) continue;
    GameThumbs::get(path, thumb.w, thumb.h);
    return true;
  }
  return false;
}

uint32_t Menu::signature() const {
  uint32_t s = static_cast<uint32_t>(inx_gamepad_state()) * 7u + static_cast<uint32_t>(found_.size()) * 131u;
  if (screen_ == Screen::Main) {
    for (const char* p = GameSound::statusText(); *p; ++p) s = s * 31u + static_cast<uint8_t>(*p);
  }
  if (screen_ == Screen::Main || screen_ == Screen::Controllers) {
    char name[48];
    inx_gamepad_name(name, sizeof(name));
    for (const char* p = name; *p; ++p) s = s * 31u + static_cast<uint8_t>(*p);
  }
  for (const inx_pad_found_t& pad : found_) s = s * 31u + static_cast<uint8_t>(pad.name[0]);
  return s;
}

void Menu::setScreen(const Screen screen) {
  screen_ = screen;
  selected_ = 0;
  if (screen != Screen::Controllers && choosing_) {
    choosing_ = false;
    inx_gamepad_choose(false);
  }
  if (screen == Screen::Games) {
    scanRoms();
    // Start on a game rather than the header's buttons.
    selected_ = 2;
  }
  redraw_ = true;
}

void Menu::applyOrientation() {
  GameScreen::setLandscape(GameModeSettings::startLandscape());
  GameThumbs::clear();  // the boxes change size
  draw();
  ScanVideo::clean();  // a full clearing refresh: the old layout would linger as ghosts
}

bool Menu::handle(const Item& item) {
  switch (item.action) {
    case kPlay:
      if (!roms_.empty()) setScreen(Screen::Games);
      break;
    case kOrientation:
      GameModeSettings::setStartLandscape(!GameModeSettings::startLandscape());
      GameModeSettings::save();
      applyOrientation();
      break;
    case kControllers:
      setScreen(Screen::Controllers);
      break;
    case kSound: {
      using GameModeSettings::Sound;
      const Sound now = GameModeSettings::sound();
      GameModeSettings::setSound(now == Sound::Off       ? Sound::Speaker
                                 : now == Sound::Speaker ? Sound::Headphones
                                                         : Sound::Off);
      GameModeSettings::save();
      GameSound::apply();
      redraw_ = true;
      break;
    }
    case kVolumeDown:
    case kVolumeUp:
      GameModeSettings::setVolume(GameModeSettings::volume() + (item.action == kVolumeUp ? 10 : -10));
      GameModeSettings::save();
      GameSound::apply();
      redraw_ = true;
      break;
    case kExit:
      result_.clear();
      return true;
    case kBack:
      setScreen(Screen::Main);
      break;
    case kToggleView:
      GameModeSettings::setListView(!GameModeSettings::listView());
      GameModeSettings::save();
      page_ = 0;
      redraw_ = true;
      break;
    case kPrevPage:
    case kNextPage: {
      const int pages = std::max(1, (static_cast<int>(roms_.size()) + perPage() - 1) / perPage());
      page_ = (page_ + (item.action == kNextPage ? 1 : pages - 1)) % pages;
      redraw_ = true;
      break;
    }
    case kGame:
      result_ = romPath(roms_[item.value]);
      return true;
    case kForgetPad:
      GameModeSettings::removePad(static_cast<size_t>(item.value));
      GameModeSettings::save();
      applyAllowedPads();
      redraw_ = true;
      break;
    case kRememberConnected: {
      uint8_t address[6];
      char name[48];
      inx_gamepad_name(name, sizeof(name));
      if (inx_gamepad_address(address) && GameModeSettings::addPad(address, name)) {
        GameModeSettings::save();
        applyAllowedPads();
      }
      redraw_ = true;
      break;
    }
    case kFindPads:
      choosing_ = true;
      found_.clear();
      inx_gamepad_choose(true);
      redraw_ = true;
      break;
    case kStopFinding:
      choosing_ = false;
      inx_gamepad_choose(false);
      redraw_ = true;
      break;
    case kChooseFound:
      if (item.value < static_cast<int>(found_.size())) {
        const inx_pad_found_t pad = found_[item.value];
        if (GameModeSettings::addPad(pad.address, pad.name)) {
          GameModeSettings::save();
          applyAllowedPads();
        }
        choosing_ = false;
        inx_gamepad_choose(false);  // the search goes on: the chosen pad connects if still in pairing mode
      }
      redraw_ = true;
      break;
    default:
      break;
  }
  return false;
}

/** Pad or keys: the nearest item in that direction (rows: up/down; grid cells: all four). */
void Menu::move(const int dx, const int dy) {
  if (items_.empty()) return;
  const Box& from = items_[std::min(selected_, static_cast<int>(items_.size()) - 1)].box;
  const int cx = from.x + from.w / 2;
  const int cy = from.y + from.h / 2;
  int best = -1;
  long bestScore = 0;
  for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
    if (i == selected_) continue;
    const Box& to = items_[i].box;
    const int tx = to.x + to.w / 2;
    const int ty = to.y + to.h / 2;
    const int along = dx != 0 ? (tx - cx) * dx : (ty - cy) * dy;
    if (along <= 0) continue;
    const int across = dx != 0 ? std::abs(ty - cy) : std::abs(tx - cx);
    const long score = static_cast<long>(along) + 3L * across;
    if (best < 0 || score < bestScore) {
      best = i;
      bestScore = score;
    }
  }
  if (best >= 0) {
    selected_ = best;
    redraw_ = true;
    return;
  }
  // Past the last game on a page: turn the page.
  if (screen_ == Screen::Games && (dx != 0 || dy != 0)) {
    const int pages = std::max(1, (static_cast<int>(roms_.size()) + perPage() - 1) / perPage());
    if (pages > 1) {
      page_ = (page_ + ((dx > 0 || dy > 0) ? 1 : pages - 1)) % pages;
      selected_ = 2;
      redraw_ = true;
    }
  }
}

std::string Menu::run() {
  GameScreen::setLandscape(GameModeSettings::startLandscape());
  scanRoms();
  applyAllowedPads();
  draw();
  uint32_t padBefore = inx_gamepad_buttons();
  for (;;) {
    gpio.update();
    if (gpio.wasPressed(HalGPIO::BTN_POWER)) {
      result_.clear();
      break;
    }

    // Touch: the item under a new finger.
    float nativeX = 0.0f;
    float nativeY = 0.0f;
    if (gpio.wasTouchPressedAt(nativeX, nativeY)) {
      float nx = 0.0f;
      float ny = 0.0f;
      inx::touch::nativeToScreen(
          GameScreen::landscape() ? GfxRenderer::LandscapeCounterClockwise : GfxRenderer::Portrait, nativeX, nativeY,
          nx, ny);
      const int x = static_cast<int>(nx * GameScreen::width());
      const int y = static_cast<int>(ny * GameScreen::height());
      for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (!items_[i].box.contains(x, y)) continue;
        selected_ = i;
        const Item item = items_[i];
        if (handle(item)) return result_;
        redraw_ = true;
        break;
      }
    }

    // Pad and keys.
    const uint32_t pad = inx_gamepad_buttons();
    const uint32_t pressed = pad & ~padBefore;
    padBefore = pad;
    int dx = 0;
    int dy = 0;
    if (pressed & INX_PAD_UP) dy = -1;
    if (pressed & INX_PAD_DOWN) dy = 1;
    if (pressed & INX_PAD_LEFT) dx = -1;
    if (pressed & INX_PAD_RIGHT) dx = 1;
    // The side volume rocker arrives as BTN_UP/BTN_DOWN too (pressedVolumeKey() tells it apart):
    // it sets the game volume; PREV/NEXT below the screen move the selection.
    const bool rocker = gpio.pressedVolumeKey() != HalGPIO::VolumeKey::None;
    if (rocker && (gpio.wasPressed(HalGPIO::BTN_UP) || gpio.wasPressed(HalGPIO::BTN_DOWN))) {
      handle({{0, 0, 0, 0}, gpio.wasPressed(HalGPIO::BTN_UP) ? kVolumeUp : kVolumeDown, 0});
    } else {
      if (gpio.wasPressed(HalGPIO::BTN_UP) || gpio.wasPressed(HalGPIO::BTN_LEFT)) dy = -1;
      if (gpio.wasPressed(HalGPIO::BTN_DOWN) || gpio.wasPressed(HalGPIO::BTN_RIGHT)) dy = 1;
    }
    if (dx != 0 || dy != 0) move(dx, dy);
    const bool choose =
        (pressed & (INX_PAD_EAST | INX_PAD_NORTH | INX_PAD_START)) || gpio.wasPressed(HalGPIO::BTN_CONFIRM);
    const bool back = (pressed & (INX_PAD_SOUTH | INX_PAD_WEST)) || gpio.wasPressed(HalGPIO::BTN_BACK);
    if (choose && selected_ < static_cast<int>(items_.size())) {
      const Item item = items_[selected_];
      if (handle(item)) return result_;
    } else if (back && screen_ != Screen::Main) {
      setScreen(Screen::Main);
    }
    if ((pressed & INX_PAD_SELECT) && screen_ == Screen::Games) handle({{0, 0, 0, 0}, kToggleView, 0});
    if (pressed & (INX_PAD_L | INX_PAD_R | INX_PAD_ZL | INX_PAD_ZR)) ScanVideo::clean();
    if ((pressed & INX_PAD_SYSTEM) && screen_ != Screen::Main) setScreen(Screen::Main);

    if (choosing_) {
      inx_pad_found_t list[8];
      const size_t count = std::min<size_t>(inx_gamepad_found(list, 8), 8);
      if (count != found_.size() || (count > 0 && std::memcmp(list, found_.data(), count * sizeof(list[0])) != 0)) {
        found_.assign(list, list + count);
        redraw_ = true;
      }
    }
    GameSound::poll();
    if (decodeOneThumb()) redraw_ = true;
    if (redraw_ || signature() != drawnSignature_) draw();
    delay(kLoopMs);
  }
  return result_;
}

}  // namespace

std::string run() {
  static Menu menu;  // kept between games: leaving one comes back to the same page of the chooser
  return menu.run();
}

}  // namespace GameMenu

#endif
