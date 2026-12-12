// vaderis-benchmark: measures throughput and latency of a running server.
//
//   vaderis-benchmark [-h host] [-p port] [-a password] [-c clients] [-n requests]
//                     [-d value-bytes] [-k keyspace] [-t set,get,del,mixed]
//
// Each client is a thread with its own connection that sends one request and
// waits for the reply before sending the next (no pipelining), so latency is
// the full round trip. Results are printed per workload; nothing is estimated.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/config.hpp"
#include "network/socket.hpp"
#include "protocol/resp_reply.hpp"
#include "protocol/resp_writer.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using vaderis::net::Socket;
using vaderis::protocol::RespReplyReader;
using vaderis::protocol::RespValue;

struct Options {
    std::string host = "127.0.0.1";
    std::uint16_t port = 6379;
    std::string password;
    std::size_t clients = 50;
    std::size_t requests = 100000;
    std::size_t valueSize = 32;
    std::size_t keyspace = 10000;
    std::vector<std::string> tests = {"set", "get", "del", "mixed"};
};

std::vector<std::string> splitComma(const std::string& text) {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, ',')) {
        if (!part.empty()) parts.push_back(part);
    }
    return parts;
}

std::size_t parseCount(const std::string& text, const char* what) {
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || value == 0) {
        throw std::invalid_argument(std::string("invalid ") + what + ": " + text);
    }
    return static_cast<std::size_t>(value);
}

Options parseOptions(int argc, char** argv) {
    Options options;
    if (const auto password = vaderis::processEnvironment("VADERIS_PASSWORD")) {
        options.password = *password;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + arg);
            return argv[++i];
        };
        if (arg == "-h") options.host = value();
        else if (arg == "-p") options.port = static_cast<std::uint16_t>(parseCount(value(), "port"));
        else if (arg == "-a") options.password = value();
        else if (arg == "-c") options.clients = parseCount(value(), "client count");
        else if (arg == "-n") options.requests = parseCount(value(), "request count");
        else if (arg == "-d") options.valueSize = parseCount(value(), "value size");
        else if (arg == "-k") options.keyspace = parseCount(value(), "keyspace size");
        else if (arg == "-t") options.tests = splitComma(value());
        else if (arg == "--help") {
            std::cout << "Usage: vaderis-benchmark [-h host] [-p port] [-a password] [-c clients] "
                         "[-n requests] [-d value-bytes] [-k keyspace] [-t set,get,del,mixed]\n";
            std::exit(0);
        } else {
            throw std::invalid_argument("unknown option " + arg);
        }
    }
    return options;
}

class Connection {
public:
    Connection(const Options& options) : socket_(Socket::connectTo(options.host, options.port)), reader_(socket_) {
        if (!options.password.empty()) {
            const RespValue reply = call({"AUTH", options.password});
            if (reply.isError()) throw std::runtime_error("AUTH failed: " + reply.text);
        }
    }

    RespValue call(const std::vector<std::string>& args) {
        if (!socket_.sendAll(vaderis::protocol::encodeCommand(args))) {
            throw vaderis::net::NetworkError("send failed");
        }
        return reader_.read();
    }

private:
    Socket socket_;
    RespReplyReader reader_;
};

std::string keyName(std::size_t index) { return "bench:key:" + std::to_string(index); }

struct Result {
    std::string name;
    std::size_t requests = 0;
    std::size_t errors = 0;
    double seconds = 0;
    std::vector<std::uint32_t> latenciesMicros;
};

