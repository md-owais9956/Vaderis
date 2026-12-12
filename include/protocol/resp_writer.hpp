#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace vaderis::protocol {

// Appends RESP2-encoded replies to a caller-owned buffer.
class RespWriter {
public:
    explicit RespWriter(std::string& out) noexcept : out_(out) {}

    // "+text\r\n". CR/LF in `text` are replaced by spaces to keep framing intact.
    void simple(std::string_view text);
    // "-message\r\n". `message` should start with an error code such as "ERR ".
    void error(std::string_view message);
    void integer(long long value);
    void bulk(std::string_view data);
    void nullBulk();
    void arrayHeader(std::size_t count);
    void nullArray();
    void ok() { out_.append("+OK\r\n"); }

    std::string& buffer() noexcept { return out_; }

private:
    void appendLine(char prefix, std::string_view text);
    std::string& out_;
};

// Encodes a command as a RESP array of bulk strings (client side).
std::string encodeCommand(const std::vector<std::string>& args);

} // namespace vaderis::protocol
