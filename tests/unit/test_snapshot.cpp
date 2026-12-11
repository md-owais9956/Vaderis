#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#include "persistence/crc32.hpp"
#include "persistence/file_io.hpp"
#include "persistence/snapshot.hpp"
#include "persistence/snapshot_manager.hpp"
#include "test_framework.hpp"

using namespace vaderis;
using namespace vaderis::persistence;
namespace fs = std::filesystem;

namespace {

constexpr Millis kNow = 1'700'000'000'000;

// Creates a unique temporary directory, removed on destruction.
struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device random;
        path = fs::temp_directory_path() / ("vaderis-test-" + std::to_string(random()) + std::to_string(random()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void populate(Database& db) {
    db.write(0, [](Keyspace& ks) {
        ks.set("string", StringValue("hello"));
        ks.set("binary", StringValue(std::string("a\0b\r\n", 5)));
        ks.set("empty", StringValue(""));
        ks.set("list", ListValue{"x", "y", "z"});
        ks.set("set", SetValue{"m1", "m2"});
        ks.set("hash", HashValue{{"f1", "v1"}, {"f2", ""}});
        ks.set("ttl", StringValue("soon"));
        ks.setExpiry("ttl", kNow + 60'000);
        ks.set("expired", StringValue("gone"));
        ks.setExpiry("expired", kNow - 1);
    });
    db.write(3, [](Keyspace& ks) { ks.set("other-db", StringValue("3")); });
}

} // namespace

TEST(crc32_known_vector) {
    const std::string text = "123456789";
    CHECK_EQ(crc32(text.data(), text.size()), std::uint32_t{0xCBF43926u});
}

TEST(snapshot_round_trip_preserves_all_types_and_expiry) {
    Database original(4);
    populate(original);
    const std::string bytes = serializeSnapshot(original, kNow);

    Database restored(4);
    const SnapshotLoadStats stats = loadSnapshot(restored, bytes, kNow);
    CHECK_EQ(stats.keysLoaded, std::size_t{8});  // "expired" was not written

    restored.read(0, [](const Keyspace& ks) {
        CHECK_EQ(std::get<StringValue>(ks.peek("string", kNow)->value), std::string("hello"));
        CHECK_EQ(std::get<StringValue>(ks.peek("binary", kNow)->value), std::string("a\0b\r\n", 5));
        CHECK_EQ(std::get<StringValue>(ks.peek("empty", kNow)->value), std::string());
        CHECK(std::get<ListValue>(ks.peek("list", kNow)->value) == (ListValue{"x", "y", "z"}));
        CHECK(std::get<SetValue>(ks.peek("set", kNow)->value) == (SetValue{"m1", "m2"}));
        CHECK(std::get<HashValue>(ks.peek("hash", kNow)->value) == (HashValue{{"f1", "v1"}, {"f2", ""}}));
        CHECK_EQ(ks.peek("ttl", kNow)->expireAt, kNow + 60'000);
        CHECK(!ks.peek("string", kNow)->hasExpiry());
        CHECK(ks.peek("expired", kNow) == nullptr);
    });
    CHECK(restored.read(3, [](const Keyspace& ks) { return ks.contains("other-db", kNow); }));
}

TEST(snapshot_skips_keys_that_expired_while_offline) {
    Database original(4);
    populate(original);
    const std::string bytes = serializeSnapshot(original, kNow);
    Database restored(4);
    const SnapshotLoadStats stats = loadSnapshot(restored, bytes, kNow + 120'000);  // "restart" 2 min later
    CHECK_EQ(stats.expiredSkipped, std::size_t{1});
    CHECK(!restored.read(0, [](const Keyspace& ks) { return ks.contains("ttl", kNow + 120'000); }));
}

TEST(snapshot_detects_every_single_byte_corruption) {
    Database original(4);
    populate(original);
    const std::string bytes = serializeSnapshot(original, kNow);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        std::string corrupted = bytes;
        corrupted[i] = static_cast<char>(corrupted[i] ^ 0x5A);
        Database target(4);
        target.write(0, [](Keyspace& ks) { ks.set("sentinel", StringValue("keep")); });
        CHECK_THROWS(loadSnapshot(target, corrupted, kNow), SnapshotError);
        // All-or-nothing: a failed load leaves existing data untouched.
        CHECK(target.read(0, [](const Keyspace& ks) { return ks.contains("sentinel", kNow); }));
    }
}

TEST(snapshot_detects_truncation) {
    Database original(4);
    populate(original);
    const std::string bytes = serializeSnapshot(original, kNow);
    for (std::size_t length = 0; length < bytes.size(); length += 7) {
        Database target(4);
        CHECK_THROWS(loadSnapshot(target, bytes.substr(0, length), kNow), SnapshotError);
    }
}

TEST(snapshot_rejects_database_index_out_of_range) {
    Database original(4);
    populate(original);  // uses db 3
    const std::string bytes = serializeSnapshot(original, kNow);
    Database smaller(2);
    CHECK_THROWS(loadSnapshot(smaller, bytes, kNow), SnapshotError);
}

TEST(snapshot_of_empty_database) {
    Database empty(2);
    const std::string bytes = serializeSnapshot(empty, kNow);
    Database restored(2);
    CHECK_EQ(loadSnapshot(restored, bytes, kNow).keysLoaded, std::size_t{0});
}

TEST(atomic_write_replaces_file_and_cleans_temp) {
    TempDir dir;
    const fs::path file = dir.path / "nested" / "data.vdb";
    writeFileAtomically(file, "first");
    writeFileAtomically(file, "second");
    CHECK_EQ(*readWholeFile(file), std::string("second"));
    CHECK(!fs::exists(dir.path / "nested" / "data.vdb.tmp"));
    CHECK(!readWholeFile(dir.path / "absent.vdb").has_value());
}

TEST(failed_save_keeps_previous_snapshot) {
    TempDir dir;
    const fs::path file = dir.path / "data.vdb";
    writeFileAtomically(file, "previous-good-snapshot");

    // Make the temp path unusable by occupying it with a directory.
    fs::create_directories(dir.path / "data.vdb.tmp" / "blocker");
    CHECK_THROWS(writeFileAtomically(file, "new-data"), FileIoError);
    CHECK_EQ(*readWholeFile(file), std::string("previous-good-snapshot"));
}

TEST(snapshot_manager_save_load_and_change_tracking) {
    TempDir dir;
    Logger logger(LogLevel::Error);
    SnapshotOptions options;
    options.path = dir.path / "vaderis.vdb";

    {
        Database db(4);
        populate(db);
        SnapshotManager manager(db, options, logger, [] { return kNow; });
        CHECK(!manager.loadFromDisk());  // no file yet
        manager.recordChanges(3);
        CHECK_EQ(manager.changesSinceLastSave(), std::uint64_t{3});
        const SaveResult result = manager.save();
        CHECK(result.ok);
        CHECK_EQ(manager.changesSinceLastSave(), std::uint64_t{0});
        CHECK(manager.lastSaveSucceeded());
    }
    {
        Database db(4);
        SnapshotManager manager(db, options, logger, [] { return kNow; });
        SnapshotLoadStats stats;
        CHECK(manager.loadFromDisk(&stats));
        CHECK_EQ(stats.keysLoaded, std::size_t{8});
    }
}

TEST(snapshot_manager_refuses_corrupted_file) {
    TempDir dir;
    Logger logger(LogLevel::Error);
    SnapshotOptions options;
    options.path = dir.path / "vaderis.vdb";
    {
        std::ofstream out(options.path, std::ios::binary);
        out << "VADERIS garbage that is not a snapshot";
    }
    Database db(4);
    SnapshotManager manager(db, options, logger, [] { return kNow; });
    CHECK_THROWS(manager.loadFromDisk(), SnapshotError);
}
