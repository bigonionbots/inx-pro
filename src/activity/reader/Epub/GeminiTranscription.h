#pragma once

#include <string>

namespace GeminiTranscription {

struct Result {
  bool finished = false;
  bool success = false;
  std::string transcript;
  std::string error;
};

struct Settings {
  std::string provider = "gemini";
  std::string server;
  std::string model = "gemma4:e2b";
};

bool loadSettings(Settings& settings);
bool validSettings(const Settings& settings);
bool saveSettings(const Settings& settings);
bool start(const std::string& wavPath);
Result poll();
bool configured();
bool saveApiKey(const std::string& apiKey);
bool clearApiKey();
std::string apiKeyLast4();

}
