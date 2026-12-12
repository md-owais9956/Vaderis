#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "network/socket.hpp"

namespace vaderis::protocol {

// A decoded RESP2 reply (client side: CLI, benchmark).
struct RespValue {
    enum class Type { SimpleString, Error, Integer, BulkString, Null, Array, NullArray };

    Type type = Type::Null;
    std::string text;               // simple string, error or bulk payload
    long long integer = 0;
    std::vector<RespValue> elements;

    bool isError() const noexcept { return type == Type::Error; }
};

// Formats a reply the way redis-cli does: "OK", "(integer) 1", "(nil)", numbered arrays.
std::string formatReply(const RespValue& value, std::size_t indent = 0);

// Reads RESP replies from a connected socket using an internal buffer.
class RespReplyReader {
public:
    explicit RespReplyReader(net::Socket& socket) : socket_(socket) {}

    // Blocks until one full reply is available. Throws net::NetworkError on
    // disconnect and std::runtime_error on a malformed reply.
    RespValue read();

private:
    char readByte();
    std::string readLine();
    void fill();

    net::Socket& socket_;
    std::string buffer_;
    std::size_t pos_ = 0;
};

} // namespace vaderis::protocol
