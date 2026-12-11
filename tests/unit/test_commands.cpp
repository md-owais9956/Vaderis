// Command semantics, executed through the real Dispatcher with a fake clock.

#include <algorithm>
#include <string>
#include <vector>

#include "commands/dispatcher.hpp"
#include "test_framework.hpp"

using namespace vaderis;
using Args = std::vector<std::string>;

namespace {

struct Harness {
    ServerConfig config;
    ServerStats stats;
    Database db{4};
    Millis now = 1'700'000'000'000;  // fixed fake wall clock (ms)
    commands::ShutdownMode shutdownMode = commands::ShutdownMode::Default;
    bool shutdownRequested = false;
    commands::CommandEnvironment env{db, config, stats, [this] { return now; }, nullptr,
                                     [this](commands::ShutdownMode mode) {
                                         shutdownRequested = true;
                                         shutdownMode = mode;
                                     }};
    commands::Dispatcher dispatcher{env};
    commands::Session session;

    std::string run(const Args& args) {
        std::string out;
        dispatcher.execute(session, args, out);
        return out;
    }
};

const std::string OK = "+OK\r\n";
const std::string NIL = "$-1\r\n";
std::string bulk(const std::string& s) { return "$" + std::to_string(s.size()) + "\r\n" + s + "\r\n"; }
std::string integer(long long v) { return ":" + std::to_string(v) + "\r\n"; }
bool isError(const std::string& reply) { return !reply.empty() && reply[0] == '-'; }
bool startsWith(const std::string& s, const std::string& prefix) { return s.compare(0, prefix.size(), prefix) == 0; }
const std::string WRONGTYPE = "-WRONGTYPE Operation against a key holding the wrong kind of value\r\n";

} // namespace

// --- connection / generic ----------------------------------------------------

TEST(cmd_ping_echo_and_case_insensitive_names) {
    Harness h;
    CHECK_EQ(h.run({"PING"}), std::string("+PONG\r\n"));
    CHECK_EQ(h.run({"ping", "hello"}), bulk("hello"));
    CHECK_EQ(h.run({"EcHo", "x y"}), bulk("x y"));
    CHECK(isError(h.run({"PING", "a", "b"})));
}

TEST(cmd_unknown_command_and_arity_errors) {
    Harness h;
    CHECK_EQ(h.run({"HELLO"}), std::string("-ERR unknown command 'HELLO'\r\n"));
    CHECK_EQ(h.run({"SET", "onlykey"}), std::string("-ERR wrong number of arguments for 'set' command\r\n"));
    CHECK(isError(h.run({"GET"})));
    CHECK(isError(h.run({"GET", "a", "b"})));
    CHECK(isError(h.run({"MSET", "incomplete"})));
    CHECK(isError(h.run({"MSET", "a", "1", "b"})));
}

// --- strings ----------------------------------------------------------------

TEST(cmd_set_get_del_basic) {
    Harness h;
    CHECK_EQ(h.run({"SET", "name", "Owais"}), OK);
    CHECK_EQ(h.run({"GET", "name"}), bulk("Owais"));
    CHECK_EQ(h.run({"DEL", "name"}), integer(1));
    CHECK_EQ(h.run({"GET", "name"}), NIL);
    CHECK_EQ(h.run({"DEL", "name"}), integer(0));
    CHECK_EQ(h.run({"GET", "missing"}), NIL);
}

TEST(cmd_empty_and_binary_values) {
    Harness h;
    const std::string binary("x\r\ny\0z", 6);
    CHECK_EQ(h.run({"SET", "", ""}), OK);  // empty key and value are legal
    CHECK_EQ(h.run({"GET", ""}), bulk(""));
    CHECK_EQ(h.run({"SET", "bin", binary}), OK);
    CHECK_EQ(h.run({"GET", "bin"}), bulk(binary));
    CHECK_EQ(h.run({"STRLEN", "bin"}), integer(6));
}

