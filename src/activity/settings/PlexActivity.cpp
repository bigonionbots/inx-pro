/**
 * @file PlexActivity.cpp
 * @brief Apps -> Music: recently played, the card's albums, and Plex.
 */
#include "PlexActivity.h"

#if INX_HAS_AUDIO_MODULE

#include <GfxRenderer.h>
#include <SDCardManager.h>

#include <algorithm>

#include "abs/AbsQueue.h"
#include "abs/AbsWifi.h"
#include "abs/AbsWorker.h"
#include "activity/page/SubPage.h"
#include "activity/util/KeyboardEntryActivity.h"
#include "plex/MusicDownload.h"
#include "system/AudioPlayer.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"
#include "util/SdIoMutex.h"

struct PlexActivity::Job {
  std::atomic<bool> done{false};
  std::string error;
  std::shared_ptr<void> wifi;  ///< the hold it made, handed to the screen
  Plex::Link link;
  Plex::LinkState state = Plex::LinkState::Waiting;
  std::vector<Plex::Item> items;
  int total = 0;
  std::vector<Plex::Track> tracks;
  std::string cover;
};

namespace {

constexpr int MARGIN = 20;
constexpr int GAP = 12;
constexpr int BUTTON_HEIGHT = 72;
constexpr int ROW_HEIGHT = 92;
constexpr int HOME_ROW = 80;
constexpr int RECENT_SHOWN = 3;
constexpr int PAGE = 60;           // items asked of the server at a time
constexpr int CHECK_MS = 3000;     // how often a shown code is checked
constexpr int PROGRESS_MS = 4000;  // a download's progress redrawn this often (e-ink)
constexpr int COVER_PX = 360;
constexpr int ARROW_W = 56;  // a track row's download arrow
constexpr int SEARCH_HEIGHT = 64;

std::string minutes(const uint32_t ms) {
  const uint32_t s = ms / 1000;
  char text[16];
  snprintf(text, sizeof(text), "%u:%02u", static_cast<unsigned>(s / 60), static_cast<unsigned>(s % 60));
  return text;
}

/** The playable tracks before `index`: its place among the downloaded files. */
int playableBefore(const std::vector<Plex::Track>& list, const int index) {
  int n = 0;
  for (int i = 0; i < index && i < static_cast<int>(list.size()); ++i) n += list[i].playable() ? 1 : 0;
  return n;
}

}  // namespace

void PlexActivity::onEnter() {
  Activity::onEnter();
  view = View::Home;
  recentList = MusicLibrary::recent();
  deviceAlbums = MusicLibrary::scan();
  if (Plex::signedIn() && !Plex::hasServer()) {
    start(Kind::Server, "Looking for your Plex server...", [](Job& j) { Plex::findServer(j.error); });
  }
  updateRequired = true;
}

void PlexActivity::loadList() {
  items.clear();
  itemsTotal = 0;
  firstRow = 0;
  const Plex::Browse what = browse;
  const std::string q = query;
  start(Kind::List, q.empty() ? "Loading..." : "Searching for \"" + q + "\"...",
        [what, q](Job& j) { Plex::list(what, 0, PAGE, j.items, j.total, j.error, q); });
}

void PlexActivity::onExit() {
  if (keyboard) {
    keyboard->onExit();
    keyboard.reset();
  }
  job.reset();       // a job still running keeps its own copy, and its result is dropped
  wifiHold.reset();  // Wi-Fi off unless the player (or a download) still uses it
  Activity::onExit();
}

void PlexActivity::start(const Kind kind, const std::string& text, std::function<void(Job&)> work) {
  if (job) return;
  auto j = std::make_shared<Job>();
  const bool haveWifi = wifiHold != nullptr;
  if (!AbsWorker::post([j, work, haveWifi] {
        if (!haveWifi) {
          auto use = std::make_shared<AbsWifi::Use>(j->error);
          if (!use->ok()) {
            if (j->error.empty()) j->error = "No Wi-Fi";
            j->done.store(true);
            return;
          }
          j->wifi = use;
        }
        work(*j);
        j->done.store(true);
      })) {
    message = "Busy: try again";
    updateRequired = true;
    return;
  }
  job = j;
  jobKind = kind;
  busyText = text;
  if (kind == Kind::Check) return;  // in the background: the code stays as it is
  message.clear();
  updateRequired = true;
}

