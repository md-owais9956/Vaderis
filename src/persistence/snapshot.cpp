#include "persistence/snapshot.hpp"

#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include "persistence/crc32.hpp"

namespace vaderis::persistence {
namespace {

constexpr std::uint8_t kOpSelectDb = 0xFE;
constexpr std::uint8_t kOpEof = 0xFF;

// ---------------------------------------------------------------------------
// Encoding
// ---------------------------------------------------------------------------

class Encoder {
public:
    explicit Encoder(std::string& out) : out_(out) {}

    void u8(std::uint8_t value) { out_.push_back(static_cast<char>(value)); }

    template <typename T>
    void fixed(T value) {
        static_assert(std::is_integral_v<T>);
        using U = std::make_unsigned_t<T>;
        auto bits = static_cast<U>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            out_.push_back(static_cast<char>(bits & 0xFFu));
            bits = static_cast<U>(bits >> 8);
        }
    }

    void str(const std::string& value) {
        fixed<std::uint64_t>(value.size());
        out_.append(value);
    }

    std::size_t position() const { return out_.size(); }

    void patchU64(std::size_t offset, std::uint64_t value) {
        for (std::size_t i = 0; i < 8; ++i) {
            out_[offset + i] = static_cast<char>(value & 0xFFu);
            value >>= 8;
        }
    }

private:
    std::string& out_;
};

void encodeEntry(Encoder& encoder, const std::string& key, const Entry& entry) {
    encoder.u8(static_cast<std::uint8_t>(typeOf(entry.value)));
    encoder.fixed<std::int64_t>(entry.expireAt);
    encoder.str(key);

    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, StringValue>) {
                encoder.str(value);
            } else if constexpr (std::is_same_v<T, HashValue>) {
                encoder.fixed<std::uint64_t>(value.size());
                for (const auto& [field, fieldValue] : value) {
                    encoder.str(field);
                    encoder.str(fieldValue);
                }
            } else {  // ListValue, SetValue
                encoder.fixed<std::uint64_t>(value.size());
                for (const auto& element : value) {
                    encoder.str(element);
                }
            }
        },
        entry.value);
}

// ---------------------------------------------------------------------------
// Decoding (every read is bounds-checked against the remaining input)
// ---------------------------------------------------------------------------

class Decoder {
public:
    explicit Decoder(std::string_view data) : data_(data) {}

    std::size_t remaining() const { return data_.size() - pos_; }

    void require(std::size_t bytes, const char* what) const {
        if (remaining() < bytes) {
            throw SnapshotError(std::string("snapshot truncated while reading ") + what);
        }
    }

    std::uint8_t u8(const char* what) {
        require(1, what);
        return static_cast<std::uint8_t>(data_[pos_++]);
    }

    template <typename T>
    T fixed(const char* what) {
        require(sizeof(T), what);
        using U = std::make_unsigned_t<T>;
        U bits = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            bits = static_cast<U>(bits | (static_cast<U>(static_cast<unsigned char>(data_[pos_ + i])) << (8 * i)));
        }
        pos_ += sizeof(T);
        return static_cast<T>(bits);
    }

    std::string str(const char* what) {
        const auto length = fixed<std::uint64_t>(what);
        // A corrupted length can never cause a huge allocation: it must fit
        // in the bytes that actually remain.
        if (length > remaining()) {
            throw SnapshotError(std::string("invalid length for ") + what);
        }
        std::string value(data_.substr(pos_, static_cast<std::size_t>(length)));
        pos_ += static_cast<std::size_t>(length);
        return value;
    }

    // Element counts are bounded by remaining bytes (each element needs >= 8).
    std::size_t count(const char* what) {
        const auto value = fixed<std::uint64_t>(what);
        if (value > remaining() / 8) {
            throw SnapshotError(std::string("invalid element count for ") + what);
        }
        return static_cast<std::size_t>(value);
    }

private:
    std::string_view data_;
    std::size_t pos_ = 0;
};

Entry decodeEntry(Decoder& decoder, std::string& keyOut) {
    const std::uint8_t typeCode = decoder.u8("type");
    Entry entry;
    entry.expireAt = decoder.fixed<std::int64_t>("expiry");
    if (entry.expireAt < 0) {
        throw SnapshotError("negative expiry timestamp");
    }
    keyOut = decoder.str("key");

    switch (static_cast<ValueType>(typeCode)) {
    case ValueType::String:
        entry.value = decoder.str("string value");
        break;
    case ValueType::List: {
        ListValue list;
        const std::size_t n = decoder.count("list");
        for (std::size_t i = 0; i < n; ++i) list.push_back(decoder.str("list element"));
        if (list.empty()) throw SnapshotError("empty list for key '" + keyOut + "'");
        entry.value = std::move(list);
        break;
    }
    case ValueType::Set: {
        SetValue set;
        const std::size_t n = decoder.count("set");
        set.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            if (!set.insert(decoder.str("set member")).second) {
                throw SnapshotError("duplicate set member in key '" + keyOut + "'");
            }
        }
        if (set.empty()) throw SnapshotError("empty set for key '" + keyOut + "'");
        entry.value = std::move(set);
        break;
    }
    case ValueType::Hash: {
        HashValue hash;
        const std::size_t n = decoder.count("hash");
        hash.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            std::string field = decoder.str("hash field");
            std::string value = decoder.str("hash value");
            if (!hash.emplace(std::move(field), std::move(value)).second) {
                throw SnapshotError("duplicate hash field in key '" + keyOut + "'");
            }
        }
        if (hash.empty()) throw SnapshotError("empty hash for key '" + keyOut + "'");
        entry.value = std::move(hash);
        break;
    }
    default:
        throw SnapshotError("unknown value type " + std::to_string(typeCode));
    }
    return entry;
}

} // namespace

