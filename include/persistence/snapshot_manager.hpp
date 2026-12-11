#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "core/logger.hpp"
#include "core/time.hpp"
#include "database/database.hpp"
#include "persistence/snapshot.hpp"

namespace vaderis::persistence {

struct SnapshotOptions {
    std::filesystem::path path = "vaderis.vdb";
    std::chrono::seconds autoSaveInterval{300};  // 0 = disabled
    std::uint64_t autoSaveMinChanges = 1;
};

struct SaveResult {
    bool ok = false;
    std::string message;
    std::size_t bytes = 0;
};

// Owns the snapshot file: loading at startup, SAVE, periodic auto-save and
// the save performed during graceful shutdown.
class SnapshotManager {
public:
    SnapshotManager(Database& database, SnapshotOptions options, Logger& logger, ClockFn clock);
    ~SnapshotManager();

    SnapshotManager(const SnapshotManager&) = delete;
    SnapshotManager& operator=(const SnapshotManager&) = delete;

    // Loads the snapshot if the file exists. Returns false if there was no file.
    // Throws SnapshotError / FileIoError if the file exists but is unusable.
    bool loadFromDisk(SnapshotLoadStats* stats = nullptr);

    // Writes a snapshot now. Thread-safe; concurrent saves are serialised.
    SaveResult save();

    void startAutoSave();
    void stopAutoSave();

    // Called after every successful write command.
    void recordChanges(std::uint64_t count = 1) noexcept { dirty_.fetch_add(count); }

    std::uint64_t changesSinceLastSave() const noexcept { return dirty_.load(); }
    Millis lastSaveTime() const noexcept { return lastSaveMillis_.load(); }
    bool lastSaveSucceeded() const noexcept { return lastSaveOk_.load(); }
    const std::filesystem::path& path() const noexcept { return options_.path; }

private:
    void autoSaveLoop();

    Database& database_;
    SnapshotOptions options_;
    Logger& logger_;
    ClockFn clock_;

    std::mutex saveMutex_;
    std::atomic<std::uint64_t> dirty_{0};
    std::atomic<Millis> lastSaveMillis_{0};
    std::atomic<bool> lastSaveOk_{true};

    std::mutex threadMutex_;
    std::condition_variable wakeup_;
    bool stopRequested_ = false;
    std::thread thread_;
};

} // namespace vaderis::persistence
