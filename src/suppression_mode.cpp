#include "suppression_mode.h"

namespace teamspeak_rnoise {

bool parse_suppression_mode(std::string_view value,
                            SuppressionMode *mode) noexcept {
  if (mode == nullptr) {
    return false;
  }
  if (value == "natural") {
    *mode = SuppressionMode::Natural;
    return true;
  }
  if (value == "standard") {
    *mode = SuppressionMode::Standard;
    return true;
  }
  if (value == "strong") {
    *mode = SuppressionMode::Strong;
    return true;
  }
  return false;
}

} // namespace teamspeak_rnoise
