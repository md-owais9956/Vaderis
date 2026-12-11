// Hash commands: HSET HGET HDEL HEXISTS HGETALL HLEN HKEYS HVALS
// Hashes are std::unordered_map<std::string, std::string>; field order is unspecified.

#include "command_utils.hpp"

namespace vaderis::commands {
namespace {

void cmdHset(Keyspace& keyspace, CommandCall& call) {
    if (call.args.size() % 2 != 0) {  // HSET key field value [field value ...]
        replyWrongArgs(call);
        return;
    }
    const auto lookup = lookupWrite<HashValue>(keyspace, call.args[1], call.now, true);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    long long added = 0;
    for (std::size_t i = 2; i < call.args.size(); i += 2) {
        const auto [it, inserted] = lookup.value->insert_or_assign(call.args[i], call.args[i + 1]);
        static_cast<void>(it);
        if (inserted) {
            ++added;
        }
    }
    call.reply.integer(added);
}

void cmdHget(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<HashValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value != nullptr) {
        const auto field = lookup.value->find(call.args[2]);
        if (field != lookup.value->end()) {
            call.reply.bulk(field->second);
            return;
        }
    }
    call.reply.nullBulk();
}

void cmdHdel(Keyspace& keyspace, CommandCall& call) {
    const std::string& key = call.args[1];
    const auto lookup = lookupWrite<HashValue>(keyspace, key, call.now, false);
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

void cmdHexists(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<HashValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    const bool exists = lookup.value != nullptr && lookup.value->count(call.args[2]) > 0;
    call.reply.integer(exists ? 1 : 0);
}

enum class HashPart { Both, Keys, Values };

void replyHash(const Keyspace& keyspace, CommandCall& call, HashPart part) {
    const auto lookup = lookupRead<HashValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    if (lookup.value == nullptr) {
        call.reply.arrayHeader(0);
        return;
    }
    const std::size_t perField = part == HashPart::Both ? 2 : 1;
    call.reply.arrayHeader(lookup.value->size() * perField);
    for (const auto& [field, value] : *lookup.value) {
        if (part != HashPart::Values) call.reply.bulk(field);
        if (part != HashPart::Keys) call.reply.bulk(value);
    }
}

void cmdHgetall(const Keyspace& keyspace, CommandCall& call) { replyHash(keyspace, call, HashPart::Both); }
void cmdHkeys(const Keyspace& keyspace, CommandCall& call) { replyHash(keyspace, call, HashPart::Keys); }
void cmdHvals(const Keyspace& keyspace, CommandCall& call) { replyHash(keyspace, call, HashPart::Values); }

void cmdHlen(const Keyspace& keyspace, CommandCall& call) {
    const auto lookup = lookupRead<HashValue>(keyspace, call.args[1], call.now);
    if (lookup.wrongType) {
        call.reply.error(kErrWrongType);
        return;
    }
    call.reply.integer(lookup.value == nullptr ? 0 : static_cast<long long>(lookup.value->size()));
}

} // namespace

void registerHashCommands(CommandTable& table) {
    table.add({"HSET", -4, 0, WriteHandler{cmdHset}, kFlagNone});
    table.add({"HGET", 3, 0, ReadHandler{cmdHget}, kFlagNone});
    table.add({"HDEL", -3, 0, WriteHandler{cmdHdel}, kFlagNone});
    table.add({"HEXISTS", 3, 0, ReadHandler{cmdHexists}, kFlagNone});
    table.add({"HGETALL", 2, 0, ReadHandler{cmdHgetall}, kFlagNone});
    table.add({"HLEN", 2, 0, ReadHandler{cmdHlen}, kFlagNone});
    table.add({"HKEYS", 2, 0, ReadHandler{cmdHkeys}, kFlagNone});
    table.add({"HVALS", 2, 0, ReadHandler{cmdHvals}, kFlagNone});
}

} // namespace vaderis::commands
