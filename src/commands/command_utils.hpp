#pragma once

// Helpers shared by the command implementations (internal header).

#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "commands/command_table.hpp"

namespace vaderis::commands {

inline constexpr std::string_view kErrWrongType =
    "WRONGTYPE Operation against a key holding the wrong kind of value";
inline constexpr std::string_view kErrNotInteger = "ERR value is not an integer or out of range";
inline constexpr std::string_view kErrSyntax = "ERR syntax error";

std::string toUpper(std::string_view text);
std::string toLower(std::string_view text);

// Strict 64-bit integer parsing (Redis rules): optional '-', digits, no
// leading '+', no whitespace, no leading zeros, no overflow.
std::optional<long long> parseInt64(std::string_view text);

void replyWrongArgs(CommandCall& call);

// Typed lookups. `wrongType` is set (and nothing returned) when the key holds
// a different type; callers then reply kErrWrongType.
template <typename T>
struct ReadLookup {
    const T* value = nullptr;
    bool wrongType = false;
};

template <typename T>
ReadLookup<T> lookupRead(const Keyspace& keyspace, const std::string& key, Millis now) {
    const Entry* entry = keyspace.peek(key, now);
    if (entry == nullptr) return {};
    if (const T* value = std::get_if<T>(&entry->value)) return {value, false};
    return {nullptr, true};
}

template <typename T>
struct WriteLookup {
    T* value = nullptr;
    bool wrongType = false;
};

// Returns the value for `key`, creating an empty one when `create` is true.
template <typename T>
WriteLookup<T> lookupWrite(Keyspace& keyspace, const std::string& key, Millis now, bool create) {
    Entry* entry = keyspace.find(key, now);
    if (entry == nullptr) {
        if (!create) return {};
        entry = &keyspace.set(key, T{});
    }
    if (T* value = std::get_if<T>(&entry->value)) return {value, false};
    return {nullptr, true};
}

void registerKeyCommands(CommandTable& table);
void registerStringCommands(CommandTable& table);
void registerListCommands(CommandTable& table);
void registerSetCommands(CommandTable& table);
void registerHashCommands(CommandTable& table);
void registerServerCommands(CommandTable& table);

} // namespace vaderis::commands
