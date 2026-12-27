#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "audio_processor.h"
#include "command_parser.h"
#include "playback_router.h"
#include "rnnoise.h"

namespace {

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #expression);                                               \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

struct DenoiseStateDeleter {
  void operator()(DenoiseState *state) const {
    if (state != nullptr) {
      rnnoise_destroy(state);
    }
  }
};

short to_pcm16(float value) {
  if (!std::isfinite(value)) {
    return 0;
  }
  value =
      std::clamp(value, static_cast<float>(std::numeric_limits<short>::min()),
                 static_cast<float>(std::numeric_limits<short>::max()));
  return static_cast<short>(std::lrintf(value));
}

std::vector<short> reference_denoise(
    const std::vector<short> &input,
    teamspeak_rnoise::SuppressionMode mode =
        teamspeak_rnoise::SuppressionMode::Standard) {
  const int frame_size = rnnoise_get_frame_size();
  CHECK(frame_size > 0);
  CHECK(input.size() % static_cast<std::size_t>(frame_size) == 0);

  std::unique_ptr<DenoiseState, DenoiseStateDeleter> state(
      rnnoise_create(nullptr));
  CHECK(state != nullptr);
  std::vector<short> result(input.size());
  std::vector<float> frame_in(static_cast<std::size_t>(frame_size));
  std::vector<float> frame_out(static_cast<std::size_t>(frame_size));
  std::vector<float> previous_input(frame_in.size(), 0.0F);
  teamspeak_rnoise::SuppressionPostProcessor post_processor;
  for (std::size_t offset = 0; offset < input.size();
       offset += static_cast<std::size_t>(frame_size)) {
    for (int i = 0; i < frame_size; ++i) {
      frame_in[static_cast<std::size_t>(i)] =
          static_cast<float>(input[offset + static_cast<std::size_t>(i)]);
    }
    const float speech =
        rnnoise_process_frame(state.get(), frame_out.data(), frame_in.data());
    post_processor.process(mode, speech, previous_input.data(),
                           frame_out.data(), frame_out.size());
    previous_input = frame_in;
    for (int i = 0; i < frame_size; ++i) {
      result[offset + static_cast<std::size_t>(i)] =
          to_pcm16(frame_out[static_cast<std::size_t>(i)]);
    }
  }
  return result;
}

std::vector<short> make_signal(std::size_t sample_count, int seed = 0) {
  std::vector<short> signal(sample_count);
  for (std::size_t i = 0; i < sample_count; ++i) {
    const int saw =
        static_cast<int>((i * 73U + static_cast<std::size_t>(seed)) % 12000U) -
        6000;
    signal[i] = static_cast<short>(saw);
  }
  return signal;
}

void check_all_zero(const std::vector<short> &samples) {
  CHECK(std::all_of(samples.begin(), samples.end(),
                    [](short sample) { return sample == 0; }));
}

void test_fixed_frame_latency() {
  teamspeak_rnoise::StreamDenoiser denoiser;
  const int frame_size = rnnoise_get_frame_size();
  const auto original = make_signal(static_cast<std::size_t>(frame_size));
  const auto expected = reference_denoise(original);

  auto first = original;
  CHECK(denoiser.process(first.data(), frame_size, 1));
  check_all_zero(first);

  std::vector<short> second(static_cast<std::size_t>(frame_size), 0);
  CHECK(denoiser.process(second.data(), frame_size, 1));
  CHECK(second == expected);
}

void test_fragmented_stream_chronology() {
  teamspeak_rnoise::StreamDenoiser denoiser;
  const int frame_size = rnnoise_get_frame_size();
  const auto original =
      make_signal(static_cast<std::size_t>(frame_size * 2), 91);
  const auto expected_processed = reference_denoise(original);
  const std::vector<int> chunks{137, 211, 89, 523};

  std::vector<short> actual;
  std::size_t input_offset = 0;
  for (const int chunk_size : chunks) {
    std::vector<short> chunk(
        original.begin() + static_cast<std::ptrdiff_t>(input_offset),
        original.begin() +
            static_cast<std::ptrdiff_t>(input_offset +
                                        static_cast<std::size_t>(chunk_size)));
    CHECK(denoiser.process(chunk.data(), chunk_size, 1));
    actual.insert(actual.end(), chunk.begin(), chunk.end());
    input_offset += static_cast<std::size_t>(chunk_size);
  }

  CHECK(input_offset == original.size());
  check_all_zero(
      std::vector<short>(actual.begin(), actual.begin() + frame_size));
  CHECK(std::equal(actual.begin() + frame_size, actual.end(),
                   expected_processed.begin()));

  std::vector<short> tail(static_cast<std::size_t>(frame_size), 0);
  CHECK(denoiser.process(tail.data(), frame_size, 1));
  CHECK(std::equal(tail.begin(), tail.end(),
                   expected_processed.begin() + frame_size));
}

void test_natural_mix_uses_the_delayed_dry_frame() {
  using teamspeak_rnoise::SuppressionMode;
  teamspeak_rnoise::StreamDenoiser denoiser;
  const int frame_size = rnnoise_get_frame_size();
  std::vector<short> voice(static_cast<std::size_t>(frame_size) * 80);
  for (std::size_t i = 0; i < voice.size(); ++i) {
    const double t = static_cast<double>(i) / 48000.0;
    // Voiced, time-varying harmonics with a short pause and a changed pitch.
    const double phase = 6.283185307179586 * (147.0 * t + 25.0 * t * t);
    if (t < 0.36 || t > 0.49) {
      voice[i] = static_cast<short>(6500.0 * std::sin(phase) +
                                    2500.0 * std::sin(2.0 * phase) +
                                    1700.0 * std::sin(3.0 * phase));
    }
  }
  const auto expected = reference_denoise(voice, SuppressionMode::Natural);
  CHECK(expected != reference_denoise(voice)); // Exercise a nonzero dry mix.

  auto actual = voice;
  actual.resize(voice.size() + static_cast<std::size_t>(frame_size));
  for (std::size_t offset = 0; offset < actual.size();) {
    const auto count = std::min<std::size_t>(719, actual.size() - offset);
    CHECK(denoiser.process(actual.data() + offset, static_cast<int>(count), 1,
                           SuppressionMode::Natural));
    offset += count;
  }
  CHECK(std::all_of(actual.begin(), actual.begin() + frame_size,
                    [](short sample) { return sample == 0; }));
  CHECK(std::equal(expected.begin(), expected.end(),
                   actual.begin() + frame_size));
}

void test_stereo_channels_are_independent() {
  teamspeak_rnoise::StreamDenoiser denoiser;
  const int frame_size = rnnoise_get_frame_size();
  std::vector<short> left(static_cast<std::size_t>(frame_size), 700);
  std::vector<short> right(static_cast<std::size_t>(frame_size), -900);
  const auto expected_left = reference_denoise(left);
  const auto expected_right = reference_denoise(right);

  std::vector<short> interleaved(static_cast<std::size_t>(frame_size * 2));
  for (int i = 0; i < frame_size; ++i) {
    interleaved[static_cast<std::size_t>(i * 2)] =
        left[static_cast<std::size_t>(i)];
    interleaved[static_cast<std::size_t>(i * 2 + 1)] =
        right[static_cast<std::size_t>(i)];
  }
  CHECK(denoiser.process(interleaved.data(), frame_size, 2));
  check_all_zero(interleaved);

  std::fill(interleaved.begin(), interleaved.end(), 0);
  CHECK(denoiser.process(interleaved.data(), frame_size, 2));
  for (int i = 0; i < frame_size; ++i) {
    CHECK(interleaved[static_cast<std::size_t>(i * 2)] ==
          expected_left[static_cast<std::size_t>(i)]);
    CHECK(interleaved[static_cast<std::size_t>(i * 2 + 1)] ==
          expected_right[static_cast<std::size_t>(i)]);
  }
}

void test_invalid_input_bypasses_unchanged() {
  teamspeak_rnoise::StreamDenoiser denoiser;
  short sample = 1234;
  CHECK(!denoiser.process(nullptr, 480, 1));
  CHECK(!denoiser.process(&sample, 0, 1));
  CHECK(!denoiser.process(&sample, 1, 0));
  CHECK(!denoiser.process(&sample, 1, 9));
  CHECK(sample == 1234);
}

void test_capture_state_resets_on_switch_changes() {
  teamspeak_rnoise::AudioProcessor processor;
  std::vector<short> old_partial(160, 6000);
  CHECK(processor.process_capture(old_partial.data(), 160, 1));

  processor.set_capture_enabled(false);
  std::vector<short> bypassed(160, 2345);
  CHECK(!processor.process_capture(bypassed.data(), 160, 1));
  CHECK(std::all_of(bypassed.begin(), bypassed.end(),
                    [](short sample) { return sample == 2345; }));
  processor.set_capture_enabled(true);

  const int frame_size = rnnoise_get_frame_size();
  const auto new_frame = make_signal(static_cast<std::size_t>(frame_size), 700);
  const auto expected = reference_denoise(new_frame);
  auto first = new_frame;
  CHECK(processor.process_capture(first.data(), frame_size, 1));
  check_all_zero(first);
  std::vector<short> second(static_cast<std::size_t>(frame_size), 0);
  CHECK(processor.process_capture(second.data(), frame_size, 1));
  CHECK(second == expected);
}

void test_suppression_mode_setting_resets_streams() {
  teamspeak_rnoise::AudioProcessor processor;
  CHECK(processor.settings().suppression_mode ==
        teamspeak_rnoise::SuppressionMode::Standard);

  const int frame_size = rnnoise_get_frame_size();
  auto first = make_signal(static_cast<std::size_t>(frame_size), 333);
  CHECK(processor.process_capture(first.data(), frame_size, 1));
  check_all_zero(first);

  processor.set_suppression_mode(teamspeak_rnoise::SuppressionMode::Strong);
  CHECK(processor.settings().suppression_mode ==
        teamspeak_rnoise::SuppressionMode::Strong);
  auto after_change = make_signal(static_cast<std::size_t>(frame_size), 444);
  CHECK(processor.process_capture(after_change.data(), frame_size, 1));
  check_all_zero(after_change);

  processor.set_suppression_mode(teamspeak_rnoise::SuppressionMode::Standard);
  CHECK(processor.settings().suppression_mode ==
        teamspeak_rnoise::SuppressionMode::Standard);
}

void test_per_client_playback_state() {
  teamspeak_rnoise::AudioProcessor processor;
  const int frame_size = rnnoise_get_frame_size();
  std::vector<short> client_a(static_cast<std::size_t>(frame_size), 100);
  std::vector<short> client_b(static_cast<std::size_t>(frame_size), 200);
  const auto expected_a = reference_denoise(client_a);
  const auto expected_b = reference_denoise(client_b);

  CHECK(processor.prepare_playback(1, 10));
  CHECK(processor.process_playback(1, 10, client_a.data(), frame_size, 1));
  CHECK(processor.process_playback(1, 11, client_b.data(), frame_size, 1));
  check_all_zero(client_a);
  check_all_zero(client_b);

  CHECK(processor.process_playback(1, 10, client_a.data(), frame_size, 1));
  CHECK(processor.process_playback(1, 11, client_b.data(), frame_size, 1));
  CHECK(client_a == expected_a);
  CHECK(client_b == expected_b);

  processor.reset_client(1, 10);
  std::fill(client_a.begin(), client_a.end(), 321);
  CHECK(processor.process_playback(1, 10, client_a.data(), frame_size, 1));
  check_all_zero(client_a);
}

void test_concurrent_playback_streams() {
  teamspeak_rnoise::AudioProcessor processor;
  const int frame_size = rnnoise_get_frame_size();
  std::vector<std::thread> workers;
  for (unsigned int worker = 0; worker < 4; ++worker) {
    workers.emplace_back([&processor, frame_size, worker] {
      std::vector<short> samples(static_cast<std::size_t>(frame_size),
                                 static_cast<short>(500 + worker));
      for (int iteration = 0; iteration < 8; ++iteration) {
        CHECK(processor.process_playback(7, static_cast<anyID>(20 + worker),
                                         samples.data(), frame_size, 1));
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
}

void test_playback_routing_truth_table_and_cache() {
  using teamspeak_rnoise::PlaybackListMode;
  teamspeak_rnoise::PlaybackRouter router;

  CHECK(router.mode() == PlaybackListMode::Blacklist);
  CHECK(!router.should_denoise_unknown());
  CHECK(!router.should_denoise(std::string("alice")));
  CHECK(router.add_uid(PlaybackListMode::Blacklist, "alice"));
  CHECK(router.should_denoise(std::string("alice")));
  CHECK(!router.should_denoise(std::string("bob")));

  CHECK(router.add_uid(PlaybackListMode::Whitelist, "alice"));
  CHECK(router.set_mode(PlaybackListMode::Whitelist));
  CHECK(router.should_denoise_unknown());
  CHECK(!router.should_denoise(std::string("alice")));
  CHECK(router.should_denoise(std::string("bob")));

  router.remember_client(4, 12, "alice");
  router.remember_client(5, 13, "alice");
  const auto cached = router.should_denoise_cached(4, 12);
  CHECK(cached.has_value());
  CHECK(!*cached);
  const auto alice_clients = router.cached_clients_for_uid("alice");
  CHECK(alice_clients.size() == 2);
  router.forget_client(4, 12);
  CHECK(!router.should_denoise_cached(4, 12).has_value());

  CHECK(router.set_mode(PlaybackListMode::Blacklist));
  CHECK(router.contains(PlaybackListMode::Blacklist, "alice"));
  CHECK(router.contains(PlaybackListMode::Whitelist, "alice"));
  const auto toggled = router.toggle_active("alice");
  CHECK(toggled.changed);
  CHECK(!toggled.listed);
  CHECK(!router.contains(PlaybackListMode::Blacklist, "alice"));
  CHECK(router.contains(PlaybackListMode::Whitelist, "alice"));

  teamspeak_rnoise::PlaybackRoutingSnapshot replacement;
  replacement.mode = PlaybackListMode::Whitelist;
  replacement.blacklist_uids.insert("carol");
  router.replace_routing(std::move(replacement));
  const auto replaced = router.snapshot();
  CHECK(replaced.mode == PlaybackListMode::Whitelist);
  CHECK(replaced.blacklist_uids.count("carol") == 1);
  CHECK(replaced.whitelist_uids.empty());
}

void test_command_parser_preserves_spaced_arguments() {
  const auto parsed =
      teamspeak_rnoise::parse_command("  blacklist   add   Alice The Second  ");
  CHECK(parsed.action == "blacklist");
  CHECK(parsed.value == "add");
  CHECK(parsed.argument == "Alice The Second");

  bool enabled = false;
  CHECK(teamspeak_rnoise::parse_boolean("on", &enabled));
  CHECK(enabled);
  CHECK(teamspeak_rnoise::parse_boolean("0", &enabled));
  CHECK(!enabled);
  CHECK(!teamspeak_rnoise::parse_boolean("sometimes", &enabled));
}

} // namespace

int main() {
  test_fixed_frame_latency();
  test_fragmented_stream_chronology();
  test_natural_mix_uses_the_delayed_dry_frame();
  test_stereo_channels_are_independent();
  test_invalid_input_bypasses_unchanged();
  test_capture_state_resets_on_switch_changes();
  test_suppression_mode_setting_resets_streams();
  test_per_client_playback_state();
  test_concurrent_playback_streams();
  test_playback_routing_truth_table_and_cache();
  test_command_parser_preserves_spaced_arguments();
  return 0;
}