void PlexActivity::checkCard() {
  // Whole on the card: Play uses it. Single tracks on the card: marked in the list.
  std::vector<MusicLibrary::Track> local;
  bool full = false;
  std::string there;
  const bool any = MusicLibrary::downloaded(localFolder, local, &full, &there);
  // Another album of the same name in that folder is not this one (both are "21st Century Breakdown").
  if (any && !there.empty() && there != collection.key) {
    onCard = false;
    keysOnCard.clear();
    return;
  }
  keysOnCard.clear();
  for (const MusicLibrary::Track& t : local) keysOnCard.push_back(t.key);
  // Whole on the card only if every track of this album is in it (downloads made before the
  // album's key was recorded carry none, so the key alone cannot tell).
  onCard = any && full && std::all_of(tracks.begin(), tracks.end(), [this](const Plex::Track& t) {
             return !t.playable() || std::find(keysOnCard.begin(), keysOnCard.end(), t.key) != keysOnCard.end();
           });
}

std::string PlexActivity::albumArtist() const {
  for (const Plex::Track& t : tracks) {
    if (!t.albumArtist.empty()) return t.albumArtist;
  }
  return tracks.empty() ? "" : tracks[0].artist;
}

void PlexActivity::take() {
  if (!job || !job->done.load()) return;
  const std::shared_ptr<Job> j = std::move(job);
  job.reset();
  if (j->wifi) wifiHold = j->wifi;
  // A code check that found it not entered yet changes nothing on the screen: no redraw (e-ink).
  if (jobKind == Kind::Check && j->state != Plex::LinkState::Linked && j->state != Plex::LinkState::Expired) {
    lastCheckMs = millis();
    return;
  }
  updateRequired = true;
  if (!j->error.empty() && jobKind != Kind::Check) {
    message = j->error;
    return;
  }
  switch (jobKind) {
    case Kind::Link:
      link = j->link;
      lastCheckMs = millis();
      view = View::Code;
      break;
    case Kind::Check:
      if (j->state == Plex::LinkState::Linked) {
        view = View::Home;
        start(Kind::Server, "Signed in. Looking for your Plex server...", [](Job& w) { Plex::findServer(w.error); });
      } else {
        view = View::Home;
        message = "The code expired: try again";
      }
      lastCheckMs = millis();
      break;
    case Kind::Server:
      view = View::Home;
      break;
    case Kind::List:
      if (j->items.empty() && items.empty() && query.empty()) message = "Nothing here";
      items.insert(items.end(), j->items.begin(), j->items.end());
      itemsTotal = j->total;
      view = View::List;
      break;
    case Kind::Albums:
      artistAlbums = std::move(j->items);
      firstRow = 0;
      view = View::ArtistAlbums;
      break;
    case Kind::Tracks: {
      tracks = std::move(j->tracks);
      cover = j->cover;
      firstRow = 0;
      view = View::Tracks;
      // On the card already? Then it plays from there (no network, no buffering).
      localFolder = MusicLibrary::folderForPlex(collectionIsPlaylist ? "Playlists" : albumArtist(), collection.title,
                                                collection.key);
      checkCard();
      break;
    }
  }
}

void PlexActivity::back() {
  message.clear();
  switch (view) {
    case View::Tracks:
      view = tracksFrom;
      firstRow = 0;
      break;
    case View::ArtistAlbums:
      view = View::List;
      firstRow = 0;
      break;
    case View::List:
    case View::Code:
    case View::Device:
      view = View::Home;
      recentList = MusicLibrary::recent();
      firstRow = 0;
      break;
    case View::Home:
      onClose();
      return;
  }
  updateRequired = true;
}

void PlexActivity::openTracks(const Plex::Item& item, const bool playlist, const View from) {
  if (!Plex::hasServer()) {
    message = Plex::signedIn() ? "The Plex server is not reachable yet" : "Sign in to Plex first";
    updateRequired = true;
    return;
  }
  collection = item;
  collectionIsPlaylist = playlist;
  tracksFrom = from;
  start(Kind::Tracks, "Loading " + item.title + "...", [item, playlist](Job& j) {
    if (!Plex::tracksOf(item.key, playlist, j.tracks, j.error)) return;
    // The cover for Now Playing: the album's picture (a playlist's first track's), cached.
    const std::string thumb = !item.thumb.empty() ? item.thumb : (j.tracks.empty() ? "" : j.tracks[0].thumb);
    if (thumb.empty()) return;
    const std::string path = "/.system/cache/plex/" + item.key + ".jpg";
    bool have = false;
    {
      SdIoMutex::Lock sd;
      have = SdMan.exists(path.c_str());
    }
    std::string ignored;
    if (have || Plex::fetchPicture(thumb, COVER_PX, path, ignored)) j.cover = path;
  });
}

