#include "core/config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

namespace vaderis {
namespace {

std::string normalizeKey(std::string_view key) {
    std::string result;
    result.reserve(key.size());
    for (const char c : key) {
        result.push_back(c == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return result;
}

std::string lowerCopy(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

std::uint64_t parseUnsigned(std::string_view key, std::string_view text, std::uint64_t max) {
    std::uint64_t value = 0;
    const auto* first = text.data();
    const auto* last = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(first, last, value);
    if (text.empty() || ec != std::errc() || ptr != last || value > max) {
        throw ConfigError("invalid value '" + std::string(text) + "' for '" + std::string(key) +
                          "' (expected an integer between 0 and " + std::to_string(max) + ")");
    }
    return value;
}

bool parseBool(std::string_view key, std::string_view text) {
    const std::string lower = lowerCopy(text);
    if (lower == "yes" || lower == "true" || lower == "on" || lower == "1") return true;
    if (lower == "no" || lower == "false" || lower == "off" || lower == "0") return false;
    throw ConfigError("invalid value '" + std::string(text) + "' for '" + std::string(key) +
                      "' (expected yes or no)");
}

std::string readSecretFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw ConfigError("cannot read password file '" + path + "'");
    }
    std::string secret((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    while (!secret.empty() && (secret.back() == '\n' || secret.back() == '\r')) {
        secret.pop_back();
    }
    if (secret.empty()) {
        throw ConfigError("password file '" + path + "' is empty");
    }
    return secret;
}

// Removes surrounding double quotes from a config-file value, if present.
std::string unquote(std::string_view value) {
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value.remove_prefix(1);
        value.remove_suffix(1);
    }
    return std::string(value);
}

} // namespace

const std::vector<SettingInfo>& settingsTable() {
    static const std::vector<SettingInfo> table = {
        {"bind", "VADERIS_BIND", "Address to listen on (0.0.0.0 = all IPv4 interfaces, :: = all IPv6)"},
        {"port", "VADERIS_PORT", "TCP port (0 = pick a free port)"},
        {"max-clients", "VADERIS_MAX_CLIENTS", "Maximum simultaneous client connections"},
        {"timeout", "VADERIS_TIMEOUT", "Close clients idle for this many seconds (0 = never)"},
        {"databases", "VADERIS_DATABASES", "Number of logical databases selectable with SELECT"},
        {"requirepass", "VADERIS_PASSWORD", "Password clients must send with AUTH (empty = none)"},
        {"requirepass-file", "VADERIS_PASSWORD_FILE", "Read the AUTH password from this file"},
        {"protected-mode", "VADERIS_PROTECTED_MODE", "Without a password, accept only loopback clients"},
        {"persistence", "VADERIS_PERSISTENCE", "Load and save snapshots (yes/no)"},
        {"snapshot-path", "VADERIS_SNAPSHOT_PATH", "Snapshot file location"},
        {"save-interval", "VADERIS_SAVE_INTERVAL", "Seconds between automatic snapshots (0 = off)"},
        {"save-min-changes", "VADERIS_SAVE_MIN_CHANGES", "Write commands required before an automatic snapshot"},
        {"save-on-shutdown", "VADERIS_SAVE_ON_SHUTDOWN", "Write a snapshot during graceful shutdown"},
        {"max-bulk-bytes", "VADERIS_MAX_BULK_BYTES", "Largest accepted argument (e.g. 16mb)"},
        {"max-request-bytes", "VADERIS_MAX_REQUEST_BYTES", "Largest accepted command (e.g. 64mb)"},
        {"expire-sweep-interval-ms", "VADERIS_EXPIRE_SWEEP_INTERVAL_MS", "Background expiration cycle period"},
        {"log-level", "VADERIS_LOG_LEVEL", "debug, info, warning or error"},
    };
    return table;
}

std::size_t parseByteSize(std::string_view text) {
    const std::string lower = lowerCopy(trim(text));
    std::size_t digitsEnd = 0;
    while (digitsEnd < lower.size() && std::isdigit(static_cast<unsigned char>(lower[digitsEnd]))) {
        ++digitsEnd;
    }
    const std::string_view digits(lower.data(), digitsEnd);
    const std::string suffix = lower.substr(digitsEnd);

    std::uint64_t multiplier = 1;
    if (suffix.empty() || suffix == "b") multiplier = 1;
    else if (suffix == "k" || suffix == "kb") multiplier = 1024ULL;
    else if (suffix == "m" || suffix == "mb") multiplier = 1024ULL * 1024ULL;
    else if (suffix == "g" || suffix == "gb") multiplier = 1024ULL * 1024ULL * 1024ULL;
    else throw ConfigError("invalid size '" + std::string(text) + "'");

    const std::uint64_t base = parseUnsigned("size", digits, std::numeric_limits<std::uint64_t>::max());
    if (base > std::numeric_limits<std::size_t>::max() / multiplier) {
        throw ConfigError("size '" + std::string(text) + "' is too large");
    }
    return static_cast<std::size_t>(base * multiplier);
}

bool isLoopbackAddress(std::string_view host) {
    return host == "127.0.0.1" || host == "::1" || host == "localhost" ||
           (host.size() > 4 && host.substr(0, 4) == "127.");
}

void applySetting(ServerConfig& config, std::string_view rawKey, std::string_view rawValue) {
    const std::string key = normalizeKey(trim(rawKey));
    const std::string_view value = trim(rawValue);

    if (key == "bind") {
        if (value.empty()) throw ConfigError("'bind' must not be empty");
        config.bind = std::string(value);
    } else if (key == "port") {
        config.port = static_cast<std::uint16_t>(parseUnsigned(key, value, 65535));
    } else if (key == "max-clients" || key == "maxclients") {
        config.maxClients = static_cast<std::size_t>(parseUnsigned(key, value, 100000));
    } else if (key == "timeout") {
        config.idleTimeoutSeconds = static_cast<std::uint32_t>(parseUnsigned(key, value, 31536000));
    } else if (key == "databases") {
        config.databases = static_cast<std::size_t>(parseUnsigned(key, value, 1024));
    } else if (key == "requirepass" || key == "password") {
        config.password = std::string(value);
    } else if (key == "requirepass-file" || key == "password-file") {
        config.password = readSecretFile(std::string(value));
    } else if (key == "protected-mode") {
        config.protectedMode = parseBool(key, value);
    } else if (key == "persistence") {
        config.persistence = parseBool(key, value);
    } else if (key == "snapshot-path") {
        if (value.empty()) throw ConfigError("'snapshot-path' must not be empty");
        config.snapshotPath = std::string(value);
    } else if (key == "save-interval") {
        config.saveIntervalSeconds = static_cast<std::uint32_t>(parseUnsigned(key, value, 31536000));
    } else if (key == "save-min-changes") {
        config.saveMinChanges = parseUnsigned(key, value, std::numeric_limits<std::uint64_t>::max());
    } else if (key == "save-on-shutdown") {
        config.saveOnShutdown = parseBool(key, value);
    } else if (key == "max-bulk-bytes") {
        config.maxBulkBytes = parseByteSize(value);
    } else if (key == "max-request-bytes") {
        config.maxRequestBytes = parseByteSize(value);
    } else if (key == "expire-sweep-interval-ms") {
        config.expireSweepIntervalMs = static_cast<std::uint32_t>(parseUnsigned(key, value, 60000));
    } else if (key == "log-level" || key == "loglevel") {
        const auto level = parseLogLevel(value);
        if (!level) throw ConfigError("invalid log level '" + std::string(value) + "'");
        config.logLevel = *level;
    } else {
        throw ConfigError("unknown setting '" + std::string(rawKey) + "'");
    }
}

void loadConfigFile(ServerConfig& config, const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        throw ConfigError("cannot open config file '" + path + "'");
    }

    std::string line;
    int lineNumber = 0;
    while (std::getline(in, line)) {
        ++lineNumber;
        std::string_view view = trim(line);
        if (view.empty() || view.front() == '#') {
            continue;
        }

        const auto split = std::find_if(view.begin(), view.end(),
                                        [](unsigned char c) { return std::isspace(c) != 0; });
        const std::string_view key(view.data(), static_cast<std::size_t>(split - view.begin()));
        const std::string_view value = trim(view.substr(key.size()));
        if (value.empty()) {
            throw ConfigError(path + ":" + std::to_string(lineNumber) + ": missing value for '" +
                              std::string(key) + "'");
        }

        try {
            applySetting(config, key, unquote(value));
        } catch (const ConfigError& error) {
            throw ConfigError(path + ":" + std::to_string(lineNumber) + ": " + error.what());
        }
    }
}

std::optional<std::string> processEnvironment(const char* name) {
#ifdef _MSC_VER
    char* buffer = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) {
        return std::nullopt;
    }
    std::string value(buffer);
    std::free(buffer);
    return value;
#else
    const char* value = std::getenv(name);
    if (value == nullptr) {
        return std::nullopt;
    }
    return std::string(value);
#endif
}

void applyEnvironment(ServerConfig& config, const EnvLookup& lookup) {
    const auto password = lookup("VADERIS_PASSWORD");
    const auto passwordFile = lookup("VADERIS_PASSWORD_FILE");
    if (password && !password->empty() && passwordFile && !passwordFile->empty()) {
        throw ConfigError("set only one of VADERIS_PASSWORD and VADERIS_PASSWORD_FILE");
    }

    for (const auto& setting : settingsTable()) {
        const auto value = lookup(setting.envName);
        if (!value) {
            continue;
        }
        // Empty password variables mean "not set" (common with docker-compose defaults).
        const std::string key = setting.key;
        if (value->empty() && (key == "requirepass-file")) {
            continue;
        }
        try {
            applySetting(config, setting.key, *value);
        } catch (const ConfigError& error) {
            throw ConfigError(std::string(setting.envName) + ": " + error.what());
        }
    }
}

void validateConfig(const ServerConfig& config) {
    if (config.databases == 0) {
        throw ConfigError("'databases' must be at least 1");
    }
    if (config.maxClients == 0) {
        throw ConfigError("'max-clients' must be at least 1");
    }
    if (config.maxBulkBytes == 0 || config.maxRequestBytes == 0) {
        throw ConfigError("'max-bulk-bytes' and 'max-request-bytes' must be positive");
    }
    if (config.maxBulkBytes > config.maxRequestBytes) {
        throw ConfigError("'max-bulk-bytes' must not exceed 'max-request-bytes'");
    }
    if (config.expireSweepIntervalMs == 0) {
        throw ConfigError("'expire-sweep-interval-ms' must be at least 1");
    }
}

CommandLine parseCommandLine(int argc, const char* const* argv) {
    CommandLine result;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];