std::string serializeSnapshot(const Database& database, Millis now) {
    std::string out;
    Encoder encoder(out);
    out.append(kSnapshotMagic, sizeof(kSnapshotMagic));
    encoder.fixed<std::uint16_t>(kSnapshotVersion);

    for (std::size_t index = 0; index < database.count(); ++index) {
        database.read(index, [&](const Keyspace& keyspace) {
            if (keyspace.liveSize(now) == 0) {
                return;
            }
            encoder.u8(kOpSelectDb);
            encoder.fixed<std::uint32_t>(static_cast<std::uint32_t>(index));
            const std::size_t countOffset = encoder.position();
            encoder.fixed<std::uint64_t>(0);  // patched below

            std::uint64_t written = 0;
            keyspace.forEachLive(now, [&](const std::string& key, const Entry& entry) {
                encodeEntry(encoder, key, entry);
                ++written;
            });
            encoder.patchU64(countOffset, written);
        });
    }

    encoder.u8(kOpEof);
    encoder.fixed<std::uint32_t>(crc32(out.data(), out.size()));
    return out;
}

SnapshotLoadStats loadSnapshot(Database& database, std::string_view data, Millis now) {
    constexpr std::size_t kHeaderSize = sizeof(kSnapshotMagic) + 2;
    if (data.size() < kHeaderSize + 1 + 4) {
        throw SnapshotError("snapshot file is too short");
    }
    if (std::memcmp(data.data(), kSnapshotMagic, sizeof(kSnapshotMagic)) != 0) {
        throw SnapshotError("not a Vaderis snapshot (bad magic)");
    }

    // Verify the checksum before trusting any content.
    const std::string_view body = data.substr(0, data.size() - 4);
    Decoder trailer(data.substr(data.size() - 4));
    const auto storedCrc = trailer.fixed<std::uint32_t>("checksum");
    if (crc32(body.data(), body.size()) != storedCrc) {
        throw SnapshotError("checksum mismatch: snapshot is corrupted or incomplete");
    }

    Decoder decoder(body.substr(sizeof(kSnapshotMagic)));
    const auto version = decoder.fixed<std::uint16_t>("version");
    if (version != kSnapshotVersion) {
        throw SnapshotError("unsupported snapshot version " + std::to_string(version));
    }

    // Decode everything into staging storage first, so a late error cannot
    // leave the database half-loaded.
    std::vector<std::vector<std::pair<std::string, Entry>>> staged(database.count());
    std::vector<bool> seenDb(database.count(), false);
    SnapshotLoadStats stats;

    for (;;) {
        const std::uint8_t op = decoder.u8("opcode");
        if (op == kOpEof) {
            break;
        }
        if (op != kOpSelectDb) {
            throw SnapshotError("unknown opcode " + std::to_string(op));
        }

        const auto index = decoder.fixed<std::uint32_t>("database index");
        if (index >= database.count()) {
            throw SnapshotError("snapshot contains database " + std::to_string(index) + " but only " +
                                std::to_string(database.count()) + " databases are configured");
        }
        if (seenDb[index]) {
            throw SnapshotError("database " + std::to_string(index) + " appears twice");
        }
        seenDb[index] = true;

        const std::size_t keyCount = decoder.count("key count");
        std::unordered_set<std::string> keys;
        keys.reserve(keyCount);
        for (std::size_t i = 0; i < keyCount; ++i) {
            std::string key;
            Entry entry = decodeEntry(decoder, key);
            if (!keys.insert(key).second) {
                throw SnapshotError("duplicate key '" + key + "' in database " + std::to_string(index));
            }
            if (entry.isExpired(now)) {
                ++stats.expiredSkipped;  // expired while the server was down
                continue;
            }
            staged[index].emplace_back(std::move(key), std::move(entry));
        }
    }

    if (decoder.remaining() != 0) {
        throw SnapshotError("unexpected data after end marker");
    }

    for (std::size_t index = 0; index < staged.size(); ++index) {
        database.write(index, [&](Keyspace& keyspace) {
            keyspace.clear();
            for (auto& [key, entry] : staged[index]) {
                const Millis expireAt = entry.expireAt;
                keyspace.set(key, std::move(entry.value));
                if (expireAt != kNoExpiry) {
                    keyspace.setExpiry(key, expireAt);
                }
                ++stats.keysLoaded;
            }
        });
    }
    return stats;
}

} // namespace vaderis::persistence
