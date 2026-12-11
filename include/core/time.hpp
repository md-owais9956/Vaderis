#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

namespace vaderis {

// Milliseconds since the Unix epoch. Expiration deadlines are stored in this
// unit because they must survive a restart (snapshots store absolute times).
using Millis = std::int64_t;

// A clock source. Injected into the command layer so tests can control time.
using ClockFn = std::function<Millis()>;

inline Millis wallClockMillis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace vaderis