TEST(cmd_set_options_nx_xx_ex_px_keepttl) {
    Harness h;
    CHECK_EQ(h.run({"SET", "k", "1", "NX"}), OK);
    CHECK_EQ(h.run({"SET", "k", "2", "NX"}), NIL);
    CHECK_EQ(h.run({"GET", "k"}), bulk("1"));
    CHECK_EQ(h.run({"SET", "other", "x", "XX"}), NIL);
    CHECK_EQ(h.run({"SET", "k", "3", "XX"}), OK);

    CHECK_EQ(h.run({"SET", "k", "v", "EX", "10"}), OK);
    CHECK_EQ(h.run({"TTL", "k"}), integer(10));
    CHECK_EQ(h.run({"SET", "k", "v2", "KEEPTTL"}), OK);
    CHECK_EQ(h.run({"PTTL", "k"}), integer(10000));
    CHECK_EQ(h.run({"SET", "k", "v3"}), OK);  // plain SET removes the TTL
    CHECK_EQ(h.run({"TTL", "k"}), integer(-1));

    CHECK_EQ(h.run({"SET", "p", "v", "px", "1500"}), OK);
    CHECK_EQ(h.run({"PTTL", "p"}), integer(1500));
    h.now += 1500;
    CHECK_EQ(h.run({"GET", "p"}), NIL);
}

TEST(cmd_set_option_errors) {
    Harness h;
    CHECK_EQ(h.run({"SET", "k", "v", "NX", "XX"}), std::string("-ERR syntax error\r\n"));
    CHECK_EQ(h.run({"SET", "k", "v", "EX"}), std::string("-ERR syntax error\r\n"));
    CHECK_EQ(h.run({"SET", "k", "v", "EX", "10", "PX", "5"}), std::string("-ERR syntax error\r\n"));
    CHECK_EQ(h.run({"SET", "k", "v", "EX", "10", "KEEPTTL"}), std::string("-ERR syntax error\r\n"));
    CHECK_EQ(h.run({"SET", "k", "v", "BOGUS"}), std::string("-ERR syntax error\r\n"));
    CHECK(startsWith(h.run({"SET", "k", "v", "EX", "0"}), "-ERR invalid expire time"));
    CHECK(startsWith(h.run({"SET", "k", "v", "EX", "-5"}), "-ERR invalid expire time"));
    CHECK(startsWith(h.run({"SET", "k", "v", "EX", "abc"}), "-ERR value is not an integer"));
    CHECK(startsWith(h.run({"SET", "k", "v", "EX", "9223372036854775807"}), "-ERR invalid expire time"));
    CHECK_EQ(h.run({"EXISTS", "k"}), integer(0));  // failed SETs must not create the key
}

TEST(cmd_setnx_getset_strlen) {
    Harness h;
    CHECK_EQ(h.run({"SETNX", "k", "a"}), integer(1));
    CHECK_EQ(h.run({"SETNX", "k", "b"}), integer(0));
    CHECK_EQ(h.run({"GETSET", "k", "c"}), bulk("a"));
    CHECK_EQ(h.run({"GETSET", "new", "x"}), NIL);
    CHECK_EQ(h.run({"GET", "k"}), bulk("c"));
    CHECK_EQ(h.run({"STRLEN", "k"}), integer(1));
    CHECK_EQ(h.run({"STRLEN", "nope"}), integer(0));

    CHECK_EQ(h.run({"EXPIRE", "k", "100"}), integer(1));
    CHECK_EQ(h.run({"GETSET", "k", "d"}), bulk("c"));
    CHECK_EQ(h.run({"TTL", "k"}), integer(-1));  // GETSET discards the TTL like SET
}

TEST(cmd_mset_mget) {
    Harness h;
    CHECK_EQ(h.run({"MSET", "user", "Owais", "language", "C++", "project", "Vaderis"}), OK);
    CHECK_EQ(h.run({"MGET", "user", "language", "project"}),
             std::string("*3\r\n") + bulk("Owais") + bulk("C++") + bulk("Vaderis"));
    CHECK_EQ(h.run({"MGET", "user", "missing"}), std::string("*2\r\n") + bulk("Owais") + NIL);
    h.run({"RPUSH", "list", "x"});
    CHECK_EQ(h.run({"MGET", "list"}), std::string("*1\r\n") + NIL);  // wrong type reads as nil
}

TEST(cmd_append_preserves_ttl) {
    Harness h;
    CHECK_EQ(h.run({"SET", "s", "Hello"}), OK);
    CHECK_EQ(h.run({"APPEND", "s", " World"}), integer(11));
    CHECK_EQ(h.run({"APPEND", "s", ""}), integer(11));
    CHECK_EQ(h.run({"APPEND", "fresh", "Owais"}), integer(5));
    CHECK_EQ(h.run({"EXPIRE", "s", "30"}), integer(1));
    CHECK_EQ(h.run({"APPEND", "s", "!"}), integer(12));
    CHECK_EQ(h.run({"TTL", "s"}), integer(30));
    CHECK_EQ(h.run({"GET", "s"}), bulk("Hello World!"));
}

