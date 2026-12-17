#pragma once

/**
 * @file PlexActivity.h
 * @brief Apps -> Music: what was played lately, the albums on the card (/music), and a Plex
 *        server's albums, artists and playlists (sign-in with a link code), played on the
 *        audiobook player. A Plex album can be downloaded to the card.
 */

#include "activity/Activity.h"

#if INX_HAS_AUDIO_MODULE

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "plex/MusicLibrary.h"
#include "plex/PlexClient.h"

class PlexActivity final : public Activity {
 public:
  PlexActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onClose,
               std::function<void()> onPlaying, std::function<void()> onDownloads)
      : Activity("Music", renderer, mappedInput),
        onClose(std::move(onClose)),
        onPlaying(std::move(onPlaying)),
        onDownloads(std::move(onDownloads)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return job != nullptr || view == View::Code; }

  /** Network work on AbsWorker: its own references, so leaving the screen while it runs is safe. */
  struct Job;

 private:
  enum class View : uint8_t { Home, Code, List, ArtistAlbums, Tracks, Device };
  enum class Action : uint8_t {
    SignIn,
    FindServer,
    SignOut,
    Browse,  ///< index: Albums, Artists, Playlists
    Open,    ///< index into the list shown
    PlayAll,
    PlayTrack,  ///< index into tracks
    PageUp,
    PageDown,
    More,
    NowPlaying,
    Recent,         ///< index into recentList
    DeviceList,     ///< the albums on the card
    PlayDevice,     ///< index into deviceAlbums
    Download,       ///< the album or playlist shown, into the download queue
    DownloadTrack,  ///< index into tracks
    ShowDownloads,  ///< the download queue
    Search,         ///< the list's search bar: the keyboard
    ClearSearch,
    ToggleDataSaver,
  };
  enum class Kind : uint8_t { Link, Check, Server, List, Albums, Tracks };
  struct Target {
    int x, y, w, h;
    Action action;
    int index;
  };

  const std::function<void()> onClose;
  const std::function<void()> onPlaying;    ///< to Now Playing, once a track plays
  const std::function<void()> onDownloads;  ///< the download queue (shared with audiobooks)
  View view = View::Home;
  std::vector<Target> targets;
  bool updateRequired = true;
  std::string message;

  // What is shown.
  Plex::Link link;
  unsigned long lastCheckMs = 0;
  std::vector<MusicLibrary::Recent> recentList;
  std::vector<MusicLibrary::Album> deviceAlbums;
  Plex::Browse browse = Plex::Browse::Albums;
  std::vector<Plex::Item> items;  ///< the List (albums, artists, playlists)
  std::string query;              ///< the List's search ("": all, A to Z)
  std::unique_ptr<Activity> keyboard;
  bool keyboardDone = false;
  std::string keyboardText;
  int itemsTotal = 0;
  std::vector<Plex::Item> artistAlbums;
  std::string artistTitle;
  Plex::Item collection;  ///< the album or playlist whose tracks are shown
  bool collectionIsPlaylist = false;
  std::vector<Plex::Track> tracks;
  std::string cover;                    ///< its picture on the card, "" when none
  std::string localFolder;              ///< where the album is (or would go) on the card
  bool onCard = false;                  ///< downloaded whole: it plays from the card
  std::vector<std::string> keysOnCard;  ///< its tracks on the card (downloaded one by one, or all)
  std::vector<Target> arrows;           ///< the track rows' download arrows, while drawing
  uint32_t renderedQueue = 0;
  View tracksFrom = View::List;
  int firstRow = 0;
  int rowsShown = 1;
  unsigned long lastProgressMs = 0;

  std::shared_ptr<Job> job;
  Kind jobKind = Kind::List;
  std::string busyText;
  std::shared_ptr<void> wifiHold;  ///< Wi-Fi stays up while the screen is open (AbsWifi::Use)

  void start(Kind kind, const std::string& text, std::function<void(Job&)> work);
  void take();
  void run(Action action, int index);
  void back();
  void loadList();
  void openTracks(const Plex::Item& item, bool playlist, View from);
  std::string albumArtist() const;
  void checkCard();
  void render();
  void renderHome(int y);
  void button(int x, int y, int w, int h, const char* label, Action action, int index = 0, bool filled = false);
  int rows(int y, int count, const std::function<void(int index, int rowY)>& draw, Action action);
};

#endif  // INX_HAS_AUDIO_MODULE
