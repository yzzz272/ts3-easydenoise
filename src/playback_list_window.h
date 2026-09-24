#pragma once

#include <memory>

#include "audio_processor.h"
#include "playback_router.h"
#include "ts3_functions.h"

namespace teamspeak_rnoise {

namespace playback_list_ui {
inline constexpr int kVisibleClients = 101;
inline constexpr int kActiveList = 102;
inline constexpr int kSearch = 103;
inline constexpr int kAdd = 201;
inline constexpr int kRemove = 202;
inline constexpr int kClear = 203;
inline constexpr int kRefresh = 204;
inline constexpr int kClose = 205;
inline constexpr int kModeBlacklist = 206;
inline constexpr int kModeWhitelist = 207;
inline constexpr int kStrengthNatural = 208;
inline constexpr int kStrengthStandard = 209;
inline constexpr int kStrengthStrong = 210;
inline constexpr int kCaptureEnabled = 211;
inline constexpr int kPlaybackEnabled = 212;
inline constexpr int kStatus = 301;
inline constexpr int kActiveGroup = 302;
inline constexpr int kTitle = 303;
inline constexpr int kDescription = 304;
inline constexpr int kAvailableGroup = 305;
inline constexpr int kModeHint = 306;
inline constexpr int kModeLabel = 307;
inline constexpr int kSearchLabel = 308;
inline constexpr int kStrengthLabel = 309;
inline constexpr int kStrengthHint = 310;
inline constexpr int kProcessingLabel = 311;
inline constexpr int kProcessingHint = 312;
inline constexpr const char *kWindowTitle = "TS3 EasyDeNoise Settings";
} // namespace playback_list_ui

struct PlaybackListWindowServices {
  TS3Functions *ts3_functions = nullptr;
  PlaybackRouter *router = nullptr;
  AudioProcessor *audio_processor = nullptr;
  void (*config_changed)() noexcept = nullptr;
};

namespace detail {
struct PlaybackListWindowRuntime;
}

// Owns a single dedicated Win32 UI thread. show() is non-blocking and can be
// called safely from TeamSpeak's configure or menu callback threads.
class PlaybackListWindowController {
public:
  explicit PlaybackListWindowController(PlaybackListWindowServices services);
  ~PlaybackListWindowController();

  PlaybackListWindowController(const PlaybackListWindowController &) = delete;
  PlaybackListWindowController &
  operator=(const PlaybackListWindowController &) = delete;

  void show(uint64 server_connection_handler_id) noexcept;
  void shutdown() noexcept;

private:
  std::unique_ptr<detail::PlaybackListWindowRuntime> runtime_;
};

} // namespace teamspeak_rnoise