void PlexActivity::run(const Action action, const int index) {
  switch (action) {
    case Action::SignIn:
      start(Kind::Link, "Asking plex.tv for a code...", [](Job& j) { Plex::startLink(j.link, j.error); });
      return;
    case Action::FindServer:
      start(Kind::Server, "Looking for your Plex server...", [](Job& j) { Plex::findServer(j.error); });
      return;
    case Action::SignOut:
      Plex::signOut();
      updateRequired = true;
      return;
    case Action::Browse:
      browse = static_cast<Plex::Browse>(index);
      query.clear();  // A to Z first; the search bar narrows it
      loadList();
      return;
    case Action::More: {
      const Plex::Browse what = browse;
      const int from = static_cast<int>(items.size());
      const std::string q = query;
      start(Kind::List, "Loading more...",
            [what, from, q](Job& j) { Plex::list(what, from, PAGE, j.items, j.total, j.error, q); });
      return;
    }
    case Action::Search:
      keyboardText.clear();
      keyboard.reset(new KeyboardEntryActivity(
          renderer, mappedInput,
          browse == Plex::Browse::Albums    ? "Search albums"
          : browse == Plex::Browse::Artists ? "Search artists"
                                            : "Search playlists",
          query, 10, 80, false,
          [this](const std::string& text) {
            keyboardText = text;
            keyboardDone = true;
          },
          [this] {
            keyboardText = query;  // cancelled: the search stays as it was
            keyboardDone = true;
          }));
      keyboard->onEnter();
      return;
    case Action::ClearSearch:
      query.clear();
      loadList();
      return;
    case Action::Open: {
      const bool fromArtist = view == View::ArtistAlbums;
      const std::vector<Plex::Item>& source = fromArtist ? artistAlbums : items;
      if (index < 0 || index >= static_cast<int>(source.size())) return;
      const Plex::Item item = source[index];
      if (!fromArtist && browse == Plex::Browse::Artists) {
        artistTitle = item.title;
        start(Kind::Albums, "Loading " + item.title + "...",
              [key = item.key](Job& j) { Plex::albumsOf(key, j.items, j.error); });
        return;
      }
      openTracks(item, !fromArtist && browse == Plex::Browse::Playlists, view);
      return;
    }
    case Action::Recent: {
      if (index < 0 || index >= static_cast<int>(recentList.size())) return;
      const MusicLibrary::Recent r = recentList[index];
      if (r.kind == MusicLibrary::Recent::Kind::Device) {
        if (AudioPlayer::openMusicFolder(r.key, r.title, r.subtitle, -1)) {
          MusicLibrary::played(r);
          onPlaying();
          return;
        }
        message = AudioPlayer::view().message.empty() ? "Could not play" : AudioPlayer::view().message;
        updateRequired = true;
        return;
      }
      Plex::Item item;
      item.key = r.key;
      item.title = r.title;
      item.subtitle = r.subtitle;
      item.thumb = r.thumb;
      openTracks(item, r.kind == MusicLibrary::Recent::Kind::PlexPlaylist, View::Home);
      return;
    }
    case Action::DeviceList:
      deviceAlbums = MusicLibrary::scan();
      firstRow = 0;
      view = View::Device;
      updateRequired = true;
      return;
    case Action::PlayDevice: {
      if (index < 0 || index >= static_cast<int>(deviceAlbums.size())) return;
      const MusicLibrary::Album& a = deviceAlbums[index];
      if (AudioPlayer::openMusicFolder(a.path, a.title, a.artist, -1)) {
        MusicLibrary::played({MusicLibrary::Recent::Kind::Device, a.path, a.title, a.artist, ""});
        onPlaying();
        return;
      }
      message = AudioPlayer::view().message.empty() ? "Could not play" : AudioPlayer::view().message;
      updateRequired = true;
      return;
    }
    case Action::PlayAll:
    case Action::PlayTrack: {
      const int first = action == Action::PlayAll ? 0 : index;
      if (action == Action::PlayTrack &&
          (index < 0 || index >= static_cast<int>(tracks.size()) || !tracks[index].playable())) {
        message = "This track has no file on the server";
        updateRequired = true;
        return;
      }
      const std::string artist = collectionIsPlaylist ? "" : albumArtist();
      bool ok;
      if (onCard) {
        ok = AudioPlayer::openMusicFolder(localFolder, collection.title, artist, playableBefore(tracks, first));
      } else {
        ok = AudioPlayer::openPlex(collection.key, collection.title, artist, tracks, first, cover);
      }
      if (ok) {
        MusicLibrary::played(
            {collectionIsPlaylist ? MusicLibrary::Recent::Kind::PlexPlaylist : MusicLibrary::Recent::Kind::PlexAlbum,
             collection.key, collection.title, collection.subtitle, collection.thumb});
        onPlaying();
        return;
      }
      message = AudioPlayer::view().message.empty() ? "Could not play" : AudioPlayer::view().message;
      updateRequired = true;
      return;
    }
    case Action::Download: {
      // Into the download queue, as an audiobook is: on the charger, or at once with Start now.
      const std::string id = std::string(collectionIsPlaylist ? "plex:playlist:" : "plex:album:") + collection.key;
      AbsQueue::add(id, collection.title, collectionIsPlaylist ? "Playlist" : albumArtist());
      message =
          AbsQueue::charging() ? "Added to downloads" : "Added to downloads: it waits for the charger (or Start now)";
      updateRequired = true;
      return;
    }
    case Action::DownloadTrack: {
      if (index < 0 || index >= static_cast<int>(tracks.size())) return;
      const Plex::Track& t = tracks[index];
      if (!t.playable()) {
        message = "This track has no file on the server";
      } else {
        AbsQueue::add("plex:track:" + t.key, t.title, t.artist);
        message = "Added " + t.title + " to downloads";
      }
      updateRequired = true;
      return;
    }
    case Action::ShowDownloads:
      onDownloads();
      return;
    case Action::ToggleDataSaver:
      Plex::setDataSaver(!Plex::dataSaver());  // the next track (or album) streams the new way
      updateRequired = true;
      return;
    case Action::NowPlaying:
      onPlaying();
      return;
    case Action::PageUp:
      firstRow = std::max(0, firstRow - rowsShown);
      updateRequired = true;
      return;
    case Action::PageDown:
      firstRow += rowsShown;
      updateRequired = true;
      return;
  }
}

