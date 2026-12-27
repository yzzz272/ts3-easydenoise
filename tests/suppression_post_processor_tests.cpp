#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "suppression_mode.h"
#include "suppression_post_processor.h"

namespace {

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #expression);                                               \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

constexpr std::size_t kFrameSize = 480U;

void test_standard_is_exact_no_op() {
  teamspeak_rnoise::SuppressionPostProcessor processor;
  std::vector<float> dry(kFrameSize, 900.0F);
  std::vector<float> processed(kFrameSize);
  for (std::size_t index = 0; index < processed.size(); ++index) {
    processed[index] = static_cast<float>(index) - 240.0F;
  }
  const auto expected = processed;

  processor.process(teamspeak_rnoise::SuppressionMode::Standard, 0.75F,
                    dry.data(), processed.data(), processed.size());
  CHECK(processed == expected);
}

void test_natural_blends_only_during_speech() {
  std::vector<float> dry(kFrameSize, 100.0F);
  std::vector<float> processed(kFrameSize, 0.0F);

  teamspeak_rnoise::SuppressionPostProcessor idle_processor;
  idle_processor.process(teamspeak_rnoise::SuppressionMode::Natural, 0.0F,
                         dry.data(), processed.data(), processed.size());
  CHECK(std::all_of(processed.begin(), processed.end(),
                    [](float sample) { return sample == 0.0F; }));

  teamspeak_rnoise::SuppressionPostProcessor speech_processor;
  speech_processor.process(teamspeak_rnoise::SuppressionMode::Natural, 1.0F,
                           dry.data(), processed.data(), processed.size());
  CHECK(processed.front() >= 0.0F);
  CHECK(processed.front() < 0.03F);
  CHECK(processed.back() > 5.0F);
  const float previous_tail = processed.back();

  std::fill(processed.begin(), processed.end(), 0.0F);
  speech_processor.process(teamspeak_rnoise::SuppressionMode::Natural, 1.0F,
                           dry.data(), processed.data(), processed.size());
  CHECK(std::abs(processed.front() - previous_tail) < 0.03F);
  CHECK(processed.back() >= processed.front());
  CHECK(processed.back() <= 12.01F);
}

void test_strong_gate_is_soft_and_smoothed() {
  teamspeak_rnoise::SuppressionPostProcessor processor;
  std::vector<float> dry(kFrameSize, 0.0F);
  std::vector<float> processed(kFrameSize, 100.0F);

  processor.process(teamspeak_rnoise::SuppressionMode::Strong, 0.0F, dry.data(),
                    processed.data(), processed.size());
  CHECK(processed.front() > processed.back());
  CHECK(processed.back() > 50.0F);

  for (int frame = 0; frame < 7; ++frame) {
    std::fill(processed.begin(), processed.end(), 100.0F);
    processor.process(teamspeak_rnoise::SuppressionMode::Strong, 0.0F,
                      dry.data(), processed.data(), processed.size());
  }
  CHECK(processed.back() > 17.0F);
  CHECK(processed.back() < 25.0F);

  std::fill(processed.begin(), processed.end(), 100.0F);
  processor.process(teamspeak_rnoise::SuppressionMode::Strong, 1.0F, dry.data(),
                    processed.data(), processed.size());
  CHECK(processed.front() < processed.back());
  CHECK(processed.back() > 75.0F);

  processor.reset();
  std::fill(processed.begin(), processed.end(), 100.0F);
  processor.process(teamspeak_rnoise::SuppressionMode::Strong, 0.0F, dry.data(),
                    processed.data(), processed.size());
  CHECK(processed.front() > 95.0F);
  CHECK(processed.back() > 50.0F);
}

void test_mode_parser() {
  teamspeak_rnoise::SuppressionMode mode =
      teamspeak_rnoise::SuppressionMode::Standard;
  CHECK(teamspeak_rnoise::parse_suppression_mode("natural", &mode));
  CHECK(mode == teamspeak_rnoise::SuppressionMode::Natural);
  CHECK(teamspeak_rnoise::parse_suppression_mode("strong", &mode));
  CHECK(mode == teamspeak_rnoise::SuppressionMode::Strong);
  CHECK(!teamspeak_rnoise::parse_suppression_mode("extreme", &mode));
  CHECK(mode == teamspeak_rnoise::SuppressionMode::Strong);
  CHECK(!teamspeak_rnoise::parse_suppression_mode("standard", nullptr));
}

} // namespace

int main() {
  test_standard_is_exact_no_op();
  test_natural_blends_only_during_speech();
  test_strong_gate_is_soft_and_smoothed();
  test_mode_parser();
  return 0;
}
