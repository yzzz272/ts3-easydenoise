#pragma once

#include <cstdint>
#include <string_view>

namespace teamspeak_rnoise {

enum class SuppressionMode : std::uint8_t {
  Natural,
  Standard,
  Strong,
};

constexpr const char *suppression_mode_name(SuppressionMode mode) noexcept {
  switch (mode) {
  case SuppressionMode::Natural:
    return "natural";
  case SuppressionMode::Strong:
    return "strong";
  case SuppressionMode::Standard:
  default:
    return "standard";
  }
}

bool parse_suppression_mode(std::string_view value,
                            SuppressionMode *mode) noexcept;

} // namespace teamspeak_rnoise
