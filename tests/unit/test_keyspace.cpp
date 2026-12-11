#include <set>
#include <string>
#include <thread>
#include <vector>

#include "database/database.hpp"
#include "database/keyspace.hpp"
#include "test_framework.hpp"

using vaderis::Database;
using vaderis::Entry;
using vaderis::Keyspace;
using vaderis::ListValue;
using vaderis::Millis;
using vaderis::StringValue;

TEST(keyspace_set_and_peek) {
    Keyspace ks;
    ks.set("a", StringValue("1"));
    const Entry* entry = ks.peek("a", 1000);
    CHECK(entry != nullptr);
    CHECK_EQ(std::get<StringValue>(entry->value), std::string("1"));
    CHECK(ks.peek("missing", 1000) == nullptr);
}

TEST(keyspace_expired_keys_are_invisible_and_lazily_removed) {
    Keyspace ks;
    ks.set("k", StringValue("v"));
    ks.setExpiry("k", 2000);

    CHECK(ks.contains("k", 1999));
    CHECK(!ks.contains("k", 2000));               // deadline is exclusive
    CHECK_EQ(ks.storedSize(), std::size_t{1});    // peek never deletes
    CHECK_EQ(ks.liveSize(2000), std::size_t{0});

    CHECK(ks.find("k", 2000) == nullptr);         // find deletes lazily
    CHECK_EQ(ks.storedSize(), std::size_t{0});
    CHECK_EQ(ks.expiredKeysRemoved(), std::uint64_t{1});
}

TEST(keyspace_set_clears_previous_expiry) {
    Keyspace ks;
    ks.set("k", StringValue("v"));
    ks.setExpiry("k", 2000);
    ks.set("k", StringValue("v2"));
    CHECK(!ks.peek("k", 1000)->hasExpiry());
    CHECK(ks.contains("k", 999999));
    CHECK_EQ(ks.liveExpiringCount(0), std::size_t{0});
}

TEST(keyspace_remove_expired_is_ordered_and_bounded) {
    Keyspace ks;
    for (int i = 0; i < 10; ++i) {
        const std::string key = "k" + std::to_string(i);
        ks.set(key, StringValue("v"));
        ks.setExpiry(key, 100 + i);
    }
    ks.set("forever", StringValue("v"));

    CHECK_EQ(ks.removeExpired(104, 1000), std::size_t{5});  // k0..k4 expired at t=104
    CHECK(ks.contains("k5", 104));
    CHECK_EQ(ks.removeExpired(1000, 3), std::size_t{3});    // budget respected
    CHECK_EQ(ks.removeExpired(1000, 100), std::size_t{2});
    CHECK_EQ(ks.storedSize(), std::size_t{1});
    CHECK(ks.contains("forever", 1000000));
}

TEST(keyspace_clear_expiry_and_remove) {
    Keyspace ks;
    ks.set("k", StringValue("v"));
    CHECK(!ks.clearExpiry("k"));
    ks.setExpiry("k", 50);
    CHECK(ks.clearExpiry("k"));
    CHECK(ks.contains("k", 100));
    CHECK(ks.remove("k", 100));
    CHECK(!ks.remove("k", 100));
    CHECK(!ks.setExpiry("k", 10));
}

TEST(keyspace_remove_if_empty_only_removes_empty_aggregates) {
    Keyspace ks;
    ks.set("s", StringValue(""));
    ks.set("l", ListValue{});
    ks.removeIfEmpty("s");
    ks.removeIfEmpty("l");
    CHECK(ks.contains("s", 0));   // empty string is a valid value
    CHECK(!ks.contains("l", 0));  // empty list is deleted
}

TEST(database_concurrent_writers_are_serialised) {
    Database db(2);
    constexpr int kThreads = 8;
    constexpr int kIncrements = 5000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&db] {
            for (int i = 0; i < kIncrements; ++i) {
                db.write(0, [](Keyspace& ks) {
                    Entry& entry = ks.findOrCreate("counter", 0, StringValue("0"));
                    auto& text = std::get<StringValue>(entry.value);
                    text = std::to_string(std::stoll(text) + 1);
                });
                // Readers interleave with writers on the same keyspace.
                db.read(0, [](const Keyspace& ks) { return ks.contains("counter", 0); });
            }
        });
    }
    for (auto& thread : threads) thread.join();

    const std::string result =
        db.read(0, [](const Keyspace& ks) { return std::get<StringValue>(ks.peek("counter", 0)->value); });
    CHECK_EQ(result, std::to_string(kThreads * kIncrements));
    CHECK_EQ(db.read(1, [](const Keyspace& ks) { return ks.storedSize(); }), std::size_t{0});
}

TEST(database_sweep_covers_every_keyspace) {
    Database db(3);
    for (std::size_t i = 0; i < db.count(); ++i) {
        db.write(i, [](Keyspace& ks) {
            ks.set("x", StringValue("v"));
            ks.setExpiry("x", 10);
        });
    }
    CHECK_EQ(db.sweepExpired(5, 100), std::size_t{0});
    CHECK_EQ(db.sweepExpired(10, 100), std::size_t{3});
}
