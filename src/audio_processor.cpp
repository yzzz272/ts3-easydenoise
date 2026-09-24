#include "audio_processor.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <new>
#include <utility>

namespace teamspeak_rnoise {
namespace {

constexpr int kMaximumChannels = 8;

short float_to_pcm16(float value) noexcept {
  if (!std::isfinite(value)) {
    return 0;
  }
  value =
      std::clamp(value, static_cast<float>(std::numeric_limits<short>::min()),
                 static_cast<float>(std::numeric_limits<short>::max()));
  return static_cast<short>(std::lrintf(value));
}

} // namespace

void StreamDenoiser::DenoiseStateDeleter::operator()(
    DenoiseState *state) const noexcept {
  if (state != nullptr) {
    rnnoise_destroy(state);
  }
}

StreamDenoiser::StreamDenoiser() noexcept
    : frame_size_(rnnoise_get_frame_size()) {}

StreamDenoiser::~StreamDenoiser() = default;

bool StreamDenoiser::ensure_channels(int channels) noexcept {
  if (channels <= 0 || channels > kMaximumChannels || frame_size_ <= 0) {
    return false;
  }
  if (static_cast<int>(channels_.size()) == channels) {
    return true;
  }

  try {
    std::vector<ChannelState> new_channels;
    new_channels.reserve(static_cast<std::size_t>(channels));
    for (int channel = 0; channel < channels; ++channel) {
      ChannelState state;
      state.denoiser.reset(rnnoise_create(nullptr));
      if (!state.denoiser) {
        return false;
      }
      state.input_frame.resize(static_cast<std::size_t>(frame_size_));
      // The initial silent frame provides a stable 10 ms delay. This is
      // what makes fragmented callbacks chronological and gap-free.
      state.output_frame.resize(static_cast<std::size_t>(frame_size_), 0.0f);
      new_channels.push_back(std::move(state));
    }

    channels_ = std::move(new_channels);
    frame_position_ = 0;
    return true;
  } catch (const std::bad_alloc &) {
    return false;
  }
}

void StreamDenoiser::process_completed_frame(
    SuppressionMode suppression_mode) noexcept {
  for (auto &channel : channels_) {
    const float speech_probability = rnnoise_process_frame(
        channel.denoiser.get(), channel.output_frame.data(),
        channel.input_frame.data());
    channel.post_processor.process(
        suppression_mode, speech_probability, channel.input_frame.data(),
        channel.output_frame.data(), channel.output_frame.size());
  }
}

bool StreamDenoiser::process(short *samples, int sample_count, int channels,
                             SuppressionMode suppression_mode) noexcept {
  if (samples == nullptr || sample_count <= 0 || !ensure_channels(channels)) {
    return false;
  }

  std::size_t remaining = static_cast<std::size_t>(sample_count);
  std::size_t source_frame = 0;
  const std::size_t channel_count = static_cast<std::size_t>(channels);
  const std::size_t native_frame_size = static_cast<std::size_t>(frame_size_);

  while (remaining > 0) {
    const std::size_t chunk =
        std::min(remaining, native_frame_size - frame_position_);

    for (std::size_t channel_index = 0; channel_index < channel_count;
         ++channel_index) {
      auto &channel = channels_[channel_index];
      for (std::size_t i = 0; i < chunk; ++i) {
        const std::size_t interleaved_index =
            (source_frame + i) * channel_count + channel_index;
        // Preserve the input before replacing the callback buffer with
        // the previous processed frame.
        channel.input_frame[frame_position_ + i] =
            static_cast<float>(samples[interleaved_index]);
        samples[interleaved_index] =
            float_to_pcm16(channel.output_frame[frame_position_ + i]);
      }
    }

    source_frame += chunk;
    remaining -= chunk;
    frame_position_ += chunk;
    if (frame_position_ == native_frame_size) {
      process_completed_frame(suppression_mode);
      frame_position_ = 0;
    }
  }

  return true;
}

void StreamDenoiser::reset() noexcept {
  channels_.clear();
  frame_position_ = 0;
}

std::size_t AudioProcessor::PlaybackKeyHash::operator()(
    const PlaybackKey &key) const noexcept {
  const auto server_hash =
      std::hash<uint64>{}(key.server_connection_handler_id);
  const auto client_hash =
      std::hash<unsigned int>{}(static_cast<unsigned int>(key.client_id));
  // Hash-combine keeps the two IDs distinct without assuming their width.
  return server_hash ^ (client_hash + 0x9e3779b9U + (server_hash << 6U) +
                        (server_hash >> 2U));
}

std::shared_ptr<AudioProcessor::PlaybackStream>
AudioProcessor::get_or_create_playback_stream(const PlaybackKey &key) noexcept {
  {
    std::shared_lock<std::shared_mutex> lock(playback_map_mutex_);
    const auto found = playback_.find(key);
    if (found != playback_.end()) {
      return found->second;
    }
  }

  try {
    auto stream = std::make_shared<PlaybackStream>();
    std::unique_lock<std::shared_mutex> lock(playback_map_mutex_);
    const auto inserted = playback_.emplace(key, stream);
    return inserted.first->second;
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
}

bool AudioProcessor::process_capture(short *samples, int sample_count,
                                     int channels) noexcept {
  if (!enabled_.load(std::memory_order_relaxed) ||
      !capture_enabled_.load(std::memory_order_relaxed)) {
    return false;
  }

  std::lock_guard<std::mutex> lock(capture_mutex_);
  if (!enabled_.load(std::memory_order_relaxed) ||
      !capture_enabled_.load(std::memory_order_relaxed)) {
    return false;
  }
  return capture_.process(samples, sample_count, channels,
                          suppression_mode_.load(std::memory_order_relaxed));
}

bool AudioProcessor::process_playback(uint64 server_connection_handler_id,
                                      anyID client_id, short *samples,
                                      int sample_count, int channels) noexcept {
  if (!enabled_.load(std::memory_order_relaxed) ||
      !playback_enabled_.load(std::memory_order_relaxed)) {
    return false;
  }

  const auto stream = get_or_create_playback_stream(
      PlaybackKey{server_connection_handler_id, client_id});
  if (!stream) {
    return false;
  }

  std::lock_guard<std::mutex> lock(stream->mutex);
  if (!enabled_.load(std::memory_order_relaxed) ||
      !playback_enabled_.load(std::memory_order_relaxed)) {
    return false;
  }
  return stream->denoiser.process(
      samples, sample_count, channels,
      suppression_mode_.load(std::memory_order_relaxed));
}

bool AudioProcessor::prepare_playback(uint64 server_connection_handler_id,
                                      anyID client_id) noexcept {
  return static_cast<bool>(get_or_create_playback_stream(
      PlaybackKey{server_connection_handler_id, client_id}));
}

void AudioProcessor::reset_capture() noexcept {
  std::lock_guard<std::mutex> lock(capture_mutex_);
  capture_.reset();
}

void AudioProcessor::reset_playback() noexcept {
  std::unique_lock<std::shared_mutex> lock(playback_map_mutex_);
  playback_.clear();
}

void AudioProcessor::reset_all() noexcept {
  reset_capture();
  reset_playback();
}

void AudioProcessor::reset_server(
    uint64 server_connection_handler_id) noexcept {
  std::unique_lock<std::shared_mutex> lock(playback_map_mutex_);
  for (auto it = playback_.begin(); it != playback_.end();) {
    if (it->first.server_connection_handler_id ==
        server_connection_handler_id) {
      it = playback_.erase(it);
    } else {
      ++it;
    }
  }
}

void AudioProcessor::reset_client(uint64 server_connection_handler_id,
                                  anyID client_id) noexcept {
  std::unique_lock<std::shared_mutex> lock(playback_map_mutex_);
  playback_.erase(PlaybackKey{server_connection_handler_id, client_id});
}

Settings AudioProcessor::settings() const noexcept {
  return Settings{enabled_.load(std::memory_order_relaxed),
                  capture_enabled_.load(std::memory_order_relaxed),
                  playback_enabled_.load(std::memory_order_relaxed),
                  suppression_mode_.load(std::memory_order_relaxed)};
}

void AudioProcessor::set_enabled_locked(bool enabled) noexcept {
  if (enabled_.load(std::memory_order_relaxed) == enabled) {
    return;
  }
  enabled_.store(false, std::memory_order_relaxed);
  reset_all();
  enabled_.store(enabled, std::memory_order_relaxed);
}

void AudioProcessor::set_capture_enabled_locked(bool enabled) noexcept {
  if (capture_enabled_.load(std::memory_order_relaxed) == enabled) {
    return;
  }
  capture_enabled_.store(false, std::memory_order_relaxed);
  reset_capture();
  capture_enabled_.store(enabled, std::memory_order_relaxed);
}

void AudioProcessor::set_playback_enabled_locked(bool enabled) noexcept {
  if (playback_enabled_.load(std::memory_order_relaxed) == enabled) {
    return;
  }
  playback_enabled_.store(false, std::memory_order_relaxed);
  reset_playback();
  playback_enabled_.store(enabled, std::memory_order_relaxed);
}

void AudioProcessor::set_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_enabled_locked(enabled);
}

void AudioProcessor::set_capture_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_capture_enabled_locked(enabled);
}

void AudioProcessor::set_playback_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_playback_enabled_locked(enabled);
}

void AudioProcessor::set_suppression_mode(SuppressionMode mode) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  if (suppression_mode_.load(std::memory_order_relaxed) == mode) {
    return;
  }
  suppression_mode_.store(mode, std::memory_order_relaxed);
  reset_all();
}

void AudioProcessor::toggle_enabled() noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_enabled_locked(!enabled_.load(std::memory_order_relaxed));
}

void AudioProcessor::toggle_capture_enabled() noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_capture_enabled_locked(!capture_enabled_.load(std::memory_order_relaxed));
}

void AudioProcessor::toggle_playback_enabled() noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_playback_enabled_locked(
      !playback_enabled_.load(std::memory_order_relaxed));
}

} // namespace teamspeak_rnoise
