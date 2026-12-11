// List commands: LPUSH RPUSH LPOP RPOP LLEN LRANGE LINDEX LSET
// Lists are std::deque<std::string>: O(1) push/pop at both ends, O(1) indexing.

#include <algorithm>

#include "command_utils.hpp"

namespace vaderis::commands {
namespace {

void pushGeneric(Keyspace& keyspace, CommandCall& call, bool front) {
    const auto lookup = lookupWrite<ListValue>(keyspace, call.args[1], call.now, true);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    for (std::size_t i = 2; i < call.args.size(); ++i) {
        if (front) {
            lookup.value->push_front(call.args[i]);
        } else {
            lookup.value->push_back(call.args[i]);
        }
    }
    call.reply.integer(static_cast<long long>(lookup.value->size()));
}

void cmdLpush(Keyspace& keyspace, CommandCall& call) { pushGeneric(keyspace, call, true); }
void cmdRpush(Keyspace& keyspace, CommandCall& call) { pushGeneric(keyspace, call, false); }

// LPOP/RPOP key [count]
void popGeneric(Keyspace& keyspace, CommandCall& call, bool front) {
    const bool withCount = call.args.size() == 3;
    long long count = 1;
    if (withCount) {
        const auto parsed = parseInt64(call.args[2]);
        if (!parsed || *parsed < 0) {
            call.reply.error("ERR value is out of range, must be positive");
            return;
        }
        count = *parsed;
    }

    const std::string& key = call.args[1];
    const auto lookup = lookupWrite<ListValue>(keyspace, key, call.now, false);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        if (withCount) {
            call.reply.nullArray();
        } else {
            call.reply.nullBulk();
        }
        return;
    }

    ListValue& list = *lookup.value;
    const auto take = static_cast<std::size_t>(std::min<long long>(count, static_cast<long long>(list.size())));
    if (withCount) {
        call.reply.arrayHeader(take);
    }
    for (std::size_t i = 0; i < take; ++i) {
        if (front) {
            call.reply.bulk(list.front());
            list.pop_front();
        } else {
            call.reply.bulk(list.back());
            list.pop_back();
        }
    }
    keyspace.removeIfEmpty(key);
}

void cmdLpop(Keyspace& keyspace, CommandCall& call) { popGeneric(keyspace, call, true); }
void cmdRpop(Keyspace& keyspace, CommandCall& call) { popGeneric(keyspace, call, false); }

void cmdLlen(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<ListValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    call.reply.integer(lookup.value == nullptr ? 0 : static_cast<long long>(lookup.value->size()));
}

void cmdLrange(const Keyspace& keyspace, CommandCall& call) {
    const auto start = parseInt64(call.args[2]);
    const auto stop = parseInt64(call.args[3]);
    if (!start || !stop) {
        call.reply.error(kErrNotInteger);
        return;
    }
    const auto lookup = lookupRead<ListValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        call.reply.arrayHeader(0);
        return;
    }

    // Negative indexes count from the end; out-of-range indexes are clamped.
    const auto length = static_cast<long long>(lookup.value->size());
    long long first = *start < 0 ? length + *start : *start;
    long long last = *stop < 0 ? length + *stop : *stop;
    first = std::max<long long>(first, 0);
    last = std::min<long long>(last, length - 1);
    if (first > last || first >= length) {
        call.reply.arrayHeader(0);
        return;
    }

    call.reply.arrayHeader(static_cast<std::size_t>(last - first + 1));
    for (long long i = first; i <= last; ++i) {
        call.reply.bulk((*lookup.value)[static_cast<std::size_t>(i)]);
    }
}

// Converts a possibly negative index; returns -1 if out of range.
long long resolveIndex(long long index, std::size_t size) {
    const auto length = static_cast<long long>(size);
    const long long resolved = index < 0 ? length + index : index;
    return resolved >= 0 && resolved < length ? resolved : -1;
}

void cmdLindex(const Keyspace& keyspace, CommandCall& call) {
    const auto index = parseInt64(call.args[2]);
    if (!index) {
        call.reply.error(kErrNotInteger);
        return;
    }
    const auto lookup = lookupRead<ListValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    const long long position = lookup.value == nullptr ? -1 : resolveIndex(*index, lookup.value->size());
    if (position < 0) {
        call.reply.nullBulk();
        return;
    }
    call.reply.bulk((*lookup.value)[static_cast<std::size_t>(position)]);
}

void cmdLset(Keyspace& keyspace, CommandCall& call) {
    const auto index = parseInt64(call.args[2]);
    if (!index) {
        call.reply.error(kErrNotInteger);
        return;
    }
    const auto lookup = lookupWrite<ListValue>(keyspace, call.args[1], call.now, false);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        call.reply.error("ERR no such key");
        return;
    }
    const long long position = resolveIndex(*index, lookup.value->size());
    if (position < 0) {
        call.reply.error("ERR index out of range");
        return;
    }
    (*lookup.value)[static_cast<std::size_t>(position)] = call.args[3];
    call.reply.ok();
}

} // namespace

void registerListCommands(CommandTable& table) {
    table.add({"LPUSH", -3, 0, WriteHandler{cmdLpush}, kFlagNone});
    table.add({"RPUSH", -3, 0, WriteHandler{cmdRpush}, kFlagNone});
    table.add({"LPOP", -2, 3, WriteHandler{cmdLpop}, kFlagNone});
    table.add({"RPOP", -2, 3, WriteHandler{cmdRpop}, kFlagNone});
    table.add({"LLEN", 2, 0, ReadHandler{cmdLlen}, kFlagNone});
    table.add({"LRANGE", 4, 0, ReadHandler{cmdLrange}, kFlagNone});
    table.add({"LINDEX", 3, 0, ReadHandler{cmdLindex}, kFlagNone});
    table.add({"LSET", 4, 0, WriteHandler{cmdLset}, kFlagNone});
}

} // namespace vaderis::commands
