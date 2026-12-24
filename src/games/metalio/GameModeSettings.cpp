/**
 * @file GameModeSettings.cpp
 * @brief Definitions for GameModeSettings (see the header).
 */

#include "GameModeSettings.h"

#if INX_HAS_GAMES && FREEINK_DEVICE_METALIO_EINK4_PLUS

#include <Arduino.h>
#include <SDCardManager.h>
#include <inx_gamepad.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace GameModeSettings {

namespace {

constexpr const char* kPath = "/.system/gamemode.txt";

bool gLandscape = false;
bool gListView = false;
Sound gSound = Sound::Speaker;
int gVolume = 60;
std::vector<Pad> gPads;

bool parseAddress(const char* text, uint8_t out[6]) {
  unsigned b[6];
  if (std::sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
  for (int i = 0; i < 6; ++i) out[i] = static_cast<uint8_t>(b[i]);
  return true;
}

void parseLine(char* line) {
  size_t length = std::strlen(line);
  while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = 0;
  if (std::strncmp(line, "orientation=", 12) == 0) {
    gLandscape = std::strcmp(line + 12, "landscape") == 0;
  } else if (std::strncmp(line, "view=", 5) == 0) {
    gListView = std::strcmp(line + 5, "list") == 0;
  } else if (std::strncmp(line, "sound=", 6) == 0) {
    gSound = std::strcmp(line + 6, "off") == 0          ? Sound::Off
             : std::strcmp(line + 6, "headphones") == 0 ? Sound::Headphones
                                                        : Sound::Speaker;
  } else if (std::strncmp(line, "volume=", 7) == 0) {
    gVolume = std::max(0, std::min(100, std::atoi(line + 7)));
  } else if (std::strncmp(line, "pad=", 4) == 0 && gPads.size() < INX_PAD_MAX_ALLOWED) {
    Pad pad;
    if (!parseAddress(line + 4, pad.address)) return;
    const char* name = line + 4 + 17;
    pad.name = *name == ' ' ? name + 1 : "";
    gPads.push_back(pad);
  }
}

}  // namespace

void load() {
  gLandscape = false;
  gListView = false;
  gSound = Sound::Speaker;
  gVolume = 60;
  gPads.clear();
  FsFile file = SdMan.open(kPath, O_RDONLY);
  if (!file) return;
  char line[128];
  while (file.fgets(line, sizeof(line)) > 0) parseLine(line);
  file.close();
}

bool save() {
  SdMan.mkdir("/.system");
  FsFile file = SdMan.open(kPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!file) return false;
  std::string text = std::string("orientation=") + (gLandscape ? "landscape" : "portrait") + "\n";
  text += std::string("view=") + (gListView ? "list" : "grid") + "\n";
  text += std::string("sound=") +
          (gSound == Sound::Off          ? "off"
           : gSound == Sound::Headphones ? "headphones"
                                         : "speaker") +
          "\n";
  text += "volume=" + std::to_string(gVolume) + "\n";
  for (const Pad& pad : gPads) text += "pad=" + addressText(pad.address) + " " + pad.name + "\n";
  const bool ok = file.write(reinterpret_cast<const uint8_t*>(text.data()), text.size()) == text.size();
  file.close();
  return ok;
}

bool startLandscape() { return gLandscape; }
void setStartLandscape(const bool landscape) { gLandscape = landscape; }

bool listView() { return gListView; }

Sound sound() { return gSound; }
void setSound(const Sound sound) { gSound = sound; }
int volume() { return gVolume; }
void setVolume(const int percent) { gVolume = std::max(0, std::min(100, percent)); }
void setListView(const bool list) { gListView = list; }

const std::vector<Pad>& pads() { return gPads; }

bool addPad(const uint8_t address[6], const char* name) {
  for (Pad& pad : gPads) {
    if (std::memcmp(pad.address, address, 6) != 0) continue;
    if (name && name[0]) pad.name = name;
    return true;
  }
  if (gPads.size() >= INX_PAD_MAX_ALLOWED) return false;
  Pad pad;
  std::memcpy(pad.address, address, 6);
  pad.name = name ? name : "";
  gPads.push_back(pad);
  return true;
}

void removePad(const size_t index) {
  if (index < gPads.size()) gPads.erase(gPads.begin() + static_cast<long>(index));
}

bool hasPad(const uint8_t address[6]) {
  for (const Pad& pad : gPads) {
    if (std::memcmp(pad.address, address, 6) == 0) return true;
  }
  return false;
}

void applyToGamepad() {
  uint8_t addresses[INX_PAD_MAX_ALLOWED][6];
  size_t count = 0;
  for (; count < gPads.size() && count < INX_PAD_MAX_ALLOWED; ++count) {
    std::memcpy(addresses[count], gPads[count].address, 6);
  }
  inx_gamepad_set_allowed(addresses, count);
}

std::string addressText(const uint8_t address[6]) {
  char text[18];
  std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", address[0], address[1], address[2], address[3],
                address[4], address[5]);
  return text;
}

}  // namespace GameModeSettings

#endif
