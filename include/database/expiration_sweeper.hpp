#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <thread>

#include "core/time.hpp"
#include "database/database.hpp"

namespace vaderis {

// Background thread that actively deletes expired keys, so memory held by
// keys nobody reads again is reclaimed (lazy expiration alone never frees it).
class ExpirationSweeper {
public:
    ExpirationSweeper(Database& database, std::chrono::milliseconds interval, ClockFn clock,
                      std::size_t budgetPerCycle = 2000);
    ~ExpirationSweeper();

    ExpirationSweeper(const ExpirationSweeper&) = delete;
    ExpirationSweeper& operator=(const ExpirationSweeper&) = delete;

    void start();
    void stop();

private:
    void run();

    Database& database_;
    std::chrono::milliseconds interval_;
    ClockFn clock_;
    std::size_t budget_;

    std::mutex mutex_;
    std::condition_variable wakeup_;
    bool stopRequested_ = false;
    std::thread thread_;
};

} // namespace vaderis
