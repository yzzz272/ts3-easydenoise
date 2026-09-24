#pragma once

#include <string_view>

namespace teamspeak_rnoise {

struct ParsedCommand {
    std::string_view action;
    std::string_view value;
    std::string_view argument;
};

ParsedCommand parse_command(std::string_view command) noexcept;
bool parse_boolean(std::string_view value, bool* result) noexcept;

}  // namespace teamspeak_rnoise
