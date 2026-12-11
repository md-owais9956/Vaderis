#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "core/config.hpp"
#include "server/resp_connection.hpp"
#include "test_framework.hpp"

using namespace vaderis;

namespace {

EnvLookup fakeEnvironment(std::map<std::string, std::string> values) {
    return [values = std::move(values)](const char* name) -> std::optional<std::string> {
        const auto it = values.find(name);
        if (it == values.end()) return std::nullopt;
        return it->second;
    };
}

const EnvLookup kNoEnvironment = fakeEnvironment({});

CommandLine parse(std::vector<const char*> args) {
    args.insert(args.begin(), "vaderis-server");
    return parseCommandLine(static_cast<int>(args.size()), args.data());
}

} // namespace

TEST(config_defaults_are_safe) {
    const ServerConfig config = buildConfig(CommandLine{}, kNoEnvironment);
    CHECK_EQ(config.bind, std::string("127.0.0.1"));
    CHECK_EQ(config.port, std::uint16_t{6379});
    CHECK(config.password.empty());
    CHECK(config.protectedMode);
}

TEST(config_environment_overrides_defaults) {
    const ServerConfig config = buildConfig(
        CommandLine{}, fakeEnvironment({{"VADERIS_BIND", "0.0.0.0"},
                                        {"VADERIS_PORT", "7000"},
                                        {"VADERIS_PASSWORD", "pw"},
                                        {"VADERIS_SNAPSHOT_PATH", "/data/x.vdb"},
                                        {"VADERIS_MAX_BULK_BYTES", "1mb"},
                                        {"VADERIS_SAVE_ON_SHUTDOWN", "no"},
                                        {"VADERIS_LOG_LEVEL", "debug"}}));
    CHECK_EQ(config.bind, std::string("0.0.0.0"));
    CHECK_EQ(config.port, std::uint16_t{7000});
    CHECK_EQ(config.password, std::string("pw"));
    CHECK_EQ(config.snapshotPath, std::string("/data/x.vdb"));
    CHECK_EQ(config.maxBulkBytes, std::size_t{1024 * 1024});
    CHECK(!config.saveOnShutdown);
    CHECK(config.logLevel == LogLevel::Debug);
}

TEST(config_command_line_beats_environment) {
    const CommandLine cli = parse({"--port", "7001", "--max-clients=5", "--protected-mode", "no"});
    const ServerConfig config = buildConfig(cli, fakeEnvironment({{"VADERIS_PORT", "7000"}}));
    CHECK_EQ(config.port, std::uint16_t{7001});
    CHECK_EQ(config.maxClients, std::size_t{5});
    CHECK(!config.protectedMode);
}

TEST(config_file_is_parsed_with_comments_and_quotes) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("vaderis-config-" + std::to_string(std::random_device{}()) + ".conf");
    {
        std::ofstream out(path);
        out << "# comment\n\nport 7100\nbind \"0.0.0.0\"\nsave_interval 0\n   databases   4   \n";
    }
    const ServerConfig config = buildConfig(parse({"--config", path.string().c_str()}), kNoEnvironment);
    std::filesystem::remove(path);
    CHECK_EQ(config.port, std::uint16_t{7100});
    CHECK_EQ(config.bind, std::string("0.0.0.0"));
    CHECK_EQ(config.saveIntervalSeconds, std::uint32_t{0});
    CHECK_EQ(config.databases, std::size_t{4});
}

TEST(config_password_file) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("vaderis-secret-" + std::to_string(std::random_device{}()));
    {
        std::ofstream out(path, std::ios::binary);
        out << "from-file\n";
    }
    const ServerConfig config =
        buildConfig(CommandLine{}, fakeEnvironment({{"VADERIS_PASSWORD_FILE", path.string()}}));
    CHECK_EQ(config.password, std::string("from-file"));
    CHECK_THROWS(buildConfig(CommandLine{}, fakeEnvironment({{"VADERIS_PASSWORD_FILE", path.string()},
                                                             {"VADERIS_PASSWORD", "also"}})),
                 ConfigError);
    std::filesystem::remove(path);
}

TEST(config_rejects_invalid_values) {
    CHECK_THROWS(buildConfig(parse({"--port", "70000"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--port", "abc"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--databases", "0"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--no-such-setting", "1"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--protected-mode", "maybe"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--max-bulk-bytes", "10xb"}), kNoEnvironment), ConfigError);
    CHECK_THROWS(buildConfig(parse({"--max-bulk-bytes", "2mb", "--max-request-bytes", "1mb"}), kNoEnvironment),
                 ConfigError);
    CHECK_THROWS(buildConfig(CommandLine{}, fakeEnvironment({{"VADERIS_PORT", "-1"}})), ConfigError);
    CHECK_THROWS(parse({"--port"}), ConfigError);
}

TEST(config_byte_sizes) {
    CHECK_EQ(parseByteSize("512"), std::size_t{512});
    CHECK_EQ(parseByteSize("64kb"), std::size_t{64 * 1024});
    CHECK_EQ(parseByteSize("16MB"), std::size_t{16 * 1024 * 1024});
    CHECK_EQ(parseByteSize("1g"), std::size_t{1024ull * 1024 * 1024});
    CHECK_THROWS(parseByteSize("mb"), ConfigError);
}

TEST(protected_mode_policy) {
    ServerConfig config;
    CHECK(!server::RespConnection::deniedByProtectedMode(config, true));   // loopback always ok
    CHECK(server::RespConnection::deniedByProtectedMode(config, false));   // remote, no password
    config.password = "pw";
    CHECK(!server::RespConnection::deniedByProtectedMode(config, false));  // remote with password
    config.password.clear();
    config.protectedMode = false;
    CHECK(!server::RespConnection::deniedByProtectedMode(config, false));  // explicitly disabled
}
