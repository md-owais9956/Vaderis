#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "database/keyspace.hpp"

namespace vaderis {

// The set of logical databases (selected with SELECT), each guarded by its own
// mutex.
//
// Commands run inside read() or write(): the callback holds the lock for the
// whole command, so every command, including multi-key ones such as MSET, is
// atomic with respect to other clients. read() hands out a const Keyspace, so
// read-only commands cannot modify data (checked by the compiler).
//
// Why a plain mutex and not std::shared_mutex? Both were benchmarked (see
// README "Performance"). Shared read locks were faster only for 100% reads;
// with a realistic 80/20 read/write mix, the reader-preferring rwlock starved
// writers, cutting throughput ~3x and inflating p99 latency ~5x. Commands are
// microseconds long, so short exclusive critical sections win.
class Database {
public:
    explicit Database(std::size_t count) {
        if (count == 0) {
            throw std::invalid_argument("Database needs at least one keyspace");
        }
        slots_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            slots_.push_back(std::make_unique<Slot>());
        }
    }

    std::size_t count() const noexcept { return slots_.size(); }

    template <typename Fn>
    decltype(auto) read(std::size_t index, Fn&& fn) const {
        const Slot& slot = *slots_.at(index);
        std::lock_guard<std::mutex> lock(slot.mutex);
        return std::forward<Fn>(fn)(static_cast<const Keyspace&>(slot.keyspace));
    }

    template <typename Fn>
    decltype(auto) write(std::size_t index, Fn&& fn) {
        Slot& slot = *slots_.at(index);
        std::lock_guard<std::mutex> lock(slot.mutex);
        return std::forward<Fn>(fn)(slot.keyspace);
    }

    // Deletes up to `budget` expired keys in each keyspace. Returns the total.
    std::size_t sweepExpired(Millis now, std::size_t budget);

    void clearAll();

private:
    struct Slot {
        mutable std::mutex mutex;
        Keyspace keyspace;
    };
    std::vector<std::unique_ptr<Slot>> slots_;
};

} // namespace vaderis
