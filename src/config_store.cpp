#include "config_store.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace teamspeak_rnoise {
namespace {

constexpr int kConfigVersion = 1;

char hex_digit(unsigned int value) noexcept {
  return static_cast<char>(value < 10U ? '0' + value : 'A' + (value - 10U));
}

std::string hex_encode(std::string_view value) {
  std::string encoded;
  encoded.reserve(value.size() * 2U);
  for (const char raw_character : value) {
    const auto character = static_cast<unsigned char>(raw_character);
    encoded.push_back(hex_digit(character >> 4U));
    encoded.push_back(hex_digit(character & 0x0FU));
  }
  return encoded;
}

int hex_value(char character) noexcept {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  return -1;
}

bool hex_decode(std::string_view encoded, std::string *decoded) {
  if (decoded == nullptr || encoded.empty() || encoded.size() % 2U != 0U) {
    return false;
  }

  std::string value;
  value.reserve(encoded.size() / 2U);
  for (std::size_t index = 0; index < encoded.size(); index += 2U) {
    const int high = hex_value(encoded[index]);
    const int low = hex_value(encoded[index + 1U]);
    if (high < 0 || low < 0) {
      return false;
    }
    value.push_back(static_cast<char>((high << 4U) | low));
  }
  if (value.empty()) {
    return false;
  }
  *decoded = std::move(value);
  return true;
}

bool parse_boolean(std::string_view value, bool *result) noexcept {
  if (result == nullptr) {
    return false;
  }
  if (value == "1") {
    *result = true;
    return true;
  }
  if (value == "0") {
    *result = false;
    return true;
  }
  return false;
}

bool replace_file(const std::string &temporary_path,
                  const std::string &final_path) noexcept {
#if defined(_WIN32)
  return MoveFileExA(temporary_path.c_str(), final_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
         FALSE;
#else
  return std::rename(temporary_path.c_str(), final_path.c_str()) == 0;
#endif
}

bool load_file(const std::string &path, PluginConfig *config) {
  if (config == nullptr) {
    return false;
  }

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return false;
  }

  PluginConfig parsed;
  bool found_version = false;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty() || line.front() == '#') {
      continue;
    }

    const std::size_t separator = line.find('=');
    if (separator == std::string::npos) {
      return false;
    }
    const std::string_view key(line.data(), separator);
    const std::string_view value(line.data() + separator + 1U,
                                 line.size() - separator - 1U);
    if (key == "version") {
      if (value != "1") {
        return false;
      }
      found_version = true;
    } else if (key == "enabled") {
      if (!parse_boolean(value, &parsed.settings.enabled)) {
        return false;
      }
    } else if (key == "capture_enabled") {
      if (!parse_boolean(value, &parsed.settings.capture_enabled)) {
        return false;
      }
    } else if (key == "playback_enabled") {
      if (!parse_boolean(value, &parsed.settings.playback_enabled)) {
        return false;
      }
    } else if (key == "suppression_mode") {
      if (!parse_suppression_mode(value, &parsed.settings.suppression_mode)) {
        return false;
      }
    } else if (key == "mode") {
      if (value == "blacklist") {
        parsed.routing.mode = PlaybackListMode::Blacklist;
      } else if (value == "whitelist") {
        parsed.routing.mode = PlaybackListMode::Whitelist;
      } else {
        return false;
      }
    } else if (key == "blacklist_uid" || key == "whitelist_uid") {
      std::string uid;
      if (!hex_decode(value, &uid)) {
        return false;
      }
      auto &target = key == "blacklist_uid" ? parsed.routing.blacklist_uids
                                            : parsed.routing.whitelist_uids;
      target.insert(std::move(uid));
    }
    // Unknown fields are ignored so a newer writer can remain backward
    // compatible while the schema version is unchanged.
  }

  if (!input.eof() || !found_version) {
    return false;
  }
  *config = std::move(parsed);
  return true;
}

bool save_file(const std::string &path, const PluginConfig &config) {
  const std::string temporary_path = path + ".tmp";
  {
    std::ofstream output(temporary_path, std::ios::binary | std::ios::trunc);
    if (!output) {
      return false;
    }
    output << "# TS3 EasyDeNoise configuration\n";
    output << "version=" << kConfigVersion << '\n';
    output << "enabled=" << (config.settings.enabled ? 1 : 0) << '\n';
    output << "capture_enabled=" << (config.settings.capture_enabled ? 1 : 0)
           << '\n';
    output << "playback_enabled=" << (config.settings.playback_enabled ? 1 : 0)
           << '\n';
    output << "suppression_mode="
           << suppression_mode_name(config.settings.suppression_mode) << '\n';
    output << "mode="
           << (config.routing.mode == PlaybackListMode::Blacklist ? "blacklist"
                                                                  : "whitelist")
           << '\n';
    std::vector<std::string> blacklist(config.routing.blacklist_uids.begin(),
                                       config.routing.blacklist_uids.end());
    std::vector<std::string> whitelist(config.routing.whitelist_uids.begin(),
                                       config.routing.whitelist_uids.end());
    std::sort(blacklist.begin(), blacklist.end());
    std::sort(whitelist.begin(), whitelist.end());
    for (const auto &uid : blacklist) {
      output << "blacklist_uid=" << hex_encode(uid) << '\n';
    }
    for (const auto &uid : whitelist) {
      output << "whitelist_uid=" << hex_encode(uid) << '\n';
    }
    output.flush();
    if (!output) {
      output.close();
      std::remove(temporary_path.c_str());
      return false;
    }
  }

  if (!replace_file(temporary_path, path)) {
    std::remove(temporary_path.c_str());
    return false;
  }
  return true;
}

} // namespace

void ConfigStore::set_path(std::string path) noexcept {
  try {
    std::lock_guard<std::mutex> lock(mutex_);
    path_ = std::move(path);
  } catch (...) {
    // A missing path leaves persistence disabled without affecting audio.
  }
}

bool ConfigStore::configured() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return !path_.empty();
}

bool ConfigStore::load(PluginConfig *config) const noexcept {
  try {
    std::lock_guard<std::mutex> lock(mutex_);
    return !path_.empty() && load_file(path_, config);
  } catch (...) {
    return false;
  }
}

bool ConfigStore::save(const PluginConfig &config) const noexcept {
  try {
    std::lock_guard<std::mutex> lock(mutex_);
    return !path_.empty() && save_file(path_, config);
  } catch (...) {
    return false;
  }
}

std::string join_config_path(std::string directory, std::string_view filename) {
  if (directory.empty()) {
    return {};
  }
  const char last = directory.back();
  if (last != '/' && last != '\\') {
#if defined(_WIN32)
    directory.push_back('\\');
#else
    directory.push_back('/');
#endif
  }
  directory.append(filename.data(), filename.size());
  return directory;
}

} // namespace teamspeak_rnoise
