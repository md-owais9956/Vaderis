#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "core/time.hpp"
#include "database/value.hpp"

namespace vaderis {

// One logical database: a hash table of keys plus an ordered expiry index.
//
// The class itself is NOT thread-safe; Database wraps each Keyspace with a
// mutex. Every method takes `now` explicitly so a command sees a
// single consistent time and tests can control the clock.
//
// Expiration:
//   * peek()/contains()/forEachLive() are const: they hide expired keys
//     without deleting them, so read-only commands never mutate.
//   * find() and the mutating methods delete an expired key on access
//     (lazy expiration).
//   * removeExpired() is the active path used by the background sweeper. The
//     expiry index is ordered by deadline, so it visits only keys that have
//     actually expired instead of sampling randomly.
class Keyspace {
public:
    // Live entry or nullptr. Never mutates.
    const Entry* peek(const std::string& key, Millis now) const;
    bool contains(const std::string& key, Millis now) const { return peek(key, now) != nullptr; }

    // Live entry or nullptr. Deletes the key if it has expired.
    Entry* find(const std::string& key, Millis now);

    // Inserts or replaces the value and clears any previous expiry (SET semantics).
    Entry& set(const std::string& key, Value value);

    // Returns the live entry, creating it from `initial` if missing/expired.
    // The caller must check the type of an existing entry.
    Entry& findOrCreate(const std::string& key, Millis now, Value initial, bool* created = nullptr);

    // Removes a live key. Returns false if it was missing or already expired.
    bool remove(const std::string& key, Millis now);

    // Sets an absolute deadline on an existing key. Returns false if missing.
    bool setExpiry(const std::string& key, Millis deadline);
    // Makes the key persistent. Returns true if it had an expiry.
    bool clearExpiry(const std::string& key);

    // Deletes up to `limit` expired keys. Returns how many were deleted.
    std::size_t removeExpired(Millis now, std::size_t limit);

    // Number of live keys (excludes expired keys not yet swept).
    std::size_t liveSize(Millis now) const;
    // Number of live keys with an expiry.
    std::size_t liveExpiringCount(Millis now) const;
    // Physical size including expired-but-unswept keys.
    std::size_t storedSize() const noexcept { return entries_.size(); }

    void clear();

    std::uint64_t expiredKeysRemoved() const noexcept { return expiredRemoved_; }

    template <typename Fn>
    void forEachLive(Millis now, Fn&& fn) const {
        for (const auto& [key, entry] : entries_) {
            if (!entry.isExpired(now)) {
                fn(key, entry);
            }
        }
    }

    // Removes the key if it holds an empty list/set/hash (aggregate types never
    // exist empty). Call after removing elements.
    void removeIfEmpty(const std::string& key);

private:
    using Map = std::unordered_map<std::string, Entry>;

    void eraseEntry(Map::iterator it);
    std::size_t countExpired(Millis now) const;

    Map entries_;
    // (deadline, key) for every key that has an expiry. Kept in sync with entries_.
    std::set<std::pair<Millis, std::string>> expiryIndex_;
    std::uint64_t expiredRemoved_ = 0;
};

} // namespace vaderis
