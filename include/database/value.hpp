#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>

#include "core/time.hpp"

namespace vaderis {

using StringValue = std::string;
using ListValue = std::deque<std::string>;             // O(1) push/pop at both ends
using SetValue = std::unordered_set<std::string>;
using HashValue = std::unordered_map<std::string, std::string>;

// The order of alternatives defines ValueType and the snapshot type codes.
using Value = std::variant<StringValue, ListValue, SetValue, HashValue>;

enum class ValueType : std::uint8_t { String = 0, List = 1, Set = 2, Hash = 3 };

inline ValueType typeOf(const Value& value) noexcept { return static_cast<ValueType>(value.index()); }

inline const char* typeName(ValueType type) noexcept {
    switch (type) {
    case ValueType::String: return "string";
    case ValueType::List: return "list";
    case ValueType::Set: return "set";
    case ValueType::Hash: return "hash";
    }
    return "unknown";
}

inline constexpr Millis kNoExpiry = 0;

struct Entry {
    Value value;
    Millis expireAt = kNoExpiry;  // absolute Unix time in ms; kNoExpiry = persistent

    bool hasExpiry() const noexcept { return expireAt != kNoExpiry; }
    bool isExpired(Millis now) const noexcept { return hasExpiry() && expireAt <= now; }
};

} // namespace vaderis
