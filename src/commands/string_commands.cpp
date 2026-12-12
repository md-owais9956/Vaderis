// String commands: GET SET SETNX GETSET MSET MGET APPEND STRLEN INCR DECR INCRBY DECRBY

#include <limits>
#include <optional>

#include "command_utils.hpp"

namespace vaderis::commands {
namespace {

void cmdGet(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<StringValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
    } else if (lookup.value == nullptr) {
        call.reply.nullBulk();
    } else {
        call.reply.bulk(*lookup.value);
    }
}

// SET key value [NX | XX] [EX seconds | PX milliseconds | KEEPTTL]
void cmdSet(Keyspace& keyspace, CommandCall& call) {
    bool onlyIfMissing = false;   // NX
    bool onlyIfExists = false;    // XX
    bool keepTtl = false;
    std::optional<Millis> deadline;

    for (std::size_t i = 3; i < call.args.size(); ++i) {
        const std::string option = toUpper(call.args[i]);
        if (option == "NX" && !onlyIfExists) {
            onlyIfMissing = true;
        } else if (option == "XX" && !onlyIfMissing) {
            onlyIfExists = true;
        } else if (option == "KEEPTTL" && !deadline) {
            keepTtl = true;
        } else if ((option == "EX" || option == "PX") && !deadline && !keepTtl && i + 1 < call.args.size()) {
            const auto amount = parseInt64(call.args[++i]);
            if (!amount) {
                call.reply.error(kErrNotInteger);
                return;
            }
            const Millis unit = option == "EX" ? 1000 : 1;
            if (*amount <= 0 || *amount > (std::numeric_limits<Millis>::max() - call.now) / unit) {
                call.reply.error("ERR invalid expire time in 'set' command");
                return;
            }
            deadline = call.now + *amount * unit;
        } else {
            call.reply.error(kErrSyntax);
            return;
        }
    }

    const std::string& key = call.args[1];
    Entry* existing = keyspace.find(key, call.now);
    if ((onlyIfMissing && existing != nullptr) || (onlyIfExists && existing == nullptr)) {
        call.reply.nullBulk();
        return;
    }

    if (keepTtl && existing != nullptr) {
        existing->value = call.args[2];  // replaces any type, keeps the deadline
    } else {
        keyspace.set(key, call.args[2]);  // clears any previous expiry
        if (deadline) {
            keyspace.setExpiry(key, *deadline);
        }
    }
    call.reply.ok();
}

void cmdSetnx(Keyspace& keyspace, CommandCall& call) {
    if (keyspace.find(call.args[1], call.now) != nullptr) {
        call.reply.integer(0);
        return;
    }
    keyspace.set(call.args[1], call.args[2]);
    call.reply.integer(1);
}

void cmdGetset(Keyspace& keyspace, CommandCall& call) {
    const std::string& key = call.args[1];
    const auto lookup = lookupWrite<StringValue>(keyspace, key, call.now, false);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        call.reply.nullBulk();
    } else {
        call.reply.bulk(*lookup.value);
    }
    keyspace.set(key, call.args[2]);  // like SET: discards the old TTL
}

void cmdMset(Keyspace& keyspace, CommandCall& call) {
    if (call.args.size() % 2 == 0) {
        replyWrongArgs(call);
        return;
    }
    for (std::size_t i = 1; i < call.args.size(); i += 2) {
        keyspace.set(call.args[i], call.args[i + 1]);
    }
    call.reply.ok();
}

void cmdMget(const Keyspace& keyspace, CommandCall& call) {
    call.reply.arrayHeader(call.args.size() - 1);
    for (std::size_t i = 1; i < call.args.size(); ++i) {
        // Non-string keys read as nil (Redis behaviour), not as an error.
        const auto lookup = lookupRead<StringValue>(keyspace, call.args[i], call.now);
        if (lookup.value == nullptr) {
            call.reply.nullBulk();
        } else {
            call.reply.bulk(*lookup.value);
        }
    }
}

void cmdAppend(Keyspace& keyspace, CommandCall& call) {
    // Appending keeps the key's TTL because the entry is modified in place.
    const auto lookup = lookupWrite<StringValue>(keyspace, call.args[1], call.now, true);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    lookup.value->append(call.args[2]);
    call.reply.integer(static_cast<long long>(lookup.value->size()));
}

void cmdStrlen(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<StringValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    call.reply.integer(lookup.value == nullptr ? 0 : static_cast<long long>(lookup.value->size()));
}

void incrementBy(Keyspace& keyspace, CommandCall& call, long long delta) {
    const std::string& key = call.args[1];
    const auto existing = lookupWrite<StringValue>(keyspace, key, call.now, false);
    if (existing.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }

    long long current = 0;
    if (existing.value != nullptr) {
        const auto parsed = parseInt64(*existing.value);
        if (!parsed) {
            call.reply.error(kErrNotInteger);  // value left unchanged
            return;
        }
        current = *parsed;
    }

    constexpr long long kMax = std::numeric_limits<long long>::max();
    constexpr long long kMin = std::numeric_limits<long long>::min();
    if ((delta > 0 && current > kMax - delta) || (delta < 0 && current < kMin - delta)) {
        call.reply.error("ERR increment or decrement would overflow");
        return;
    }

    const long long result = current + delta;
    if (existing.value != nullptr) {
        *existing.value = std::to_string(result);  // in place: TTL preserved
    } else {
        keyspace.set(key, std::to_string(result));
    }
    call.reply.integer(result);
}

void cmdIncr(Keyspace& keyspace, CommandCall& call) { incrementBy(keyspace, call, 1); }
void cmdDecr(Keyspace& keyspace, CommandCall& call) { incrementBy(keyspace, call, -1); }

void cmdIncrby(Keyspace& keyspace, CommandCall& call) {
    const auto delta = parseInt64(call.args[2]);
    if (!delta) {
        call.reply.error(kErrNotInteger);
        return;
    }
    incrementBy(keyspace, call, *delta);
}

void cmdDecrby(Keyspace& keyspace, CommandCall& call) {
    const auto delta = parseInt64(call.args[2]);
    if (!delta || *delta == std::numeric_limits<long long>::min()) {
        call.reply.error(kErrNotInteger);  // cannot be negated
        return;
    }
    incrementBy(keyspace, call, -*delta);
}

} // namespace

void registerStringCommands(CommandTable& table) {
    table.add({"GET", 2, 0, ReadHandler{cmdGet}, kFlagNone});
    table.add({"SET", -3, 0, WriteHandler{cmdSet}, kFlagNone});
    table.add({"SETNX", 3, 0, WriteHandler{cmdSetnx}, kFlagNone});
    table.add({"GETSET", 3, 0, WriteHandler{cmdGetset}, kFlagNone});
    table.add({"MSET", -3, 0, WriteHandler{cmdMset}, kFlagNone});
    table.add({"MGET", -2, 0, ReadHandler{cmdMget}, kFlagNone});
    table.add({"APPEND", 3, 0, WriteHandler{cmdAppend}, kFlagNone});
    table.add({"STRLEN", 2, 0, ReadHandler{cmdStrlen}, kFlagNone});
    table.add({"INCR", 2, 0, WriteHandler{cmdIncr}, kFlagNone});
    table.add({"DECR", 2, 0, WriteHandler{cmdDecr}, kFlagNone});
    table.add({"INCRBY", 3, 0, WriteHandler{cmdIncrby}, kFlagNone});
    table.add({"DECRBY", 3, 0, WriteHandler{cmdDecrby}, kFlagNone});
}

} // namespace vaderis::commands