// Runs `requests` operations spread over the client threads. `op(conn, i, rng)`
// performs request number i and returns false if the reply was an error.
template <typename Op>
Result runWorkload(const std::string& name, const Options& options, Op op) {
    std::vector<std::unique_ptr<Connection>> connections;
    for (std::size_t c = 0; c < options.clients; ++c) {
        connections.push_back(std::make_unique<Connection>(options));
    }

    Result result;
    result.name = name;
    result.requests = options.requests;
    std::mutex mergeMutex;
    std::atomic<std::size_t> errors{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;

    for (std::size_t c = 0; c < options.clients; ++c) {
        threads.emplace_back([&, c] {
            const std::size_t begin = options.requests * c / options.clients;
            const std::size_t end = options.requests * (c + 1) / options.clients;
            std::vector<std::uint32_t> local;
            local.reserve(end - begin);
            std::mt19937_64 rng(c * 7919 + 17);
            while (!go.load()) std::this_thread::yield();

            for (std::size_t i = begin; i < end; ++i) {
                const auto start = Clock::now();
                if (!op(*connections[c], i, rng)) ++errors;
                const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start);
                local.push_back(static_cast<std::uint32_t>(micros.count()));
            }
            std::lock_guard<std::mutex> lock(mergeMutex);
            result.latenciesMicros.insert(result.latenciesMicros.end(), local.begin(), local.end());
        });
    }

    const auto started = Clock::now();
    go.store(true);
    for (auto& thread : threads) thread.join();
    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
    result.errors = errors.load();
    return result;
}

double percentile(const std::vector<std::uint32_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    const auto index = static_cast<std::size_t>(p / 100.0 * static_cast<double>(sorted.size() - 1));
    return sorted[index] / 1000.0;
}

void printResult(Result result) {
    std::sort(result.latenciesMicros.begin(), result.latenciesMicros.end());
    const double throughput = static_cast<double>(result.requests) / result.seconds;
    std::cout << std::left << std::setw(7) << result.name << std::right << std::fixed << std::setprecision(0)
              << std::setw(12) << throughput << " ops/s" << std::setprecision(3)
              << "   p50 " << std::setw(7) << percentile(result.latenciesMicros, 50) << " ms"
              << "   p95 " << std::setw(7) << percentile(result.latenciesMicros, 95) << " ms"
              << "   p99 " << std::setw(7) << percentile(result.latenciesMicros, 99) << " ms"
              << "   max " << std::setw(8) << (result.latenciesMicros.empty() ? 0 : result.latenciesMicros.back() / 1000.0)
              << " ms";
    if (result.errors > 0) std::cout << "   ERRORS: " << result.errors;
    std::cout << '\n';
}

bool isOk(const RespValue& reply) { return !reply.isError(); }

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parseOptions(argc, argv);
        const vaderis::net::NetworkRuntime runtime;
        const std::string value(options.valueSize, 'x');

        std::cout << "Vaderis benchmark: " << options.host << ':' << options.port << ", " << options.clients
                  << " clients, " << options.requests << " requests per test, " << options.valueSize
                  << "-byte values, keyspace " << options.keyspace << "\n\n";

        for (const std::string& test : options.tests) {
            if (test == "set") {
                printResult(runWorkload("SET", options, [&](Connection& c, std::size_t i, std::mt19937_64&) {
                    return isOk(c.call({"SET", keyName(i % options.keyspace), value}));
                }));
            } else if (test == "get") {
                {   // make sure the keys exist so GET returns data
                    Connection setup(options);
                    for (std::size_t i = 0; i < options.keyspace; ++i) setup.call({"SET", keyName(i), value});
                }
                printResult(runWorkload("GET", options, [&](Connection& c, std::size_t i, std::mt19937_64&) {
                    return isOk(c.call({"GET", keyName(i % options.keyspace)}));
                }));
            } else if (test == "del") {
                // Each request deletes a distinct key created beforehand (setup is not timed).
                {
                    Connection setup(options);
                    for (std::size_t i = 0; i < options.requests; ++i) setup.call({"SET", "bench:del:" + std::to_string(i), value});
                }
                printResult(runWorkload("DEL", options, [&](Connection& c, std::size_t i, std::mt19937_64&) {
                    return isOk(c.call({"DEL", "bench:del:" + std::to_string(i)}));
                }));
            } else if (test == "mixed") {
                // 80% GET / 20% SET over a random key distribution.
                printResult(runWorkload("MIXED", options, [&](Connection& c, std::size_t, std::mt19937_64& rng) {
                    const std::string key = keyName(rng() % options.keyspace);
                    if (rng() % 10 < 8) return isOk(c.call({"GET", key}));
                    return isOk(c.call({"SET", key, value}));
                }));
            } else {
                throw std::invalid_argument("unknown test '" + test + "' (use set,get,del,mixed)");
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "vaderis-benchmark: " << error.what() << '\n';
        return 1;
    }
}
