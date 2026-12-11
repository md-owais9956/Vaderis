#include "database/database.hpp"

namespace vaderis {

std::size_t Database::sweepExpired(Millis now, std::size_t budget) {
    std::size_t removed = 0;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        // Each keyspace is locked separately and only for a bounded amount of
        // work, so the sweeper never stalls clients for long.
        removed += write(i, [&](Keyspace& keyspace) { return keyspace.removeExpired(now, budget); });
    }
    return removed;
}

void Database::clearAll() {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        write(i, [](Keyspace& keyspace) { keyspace.clear(); });
    }
}

} // namespace vaderis
