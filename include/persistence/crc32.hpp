#pragma once

#include <cstddef>
#include <cstdint>

namespace vaderis::persistence {

// CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320), as used by zlib/PNG.
std::uint32_t crc32(const void* data, std::size_t size, std::uint32_t previous = 0);

} // namespace vaderis::persistence
