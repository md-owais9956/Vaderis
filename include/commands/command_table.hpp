#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "commands/command_context.hpp"
#include "database/keyspace.hpp"

namespace vaderis::commands {

// Handlers are typed by the access they need, so const-correctness is enforced
// by the compiler: a read handler cannot modify the keyspace. The dispatcher
// holds the selected database's lock for the whole call.
using ReadHandler = void (*)(const Keyspace&, CommandCall&);    // const view of the selected DB
using WriteHandler = void (*)(Keyspace&, CommandCall&);         // mutable view of the selected DB
using ServerHandler = void (*)(CommandCall&);                   // no keyspace lock taken

enum CommandFlag : unsigned {
    kFlagNone = 0,
    kFlagNoAuth = 1u << 0,  // allowed before AUTH
};

struct CommandSpec {
    std::string name;   // upper case
    int arity = 0;      // > 0: exact argument count (including the name); < 0: at least -arity
    int maxArgs = 0;    // 0 = unlimited
    std::variant<ReadHandler, WriteHandler, ServerHandler> handler;
    unsigned flags = kFlagNone;
};

class CommandTable {
public:
    void add(CommandSpec spec);
    const CommandSpec* find(std::string_view upperName) const;
    std::vector<std::string> names() const;
    std::size_t size() const noexcept { return commands_.size(); }

private:
    std::unordered_map<std::string, CommandSpec> commands_;
};

// The table with every command Vaderis implements.
CommandTable buildCommandTable();

} // namespace vaderis::commands
