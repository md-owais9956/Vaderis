#pragma once

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vaderis::persistence {

class FileIoError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Crash-safe replacement of `path`:
//   1. write to "<path>.tmp"   2. flush + fsync the data
//   3. atomically rename over `path`   4. (POSIX) fsync the directory
// If any step fails the temp file is removed and the previous file is left
// exactly as it was. Throws FileIoError.
void writeFileAtomically(const std::filesystem::path& path, std::string_view data);

// Returns nullopt if the file does not exist. Throws FileIoError on read errors.
std::optional<std::string> readWholeFile(const std::filesystem::path& path);

} // namespace vaderis::persistence