void PlexActivity::loop() {
  // The search keyboard has the screen until it closes.
  if (keyboard) {
    keyboard->loop();
    if (keyboardDone) {
      keyboard->onExit();
      keyboard.reset();
      keyboardDone = false;
      if (keyboardText != query) {
        query = keyboardText;
        loadList();
      }
      updateRequired = true;
    }
    return;
  }
  take();
  // A shown code: is it entered yet?
  if (view == View::Code && !job && millis() - lastCheckMs >= CHECK_MS) {
    const Plex::Link l = link;
    start(Kind::Check, "", [l](Job& j) { j.state = Plex::checkLink(l, j.error); });
  }
  // The queue changed (a download finished, started, failed), or one of this list's runs: redraw.
  if (view == View::Tracks) {
    if (AbsQueue::changeCounter() != renderedQueue) {
      renderedQueue = AbsQueue::changeCounter();
      checkCard();
      updateRequired = true;
    } else if (MusicDownload::status().active && millis() - lastProgressMs >= PROGRESS_MS) {
      lastProgressMs = millis();
      updateRequired = true;
    }
  }
  if (SubPage::closeInput(renderer, mappedInput, [this] { back(); })) return;
  if (mappedInput.hasTouch() && (!job || jobKind == Kind::Check)) {
    float nx = 0.0f;
    float ny = 0.0f;
    if (mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      const int x = static_cast<int>(nx * renderer.getScreenWidth());
      const int y = static_cast<int>(ny * renderer.getScreenHeight());
      for (const Target& t : targets) {
        if (x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h) {
          run(t.action, t.index);
          break;
        }
      }
    }
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) run(Action::PageUp, 0);
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    const int count = view == View::Tracks         ? static_cast<int>(tracks.size())
                      : view == View::ArtistAlbums ? static_cast<int>(artistAlbums.size())
                      : view == View::Device       ? static_cast<int>(deviceAlbums.size())
                                                   : static_cast<int>(items.size());
    if (firstRow + rowsShown < count) run(Action::PageDown, 0);
  }
  if (updateRequired) {
    updateRequired = false;
    render();
  }
}

