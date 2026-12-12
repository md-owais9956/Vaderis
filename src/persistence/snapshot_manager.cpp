#include "persistence/snapshot_manager.hpp"

#include <utility>

#include "persistence/file_io.hpp"

namespace vaderis::persistence {

SnapshotManager::SnapshotManager(Database& database, SnapshotOptions options, Logger& logger, ClockFn clock)
    : database_(database), options_(std::move(options)), logger_(logger), clock_(std::move(clock)) {
    lastSaveMillis_.store(clock_());
}

SnapshotManager::~SnapshotManager() { stopAutoSave(); }

bool SnapshotManager::loadFromDisk(SnapshotLoadStats* statsOut) {
    const auto data = readWholeFile(options_.path);
    if (!data) {
        logger_.info("no snapshot at '" + options_.path.string() + "', starting with an empty database");
        return false;
    }

    const SnapshotLoadStats stats = loadSnapshot(database_, *data, clock_());
    logger_.info("loaded snapshot '" + options_.path.string() + "': " + std::to_string(stats.keysLoaded) +
                 " keys (" + std::to_string(stats.expiredSkipped) + " expired keys skipped)");
    if (statsOut != nullptr) {
        *statsOut = stats;
    }
    return true;
}

SaveResult SnapshotManager::save() {
    std::lock_guard<std::mutex> lock(saveMutex_);
    SaveResult result;

    // Writes that happen while serialising stay counted for the next save.
    const std::uint64_t changesCovered = dirty_.load();
    try {
        const auto started = std::chrono::steady_clock::now();
        const std::string data = serializeSnapshot(database_, clock_());
        writeFileAtomically(options_.path, data);
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);

        dirty_.fetch_sub(changesCovered);
        lastSaveMillis_.store(clock_());
        lastSaveOk_.store(true);
        result.ok = true;
        result.bytes = data.size();
        result.message = "saved " + std::to_string(data.size()) + " bytes to '" + options_.path.string() +
                         "' in " + std::to_string(elapsed.count()) + " ms";
        logger_.info(result.message);
    } catch (const std::exception& error) {
        lastSaveOk_.store(false);
        result.ok = false;
        result.message = std::string("snapshot failed: ") + error.what();
        logger_.error(result.message);
    }
    return result;
}

void SnapshotManager::startAutoSave() {
    if (options_.autoSaveInterval.count() <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (thread_.joinable()) {
        return;
    }
    stopRequested_ = false;
    thread_ = std::thread(&SnapshotManager::autoSaveLoop, this);
}

void SnapshotManager::stopAutoSave() {
    {
        std::lock_guard<std::mutex> lock(threadMutex_);
        stopRequested_ = true;
    }
    wakeup_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void SnapshotManager::autoSaveLoop() {
    std::unique_lock<std::mutex> lock(threadMutex_);
    while (!wakeup_.wait_for(lock, options_.autoSaveInterval, [this] { return stopRequested_; })) {
        const std::uint64_t changes = dirty_.load();
        if (changes == 0 || changes < options_.autoSaveMinChanges) {
            continue;
        }
        lock.unlock();
        logger_.debug("auto-save: " + std::to_string(changes) + " changes since last save");
        save();
        lock.lock();
    }
}

} // namespace vaderis::persistence
