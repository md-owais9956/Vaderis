#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace vaderis::protocol {

struct ParserLimits {
    std::size_t maxBulkBytes = 16u * 1024u * 1024u;     // one argument
    std::size_t maxRequestBytes = 64u * 1024u * 1024u;  // one whole command
    std::size_t maxInlineBytes = 64u * 1024u;           // one inline command line
    std::size_t maxArguments = 1024u * 1024u;
};

enum class ParseStatus {
    Complete,    // one command was produced
    Incomplete,  // more bytes are needed
    Error        // protocol violation: reply with error() and close the connection
};

// Incremental parser for client requests.
//
// Accepts RESP arrays of bulk strings ("*2\r\n$3\r\nGET\r\n$1\r\nk\r\n") and
// inline commands ("PING\r\n", as sent by telnet/netcat). It is resumable:
// when a command arrives split across many TCP segments, already-parsed
// arguments are kept, so each byte is examined once rather than re-parsing
// from the start of the command on every read.
//
// Memory is bounded: a declared bulk length is validated against the limits
// before anything is buffered, and no space is reserved based on untrusted
// lengths, so a client cannot make the server allocate memory it never sends.
class RespParser {
public:
    explicit RespParser(ParserLimits limits = {});

    void feed(const char* data, std::size_t size);

    // Tries to extract the next command into `args` (replacing its contents).
    ParseStatus next(std::vector<std::string>& args);

    const std::string& errorMessage() const noexcept { return error_; }
    std::size_t bufferedBytes() const noexcept { return buffer_.size() - pos_; }

private:
    // Result of reading a "<prefix><integer>\r\n" header line.
    ParseStatus readHeaderNumber(long long& value);
    ParseStatus parseInline(std::vector<std::string>& args);
    ParseStatus fail(std::string message);
    void compact();

    ParserLimits limits_;
    std::string buffer_;
    std::size_t pos_ = 0;              // first unconsumed byte in buffer_

    // State of the multibulk command currently being parsed.
    long long remainingArgs_ = -1;     // -1: not inside a multibulk command
    long long bulkLength_ = -1;        // -1: next item is a "$<len>" header
    std::size_t requestBytes_ = 0;
    std::vector<std::string> args_;

    std::string error_;
};

} // namespace vaderis::protocol
