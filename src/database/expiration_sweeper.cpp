#include "database/expiration_sweeper.hpp"

#include <utility>

namespace vaderis {

ExpirationSweeper::ExpirationSweeper(Database& database, std::chrono::milliseconds interval, ClockFn clock,
                                     std::size_t budgetPerCycle)
    : database_(database), interval_(interval), clock_(std::move(clock)), budget_(budgetPerCycle) {}

ExpirationSweeper::~ExpirationSweeper() { stop(); }

void ExpirationSweeper::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (thread_.joinable()) {
        return;
    }
    stopRequested_ = false;
    thread_ = std::thread(&ExpirationSweeper::run, this);
}

void ExpirationSweeper::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
    }
    wakeup_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void ExpirationSweeper::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopRequested_) {
        lock.unlock();
        // If a whole budget was used, more keys are probably waiting: keep
        // going, but each call re-acquires the keyspace locks so clients can
        // interleave between batches.
        std::size_t removed = 0;
        do {
            removed = database_.sweepExpired(clock_(), budget_);
        } while (removed >= budget_);
        lock.lock();
        wakeup_.wait_for(lock, interval_, [this] { return stopRequested_; });
    }
}

} // namespace vaderis
