#pragma once

#include <atomic>
#include <iosfwd>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace vaderis {

enum class LogLevel { Debug = 0, Info = 1, Warning = 2, Error = 3 };

std::optional<LogLevel> parseLogLevel(std::string_view text);
const char* logLevelName(LogLevel level);

// Thread-safe line logger. Writes "<UTC timestamp> [LEVEL] message" lines.
// Owned by the application and passed by reference to components that log.
class Logger {
public:
    explicit Logger(LogLevel minimum = LogLevel::Info);
    Logger(LogLevel minimum, std::ostream& sink);

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void setLevel(LogLevel level) noexcept;
    LogLevel level() const noexcept;
    bool enabled(LogLevel level) const noexcept;

    void log(LogLevel level, std::string_view message);
    void debug(std::string_view message) { log(LogLevel::Debug, message); }
    void info(std::string_view message) { log(LogLevel::Info, message); }
    void warn(std::string_view message) { log(LogLevel::Warning, message); }
    void error(std::string_view message) { log(LogLevel::Error, message); }

private:
    std::atomic<LogLevel> level_;
    std::ostream& sink_;
    std::mutex mutex_;
};

} // namespace vaderis
