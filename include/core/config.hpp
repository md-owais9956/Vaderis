#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/logger.hpp"

namespace vaderis {

// Runtime configuration. Values are resolved in this order, later sources
// overriding earlier ones:
//   built-in defaults < config file < VADERIS_* environment variables < command line
struct ServerConfig {
    std::string bind = "127.0.0.1";
    std::uint16_t port = 6379;
    std::size_t maxClients = 256;
    std::uint32_t idleTimeoutSeconds = 0;              // 0 = never disconnect idle clients
    std::size_t databases = 16;

    std::string password;                              // empty = AUTH not required
    bool protectedMode = true;                         // reject remote clients when no password is set

    bool persistence = true;
    std::string snapshotPath = "vaderis.vdb";
    std::uint32_t saveIntervalSeconds = 300;           // 0 = no periodic snapshots
    std::uint64_t saveMinChanges = 1;
    bool saveOnShutdown = true;

    std::size_t maxBulkBytes = 16u * 1024u * 1024u;    // largest single argument
    std::size_t maxRequestBytes = 64u * 1024u * 1024u; // largest whole command
    std::uint32_t expireSweepIntervalMs = 100;

    LogLevel logLevel = LogLevel::Info;
};

class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Describes one configurable setting (used for parsing, env lookup and --help).
struct SettingInfo {
    const char* key;          // config-file / command-line name, e.g. "max-clients"
    const char* envName;      // environment variable, e.g. "VADERIS_MAX_CLIENTS"
    const char* description;
};

const std::vector<SettingInfo>& settingsTable();

// Applies one "key value" pair. Keys are case-insensitive and may use '_' or '-'.
void applySetting(ServerConfig& config, std::string_view key, std::string_view value);

// Reads a redis.conf-style file: one "key value" per line, '#' starts a comment.
void loadConfigFile(ServerConfig& config, const std::string& path);

using EnvLookup = std::function<std::optional<std::string>(const char* name)>;
std::optional<std::string> processEnvironment(const char* name);
void applyEnvironment(ServerConfig& config, const EnvLookup& lookup);

void validateConfig(const ServerConfig& config);

struct CommandLine {
    std::optional<std::string> configPath;
    std::vector<std::pair<std::string, std::string>> overrides;
    bool showHelp = false;
    bool showVersion = false;
};

CommandLine parseCommandLine(int argc, const char* const* argv);
ServerConfig buildConfig(const CommandLine& commandLine, const EnvLookup& lookup);
std::string usageText(std::string_view program);

// Parses sizes such as "512", "64kb", "16mb", "1gb".
std::size_t parseByteSize(std::string_view text);
bool isLoopbackAddress(std::string_view host);

} // namespace vaderis
