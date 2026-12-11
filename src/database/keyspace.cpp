#include "database/keyspace.hpp"

#include <type_traits>

namespace vaderis {
namespace {

bool isEmptyAggregate(const Value& value) {
    return std::visit(
        [](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, StringValue>) {
                return false;  // empty strings are valid values
            } else {
                return v.empty();
            }
        },
        value);
}

} // namespace

const Entry* Keyspace::peek(const std::string& key, Millis now) const {
    const auto it = entries_.find(key);
    if (it == entries_.end() || it->second.isExpired(now)) {
        return nullptr;
    }
    return &it->second;
}

Entry* Keyspace::find(const std::string& key, Millis now) {
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return nullptr;
    }
    if (it->second.isExpired(now)) {
        eraseEntry(it);
        ++expiredRemoved_;
        return nullptr;
    }
    return &it->second;
}

Entry& Keyspace::set(const std::string& key, Value value) {
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        it = entries_.emplace(key, Entry{std::move(value), kNoExpiry}).first;
        return it->second;
    }
    if (it->second.hasExpiry()) {
        expiryIndex_.erase({it->second.expireAt, key});
        it->second.expireAt = kNoExpiry;
    }
    it->second.value = std::move(value);
    return it->second;
}

Entry& Keyspace::findOrCreate(const std::string& key, Millis now, Value initial, bool* created) {
    if (Entry* existing = find(key, now)) {
        if (created != nullptr) *created = false;
        return *existing;
    }
    if (created != nullptr) *created = true;
    return entries_.emplace(key, Entry{std::move(initial), kNoExpiry}).first->second;
}

bool Keyspace::remove(const std::string& key, Millis now) {
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return false;
    }
    const bool live = !it->second.isExpired(now);
    if (!live) {
        ++expiredRemoved_;
    }
    eraseEntry(it);
    return live;
}

bool Keyspace::setExpiry(const std::string& key, Millis deadline) {
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return false;
    }
    if (it->second.hasExpiry()) {
        expiryIndex_.erase({it->second.expireAt, key});
    }
    it->second.expireAt = deadline;
    if (deadline != kNoExpiry) {
        expiryIndex_.emplace(deadline, key);
    }
    return true;
}

bool Keyspace::clearExpiry(const std::string& key) {
    const auto it = entries_.find(key);
    if (it == entries_.end() || !it->second.hasExpiry()) {
        return false;
    }
    expiryIndex_.erase({it->second.expireAt, key});
    it->second.expireAt = kNoExpiry;
    return true;
}

std::size_t Keyspace::removeExpired(Millis now, std::size_t limit) {
    std::size_t removed = 0;
    while (removed < limit && !expiryIndex_.empty()) {
        const auto first = expiryIndex_.begin();
        if (first->first > now) {
            break;  // index is ordered: nothing further has expired
        }
        const std::string key = first->second;
        expiryIndex_.erase(first);
        entries_.erase(key);
        ++removed;
    }
    expiredRemoved_ += removed;
    return removed;
}

std::size_t Keyspace::countExpired(Millis now) const {
    std::size_t count = 0;
    for (const auto& [deadline, key] : expiryIndex_) {
        if (deadline > now) {
            break;
        }
        ++count;
    }
    return count;
}

std::size_t Keyspace::liveSize(Millis now) const { return entries_.size() - countExpired(now); }

std::size_t Keyspace::liveExpiringCount(Millis now) const { return expiryIndex_.size() - countExpired(now); }

void Keyspace::clear() {
    entries_.clear();
    expiryIndex_.clear();
}

void Keyspace::removeIfEmpty(const std::string& key) {
    const auto it = entries_.find(key);
    if (it != entries_.end() && isEmptyAggregate(it->second.value)) {
        eraseEntry(it);
    }
}

void Keyspace::eraseEntry(Map::iterator it) {
    if (it->second.hasExpiry()) {
        expiryIndex_.erase({it->second.expireAt, it->first});
    }
    entries_.erase(it);
}

} // namespace vaderis
