#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "rnnoise.h"
#include "suppression_mode.h"
#include "suppression_post_processor.h"
#include "teamspeak/public_definitions.h"

namespace teamspeak_rnoise {

struct Settings {
  bool enabled = true;
  bool capture_enabled = true;
  bool playback_enabled = true;
  SuppressionMode suppression_mode = SuppressionMode::Standard;
};

// Processes a continuous interleaved PCM16 stream in RNNoise's native frame
// size. One processed frame is retained as a delay line so callback sizes do
// not affect ordering or cause unprocessed audio to be played twice.
class StreamDenoiser {
public:
  StreamDenoiser() noexcept = default;

  StreamDenoiser(const StreamDenoiser &) = delete;
  StreamDenoiser &operator=(const StreamDenoiser &) = delete;

  bool process(
      short *samples, int sample_count, int channels,
      SuppressionMode suppression_mode = SuppressionMode::Standard) noexcept;
  void reset() noexcept;

private:
  struct DenoiseStateDeleter {
    void operator()(DenoiseState *state) const noexcept;
  };

  static constexpr std::size_t kFrameSize = 480;
  using Frame = std::array<float, kFrameSize>;

  struct ChannelState {
    std::unique_ptr<DenoiseState, DenoiseStateDeleter> denoiser;
    std::array<Frame, 2> dry_frames{};
    Frame output{};
    SuppressionPostProcessor post_processor;
  };

  bool ensure_channels(int channels) noexcept;
  void process_completed_frame(SuppressionMode suppression_mode) noexcept;

  std::size_t frame_position_ = 0;
  std::size_t input_slot_ = 0;
  std::vector<ChannelState> channels_;
};

// Owns independent RNNoise streams and synchronization. Capture and different
// remote clients can be processed concurrently; settings remain lock-free on
// the real-time read path.
class AudioProcessor {
public:
  bool process_capture(short *samples, int sample_count, int channels) noexcept;
  bool process_playback(uint64 server_connection_handler_id, anyID client_id,
                        short *samples, int sample_count,
                        int channels) noexcept;

  // Creates the lightweight per-client stream outside the audio callback.
  // RNNoise channel state is still initialized lazily when the channel count
  // is first known.
  bool prepare_playback(uint64 server_connection_handler_id,
                        anyID client_id) noexcept;

  void reset_all() noexcept;
  void reset_capture() noexcept;
  void reset_playback() noexcept;
  void reset_server(uint64 server_connection_handler_id) noexcept;
  void reset_client(uint64 server_connection_handler_id,
                    anyID client_id) noexcept;

  Settings settings() const noexcept;
  void set_enabled(bool enabled) noexcept;
  void set_capture_enabled(bool enabled) noexcept;
  void set_playback_enabled(bool enabled) noexcept;
  void set_suppression_mode(SuppressionMode mode) noexcept;
  void toggle_enabled() noexcept;
  void toggle_capture_enabled() noexcept;
  void toggle_playback_enabled() noexcept;

private:
  struct PlaybackKey {
    uint64 server_connection_handler_id = 0;
    anyID client_id = 0;

    bool operator==(const PlaybackKey &other) const noexcept {
      return server_connection_handler_id ==
                 other.server_connection_handler_id &&
             client_id == other.client_id;
    }
  };

  struct PlaybackKeyHash {
    std::size_t operator()(const PlaybackKey &key) const noexcept;
  };

  struct PlaybackStream {
    std::mutex mutex;
    StreamDenoiser denoiser;
  };

  std::shared_ptr<PlaybackStream>
  get_or_create_playback_stream(const PlaybackKey &key) noexcept;
  using ResetStreams = void (AudioProcessor::*)() noexcept;
  void set_switch_locked(std::atomic<bool> &flag, bool enabled,
                         ResetStreams reset) noexcept;

  std::atomic<bool> enabled_{true};
  std::atomic<bool> capture_enabled_{true};
  std::atomic<bool> playback_enabled_{true};
  std::atomic<SuppressionMode> suppression_mode_{SuppressionMode::Standard};
  mutable std::mutex settings_mutex_;

  std::mutex capture_mutex_;
  StreamDenoiser capture_;

  mutable std::shared_mutex playback_map_mutex_;
  std::unordered_map<PlaybackKey, std::shared_ptr<PlaybackStream>,
                     PlaybackKeyHash>
      playback_;
};

} // namespace teamspeak_rnoise
