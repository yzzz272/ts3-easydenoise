#pragma once

#include <mutex>
#include <string>
#include <string_view>

#include "audio_processor.h"
#include "playback_router.h"

namespace teamspeak_rnoise {

struct PluginConfig {
  Settings settings;
  PlaybackRoutingSnapshot routing;
};

// Owns the on-disk configuration path and serializes reads/writes so UI and
// TeamSpeak callback threads cannot replace the file concurrently.
class ConfigStore {
public:
  void set_path(std::string path) noexcept;
  bool configured() const noexcept;
  bool load(PluginConfig *config) const noexcept;
  bool save(const PluginConfig &config) const noexcept;

private:
  mutable std::mutex mutex_;
  std::string path_;
};

std::string join_config_path(std::string directory, std::string_view filename);

} // namespace teamspeak_rnoise
