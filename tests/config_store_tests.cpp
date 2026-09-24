#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "config_store.h"

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #expression);                                               \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {

void check_round_trip() {
  const std::string path = "teamspeak_rnoise_config_test.ini";
  const std::string temporary_path = path + ".tmp";
  std::remove(path.c_str());
  std::remove(temporary_path.c_str());

  teamspeak_rnoise::ConfigStore store;
  teamspeak_rnoise::PluginConfig unused;
  CHECK(!store.load(&unused));
  store.set_path(path);

  teamspeak_rnoise::PluginConfig expected;
  expected.settings.enabled = false;
  expected.settings.capture_enabled = true;
  expected.settings.playback_enabled = false;
  expected.settings.suppression_mode =
      teamspeak_rnoise::SuppressionMode::Strong;
  expected.routing.mode = teamspeak_rnoise::PlaybackListMode::Whitelist;
  expected.routing.blacklist_uids.insert("uid/with=punctuation+");
  expected.routing.whitelist_uids.insert("offline uid with spaces");
  CHECK(store.save(expected));

  teamspeak_rnoise::PluginConfig loaded;
  CHECK(store.load(&loaded));
  CHECK(loaded.settings.enabled == expected.settings.enabled);
  CHECK(loaded.settings.capture_enabled == expected.settings.capture_enabled);
  CHECK(loaded.settings.playback_enabled == expected.settings.playback_enabled);
  CHECK(loaded.settings.suppression_mode == expected.settings.suppression_mode);
  CHECK(loaded.routing.mode == expected.routing.mode);
  CHECK(loaded.routing.blacklist_uids == expected.routing.blacklist_uids);
  CHECK(loaded.routing.whitelist_uids == expected.routing.whitelist_uids);
  CHECK(std::ifstream(temporary_path).good() == false);

  std::remove(path.c_str());
}

void check_corrupt_file_does_not_replace_output() {
  const std::string path = "teamspeak_rnoise_corrupt_config_test.ini";
  {
    std::ofstream output(path, std::ios::trunc);
    output << "version=1\nenabled=perhaps\n";
  }

  teamspeak_rnoise::ConfigStore store;
  store.set_path(path);
  teamspeak_rnoise::PluginConfig config;
  config.settings.enabled = false;
  config.routing.mode = teamspeak_rnoise::PlaybackListMode::Whitelist;
  CHECK(!store.load(&config));
  CHECK(!config.settings.enabled);
  CHECK(config.routing.mode == teamspeak_rnoise::PlaybackListMode::Whitelist);
  std::remove(path.c_str());
}

void check_legacy_config_defaults_to_standard() {
  const std::string path = "teamspeak_rnoise_legacy_config_test.ini";
  {
    std::ofstream output(path, std::ios::trunc);
    output << "version=1\n"
              "enabled=1\n"
              "capture_enabled=1\n"
              "playback_enabled=1\n"
              "mode=blacklist\n";
  }

  teamspeak_rnoise::ConfigStore store;
  store.set_path(path);
  teamspeak_rnoise::PluginConfig config;
  config.settings.suppression_mode = teamspeak_rnoise::SuppressionMode::Strong;
  CHECK(store.load(&config));
  CHECK(config.settings.suppression_mode ==
        teamspeak_rnoise::SuppressionMode::Standard);
  std::remove(path.c_str());
}

void check_path_joining() {
  const std::string joined =
      teamspeak_rnoise::join_config_path("config", "settings.ini");
  CHECK(joined == "config\\settings.ini" || joined == "config/settings.ini");
  CHECK(teamspeak_rnoise::join_config_path({}, "settings.ini").empty());
}

} // namespace

int main() {
  check_round_trip();
  check_corrupt_file_does_not_replace_output();
  check_legacy_config_defaults_to_standard();
  check_path_joining();
  return 0;
}