TEST(cmd_incr_decr_family) {
    Harness h;
    CHECK_EQ(h.run({"SET", "counter", "10"}), OK);
    CHECK_EQ(h.run({"INCR", "counter"}), integer(11));
    CHECK_EQ(h.run({"DECR", "counter"}), integer(10));
    CHECK_EQ(h.run({"INCRBY", "counter", "5"}), integer(15));
    CHECK_EQ(h.run({"DECRBY", "counter", "20"}), integer(-5));
    CHECK_EQ(h.run({"INCR", "new_counter"}), integer(1));
    CHECK_EQ(h.run({"DECR", "another"}), integer(-1));

    CHECK_EQ(h.run({"EXPIRE", "counter", "50"}), integer(1));
    CHECK_EQ(h.run({"INCR", "counter"}), integer(-4));
    CHECK_EQ(h.run({"TTL", "counter"}), integer(50));  // INCR keeps the TTL
}

TEST(cmd_incr_rejects_non_integers_and_overflow) {
    Harness h;
    const std::string notInt = "-ERR value is not an integer or out of range\r\n";
    for (const char* value : {"hello", " 10", "10 ", "+10", "010", "1.5", "", "-0"}) {
        h.run({"SET", "bad", value});
        CHECK_EQ(h.run({"INCR", "bad"}), notInt);
        CHECK_EQ(h.run({"GET", "bad"}), bulk(value));  // unchanged
    }
    CHECK_EQ(h.run({"SET", "max", "9223372036854775807"}), OK);
    CHECK(startsWith(h.run({"INCR", "max"}), "-ERR increment or decrement would overflow"));
    CHECK_EQ(h.run({"SET", "min", "-9223372036854775808"}), OK);
    CHECK(startsWith(h.run({"DECR", "min"}), "-ERR increment or decrement would overflow"));
    CHECK_EQ(h.run({"INCRBY", "x", "abc"}), notInt);
    CHECK_EQ(h.run({"DECRBY", "x", "-9223372036854775808"}), notInt);
    CHECK_EQ(h.run({"INCRBY", "x", "-9223372036854775808"}), integer(-9223372036854775807LL - 1));
}

// --- keys & expiration -------------------------------------------------------

TEST(cmd_exists_counts_duplicates_and_keys_globs) {
    Harness h;
    h.run({"MSET", "language", "C++", "project", "Vaderis", "user:1", "a", "user:2", "b"});
    CHECK_EQ(h.run({"EXISTS", "name", "language", "missing"}), integer(1));
    CHECK_EQ(h.run({"EXISTS", "language", "language"}), integer(2));
    CHECK_EQ(h.run({"KEYS", "language"}), std::string("*1\r\n") + bulk("language"));
    CHECK_EQ(h.run({"KEYS", "missing"}), std::string("*0\r\n"));

    const std::string users = h.run({"KEYS", "user:*"});
    CHECK(startsWith(users, "*2\r\n"));
    CHECK(users.find("user:1") != std::string::npos && users.find("user:2") != std::string::npos);
    CHECK(startsWith(h.run({"KEYS", "*"}), "*4\r\n"));
}

TEST(cmd_type) {
    Harness h;
    h.run({"SET", "s", "v"});
    h.run({"LPUSH", "l", "v"});
    h.run({"SADD", "st", "v"});
    h.run({"HSET", "h", "f", "v"});
    CHECK_EQ(h.run({"TYPE", "s"}), std::string("+string\r\n"));
    CHECK_EQ(h.run({"TYPE", "l"}), std::string("+list\r\n"));
    CHECK_EQ(h.run({"TYPE", "st"}), std::string("+set\r\n"));
    CHECK_EQ(h.run({"TYPE", "h"}), std::string("+hash\r\n"));
    CHECK_EQ(h.run({"TYPE", "nothing"}), std::string("+none\r\n"));
}

