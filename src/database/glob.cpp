#include "database/glob.hpp"

#include <utility>

namespace vaderis {
namespace {

// Matches the single pattern element starting at `pi` (anything except '*')
// against byte `c`. Sets `next` to the index after that element.
bool matchElement(std::string_view pattern, std::size_t pi, char c, std::size_t& next) {
    const char p = pattern[pi];

    if (p == '?') {
        next = pi + 1;
        return true;
    }

    if (p == '\\' && pi + 1 < pattern.size()) {
        next = pi + 2;
        return pattern[pi + 1] == c;
    }

    if (p == '[') {
        std::size_t i = pi + 1;
        bool negate = false;
        if (i < pattern.size() && pattern[i] == '^') {
            negate = true;
            ++i;
        }
        bool matched = false;
        while (i < pattern.size() && pattern[i] != ']') {
            if (pattern[i] == '\\' && i + 1 < pattern.size()) {
                matched = matched || pattern[i + 1] == c;
                i += 2;
            } else if (i + 2 < pattern.size() && pattern[i + 1] == '-' && pattern[i + 2] != ']') {
                auto low = static_cast<unsigned char>(pattern[i]);
                auto high = static_cast<unsigned char>(pattern[i + 2]);
                if (low > high) {
                    std::swap(low, high);
                }
                const auto byte = static_cast<unsigned char>(c);
                matched = matched || (byte >= low && byte <= high);
                i += 3;
            } else {
                matched = matched || pattern[i] == c;
                ++i;
            }
        }
        // An unterminated class extends to the end of the pattern (as in Redis).
        next = i < pattern.size() ? i + 1 : i;
        return negate ? !matched : matched;
    }

    next = pi + 1;
    return p == c;
}

} // namespace

bool globMatch(std::string_view pattern, std::string_view text) {
    constexpr std::size_t npos = std::string_view::npos;
    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t starPattern = npos;  // position after the last '*' seen
    std::size_t starText = 0;        // text position that '*' is currently absorbing up to

    while (ti < text.size()) {
        if (pi < pattern.size() && pattern[pi] == '*') {
            while (pi < pattern.size() && pattern[pi] == '*') {
                ++pi;
            }
            if (pi == pattern.size()) {
                return true;
            }
            starPattern = pi;
            starText = ti;
            continue;
        }

        std::size_t next = 0;
        if (pi < pattern.size() && matchElement(pattern, pi, text[ti], next)) {
            pi = next;
            ++ti;
            continue;
        }

        // Mismatch: let the most recent '*' absorb one more byte and retry.
        if (starPattern == npos) {
            return false;
        }
        pi = starPattern;
        ti = ++starText;
    }

    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

} // namespace vaderis
