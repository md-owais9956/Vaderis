#include "core/shutdown_signal.hpp"

#include <atomic>
#include <csignal>

namespace vaderis {
namespace {

std::atomic<bool> g_shutdownRequested{false};
static_assert(std::atomic<bool>::is_always_lock_free,
              "the shutdown flag must be lock-free to be used from a signal handler");

extern "C" void onTerminationSignal(int) {
    g_shutdownRequested.store(true);
}

} // namespace

void ShutdownSignal::installHandlers() {
    std::signal(SIGINT, onTerminationSignal);
    std::signal(SIGTERM, onTerminationSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, onTerminationSignal);
#endif
#ifdef SIGPIPE
    // Writes to a closed socket must return an error, not kill the process.
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

void ShutdownSignal::request() noexcept { g_shutdownRequested.store(true); }

bool ShutdownSignal::requested() noexcept { return g_shutdownRequested.load(); }

void ShutdownSignal::reset() noexcept { g_shutdownRequested.store(false); }

} // namespace vaderis
