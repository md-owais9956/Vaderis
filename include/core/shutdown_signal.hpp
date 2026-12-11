#pragma once

namespace vaderis {

// Process-wide "please shut down" flag.
//
// Signal handlers may only touch lock-free atomics with static storage, so this
// is the one deliberate piece of global mutable state in Vaderis. Everything
// else is owned by the Application object.
class ShutdownSignal {
public:
    // Installs SIGINT/SIGTERM (and SIGBREAK on Windows) handlers.
    static void installHandlers();
    static void request() noexcept;
    static bool requested() noexcept;
    // Clears the flag. Only intended for tests that run several servers in one process.
    static void reset() noexcept;
};

} // namespace vaderis
