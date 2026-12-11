#pragma once

#include <functional>
#include <string>
#include <vector>

#include "commands/session.hpp"
#include "core/config.hpp"
#include "core/stats.hpp"
#include "core/time.hpp"
#include "database/database.hpp"
#include "protocol/resp_writer.hpp"

namespace vaderis::persistence {
class SnapshotManager;
}

namespace vaderis::commands {

enum class ShutdownMode { Default, Save, NoSave };

// Services shared by all connections. Owned by the Application.
struct CommandEnvironment {
    Database& database;
    const ServerConfig& config;
    ServerStats& stats;
    ClockFn clock;
    persistence::SnapshotManager* snapshots = nullptr;        // null when persistence is disabled
    std::function<void(ShutdownMode)> requestShutdown;         // empty = SHUTDOWN unsupported
};

// Everything one command invocation can see.
struct CommandCall {
    const std::vector<std::string>& args;
    protocol::RespWriter& reply;
    Session& session;
    CommandEnvironment& env;
    Millis now;
};

} // namespace vaderis::commands
