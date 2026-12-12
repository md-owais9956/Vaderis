#include "command_utils.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

namespace vaderis::commands {

std::string toUpper(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return result;
}

std::string toLower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

std::optional<long long> parseInt64(std::string_view text) {
    if (text.empty() || text.size() > 20) {
        return std::nullopt;
    }
    std::size_t i = 0;
    const bool negative = text[0] == '-';
    if (negative) {
        i = 1;
        if (text.size() == 1) return std::nullopt;
    }
    if (text[i] == '0' && text.size() > i + 1) return std::nullopt;  // leading zero
    if (negative && text[i] == '0') return std::nullopt;             // "-0"

    // Accumulate as a negative number so LLONG_MIN is representable.
    long long value = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') return std::nullopt;
        const int digit = c - '0';
        if (value < (std::numeric_limits<long long>::min() + digit) / 10) return std::nullopt;
        value = value * 10 - digit;
    }
    if (!negative) {
        if (value == std::numeric_limits<long long>::min()) return std::nullopt;
        value = -value;
    }
    return value;
}

void replyWrongArgs(CommandCall& call) {
    call.reply.error("ERR wrong number of arguments for '" + toLower(call.args[0]) + "' command");
}

} // namespace vaderis::commands
