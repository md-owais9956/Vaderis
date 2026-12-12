// Connection and server commands:
// PING ECHO QUIT AUTH SELECT DBSIZE FLUSHDB FLUSHALL INFO SAVE LASTSAVE SHUTDOWN

#include <algorithm>
#include <sstream>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "command_utils.hpp"
#include "persistence/snapshot_manager.hpp"

namespace vaderis::commands {
namespace {

void cmdPing(CommandCall& call) {
    if (call.args.size() == 1) {
        call.reply.simple("PONG");
    } else {
        call.reply.bulk(call.args[1]);
    }
}

void cmdEcho(CommandCall& call) { call.reply.bulk(call.args[1]); }

void cmdQuit(CommandCall& call) {
    call.reply.ok();
    call.session.closeAfterReply = true;
}

// Compares in time independent of where the first difference is, so response
// timing does not reveal how much of a guessed password was correct.
bool constantTimeEquals(const std::string& a, const std::string& b) {
    const std::size_t length = std::max(a.size(), b.size());
    unsigned difference = a.size() == b.size() ? 0u : 1u;
    for (std::size_t i = 0; i < length; ++i) {
        const auto x = static_cast<unsigned char>(i < a.size() ? a[i] : 0);
        const auto y = static_cast<unsigned char>(i < b.size() ? b[i] : 0);
        difference |= static_cast<unsigned>(x ^ y);
    }
    return difference == 0;
}

// AUTH password  |  AUTH default password
void cmdAuth(CommandCall& call) {
    const std::string& configured = call.env.config.password;
    if (configured.empty()) {
        call.reply.error("ERR AUTH called without any password configured. Set VADERIS_PASSWORD to enable it.");
        return;
    }
    if (call.args.size() == 3 && call.args[1] != "default") {
        call.reply.error("WRONGPASS invalid username-password pair or user is disabled.");
        return;
    }
    const std::string& supplied = call.args.back();
    if (!constantTimeEquals(supplied, configured)) {
        call.session.authenticated = false;
        call.reply.error("WRONGPASS invalid username-password pair or user is disabled.");
        return;
    }
    call.session.authenticated = true;
    call.reply.ok();
}

void cmdSelect(CommandCall& call) {
    const auto index = parseInt64(call.args[1]);
    if (!index) {
        call.reply.error(kErrNotInteger);
        return;
    }
    if (*index < 0 || static_cast<unsigned long long>(*index) >= call.env.database.count()) {
        call.reply.error("ERR DB index is out of range");
        return;
    }
    call.session.databaseIndex = static_cast<std::size_t>(*index);
    call.reply.ok();
}

void cmdDbsize(const Keyspace& keyspace, CommandCall& call) {
    call.reply.integer(static_cast<long long>(keyspace.liveSize(call.now)));
}

bool validFlushMode(CommandCall& call) {
    if (call.args.size() == 2) {
        const std::string mode = toUpper(call.args[1]);
        if (mode != "SYNC" && mode != "ASYNC") {
            call.reply.error(kErrSyntax);
            return false;
        }
    }
    return true;
}

// FLUSHDB [ASYNC|SYNC] - both modes flush synchronously.
void cmdFlushdb(Keyspace& keyspace, CommandCall& call) {
    if (!validFlushMode(call)) return;
    keyspace.clear();
    call.reply.ok();
}

void cmdFlushall(CommandCall& call) {
    if (!validFlushMode(call)) return;
    call.env.database.clearAll();
    if (call.env.snapshots != nullptr) {
        call.env.snapshots->recordChanges();
    }
    call.reply.ok();
}

std::string buildInfo(CommandCall& call, const std::string& section) {
    const bool all = section.empty() || section == "all" || section == "everything" || section == "default";
    const auto include = [&](const char* name) { return all || section == name; };
    const ServerStats& stats = call.env.stats;
    const ServerConfig& config = call.env.config;
    std::ostringstream out;

    if (include("server")) {
#ifdef _WIN32
        const char* os = "Windows";
        const long long pid = _getpid();
#else
        const char* os = "POSIX";
        const long long pid = static_cast<long long>(::getpid());
#endif
        out << "# Server\r\n"
            << "vaderis_version:" << VADERIS_VERSION << "\r\n"
            << "os:" << os << "\r\n"
            << "arch_bits:" << sizeof(void*) * 8 << "\r\n"
            << "process_id:" << pid << "\r\n"
            << "tcp_port:" << stats.tcpPort.load() << "\r\n"
            << "uptime_in_seconds:" << (call.now - stats.startTimeMillis) / 1000 << "\r\n"
            << "concurrency_model:thread-per-connection\r\n\r\n";
    }
    if (include("clients")) {
        out << "# Clients\r\n"
            << "connected_clients:" << stats.connectedClients.load() << "\r\n"
            << "max_clients:" << config.maxClients << "\r\n\r\n";
    }
    if (include("persistence")) {
        const auto* snapshots = call.env.snapshots;
        out << "# Persistence\r\n"
            << "persistence_enabled:" << (snapshots != nullptr ? 1 : 0) << "\r\n";
        if (snapshots != nullptr) {
            out << "snapshot_path:" << snapshots->path().string() << "\r\n"
                << "changes_since_last_save:" << snapshots->changesSinceLastSave() << "\r\n"
                << "last_save_time:" << snapshots->lastSaveTime() / 1000 << "\r\n"
                << "last_save_status:" << (snapshots->lastSaveSucceeded() ? "ok" : "err") << "\r\n"
                << "save_interval_seconds:" << config.saveIntervalSeconds << "\r\n";
        }
        out << "\r\n";
    }

    std::uint64_t expiredKeys = 0;
    std::ostringstream keyspaceLines;
    for (std::size_t i = 0; i < call.env.database.count(); ++i) {
        call.env.database.read(i, [&](const Keyspace& keyspace) {
            expiredKeys += keyspace.expiredKeysRemoved();
            const std::size_t keys = keyspace.liveSize(call.now);
            if (keys > 0) {
                keyspaceLines << "db" << i << ":keys=" << keys
                              << ",expires=" << keyspace.liveExpiringCount(call.now) << "\r\n";
            }
        });
    }

    if (include("stats")) {
        out << "# Stats\r\n"
            << "total_connections_received:" << stats.totalConnections.load() << "\r\n"
            << "rejected_connections:" << stats.rejectedConnections.load() << "\r\n"
            << "total_commands_processed:" << stats.totalCommands.load() << "\r\n"
            << "protocol_errors:" << stats.protocolErrors.load() << "\r\n"
            << "expired_keys:" << expiredKeys << "\r\n\r\n";
    }
    if (include("keyspace")) {
        out << "# Keyspace\r\n" << keyspaceLines.str();
    }
    return out.str();
}

void cmdInfo(CommandCall& call) {
    const std::string section = call.args.size() == 2 ? toLower(call.args[1]) : std::string();
    call.reply.bulk(buildInfo(call, section));
}

void cmdSave(CommandCall& call) {
    if (call.env.snapshots == nullptr) {
        call.reply.error("ERR persistence is disabled (set persistence yes)");
        return;
    }
    const persistence::SaveResult result = call.env.snapshots->save();
    if (result.ok) {
        call.reply.ok();
    } else {
        call.reply.error("ERR " + result.message);
    }
}

void cmdLastsave(CommandCall& call) {
    if (call.env.snapshots == nullptr) {
        call.reply.integer(call.env.stats.startTimeMillis / 1000);
        return;
    }
    call.reply.integer(call.env.snapshots->lastSaveTime() / 1000);
}

// SHUTDOWN [NOSAVE|SAVE]
// Replies +OK, closes this connection and starts a graceful shutdown. The
// final snapshot (unless NOSAVE) is written by the application while stopping.
void cmdShutdown(CommandCall& call) {
    if (!call.env.requestShutdown) {
        call.reply.error("ERR SHUTDOWN is not available");
        return;
    }
    ShutdownMode mode = ShutdownMode::Default;
    if (call.args.size() == 2) {
        const std::string option = toUpper(call.args[1]);
        if (option == "SAVE") {
            mode = ShutdownMode::Save;
        } else if (option == "NOSAVE") {
            mode = ShutdownMode::NoSave;
        } else {
            call.reply.error(kErrSyntax);
            return;
        }
    }
    if (mode == ShutdownMode::Save && call.env.snapshots == nullptr) {
        call.reply.error("ERR persistence is disabled; cannot SHUTDOWN SAVE");
        return;
    }
    call.env.requestShutdown(mode);
    call.session.closeAfterReply = true;
    call.reply.ok();
}

} // namespace

void registerServerCommands(CommandTable& table) {
    table.add({"PING", -1, 2, ServerHandler{cmdPing}, kFlagNone});
    table.add({"ECHO", 2, 0, ServerHandler{cmdEcho}, kFlagNone});
    table.add({"QUIT", -1, 0, ServerHandler{cmdQuit}, kFlagNoAuth});
    table.add({"AUTH", -2, 3, ServerHandler{cmdAuth}, kFlagNoAuth});
    table.add({"SELECT", 2, 0, ServerHandler{cmdSelect}, kFlagNone});
    table.add({"DBSIZE", 1, 0, ReadHandler{cmdDbsize}, kFlagNone});
    table.add({"FLUSHDB", -1, 2, WriteHandler{cmdFlushdb}, kFlagNone});
    table.add({"FLUSHALL", -1, 2, ServerHandler{cmdFlushall}, kFlagNone});
    table.add({"INFO", -1, 2, ServerHandler{cmdInfo}, kFlagNone});
    table.add({"SAVE", 1, 0, ServerHandler{cmdSave}, kFlagNone});
    table.add({"LASTSAVE", 1, 0, ServerHandler{cmdLastsave}, kFlagNone});
    table.add({"SHUTDOWN", -1, 2, ServerHandler{cmdShutdown}, kFlagNone});
}

} // namespace vaderis::commands
