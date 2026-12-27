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
    // Ramp the dry mix between frames to avoid steps at speech transitions.
    const float target_mix =
        0.12F * smoothstep((smoothed_probability - 0.25F) / 0.60F);
    const float step = (target_mix - natural_mix_) /
                       static_cast<float>(sample_count);
    float mix = natural_mix_;
    for (std::size_t i = 0; i < sample_count; ++i) {
      mix += step;
      processed_samples[i] += mix * (dry_samples[i] - processed_samples[i]);
    }
    natural_mix_ = target_mix;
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
  natural_mix_ = 0.0F;
  strong_gain_ = 1.0F;
}

} // namespace teamspeak_rnoise
