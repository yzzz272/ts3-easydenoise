#include "command_parser.h"

#include <cctype>

namespace teamspeak_rnoise {
namespace {

std::string_view trim_whitespace(std::string_view value) noexcept {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.remove_suffix(1);
    }
    return value;
}

std::string_view take_token(std::string_view* input) noexcept {
    *input = trim_whitespace(*input);
    const auto separator = input->find_first_of(" \t\r\n");
    if (separator == std::string_view::npos) {
        const auto token = *input;
        *input = {};
        return token;
    }

    const auto token = input->substr(0, separator);
    input->remove_prefix(separator);
    return token;
}

}  // namespace

ParsedCommand parse_command(std::string_view command) noexcept {
    command = trim_whitespace(command);
    const auto action = take_token(&command);
    const auto value = take_token(&command);
    return ParsedCommand{action, value, trim_whitespace(command)};
}

bool parse_boolean(std::string_view value, bool* result) noexcept {
    if (result == nullptr) {
        return false;
    }
    if (value == "1" || value == "on" || value == "true") {
        *result = true;
        return true;
    }
    if (value == "0" || value == "off" || value == "false") {
        *result = false;
        return true;
    }
    return false;
}

}  // namespace teamspeak_rnoise
