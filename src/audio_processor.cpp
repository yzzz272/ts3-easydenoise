#include "audio_processor.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <new>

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
  rnnoise_destroy(state);
}

bool StreamDenoiser::ensure_channels(int channels) noexcept {
  if (channels <= 0 || channels > kMaximumChannels) {
    return false;
  }
  const auto count = static_cast<std::size_t>(channels);
  if (channels_.size() == count) {
    return true;
  }
  if (rnnoise_get_frame_size() != static_cast<int>(kFrameSize)) {
    return false;
  }

  try {
    std::vector<ChannelState> next(count);
    for (auto &channel : next) {
      channel.denoiser.reset(rnnoise_create(nullptr));
      if (!channel.denoiser) {
        return false;
      }
    }
    channels_.swap(next);
    frame_position_ = input_slot_ = 0;
    return true;
  } catch (const std::bad_alloc &) {
    return false;
  }
}

void StreamDenoiser::process_completed_frame(SuppressionMode mode) noexcept {
  const auto previous_slot = 1 - input_slot_;
  for (auto &channel : channels_) {
    const float speech = rnnoise_process_frame(
        channel.denoiser.get(), channel.output.data(),
        channel.dry_frames[input_slot_].data());
    // RNNoise's overlap-add returns the previous input frame. Rotate the dry
    // slots to align the mix without copying samples or adding latency.
    channel.post_processor.process(mode, speech,
                                   channel.dry_frames[previous_slot].data(),
                                   channel.output.data(), kFrameSize);
  }
  input_slot_ = previous_slot;
}

bool StreamDenoiser::process(short *samples, int sample_count, int channels,
                             SuppressionMode mode) noexcept {
  if (samples == nullptr || sample_count <= 0 || !ensure_channels(channels)) {
    return false;
  }

  const auto count = channels_.size();
  auto remaining = static_cast<std::size_t>(sample_count);
  while (remaining != 0) {
    const auto chunk = std::min(remaining, kFrameSize - frame_position_);
    for (std::size_t c = 0; c < count; ++c) {
      auto &channel = channels_[c];
      auto &dry = channel.dry_frames[input_slot_];
      for (std::size_t i = 0; i < chunk; ++i) {
        auto &sample = samples[i * count + c];
        const auto pos = frame_position_ + i;
        dry[pos] = static_cast<float>(sample);
        sample = float_to_pcm16(channel.output[pos]);
      }
    }
    samples += chunk * count;
    remaining -= chunk;
    frame_position_ += chunk;
    if (frame_position_ == kFrameSize) {
      process_completed_frame(mode);
      frame_position_ = 0;
    }
  }
  return true;
}

void StreamDenoiser::reset() noexcept {
  channels_.clear();
  frame_position_ = input_slot_ = 0;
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

void AudioProcessor::set_switch_locked(std::atomic<bool> &flag, bool enabled,
                                       ResetStreams reset) noexcept {
  if (flag.load(std::memory_order_relaxed) == enabled) {
    return;
  }
  flag.store(false, std::memory_order_relaxed);
  (this->*reset)();
  flag.store(enabled, std::memory_order_relaxed);
}

void AudioProcessor::set_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_switch_locked(enabled_, enabled, &AudioProcessor::reset_all);
}

void AudioProcessor::set_capture_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_switch_locked(capture_enabled_, enabled, &AudioProcessor::reset_capture);
}

void AudioProcessor::set_playback_enabled(bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_switch_locked(playback_enabled_, enabled,
                    &AudioProcessor::reset_playback);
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
  set_switch_locked(enabled_, !enabled_.load(std::memory_order_relaxed),
                    &AudioProcessor::reset_all);
}

void AudioProcessor::toggle_capture_enabled() noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_switch_locked(capture_enabled_,
                    !capture_enabled_.load(std::memory_order_relaxed),
                    &AudioProcessor::reset_capture);
}

void AudioProcessor::toggle_playback_enabled() noexcept {
  std::lock_guard<std::mutex> lock(settings_mutex_);
  set_switch_locked(playback_enabled_,
                    !playback_enabled_.load(std::memory_order_relaxed),
                    &AudioProcessor::reset_playback);
}

} // namespace teamspeak_rnoise
