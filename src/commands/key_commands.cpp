// Generic key commands: DEL EXISTS KEYS TYPE EXPIRE PEXPIRE TTL PTTL PERSIST

#include <limits>
#include <vector>

#include "command_utils.hpp"
#include "database/glob.hpp"

namespace vaderis::commands {
namespace {

void cmdDel(Keyspace& keyspace, CommandCall& call) {
    long long removed = 0;
    for (std::size_t i = 1; i < call.args.size(); ++i) {
        if (keyspace.remove(call.args[i], call.now)) {
            ++removed;
        }
    }
    call.reply.integer(removed);
}

void cmdExists(const Keyspace& keyspace, CommandCall& call) {
    // Like Redis, a key named several times is counted several times.
    long long count = 0;
    for (std::size_t i = 1; i < call.args.size(); ++i) {
        if (keyspace.contains(call.args[i], call.now)) {
            ++count;
        }
    }
    call.reply.integer(count);
}

void cmdKeys(const Keyspace& keyspace, CommandCall& call) {
    const std::string& pattern = call.args[1];
    std::vector<const std::string*> matches;
    keyspace.forEachLive(call.now, [&](const std::string& key, const Entry&) {
        if (globMatch(pattern, key)) {
            matches.push_back(&key);
        }
    });
    call.reply.arrayHeader(matches.size());
    for (const std::string* key : matches) {
        call.reply.bulk(*key);
    }
}

void cmdType(const Keyspace& keyspace, CommandCall& call) {
    const Entry* entry = keyspace.peek(call.args[1], call.now);
    call.reply.simple(entry == nullptr ? "none" : typeName(typeOf(entry->value)));
}

// Shared by EXPIRE (unit = 1000 ms) and PEXPIRE (unit = 1 ms).
void expireGeneric(Keyspace& keyspace, CommandCall& call, Millis unitMillis) {
    const auto amount = parseInt64(call.args[2]);
    if (!amount) {
        call.reply.error(kErrNotInteger);
        return;
    }

    const std::string& key = call.args[1];
    if (keyspace.find(key, call.now) == nullptr) {
        call.reply.integer(0);
        return;
    }

    // A non-positive timeout means the key is already expired: delete it now.
    if (*amount <= 0) {
        keyspace.remove(key, call.now);
        call.reply.integer(1);
        return;
    }

    const Millis maxMillis = std::numeric_limits<Millis>::max();
    if (*amount > (maxMillis - call.now) / unitMillis) {
        call.reply.error("ERR invalid expire time in '" + toLower(call.args[0]) + "' command");
        return;
    }

    keyspace.setExpiry(key, call.now + *amount * unitMillis);
    call.reply.integer(1);
}

void cmdExpire(Keyspace& keyspace, CommandCall& call) { expireGeneric(keyspace, call, 1000); }
void cmdPexpire(Keyspace& keyspace, CommandCall& call) { expireGeneric(keyspace, call, 1); }

// -2: missing, -1: no expiry, otherwise remaining time in the requested unit.
void ttlGeneric(const Keyspace& keyspace, CommandCall& call, bool inSeconds) {
    const Entry* entry = keyspace.peek(call.args[1], call.now);
    if (entry == nullptr) {
        call.reply.integer(-2);
        return;
    }
    if (!entry->hasExpiry()) {
        call.reply.integer(-1);
        return;
    }
    const Millis remaining = entry->expireAt - call.now;  // > 0 because the key is live
    // Seconds are rounded to nearest, so "EXPIRE k 5; TTL k" reports 5, not 4.
    call.reply.integer(inSeconds ? (remaining + 500) / 1000 : remaining);
}

void cmdTtl(const Keyspace& keyspace, CommandCall& call) { ttlGeneric(keyspace, call, true); }
void cmdPttl(const Keyspace& keyspace, CommandCall& call) { ttlGeneric(keyspace, call, false); }

void cmdPersist(Keyspace& keyspace, CommandCall& call) {
    const std::string& key = call.args[1];
    if (keyspace.find(key, call.now) == nullptr) {
        call.reply.integer(0);
        return;
    }
    call.reply.integer(keyspace.clearExpiry(key) ? 1 : 0);
}

} // namespace

void registerKeyCommands(CommandTable& table) {
    table.add({"DEL", -2, 0, WriteHandler{cmdDel}, kFlagNone});
    table.add({"EXISTS", -2, 0, ReadHandler{cmdExists}, kFlagNone});
    table.add({"KEYS", 2, 0, ReadHandler{cmdKeys}, kFlagNone});
    table.add({"TYPE", 2, 0, ReadHandler{cmdType}, kFlagNone});
    table.add({"EXPIRE", 3, 0, WriteHandler{cmdExpire}, kFlagNone});
    table.add({"PEXPIRE", 3, 0, WriteHandler{cmdPexpire}, kFlagNone});
    table.add({"TTL", 2, 0, ReadHandler{cmdTtl}, kFlagNone});
    table.add({"PTTL", 2, 0, ReadHandler{cmdPttl}, kFlagNone});
    table.add({"PERSIST", 2, 0, WriteHandler{cmdPersist}, kFlagNone});
}

} // namespace vaderis::commands
