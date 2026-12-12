#include "commands/dispatcher.hpp"

#include <new>

#include "command_utils.hpp"
#include "persistence/snapshot_manager.hpp"

namespace vaderis::commands {
namespace {

bool arityMatches(const CommandSpec& spec, std::size_t argc) {
    const auto count = static_cast<long long>(argc);
    if (spec.arity > 0 && count != spec.arity) return false;
    if (spec.arity < 0 && count < -spec.arity) return false;
    if (spec.maxArgs > 0 && count > spec.maxArgs) return false;
    return true;
}

std::string truncateForError(const std::string& text) {
    constexpr std::size_t kMax = 64;
    return text.size() <= kMax ? text : text.substr(0, kMax) + "...";
}

} // namespace

Dispatcher::Dispatcher(CommandEnvironment& env) : env_(env), table_(buildCommandTable()) {}

void Dispatcher::execute(Session& session, const std::vector<std::string>& args, std::string& out) {
    protocol::RespWriter reply(out);
    if (args.empty()) {
        return;
    }
    ++env_.stats.totalCommands;

    const CommandSpec* spec = table_.find(toUpper(args[0]));
    if (spec == nullptr) {
        reply.error("ERR unknown command '" + truncateForError(args[0]) + "'");
        return;
    }

    if (!session.authenticated && (spec->flags & kFlagNoAuth) == 0) {
        reply.error("NOAUTH Authentication required.");
        return;
    }

    if (!arityMatches(*spec, args.size())) {
        reply.error("ERR wrong number of arguments for '" + toLower(spec->name) + "' command");
        return;
    }

    CommandCall call{args, reply, session, env_, env_.clock()};
    const std::size_t replyStart = out.size();
    const std::size_t db = session.databaseIndex;

    try {
        if (const auto* read = std::get_if<ReadHandler>(&spec->handler)) {
            env_.database.read(db, [&](const Keyspace& keyspace) { (*read)(keyspace, call); });
        } else if (const auto* write = std::get_if<WriteHandler>(&spec->handler)) {
            env_.database.write(db, [&](Keyspace& keyspace) { (*write)(keyspace, call); });
            const bool failed = out.size() > replyStart && out[replyStart] == '-';
            if (!failed && env_.snapshots != nullptr) {
                env_.snapshots->recordChanges();
            }
        } else {
            std::get<ServerHandler>(spec->handler)(call);
        }
    } catch (const std::bad_alloc&) {
        out.resize(replyStart);  // discard any partial reply
        reply.error("ERR out of memory while executing '" + toLower(spec->name) + "'");
    } catch (const std::exception& error) {
        out.resize(replyStart);
        reply.error(std::string("ERR internal error: ") + error.what());
    }
}

} // namespace vaderis::commands
