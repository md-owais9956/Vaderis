#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace vaderis::commands {

// Per-connection state visible to commands.
struct Session {
    std::uint64_t clientId = 0;
    std::string peerAddress;
    std::size_t databaseIndex = 0;   // changed by SELECT
    bool authenticated = true;       // false until AUTH when a password is configured
    bool closeAfterReply = false;    // set by QUIT / SHUTDOWN
};

} // namespace vaderis::commands