TEST(cmd_expire_ttl_persist_lifecycle) {
    Harness h;
    CHECK_EQ(h.run({"EXPIRE", "missing", "5"}), integer(0));
    CHECK_EQ(h.run({"TTL", "missing"}), integer(-2));
    CHECK_EQ(h.run({"PTTL", "missing"}), integer(-2));

    h.run({"SET", "temporary", "hello"});
    CHECK_EQ(h.run({"TTL", "temporary"}), integer(-1));
    CHECK_EQ(h.run({"EXPIRE", "temporary", "5"}), integer(1));
    CHECK_EQ(h.run({"TTL", "temporary"}), integer(5));
    h.now += 2400;
    CHECK_EQ(h.run({"TTL", "temporary"}), integer(3));    // 2.6 s rounds to 3
    CHECK_EQ(h.run({"PTTL", "temporary"}), integer(2600));
    h.now += 2600;
    CHECK_EQ(h.run({"GET", "temporary"}), NIL);
    CHECK_EQ(h.run({"TTL", "temporary"}), integer(-2));
    CHECK_EQ(h.run({"EXISTS", "temporary"}), integer(0));
    CHECK_EQ(h.run({"DEL", "temporary"}), integer(0));

    h.run({"SET", "p", "v"});
    CHECK_EQ(h.run({"PERSIST", "p"}), integer(0));        // no TTL to remove
    h.run({"PEXPIRE", "p", "100"});
    CHECK_EQ(h.run({"PERSIST", "p"}), integer(1));
    h.now += 1000;
    CHECK_EQ(h.run({"GET", "p"}), bulk("v"));
    CHECK_EQ(h.run({"PERSIST", "nothing"}), integer(0));
}

TEST(cmd_expire_edge_cases) {
    Harness h;
    h.run({"SET", "instant", "value"});
    CHECK_EQ(h.run({"EXPIRE", "instant", "0"}), integer(1));
    CHECK_EQ(h.run({"GET", "instant"}), NIL);
    h.run({"SET", "neg", "value"});
    CHECK_EQ(h.run({"EXPIRE", "neg", "-10"}), integer(1));
    CHECK_EQ(h.run({"EXISTS", "neg"}), integer(0));

    h.run({"SET", "k", "v"});
    CHECK(startsWith(h.run({"EXPIRE", "k", "abc"}), "-ERR value is not an integer"));
    CHECK(startsWith(h.run({"EXPIRE", "k", "9223372036854775807"}), "-ERR invalid expire time"));
    CHECK_EQ(h.run({"TTL", "k"}), integer(-1));  // failed EXPIRE leaves the key untouched

    // Re-setting an expired key creates a fresh persistent key.
    h.run({"SET", "e", "1", "PX", "10"});
    h.now += 10;
    CHECK_EQ(h.run({"SETNX", "e", "2"}), integer(1));
    CHECK_EQ(h.run({"TTL", "e"}), integer(-1));
}

TEST(cmd_expired_keys_hidden_from_keys_dbsize_and_type) {
    Harness h;
    h.run({"SET", "a", "1"});
    h.run({"SET", "b", "1", "PX", "5"});
    h.now += 5;
    CHECK_EQ(h.run({"KEYS", "*"}), std::string("*1\r\n") + bulk("a"));
    CHECK_EQ(h.run({"DBSIZE"}), integer(1));
    CHECK_EQ(h.run({"TYPE", "b"}), std::string("+none\r\n"));
}

// --- lists ------------------------------------------------------------------

TEST(cmd_list_push_pop_range) {
    Harness h;
    CHECK_EQ(h.run({"RPUSH", "l", "a", "b", "c"}), integer(3));
    CHECK_EQ(h.run({"LPUSH", "l", "z", "y"}), integer(5));  // y z a b c
    CHECK_EQ(h.run({"LRANGE", "l", "0", "-1"}),
             std::string("*5\r\n") + bulk("y") + bulk("z") + bulk("a") + bulk("b") + bulk("c"));
    CHECK_EQ(h.run({"LRANGE", "l", "-2", "100"}), std::string("*2\r\n") + bulk("b") + bulk("c"));
    CHECK_EQ(h.run({"LRANGE", "l", "3", "1"}), std::string("*0\r\n"));
    CHECK_EQ(h.run({"LRANGE", "missing", "0", "-1"}), std::string("*0\r\n"));
    CHECK_EQ(h.run({"LLEN", "l"}), integer(5));
    CHECK_EQ(h.run({"LINDEX", "l", "0"}), bulk("y"));
    CHECK_EQ(h.run({"LINDEX", "l", "-1"}), bulk("c"));
    CHECK_EQ(h.run({"LINDEX", "l", "99"}), NIL);
    CHECK_EQ(h.run({"LSET", "l", "1", "Z"}), OK);
    CHECK_EQ(h.run({"LPOP", "l"}), bulk("y"));
    CHECK_EQ(h.run({"RPOP", "l"}), bulk("c"));
    CHECK_EQ(h.run({"LPOP", "l", "2"}), std::string("*2\r\n") + bulk("Z") + bulk("a"));
    CHECK_EQ(h.run({"RPOP", "l", "10"}), std::string("*1\r\n") + bulk("b"));
    CHECK_EQ(h.run({"EXISTS", "l"}), integer(0));  // empty lists are deleted
    CHECK_EQ(h.run({"LPOP", "l"}), NIL);
    CHECK_EQ(h.run({"LPOP", "l", "2"}), std::string("*-1\r\n"));
}

