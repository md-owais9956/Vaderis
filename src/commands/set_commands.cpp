// Set commands: SADD SREM SMEMBERS SISMEMBER SCARD
// Sets are std::unordered_set<std::string>; member order is unspecified.

#include "command_utils.hpp"

namespace vaderis::commands {
namespace {

void cmdSadd(Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupWrite<SetValue>(keyspace, call.args[1], call.now, true);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    long long added = 0;
    for (std::size_t i = 2; i < call.args.size(); ++i) {
        if (lookup.value->insert(call.args[i]).second) {
            ++added;
        }
    }
    call.reply.integer(added);
}

void cmdSrem(Keyspace& keyspace, CommandCall& call) {
    const std::string& key = call.args[1];
    const auto lookup = lookupWrite<SetValue>(keyspace, key, call.now, false);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    long long removed = 0;
    if (lookup.value != nullptr) {
        for (std::size_t i = 2; i < call.args.size(); ++i) {
            removed += static_cast<long long>(lookup.value->erase(call.args[i]));
        }
        keyspace.removeIfEmpty(key);
    }
    call.reply.integer(removed);
}

void cmdSmembers(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<SetValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        call.reply.arrayHeader(0);
        return;
    }
    call.reply.arrayHeader(lookup.value->size());
    for (const auto& member : *lookup.value) {
        call.reply.bulk(member);
    }
}

void cmdSismember(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<SetValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    const bool member = lookup.value != nullptr && lookup.value->count(call.args[2]) > 0;
    call.reply.integer(member ? 1 : 0);
}

void cmdScard(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<SetValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    call.reply.integer(lookup.value == nullptr ? 0 : static_cast<long long>(lookup.value->size()));
}

} // namespace

void registerSetCommands(CommandTable& table) {
    table.add({"SADD", -3, 0, WriteHandler{cmdSadd}, kFlagNone});
    table.add({"SREM", -3, 0, WriteHandler{cmdSrem}, kFlagNone});
    table.add({"SMEMBERS", 2, 0, ReadHandler{cmdSmembers}, kFlagNone});
    table.add({"SISMEMBER", 3, 0, ReadHandler{cmdSismember}, kFlagNone});
    table.add({"SCARD", 2, 0, ReadHandler{cmdScard}, kFlagNone});
}

} // namespace vaderis::commands
