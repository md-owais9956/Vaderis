#pragma once

#include <string>
#include <vector>

#include "commands/command_context.hpp"
#include "commands/command_table.hpp"

namespace vaderis::commands {

// Validates and executes parsed commands. Thread-safe: one dispatcher is
// shared by all connections (per-connection state lives in Session).
class Dispatcher {
public:
    explicit Dispatcher(CommandEnvironment& env);

    // Executes one command and appends its RESP reply to `out`.
    void execute(Session& session, const std::vector<std::string>& args, std::string& out);

    const CommandTable& table() const noexcept { return table_; }

private:
    CommandEnvironment& env_;
    const CommandTable table_;
};

} // namespace vaderis::commands