void PlexActivity::button(const int x, const int y, const int w, const int h, const char* label, const Action action,
                          const int index, const bool filled) {
  if (filled) {
    renderer.rectangle.fill(x, y, w, h, true, true);
  } else {
    renderer.rectangle.render(x, y, w, h, true, true);
  }
  const int font = systemFontId();
  const std::string text = renderer.text.truncate(font, label, w - 16);
  renderer.text.render(font, x + (w - renderer.text.getWidth(font, text.c_str())) / 2,
                       y + (h - renderer.text.getLineHeight(font)) / 2, text.c_str(), !filled);
  targets.push_back({x, y, w, h, action, index});
}

int PlexActivity::rows(const int y, const int count, const std::function<void(int, int)>& draw, const Action action) {
  const int width = renderer.getScreenWidth();
  const int pagerTop = renderer.getScreenHeight() - MARGIN - BUTTON_HEIGHT;
  rowsShown = std::max(1, (pagerTop - GAP - y) / ROW_HEIGHT);
  if (firstRow >= count) firstRow = std::max(0, count - 1) / rowsShown * rowsShown;
  for (int i = firstRow; i < count && i < firstRow + rowsShown; ++i) {
    const int rowY = y + (i - firstRow) * ROW_HEIGHT;
    draw(i, rowY);
    renderer.line.render(0, rowY + ROW_HEIGHT - 1, width, rowY + ROW_HEIGHT - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, rowY, width, ROW_HEIGHT, action, i});
  }
  return pagerTop;
}

