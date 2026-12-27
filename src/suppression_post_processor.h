#pragma once

#include <cstddef>

#include "suppression_mode.h"

namespace teamspeak_rnoise {

// Applies a lightweight, allocation-free layer after RNNoise. Standard mode is
// a strict no-op; Natural and Strong use RNNoise's frame-level speech
// probability with smoothing to avoid clicks and hard speech cutoffs.
class SuppressionPostProcessor {
public:
  void process(SuppressionMode mode, float speech_probability,
               const float *dry_samples, float *processed_samples,
               std::size_t sample_count) noexcept;
  void reset() noexcept;

private:
  float update_speech_probability(float probability) noexcept;

  float smoothed_speech_probability_ = 0.0F;
  float natural_mix_ = 0.0F;
  float strong_gain_ = 1.0F;
};

} // namespace teamspeak_rnoise
