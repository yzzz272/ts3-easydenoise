#include "suppression_post_processor.h"

#include <algorithm>
#include <cmath>

namespace teamspeak_rnoise {
namespace {

float smoothstep(float value) noexcept {
  const float clamped = std::clamp(value, 0.0F, 1.0F);
  return clamped * clamped * (3.0F - 2.0F * clamped);
}

} // namespace

float SuppressionPostProcessor::update_speech_probability(
    float probability) noexcept {
  if (!std::isfinite(probability)) {
    probability = 0.0F;
  }
  probability = std::clamp(probability, 0.0F, 1.0F);
  const float smoothing =
      probability > smoothed_speech_probability_ ? 0.70F : 0.12F;
  smoothed_speech_probability_ +=
      smoothing * (probability - smoothed_speech_probability_);
  return smoothed_speech_probability_;
}

void SuppressionPostProcessor::process(SuppressionMode mode,
                                       float speech_probability,
                                       const float *dry_samples,
                                       float *processed_samples,
                                       std::size_t sample_count) noexcept {
  if (mode == SuppressionMode::Standard || dry_samples == nullptr ||
      processed_samples == nullptr || sample_count == 0U) {
    return;
  }

  const float smoothed_probability =
      update_speech_probability(speech_probability);
  if (mode == SuppressionMode::Natural) {
    // Dry audio is introduced only while speech is confidently present. This
    // preserves consonant detail without reintroducing idle background noise.
    const float speech_amount =
        smoothstep((smoothed_probability - 0.25F) / 0.60F);
    const float dry_mix = 0.12F * speech_amount;
    const float processed_mix = 1.0F - dry_mix;
    for (std::size_t index = 0; index < sample_count; ++index) {
      processed_samples[index] = processed_samples[index] * processed_mix +
                                 dry_samples[index] * dry_mix;
    }
    return;
  }

  // Strong mode attenuates RNNoise residue by at most about 15 dB. Speech
  // opens quickly, while closing is deliberately slower to preserve word tails.
  const float speech_amount =
      smoothstep((smoothed_probability - 0.20F) / 0.55F);
  const float target_gain = 0.18F + 0.82F * speech_amount;
  const float gain_smoothing = target_gain > strong_gain_ ? 0.80F : 0.45F;
  const float next_gain =
      strong_gain_ + gain_smoothing * (target_gain - strong_gain_);
  const float gain_step =
      (next_gain - strong_gain_) / static_cast<float>(sample_count);
  float gain = strong_gain_;
  for (std::size_t index = 0; index < sample_count; ++index) {
    gain += gain_step;
    processed_samples[index] *= gain;
  }
  strong_gain_ = next_gain;
}

void SuppressionPostProcessor::reset() noexcept {
  smoothed_speech_probability_ = 0.0F;
  strong_gain_ = 1.0F;
}

} // namespace teamspeak_rnoise
