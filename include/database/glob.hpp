#pragma once

#include <string_view>

namespace vaderis {

// Redis-style glob matching used by KEYS:
//   *      any sequence (including empty)
//   ?      any single byte
//   [abc]  one of the listed bytes; [^abc] negation; [a-z] ranges
//   \x     the literal byte x
// Runs in O(pattern * text) worst case with no recursion.
bool globMatch(std::string_view pattern, std::string_view text);

} // namespace vaderis