void PlexActivity::renderHome(int y) {
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int small = systemFontIdForPointSize(10);
  const int label = systemFontIdForPointSize(10);
  const auto section = [&](const std::string& text) {
    renderer.text.render(label, MARGIN, y, text.c_str(), true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(label) + 4;
  };
  const auto row = [&](const std::string& title, const std::string& subtitle, const Action action, const int index) {
    const int titleY = subtitle.empty() ? y + (HOME_ROW - renderer.text.getLineHeight(font)) / 2 : y + 8;
    renderer.text.render(font, MARGIN, titleY, renderer.text.truncate(font, title.c_str(), inner).c_str(), true,
                         EpdFontFamily::BOLD);
    if (!subtitle.empty()) {
      renderer.text.render(small, MARGIN, y + 12 + renderer.text.getLineHeight(font),
                           renderer.text.truncate(small, subtitle.c_str(), inner).c_str());
    }
    renderer.line.render(0, y + HOME_ROW - 1, width, y + HOME_ROW - 1, true, LineRender::Style::Dotted);
    targets.push_back({0, y, width, HOME_ROW, action, index});
    y += HOME_ROW;
  };

  if (!recentList.empty()) {
    section("Recently played");
    for (int i = 0; i < static_cast<int>(recentList.size()) && i < RECENT_SHOWN; ++i) {
      const MusicLibrary::Recent& r = recentList[i];
      const char* where = r.kind == MusicLibrary::Recent::Kind::Device ? "On this device" : "Plex";
      row(r.title, r.subtitle.empty() ? where : r.subtitle + " · " + where, Action::Recent, i);
    }
    y += GAP;
  }

  section("On this device");
  const std::string count = deviceAlbums.empty() ? "Downloads, or your own MP3s in /music"
                                                 : std::to_string(deviceAlbums.size()) +
                                                       (deviceAlbums.size() == 1 ? " album" : " albums") + " in /music";
  row("Albums on the card", count, Action::DeviceList, 0);
  const size_t queued = AbsQueue::entries().size();
  if (queued) row("Downloads", std::to_string(queued) + " in the queue (with audiobooks)", Action::ShowDownloads, 0);
  y += GAP;

  const std::string plexTitle = Plex::hasServer() ? "Plex · " + Plex::serverName() : "Plex";
  section(plexTitle);
  if (!Plex::signedIn()) {
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Sign in to Plex", Action::SignIn, 0, true);
    y += BUTTON_HEIGHT + GAP;
    renderer.text.render(small, MARGIN, y, "You get a code to enter at plex.tv/link.");
  } else if (!Plex::hasServer()) {
    button(MARGIN, y, inner, BUTTON_HEIGHT, "Look for the server again", Action::FindServer, 0, true);
  } else {
    static const char* const kLabels[] = {"Albums", "Artists", "Playlists"};
    for (int i = 0; i < 3; ++i) row(kLabels[i], "", Action::Browse, i);
    row(Plex::dataSaver() ? "Data saver: on" : "Data saver: off",
        Plex::dataSaver() ? "Streams about 100 kbit/s: nothing lost at this reader's 16 kHz"
                          : "Original files (FLAC is still converted); needs a fast connection",
        Action::ToggleDataSaver, 0);
  }

  const int bottom = renderer.getScreenHeight() - MARGIN - BUTTON_HEIGHT;
  const int half = (inner - GAP) / 2;
  if (AudioPlayer::view().open) button(MARGIN, bottom, half, BUTTON_HEIGHT, "Now Playing", Action::NowPlaying);
  if (Plex::signedIn()) button(MARGIN + half + GAP, bottom, half, BUTTON_HEIGHT, "Sign out of Plex", Action::SignOut);
}

void PlexActivity::render() {
  targets.clear();
  renderer.clearScreen();
  const int width = renderer.getScreenWidth();
  const int inner = width - 2 * MARGIN;
  const int font = systemFontId();
  const int small = systemFontIdForPointSize(10);
  const int bold12 = systemFontIdForPointSize(12);
  const char* title = view == View::Tracks         ? (collectionIsPlaylist ? "Playlist" : "Album")
                      : view == View::ArtistAlbums ? "Artist"
                      : view == View::Device       ? "On this device"
                      : view == View::List         ? (browse == Plex::Browse::Albums    ? "Albums"
                                                      : browse == Plex::Browse::Artists ? "Artists"
                                                                                        : "Playlists")
                                                   : "Music";
  int y = SubPage::header(renderer, title) + 16;
  if (job && jobKind != Kind::Check) {
    renderer.text.render(font, MARGIN, y, busyText.c_str(), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }
  if (!message.empty()) {
    renderer.text.render(bold12, MARGIN, y, renderer.text.truncate(bold12, message.c_str(), inner).c_str(), true,
                         EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(bold12) + GAP;
  }
  const auto pagers = [&](const int pagerTop, const int count, const bool more) {
    const int w = (inner - 2 * GAP) / 3;
    if (firstRow > 0) button(MARGIN, pagerTop, w, BUTTON_HEIGHT, "Previous", Action::PageUp);
    if (firstRow + rowsShown < count) {
      button(MARGIN + w + GAP, pagerTop, w, BUTTON_HEIGHT, "Next", Action::PageDown);
    } else if (more) {
      button(MARGIN + w + GAP, pagerTop, w, BUTTON_HEIGHT, "More", Action::More);
    }
  };

  switch (view) {
    case View::Home:
      renderHome(y);
      break;
    case View::Code: {
      renderer.text.render(font, MARGIN, y, "On your phone or computer, go to", true);
      y += renderer.text.getLineHeight(font) + 4;
      renderer.text.render(systemFontIdForPointSize(18), MARGIN, y, "plex.tv/link", true, EpdFontFamily::BOLD);
      y += renderer.text.getLineHeight(systemFontIdForPointSize(18)) + 2 * GAP;
      renderer.text.render(font, MARGIN, y, "and enter this code:", true);
      y += renderer.text.getLineHeight(font) + 2 * GAP;
      const int big = systemFontIdForPointSize(18);
      int x = MARGIN;
      for (const char c : link.code) {
        const char glyph[2] = {c, '\0'};
        renderer.text.render(big, x, y, glyph, true, EpdFontFamily::BOLD);
        x += renderer.text.getWidth(big, glyph) + 24;
      }
      y += renderer.text.getLineHeight(big) + 3 * GAP;
      renderer.text.render(small, MARGIN, y, "This screen moves on by itself once it is entered (15 minutes).");
      break;
    }
    case View::List:
    case View::ArtistAlbums: {
      const bool artistView = view == View::ArtistAlbums;
      if (artistView) {
        renderer.text.render(bold12, MARGIN, y, renderer.text.truncate(bold12, artistTitle.c_str(), inner).c_str(),
                             true, EpdFontFamily::BOLD);
        y += renderer.text.getLineHeight(bold12) + 6;
      }
      if (!artistView) {
        // The search bar: the search shown in it, and Clear beside it once there is one.
        const int clearW = query.empty() ? 0 : 140;
        const int barW = inner - (clearW ? clearW + GAP : 0);
        renderer.rectangle.render(MARGIN, y, barW, SEARCH_HEIGHT, true, true);
        const std::string shown = query.empty() ? std::string(browse == Plex::Browse::Albums    ? "Search albums"
                                                              : browse == Plex::Browse::Artists ? "Search artists"
                                                                                                : "Search playlists")
                                                : query;
        renderer.text.render(font, MARGIN + 16, y + (SEARCH_HEIGHT - renderer.text.getLineHeight(font)) / 2,
                             renderer.text.truncate(font, shown.c_str(), barW - 32).c_str(), true,
                             query.empty() ? EpdFontFamily::ITALIC : EpdFontFamily::BOLD);
        targets.push_back({MARGIN, y, barW, SEARCH_HEIGHT, Action::Search, 0});
        if (clearW) button(MARGIN + barW + GAP, y, clearW, SEARCH_HEIGHT, "Clear", Action::ClearSearch);
        y += SEARCH_HEIGHT + 6;
        // How many, so a search says what it found.
        const std::string found =
            query.empty() ? std::to_string(itemsTotal) + " in all, A to Z" : std::to_string(itemsTotal) + " found";
        renderer.text.render(small, MARGIN, y, found.c_str());
        y += renderer.text.getLineHeight(small) + 4;
      }
      const std::vector<Plex::Item>& list = artistView ? artistAlbums : items;
      const int count = static_cast<int>(list.size());
      const int pagerTop = rows(
          y, count,
          [&](const int i, const int rowY) {
            const Plex::Item& item = list[i];
            renderer.text.render(font, MARGIN, rowY + 10,
                                 renderer.text.truncate(font, item.title.c_str(), inner).c_str(), true,
                                 EpdFontFamily::BOLD);
            if (!item.subtitle.empty()) {
              renderer.text.render(small, MARGIN, rowY + 16 + renderer.text.getLineHeight(font),
                                   renderer.text.truncate(small, item.subtitle.c_str(), inner).c_str());
            }
          },
          Action::Open);
      pagers(pagerTop, count, !artistView && count < itemsTotal);
      break;
    }
    case View::Device: {
      const int count = static_cast<int>(deviceAlbums.size());
      if (count == 0) {
        renderer.text.render(font, MARGIN, y, "No albums in /music yet.", true, EpdFontFamily::BOLD);
        y += renderer.text.getLineHeight(font) + GAP;
        renderer.text.render(small, MARGIN, y, "Download one from Plex (an album's Download button), or copy");
        y += renderer.text.getLineHeight(small) + 2;
        renderer.text.render(small, MARGIN, y, "folders of MP3 or M4A files into /music on the card.");
        break;
      }
      const int pagerTop = rows(
          y, count,
          [&](const int i, const int rowY) {
            const MusicLibrary::Album& a = deviceAlbums[i];
            renderer.text.render(font, MARGIN, rowY + 10, renderer.text.truncate(font, a.title.c_str(), inner).c_str(),
                                 true, EpdFontFamily::BOLD);
            if (!a.artist.empty()) {
              renderer.text.render(small, MARGIN, rowY + 16 + renderer.text.getLineHeight(font),
                                   renderer.text.truncate(small, a.artist.c_str(), inner).c_str());
            }
          },
          Action::PlayDevice);
      pagers(pagerTop, count, false);
      break;
    }
    case View::Tracks: {
      renderer.text.render(bold12, MARGIN, y, renderer.text.truncate(bold12, collection.title.c_str(), inner).c_str(),
                           true, EpdFontFamily::BOLD);
      y += renderer.text.getLineHeight(bold12) + 6;
      // Play, and the download: queue it, its place in the queue, or that it is on the card.
      const int half = (inner - GAP) / 2;
      button(MARGIN, y, half, BUTTON_HEIGHT, onCard ? "Play (on device)" : "Play", Action::PlayAll, 0, true);
      {
        const int x = MARGIN + half + GAP;
        const std::string id = std::string(collectionIsPlaylist ? "plex:playlist:" : "plex:album:") + collection.key;
        std::string text;
        for (const AbsQueue::Entry& e : AbsQueue::entries()) {
          if (e.itemId != id) continue;
          switch (e.state) {
            case AbsQueue::State::Downloading: {
              const AbsQueue::Progress p = AbsQueue::progress(id);
              text = "Downloading " +
                     std::to_string(p.known && p.totalBytes ? static_cast<int>(p.doneBytes * 100 / p.totalBytes) : 0) +
                     "%";
              break;
            }
            case AbsQueue::State::Failed:
              text = "Download failed";
              break;
            case AbsQueue::State::Paused:
              text = "Download paused";
              break;
            default:
              text = "Queued";
              break;
          }
        }
        lastProgressMs = millis();
        if (!text.empty()) {
          button(x, y, half, BUTTON_HEIGHT, text.c_str(), Action::ShowDownloads);  // the queue, to manage it
        } else if (onCard) {
          renderer.rectangle.render(x, y, half, BUTTON_HEIGHT, true, true);
          const char* label = "On this device";
          renderer.text.render(font, x + (half - renderer.text.getWidth(font, label)) / 2,
                               y + (BUTTON_HEIGHT - renderer.text.getLineHeight(font)) / 2, label);
        } else {
          button(x, y, half, BUTTON_HEIGHT, "Download", Action::Download);
        }
      }
      y += BUTTON_HEIGHT + GAP;
      const int count = static_cast<int>(tracks.size());
      const int pagerTop = rows(
          y, count,
          [&](const int i, const int rowY) {
            const Plex::Track& t = tracks[i];
            const std::string name = std::to_string(i + 1) + ". " + t.title;
            const std::string length = minutes(t.durationMs);
            const int lengthW = renderer.text.getWidth(small, length.c_str());
            const int textW = inner - ARROW_W - GAP;  // the download arrow on the right
            renderer.text.render(font, MARGIN, rowY + 10,
                                 renderer.text.truncate(font, name.c_str(), textW - lengthW - GAP).c_str(), true,
                                 t.playable() ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
            renderer.text.render(small, MARGIN + textW - lengthW, rowY + 14, length.c_str());
            std::string under = collectionIsPlaylist ? t.artist + " · " + t.album : t.artist;
            if (!t.playable()) under = "No file on the server";
            const bool have = std::find(keysOnCard.begin(), keysOnCard.end(), t.key) != keysOnCard.end();
            if (have) under = "On this device" + (under.empty() ? "" : " · " + under);
            renderer.text.render(small, MARGIN, rowY + 16 + renderer.text.getLineHeight(font),
                                 renderer.text.truncate(small, under.c_str(), textW).c_str());
            if (t.playable() && !have) {
              // A solid download arrow (thin lines all but vanish on the panel): a thick stem, a
              // filled head pointing down, and the bar it lands on.
              const int cx = width - MARGIN - ARROW_W / 2;
              const int top = rowY + ROW_HEIGHT / 2 - 22;
              renderer.rectangle.fill(cx - 4, top, 9, 18, true);  // stem
              for (int row = 0; row < 14; ++row) {                // head: 29 px wide, narrowing to a point
                const int half = 14 - row;
                renderer.rectangle.fill(cx - half, top + 18 + row, 2 * half + 1, 1, true);
              }
              renderer.rectangle.fill(cx - 16, top + 37, 33, 6, true);  // the bar
              arrows.push_back(
                  {width - MARGIN - ARROW_W, rowY, ARROW_W + MARGIN, ROW_HEIGHT, Action::DownloadTrack, i});
            }
          },
          Action::PlayTrack);
      // The arrows go first: a tap on one downloads the track rather than playing it.
      targets.insert(targets.begin(), arrows.begin(), arrows.end());
      arrows.clear();
      pagers(pagerTop, count, false);
      break;
    }
  }
  renderer.displayBuffer();
}

#endif  // INX_HAS_AUDIO_MODULE