TEST(cmd_list_errors) {
    Harness h;
    h.run({"SET", "s", "v"});
    CHECK_EQ(h.run({"LPUSH", "s", "x"}), WRONGTYPE);
    CHECK_EQ(h.run({"LRANGE", "s", "0", "1"}), WRONGTYPE);
    CHECK_EQ(h.run({"LSET", "missing", "0", "x"}), std::string("-ERR no such key\r\n"));
    h.run({"RPUSH", "l", "a"});
    CHECK_EQ(h.run({"LSET", "l", "5", "x"}), std::string("-ERR index out of range\r\n"));
    CHECK(isError(h.run({"LPOP", "l", "-1"})));
    CHECK(isError(h.run({"LRANGE", "l", "a", "b"})));
    CHECK(isError(h.run({"LPOP", "l", "1", "extra"})));
    CHECK_EQ(h.run({"LLEN", "l"}), integer(1));
}

// --- sets -------------------------------------------------------------------

TEST(cmd_set_commands) {
    Harness h;
    CHECK_EQ(h.run({"SADD", "s", "a", "b", "a"}), integer(2));
    CHECK_EQ(h.run({"SADD", "s", "b", "c"}), integer(1));
    CHECK_EQ(h.run({"SCARD", "s"}), integer(3));
    CHECK_EQ(h.run({"SISMEMBER", "s", "a"}), integer(1));
    CHECK_EQ(h.run({"SISMEMBER", "s", "zz"}), integer(0));
    const std::string members = h.run({"SMEMBERS", "s"});
    CHECK(startsWith(members, "*3\r\n"));
    CHECK_EQ(h.run({"SREM", "s", "a", "zz"}), integer(1));
    CHECK_EQ(h.run({"SREM", "s", "b", "c"}), integer(2));
    CHECK_EQ(h.run({"EXISTS", "s"}), integer(0));
    CHECK_EQ(h.run({"SMEMBERS", "s"}), std::string("*0\r\n"));
    CHECK_EQ(h.run({"SCARD", "s"}), integer(0));
    h.run({"SET", "str", "v"});
    CHECK_EQ(h.run({"SADD", "str", "x"}), WRONGTYPE);
}

// --- hashes -----------------------------------------------------------------

TEST(cmd_hash_commands) {
    Harness h;
    CHECK_EQ(h.run({"HSET", "h", "name", "Owais", "lang", "C++"}), integer(2));
    CHECK_EQ(h.run({"HSET", "h", "name", "M", "year", "2026"}), integer(1));
    CHECK_EQ(h.run({"HGET", "h", "name"}), bulk("M"));
    CHECK_EQ(h.run({"HGET", "h", "nope"}), NIL);
    CHECK_EQ(h.run({"HGET", "missing", "f"}), NIL);
    CHECK_EQ(h.run({"HLEN", "h"}), integer(3));
    CHECK_EQ(h.run({"HEXISTS", "h", "lang"}), integer(1));
    CHECK(startsWith(h.run({"HGETALL", "h"}), "*6\r\n"));
    CHECK(startsWith(h.run({"HKEYS", "h"}), "*3\r\n"));
    CHECK(startsWith(h.run({"HVALS", "h"}), "*3\r\n"));
    CHECK_EQ(h.run({"HDEL", "h", "name", "lang", "nope"}), integer(2));
    CHECK_EQ(h.run({"HDEL", "h", "year"}), integer(1));
    CHECK_EQ(h.run({"EXISTS", "h"}), integer(0));
    CHECK(isError(h.run({"HSET", "h", "f"})));
    CHECK(isError(h.run({"HSET", "h", "f", "v", "g"})));
    h.run({"SET", "s", "v"});
    CHECK_EQ(h.run({"HGET", "s", "f"}), WRONGTYPE);
    CHECK_EQ(h.run({"GET", "h2"}), NIL);
    h.run({"HSET", "h2", "f", "v"});
    CHECK_EQ(h.run({"GET", "h2"}), WRONGTYPE);
    CHECK_EQ(h.run({"APPEND", "h2", "x"}), WRONGTYPE);
    CHECK_EQ(h.run({"SET", "h2", "plain"}), OK);  // SET overwrites any type
    CHECK_EQ(h.run({"TYPE", "h2"}), std::string("+string\r\n"));
}

