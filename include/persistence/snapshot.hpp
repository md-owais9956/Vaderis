#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core/time.hpp"
#include "database/database.hpp"

namespace vaderis::persistence {

// Snapshot file format (all integers little-endian):
//
//   magic        8 bytes  "VADERIS\0"
//   version      u16      1
//   db sections  repeated:
//     0xFE u32 dbIndex u64 keyCount
//     keyCount entries:
//       u8 type (0 string, 1 list, 2 set, 3 hash)
//       i64 expireAt (Unix ms, 0 = no expiry)
//       str key
//       payload: string -> str
//                list/set -> u64 count, count * str
//                hash -> u64 count, count * (str field, str value)
//   0xFF         end of data
//   u32          CRC-32 of every preceding byte
//
//   str = u64 length followed by that many raw bytes (binary safe).
inline constexpr char kSnapshotMagic[8] = {'V', 'A', 'D', 'E', 'R', 'I', 'S', '\0'};
inline constexpr std::uint16_t kSnapshotVersion = 1;

class SnapshotError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SnapshotLoadStats {
    std::size_t keysLoaded = 0;
    std::size_t expiredSkipped = 0;
};

// Serialises every keyspace. Keyspaces are locked one at a time, so only
// clients of the database currently being serialised wait; the snapshot is
// consistent per database, not across databases. Keys already expired at
// `now` are skipped.
std::string serializeSnapshot(const Database& database, Millis now);

// Validates and decodes a snapshot, then installs it. Throws SnapshotError on
// any corruption; in that case `database` is left untouched (all-or-nothing).
SnapshotLoadStats loadSnapshot(Database& database, std::string_view data, Millis now);

} // namespace vaderis::persistence
