// vaderis-cli: minimal command-line client.
//
//   vaderis-cli [-h host] [-p port] [-a password] COMMAND [ARG ...]   run one command
//   vaderis-cli [-h host] [-p port] [-a password]                      interactive prompt
//   vaderis-cli --health                                               exit 0 iff PING -> PONG
//
// Defaults come from VADERIS_HOST / VADERIS_PORT / VADERIS_PASSWORD (or
// VADERIS_PASSWORD_FILE), which lets
// the Docker HEALTHCHECK reuse the container's own configuration. Prefer the
// environment variable over -a: command-line arguments are visible in `ps`.

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/config.hpp"
#include "network/socket.hpp"
#include "protocol/resp_reply.hpp"
#include "protocol/resp_writer.hpp"

namespace {

using vaderis::net::Socket;
using vaderis::protocol::RespReplyReader;
using vaderis::protocol::RespValue;

struct Options {
    std::string host = "127.0.0.1";
    std::uint16_t port = 6379;
    std::string password;
    bool health = false;
    std::vector<std::string> command;
};

void printUsage() {
    std::cout << "Usage: vaderis-cli [-h host] [-p port] [-a password] [--health] [COMMAND [ARG ...]]\n"
                 "Environment: VADERIS_HOST, VADERIS_PORT, VADERIS_PASSWORD, VADERIS_PASSWORD_FILE\n";
}

std::uint16_t parsePort(const std::string& text) {
    const long value = std::strtol(text.c_str(), nullptr, 10);
    if (value <= 0 || value > 65535 || std::to_string(value) != text) {
        throw std::invalid_argument("invalid port '" + text + "'");
    }
    return static_cast<std::uint16_t>(value);
}

Options parseOptions(int argc, char** argv) {
    Options options;
    if (const auto host = vaderis::processEnvironment("VADERIS_HOST"); host && !host->empty()) {
        options.host = *host;
    }
    if (const auto port = vaderis::processEnvironment("VADERIS_PORT"); port && !port->empty()) {
        options.port = parsePort(*port);
    }
    if (const auto password = vaderis::processEnvironment("VADERIS_PASSWORD")) {
        options.password = *password;
    }
    if (const auto file = vaderis::processEnvironment("VADERIS_PASSWORD_FILE"); file && !file->empty()) {
        std::ifstream in(*file, std::ios::binary);
        if (!in) {
            throw std::runtime_error("cannot read VADERIS_PASSWORD_FILE '" + *file + "'");
        }
        std::getline(in, options.password);
        if (!options.password.empty() && options.password.back() == '\r') {
            options.password.pop_back();
        }
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (!options.command.empty()) {
            options.command.push_back(arg);  // everything after the command name is an argument
        } else if ((arg == "-h" || arg == "--host") && i + 1 < argc) {
            options.host = argv[++i];
        } else if ((arg == "-p" || arg == "--port") && i + 1 < argc) {
            options.port = parsePort(argv[++i]);
        } else if ((arg == "-a" || arg == "--password") && i + 1 < argc) {
            options.password = argv[++i];
        } else if (arg == "--health") {
            options.health = true;
        } else if (arg == "--help") {
            printUsage();
            std::exit(0);
        } else {
            options.command.push_back(arg);
        }
    }
    return options;
}

// Splits an interactive line into arguments; supports "double quoted" args.
std::vector<std::string> splitLine(const std::string& line) {
    std::vector<std::string> args;
    std::string current;
    bool inQuotes = false;
    bool hasToken = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inQuotes) {
            if (c == '\\' && i + 1 < line.size()) {
                current.push_back(line[++i]);
            } else if (c == '"') {
                inQuotes = false;
            } else {
                current.push_back(c);
            }
        } else if (c == '"') {
            inQuotes = true;
            hasToken = true;
        } else if (c == ' ' || c == '\t') {
            if (hasToken) {
                args.push_back(current);
                current.clear();
                hasToken = false;
            }
        } else {
            current.push_back(c);
            hasToken = true;
        }
    }
    if (hasToken) {
        args.push_back(current);
    }
    return args;
}

RespValue roundTrip(Socket& socket, RespReplyReader& reader, const std::vector<std::string>& args) {
    if (!socket.sendAll(vaderis::protocol::encodeCommand(args))) {
        throw vaderis::net::NetworkError("send failed");
    }
    return reader.read();
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parseOptions(argc, argv);
        const vaderis::net::NetworkRuntime runtime;
        Socket socket = Socket::connectTo(options.host, options.port);
        socket.setReceiveTimeout(std::chrono::seconds(options.health ? 3 : 30));
        RespReplyReader reader(socket);

        if (!options.password.empty()) {
            const RespValue auth = roundTrip(socket, reader, {"AUTH", options.password});
            if (auth.isError()) {
                std::cerr << "AUTH failed: " << auth.text << '\n';
                return 1;
            }
        }

        if (options.health) {
            const RespValue pong = roundTrip(socket, reader, {"PING"});
            const bool healthy = pong.type == RespValue::Type::SimpleString && pong.text == "PONG";
            std::cout << (healthy ? "healthy" : "unhealthy: " + vaderis::protocol::formatReply(pong)) << '\n';
            return healthy ? 0 : 1;
        }

        if (!options.command.empty()) {
            const RespValue reply = roundTrip(socket, reader, options.command);
            std::cout << vaderis::protocol::formatReply(reply) << '\n';
            return reply.isError() ? 1 : 0;
        }

        std::string line;
        while (std::cout << options.host << ':' << options.port << "> " << std::flush, std::getline(std::cin, line)) {
            const std::vector<std::string> args = splitLine(line);
            if (args.empty()) {
                continue;
            }
            const RespValue reply = roundTrip(socket, reader, args);
            std::cout << vaderis::protocol::formatReply(reply) << '\n';
            if (args[0] == "quit" || args[0] == "QUIT") {
                break;
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "vaderis-cli: " << error.what() << '\n';
        return 1;
    }
}