        if (arg == "-h" || arg == "--help") {
            result.showHelp = true;
            continue;
        }
        if (arg == "-v" || arg == "--version") {
            result.showVersion = true;
            continue;
        }

        if (arg.size() > 2 && arg.substr(0, 2) == "--") {
            std::string_view key = arg.substr(2);
            std::string value;
            const auto equals = key.find('=');
            if (equals != std::string_view::npos) {
                value = std::string(key.substr(equals + 1));
                key = key.substr(0, equals);
            } else {
                if (i + 1 >= argc) {
                    throw ConfigError("missing value for --" + std::string(key));
                }
                value = argv[++i];
            }

            if (normalizeKey(key) == "config") {
                result.configPath = value;
            } else {
                result.overrides.emplace_back(std::string(key), value);
            }
            continue;
        }

        if (!result.configPath && !arg.empty() && arg.front() != '-') {
            result.configPath = std::string(arg);
            continue;
        }

        throw ConfigError("unexpected argument '" + std::string(arg) + "'");
    }
    return result;
}

ServerConfig buildConfig(const CommandLine& commandLine, const EnvLookup& lookup) {
    ServerConfig config;
    if (commandLine.configPath) {
        loadConfigFile(config, *commandLine.configPath);
    }
    applyEnvironment(config, lookup);
    for (const auto& [key, value] : commandLine.overrides) {
        try {
            applySetting(config, key, value);
        } catch (const ConfigError& error) {
            throw ConfigError("--" + key + ": " + error.what());
        }
    }
    validateConfig(config);
    return config;
}

std::string usageText(std::string_view program) {
    std::ostringstream out;
    out << "Usage: " << program << " [config-file] [--config <file>] [--<setting> <value> ...]\n\n"
        << "Vaderis is an educational Redis-inspired in-memory key-value server.\n\n"
        << "Settings (config file key / environment variable):\n";
    for (const auto& setting : settingsTable()) {
        out << "  --" << setting.key;
        const std::size_t width = std::string_view(setting.key).size() + 4;
        out << std::string(width < 28 ? 28 - width : 1, ' ') << setting.envName << "\n"
            << "      " << setting.description << "\n";
    }
    out << "\nPrecedence: defaults < config file < environment < command line.\n"
        << "Other options: --help, --version\n";
    return out.str();
}

} // namespace vaderis
