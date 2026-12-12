#include "persistence/file_io.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vaderis::persistence {
namespace {

namespace fs = std::filesystem;

std::string errnoText() { return std::strerror(errno); }

// Closes the FILE* on scope exit unless released.
struct FileCloser {
    std::FILE* file = nullptr;
    ~FileCloser() {
        if (file != nullptr) std::fclose(file);
    }
};

std::FILE* openForWrite(const fs::path& path) {
#ifdef _WIN32
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0) {
        return nullptr;
    }
    return file;
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

bool syncFile(std::FILE* file) {
#ifdef _WIN32
    return _commit(_fileno(file)) == 0;
#else
    return ::fsync(::fileno(file)) == 0;
#endif
}

void replaceFile(const fs::path& from, const fs::path& to) {
#ifdef _WIN32
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw FileIoError("cannot rename '" + from.string() + "' to '" + to.string() + "' (Windows error " +
                          std::to_string(GetLastError()) + ")");
    }
#else
    if (std::rename(from.c_str(), to.c_str()) != 0) {
        throw FileIoError("cannot rename '" + from.string() + "' to '" + to.string() + "': " + errnoText());
    }
    // Persist the directory entry so the rename itself survives a power loss.
    const fs::path directory = to.has_parent_path() ? to.parent_path() : fs::path(".");
    const int dirFd = ::open(directory.c_str(), O_RDONLY);
    if (dirFd >= 0) {
        ::fsync(dirFd);
        ::close(dirFd);
    }
#endif
}

} // namespace

void writeFileAtomically(const fs::path& path, std::string_view data) {
    if (path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            throw FileIoError("cannot create directory '" + path.parent_path().string() + "': " + ec.message());
        }
    }

    fs::path temp = path;
    temp += ".tmp";

    try {
        FileCloser closer{openForWrite(temp)};
        if (closer.file == nullptr) {
            throw FileIoError("cannot open '" + temp.string() + "' for writing: " + errnoText());
        }
        if (!data.empty() && std::fwrite(data.data(), 1, data.size(), closer.file) != data.size()) {
            throw FileIoError("write to '" + temp.string() + "' failed: " + errnoText());
        }
        if (std::fflush(closer.file) != 0 || !syncFile(closer.file)) {
            throw FileIoError("flush of '" + temp.string() + "' failed: " + errnoText());
        }
        std::FILE* file = closer.file;
        closer.file = nullptr;
        if (std::fclose(file) != 0) {
            throw FileIoError("close of '" + temp.string() + "' failed: " + errnoText());
        }
        replaceFile(temp, path);
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

std::optional<std::string> readWholeFile(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        if (ec) {
            throw FileIoError("cannot access '" + path.string() + "': " + ec.message());
        }
        return std::nullopt;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw FileIoError("cannot open '" + path.string() + "' for reading");
    }
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        throw FileIoError("read of '" + path.string() + "' failed");
    }
    return data;
}

} // namespace vaderis::persistence
