#include "protocol/resp_reply.hpp"

#include <stdexcept>

namespace vaderis::protocol {
namespace {

constexpr std::size_t kMaxReplyNesting = 64;

long long parseInteger(const std::string& text) {
    std::size_t consumed = 0;
    const long long value = std::stoll(text, &consumed);
    if (consumed != text.size()) {
        throw std::runtime_error("malformed integer in reply: " + text);
    }
    return value;
}

} // namespace

void RespReplyReader::fill() {
    if (pos_ > 0 && pos_ == buffer_.size()) {
        buffer_.clear();
        pos_ = 0;
    }
    char chunk[16 * 1024];
    const net::IoResult result = socket_.receive(chunk, sizeof(chunk));
    if (result.status != net::IoResult::Status::Ok) {
        throw net::NetworkError("connection closed by server");
    }
    buffer_.append(chunk, result.bytes);
}

char RespReplyReader::readByte() {
    while (pos_ >= buffer_.size()) {
        fill();
    }
    return buffer_[pos_++];
}

std::string RespReplyReader::readLine() {
    for (;;) {
        const std::size_t end = buffer_.find("\r\n", pos_);
        if (end != std::string::npos) {
            std::string line = buffer_.substr(pos_, end - pos_);
            pos_ = end + 2;
            return line;
        }
        fill();
    }
}

RespValue RespReplyReader::read() {
    // Recursive descent; nesting depth is bounded by kMaxReplyNesting.
    struct Reader {
        RespReplyReader& self;
        RespValue value(std::size_t depth) {
            if (depth > kMaxReplyNesting) {
                throw std::runtime_error("reply nesting too deep");
            }
            RespValue result;
            const char prefix = self.readByte();
            switch (prefix) {
            case '+':
                result.type = RespValue::Type::SimpleString;
                result.text = self.readLine();
                return result;
            case '-':
                result.type = RespValue::Type::Error;
                result.text = self.readLine();
                return result;
            case ':':
                result.type = RespValue::Type::Integer;
                result.integer = parseInteger(self.readLine());
                return result;
            case '$': {
                const long long length = parseInteger(self.readLine());
                if (length < 0) {
                    result.type = RespValue::Type::Null;
                    return result;
                }
                result.type = RespValue::Type::BulkString;
                const auto size = static_cast<std::size_t>(length);
                while (self.buffer_.size() - self.pos_ < size + 2) {
                    self.fill();
                }
                result.text = self.buffer_.substr(self.pos_, size);
                if (self.buffer_.compare(self.pos_ + size, 2, "\r\n") != 0) {
                    throw std::runtime_error("bulk reply not terminated by CRLF");
                }
                self.pos_ += size + 2;
                return result;
            }
            case '*': {
                const long long count = parseInteger(self.readLine());
                if (count < 0) {
                    result.type = RespValue::Type::NullArray;
                    return result;
                }
                result.type = RespValue::Type::Array;
                for (long long i = 0; i < count; ++i) {
                    result.elements.push_back(value(depth + 1));
                }
                return result;
            }
            default:
                throw std::runtime_error("unexpected reply type byte " +
                                         std::to_string(static_cast<unsigned char>(prefix)));
            }
        }
    };
    return Reader{*this}.value(0);
}

std::string formatReply(const RespValue& value, std::size_t indent) {
    switch (value.type) {
    case RespValue::Type::SimpleString: return value.text;
    case RespValue::Type::Error: return "(error) " + value.text;
    case RespValue::Type::Integer: return "(integer) " + std::to_string(value.integer);
    case RespValue::Type::BulkString: return "\"" + value.text + "\"";
    case RespValue::Type::Null: return "(nil)";
    case RespValue::Type::NullArray: return "(nil)";
    case RespValue::Type::Array: {
        if (value.elements.empty()) {
            return "(empty array)";
        }
        std::string out;
        for (std::size_t i = 0; i < value.elements.size(); ++i) {
            if (i > 0) {
                out += "\n" + std::string(indent, ' ');
            }
            const std::string label = std::to_string(i + 1) + ") ";
            out += label + formatReply(value.elements[i], indent + label.size());
        }
        return out;
    }
    }
    return "";
}

} // namespace vaderis::protocol
