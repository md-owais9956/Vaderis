#pragma once

#include <atomic>
#include <cstdint>

#include "core/time.hpp"

namespace vaderis {

// Process-wide counters reported by INFO. All fields are atomics so they can
// be updated from connection threads without additional locking.
struct ServerStats {
    Millis startTimeMillis = wallClockMillis();
    std::atomic<std::uint16_t> tcpPort{0};
    std::atomic<std::uint64_t> totalConnections{0};
    std::atomic<std::uint64_t> rejectedConnections{0};
    std::atomic<std::uint64_t> connectedClients{0};
    std::atomic<std::uint64_t> totalCommands{0};
    std::atomic<std::uint64_t> protocolErrors{0};
};

} // namespace vaderis
