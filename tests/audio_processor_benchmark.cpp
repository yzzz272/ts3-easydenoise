#include <chrono>
#include <cstdio>
#include <vector>

#include "audio_processor.h"
#include "rnnoise.h"
#include "suppression_mode.h"

namespace {

constexpr int kMeasuredFrames = 4000;
constexpr int kWarmupFrames = 100;

void fill_signal(std::vector<short> *samples) {
  for (std::size_t index = 0; index < samples->size(); ++index) {
    const int value = static_cast<int>((index * 73U) % 12000U) - 6000;
    (*samples)[index] = static_cast<short>(value);
  }
}

void benchmark_mode(teamspeak_rnoise::SuppressionMode mode) {
  const int frame_size = rnnoise_get_frame_size();
  std::vector<short> source(static_cast<std::size_t>(frame_size));
  std::vector<short> samples(static_cast<std::size_t>(frame_size));
  fill_signal(&source);
  teamspeak_rnoise::StreamDenoiser denoiser;
  long long checksum = 0;

  for (int frame = 0; frame < kWarmupFrames; ++frame) {
    samples = source;
    (void)denoiser.process(samples.data(), frame_size, 1, mode);
  }

  const auto started = std::chrono::steady_clock::now();
  for (int frame = 0; frame < kMeasuredFrames; ++frame) {
    samples = source;
    samples[static_cast<std::size_t>(frame % frame_size)] ^=
        static_cast<short>(frame & 31);
    (void)denoiser.process(samples.data(), frame_size, 1, mode);
    checksum += samples[static_cast<std::size_t>(frame % frame_size)];
  }
  const auto elapsed = std::chrono::steady_clock::now() - started;
  const double microseconds =
      std::chrono::duration<double, std::micro>(elapsed).count() /
      static_cast<double>(kMeasuredFrames);
  std::printf("mode=%s us/frame=%.3f realtime_headroom=%.1fx checksum=%lld\n",
              teamspeak_rnoise::suppression_mode_name(mode), microseconds,
              10000.0 / microseconds, checksum);
}

} // namespace

int main() {
  benchmark_mode(teamspeak_rnoise::SuppressionMode::Standard);
  benchmark_mode(teamspeak_rnoise::SuppressionMode::Natural);
  benchmark_mode(teamspeak_rnoise::SuppressionMode::Strong);
  return 0;
}