// --- databases & server -----------------------------------------------------

TEST(cmd_select_isolates_databases_and_flush) {
    Harness h;
    h.run({"SET", "k", "db0"});
    CHECK_EQ(h.run({"SELECT", "1"}), OK);
    CHECK_EQ(h.run({"GET", "k"}), NIL);
    h.run({"SET", "k", "db1"});
    CHECK_EQ(h.run({"DBSIZE"}), integer(1));
    CHECK_EQ(h.run({"SELECT", "4"}), std::string("-ERR DB index is out of range\r\n"));
    CHECK(isError(h.run({"SELECT", "-1"})));
    CHECK(isError(h.run({"SELECT", "x"})));
    CHECK_EQ(h.run({"FLUSHDB"}), OK);
    CHECK_EQ(h.run({"DBSIZE"}), integer(0));
    CHECK_EQ(h.run({"SELECT", "0"}), OK);
    CHECK_EQ(h.run({"GET", "k"}), bulk("db0"));
    h.run({"SELECT", "2"});
    h.run({"SET", "x", "y"});
    CHECK_EQ(h.run({"FLUSHALL"}), OK);
    CHECK_EQ(h.run({"DBSIZE"}), integer(0));
    h.run({"SELECT", "0"});
    CHECK_EQ(h.run({"DBSIZE"}), integer(0));
    CHECK(isError(h.run({"FLUSHDB", "NOW"})));
}

TEST(cmd_info_reports_sections) {
    Harness h;
    h.run({"SET", "a", "1"});
    h.run({"SET", "b", "1", "EX", "100"});
    const std::string info = h.run({"INFO"});
    CHECK(startsWith(info, "$"));
    CHECK(info.find("# Server") != std::string::npos);
    CHECK(info.find("vaderis_version:") != std::string::npos);
    CHECK(info.find("db0:keys=2,expires=1") != std::string::npos);
    CHECK(info.find("persistence_enabled:0") != std::string::npos);
    const std::string keyspace = h.run({"INFO", "keyspace"});
    CHECK(keyspace.find("# Server") == std::string::npos);
    CHECK(keyspace.find("db0:keys=2") != std::string::npos);
}

TEST(cmd_save_without_persistence_is_an_error) {
    Harness h;
    CHECK(startsWith(h.run({"SAVE"}), "-ERR persistence is disabled"));
}

TEST(cmd_quit_and_shutdown) {
    Harness h;
    CHECK_EQ(h.run({"QUIT"}), OK);
    CHECK(h.session.closeAfterReply);

    Harness s;
    CHECK(isError(s.run({"SHUTDOWN", "LATER"})));
    CHECK(!s.shutdownRequested);
    CHECK(startsWith(s.run({"SHUTDOWN", "SAVE"}), "-ERR persistence is disabled"));
    CHECK_EQ(s.run({"SHUTDOWN", "NOSAVE"}), OK);
    CHECK(s.shutdownRequested);
    CHECK(s.shutdownMode == commands::ShutdownMode::NoSave);
}

TEST(cmd_auth_required_when_password_set) {
    Harness h;
    h.config.password = "s3cret";
    h.session.authenticated = false;
    CHECK_EQ(h.run({"GET", "k"}), std::string("-NOAUTH Authentication required.\r\n"));
    CHECK_EQ(h.run({"PING"}), std::string("-NOAUTH Authentication required.\r\n"));
    CHECK(startsWith(h.run({"AUTH", "wrong"}), "-WRONGPASS"));
    CHECK(startsWith(h.run({"AUTH", "s3cre"}), "-WRONGPASS"));
    CHECK(startsWith(h.run({"AUTH", "admin", "s3cret"}), "-WRONGPASS"));
    CHECK_EQ(h.run({"AUTH", "s3cret"}), OK);
    CHECK_EQ(h.run({"PING"}), std::string("+PONG\r\n"));
    CHECK_EQ(h.run({"AUTH", "default", "s3cret"}), OK);

    Harness open;
    CHECK(startsWith(open.run({"AUTH", "x"}), "-ERR AUTH called without any password"));
}

TEST(cmd_stats_count_commands) {
    Harness h;
    h.run({"PING"});
    h.run({"SET", "a", "b"});
    h.run({"NOPE"});
    CHECK_EQ(h.stats.totalCommands.load(), std::uint64_t{3});
}
